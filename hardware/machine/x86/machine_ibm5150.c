#include "ibm5150_board.h"
#include "controller/i8237_dev.h"
#include "controller/i8255_dev.h"
#include "controller/i8259_dev.h"
#include "serial/ins8250_dev.h"
#include "storage/ibm_hdc_dev.h"
#include "storage/upd765_dev.h"
#include "timer/i8253_dev.h"
#include "pc_video_dev.h"
#include "gemu/dev/option.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"
#include "audio/pc_speaker.h"
#include "gemu/util.h"
#include "pcbios.h"
#include <stdio.h>
#include <string.h>
#include "gemu/run.h"

/* ── CPU <-> memory/IO bus ───────────────────────────────────────────────── */

static bool catch_up(Ibm5150State *s);   /* the chips, up to this instruction */

static uint8_t bus_read8(uint32_t addr, void *ud) {
    Ibm5150State *s = ud;
    if (addr < s->ram_size) return s->ram[addr];
    uint8_t v;
    if (video_mem_read(s, addr, &v)) return v;
    if (s->has_basic && addr >= IBM5150_BASIC_BASE && addr < IBM5150_BASIC_BASE + IBM5150_BASIC_SIZE)
        return s->basic[addr - IBM5150_BASIC_BASE];
    if (addr >= s->rom_base && addr < s->rom_base + s->rom_size)
        return s->rom[addr - s->rom_base];
    if (s->has_hdc && addr >= IBM5150_HDC_ROM_BASE && addr < IBM5150_HDC_ROM_BASE + s->hdc_rom_mapped)
        return s->hdc_rom[addr - IBM5150_HDC_ROM_BASE];
    if (s->has_ega && !s->pcbios && addr >= IBM5150_EGA_ROM_BASE && addr < IBM5150_EGA_ROM_BASE + IBM5150_EGA_ROM_SIZE)
        return s->ega_rom[addr - IBM5150_EGA_ROM_BASE];
    /* a card's memory, or open bus (FFh) - the space only when a card
     * has mapped some (the boot reads unclaimed memory often); a card is
     * caught up first, as for a port */
    if (!gemu_space_mappings(s->isa_mem)) return 0xFF;
    if (s->behind) catch_up(s);
    s->quiet = 0;
    return gemu_space_read8(s->isa_mem, addr);
}
static void bus_write8(uint32_t addr, uint8_t val, void *ud) {
    Ibm5150State *s = ud;
    if (addr < s->ram_size) { s->ram[addr] = val; return; }
    if (video_mem_write(s, addr, val)) return;
    /* the board's ROMs ignore writes, matching real hardware; a card may not */
    if (gemu_space_mappings(s->isa_mem)) {
        if (s->behind) catch_up(s);
        gemu_space_write8(s->isa_mem, addr, val);
        s->quiet = 0;
    }
}

/* The CPU's straight pages: the 4K pages where bus_read8() (and
 * bus_write8()) are plain arrays - RAM, the CGA's memory when no Hercules
 * card decodes there too, and the ROMs for reading. */
static void map_plain_memory(Ibm5150State *s) {
    for (uint32_t p = 0; p < 256; p++) {
        uint32_t a = p << 12, end = a + 0x1000u;
        const uint8_t *r = NULL;
        uint8_t *w = NULL;
        if (end <= s->ram_size)
            r = w = s->ram + a;
        else if (s->has_cga && !s->has_herc && a >= IBM5150_CGA_BASE && end <= IBM5150_CGA_END)
            r = w = s->cga->vram + (a - IBM5150_CGA_BASE);
        else if (s->has_basic && a >= IBM5150_BASIC_BASE && end <= IBM5150_BASIC_BASE + IBM5150_BASIC_SIZE)
            r = s->basic + (a - IBM5150_BASIC_BASE);
        else if (a >= s->rom_base && end <= s->rom_base + s->rom_size)
            r = s->rom + (a - s->rom_base);
        else if (s->has_ega && !s->pcbios && a >= IBM5150_EGA_ROM_BASE && end <= IBM5150_EGA_ROM_BASE + IBM5150_EGA_ROM_SIZE)
            r = s->ega_rom + (a - IBM5150_EGA_ROM_BASE);
        s->cpu.read_page[p] = r;
        s->cpu.write_page[p] = w;
    }
}

/* Monitor memory view (20-bit physical): RAM, video RAM and the ROMs are
 * plain arrays; unmapped space returns false instead of the bus's 0xFF. */
static bool ibm5150_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    const Ibm5150State *s = ud;
    if (addr < s->ram_size) { *val = s->ram[addr]; return true; }
    if (addr <= 0xFFFFF && video_mem_access(s, (uint32_t)addr, val, true))
        return true;
    if (s->has_basic && addr >= IBM5150_BASIC_BASE &&
        addr < IBM5150_BASIC_BASE + IBM5150_BASIC_SIZE) {
        *val = s->basic[addr - IBM5150_BASIC_BASE];
        return true;
    }
    if (addr >= s->rom_base && addr < s->rom_base + s->rom_size) {
        *val = s->rom[addr - s->rom_base];
        return true;
    }
    if (s->has_hdc && addr >= IBM5150_HDC_ROM_BASE && addr < IBM5150_HDC_ROM_BASE + s->hdc_rom_mapped) {
        *val = s->hdc_rom[addr - IBM5150_HDC_ROM_BASE];
        return true;
    }
    if (s->has_ega && !s->pcbios && addr >= IBM5150_EGA_ROM_BASE &&
        addr < IBM5150_EGA_ROM_BASE + IBM5150_EGA_ROM_SIZE) {
        *val = s->ega_rom[addr - IBM5150_EGA_ROM_BASE];
        return true;
    }
    return addr <= 0xFFFFF && gemu_space_peek8(s->isa_mem, addr, val);   /* a card's ROM */
}

static bool ibm5150_mon_write(void *ud, uint64_t addr, uint8_t val) {
    Ibm5150State *s = ud;
    if (addr < s->ram_size) { s->ram[addr] = val; return true; }
    if (addr <= 0xFFFFF && video_mem_write(s, (uint32_t)addr, val))
        return true;
    return false;   /* ROM / unmapped */
}

static void ibm5150_mon_cpu_state(void *ud, char *buf, size_t len) {
    const Ibm5150State *s = ud;
    x86_format_state(&s->cpu, buf, len);
}

static void iolog(Ibm5150State *s, uint16_t port, bool is_write, uint8_t val) {
    for (int i = 0; i < s->iolog_n; i++) {
        if (s->iolog[i].port == port && s->iolog[i].is_write == is_write) {
            s->iolog[i].count++; s->iolog[i].val = val; return;
        }
    }
    if (s->iolog_n < IBM5150_IOLOG_N) {
        Ibm5150IoLogEnt *e = &s->iolog[s->iolog_n++];
        e->port = port; e->is_write = is_write; e->val = val; e->count = 1;
        if (is_write) fprintf(stderr, "ibm5150: unhandled write port=%#06x val=%#04x\n", port, val);
        else          fprintf(stderr, "ibm5150: unhandled read  port=%#06x\n", port);
    }
}

/* ── Speaker and sound ───────────────────────────────────────────────────── *
 *
 * The speaker is a device (board/speaker, a pc-speaker): PIT channel 2's
 * output and PPI port B bit 1 drive it, and its stream goes through the
 * machine's mixer to the audio output - in emulated time, edge by edge. */

#define IBM5150_AUDIO_HZ 48000
/* bytes of float samples to keep queued: 50 ms */
#define IBM5150_AUDIO_QUEUE_MAX (IBM5150_AUDIO_HZ / 20 * sizeof(float))

static void audio_sink(void *ud, const float *samples, size_t frames) {
    gemu_audio_queue(ud, samples, frames);
}

/* ── I/O ports ───────────────────────────────────────────────────────────── *
 *
 * The PC decodes A0-A9 only: the "io" space mirrors 0-3FFh across all 64K.
 * ibm5150_io_map() lists what this configuration has there, in priority
 * order (the first range to claim a port for reads, or for writes, gets
 * it); io_build() maps each range at a priority that keeps that order.
 * The chips' ranges use their devices' handlers; the display adapters,
 * the NMI mask and the empty slots are the machine's.  Ports nobody claims
 * read $FF (the bus floats high) and are logged once (iolog). */

