/* The IBM PCjr (4860, 1984).
 *
 * An 8088 at 4.77 MHz like the 5150's, but little else is the same: no DMA
 * (the diskette adapter's data goes through the CPU, its NEC run in non-DMA
 * mode, a watchdog on the adapter pulling it out of a hang through IRQ 6);
 * no video card (the Video Gate Array shows system RAM, and the CPU reaches
 * it through a window at B8000h); a serial keyboard (an infrared link, or a
 * cable) whose start bit raises NMI and whose bits the BIOS times on PIT
 * channel 1; a TI SN76496 sound chip beside the 8253's beeper; the ROM is
 * 64K at F0000h with Cassette BASIC in it; two cartridge slots.
 *
 *   board            the system board: clocks, RAM, the NMI register (A0h)
 *     cpu            the 8088 (x86_run.c)
 *     pic pit        the 8259 and 8253 (channel 1 clocked by channel 0's
 *                    output while A0h bit 5 is set)
 *     ppi            the PCjr's 8255 (60h-63h, i8255-pcjr)
 *     kbd            the keyboard: scan codes sent bit by bit on PC6
 *                    (ibmpcjr/pcjr_kbd.c)
 *     speaker sound  the 8253's beeper, the SN76496 (C0h)
 *     video          the Video Gate Array (3D0h-3DFh), its screen
 *     fdcctl         the diskette adapter's control register (F2h) and
 *                    watchdog (ibmpcjr/pcjr_fdc.c)
 *     fdc            the uPD765 (F4h, F5h) in non-DMA mode
 *     com            the built-in serial port, an 8250 at 2F8h (IRQ 3)
 *
 * Interrupts: PIT 0 -> IRQ 0, the serial port 3, vertical retrace 5, the
 * diskette watchdog 6; keyboard NMI. */
#include "pcjr_board.h"
#include "audio/sn76489.h"
#include "audio/pc_speaker.h"
#include "cgafont8x8.h"
#include "controller/i8255_dev.h"
#include "controller/i8259_dev.h"
#include "pcjr_video.h"
#include "serial/ins8250_dev.h"
#include "storage/upd765_dev.h"
#include "timer/i8253_dev.h"
#include "gemu/audio_out.h"
#include "gemu/dev/line.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include "gemu/run.h"
#include "gemu/screendump.h"
#include "gemu/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool catch_up(PcjrState *s);   /* the chips, up to this instruction */

#define PCJR_ROM_BASE 0xF0000u
#define PCJR_WINDOW   0xB8000u              /* the CPU's view of video RAM: B8000-BFFFF */
#define PCJR_AUDIO_HZ 48000
#define PCJR_AUDIO_QUEUE_MAX (PCJR_AUDIO_HZ / 20 * sizeof(float))

/* ── Memory ───────────────────────────────────────────────────────────────── *
 *
 * RAM from 0 (64K, or 128K with the expansion), the window at B8000h onto
 * the CPU page (16K, twice; 32K in the 32K graphics modes, from an even
 * page), the ROM at F0000h.  Without the expansion the board's 64K repeats
 * at 10000h (address bit 16 isn't decoded): POST tests its video buffer at
 * the top of 128K whatever is fitted.  Everything else - the cartridge
 * slots, the sidecars' space - reads FFh. */

/* The RAM behind a CPU or window address below 128K. */
static inline uint32_t ram_off(const PcjrState *s, uint32_t a) { return a & (s->ram_size - 1); }

static uint32_t window_ram(const PcjrState *s, uint32_t off) {
    uint8_t page = gemu_pcjr_video_page(s->dev_video);
    unsigned cpu = (page >> 3) & 7;
    if ((page & 0xC0) == 0xC0) return (cpu & 6u) * 0x4000u + (off & 0x7FFF);
    return cpu * 0x4000u + (off & 0x3FFF);
}

