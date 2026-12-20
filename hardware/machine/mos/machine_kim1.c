#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include "kim1.h"
#include "kim1_board.h"
#include "kim1_mon.h"
#include "kim1_panel.h"
#include "kim1_tape.h"
#include "gemu/dev/space_cache.h"
#include "mos6502_dev.h"
#include "controller/m6530_dev.h"
#include "gemu/screendump.h"
#include "gemu/dev/device.h"
#include "gemu/dev/line.h"
#include "gemu/dev/option.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"
#include "gemu/dev/state.h"
#include "gemu/util.h"
#include "wozmon_rom.h"
#  include "hex_editor.h"
#include <SDL2/SDL.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "gemu/run.h"
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#endif


static void kim1_hex_toggle(void *ud) {
    Kim1State *s = ud;
    if (!s->hex_editor) return;
    if (hex_editor_is_visible(s->hex_editor))
        hex_editor_hide(s->hex_editor);
    else
        hex_editor_show(s->hex_editor);
}

/* ── KIM-1 keypad action table ──────────────────────────────────────────── */

static const GemuActionDef kim1_actions[KIM1_NUM_ACTIONS] = {
    { "0",    KIM1_ACT_0,    "0" },
    { "1",    KIM1_ACT_1,    "1" },
    { "2",    KIM1_ACT_2,    "2" },
    { "3",    KIM1_ACT_3,    "3" },
    { "4",    KIM1_ACT_4,    "4" },
    { "5",    KIM1_ACT_5,    "5" },
    { "6",    KIM1_ACT_6,    "6" },
    { "7",    KIM1_ACT_7,    "7" },
    { "8",    KIM1_ACT_8,    "8" },
    { "9",    KIM1_ACT_9,    "9" },
    { "A",    KIM1_ACT_A,    "a" },
    { "B",    KIM1_ACT_B,    "b" },
    { "C",    KIM1_ACT_C,    "c" },
    { "D",    KIM1_ACT_D,    "d" },
    { "E",    KIM1_ACT_E,    "e" },
    { "F",    KIM1_ACT_F,    "f" },
    { "AD",   KIM1_ACT_AD,   "<" },
    { "DA",   KIM1_ACT_DA,   ">" },
    { "PC",   KIM1_ACT_PC,   "p" },
    { "+",    KIM1_ACT_PLUS, "+" },
    { "GO",   KIM1_ACT_GO,   "g" },
    { "ST",   KIM1_ACT_ST,   "s" },
    { "RS",   KIM1_ACT_RS,   "r" },
};

/* ── Hardware keyboard matrix (4 rows × 6 columns) ──────────────────────── *
 * Row selected by 74145 decoder (PB1-PB4 of the 6530-002): decoder values 0-3 = rows.
 * Columns read on PA0-PA5 (active-low when key pressed).
 *
 *        PA0      PA1      PA2      PA3      PA4       PA5
 * Row 0:  0        1        2        3        C         D
 * Row 1:  4        5        6        7        E         F
 * Row 2:  8        9        A        B        +        (nc)
 * Row 3: AD       DA       GO       ST       PC        RS
 */
static const uint32_t hw_keymap[4][6] = {
    { KIM1_ACT_0,  KIM1_ACT_1,  KIM1_ACT_2,  KIM1_ACT_3,  KIM1_ACT_C,    KIM1_ACT_D  },
    { KIM1_ACT_4,  KIM1_ACT_5,  KIM1_ACT_6,  KIM1_ACT_7,  KIM1_ACT_E,    KIM1_ACT_F  },
    { KIM1_ACT_8,  KIM1_ACT_9,  KIM1_ACT_A,  KIM1_ACT_B,  KIM1_ACT_PLUS, 0           },
    { KIM1_ACT_AD, KIM1_ACT_DA, KIM1_ACT_GO, KIM1_ACT_ST, KIM1_ACT_PC,   KIM1_ACT_RS },
};

/* ── The board's wiring: keypad and LEDs on the 6530-002's ports ────────── */

/* The 6530s' IRQ outputs are wired-OR onto the CPU's IRQ (lines: see
 * "The core machine"). */

/* 6530-002 port A: the keypad's columns (PA0-PA5, active low) for the row
 * the 74145 decoder selects from PB1-PB4 (values 0-3); PA7 is the TTY's
 * break line, high when idle. */