#define MS(ud) ((Ibm5150State *)(ud))
/* NMI: the 8087's INT while the mask (port A0h bit 7) lets it through; the
 * 8088 takes it on the rising edge. */
static void nmi_update(Ibm5150State *s) {
    bool line = s->has_fpu && s->fpu.int_out && (s->nmi_mask & 0x80);
    if (line && !s->nmi_line) s->cpu.nmi_pending = true;
    s->nmi_line = line;
}
static void fpu_int_changed(void *ud, bool level) { (void)level; nmi_update(ud); }
static void    nmi_w(void *ud, uint64_t o, uint8_t v)  { (void)o; MS(ud)->nmi_mask = v; nmi_update(ud); }
/* Standard adapters this machine doesn't have: POST probes them all, so
 * the accesses are expected and not worth logging; the bus floats high. */
static uint8_t empty_r(void *ud, uint64_t o)           { (void)ud; (void)o; return 0xFF; }
static void    empty_w(void *ud, uint64_t o, uint8_t v) { (void)ud; (void)o; (void)v; }
static bool    empty_peek(void *ud, uint64_t o, uint8_t *v) { (void)ud; (void)o; *v = 0xFF; return true; }

static const GemuHandlers nmi_io   = { .w8 = nmi_w };
static const GemuHandlers empty_io = { .r8 = empty_r, .w8 = empty_w, .peek8 = empty_peek };

/* What follows a write on the board, stacked (shared) after the chip's own
 * handler so it sees the chip already updated: the keyboard clock/clear
 * after port B changes - written at 61h, or through the control port (a
 * mode write clears it, a bit set/reset doesn't touch it).  (PB0's gate for
 * PIT channel 2 and PB1's speaker data are lines.) */
static void port_b_written(void *ud, uint64_t o, uint8_t v) {
    Ibm5150State *s = ud;
    (void)o; (void)v;
    uint8_t old = s->port_b;
    s->port_b = i8255_pc_port_b(s->ppi);
    ibm5150_kb_port_b_changed(s, old, s->port_b);
}
static const GemuHandlers ppib_after = { .w8 = port_b_written };

static void io_unmapped_read(void *ud, uint64_t addr, unsigned n) {
    (void)n;
    iolog(ud, (uint16_t)(addr & 0x3FF), false, 0);
}
static void io_unmapped_write(void *ud, uint64_t addr, unsigned n, uint64_t v) {
    (void)n;
    iolog(ud, (uint16_t)(addr & 0x3FF), true, (uint8_t)v);
}

typedef struct {
    uint16_t            lo, hi;
    const GemuHandlers *h;
    void               *ud;
    const char         *name;
} IoRange;

#define IO_MAX_RANGES 32

/* This configuration's ports, highest priority first. */
static int ibm5150_io_map(const Ibm5150State *s, IoRange *r) {
    int n = 0;
    void *m = (void *)s;
#define RANGE(l, h, hd, u, nm) (r[n++] = (IoRange){ (l), (h), (hd), (u), (nm) })
    RANGE(0x000, 0x00F, &gemu_i8237_io,      s->dev_dma, "8237 DMA");
    RANGE(0x020, 0x021, &gemu_i8259_io,      s->dev_pic, "8259 PIC");
    RANGE(0x040, 0x043, &gemu_i8253_io,      s->dev_pit, "8253 PIT");
    RANGE(0x060, 0x063, &gemu_i8255_io,      s->dev_ppi, "8255 PPI");
    RANGE(0x080, 0x083, &gemu_i8237_page_io, s->dev_dma, "DMA page registers");
    RANGE(0x0A0, 0x0AF, &nmi_io,             m,          "NMI mask");
    /* MDA 3B0-3BB (3BC- is its printer port); Hercules adds 3BF */
    if (s->has_mda)    RANGE(0x3B0, 0x3BB, &gemu_mda_io,          s->dev_mda,  "MDA");
    if (s->has_herc) { RANGE(0x3B0, 0x3BB, &gemu_hercules_io,     s->dev_herc, "Hercules");
                       RANGE(0x3BF, 0x3BF, &gemu_hercules_cfg_io, s->dev_herc, "Hercules configuration"); }
    if (s->has_cga)    RANGE(0x3D0, 0x3DF, &gemu_cga_io,          s->dev_cga,  "CGA");
    /* the EGA: 3C0-3CF, and its CRTC at 3Bx or 3Dx (where another card
     * isn't: that one's ranges come first) */
    if (s->has_ega)    RANGE(0x3B0, 0x3DF, &gemu_ega_io,          s->dev_ega,  "EGA");
    if (s->has_fdc)    RANGE(0x3F0, 0x3F7, &gemu_upd765_io,  s->dev_fdc, "diskette adapter (765)");
    if (s->has_hdc)    RANGE(0x320, 0x323, &gemu_ibm_hdc_io, s->dev_hdc, "fixed disk adapter");
    if (s->has_com[0]) RANGE(0x3F8, 0x3FF, &gemu_ins8250_io, s->dev_com[0], "COM1 (8250)");
    if (s->has_com[1]) RANGE(0x2F8, 0x2FF, &gemu_ins8250_io, s->dev_com[1], "COM2 (8250)");
    RANGE(0x200, 0x20F, &empty_io, m, "game port (empty)");
    RANGE(0x210, 0x217, &empty_io, m, "expansion unit (empty)");
    RANGE(0x320, 0x32F, &empty_io, m, "fixed disk adapters (empty)");
    RANGE(0x278, 0x27F, &empty_io, m, "LPT2 (empty)");
    RANGE(0x2F8, 0x2FF, &empty_io, m, "COM2 (empty)");
    RANGE(0x378, 0x37F, &empty_io, m, "LPT1 (empty)");
    RANGE(0x3B0, 0x3BF, &empty_io, m, "MDA and its printer port (empty)");
    RANGE(0x3D0, 0x3DF, &empty_io, m, "CGA (empty)");
    RANGE(0x3F0, 0x3F7, &empty_io, m, "diskette adapter (empty)");
    RANGE(0x3F8, 0x3FF, &empty_io, m, "COM1 (empty)");
#undef RANGE
    return n;
}

static bool reads(const GemuHandlers *h)  { return h->r8 != NULL; }
static bool writes(const GemuHandlers *h) { return h->w8 != NULL; }

/* Map every range: earlier ranges get higher priorities, so they win. */
static bool io_build(Ibm5150State *s) {
    IoRange r[IO_MAX_RANGES];
    int n = ibm5150_io_map(s, r);
    for (int i = 0; i < n; i++) {
        /* the empty slots' ranges under everything: a card that maps
         * itself there (an NE1000 at 320h) gets its ports */
        int prio = r[i].h == &empty_io ? -1 : n - i;
        GemuMapping *mp = gemu_space_map(s->io, r[i].lo, (uint64_t)(r[i].hi - r[i].lo + 1),
                                         r[i].h, r[i].ud, prio, 0);
        if (!mp) return false;
        gemu_mapping_set_name(mp, r[i].name);
        /* the board's reaction, at the chip's priority, after it */
        if (r[i].h == &gemu_i8255_io) {
            GemuMapping *after = gemu_space_map(s->io, 0x061, 3, &ppib_after, s, n - i,
                                                GEMU_MAP_SHARED);
            if (!after) return false;
            gemu_mapping_set_name(after, "keyboard (after port B or control)");
        }
    }
    gemu_space_set_unmapped(s->io, 0xFF, io_unmapped_read, io_unmapped_write, s);
    return gemu_space_mirror(s->io, 0, 0x10000, 0x3FF);
}

/* A port access sees the chips as they are after the instructions before
 * this one, and may change what they'll do next (catch_up()). */
static uint8_t io_read8(uint16_t port, void *ud) {
    Ibm5150State *s = ud;
    if (s->behind) catch_up(s);
    uint8_t v = gemu_space_read8(s->io, port);
    s->quiet = 0;
    return v;
}