static bool mem_at(const PcjrState *s, uint32_t addr, uint8_t *v) {
    if (addr < PCJR_RAM_MAX) { *v = s->ram[ram_off(s, addr)]; return true; }
    if (addr >= PCJR_WINDOW && addr < 0xC0000u) {
        *v = s->ram[ram_off(s, window_ram(s, addr - PCJR_WINDOW))];
        return true;
    }
    if (addr >= PCJR_ROM_BASE) { *v = s->rom[addr - PCJR_ROM_BASE]; return true; }
    return false;
}

static uint8_t bus_read8(uint32_t addr, void *ud) {
    uint8_t v;
    return mem_at(ud, addr, &v) ? v : 0xFF;
}

static bool mem_write(PcjrState *s, uint32_t addr, uint8_t val) {
    if (addr < PCJR_RAM_MAX) { s->ram[ram_off(s, addr)] = val; return true; }
    if (addr >= PCJR_WINDOW && addr < 0xC0000u) {
        s->ram[ram_off(s, window_ram(s, addr - PCJR_WINDOW))] = val;
        return true;
    }
    return false;
}
static void bus_write8(uint32_t addr, uint8_t val, void *ud) { mem_write(ud, addr, val); }

/* The CPU's straight pages; the window's follow the page register. */
static void map_plain_memory(PcjrState *s) {
    for (uint32_t p = 0; p < 256; p++) {
        uint32_t a = p << 12;
        const uint8_t *r = NULL;
        uint8_t *w = NULL;
        if (a < PCJR_RAM_MAX) {
            r = w = s->ram + ram_off(s, a);
        } else if (a >= PCJR_WINDOW && a < 0xC0000u) {
            r = w = s->ram + ram_off(s, window_ram(s, a - PCJR_WINDOW));
        } else if (a >= PCJR_ROM_BASE) {
            r = s->rom + (a - PCJR_ROM_BASE);
        }
        s->cpu.read_page[p] = r;
        s->cpu.write_page[p] = w;
    }
}
static void page_changed(void *ud) { map_plain_memory(ud); }

static bool mon_read(void *ud, uint64_t addr, uint8_t *v) { return addr <= 0xFFFFF && mem_at(ud, (uint32_t)addr, v); }
static bool mon_write(void *ud, uint64_t addr, uint8_t v) { return addr <= 0xFFFFF && mem_write(ud, (uint32_t)addr, v); }
static void mon_cpu_state(void *ud, char *buf, size_t len) { x86_format_state(&((PcjrState *)ud)->cpu, buf, len); }

/* ── Other ports ──────────────────────────────────────────────────────────── */

/* The game port with nothing plugged in: no buttons (high), the one-shots
 * done.  (With the upper nibble low the BIOS goes into its burn-in tests.) */
static uint8_t joy_r(void *ud, uint64_t o) { (void)ud; (void)o; return 0xF0; }
static void sink_w(void *ud, uint64_t o, uint8_t v) { (void)ud; (void)o; (void)v; }
static bool joy_peek(void *ud, uint64_t o, uint8_t *v) { (void)ud; (void)o; *v = 0xF0; return true; }
static const GemuHandlers joy_io = { .r8 = joy_r, .w8 = sink_w, .peek8 = joy_peek };
/* 10h: the manufacturing test's checkpoints, written as POST goes */
static const GemuHandlers sink_io = { .w8 = sink_w };
/* Hardware the PCjr does not have but that the BIOS, DOS and programs probe
 * for (a drive-type latch at E2h, the printers, COM1 / the internal modem
 * slot, 2F2-2F7 that COMMAND.COM writes): reads float high, quietly. */
static uint8_t empty_r(void *ud, uint64_t o) { (void)ud; (void)o; return 0xFF; }
static bool empty_peek(void *ud, uint64_t o, uint8_t *v) { (void)ud; (void)o; *v = 0xFF; return true; }
static const GemuHandlers empty_io = { .r8 = empty_r, .w8 = sink_w, .peek8 = empty_peek };