static uint8_t kim1_keypad_read(void *ud) {
    Kim1State *s = ud;
    uint8_t in = 0xFFu;
    int dec = (s->rriot_002->pb >> 1) & 0x0F;
    if (dec <= 3) {
        for (int col = 0; col < 6; col++) {
            uint32_t bit = hw_keymap[dec][col];
            if (bit && (s->keypad_held & bit))
                in &= (uint8_t)~(1u << col);
        }
    }
    return in;
}

/* Port B inputs read low on both chips. */
static uint8_t kim1_rriot_pb_read(void *ud) {
    (void)ud;
    return 0;
}

/* 6530-002 PA: segment data for the digit PB1-PB4 selects through the
 * 74145 (values 4-9 are LEDs 1-6). */
static void kim1_segments_write(void *ud, uint8_t val) {
    Kim1State *s = ud;
    int dec = (s->rriot_002->pb >> 1) & 0x0F;
    if (dec >= 4 && dec <= 9) {
        s->seg_cache[dec - 4] = val;
        s->display_dirty = true;
    }
}
/* 6530-002 PB: a new digit selected latches the current PA into it. */
static void kim1_digit_select(void *ud, uint8_t val) {
    Kim1State *s = ud;
    int dec = (val >> 1) & 0x0F;
    if (dec >= 4 && dec <= 9) {
        s->seg_cache[dec - 4] = s->rriot_002->pa;
        s->display_dirty = true;
    }
}

/* The 6530 RAM at $1780-$17FF: -003's at $1780, -002's at $17C0. */
static uint8_t *kim1_rriot_ram(Kim1State *s, uint16_t a) {
    return a < 0x17C0u ? &s->rriot_003->ram[a - 0x1780u]
                       : &s->rriot_002->ram[a - 0x17C0u];
}

/* ── 6530 RRIOT reset state ─────────────────────────────────────────────── */

void kim1_reset_rriots(Kim1State *s) {
    s->keypad_prev = 0;
    s->kim_key_pending = false;
    s->kim_key_number = 0x15u;
    s->kim_address_mode = true;
    s->kim_panel_addr = 0x0000u;
    s->kim_saved_pc = 0x0000u;
    s->kim_running_user = false;

    s->rriot_003->read_pb = kim1_rriot_pb_read;
    s->rriot_003->ud = s;
    s->rriot_002->read_pa = kim1_keypad_read;
    s->rriot_002->read_pb = kim1_rriot_pb_read;
    s->rriot_002->write_pa = kim1_segments_write;
    s->rriot_002->write_pb = kim1_digit_select;
    s->rriot_002->ud = s;
    m6530_reset(s->rriot_003);
    m6530_reset(s->rriot_002);

    /* The monitor's setup runs as traps, so leave the chips as it would:
     * 6530-002 PB0=1 (TTY idle high) with PB0-PB5 outputs.  Both timer
     * flags start set, so the monitor's first BIT $1747 spin exits instead
     * of waiting for a timer that hasn't been started. */
    s->rriot_002->pb = 0x01u;
    s->rriot_002->ddrb = 0x3Fu;
    s->rriot_003->irq_flag = true;
    s->rriot_002->irq_flag = true;   /* (not loaded through C-F: no IRQ) */
    kim1_panel_refresh(s);
}

/* ── Memory callbacks ────────────────────────────────────────────────────── */

#define KIM1_HZ        1000000u   /* the CPU's clock */
#define KIM1_FRAME_HZ  60u        /* host frames */

/* ── The core machine (stage M4) ─────────────────────────────────────────────
 * board (kim1-board): the 1 KB RAM, the ROMs, expansion RAM, the display's
 * segments and the panel's high-level monitor state; cpu (mos6502): the
 * CPU and the machine's executor at 1 MHz; riot003, riot002 (m6530): the
 * two RRIOTs, their irqs wire-ORed onto the CPU's; the board's "nmi" line
 * (the ST key) to the CPU's.
 * The bus, "program" (16 bits).  The RRIOTs and ROM decode A12-A0 only, so
 * in every 8K block, at priority 2: -003's I/O at +$1700, -002's at +$1740,
 * their RAM at +$1780 and +$17C0, and the ROM page at +$1800 (a handler:
 * the reads carry the monitor's traps, the writes are dropped).  Expansion
 * RAM ($0400 up, all 16 bits) at priority 1; the 1 KB RAM at $0000 and,
 * at priority 0 under expansion RAM, at the start of every other 8K block.
 * Anything else reads $00. */