static void io_write8(uint16_t port, uint8_t val, void *ud) {
    Ibm5150State *s = ud;
    if (s->behind) catch_up(s);
    gemu_space_write8(s->io, port, val);
    s->quiet = 0;
}

/* The range that gets port p's reads (or writes): the first that has it. */
static int io_owner(const IoRange *r, int n, unsigned p, bool write) {
    for (int i = 0; i < n; i++)
        if (p >= r[i].lo && p <= r[i].hi && (write ? writes(r[i].h) : reads(r[i].h)))
            return i;
    return -1;
}

/* ioports: the port map, as the CPU sees it now - each range's ports that
 * it actually owns (earlier ranges shadow later ones), in port order. */
static GemuMonCmd ibm5150_cmd_ioports(GemuMonitor *mon, const char *args, void *ud) {
    const Ibm5150State *s = ud;
    (void)args;
    IoRange r[IO_MAX_RANGES];
    int n = ibm5150_io_map(s, r);
    struct { uint16_t lo, hi; int range; } span[0x400];
    int n_span = 0;
    for (int i = 0; i < n; i++) {
        int start = -1;
        for (unsigned p = r[i].lo; p <= (unsigned)r[i].hi + 1u; p++) {
            bool owned = p <= r[i].hi &&
                         ((reads(r[i].h) && io_owner(r, n, p, false) == i) ||
                          (writes(r[i].h) && io_owner(r, n, p, true) == i));
            if (owned && start < 0) start = (int)p;
            if (!owned && start >= 0) {
                span[n_span++] = (typeof(span[0])){ (uint16_t)start, (uint16_t)(p - 1u), i };
                start = -1;
            }
        }
    }
    for (int i = 1; i < n_span; i++)          /* insertion sort by port */
        for (int j = i; j > 0 && span[j - 1].lo > span[j].lo; j--) {
            typeof(span[0]) t = span[j]; span[j] = span[j - 1]; span[j - 1] = t;
        }
    for (int i = 0; i < n_span; i++) {
        const IoRange *q = &r[span[i].range];
        gemu_monitor_printf(mon, "  %03X-%03X  %s%s\n", span[i].lo, span[i].hi, q->name,
                            !reads(q->h) ? " (write only)" : "");
    }
    gemu_monitor_printf(mon, "  (anything else reads FF and is logged as unhandled)\n");
    return GEMU_MON_NONE;
}

/* ── Adapters' wiring ─────────────────────────────────────────────────────── *
 *
 * The diskette adapter is IRQ 6 / DMA 2, the fixed disk adapter IRQ 5 (or 2)
 * / DMA 3, COM1 IRQ 4 and COM2 IRQ 3: lines and DMA channels set up in
 * build_board().  Here only which adapters there are. */

static void attach_com(Ibm5150State *s, int n) {
    s->has_com[n] = true;
}

/* -device msmouse: the mouse and the serial adapter it plugs into (once
 * the adapter's device exists: see build_board()). */
static void attach_mouse(Ibm5150State *s, int com) {
    msmouse_init(&s->mouse, IBM5150_CPU_HZ);
    Ins8250 *u = s->com[com - 1];
    u->dev = &s->mouse;
    u->dev_lines = msmouse_lines;
    u->dev_rx = msmouse_rx;
    u->dev_rx_ready = msmouse_rx_ready;
    s->has_mouse = true;
}

/* QEMU's mouse_move DX DY [DZ] and mouse_button STATE (1 left, 2 middle,
 * 4 right). */
static GemuMonCmd ibm5150_cmd_mouse_move(GemuMonitor *mon, const char *args, void *ud) {
    Ibm5150State *s = ud;
    int dx, dy;
    if (!s->has_mouse) { gemu_monitor_printf(mon, "mouse_move: no mouse (-device msmouse)\n"); return GEMU_MON_NONE; }
    if (sscanf(args, "%d %d", &dx, &dy) != 2) {
        gemu_monitor_printf(mon, "usage: mouse_move dx dy\n");
        return GEMU_MON_NONE;
    }
    msmouse_input(&s->mouse, dx, dy, s->mouse_buttons & 1, s->mouse_buttons & 4);
    return GEMU_MON_NONE;
}

static GemuMonCmd ibm5150_cmd_mouse_button(GemuMonitor *mon, const char *args, void *ud) {
    Ibm5150State *s = ud;
    if (!s->has_mouse) { gemu_monitor_printf(mon, "mouse_button: no mouse (-device msmouse)\n"); return GEMU_MON_NONE; }
    s->mouse_buttons = (uint8_t)atoi(args);
    msmouse_input(&s->mouse, 0, 0, s->mouse_buttons & 1, s->mouse_buttons & 4);
    return GEMU_MON_NONE;
}

/* QEMU's boot_set LIST (generic-8086): the boot order from the next
 * reset. */
static GemuMonCmd ibm5150_cmd_boot_set(GemuMonitor *mon, const char *args, void *ud) {
    Ibm5150State *s = ud;
    char err[160];
    if (!*args) gemu_monitor_printf(mon, "Parameter 'bootdevice' is missing\n");
    else if (!pcbios_boot_set(s->pcbios, args, err, sizeof err)) gemu_monitor_printf(mon, "%s\n", err);
    return GEMU_MON_NONE;
}

/* ── Interrupts and timers ───────────────────────────────────────────────── */

static bool cpu_intr_pending(void *ud) {
    Ibm5150State *s = ud;
    return i8259_intr(s->pic);
}

static uint8_t cpu_intr_ack(void *ud) {
    Ibm5150State *s = ud;
    return gemu_i8259_ack(s->dev_pic);
}

static void on_unknown_opcode(X86Cpu *cpu, uint8_t opcode, void *ud) {
    Ibm5150State *s = ud;
    /* the generic-8086's BIOS: its services are FE FF nn in its ROM */
    if (s->pcbios && opcode == 0xFE && pcbios_trap(s->pcbios, cpu)) return;
    /* -vga std's video BIOS (on IBM's): its services at C000 */
    if (s->vgabios && opcode == 0xFE && pcbios_trap(s->vgabios, cpu)) return;
    static bool seen[256];
    if (!seen[opcode]) {
        seen[opcode] = true;
        fprintf(stderr, "ibm5150: unimplemented opcode %#04x at %04x:%04x\n",
                opcode, cpu->cs, cpu->ip);
    }
    /* Stop cleanly rather than desync decode by guessing - keeps whatever
     * progress happened so far inspectable via the monitor. */
    s->halted_for_debug = true;
    cpu->halted = true;
}

/* Advance the rest of the machine by the clocks the CPU just used.
 * Returns true when the display adapter started a new frame. */
static bool advance(Ibm5150State *s, unsigned clocks) {
    s->cycles += clocks;
    s->pit_phase += clocks;
    if (s->pit_phase >= 4) {
        i8253_tick(s->pit, s->pit_phase / 4);
        s->pit_phase %= 4;
    }
    ibm5150_kb_service(s);
    if (s->has_fdc) upd765_tick(s->fdc, clocks);
    if (s->has_hdc) ibm_hdc_tick(s->hdc, clocks);
    if (s->has_mouse) msmouse_tick(&s->mouse, clocks);
    for (int i = 0; i < 2; i++)
        if (s->has_com[i]) ins8250_tick(s->com[i], clocks);
    return video_tick(s, clocks);
}

/* ── Catching the chips up ─────────────────────────────────────────────────── *
 *
 * advance() after every instruction costs more than most instructions.  But
 * what the chips do between the CPU's port accesses only shows when one
 * changes an output - an IRQ, the speaker, a keyboard byte, a frame - so the
 * CPU runs on ahead, counting the clocks the chips are behind, until the
 * first instruction after which one of them might act (quiet_clocks()), and
 * they're given them all at once.  A port access catches them up first, and
 * has them looked at again after its instruction (it may have changed what
 * they'll do).  Each chip comes out exactly where advance() after every
 * instruction leaves it, at the same instruction.
 *
 * The PIT's channel 1 isn't waited for: it only asks DMA channel 0 for DRAM
 * refresh cycles, whose counters nothing sees but a port read. */