static void iolog(PcjrState *s, uint16_t port, bool write, uint8_t v) {
    for (int i = 0; i < s->iolog_n; i++)
        if (s->iolog[i].port == port && s->iolog[i].write == write) return;
    if (s->iolog_n == PCJR_IOLOG_N) return;
    s->iolog[s->iolog_n].port = port;
    s->iolog[s->iolog_n++].write = write;
    if (write) fprintf(stderr, "ibmpcjr: unhandled write port=%#06x val=%#04x\n", port, v);
    else       fprintf(stderr, "ibmpcjr: unhandled read  port=%#06x\n", port);
}
static void io_unmapped_read(void *ud, uint64_t a, unsigned n) { (void)n; iolog(ud, (uint16_t)(a & 0x3FF), false, 0); }
static void io_unmapped_write(void *ud, uint64_t a, unsigned n, uint64_t v) {
    (void)n;
    iolog(ud, (uint16_t)(a & 0x3FF), true, (uint8_t)v);
}

typedef struct { uint16_t lo, hi; const GemuHandlers *h; void *ud; const char *name; } IoRange;

static int io_map(const PcjrState *s, IoRange *r) {
    int n = 0;
    void *m = (void *)s;
#define RANGE(l, h, hd, u, nm) (r[n++] = (IoRange){ (l), (h), (hd), (u), (nm) })
    RANGE(0x010, 0x013, &sink_io,            m,            "manufacturing checkpoint");
    RANGE(0x020, 0x021, &gemu_i8259_io,      s->dev_pic,   "8259 PIC");
    RANGE(0x040, 0x043, &gemu_i8253_io,      s->dev_pit,   "8253 PIT");
    RANGE(0x060, 0x063, &gemu_i8255_pcjr_io, s->dev_ppi,   "8255 PPI");
    RANGE(0x0A0, 0x0A7, &pcjr_nmi_io,        m,            "NMI register");
    RANGE(0x0C0, 0x0C7, &gemu_sn76489_io,    s->dev_sound, "SN76496 sound");
    RANGE(0x0E2, 0x0E2, &empty_io,           m,            "diskette drive type (absent)");
    RANGE(0x0F2, 0x0F2, &pcjr_fdc_ctl_io,    m,            "diskette control");
    if (s->has_fdc) RANGE(0x0F0, 0x0F7, &gemu_upd765_io, s->dev_fdc, "diskette (765)");
    RANGE(0x200, 0x207, &joy_io,             m,            "game port (empty)");
    RANGE(0x278, 0x27F, &empty_io,           m,            "printer (absent)");
    RANGE(0x2F0, 0x2F7, &empty_io,           m,            "(absent; COMMAND.COM writes FFs)");
    RANGE(0x2F8, 0x2FF, &gemu_ins8250_io,    s->dev_com,   "serial port (8250)");
    RANGE(0x378, 0x37F, &empty_io,           m,            "printer (absent)");
    RANGE(0x3F8, 0x3FF, &empty_io,           m,            "modem slot (absent)");
    RANGE(0x3D0, 0x3DF, &gemu_pcjr_video_io, s->dev_video, "Video Gate Array");
#undef RANGE
    return n;
}

static bool io_build(PcjrState *s) {
    IoRange r[20];
    int n = io_map(s, r);
    for (int i = 0; i < n; i++) {
        GemuMapping *mp = gemu_space_map(s->io, r[i].lo, (uint64_t)(r[i].hi - r[i].lo + 1),
                                         r[i].h, r[i].ud, n - i, 0);
        if (!mp) return false;
        gemu_mapping_set_name(mp, r[i].name);
    }
    gemu_space_set_unmapped(s->io, 0xFF, io_unmapped_read, io_unmapped_write, s);
    return gemu_space_mirror(s->io, 0, 0x10000, 0x3FF);
}