typedef struct Kim1Core {
    GemuMachine *machine;
    GemuDevice  *board, *cpu, *riot003, *riot002;
    GemuSpace   *bus;
    GemuSpaceCache       cache;
    GemuLine    *nmi;
    GemuScreen  *screen;
} Kim1Core;

/* To the window, unless it shows this already: colour indices where it
 * takes them, ARGB (the core screen) otherwise. */
void kim1_present(Kim1State *s) {
    if (s->shown_valid && s->shown_keys == s->keypad_held &&
        !memcmp(s->shown_segs, s->seg_cache, sizeof s->shown_segs))
        return;
    if (gemu_display_can_render_indexed(s->display)) {
        kim1_render_fb(s);
        gemu_display_render_indexed(s->display, s->px, kim1_pal, 0xFFu,
                                    KIM1_FB_WIDTH, KIM1_FB_HEIGHT);
    } else {
        const GemuBitmap *b = gemu_screen_render(s->core->screen);
        gemu_display_render(s->display, b->pix, b->width, b->height);
    }
    memcpy(s->shown_segs, s->seg_cache, sizeof s->shown_segs);
    s->shown_keys = s->keypad_held;
    s->shown_valid = true;
}

uint8_t kim1_mem_read(uint16_t addr, void *ud) {
    Kim1State *s = ud;
    gemu_monitor_check_read(s->monitor, addr);
    return gemu_space_cache_read8(&s->core->cache, addr);
}

/* The ROM page ($1800-$1FFF in every 8K block): the 6530s' ROMs, with the
 * monitor's routines trapped as the CPU reads their first bytes
 * (kim1_rom_trap(), kim1/kim1_mon.c). */
static uint8_t kim1_rom_r8(void *ud, uint64_t off) {
    Kim1State *s = ud;
    uint16_t a = (uint16_t)(0x1800u + off);
    if (kim1_rom_trap(s, a))
        return 0xEAu;      /* a NOP: the trap set PC */
    if (a < 0x1C00u) return s->rom_003[a - 0x1800u];
    return s->rom_002[a - 0x1C00u];
}
static void kim1_rom_w8(void *ud, uint64_t off, uint8_t val) { (void)ud; (void)off; (void)val; }
static bool kim1_rom_peek(void *ud, uint64_t off, uint8_t *v) {
    const Kim1State *s = ud;
    *v = off < 0x400u ? s->rom_003[off] : s->rom_002[off - 0x400u];
    return true;
}
static const GemuHandlers kim1_rom_handlers = { .r8 = kim1_rom_r8, .w8 = kim1_rom_w8,
                                               .peek8 = kim1_rom_peek };

static bool kim1_bus_build(Kim1State *s) {
    Kim1Core *c = s->core;
    if (!(c->bus = gemu_space_new(c->machine, "program", 16, 8, GEMU_LITTLE_ENDIAN)))
        return false;
    c->cache.space = c->bus;
    gemu_space_set_unmapped(c->bus, 0, NULL, NULL, NULL);
    bool ok = true;
    for (uint32_t base = 0; base < 0x10000u && ok; base += 0x2000u) {
        ok = gemu_space_map(c->bus, base + 0x1700u, 0x40, &gemu_m6530_io, c->riot003, 2, 0) &&
             gemu_space_map(c->bus, base + 0x1740u, 0x40, &gemu_m6530_io, c->riot002, 2, 0) &&
             gemu_space_map_ram(c->bus, base + 0x1780u, 0x40, s->rriot_003->ram, 0, 2) &&
             gemu_space_map_ram(c->bus, base + 0x17C0u, 0x40, s->rriot_002->ram, 0, 2) &&
             gemu_space_map(c->bus, base + 0x1800u, 0x800, &kim1_rom_handlers, s, 2, 0) &&
             gemu_space_map_ram(c->bus, base, 0x400, s->ram, 0, base ? 0 : 2);
    }
    if (ok && s->ext_ram)
        ok = gemu_space_map_ram(c->bus, 0x0400u, s->ext_ram_top - 0x0400u, s->ext_ram, 0, 1) != NULL;
    return ok;
}