/* The CPU clocks after which a chip might do something (0: at once). */
static uint32_t quiet_clocks(Ibm5150State *s) {
    uint64_t q = UINT32_MAX;
#define AT_MOST(v) do { uint64_t v_ = (v); if (v_ < q) q = v_; } while (0)
    uint32_t pit = i8253_quiet(s->pit, 0x5);   /* channels 0 and 2 */
    if (pit != UINT32_MAX) AT_MOST(4ull * (pit + 1) - s->pit_phase);
    if (!s->kb_full && kb_enabled(s) && (s->kb_reset_at || s->kbq_len > 0)) {   /* kb_service() */
        uint64_t at = s->kb_reset_at > s->kb_next_at ? s->kb_reset_at : s->kb_next_at;
        AT_MOST(at > s->cycles ? at - s->cycles : 0);
    }
    if (s->has_fdc && s->fdc->busy) AT_MOST(s->fdc->busy);
    if (s->has_hdc) AT_MOST(ibm_hdc_quiet(s->hdc));
    if (s->has_mouse && s->mouse.start_wait) AT_MOST(s->mouse.start_wait);
    for (int i = 0; i < 2; i++)
        if (s->has_com[i]) AT_MOST(ins8250_quiet(s->com[i]));
    if (s->has_cga) AT_MOST(cga_clocks_to_frame(s->cga));
    if (s->has_mda) AT_MOST(mda_clocks_to_frame(s->mda));
    if (s->has_herc) AT_MOST(hercules_clocks_to_frame(s->herc, IBM5150_CPU_HZ));
    if (s->has_ega) AT_MOST(ega_clocks_to_frame(s->ega, IBM5150_CPU_HZ));
#undef AT_MOST
    return (uint32_t)q;
}

/* Give the chips the clocks they're behind; true when a frame began. */
static bool catch_up(Ibm5150State *s) {
    uint32_t c = s->behind;
    s->behind = 0;
    bool frame = c && advance(s, c);
    s->quiet = quiet_clocks(s);
    return frame;
}

/* ── The 8088 on the scheduler ────────────────────────────────────────────── *
 *
 * The CPU is the machine's executor: the scheduler gives it a budget of
 * CPU clocks, it runs instructions and clocks the board's chips as they
 * would be after each one (catch_up()), as the machine always has.  A run also ends at the
 * instruction where the display adapter starts a frame (the front end then
 * shows it), at an exec breakpoint, or when a monitor "step N" has run its
 * N instructions - each by stopping the machine, which leaves its time
 * exactly where the CPU got. */

static uint64_t cpu_run(void *ud, uint64_t budget) {
    Ibm5150State *s = ud;
    (void)budget;                      /* gemu_executor_budget() can shrink mid-run */
    s->run_done = 0;
    s->quiet = quiet_clocks(s);   /* (behind is 0 between runs) */
    while (s->run_done < gemu_executor_budget(s->cpu_exec)) {
        if (s->steps_left) {           /* stepping: no breakpoints, frames don't stop it */
            unsigned c = x86_step(&s->cpu);
            s->run_done += c;
            advance(s, c);
            if (--s->steps_left == 0) gemu_machine_stop(s->machine);
            continue;
        }
        if (s->check_bp && !s->cpu.halted &&
            gemu_monitor_check_exec(s->monitor, x86_linear(s->cpu.cs, s->cpu.ip))) {
            gemu_machine_stop(s->machine);
            break;
        }
        unsigned c = x86_step(&s->cpu);
        s->run_done += c;
        s->behind += c;
        if (s->behind >= s->quiet && catch_up(s)) gemu_machine_stop(s->machine);   /* a new frame */
    }
    if (s->behind) catch_up(s);   /* (nothing falls due: quiet wasn't reached) */
    return s->run_done;
}

static uint64_t cpu_elapsed(void *ud) { return ((Ibm5150State *)ud)->run_done; }

static const GemuExecutorOps cpu_ops = { cpu_run, cpu_elapsed };

/* Run to the next frame (or breakpoint). */
static void run_frame(Ibm5150State *s) {
    s->check_bp = gemu_monitor_has_exec_breakpoints(s->monitor);
    gemu_machine_run_until(s->machine, gemu_machine_time(s->machine) + GEMU_SEC(1));
    gemu_mixer_run(s->machine);
}

/* Exactly n instructions. */
static void run_steps(Ibm5150State *s, uint64_t n) {
    s->steps_left = n;
    while (s->steps_left) {   /* mixing as it goes, as frames would (wavcapture) */
        gemu_machine_run_until(s->machine, gemu_machine_time(s->machine) + GEMU_MSEC(20));
        gemu_mixer_run(s->machine);
    }
}

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

/* Floppy drives come from -drive if=floppy / -fda / -fdb, with as many
 * drives as the highest unit used (the 5150 supports four).  Without any,
 * drive A: is there and empty, as QEMU's PC has an empty floppy0, so a
 * diskette can be inserted later; -nodefaults leaves the diskette adapter
 * out, and POST goes straight to Cassette BASIC.  floppies=N adds empty
 * drives up to N. */
static void attach_floppies(Ibm5150State *s, int want) {
    int count = 0;
    for (int u = 0; u < 4; u++) {
        s->floppy[u] = gemu_drive_get(GEMU_DRIVE_IF_FLOPPY, 0, u);
        /* floppies=N: the drives it counts are there, empty if not given */
        if (!s->floppy[u] && u < want) {
            char opts[32];
            snprintf(opts, sizeof(opts), "if=floppy,index=%d", u);
            if (gemu_drive_add(opts)) s->floppy[u] = gemu_drive_get(GEMU_DRIVE_IF_FLOPPY, 0, u);
        }
        if (s->floppy[u]) count = u + 1;
    }
    if (!count && (s->floppy[0] = gemu_drive_add_default(GEMU_DRIVE_IF_FLOPPY, 0)))
        count = 1;
    if (!count) return;
    s->has_fdc = true;
    s->sw1 = (uint8_t)(s->sw1 | 0x01 | ((count - 1) << 6));
}

/* ── The board as core devices ───────────────────────────────────────────── *
 *
 *   board            the motherboard: CPU clock bookkeeping, the NMI mask
 *     cpu            the 8088 (its executor runs the machine)
 *     dma pic pit ppi   the chips (i8237, i8259, i8253, i8255-pc)
 *     kbd            the keyboard interface: the scan code queue, IRQ 1
 *     speaker        the speaker (PIT 2 AND PB1), a sound stream
 *   isa              the expansion slots
 *     fdc hdc com1 com2 the adapters this configuration has
 *     cga mda hercules  the display adapters, each with its screen
 *
 * Wired as the 5150 is: PIT 0 -> IRQ 0, PIT 1 -> DMA refresh, PIT 2 -> PPI
 * PC5, PPI PB0 -> PIT gate 2; keyboard IRQ 1, COM2 3, COM1 4, fixed disk 5
 * (or 2), diskette 6; DMA 2 diskette, 3 fixed disk.  Device resets run in
 * that order: the chips, then the adapters, as the machine always did. */

/* The 8088: its registers, and its executor. */
static bool cpu_init(GemuDevice *d) {
    Ibm5150State *s = machine_of(d);
    X86Cpu *c = &s->cpu;
    if (!(s->cpu_exec = gemu_executor_new(d, IBM5150_CPU_HZ, &cpu_ops, s))) return false;
    GEMU_STATE_VAR(d, "ax", c->ax.x);
    GEMU_STATE_VAR(d, "bx", c->bx.x);
    GEMU_STATE_VAR(d, "cx", c->cx.x);
    GEMU_STATE_VAR(d, "dx", c->dx.x);
    GEMU_STATE_VAR(d, "sp", c->sp);
    GEMU_STATE_VAR(d, "bp", c->bp);
    GEMU_STATE_VAR(d, "si", c->si);
    GEMU_STATE_VAR(d, "di", c->di);
    GEMU_STATE_VAR(d, "cs", c->cs);
    GEMU_STATE_VAR(d, "ds", c->ds);
    GEMU_STATE_VAR(d, "es", c->es);
    GEMU_STATE_VAR(d, "ss", c->ss);
    GEMU_STATE_VAR(d, "ip", c->ip);
    GEMU_STATE_VAR(d, "flags", c->flags);
    GEMU_STATE_VAR(d, "halted", c->halted);
    GEMU_STATE_VAR(d, "irq_pending", c->irq_pending);
    GEMU_STATE_VAR(d, "irq_vector", c->irq_vector);
    GEMU_STATE_VAR(d, "int_inhibit", c->int_inhibit);
    GEMU_STATE_VAR(d, "insn_count", c->insn_count);
    return true;
}
static void cpu_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    x86_reset(&machine_of(d)->cpu);
}
static void cpu_describe(GemuDevice *d, char *buf, size_t len) {
    x86_format_state(&machine_of(d)->cpu, buf, len);
}
static const GemuDeviceType cpu_type = {
    .name = "i8088", .desc = "Intel 8088 CPU", .size = sizeof(Ibm5150State *),
    .init = cpu_init, .reset = cpu_reset, .describe = cpu_describe,
};