/* A port access sees the chips as they are after the instructions before
 * this one, and may change what they'll do next (x86_run.h). */
static uint8_t io_read8(uint16_t port, void *ud) {
    PcjrState *s = ud;
    if (s->run.behind) catch_up(s);
    uint8_t v = gemu_space_read8(s->io, port);
    x86_run_touched(&s->run);
    return v;
}
static void io_write8(uint16_t port, uint8_t val, void *ud) {
    PcjrState *s = ud;
    if (s->run.behind) catch_up(s);
    if ((port & 0x3FE) == 0x020) s->pic_write_insn = s->cpu.insn_count;
    gemu_space_write8(s->io, port, val);
    x86_run_touched(&s->run);
}

/* ── Time ─────────────────────────────────────────────────────────────────── */

static bool cpu_intr_pending(void *ud) {
    PcjrState *s = ud;
    return s->cpu.insn_count != s->pic_write_insn && i8259_intr(s->pic);
}
static uint8_t cpu_intr_ack(void *ud) { return gemu_i8259_ack(((PcjrState *)ud)->dev_pic); }

static void on_unknown_opcode(X86Cpu *cpu, uint8_t opcode, void *ud) {
    PcjrState *s = ud;
    static bool seen[256];
    if (!seen[opcode]) {
        seen[opcode] = true;
        fprintf(stderr, "ibmpcjr: unimplemented opcode %#04x at %04x:%04x\n", opcode, cpu->cs, cpu->ip);
    }
    s->halted_for_debug = true;
    cpu->halted = true;
}

/* The chips, by the clocks the CPU just used; true when a frame began. */
static bool advance(void *ud, unsigned clocks) {
    PcjrState *s = ud;
    s->cycles += clocks;
    s->pit_phase += clocks;
    if (s->pit_phase >= 4) {
        i8253_tick(s->pit, s->pit_phase / 4);
        s->pit_phase %= 4;
    }
    pcjr_kb_service(s);
    pcjr_fdc_ctl_service(s);
    if (s->has_fdc) upd765_tick(s->fdc, clocks);
    ins8250_tick(s->com, clocks);
    return gemu_pcjr_video_tick(s->dev_video, clocks);
}

/* The CPU clocks after which a chip might act (0: at once).  PIT channel
 * 1 isn't waited for: only the BIOS's keyboard routine reads it. */
static uint32_t quiet_clocks(void *ud);
static bool catch_up(PcjrState *s) { return x86_run_catch_up(&s->run, advance, quiet_clocks); }
static uint64_t cpu_run(void *ud, uint64_t budget) {
    (void)budget;                      /* gemu_executor_budget() can shrink mid-run */
    return x86_run_cpu(ud, advance, quiet_clocks);
}
static const GemuExecutorOps cpu_ops = { cpu_run, x86_run_elapsed };

static uint32_t quiet_clocks(void *ud) {
    PcjrState *s = ud;
    uint64_t q = UINT32_MAX;
#define AT_MOST(v) do { uint64_t v_ = (v); if (v_ < q) q = v_; } while (0)
    uint32_t pit = i8253_quiet(s->pit, 0x5);
    if (pit != UINT32_MAX) AT_MOST(4ull * (pit + 1) - s->pit_phase);
    AT_MOST(pcjr_kb_quiet(s));
    AT_MOST(pcjr_fdc_ctl_quiet(s));
    if (s->has_fdc && s->fdc->busy) AT_MOST(s->fdc->busy);
    AT_MOST(ins8250_quiet(s->com));
    AT_MOST(gemu_pcjr_video_quiet(s->dev_video));
#undef AT_MOST
    return (uint32_t)q;
}

/* ── The board's own devices ─────────────────────────────────────────────── */