void kim1_mem_write(uint16_t addr, uint8_t val, void *ud) {
    Kim1State *s = ud;
    gemu_monitor_check_write(s->monitor, addr);
    gemu_space_cache_write8(&s->core->cache, addr, val);
}

/* ── Monitor ─────────────────────────────────────────────────────────────── */

/* Memory view, decoded like kim1_mem_read() but side-effect free: board RAM
 * (and its mirrors), expansion RAM, 6530 RAM and ROM.  The 6530 RRIOT I/O
 * and timer registers ($1700-$177F and mirrors) return false, and the
 * monitor-ROM trap addresses read as their plain ROM bytes. */
static bool kim1_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    Kim1State *s = ud;
    if (addr > 0xFFFF) return false;
    uint16_t a = (uint16_t)(addr & 0x1FFFu);
    if (a >= KIM1_U2_BASE && a < KIM1_U2_BASE + 0x0080u) return false;
    if (a >= 0x1780u && a < 0x1800u) { *val = *kim1_rriot_ram(s, a); return true; }
    if (a >= 0x1800u) {
        *val = a < 0x1C00u ? s->rom_003[a - 0x1800u] : s->rom_002[a - 0x1C00u];
        return true;
    }
    if (addr < 0x0400u) { *val = s->ram[addr]; return true; }
    if (s->ext_ram && addr < s->ext_ram_top) { *val = s->ext_ram[addr - 0x0400u]; return true; }
    if (a < 0x0400u) { *val = s->ram[a]; return true; }
    return false;
}

/* Writes go to RAM only (board, expansion, 6530 RAM); not ROM or I/O. */
static bool kim1_mon_write(void *ud, uint64_t addr, uint8_t val) {
    Kim1State *s = ud;
    if (addr > 0xFFFF) return false;
    uint16_t a = (uint16_t)(addr & 0x1FFFu);
    if (a >= KIM1_U2_BASE && a < KIM1_U2_BASE + 0x0080u) return false;
    if (a >= 0x1780u && a < 0x1800u) { *kim1_rriot_ram(s, a) = val; return true; }
    if (a >= 0x1800u) return false;
    if (addr < 0x0400u) { s->ram[addr] = val; return true; }
    if (s->ext_ram && addr < s->ext_ram_top) { s->ext_ram[addr - 0x0400u] = val; return true; }
    if (a < 0x0400u) { s->ram[a] = val; return true; }
    return false;
}

static void kim1_mon_cpu_state(void *ud, char *buf, size_t len) {
    const Kim1State *s = ud;
    mos6502_format_state(s->cpu, buf, len);
}

static GemuMonCmd kim1_cmd_hexeditor(GemuMonitor *mon, const char *args, void *ud) {
    Kim1State *s = ud;
    (void)args;
    if (!s->hex_editor) {
        gemu_monitor_printf(mon, "hexeditor: not available with this display\n");
        return GEMU_MON_NONE;
    }
    kim1_hex_toggle(s);
    return GEMU_MON_NONE;
}

/* ── ROM loading ─────────────────────────────────────────────────────────── */

static bool load_rom_file(const char *path, uint8_t *dest, size_t expected,
                           const char *label) {
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "gemu-kim1: cannot find '%s' (%s)\n", path, label);
        return false;
    }
    if ((size_t)st.st_size != expected) {
        fprintf(stderr, "gemu-kim1: '%s' is %ld bytes, expected %zu (%s)\n",
                path, (long)st.st_size, expected, label);
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "gemu-kim1: cannot open '%s'\n", path);
        return false;
    }
    if (fread(dest, 1, expected, f) != expected) {
        fprintf(stderr, "gemu-kim1: short read on '%s'\n", path);
        fclose(f);
        return false;
    }
    fclose(f);
    return true;
}