/* The board's state: its clocks, the RAM, the NMI mask; and the serial
 * mouse's (it isn't a device of its own: it hangs off a COM port's lines). */
static bool board_init(GemuDevice *d) {
    Ibm5150State *s = machine_of(d);
    GEMU_STATE_VAR(d, "cycles", s->cycles);
    GEMU_STATE_VAR(d, "pit_phase", s->pit_phase);
    GEMU_STATE_VAR(d, "nmi_mask", s->nmi_mask);
    gemu_state_add(d, "ram", s->ram, 1, s->ram_size);
    if (s->has_mouse) {
        MsMouse *mo = &s->mouse;
        GEMU_STATE_VAR(d, "mouse.powered", mo->powered);
        GEMU_STATE_VAR(d, "mouse.start_wait", mo->start_wait);
        GEMU_STATE_ARRAY(d, "mouse.q", mo->q);
        GEMU_STATE_VAR(d, "mouse.qn", mo->qn);
        GEMU_STATE_VAR(d, "mouse.qpos", mo->qpos);
        GEMU_STATE_VAR(d, "mouse.dx", mo->dx);
        GEMU_STATE_VAR(d, "mouse.dy", mo->dy);
        GEMU_STATE_VAR(d, "mouse.left", mo->left);
        GEMU_STATE_VAR(d, "mouse.right", mo->right);
        GEMU_STATE_VAR(d, "mouse.sent_left", mo->sent_left);
        GEMU_STATE_VAR(d, "mouse.sent_right", mo->sent_right);
    }
    return true;
}
/* A machine parked on an unimplemented opcode runs again from a good state. */
static void board_post_load(GemuDevice *d) {
    machine_of(d)->halted_for_debug = false;
}
static void board_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    Ibm5150State *s = machine_of(d);
    s->nmi_mask = 0;
    s->pit_phase = 0;
}
static void board_describe(GemuDevice *d, char *buf, size_t len) {
    Ibm5150State *s = machine_of(d);
    GemuTime t = gemu_machine_time(s->machine);
    snprintf(buf, len, "%llu CPU clocks since power-on; machine time %llu.%06llu s\n"
             "NMI mask %02X; %d unhandled port%s logged",
             (unsigned long long)s->cycles, (unsigned long long)(t / GEMU_PS_PER_SEC),
             (unsigned long long)(t % GEMU_PS_PER_SEC / 1000000u), s->nmi_mask,
             s->iolog_n, s->iolog_n == 1 ? "" : "s");
}
static const GemuDeviceType board_type = {
    .name = "ibm5150-board", .desc = "IBM 5150 system board", .size = sizeof(Ibm5150State *),
    .init = board_init, .reset = board_reset, .post_load = board_post_load,
    .describe = board_describe,
};

/* The generic-8086's BIOS: what it keeps besides the guest's memory. */
static bool bios_init(GemuDevice *d) {
    pcbios_state_register(machine_of(d)->pcbios, d);
    return true;
}
static void bios_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    pcbios_reset(machine_of(d)->pcbios);
}
static const GemuDeviceType bios_type = {
    .name = "gemu-pc-bios", .desc = "GEMU Generic 8086 BIOS (ROMless)",
    .size = sizeof(Ibm5150State *), .init = bios_init, .reset = bios_reset,
};

/* The 8087 in the socket beside the 8088. */
static bool fpu_init(GemuDevice *d) {
    Ibm5150State *s = machine_of(d);
    I8087 *f = &s->fpu;
    GEMU_STATE_VAR(d, "cw", f->cw);
    GEMU_STATE_VAR(d, "sw", f->sw);
    GEMU_STATE_VAR(d, "tw", f->tw);
    GEMU_STATE_ARRAY(d, "sig", f->sig);
    GEMU_STATE_ARRAY(d, "se", f->se);
    GEMU_STATE_VAR(d, "ip", f->ip);
    GEMU_STATE_VAR(d, "dp", f->dp);
    GEMU_STATE_VAR(d, "opcode", f->opcode);
    GEMU_STATE_VAR(d, "busy", f->busy);
    GEMU_STATE_VAR(d, "int", f->int_out);
    /* the NMI it raises: the line, and the CPU's latch */
    GEMU_STATE_VAR(d, "nmi_line", s->nmi_line);
    GEMU_STATE_VAR(d, "nmi_pending", s->cpu.nmi_pending);
    return true;
}
static void fpu_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    Ibm5150State *s = machine_of(d);
    i8087_reset(&s->fpu);
    s->cpu.nmi_pending = false;
    nmi_update(s);
}
static void fpu_describe(GemuDevice *d, char *buf, size_t len) {
    i8087_format_state(&machine_of(d)->fpu, buf, len);
}
static const GemuDeviceType fpu_type = {
    .name = "8087", .desc = "Intel 8087 numeric data processor", .size = sizeof(Ibm5150State *),
    .init = fpu_init, .reset = fpu_reset, .describe = fpu_describe,
};

static const GemuDeviceType isa_type = {
    .name = "isa", .desc = "ISA expansion slots", .stateless = true,
};

/* DMA sees the CPU's memory bus. */
static uint8_t bus_r(void *ud, uint64_t a)            { return bus_read8((uint32_t)a, ud); }
static void    bus_w(void *ud, uint64_t a, uint8_t v) { bus_write8((uint32_t)a, v, ud); }
static bool    bus_peek(void *ud, uint64_t a, uint8_t *v) { return ibm5150_mon_read(ud, a, v); }
static const GemuHandlers bus_io = { .r8 = bus_r, .w8 = bus_w, .peek8 = bus_peek };

GemuDevice *ibm5150_add_dev(Ibm5150State *s, const char *type, const char *name,
                            GemuDevice *parent, const char *opts) {
    GemuDevice *d = gemu_device_add_type(s->machine, type, name, parent, opts);
    if (!d) fprintf(stderr, "gemu: ibm5150: %s\n", gemu_machine_error(s->machine));
    return d;
}

static GemuDevice *add_own(Ibm5150State *s, const GemuDeviceType *t, const char *name,
                           GemuDevice *parent) {
    GemuDevice *d = gemu_device_add(s->machine, t, name, parent, NULL);
    if (!d) fprintf(stderr, "gemu: ibm5150: %s\n", gemu_machine_error(s->machine));
    else if (t->size) *(Ibm5150State **)d->priv = s;
    return d;
}

/* The devices and spaces for this configuration, up to the point where the
 * adapters can be given their drives (then wire_board()). */