static bool cpu_init(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    X86Run *r = &s->run;
    r->cpu = &s->cpu;
    r->machine = s->machine;
    r->monitor = s->monitor;
    r->ud = s;
    return x86_run_init(r, d, PCJR_CPU_HZ, &cpu_ops);
}
static void cpu_reset(GemuDevice *d, GemuResetKind k) { (void)k; x86_reset(&pcjr_of(d)->cpu); }
static void cpu_describe(GemuDevice *d, char *buf, size_t len) { x86_format_state(&pcjr_of(d)->cpu, buf, len); }
static const GemuDeviceType cpu_type = {
    .name = "i8088", .desc = "Intel 8088 CPU", .size = sizeof(PcjrState *),
    .init = cpu_init, .reset = cpu_reset, .describe = cpu_describe,
};

static bool board_init(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    if (!(s->nmi_latch_out = gemu_line_out(d, "nmi_latch"))) return false;
    GEMU_STATE_VAR(d, "cycles", s->cycles);
    GEMU_STATE_VAR(d, "pit_phase", s->pit_phase);
    pcjr_nmi_state(s, d);
    gemu_state_add(d, "ram", s->ram, 1, s->ram_size);
    return true;
}
static void board_reset(GemuDevice *d, GemuResetKind k) {
    (void)k;
    PcjrState *s = pcjr_of(d);
    s->pit_phase = 0;
    pcjr_nmi_reset(s);
}
static void board_post_load(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    s->halted_for_debug = false;
    pcjr_nmi_post_load(s);
}
static void board_describe(GemuDevice *d, char *buf, size_t len) {
    PcjrState *s = pcjr_of(d);
    GemuTime t = gemu_machine_time(s->machine);
    snprintf(buf, len, "%llu CPU clocks since power-on; machine time %llu.%06llu s\n"
             "NMI register %02X (keyboard latch %s)\n"
             "%u KiB RAM; %d unhandled port%s logged",
             (unsigned long long)s->cycles, (unsigned long long)(t / GEMU_PS_PER_SEC),
             (unsigned long long)(t % GEMU_PS_PER_SEC / 1000000u), s->nmi_reg,
             s->nmi_latch ? "set" : "clear", s->ram_size >> 10,
             s->iolog_n, s->iolog_n == 1 ? "" : "s");
}
static const GemuDeviceType board_type = {
    .name = "pcjr-board", .desc = "IBM PCjr system board", .size = sizeof(PcjrState *),
    .init = board_init, .reset = board_reset, .post_load = board_post_load,
    .describe = board_describe,
};

static GemuDevice *add_own(PcjrState *s, const GemuDeviceType *t, const char *name, GemuDevice *parent) {
    GemuDevice *d = gemu_device_add(s->machine, t, name, parent, NULL);
    if (!d) fprintf(stderr, "gemu: ibmpcjr: %s\n", gemu_machine_error(s->machine));
    else *(PcjrState **)d->priv = s;
    return d;
}
static GemuDevice *add_dev(PcjrState *s, const char *type, const char *name, GemuDevice *parent,
                           const char *opts) {
    GemuDevice *d = gemu_device_add_type(s->machine, type, name, parent, opts);
    if (!d) fprintf(stderr, "gemu: ibmpcjr: %s\n", gemu_machine_error(s->machine));
    return d;
}