static bool load_roms(Kim1State *s) {
    if (s->cfg->n_roms < 2) {
        fprintf(stderr, "gemu-kim1: need both 6530-002.bin and 6530-003.bin\n"
                        "  Use: -rom 0x1800:6530-003.bin -rom 0x1C00:6530-002.bin\n"
                        "  Or point at ROM directory: -rom /path/to/kim1/roms/\n");
        return false;
    }

    bool got_002 = false, got_003 = false;
    for (int i = 0; i < s->cfg->n_roms; i++) {
        uint32_t addr = s->cfg->roms[i].addr & 0xFFFFu;
        const char *path = s->cfg->roms[i].path;

        /* the 6530-003 (tape) at $1800, the 6530-002 (the monitor, with
         * the vectors) at $1C00 */
        if (addr == 0x1800u) {
            if (!load_rom_file(path, s->rom_003, 1024, "6530-003"))
                return false;
            got_003 = true;
            printf("gemu-kim1: 6530-003 loaded @ $1800 <- %s\n", path);
            gemu_monitor_register_rom(s->monitor, 0x1800u, 1024, path);
        } else if (addr == 0x1C00u) {
            if (!load_rom_file(path, s->rom_002, 1024, "6530-002"))
                return false;
            got_002 = true;
            printf("gemu-kim1: 6530-002 loaded @ $1C00 <- %s\n", path);
            gemu_monitor_register_rom(s->monitor, 0x1C00u, 1024, path);
        }
    }

    if (!got_003) fprintf(stderr, "gemu-kim1: missing 6530-003.bin at $1800\n");
    if (!got_002) fprintf(stderr, "gemu-kim1: missing 6530-002.bin at $1C00\n");
    if (!got_002 || !got_003) return false;

    gemu_monitor_register_rom(s->monitor, 0xFC00u, 1024, "6530-002 (vector mirror)");
    return true;
}

/* ── The core machine's devices, state, executor and screen (stage M4) ── */

static void kim1_board_describe(GemuDevice *d, char *buf, size_t len) {
    const Kim1State *s = *(Kim1State **)d->priv;
    snprintf(buf, len, "1 KB RAM%s; display %02X %02X %02X %02X %02X %02X\n"
             "panel: %s mode, address %04X%s%s",
             s->ext_ram ? " + expansion" : "",
             s->seg_cache[0], s->seg_cache[1], s->seg_cache[2], s->seg_cache[3],
             s->seg_cache[4], s->seg_cache[5],
             s->kim_address_mode ? "address" : "data", s->kim_panel_addr,
             s->kim_key_pending ? ", a key waiting" : "",
             s->kim_running_user ? ", running a program" : "");
}

static const GemuDeviceType kim1_board_type = {
    .name = "kim1-board", .desc = "KIM-1 board (RAM, ROM, LED display, keypad)",
    .size = sizeof(Kim1State *), .describe = kim1_board_describe,
};

#define B(field) ok &= GEMU_STATE_MEMBER(d, "", s, field)
/* The board's state: the RAM, the display's segments, the panel's
 * high-level monitor (key, mode, address, the program's PC), expansion RAM.
 * Not saved: the ROMs (loaded; WozMon patched in), the host's keys this
 * frame, the frame buffer (drawn from the rest). */
static bool kim1_board_state(Kim1State *s, GemuDevice *d) {
    bool ok = true;
    B(ram); B(seg_cache);
    B(kim_key_pending); B(kim_key_number); B(kim_address_mode); B(kim_panel_addr);
    B(kim_saved_pc); B(kim_running_user);
    if (s->ext_ram) ok &= gemu_state_add(d, "ext_ram", s->ext_ram, 1, s->ext_ram_top - 0x0400u);
    return ok;
}
#undef B

static void kim1_step_insn(Kim1State *s);
static bool kim1_stop_before(void *ud) {
    Kim1State *s = ud;
    return gemu_monitor_check_exec(s->monitor, s->cpu->PC);
}
static void kim1_insn(void *ud) { kim1_step_insn(ud); }
static bool kim1_stop_after(void *ud) {
    return gemu_monitor_is_paused(((Kim1State *)ud)->monitor);
}
static uint64_t kim1_cycles(void *ud) { return ((Kim1State *)ud)->cpu->cycle_count; }

/* The panel as a core screen (board's "screen", 520x960): the LED digits
 * and the keypad, drawn when the screen is rendered. */