static bool build_board(Ibm5150State *s) {
    GemuMachine *m = s->machine = gemu_machine_new(s->pcbios ? "generic-8086" : "ibm5150");
    if (!m) return false;
    s->io = gemu_space_new(m, "io", 16, 8, GEMU_LITTLE_ENDIAN);
    s->bus = gemu_space_new(m, "program", 20, 8, GEMU_LITTLE_ENDIAN);
    /* the cards' memory (option ROMs, ...): what the board doesn't decode */
    s->isa_mem = gemu_space_new(m, "isa-memory", 20, 8, GEMU_LITTLE_ENDIAN);
    if (!s->io || !s->bus || !s->isa_mem || !gemu_space_map(s->bus, 0, 0x100000, &bus_io, s, 0, 0))
        return false;

    char sw[48], clock[32];
    snprintf(sw, sizeof(sw), "sw1=%u,sw2=%u", s->sw1, s->sw2);
    snprintf(clock, sizeof(clock), "clock=%u", IBM5150_CPU_HZ);
    /* -M settings: the switches part (a settings part in ibm5150.xml) */
    if (!gemu_machine_set_settings(m, s->machine_opts)) return false;
    GemuDevice *board = add_own(s, &board_type, "board", NULL);
    if (!board || !add_own(s, &ibm5150_switches_type, "switches", board) ||
        !(s->dev_cpu = add_own(s, &cpu_type, "cpu", board)) ||
        !(s->dev_dma = ibm5150_add_dev(s, "i8237", "dma", board, "space=program")) ||
        !(s->dev_pic = ibm5150_add_dev(s, "i8259", "pic", board, NULL)) ||
        !(s->dev_pit = ibm5150_add_dev(s, "i8253", "pit", board, NULL)) ||
        !(s->dev_ppi = ibm5150_add_dev(s, "i8255-pc", "ppi", board, sw)) ||
        !(s->dev_kbd = add_own(s, &ibm5150_kbd_type, "kbd", board)) ||
        !(s->dev_speaker = ibm5150_add_dev(s, "pc-speaker", "speaker", board, NULL)))
        return false;
    if (s->pcbios && !(s->dev_bios = add_own(s, &bios_type, "bios", board))) return false;
    if (s->has_fpu && !(s->dev_fpu = add_own(s, &fpu_type, "fpu", board))) return false;
    gemu_device_set_clock(board, IBM5150_CPU_HZ);
    gemu_device_set_clock(s->dev_pit, IBM5150_PIT_HZ);
    GemuDevice *isa = add_own(s, &isa_type, "isa", NULL);
    if (!isa) return false;
    gemu_device_set_clock(isa, IBM5150_CPU_HZ);   /* the bus runs at the CPU's clock */
    if (s->has_fdc && !(s->dev_fdc = ibm5150_add_dev(s, "upd765", "fdc", isa, NULL))) return false;
    if (s->has_hdc && !(s->dev_hdc = ibm5150_add_dev(s, "ibm-fixed-disk", "hdc", isa, NULL))) return false;
    for (int i = 0; i < 2; i++)
        if (s->has_com[i] &&
            !(s->dev_com[i] = ibm5150_add_dev(s, "ins8250", i == 0 ? "com1" : "com2", isa, clock)))
            return false;
    if (!ibm5150_video_add(s, isa)) return false;   /* each with its monitor */
    /* other cards in the slots (-device adlib, ...) */
    for (int i = 0; i < s->n_isa_cards; i++) {
        char type[64], name[72], path[80];
        const char *opts = NULL;
        if (!gemu_device_spec_split(s->isa_cards[i], type, sizeof type, &opts))
            return false;
        /* a second card of a kind (two network cards): ne1000-2, ... */
        snprintf(name, sizeof name, "%s", type);
        for (int k = 2; snprintf(path, sizeof path, "isa/%s", name),
                        gemu_device_find(m, path); k++)
            snprintf(name, sizeof name, "%s-%d", type, k);
        if (!ibm5150_add_dev(s, type, name, isa, opts))
            return false;
    }
    if (!gemu_machine_init(m)) {
        fprintf(stderr, "gemu: ibm5150: %s\n", gemu_machine_error(m));
        return false;
    }
    s->dma = gemu_i8237(s->dev_dma);
    s->pic = gemu_i8259(s->dev_pic);
    s->pit = gemu_i8253(s->dev_pit);
    s->pit->independent = 0x2;   /* channel 1: DRAM refresh requests only (see catch_up()) */
    s->ppi = gemu_i8255(s->dev_ppi);
    if (s->has_fdc) {
        s->fdc = gemu_upd765(s->dev_fdc);
        for (int u = 0; u < 4; u++) s->fdc->drive[u] = s->floppy[u];
    }
    if (s->has_hdc) s->hdc = gemu_ibm_hdc(s->dev_hdc);
    for (int i = 0; i < 2; i++)
        if (s->has_com[i]) s->com[i] = gemu_ins8250(s->dev_com[i]);
    ibm5150_video_bind(s);
    return true;
}

/* Ports, lines and DMA channels; then the power-on reset. */
static bool wire_board(Ibm5150State *s) {
    GemuMachine *m = s->machine;
    if (!io_build(s)) return false;
    char hdc_irq[32];
    snprintf(hdc_irq, sizeof(hdc_irq), "board/pic:ir%u", s->hdc_irq);
    struct { const char *out, *in; bool want; } w[] = {
        { "board/pit:out0", "board/pic:ir0",   true },
        { "board/pit:out1", "board/dma:dreq0", true },
        { "board/pit:out2", "board/ppi:pc5",   true },
        { "board/ppi:pb0",  "board/pit:gate2", true },
        { "board/pit:out2", "board/speaker:timer", true },
        { "board/ppi:pb1",  "board/speaker:data",  true },
        { "board/kbd:irq",  "board/pic:ir1",   true },
        { "isa/com2:int",   "board/pic:ir3",   s->has_com[1] },
        { "isa/com1:int",   "board/pic:ir4",   s->has_com[0] },
        { "isa/hdc:int",    hdc_irq,           s->has_hdc },
        { "isa/fdc:int",    "board/pic:ir6",   s->has_fdc },
    };
    for (size_t i = 0; i < sizeof(w) / sizeof(w[0]); i++)
        if (w[i].want && !gemu_lines_connect(m, w[i].out, w[i].in, 0)) {
            fprintf(stderr, "gemu: ibm5150: %s\n", gemu_machine_error(m));
            return false;
        }
    /* a card's IRQ lines irq2..irq7 (the XT slot's) to the PIC */
    for (GemuDevice *d = gemu_device_find(m, "isa")->first_child; d; d = d->next_sibling)
        for (int n = 2; n < 8; n++) {
            char out[16], from[GEMU_DEVICE_PATH_MAX + 16], to[32];
            snprintf(out, sizeof out, "irq%d", n);
            if (!gemu_line_find_out(d, out)) continue;
            snprintf(from, sizeof from, "%s:%s", d->path, out);
            snprintf(to, sizeof to, "board/pic:ir%d", n);
            if (!gemu_lines_connect(m, from, to, 0)) {
                fprintf(stderr, "gemu: ibm5150: %s\n", gemu_machine_error(m));
                return false;
            }
        }
    if (s->has_fdc) gemu_upd765_set_dma(s->dev_fdc, s->dev_dma, 2);
    if (s->has_hdc) gemu_ibm_hdc_set_dma(s->dev_hdc, s->dev_dma, 3);
    if (!gemu_machine_start(m)) {
        fprintf(stderr, "gemu: ibm5150: %s\n", gemu_machine_error(m));
        return false;
    }
    return true;
}

static void ibm5150_reset(Ibm5150State *s) {
    gemu_machine_reset(s->machine, GEMU_RESET_HARD);   /* the CPU, chips and adapters */
    s->halted_for_debug = false;
}