static bool build_board(PcjrState *s, const char *machine_opts) {
    GemuMachine *m = s->machine = gemu_machine_new("ibmpcjr");
    if (!m) return false;
    if (!(s->io = gemu_space_new(m, "io", 16, 8, GEMU_LITTLE_ENDIAN))) return false;
    if (!gemu_machine_set_settings(m, machine_opts)) return false;
    char clock[48], ppi[48];
    snprintf(clock, sizeof clock, "clock=%u,out2=off", PCJR_CPU_HZ);   /* IRQ 3 straight */
    snprintf(ppi, sizeof ppi, "fdc=%s,expansion=%s", s->has_fdc ? "on" : "off",
             s->ram_size == PCJR_RAM_MAX ? "on" : "off");
    GemuDevice *board = add_own(s, &board_type, "board", NULL);
    if (!board || !add_own(s, &cpu_type, "cpu", board) ||
        !(s->dev_pic = add_dev(s, "i8259", "pic", board, NULL)) ||
        !(s->dev_pit = add_dev(s, "i8253", "pit", board, NULL)) ||
        !(s->dev_ppi = add_dev(s, "i8255-pcjr", "ppi", board, ppi)) ||
        !add_own(s, &pcjr_kbd_type, "kbd", board) ||
        !add_dev(s, "pc-speaker", "speaker", board, NULL) ||
        !(s->dev_sound = add_dev(s, "sn76496", "sound", board, NULL)) ||
        !(s->dev_video = add_dev(s, "pcjr-video", "video", board, NULL)) ||
        !add_own(s, &pcjr_fdc_ctl_type, "fdcctl", board) ||
        (s->has_fdc && !(s->dev_fdc = add_dev(s, "upd765", "fdc", board, "pio=on"))) ||
        !(s->dev_com = add_dev(s, "ins8250", "com", board, clock)))
        return false;
    gemu_device_set_clock(board, PCJR_CPU_HZ);
    gemu_device_set_clock(s->dev_pit, PCJR_PIT_HZ);
    gemu_pcjr_video_set_ram(s->dev_video, s->ram, s->ram_size);
    gemu_pcjr_video_set_font(s->dev_video, s->font);
    gemu_pcjr_video_on_page(s->dev_video, page_changed, s);
    if (!gemu_machine_init(m)) {
        fprintf(stderr, "gemu: ibmpcjr: %s\n", gemu_machine_error(m));
        return false;
    }
    s->pic = gemu_i8259(s->dev_pic);
    s->pit = gemu_i8253(s->dev_pit);
    s->pit->independent = 0x2;    /* channel 1's output goes nowhere: the BIOS only reads it */
    if (s->has_fdc) {
        s->fdc = gemu_upd765(s->dev_fdc);
        s->fdc->drive[0] = s->floppy;
    }
    s->com = gemu_ins8250(s->dev_com);
    return true;
}

static bool wire_board(PcjrState *s) {
    GemuMachine *m = s->machine;
    if (!io_build(s)) return false;
    static const char *const w[][2] = {
        { "board/pit:out0",      "board/pic:ir0" },
        { "board/com:int",       "board/pic:ir3" },
        { "board/video:irq",     "board/pic:ir5" },
        { "board/fdcctl:watchdog", "board/pic:ir6" },
        { "board/ppi:pb0",       "board/pit:gate2" },
        { "board/pit:out2",      "board/ppi:pc5" },
        { "board:nmi_latch",     "board/ppi:pc0" },
        { "board/kbd:data",      "board/ppi:pc6" },
        { "board/pit:out2",      "board/speaker:timer" },
        { "board/ppi:beeper",    "board/speaker:data" },
        { "board/ppi:sn76496",   "board/sound:enable" },
    };
    for (size_t i = 0; i < sizeof w / sizeof w[0]; i++)
        if (!gemu_lines_connect(m, w[i][0], w[i][1], 0)) {
            fprintf(stderr, "gemu: ibmpcjr: %s\n", gemu_machine_error(m));
            return false;
        }
    if (!gemu_machine_start(m)) {
        fprintf(stderr, "gemu: ibmpcjr: %s\n", gemu_machine_error(m));
        return false;
    }
    return true;
}

/* ── Lifecycle ────────────────────────────────────────────────────────────── */

static void audio_sink(void *ud, const float *samples, size_t frames) { gemu_audio_queue(ud, samples, frames); }

static bool screendump(void *ud, const char *path) {
    PcjrState *s = ud;
    const GemuBitmap *b = gemu_screen_render(gemu_pcjr_video_screen(s->dev_video));
    return gemu_screendump_argb(path, b->pix, b->width, b->height);
}