static void kim1_screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip) {
    Kim1State *s = ud;
    const uint32_t *fb = kim1_fb(s);
    for (int y = clip->y0; y < clip->y1; y++)
        memcpy(bmp->pix + (size_t)y * (size_t)bmp->stride, fb + (size_t)y * KIM1_FB_WIDTH,
               KIM1_FB_WIDTH * sizeof(uint32_t));
}

static bool kim1_screendump(void *ud, const char *path) {
    Kim1State *s = ud;
    const GemuBitmap *b = gemu_screen_render(s->core->screen);
    (void)b;   /* the update drew s->fb, the same pixels */
    return gemu_screendump_argb(path, kim1_fb(s), KIM1_FB_WIDTH, KIM1_FB_HEIGHT);
}

static bool kim1_core_build(Kim1State *s) {
    Kim1Core *c = s->core = calloc(1, sizeof *c);
    if (!c || !(c->machine = gemu_machine_new("kim1")))
        return false;
    /* -M settings: to the parts the XML marks settings="yes" (stage H2) */
    if (!gemu_machine_set_settings(c->machine, s->cfg->machine_opts))
        return false;
    char cpu_opts[32];
    gemu_mos6502_variant_opts(cpu_opts, sizeof cpu_opts, s->cfg->cpu);
    bool ok = (c->board = gemu_device_add(c->machine, &kim1_board_type, "board", NULL, NULL)) &&
              (c->cpu = gemu_device_add(c->machine, &gemu_mos6502_type, "cpu", NULL, cpu_opts)) &&
              (c->riot003 = gemu_device_add(c->machine, &gemu_m6530_type, "riot003", NULL, NULL)) &&
              (c->riot002 = gemu_device_add(c->machine, &gemu_m6530_type, "riot002", NULL, NULL));
    if (ok) {
        *(Kim1State **)c->board->priv = s;
        ok = kim1_board_state(s, c->board);
    }
    if (!ok) {
        fprintf(stderr, "gemu-kim1: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    bool inited = gemu_machine_init(c->machine);
    if (inited) {
        s->cpu = gemu_mos6502(c->cpu);
        s->rriot_003 = gemu_m6530(c->riot003);
        s->rriot_002 = gemu_m6530(c->riot002);
        s->cpu->mem_read  = kim1_mem_read;
        s->cpu->mem_write = kim1_mem_write;
        s->cpu->mem_ud    = s;
        gemu_m6530_set_cycles(c->riot003, kim1_cycles, s);
        gemu_m6530_set_cycles(c->riot002, kim1_cycles, s);
    }
    GemuCpuHooks h = { .stop_before = kim1_stop_before, .step = kim1_insn,
                           .stop_after = kim1_stop_after, .ud = s };
    ok = inited && kim1_bus_build(s) &&
         gemu_line_connect(gemu_line_find_out(c->riot003, "irq"), c->cpu, "irq", 0) &&
         gemu_line_connect(gemu_line_find_out(c->riot002, "irq"), c->cpu, "irq", 0) &&
         (c->nmi = gemu_line_out(c->board, "nmi")) && gemu_line_connect(c->nmi, c->cpu, "nmi", 0) &&
         gemu_mos6502_exec(c->cpu, KIM1_HZ, &h) &&
         (c->screen = gemu_screen_new(c->board, "screen")) &&
         gemu_screen_set_size(c->screen, KIM1_FB_WIDTH, KIM1_FB_HEIGHT);
    if (ok)
        gemu_screen_set_update(c->screen, kim1_screen_update, s);
    if (!ok || !gemu_machine_start(c->machine)) {
        fprintf(stderr, "gemu-kim1: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    gemu_monitor_attach_machine(s->monitor, c->machine, "program");
    return true;
}

void kim1_nmi(Kim1State *s) { gemu_line_pulse(s->core->nmi); }

static void kim1_core_free(Kim1State *s) {
    if (!s->core) return;
    gemu_machine_free(s->core->machine);
    free(s->core);
    s->core = NULL;
}

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

Kim1State *kim1_create(const MosConfig *cfg) {
    Kim1State *s = calloc(1, sizeof(*s));
    if (!s) return NULL;

    s->cfg        = cfg;
    s->has_keypad = true;  /* always show visual keypad; it's the primary UI */
    s->monitor    = gemu_monitor_create();
    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = kim1_mon_read, .write = kim1_mon_write, .ud = s,
        .addr_bits = 16, .big_endian = false });
    gemu_monitor_set_cpu_state_cb(s->monitor, kim1_mon_cpu_state, s);
    gemu_monitor_bind(s->monitor, "hexeditor", kim1_cmd_hexeditor, s);

    if (!load_roms(s)) {
        gemu_monitor_destroy(s->monitor);
        free(s);
        return NULL;
    }

    if (cfg->want_wozmon) {
        /* Patch EWoz KIM monitor (WozMon) into unused tail of the 6530-003 ROM ($1800) */
        const uint32_t off = WOZMON_LOAD_ADDR - 0x1800u; /* = 0x2A0 = 672 */
        if (off + WOZMON_SIZE <= sizeof(s->rom_003)) {
            memcpy(s->rom_003 + off, wozmon_rom, WOZMON_SIZE);
            printf("gemu-kim1: wozmon patched into 6530-003 @ $%04X\n",
                   WOZMON_LOAD_ADDR);
        } else {
            fprintf(stderr, "gemu-kim1: wozmon does not fit in 6530-003 ROM\n");
        }
    }

    if (gemu_display_wanted(cfg->display_type)) {
        GemuDisplayGtkExtras gtk_extras = {
            .monitor       = s->monitor,
            .hex_toggle_cb = kim1_hex_toggle,
            .hex_toggle_ud = s,
        };
        s->display = gemu_display_create(cfg->display_type,
            &(GemuDisplayConfig){
                .fb_width    = KIM1_FB_WIDTH,
                .fb_height   = KIM1_FB_HEIGHT,
                .scale       = cfg->display_scale,
                /* the panel's natural size, unless -scale was given */
                .window_width  = cfg->display_scale ? 0 : KIM1_PRESENT_WIDTH,
                .window_height = cfg->display_scale ? 0 : KIM1_PRESENT_HEIGHT,
                .renderer    = cfg->display_renderer,
                .actions     = kim1_actions,
                .n_actions   = KIM1_NUM_ACTIONS,
                .ini_section = "kim-keypad",
                .no_rebind   = true,
                .gtk         = &gtk_extras,
            });
        if (!s->display)
            fprintf(stderr, "gemu-kim1: failed to create display window\n");
        else
            gemu_monitor_set_input_reset_cb(s->monitor,
                                            gemu_display_reset_input_bindings_ud,
                                            s->display);
    }

    /* Expansion RAM: covers $0400–(mem_size-1), $2000+ without KIM-1 mirroring */
    if (cfg->mem_size > 0x0400u) {
        uint32_t top = cfg->mem_size < 0x10000u ? cfg->mem_size : 0xFFFFu;
        s->ext_ram = calloc(1, top - 0x0400u);
        if (s->ext_ram) {
            s->ext_ram_top = top;
            printf("gemu-kim1: expansion RAM %u KB ($0400-$%04X)\n",
                   (top - 0x0400u) / 1024u, top - 1u);
        }
    }

    if (!kim1_core_build(s)) {
        kim1_destroy(s);
        return NULL;
    }
    gemu_monitor_set_screendump_cb(s->monitor, kim1_screendump, s);

    {   /* for the display in use (none with -display none or curses) */
        HexRegion kim1_regions[6] = {
            { "RAM ($0000-$03FF)",      s->ram,      sizeof(s->ram),      false, 0x0000u },
            { "6530-003 RAM ($1780)",   s->rriot_003->ram, sizeof(s->rriot_003->ram), false, 0x1780u },
            { "6530-002 RAM ($17C0)",   s->rriot_002->ram, sizeof(s->rriot_002->ram), false, 0x17C0u },
            { "ROM 6530-003 ($1800)",   s->rom_003,  sizeof(s->rom_003),  true,  0x1800u },
            { "ROM 6530-002 ($1C00)",   s->rom_002,  sizeof(s->rom_002),  true,  0x1C00u },
        };
        int n_regions = 5;
        if (s->ext_ram) {
            /* Cap the hex editor's view of expansion RAM to 4 KB - plenty
             * for hand-scrolling, and keeps startup allocation bounded. */
            size_t hex_sz = s->ext_ram_top - 0x0400u;
            if (hex_sz > 4096u) hex_sz = 4096u;
            kim1_regions[n_regions++] = (HexRegion){
                "Expansion RAM ($0400+)", s->ext_ram, hex_sz, false, 0x0400u
            };
        }
        s->hex_editor = hex_editor_create(cfg->display_type, kim1_regions, n_regions);
    }

    kim1_reset_rriots(s);
    s->serial = cfg->serial;
    s->display_dirty = true;

    mos6502_reset(s->cpu);
    if (cfg->has_start_addr)
        s->cpu->PC = cfg->start_addr;
    return s;
}

void kim1_destroy(Kim1State *s) {
    kim1_core_free(s);
    hex_editor_destroy(s->hex_editor);
    gemu_display_destroy(s->display);
    gemu_monitor_destroy(s->monitor);
    free(s->ext_ram);
    free(s);
}

/* ── Run loop ────────────────────────────────────────────────────────────── */


/* Execute one CPU instruction and advance the RRIOT timers with it. */
static void kim1_step_insn(Kim1State *s) {
    mos6502_step(s->cpu);
    gemu_m6530_tick(s->core->riot003);
    gemu_m6530_tick(s->core->riot002);
}

/* The run loop's hooks (gemu/run.h). */
static void run_reset(void *ud) {
    Kim1State *s = ud;
    mos6502_reset(s->cpu);
    kim1_reset_rriots(s);
}

static void run_step(void *ud, uint32_t n) {
    for (; n; n--)
        kim1_step_insn(ud);
}

void kim1_run(Kim1State *s, const MosConfig *cfg) {
    GemuMachine *m = s->core->machine;
    const GemuRunLoop l = {
        .machine = m, .monitor = s->monitor, .display = s->display, .ud = s,
        .no_shutdown = cfg->no_shutdown, .idle_ms = 1000u / KIM1_FRAME_HZ,
        .reset = run_reset, .step = run_step,
    };
    gemu_monitor_start(s->monitor);
    for (;;) {
        /* Serial terminal must poll first: it batch-collects SDL events and
         * pushes non-terminal events back so gemu_display_poll sees them. */
        if (s->serial) {
            s->serial->poll(s->serial->ud);
            if (s->serial->should_quit(s->serial->ud)) break;
        }

        s->keypad_held = 0;
        uint32_t held;
        if (!gemu_run_display(&l, &held)) break;
        if (s->display) {
            held |= kim1_pointer_key(s);
            uint32_t raw_pressed = 0;
            uint32_t cp;
            while ((cp = gemu_display_pop_raw_key(s->display)) != 0)
                raw_pressed |= kim1_raw_key_to_action(cp);
            /* Drain chars forwarded by the terminal (SDL_TEXTINPUT events that
             * could not be pushed back via SDL_PushEvent on SDL3-compat). */
            if (s->serial && s->serial->pop_forwarded)
                while ((cp = s->serial->pop_forwarded(s->serial->ud)) != 0)
                    raw_pressed |= kim1_raw_key_to_action(cp);
            if (held != s->keypad_held) s->display_dirty = true;
            s->keypad_held = held;
            kim1_queue_keypress(s, (held & ~s->keypad_prev) | raw_pressed);
            s->keypad_prev = held;
        }

        if (!gemu_run_monitor(&l)) break;
        bool paused = gemu_monitor_is_paused(s->monitor);
        gemu_display_set_paused(s->display, paused);

        if (!paused) {   /* 1/60 s of machine time (the cpu device's executor) */
            gemu_machine_run_until(m, gemu_machine_time(m) + GEMU_SEC(1) / KIM1_FRAME_HZ);
            gemu_screen_frame_begin(s->core->screen);
        }
        if (s->display && s->display_dirty) {
            s->display_dirty = false;
            kim1_present(s);
        }
        hex_editor_refresh(s->hex_editor);
        gemu_run_pace(&l, paused);
    }

    printf("gemu-kim1: %llu cycles, %llu instructions\n",
           (unsigned long long)s->cpu->cycle_count,
           (unsigned long long)s->cpu->insn_count);
    gemu_monitor_stop(s->monitor);
}