Ibm5150State *ibm5150_create(const X86Config *cfg) {
    Ibm5150State *s = calloc(1, sizeof(*s));
    if (!s) return NULL;

    uint32_t ram = cfg->ram_size ? cfg->ram_size : IBM5150_RAM_MAX;
    if (ram > IBM5150_RAM_MAX) ram = IBM5150_RAM_MAX;
    bool generic = cfg->machine == X86_MACHINE_GENERIC8086;
    if (generic) {
        /* GEMU's BIOS in place of IBM's ROMs */
        if (cfg->machine_opts) {
            fprintf(stderr, "gemu: generic-8086 takes no -M options (it has no DIP switches "
                            "to set: its BIOS knows the machine)\n");
            free(s);
            return NULL;
        }
        if (!(s->pcbios = pcbios_new(cfg->boot))) { free(s); return NULL; }
    }
    ibm5150_video_config(s, cfg);
    s->machine_opts = cfg->machine_opts;
    Ibm5150Switches sw;
    if (!ibm5150_parse_switches(cfg->machine_opts, &sw)) { free(s); return NULL; }
    s->ram_size = ibm5150_configure_switches(s, ram);
    if (generic) {
        /* the switches can't say more than 544K; the BIOS doesn't read them */
        s->ram_size = ram & ~0x3FFu;
    } else if (sw.ram_kb > 0) {
        /* switches claiming other than what's fitted: keep the RAM, set
         * the switches from ram-switch= (more than fitted fails POST) */
        uint32_t fitted = s->ram_size;
        ibm5150_configure_switches(s, (uint32_t)sw.ram_kb << 10);
        s->ram_size = fitted;
    }
    s->ram = calloc(1, s->ram_size);
    if (!s->ram) { pcbios_free(s->pcbios); free(s); return NULL; }

    bool have_bios = generic, ega_rom = generic;
    const char *hdc_rom = NULL;
    for (int i = 0; i < cfg->n_roms && !generic; i++) {
        const X86RomLoad *r = &cfg->roms[i];
        if (r->region && strcmp(r->region, "ega") == 0) {
            if (s->has_ega) {
                FILE *f = fopen(r->path, "rb");
                ega_rom = f && fread(s->ega_rom, 1, IBM5150_EGA_ROM_SIZE, f) == IBM5150_EGA_ROM_SIZE;
                if (f) fclose(f);
            }
            continue;
        }
        if (r->region && strncmp(r->region, "fixed-disk-", 11) == 0) {
            /* the first adapter (5000059) wins over its successor */
            if (!hdc_rom || strcmp(r->region, "fixed-disk-5000059") == 0) hdc_rom = r->path;
            continue;
        }
        FILE *f = fopen(r->path, "rb");
        if (!f) { fprintf(stderr, "gemu: cannot open '%s'\n", r->path); continue; }
        if (r->region && strcmp(r->region, "basic") == 0) {
            s->has_basic = fread(s->basic, 1, IBM5150_BASIC_SIZE, f) > 0;
        } else {
            have_bios = fread(s->bios, 1, IBM5150_BIOS_SIZE, f) > 0 || have_bios;
        }
        fclose(f);
    }
    if (!have_bios) {
        fprintf(stderr, "gemu: ibm5150 needs a BIOS ROM (-rom roms/ibm5150 to scan)\n");
        free(s->ram); free(s);
        return NULL;
    }
    if (cfg->vga == X86_VGA_STD && !generic) {
        /* no VGA BIOS to load: GEMU's, as an option ROM (IBM's BIOS has
         * none of the VGA's services; from 10/27/82 on it calls one) */
        if (!(s->vgabios = pcbios_new_video_rom())) { free(s->ram); free(s); return NULL; }
        PcBiosConfig vc = {
            .video = PCBIOS_VIDEO_VGA,
            .video2 = !cfg->has_vga2 ? PCBIOS_VIDEO_NONE
                    : cfg->vga2 == X86_VGA_MDA ? PCBIOS_VIDEO_MDA
                    : cfg->vga2 == X86_VGA_HERCULES ? PCBIOS_VIDEO_HERCULES
                    : cfg->vga2 == X86_VGA_CGA ? PCBIOS_VIDEO_CGA : PCBIOS_VIDEO_NONE,
        };
        pcbios_configure_video_rom(s->vgabios, &vc, &s->cpu);
        memcpy(s->ega_rom, pcbios_rom(s->vgabios), IBM5150_EGA_ROM_SIZE);
        ega_rom = true;
    }
    if (s->has_ega && !ega_rom) {
        fprintf(stderr, "gemu: -vga ega needs the EGA's BIOS ROM, ibm_6277356_ega_card_u44_27128.bin "
                        "(16K; -rom DIR finds it by its contents)\n");
        free(s->ram); free(s);
        return NULL;
    }

    s->cpu.type = cfg->cpu;
    s->cpu.mem_read8 = bus_read8;
    s->cpu.mem_write8 = bus_write8;
    s->cpu.io_read8 = io_read8;
    s->cpu.io_write8 = io_write8;
    s->cpu.intr_pending = cpu_intr_pending;
    s->cpu.intr_ack = cpu_intr_ack;
    s->cpu.bus_ud = s;
    s->cpu.on_unknown_opcode = on_unknown_opcode;
    if ((s->has_fpu = cfg->fpu)) {
        s->cpu.fpu = &s->fpu;
        s->fpu.int_changed = fpu_int_changed;
        s->fpu.int_ud = s;
        i8087_reset(&s->fpu);
    }


    s->monitor = gemu_monitor_create();
    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = ibm5150_mon_read, .write = ibm5150_mon_write, .ud = s,
        .addr_bits = 20, .big_endian = false });
    gemu_monitor_set_cpu_state_cb(s->monitor, ibm5150_mon_cpu_state, s);
    gemu_monitor_set_screendump_cb(s->monitor, ibm5150_screendump, s);
    gemu_monitor_bind(s->monitor, "sendkey", ibm5150_cmd_sendkey, s);
    if (cfg->mouse_com) {
        attach_com(s, cfg->mouse_com - 1);
        s->has_mouse = true;
        gemu_monitor_bind(s->monitor, "mouse_move", ibm5150_cmd_mouse_move, s);
        gemu_monitor_bind(s->monitor, "mouse_button", ibm5150_cmd_mouse_button, s);
    }
    attach_floppies(s, sw.floppies);
    ibm5150_apply_switches(s, &sw, cfg->machine_opts != NULL);
    for (int u = 0; u < 4; u++)
        if (s->floppy[u]) gemu_drive_attach_monitor(s->floppy[u], s->monitor);
    if (generic) {
        /* the BIOS's hard disks: -hda..-hdd, as 80h on */
        int n = 0;
        for (int u = 0; u < 4; u++) {
            GemuDrive *d = gemu_drive_get(GEMU_DRIVE_IF_IDE, u / 2, u % 2);
            if (!d) continue;
            if (gemu_drive_media(d) == GEMU_DRIVE_MEDIA_CDROM) {
                fprintf(stderr, "gemu: generic-8086: %s: its BIOS has no CD-ROM drive\n",
                        gemu_drive_name(d));
                ibm5150_destroy(s);
                return NULL;
            }
            s->hard_disk[n++] = d;
        }
        if (cfg->hdc != X86_HDC_NONE) {
            fprintf(stderr, "gemu: generic-8086: -device ibm-fixed-disk isn't needed: its BIOS "
                            "serves -hda/-hdb itself\n");
            ibm5150_destroy(s);
            return NULL;
        }
    } else if (cfg->hdc == X86_HDC_NONE &&
        (gemu_drive_get(GEMU_DRIVE_IF_IDE, 0, 0) || gemu_drive_get(GEMU_DRIVE_IF_IDE, 0, 1))) {
        fprintf(stderr, "gemu: the 5150 needs a hard disk adapter for -hda/-hdb: "
                        "add -device ibm-fixed-disk\n");
        ibm5150_destroy(s);
        return NULL;
    }
    s->has_hdc = cfg->hdc == X86_HDC_IBM;
    s->n_isa_cards = cfg->n_isa_cards;
    for (int i = 0; i < cfg->n_isa_cards; i++) s->isa_cards[i] = cfg->isa_cards[i];
    s->hdc_irq = 5;
    /* the device tree, then what needs its devices: drives, the mouse, wiring */
    if (!build_board(s) || (s->has_hdc && !ibm5150_attach_fixed_disk(s, cfg, hdc_rom))) {
        ibm5150_destroy(s);
        return NULL;
    }
    if (s->has_mouse) attach_mouse(s, cfg->mouse_com);
    if (!wire_board(s)) {
        ibm5150_destroy(s);
        return NULL;
    }
    if (generic) {
        static const PcBiosVideo kind[] = {
            [X86_VGA_CGA] = PCBIOS_VIDEO_CGA, [X86_VGA_MDA] = PCBIOS_VIDEO_MDA,
            [X86_VGA_HERCULES] = PCBIOS_VIDEO_HERCULES, [X86_VGA_EGA] = PCBIOS_VIDEO_EGA,
            [X86_VGA_STD] = PCBIOS_VIDEO_VGA,
        };
        PcBiosConfig pc = {
            .name = "GEMU Generic 8086 BIOS", .model = 0xFE, .ram_kb = s->ram_size >> 10,
            .video = kind[cfg->vga],
            .video2 = cfg->has_vga2 ? kind[cfg->vga2] : PCBIOS_VIDEO_NONE,
        };
        if (s->ega) {
            pc.ega_monitor = s->ega->monitor == EGA_MONITOR_ECD ? PCBIOS_EGA_ECD
                           : s->ega->monitor == EGA_MONITOR_CD ? PCBIOS_EGA_CD : PCBIOS_EGA_MONO;
            pc.ega_memory_kb = s->ega->plane_size * 4 / 1024;
            pc.ega_switches = s->ega->switches;
        }
        for (int u = 0; u < 4; u++) {
            pc.floppy[u] = s->floppy[u];
            pc.hard_disk[u] = s->hard_disk[u];
            if (s->hard_disk[u]) gemu_drive_attach_monitor(s->hard_disk[u], s->monitor);
        }
        if (s->has_com[0]) pc.com[0] = 0x3F8;
        if (s->has_com[1]) pc.com[1] = 0x2F8;
        pc.fpu = s->has_fpu;
        pcbios_configure(s->pcbios, &pc, &s->cpu);
        s->rom = pcbios_rom(s->pcbios);
        s->rom_base = PCBIOS_ROM_BASE;
        s->rom_size = PCBIOS_ROM_SIZE;
    } else {
        s->rom = s->bios;
        s->rom_base = IBM5150_BIOS_BASE;
        s->rom_size = IBM5150_BIOS_SIZE;
    }
    map_plain_memory(s);
    for (int u = 0; u < 2; u++)
        if (s->hdc && s->hdc->drive[u]) gemu_drive_attach_monitor(s->hdc->drive[u], s->monitor);
    gemu_monitor_bind(s->monitor, "ioports", ibm5150_cmd_ioports, s);
    if (s->pcbios) gemu_monitor_bind(s->monitor, "boot_set", ibm5150_cmd_boot_set, s);
    gemu_monitor_attach_machine(s->monitor, s->machine, NULL);

    if (gemu_display_wanted(cfg->display_type)) {
        ibm5150_video_open(s, cfg);
        s->audio = gemu_audio_open("ibm5150", IBM5150_AUDIO_HZ);
    }
    /* the mixer runs headless too: wavcapture records without a sound card */
    gemu_mixer_set_output(s->machine, IBM5150_AUDIO_HZ, 1, s->audio ? audio_sink : NULL, s->audio);

    ibm5150_reset(s);
    return s;
}