static bool load_rom(const char *path, uint8_t *buf, size_t size, size_t *got) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "gemu: cannot open '%s'\n", path);
        return false;
    }
    *got = fread(buf, 1, size, f);
    fclose(f);
    return true;
}

PcjrState *pcjr_create(const X86Config *cfg) {
    PcjrState *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    if (cfg->ram_size != PCJR_RAM_BASE_SIZE && cfg->ram_size != PCJR_RAM_MAX) {
        fprintf(stderr, "gemu: ibmpcjr: -m 64K (the system board's) or 128K (with the memory "
                        "and display expansion)\n");
        free(s);
        return NULL;
    }
    s->ram_size = cfg->ram_size;
    if (!(s->ram = calloc(1, s->ram_size))) { free(s); return NULL; }

    bool have_bios = false;
    memset(s->rom, 0xFF, sizeof s->rom);
    for (int i = 0; i < cfg->n_roms; i++) {
        const X86RomLoad *r = &cfg->roms[i];
        size_t got = 0;
        if (r->region && !strcmp(r->region, "chargen")) {
            uint8_t chr[4096];
            if (load_rom(r->path, chr, sizeof chr, &got) && got >= sizeof s->font) {
                memcpy(s->font, chr, sizeof s->font);   /* its first 2K: the PCjr's font */
                s->font_rom = true;
            }
            continue;
        }
        if (!load_rom(r->path, s->rom, sizeof s->rom, &got)) continue;
        if (got != PCJR_ROM_SIZE) {
            fprintf(stderr, "gemu: ibmpcjr: '%s' is %zu bytes; the PCjr's ROM is 64K\n", r->path, got);
            continue;
        }
        have_bios = true;
    }
    if (!have_bios) {
        fprintf(stderr, "gemu: ibmpcjr needs its 64K BIOS ROM (-rom roms/ibmpcjr to scan)\n");
        free(s->ram);
        free(s);
        return NULL;
    }
    if (!s->font_rom) memcpy(s->font, cgafont8x8, sizeof s->font);

    /* one diskette drive (the PCjr's); -nodefaults leaves the adapter out */
    if ((s->floppy = gemu_drive_get(GEMU_DRIVE_IF_FLOPPY, 0, 0)) ||
        (s->floppy = gemu_drive_add_default(GEMU_DRIVE_IF_FLOPPY, 0)))
        s->has_fdc = true;

    s->cpu.type = cfg->cpu;
    s->cpu.mem_read8 = bus_read8;
    s->cpu.mem_write8 = bus_write8;
    s->cpu.io_read8 = io_read8;
    s->cpu.io_write8 = io_write8;
    s->cpu.intr_pending = cpu_intr_pending;
    s->cpu.intr_ack = cpu_intr_ack;
    s->cpu.bus_ud = s;
    s->cpu.on_unknown_opcode = on_unknown_opcode;
    s->pic_write_insn = UINT64_MAX;

    s->monitor = gemu_monitor_create();
    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = mon_read, .write = mon_write, .ud = s, .addr_bits = 20, .big_endian = false });
    gemu_monitor_set_cpu_state_cb(s->monitor, mon_cpu_state, s);
    gemu_monitor_set_screendump_cb(s->monitor, screendump, s);
    gemu_monitor_bind(s->monitor, "sendkey", pcjr_cmd_sendkey, s);
    if (s->floppy) gemu_drive_attach_monitor(s->floppy, s->monitor);

    if (!build_board(s, cfg->machine_opts) || !wire_board(s)) {
        pcjr_destroy(s);
        return NULL;
    }
    gemu_monitor_attach_machine(s->monitor, s->machine, NULL);

    if (gemu_display_wanted(cfg->display_type)) {
        const GemuBitmap *b = gemu_screen_render(gemu_pcjr_video_screen(s->dev_video));
        GemuDisplayConfig dc = {
            .fb_width = b->width, .fb_height = b->height, .monitor = s->monitor,
            .scale = cfg->display_scale > 0 ? cfg->display_scale : 1,
            .no_menu = true,
        };
        s->display = gemu_display_create(cfg->display_type, &dc);
        s->audio = gemu_audio_open("ibmpcjr", PCJR_AUDIO_HZ);
    }
    gemu_mixer_set_output(s->machine, PCJR_AUDIO_HZ, 1, s->audio ? audio_sink : NULL, s->audio);

    gemu_machine_reset(s->machine, GEMU_RESET_HARD);
    map_plain_memory(s);
    return s;
}