void ibm5150_destroy(Ibm5150State *s) {
    if (!s) return;
    if (s->audio) gemu_audio_close(s->audio);
    if (s->display) gemu_display_destroy(s->display);
    if (s->monitor) gemu_monitor_destroy(s->monitor);
    gemu_machine_free(s->machine);
    pcbios_free(s->pcbios);
    pcbios_free(s->vgabios);
    free(s->shown_px);
    free(s->ram);
    free(s);
}

/* The monitor's commands (gemu/run.h). */
static void mon_reset(void *ud) { ibm5150_reset(ud); }
static void mon_step(void *ud, uint32_t n) { run_steps(ud, n); }

static void print_line(void *ud, const char *text) {
    (void)ud;
    printf("  %s\n", text);
}

void ibm5150_run(Ibm5150State *s, const X86Config *cfg) {
    if (s->pcbios)
        printf("gemu-x86: Generic 8086 PC (GEMU Generic 8086 BIOS)\n"
               "  RAM   : %u KiB\n"
               "  Video : %s\n",
               s->ram_size >> 10, ibm5150_video_desc(s));
    else
        printf("gemu-x86: IBM PC 5150\n"
               "  RAM   : %u KiB\n"
               "  Video : %s\n"
               "  BASIC : %s\n",
               s->ram_size >> 10,
               ibm5150_video_desc(s),
               s->has_basic ? "Cassette BASIC present" : "(none loaded)");
    for (int u = 0; u < 4; u++)
        if (s->floppy[u])
            printf("  %s: %s\n", gemu_drive_name(s->floppy[u]),
                   gemu_drive_inserted(s->floppy[u]) ? gemu_drive_filename(s->floppy[u])
                                                     : "(empty)");
    if (s->has_mouse)
        printf("  Mouse : Microsoft serial mouse on COM%d (click the window to capture, "
               "Ctrl+Alt+G to release)\n", s->has_com[0] ? 1 : 2);
    if (s->pcbios) pcbios_describe_disks(s->pcbios, print_line, NULL);
    if (s->has_hdc) {
        printf("  Fixed disk adapter: IBM, %s, IRQ %u, DMA 3\n",
               s->hdc_rom_mapped ? "ROM at C8000h" : "ROM disabled", s->hdc_irq);
        for (int u = 0; u < 2; u++)
            if (s->hdc->drive[u])
                printf("  %s: %s (%u cylinders, %u heads, drive type %u)\n",
                       gemu_drive_name(s->hdc->drive[u]), gemu_drive_filename(s->hdc->drive[u]),
                       s->hdc->geom[u].cyls, s->hdc->geom[u].heads,
                       (s->hdc->jumpers >> (u == 0 ? 2 : 0)) & 3u);
    }

    const GemuRunLoop l = {
        .monitor = s->monitor, .ud = s, .no_shutdown = cfg->no_shutdown,
        .reset = mon_reset, .step = mon_step,
    };
    gemu_monitor_start(s->monitor);

    bool running = true;
    bool reported_halt = false;
    while (running) {
        /* Run until the display adapter starts its next frame (1/60 s of PC
         * time on the CGA, 1/50 s on the MDA). */
        bool idle = gemu_monitor_is_paused(s->monitor) || s->halted_for_debug;
        if (!idle) run_frame(s);

        /* HLT with interrupts off never resumes: POST does this on failure. */
        bool dead = s->cpu.halted && !(s->cpu.flags & X86_FLAG_IF);
        if (dead && !reported_halt && !s->halted_for_debug)
            fprintf(stderr, "ibm5150: CPU halted with interrupts disabled at %04x:%04x\n",
                    s->cpu.cs, (uint16_t)(s->cpu.ip - 1));
        reported_halt = dead;

        if (s->display) {
            gemu_display_poll(s->display);
            ibm5150_kb_scan(s);
            if (s->has_mouse) {
                GemuPointerState p = gemu_display_get_pointer(s->display);
                /* a click shorter than a frame still counts: pressed says
                 * the button went down since the last poll */
                bool left = p.button || p.pressed, right = p.right_button || p.right_pressed;
                if (p.rel_x || p.rel_y || left || right || s->mouse.left || s->mouse.right)
                    msmouse_input(&s->mouse, p.rel_x, p.rel_y, left, right);
            }
            ibm5150_video_present(s);
            gemu_display_set_paused(s->display, gemu_monitor_is_paused(s->monitor) || dead);
            if (gemu_display_should_quit(s->display)) running = false;
            if (gemu_display_reset_requested(s->display)) {
                ibm5150_reset(s);
                gemu_display_clear_flags(s->display);
            }
            /* Real time.  With sound, the audio clock: keep ~3 frames of it
             * queued (the sound card never runs dry, and nothing drifts);
             * without, the scheduler paces the machine to the host clock. */
            if (idle) {
                gemu_sleep_ms(16);
                gemu_machine_pace_reset(s->machine);
            } else if (s->audio) {
                while (gemu_audio_queued(s->audio) > IBM5150_AUDIO_QUEUE_MAX)
                    gemu_sleep_ms(1);
            } else {
                gemu_machine_pace(s->machine, 0);
            }
        }
        /* headless (-display none): deliberately unthrottled while running -
         * see machine_i2000.c's Sleep(0) history before adding a sleep. */
        else if (idle || dead)
            gemu_sleep_ms(1);

        if (!gemu_run_monitor(&l)) running = false;
    }
    gemu_monitor_stop(s->monitor);
}