void pcjr_destroy(PcjrState *s) {
    if (!s) return;
    if (s->audio) gemu_audio_close(s->audio);
    if (s->display) gemu_display_destroy(s->display);
    if (s->monitor) gemu_monitor_destroy(s->monitor);
    gemu_machine_free(s->machine);
    free(s->ram);
    free(s);
}

static void mon_reset(void *ud) {
    PcjrState *s = ud;
    gemu_machine_reset(s->machine, GEMU_RESET_HARD);
    s->halted_for_debug = false;
}
static void mon_step(void *ud, uint32_t n) { x86_run_steps(&((PcjrState *)ud)->run, n); }

void pcjr_run(PcjrState *s, const X86Config *cfg) {
    printf("gemu-x86: IBM PCjr\n"
           "  RAM   : %u KiB%s\n"
           "  Video : Video Gate Array (%s)\n",
           s->ram_size >> 10, s->ram_size == PCJR_RAM_MAX ? " (with the 64K expansion)" : "",
           s->font_rom ? "its character ROM" : "GEMU's CGA font: no character ROM given");
    if (s->floppy)
        printf("  %s: %s\n", gemu_drive_name(s->floppy),
               gemu_drive_inserted(s->floppy) ? gemu_drive_filename(s->floppy) : "(empty)");

    const GemuRunLoop l = {
        .monitor = s->monitor, .ud = s, .no_shutdown = cfg->no_shutdown,
        .reset = mon_reset, .step = mon_step,
    };
    gemu_monitor_start(s->monitor);
    bool running = true, reported_halt = false;
    while (running) {
        bool idle = gemu_monitor_is_paused(s->monitor) || s->halted_for_debug;
        if (!idle) x86_run_frame(&s->run);
        bool dead = s->cpu.halted && !(s->cpu.flags & X86_FLAG_IF);
        if (dead && !reported_halt && !s->halted_for_debug)
            fprintf(stderr, "ibmpcjr: CPU halted with interrupts disabled at %04x:%04x\n",
                    s->cpu.cs, (uint16_t)(s->cpu.ip - 1));
        reported_halt = dead;
        if (s->display) {
            gemu_display_poll(s->display);
            pcjr_kb_scan(s);
            const GemuBitmap *b = gemu_screen_render(gemu_pcjr_video_screen(s->dev_video));
            gemu_display_render(s->display, b->pix, b->width, b->height);
            gemu_display_set_paused(s->display, gemu_monitor_is_paused(s->monitor) || dead);
            if (gemu_display_should_quit(s->display)) running = false;
            if (gemu_display_reset_requested(s->display)) {
                mon_reset(s);
                gemu_display_clear_flags(s->display);
            }
            if (idle) {
                gemu_sleep_ms(16);
                gemu_machine_pace_reset(s->machine);
            } else if (s->audio) {
                while (gemu_audio_queued(s->audio) > PCJR_AUDIO_QUEUE_MAX) gemu_sleep_ms(1);
            } else {
                gemu_machine_pace(s->machine, 0);
            }
        } else if (idle || dead) {
            gemu_sleep_ms(1);
        }
        if (!gemu_run_monitor(&l)) running = false;
    }
    gemu_monitor_stop(s->monitor);
}
