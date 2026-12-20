/*
 * Atari 400 machine - see hardware/mos/atari400.h for the memory map and the
 * modelling scope of each chip.
 */
#include "atari400.h"
#include "gemu/screendump.h"
#include "antic_state.h"
#include "pokey_state.h"
#include "controller/pia6821_state.h"
#include "mos6502_state.h"
#include "gemu/dev/device.h"
#include "gemu/dev/option.h"
#include "gemu/dev/state.h"
#include "gemu/dev/line.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"
#include "gemu/util.h"
#include <inttypes.h>
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gemu/run.h"

/* ── Input action table ─────────────────────────────────────────────────── */

static const GemuActionDef a400_actions[A400_NUM_ACTIONS] = {
    { "p1_up",    GEMU_ACTION(A400_ACT_UP),     "Up" },
    { "p1_down",  GEMU_ACTION(A400_ACT_DOWN),   "Down" },
    { "p1_left",  GEMU_ACTION(A400_ACT_LEFT),   "Left" },
    { "p1_right", GEMU_ACTION(A400_ACT_RIGHT),  "Right" },
    { "p1_fire",  GEMU_ACTION(A400_ACT_FIRE),   "Left Alt" },
    { "start",    GEMU_ACTION(A400_ACT_START),  "F2" },
    { "select",   GEMU_ACTION(A400_ACT_SELECT), "F3" },
    { "option",   GEMU_ACTION(A400_ACT_OPTION), "F4" },
    { "break",    GEMU_ACTION(A400_ACT_BREAK),  "F7" },
};

/* ── Keyboard: host character → POKEY scan code ─────────────────────────── */

/* 6-bit scan code | 0x40 (shift) | 0x80 (ctrl); 0xFF = no mapping.
 * Layout per the Atari 400/800 keyboard matrix (OS listings, appendix). */
static uint8_t a400_char_to_code(uint32_t cp) {
    static const struct { uint8_t ch; uint8_t code; } tab[] = {
        {'l',0x00},{'j',0x01},{';',0x02},{'k',0x05},{'+',0x06},{'*',0x07},
        {'o',0x08},{'p',0x0A},{'u',0x0B},{'\r',0x0C},{'i',0x0D},{'-',0x0E},
        {'=',0x0F},{'v',0x10},{'c',0x12},{'b',0x15},{'x',0x16},{'z',0x17},
        {'4',0x18},{'3',0x1A},{'6',0x1B},{0x1B,0x1C},{'5',0x1D},{'2',0x1E},
        {'1',0x1F},{',',0x20},{' ',0x21},{'.',0x22},{'n',0x23},{'m',0x25},
        {'/',0x26},{'r',0x28},{'e',0x2A},{'y',0x2B},{'\t',0x2C},{'t',0x2D},
        {'w',0x2E},{'q',0x2F},{'9',0x30},{'0',0x32},{'7',0x33},{'\b',0x34},
        {'8',0x35},{'<',0x36},{'>',0x37},{'f',0x38},{'h',0x39},{'d',0x3A},
        {'g',0x3D},{'s',0x3E},{'a',0x3F},
        /* shifted symbols, Atari layout */
        {'!',0x5F},{'"',0x5E},{'#',0x5A},{'$',0x58},{'%',0x5D},{'&',0x5B},
        {'\'',0x73},{'@',0x75},{'(',0x70},{')',0x72},{':',0x42},{'\\',0x46},
        {'^',0x47},{'_',0x4E},{'|',0x4F},{'?',0x66},{'[',0x60},{']',0x62},
    };
    if (cp == 0x7F) cp = '\b';
    if (cp >= 'A' && cp <= 'Z')          /* uppercase = shift + letter */
        return (uint8_t)(a400_char_to_code(cp - 'A' + 'a') | 0x40u);
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
        if (tab[i].ch == cp) return tab[i].code;
    return 0xFF;
}

static void a400_queue_key(Atari400State *s, uint8_t code) {
    int next = (s->keyq_tail + 1) % A400_KEYQ_LEN;
    if (next == s->keyq_head) return;    /* queue full - drop */
    s->keyq[s->keyq_tail] = code;
    s->keyq_tail = next;
}

static void a400_queue_char(Atari400State *s, uint32_t cp) {
    uint8_t code = a400_char_to_code(cp);
    if (code != 0xFF) a400_queue_key(s, code);
}

/* Pace queued keys: press for 3 frames, release, 2 frames gap.  The OS
 * keyboard IRQ handler has its own debounce (KEYDEL) that eats keys
 * arriving faster than this. */
static void a400_key_pump(Atari400State *s) {
    if (s->key_hold_frames > 0) {
        if (--s->key_hold_frames == 0) {
            pokey_key_up(&s->pokey);
            s->key_gap_frames = 2;
        }
        return;
    }
    if (s->key_gap_frames > 0) { s->key_gap_frames--; return; }
    if (s->keyq_head == s->keyq_tail) return;
    pokey_key_down(&s->pokey, s->keyq[s->keyq_head]);
    s->keyq_head = (s->keyq_head + 1) % A400_KEYQ_LEN;
    s->key_hold_frames = 3;
}

/* Ctrl+arrow = Atari cursor movement (ctrl + -, =, +, *). */
static void a400_poll_cursor_keys(Atari400State *s) {
    static const char *names[4] = { "Up", "Down", "Left", "Right" };
    static const uint8_t codes[4] = { 0x8E, 0x8F, 0x86, 0x87 };
    if (!s->display) return;
    bool ctrl = gemu_display_is_key_held(s->display, "Left Ctrl") ||
                gemu_display_is_key_held(s->display, "Right Ctrl");
    for (int i = 0; i < 4; i++) {
        bool held = gemu_display_is_key_held(s->display, names[i]);
        if (held && !s->prev_arrow[i] && ctrl)
            a400_queue_key(s, codes[i]);
        s->prev_arrow[i] = held;
    }
}

/* ── PIA / GTIA input callbacks ─────────────────────────────────────────── */

static uint8_t a400_pia_read_pa(void *ud) {
    Atari400State *s = ud;
    uint8_t v = 0xFF;                     /* directions active low */
    if (s->held_actions & GEMU_ACTION(A400_ACT_UP))    v &= (uint8_t)~0x01;
    if (s->held_actions & GEMU_ACTION(A400_ACT_DOWN))  v &= (uint8_t)~0x02;
    if (s->held_actions & GEMU_ACTION(A400_ACT_LEFT))  v &= (uint8_t)~0x04;
    if (s->held_actions & GEMU_ACTION(A400_ACT_RIGHT)) v &= (uint8_t)~0x08;
    return v;
}

static uint8_t a400_pia_read_pb(void *ud) {
    (void)ud;
    return 0xFF;                          /* sticks 3/4 absent */
}

static uint8_t a400_consol(const Atari400State *s) {
    uint8_t v = 0x07;                     /* active low, none pressed */
    if (s->held_actions & GEMU_ACTION(A400_ACT_START))  v &= (uint8_t)~0x01;
    if (s->held_actions & GEMU_ACTION(A400_ACT_SELECT)) v &= (uint8_t)~0x02;
    if (s->held_actions & GEMU_ACTION(A400_ACT_OPTION)) v &= (uint8_t)~0x04;
    return v;
}

/* ── The bus as a core space (stage T2) ──────────────────────────────────────
 * "program", 16 bits:
 *   RAM from $0000 (ram_size); the OS ROM at $D800 (read-only);
 *   GTIA $D000, POKEY $D200, PIA $D300, ANTIC $D400 (WSYNC), CCTL $D500
 *   (the cartridge's banking, a400_cart_cctl()), one page each; the rest of $D000-$D7FF is
 *   unmapped and reads $FF;
 *   at priority 1, Axlon's window on $4000-$7FFF (bank 1-63) and its bank
 *   selects at $0FC0-$0FFF (a write also lands in RAM: the handler has no
 *   read and passes it on) and $CFC0-$CFFF;
 *   at priority 2, the cartridge: its ROM read-only, and a handler that
 *   drops writes, so RAM under it isn't written.
 * a400_maps_sync() points the cartridge and Axlon windows after anything
 * that moves them.  The NMI (ANTIC's VBI) and /IRQ (POKEY) are lines. */
static void a400_maps_sync(Atari400State *s);

static uint8_t bus_gtia_r(void *ud, uint64_t off) {
    Atari400State *s = ud;
    uint8_t trig[4] = { 1, 1, 1, 1 };
    if (s->held_actions & GEMU_ACTION(A400_ACT_FIRE)) trig[0] = 0;
    return gtia_reg_read(&s->antic, (uint8_t)off, a400_consol(s), trig);
}
static void bus_gtia_w(void *ud, uint64_t off, uint8_t v) {
    gtia_reg_write(&((Atari400State *)ud)->antic, (uint8_t)off, v);
}
static uint8_t bus_pokey_r(void *ud, uint64_t off) {
    return pokey_read(&((Atari400State *)ud)->pokey, (uint8_t)off);
}
static void bus_pokey_w(void *ud, uint64_t off, uint8_t v) {
    pokey_write(&((Atari400State *)ud)->pokey, (uint8_t)off, v);
}
static uint8_t bus_pia_r(void *ud, uint64_t off) {
    return pia6821_read(&((Atari400State *)ud)->pia, (unsigned)off & 3u);
}
static void bus_pia_w(void *ud, uint64_t off, uint8_t v) {
    pia6821_write(&((Atari400State *)ud)->pia, (unsigned)off & 3u, v);
}
static uint8_t bus_antic_r(void *ud, uint64_t off) {
    return antic_reg_read(&((Atari400State *)ud)->antic, (uint8_t)off);
}
static void bus_antic_w(void *ud, uint64_t off, uint8_t v) {
    antic_reg_write(&((Atari400State *)ud)->antic, (uint8_t)off, v);
}
/* CCTL: an access, read or write, is the cartridge's to decode */
static uint8_t bus_cctl_r(void *ud, uint64_t off) {
    Atari400State *s = ud;
    if (a400_cart_cctl(&s->cart, (uint8_t)off)) a400_maps_sync(s);
    return 0xFF;
}
static void bus_cctl_w(void *ud, uint64_t off, uint8_t v) {
    (void)v;
    bus_cctl_r(ud, off);
}
static void bus_axlon_lo_w(void *ud, uint64_t off, uint8_t v) {
    Atari400State *s = ud;
    s->ram[0x0FC0u + off] = v;           /* the low selectors are ordinary RAM too */
    s->axlon_bank = v & 0x3Fu;
    a400_maps_sync(s);
}
static void bus_axlon_hi_w(void *ud, uint64_t off, uint8_t v) {
    (void)off;
    Atari400State *s = ud;
    s->axlon_bank = v & 0x3Fu;
    a400_maps_sync(s);
}
static void bus_drop_w(void *ud, uint64_t off, uint8_t v) { (void)ud; (void)off; (void)v; }

static const GemuHandlers bus_gtia   = { .r8 = bus_gtia_r,  .w8 = bus_gtia_w };
static const GemuHandlers bus_pokey  = { .r8 = bus_pokey_r, .w8 = bus_pokey_w };
static const GemuHandlers bus_pia    = { .r8 = bus_pia_r,   .w8 = bus_pia_w };
static const GemuHandlers bus_antic  = { .r8 = bus_antic_r, .w8 = bus_antic_w };
static const GemuHandlers bus_cctl   = { .r8 = bus_cctl_r,  .w8 = bus_cctl_w };
static const GemuHandlers bus_axlon_lo = { .w8 = bus_axlon_lo_w };
static const GemuHandlers bus_axlon_hi = { .w8 = bus_axlon_hi_w };
static const GemuHandlers bus_drop   = { .w8 = bus_drop_w };

typedef struct A400Slot {
    uint8_t     *ram;
    GemuMapping *map;
    uint32_t     off;
    uint8_t      kind;     /* 0 = not looked up, 1 = ram, 2 = map, 3 = the space */
} A400Slot;

/* A400Core: see "The core machine" below. */
static inline A400Slot *a400_slot(Atari400State *s, uint16_t addr, bool write);
static GemuSpace *a400_space(const Atari400State *s);

static uint8_t a400_read(uint16_t addr, void *ud) {
    Atari400State *s = ud;
    A400Slot *sl = a400_slot(s, addr, false);
    if (sl->kind == 1) return sl->ram[addr & 0xFFu];
    if (sl->kind == 2) return sl->map->h.r8(sl->map->ud, sl->off + (addr & 0xFFu));
    return gemu_space_read8(a400_space(s), addr);
}

static void a400_write(uint16_t addr, uint8_t val, void *ud) {
    Atari400State *s = ud;
    A400Slot *sl = a400_slot(s, addr, true);
    if (sl->kind == 1)      sl->ram[addr & 0xFFu] = val;
    else if (sl->kind == 2) sl->map->h.w8(sl->map->ud, sl->off + (addr & 0xFFu), val);
    else                    gemu_space_write8(a400_space(s), addr, val);
}

/* The CPU's own reads and writes: the monitor's watchpoints see these, not
 * ANTIC's DMA or the SIO handler's (a400_read()/a400_write()).  A hit
 * pauses the monitor; the run stops after the instruction. */
static uint8_t a400_cpu_read(uint16_t addr, void *ud) {
    Atari400State *s = ud;
    gemu_monitor_check_read(s->monitor, addr);
    return a400_read(addr, ud);
}

static void a400_cpu_write(uint16_t addr, uint8_t val, void *ud) {
    Atari400State *s = ud;
    gemu_monitor_check_write(s->monitor, addr);
    a400_write(addr, val, ud);
}

/* ── Reset / screendump / monitor commands ──────────────────────────────── */

static void a400_reset(Atari400State *s) {
    antic_reset(&s->antic);
    pokey_init(&s->pokey);
    pia6821_init(&s->pia);
    s->pia.read_pa = a400_pia_read_pa;
    s->pia.read_pb = a400_pia_read_pb;
    s->pia.ud      = s;
    s->axlon_bank = 0;
    a400_cart_reset(&s->cart);
    a400_maps_sync(s);
    s->keyq_head = s->keyq_tail = 0;
    s->key_hold_frames = s->key_gap_frames = 0;
    mos6502_reset(&s->cpu);
    if (s->cfg->has_start_addr) s->cpu.PC = s->cfg->start_addr;
    s->line_end = s->cpu.cycle_count;   /* line 0 (antic_reset()) begins here */
}

static bool a400_screendump(void *ud, const char *path) {
    Atari400State *s = ud;
    if (s->antic.no_argb) antic_refresh_argb(&s->antic);
    return gemu_screendump_argb(path, s->antic.pixels_argb,
                                ANTIC_FB_W, ANTIC_FB_H);
}

static char a400_screen_to_ascii(uint8_t ch) {
    ch &= 0x7Fu;
    if (ch < 0x40) {
        static const char *tab =
            " !\"#$%&'()*+,-./0123456789:;<=>?"
            "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_";
        return tab[ch];
    }
    return ' ';
}

static void a400_render_curses_text(Atari400State *s) {
    uint8_t codes[24 * 40];
    char out[24 * 40];
    antic_text_rows(&s->antic, codes, 24, 40);
    for (size_t i = 0; i < sizeof out; i++) out[i] = a400_screen_to_ascii(codes[i]);
    gemu_display_render_text(s->display, out, 24, 40);
}

/* monitor: sendkey <text>  - queue each character (\n = Return) */
static GemuMonCmd a400_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    Atari400State *s = ud;
    if (!s->cfg->generic_keyboard) {
        gemu_monitor_printf(mon, "sendkey: keyboard device is not attached\n");
        return GEMU_MON_NONE;
    }
    if (!*args) {
        gemu_monitor_printf(mon, "usage: sendkey <text>\n");
        return GEMU_MON_NONE;
    }
    for (const char *p = args; *p; p++)
        a400_queue_char(s, *p == '\n' ? (uint32_t)'\r' : (uint32_t)*p);
    return GEMU_MON_NONE;
}

static void a400_cpu_state(void *ud, char *buf, size_t buf_len) {
    const Atari400State *s = ud;
    snprintf(buf, buf_len,
             "atari400: pc=%04X a=%02X x=%02X y=%02X p=%02X sp=%02X "
             "cycles=%llu insns=%llu frame=%llu line=%d "
             "dmactl=%02X dlist=%04X nmien=%02X nmist=%02X "
             "colpf=%02X,%02X,%02X,%02X colbk=%02X "
             "irqen=%02X irqst=%02X skstat=%02X audf=%02X,%02X,%02X,%02X",
             s->cpu.PC, s->cpu.A, s->cpu.X, s->cpu.Y, s->cpu.P, s->cpu.SP,
             (unsigned long long)s->cpu.cycle_count,
             (unsigned long long)s->cpu.insn_count,
             (unsigned long long)s->frame, s->antic.scanline,
             s->antic.dmactl, s->antic.dlist, s->antic.nmien, s->antic.nmist,
             s->antic.colpf[0], s->antic.colpf[1], s->antic.colpf[2],
             s->antic.colpf[3], s->antic.colbk, s->pokey.irqen,
             (uint8_t)~s->pokey.irq_pending, s->pokey.skstat,
             s->pokey.audf[0], s->pokey.audf[1], s->pokey.audf[2],
             s->pokey.audf[3]);
}

/* Monitor memory view: the bus as the CPU sees it, without side effects
 * (gemu_space_peek8(): RAM, the selected Axlon bank, the cartridge's bank,
 * the OS ROM).  The I/O pages and open bus can't be peeked. */
static bool a400_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    const Atari400State *s = ud;
    return addr <= 0xFFFF && gemu_space_peek8(a400_space(s), addr, val);
}

/* Writes go where the CPU's would land in plain memory (RAM, the selected
 * Axlon bank); ROM, the cartridge, I/O and the Axlon selects return false
 * (no bank-select side effects). */
static bool a400_mon_write(void *ud, uint64_t addr, uint8_t val) {
    Atari400State *s = ud;
    uint64_t avail;
    uint8_t *p = addr <= 0xFFFF ? gemu_space_ptr_run(a400_space(s), addr, true, &avail) : NULL;
    if (!p) return false;
    *p = val;
    return true;
}

/* ── ROM loading ────────────────────────────────────────────────────────── */

static bool a400_load_file_at(Atari400State *s, const char *path, uint32_t addr) {
    size_t sz;
    uint8_t *data = gemu_read_file(path, &sz);
    if (!data) {
        fprintf(stderr, "atari400: cannot read '%s'\n", path);
        return false;
    }
    uint8_t *dst = NULL;
    if (addr >= 0xD800u && addr <= 0x10000u && sz <= 0x10000u - addr)
        dst = s->os_rom + (addr - 0xD800u);
    else if (addr <= ATARI400_RAM_MAX && sz <= ATARI400_RAM_MAX - addr)
        dst = s->ram + addr;
    else
        fprintf(stderr, "atari400: '%s' does not fit at 0x%04X\n", path, addr);
    if (dst) memcpy(dst, data, sz);
    free(data);
    return dst != NULL;
}

static uint32_t a400_installed_ram_size(const Atari400State *s) {
    if (s->cfg->axlon1056) return ATARI400_RAM_MAX;
    uint32_t size = s->cfg->mem_size ? s->cfg->mem_size : 0x4000u;
    return size > ATARI400_RAM_MAX ? ATARI400_RAM_MAX : size;
}

/* ── Removable media slots ──────────────────────────────────────────────── */

static GemuMediaResult a400_cart_media_change(void *ud, const char *arg,
                                              char *err, size_t err_len) {
    Atari400State *s = ud;
    if (!arg || !arg[0]) {
        snprintf(err, err_len, "missing cartridge path");
        return GEMU_MEDIA_ERR;
    }
    if (!a400_cart_load(&s->cart, arg)) {
        snprintf(err, err_len, "failed to load '%s'", arg);
        return GEMU_MEDIA_ERR;
    }
    a400_maps_sync(s);
    return GEMU_MEDIA_OK_RESET;
}

static GemuMediaResult a400_cart_media_eject(void *ud, char *err, size_t err_len) {
    (void)err; (void)err_len;
    Atari400State *s = ud;
    a400_cart_eject(&s->cart);
    a400_maps_sync(s);
    return GEMU_MEDIA_OK_RESET;
}

static void a400_cart_media_status(void *ud, char *buf, size_t buf_len) {
    a400_cart_status(&((const Atari400State *)ud)->cart, buf, buf_len);
}

/* The 810s' trap on the OS's SIO vector (a400_sio.h), on the bus as the
 * SIO handler's own accesses (no watchpoints). */
static bool a400_sio_service(Atari400State *s) {
    const A400SioBus bus = { .read = a400_read, .write = a400_write, .ud = s,
                             .ram_top = s->ram_size };
    return a400_sio_trap(&s->sio, &s->cpu, &bus);
}

/* ── The core machine (stage T) ──────────────────────────────────────────────
 * As the NES's (stage N1): the parts stay where Atari400State keeps them;
 * each device describes its part and registers its state.  board: RAM, the
 * WSYNC hold, the keyboard queue and the frame count; cpu; antic (ANTIC and
 * GTIA, modelled as one); pokey; pia; cart: the slot and its bank; axlon
 * (-device axlon1056): the banked RAM; fdd (the 810, a high-level trap on
 * the OS's SIO vector, a400_sio.h; no state of its own). */
typedef struct A400Core {
    GemuMachine *machine;
    GemuDevice  *board, *cpu, *antic, *pokey, *pia, *cart, *axlon, *fdd;
    /* T2: the bus, the windows on it, the CPU's cache of its decode */
    GemuSpace   *bus;
    GemuMapping *cart_rom, *cart_drop, *axlon_win;
    uint16_t     cart_lo;              /* the cartridge mappings' range, [lo, hi) */
    uint32_t     cart_hi;
    A400Slot     slot[2][256];         /* reads, writes: per 256-byte page */
    uint64_t     slot_gen;
    const uint8_t *fast_rd[256];       /* plain-memory pages for reads without a call */
    uint8_t      fast_bus;             /* where the CPU's fast reads leave their byte */
    GemuLine    *nmi, *irq;            /* ANTIC's VBI, POKEY's /IRQ */
    GemuLineIn  *cpu_nmi, *cpu_irq;
    /* T3: the 6502 runs the machine (a400_exec_run()) */
    GemuExecutor *exec;
    uint64_t     run_start;            /* cpu.cycle_count when this run began */
    bool         stopped;              /* the last run ended at a breakpoint or a pause */
    bool         frame_done;           /* ... or it finished a frame */
    /* T4: ANTIC's picture */
    GemuScreen  *screen;
} A400Core;

static GemuSpace *a400_space(const Atari400State *s) { return s->core->bus; }

static __attribute__((noinline)) A400Slot *a400_slot_fill(A400Core *c, uint16_t addr, bool write) {
    uint64_t gen = gemu_space_generation(c->bus);
    if (c->slot_gen != gen) {
        memset(c->slot, 0, sizeof c->slot);
        c->slot_gen = gen;
    }
    A400Slot *sl = &c->slot[write][addr >> 8];
    if (!sl->kind) {
        GemuSpaceRun r;
        sl->kind = 3;
        if (gemu_space_run(c->bus, addr & 0xFF00u, write, &r) && r.avail >= 256) {
            if (r.ram) { sl->ram = r.ram; sl->kind = 1; }
            else       { sl->map = r.map; sl->off = (uint32_t)r.off; sl->kind = 2; }
        }
    }
    return sl;
}

/* How the page at addr is served: plain memory, one handler, or neither
 * (the space), looked up (gemu_space_run()) and kept while the space's
 * generation holds. */
static inline A400Slot *a400_slot(Atari400State *s, uint16_t addr, bool write) {
    A400Core *c = s->core;
    A400Slot *sl = &c->slot[write][addr >> 8];
    if (__builtin_expect(!sl->kind || c->slot_gen != gemu_space_generation(c->bus), 0))
        sl = a400_slot_fill(c, addr, write);
    return sl;
}

/* The CPU's and ANTIC's reads without a call (Mos6502.fast_rd,
 * Antic.fast_rd): the pages a400_read() serves from plain memory (RAM, the
 * OS ROM, the cartridge, Axlon's window), which a read does nothing else
 * to.  None while watchpoints are set or mem_read isn't a400_cpu_read().
 * Worked out again whenever the windows move (a400_maps_sync()) and at the
 * start of a run (a400_exec_run()) and of the monitor's steps. */
static void a400_fast_refresh(Atari400State *s) {
    A400Core *c = s->core;
    s->cpu.fast_until = 0;
    s->antic.fast_rd = NULL;
    if (!c || !c->bus || s->cpu.mem_read != a400_cpu_read ||
        gemu_monitor_has_mem_breakpoints(s->monitor))
        return;
    for (unsigned p = 0; p < 256; p++) {
        A400Slot *sl = a400_slot(s, (uint16_t)(p << 8), false);
        c->fast_rd[p] = sl->kind == 1 ? sl->ram : NULL;
    }
    s->cpu.fast_rd = c->fast_rd;
    s->cpu.fast_bus = &c->fast_bus;
    s->cpu.fast_until = UINT64_MAX;
    s->antic.fast_rd = c->fast_rd;
}

static bool a400_bus_build(Atari400State *s) {
    A400Core *c = s->core;
    if (!(c->bus = gemu_space_new(c->machine, "program", 16, 8, GEMU_LITTLE_ENDIAN)))
        return false;
    GemuMapping *ram, *os;
    bool ok = (ram = gemu_space_map_ram(c->bus, 0x0000, s->ram_size, s->ram, 0, 0)) &&
              (os = gemu_space_map_ram(c->bus, 0xD800, ATARI400_OS_SIZE, s->os_rom,
                                       GEMU_MAP_READONLY, 0)) &&
              gemu_space_map(c->bus, 0xD000, 0x100, &bus_gtia, s, 0, 0) &&
              gemu_space_map(c->bus, 0xD200, 0x100, &bus_pokey, s, 0, 0) &&
              gemu_space_map(c->bus, 0xD300, 0x100, &bus_pia, s, 0, 0) &&
              gemu_space_map(c->bus, 0xD400, 0x100, &bus_antic, s, 0, 0) &&
              gemu_space_map(c->bus, 0xD500, 0x100, &bus_cctl, s, 0, 0);
    if (ok) {
        gemu_mapping_set_name(ram, "RAM");
        gemu_mapping_set_name(os, "OS ROM");
    }
    if (ok && s->axlon_ram)
        ok = gemu_space_map(c->bus, 0x0FC0, 0x40, &bus_axlon_lo, s, 1, 0) &&
             gemu_space_map(c->bus, 0xCFC0, 0x40, &bus_axlon_hi, s, 1, 0) &&
             (c->axlon_win = gemu_space_map_ram(c->bus, 0x4000, A400_AXLON_BANK_SIZE, s->axlon_ram, 0, 1));
    if (ok && c->axlon_win)
        gemu_mapping_set_name(c->axlon_win, "Axlon bank");
    if (ok) a400_maps_sync(s);
    return ok;
}

/* The cartridge's window (where it is, which bank, whether it's switched
 * on) and Axlon's (which bank, if any): after a cartridge change, a reset,
 * CCTL, an Axlon select and a load. */
static void a400_maps_sync(Atari400State *s) {
    A400Core *c = s->core;
    if (!c || !c->bus) return;
    uint16_t lo = 0;
    uint32_t hi = 0;
    uint8_t *ptr = NULL;
    bool on = false;
    a400_cart_window(&s->cart, &lo, &hi, &ptr, &on);
    if (c->cart_rom && (c->cart_lo != lo || c->cart_hi != hi || !ptr)) {
        gemu_mapping_remove(c->cart_rom);
        gemu_mapping_remove(c->cart_drop);
        c->cart_rom = c->cart_drop = NULL;
    }
    if (!c->cart_rom && ptr && hi > lo) {
        c->cart_lo = lo;
        c->cart_hi = hi;
        c->cart_rom = gemu_space_map_ram(c->bus, lo, hi - lo, ptr, GEMU_MAP_READONLY, 2);
        c->cart_drop = gemu_space_map(c->bus, lo, hi - lo, &bus_drop, s, 2, 0);
        if (c->cart_rom) gemu_mapping_set_name(c->cart_rom, "cartridge");
    }
    if (c->cart_rom) {
        gemu_mapping_set_ptr(c->cart_rom, ptr);
        if (c->cart_rom->enabled != on) {
            gemu_mapping_enable(c->cart_rom, on);
            gemu_mapping_enable(c->cart_drop, on);
        }
    }
    if (c->axlon_win) {
        if (s->axlon_bank)
            gemu_mapping_set_ptr(c->axlon_win, s->axlon_ram +
                                 (size_t)(s->axlon_bank - 1u) * A400_AXLON_BANK_SIZE);
        if (c->axlon_win->enabled != (s->axlon_bank != 0))
            gemu_mapping_enable(c->axlon_win, s->axlon_bank != 0);
    }
    a400_fast_refresh(s);
}

/* The 6502's /NMI (an edge: ANTIC's VBI) and /IRQ (level: POKEY). */
static void cpu_nmi_in(void *ud, int idx, bool level) {
    (void)idx;
    if (level) ((Atari400State *)ud)->cpu.nmi = true;
}
static void cpu_irq_in(void *ud, int idx, bool level) {
    (void)idx;
    ((Atari400State *)ud)->cpu.irq = level;
}
static bool a400_lines_build(Atari400State *s) {
    A400Core *c = s->core;
    return (c->cpu_nmi = gemu_line_in(c->cpu, "nmi", cpu_nmi_in, s, 0)) &&
           (c->cpu_irq = gemu_line_in(c->cpu, "irq", cpu_irq_in, s, 0)) &&
           (c->nmi = gemu_line_out(c->antic, "nmi")) &&
           (c->irq = gemu_line_out(c->pokey, "irq")) &&
           gemu_line_connect_in(c->nmi, c->cpu_nmi, 0) &&
           gemu_line_connect_in(c->irq, c->cpu_irq, 0);
}
static inline void a400_irq_update(Atari400State *s) {
    gemu_line_set(s->core->irq, pokey_irq_asserted(&s->pokey));
}

static Atari400State *a400_of(GemuDevice *d) { return *(Atari400State **)d->priv; }

static void a400_board_describe(GemuDevice *d, char *buf, size_t len) {
    const Atari400State *s = a400_of(d);
    snprintf(buf, len, "%u KB RAM, frame %" PRIu64 "%s\n"
             "keyboard queue %d, key %s",
             (unsigned)(s->ram_size / 1024), s->frame, s->antic.wsync ? ", WSYNC held" : "",
             (s->keyq_tail - s->keyq_head + A400_KEYQ_LEN) % A400_KEYQ_LEN,
             s->key_hold_frames ? "down" : "up");
}

static void a400_cpu_describe(GemuDevice *d, char *buf, size_t len) {
    const Mos6502 *c = &a400_of(d)->cpu;
    snprintf(buf, len, "PC %04X  A %02X  X %02X  Y %02X  SP %02X  P %02X\n"
             "cycle %" PRIu64 ", instruction %" PRIu64 "%s%s",
             c->PC, c->A, c->X, c->Y, c->SP, c->P, c->cycle_count, c->insn_count,
             c->nmi ? ", NMI pending" : "", c->irq ? ", /IRQ low" : "");
}

static void a400_antic_describe(GemuDevice *d, char *buf, size_t len) {
    const Antic *a = &a400_of(d)->antic;
    snprintf(buf, len, "line %d of %d, DMACTL %02X, display list %04X, CHBASE %02X\n"
             "NMIEN %02X  NMIST %02X  COLPF %02X %02X %02X %02X  COLBK %02X  PRIOR %02X",
             a->scanline, a->lines_total, a->dmactl, a->dlist, a->chbase, a->nmien, a->nmist,
             a->colpf[0], a->colpf[1], a->colpf[2], a->colpf[3], a->colbk, a->prior);
}

static void a400_pokey_describe(GemuDevice *d, char *buf, size_t len) {
    const Pokey *p = &a400_of(d)->pokey;
    snprintf(buf, len, "IRQEN %02X, pending %02X, SKCTL %02X, SKSTAT %02X, KBCODE %02X\n"
             "AUDF %02X %02X %02X %02X  AUDC %02X %02X %02X %02X  AUDCTL %02X (not played)",
             p->irqen, p->irq_pending, p->skctl, p->skstat, p->kbcode,
             p->audf[0], p->audf[1], p->audf[2], p->audf[3],
             p->audc[0], p->audc[1], p->audc[2], p->audc[3], p->audctl);
}

static void a400_pia_describe(GemuDevice *d, char *buf, size_t len) {
    const Pia6821 *p = &a400_of(d)->pia;
    snprintf(buf, len, "port A %02X (DDR %02X, CR %02X), port B %02X (DDR %02X, CR %02X)",
             p->ora, p->ddra, p->cra, p->orb, p->ddrb, p->crb);
}

static void a400_cart_slot_describe(GemuDevice *d, char *buf, size_t len) {
    a400_cart_status(&a400_of(d)->cart, buf, len);
}

static void a400_axlon_describe(GemuDevice *d, char *buf, size_t len) {
    const Atari400State *s = a400_of(d);
    snprintf(buf, len, "1008 KB in 63 banks; bank %u at $4000%s", s->axlon_bank,
             s->axlon_bank ? "" : " (base RAM)");
}

static void a400_fdd_describe(GemuDevice *d, char *buf, size_t len) {
    const Atari400State *s = a400_of(d);
    size_t at = 0;
    buf[0] = '\0';
    for (int u = 0; u < MOS_ATARI_MAX_DRIVES && at < len; u++) {   /* "D1: ...; D2: ..." */
        if (!s->sio.drive[u].present) continue;
        char one[96];
        a400_drive_status((void *)&s->sio.drive[u], one, sizeof one);
        int w = snprintf(buf + at, len - at, "%s%s", at ? "; " : "", one);
        if (w < 0) break;
        at += (size_t)w;
    }
}

/* After a load: the ARGB frame from the colour codes; the cartridge's and
 * Axlon's windows. */
static void a400_board_post_load(GemuDevice *d) {
    Atari400State *s = a400_of(d);
    antic_refresh_argb(&s->antic);
    a400_maps_sync(s);
}

/* ── "info": which cartridge is in the slot ── its size, CAR type and base
 * (0 for none).  A state for another is refused. */
static void a400_cart_info_save(void *ud, GemuStateWriter *w) {
    const A400CartKind *k = ((const Atari400State *)ud)->cart.kind;
    gemu_state_write_u32(w, k ? k->size : 0);
    gemu_state_write_u32(w, k ? k->car_type : 0);
    gemu_state_write_u32(w, k ? k->base : 0);
}
static bool a400_cart_info_check(void *ud, GemuStateReader *r) {
    const Atari400State *s = ud;
    uint32_t size, type, base;
    if (gemu_state_left(r) != 12 || !gemu_state_read_u32(r, &size) ||
        !gemu_state_read_u32(r, &type) || !gemu_state_read_u32(r, &base)) {
        gemu_state_refuse(r, "atari400 cartridge: bad info item");
        return false;
    }
    const A400CartKind *k = s->cart.kind;
    uint32_t hs = k ? k->size : 0, ht = k ? k->car_type : 0;
    if (size != hs || type != ht) {
        gemu_state_refuse(r, "atari400 cartridge: the state is for %s%uK (type %u); the slot "
                          "holds %s%uK (type %u)", size ? "" : "no cartridge, ", size / 1024, type,
                          hs ? "" : "no cartridge, ", hs / 1024, ht);
        return false;
    }
    return true;
}
static bool a400_cart_info_load(void *ud, GemuStateReader *r) { return a400_cart_info_check(ud, r); }

#define A400_TYPE(var, tname, tdesc, describe_fn) \
    static const GemuDeviceType var = { .name = tname, .desc = tdesc, \
        .size = sizeof(Atari400State *), .describe = describe_fn }
static const GemuDeviceType a400_board_type = {
    .name = "atari400-board", .desc = "Atari 400/800 main board", .size = sizeof(Atari400State *),
    .describe = a400_board_describe, .post_load = a400_board_post_load,
};
A400_TYPE(a400_cpu_type, "mos6502", "MOS 6502 CPU", a400_cpu_describe);
A400_TYPE(a400_antic_type, "antic-gtia", "Atari ANTIC and GTIA (display)", a400_antic_describe);
A400_TYPE(a400_pokey_type, "pokey", "Atari POKEY (keyboard, IRQs, timers, serial)", a400_pokey_describe);
A400_TYPE(a400_pia_type, "pia6821", "Motorola 6820/6821 PIA (joystick ports)", a400_pia_describe);
A400_TYPE(a400_cart_type, "atari400-cart-slot", "Atari 400/800 cartridge slot", a400_cart_slot_describe);
A400_TYPE(a400_axlon_type, "axlon1056", "Axlon RAMPower 1056K banked RAM", a400_axlon_describe);
static const GemuDeviceType a400_fdd_type = {
    .name = "atari810", .desc = "Atari 810 disk drive (SIO, high-level)", .size = sizeof(Atari400State *),
    .describe = a400_fdd_describe, .stateless = true,
};

#define M(dev, field) ok &= GEMU_STATE_MEMBER(dev, "", s, field)
/* The parts' own state.  Not saved: the configuration (cfg, ram_size), the
 * OS ROM, the cartridge and disk images (media: "info" checks the
 * cartridge), the host's input (held_actions, prev_arrow) and the front
 * end. */
static bool a400_parts_state(Atari400State *s) {
    A400Core *c = s->core;
    bool ok = true;
    M(c->board, ram);
    M(c->board, keyq);
    M(c->board, keyq_head);
    M(c->board, keyq_tail);
    M(c->board, key_hold_frames);
    M(c->board, key_gap_frames);
    M(c->board, frame);
    M(c->board, line_end);
    ok &= gemu_state_add_custom(c->cart, "info", a400_cart_info_save, a400_cart_info_check,
                                a400_cart_info_load, s);
    ok &= GEMU_STATE_MEMBER(c->cart, "", &s->cart, bank);
    ok &= GEMU_STATE_MEMBER(c->cart, "", &s->cart, enabled);
    if (c->axlon) {
        M(c->axlon, axlon_bank);
        ok &= gemu_state_add(c->axlon, "ram", s->axlon_ram, A400_AXLON_BANK_SIZE, A400_AXLON_EXT_BANKS);
    }
    return ok;
}
#undef M

static GemuDevice *a400_part(Atari400State *s, const GemuDeviceType *t, const char *name) {
    GemuDevice *d = gemu_device_add(s->core->machine, t, name, NULL, NULL);
    if (d)
        *(Atari400State **)d->priv = s;
    return d;
}

static uint64_t a400_exec_run(void *ud, uint64_t budget);
static uint64_t a400_exec_elapsed(void *ud);
static uint64_t a400_cpu_hz(const Atari400State *s);

/* ── ANTIC's screen (stage T4) ───────────────────────────────────────────────
 * 320×240, ANTIC's ARGB frame (lines 8-247).  Device-timed: a frame begins
 * when ANTIC paints one (a400_insn()).  The raw timing describes the beam:
 * 114 CPU cycles a line, four hi-res pixels to a cycle, 320 of the 456
 * shown, the region's lines. */
static void a400_screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip) {
    const Atari400State *s = ud;
    for (int y = clip->y0; y < clip->y1; y++) {
        uint32_t *out = bmp->pix + (size_t)y * (size_t)bmp->stride;
        if (s->antic.no_argb) {   /* only the colour codes are kept */
            const uint8_t *in = s->antic.pixels + (size_t)y * ANTIC_FB_W;
            for (int x = 0; x < ANTIC_FB_W; x++) out[x] = antic_palette_rgb[in[x]];
        } else {
            memcpy(out, s->antic.pixels_argb + (size_t)y * ANTIC_FB_W, ANTIC_FB_W * sizeof(uint32_t));
        }
    }
}

static bool a400_screen_build(Atari400State *s) {
    A400Core *c = s->core;
    if (!(c->screen = gemu_screen_new(c->antic, "screen")) ||
        !gemu_screen_set_size(c->screen, ANTIC_FB_W, ANTIC_FB_H))
        return false;
    gemu_screen_set_aspect(c->screen, 4, 3);
    gemu_screen_set_update(c->screen, a400_screen_update, s);
    int htotal = ANTIC_CYCLES_PER_LINE * 4, hbend = (htotal - ANTIC_FB_W) / 2;
    return gemu_screen_set_raw(c->screen, a400_cpu_hz(s) * 4u, htotal, hbend, hbend + ANTIC_FB_W,
                               s->antic.lines_total, ANTIC_FIRST_VISIBLE,
                               ANTIC_FIRST_VISIBLE + ANTIC_FB_H, false);
}

GemuScreen *a400_screen(Atari400State *s) { return s->core ? s->core->screen : NULL; }

static bool a400_core_build(Atari400State *s) {
    A400Core *c = s->core = calloc(1, sizeof *c);
    if (!c || !(c->machine = gemu_machine_new("atari400")))
        return false;
    /* -M settings (stage T7): its devices have none, so any is refused at init */
    /* -M settings: to the parts the XML marks settings="yes" (stage H2) */
    if (!gemu_machine_set_settings(c->machine, s->cfg->machine_opts))
        return false;
    bool ok = (c->board = a400_part(s, &a400_board_type, "board")) &&
              (c->cpu = a400_part(s, &a400_cpu_type, "cpu")) && mos6502_state_add(c->cpu, "", &s->cpu) &&
              (c->antic = a400_part(s, &a400_antic_type, "antic")) &&
              antic_state_add(c->antic, "", &s->antic) &&
              (c->pokey = a400_part(s, &a400_pokey_type, "pokey")) &&
              pokey_state_add(c->pokey, "", &s->pokey) &&
              (c->pia = a400_part(s, &a400_pia_type, "pia")) && pia6821_state_add(c->pia, "", &s->pia) &&
              (c->cart = a400_part(s, &a400_cart_type, "cart"));
    if (ok && s->axlon_ram) ok = (c->axlon = a400_part(s, &a400_axlon_type, "axlon")) != NULL;
    if (ok && s->cfg->atari810) ok = (c->fdd = a400_part(s, &a400_fdd_type, "fdd")) != NULL;
    ok = ok && a400_parts_state(s);
    if (!ok) {   /* before init, which clears the reason (a bad setting, say) */
        fprintf(stderr, "atari400: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    bool inited = gemu_machine_init(c->machine);
    static const GemuExecutorOps exec_ops = { .run = a400_exec_run, .elapsed = a400_exec_elapsed };
    ok = ok && inited && a400_bus_build(s) && a400_lines_build(s) &&
         (c->exec = gemu_executor_new(c->cpu, a400_cpu_hz(s), &exec_ops, s)) &&
         a400_screen_build(s);
    if (!ok || !inited || !gemu_machine_start(c->machine)) {
        fprintf(stderr, "atari400: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    gemu_monitor_attach_machine(s->monitor, c->machine, "program");
    return true;
}

static void a400_core_free(Atari400State *s) {
    if (!s->core) return;
    gemu_machine_free(s->core->machine);
    free(s->core);
    s->core = NULL;
}

/* ── The beam and the 6502 as the machine's executor (stage T3) ─────────────
 * ANTIC has the beam (antic.h): a line begins (its cycles, the VBI's NMI),
 * the CPU runs to the line's end (WSYNC: straight there), the line ends
 * (after the last, ANTIC paints the frame).  POKEY is handed the cycles
 * each instruction took and divides them itself.  The machine keeps only
 * where in CPU cycles the current line ends.  The monitor's step goes
 * through the same instruction, so it clocks the beam too. */
static void a400_line_begin(Atari400State *s) {
    AnticLine l;
    if (!antic_line_begin(&s->antic, &l)) return;
    s->line_end += l.cpu_cycles;
    if (l.nmi) gemu_line_pulse(s->core->nmi);
}

/* One instruction (or an SIO trap) on the beam; true if it finished the
 * frame. */
static bool a400_insn(Atari400State *s) {
    a400_line_begin(s);
    uint64_t before = s->cpu.cycle_count;
    if (!a400_sio_service(s)) {
        a400_irq_update(s);
        mos6502_step(&s->cpu);
        if (antic_take_wsync(&s->antic) && s->cpu.cycle_count < s->line_end)
            s->cpu.cycle_count = s->line_end;
    }
    pokey_run(&s->pokey, (uint32_t)(s->cpu.cycle_count - before));
    while (s->cpu.cycle_count >= s->line_end) {
        if (antic_line_end(&s->antic)) {
            /* a frame starts where the instruction that ended it did */
            s->line_end = s->cpu.cycle_count;
            s->frame++;
            if (s->core->screen) gemu_screen_frame_begin(s->core->screen);
            return true;
        }
        a400_line_begin(s);
    }
    return false;
}

static uint64_t a400_exec_run(void *ud, uint64_t budget) {
    Atari400State *s = ud;
    A400Core *c = s->core;
    (void)budget;
    uint64_t start = c->run_start = s->cpu.cycle_count;
    a400_fast_refresh(s);   /* watchpoints set meanwhile count from here */
    /* asked once a run: the monitor's commands come between runs */
    const bool exec_bp = gemu_monitor_has_exec_breakpoints(s->monitor);
    while (s->cpu.cycle_count - start < gemu_executor_budget(c->exec)) {
        a400_line_begin(s);
        if (exec_bp && gemu_monitor_check_exec(s->monitor, s->cpu.PC)) { c->stopped = true; break; }
        bool done = a400_insn(s);
        if (gemu_monitor_is_paused(s->monitor)) { c->stopped = true; break; }
        if (done) { c->frame_done = true; break; }
    }
    if (c->stopped || c->frame_done)
        gemu_machine_stop(c->machine);
    return s->cpu.cycle_count - start;
}

static uint64_t a400_exec_elapsed(void *ud) {
    Atari400State *s = ud;
    return s->cpu.cycle_count - s->core->run_start;
}

static uint64_t a400_cpu_hz(const Atari400State *s) {
    return s->cfg->is_pal ? (uint64_t)ATARI400_CPU_HZ_PAL : (uint64_t)ATARI400_CPU_HZ_NTSC;
}

/* Run until the frame is painted or something stops the machine. */
static void a400_run_frame(Atari400State *s) {
    A400Core *c = s->core;
    c->stopped = c->frame_done = false;
    uint64_t cycles = (uint64_t)s->antic.lines_total * ANTIC_CYCLES_PER_LINE + 1u;
    while (!c->frame_done && !c->stopped)
        gemu_machine_run_until(c->machine, gemu_machine_time(c->machine) +
                               gemu_clocks(a400_cpu_hz(s), cycles));
}

/* ── Create / destroy ───────────────────────────────────────────────────── */

/* ── Input port: device_add / device_del keyboard ────────────────────────
 * The host keyboard typing on the Atari's (-device keyboard); the machine
 * checks cfg->generic_keyboard as it runs.  The joystick port is always
 * wired. */

static const char *const a400_keyboard_devs[] = { "keyboard", NULL };

static bool a400_keyboard_plug(void *ud, int arg, const char *driver, char *err, size_t err_len) {
    (void)arg; (void)err; (void)err_len;
    Atari400State *s = ud;
    ((MosConfig *)s->cfg)->generic_keyboard = driver != NULL;   /* the setup's */
    return true;
}

static void a400_keyboard_register(Atari400State *s) {
    GemuInputPort port = {
        .name = "keyboard", .label = "Keyboard", .drivers = a400_keyboard_devs,
        .ud = s, .plug = a400_keyboard_plug,
    };
    snprintf(port.driver, sizeof port.driver, "%s", s->cfg->generic_keyboard ? "keyboard" : "");
    gemu_monitor_register_input_port(s->monitor, &port);
}

Atari400State *atari400_create(const MosConfig *cfg) {
    Atari400State *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->cfg = cfg;

    s->ram_size = a400_installed_ram_size(s);
    if (cfg->axlon1056) {
        s->axlon_ram = calloc(A400_AXLON_EXT_BANKS, A400_AXLON_BANK_SIZE);
        if (!s->axlon_ram) { free(s); return NULL; }
        printf("atari400: Axlon 1056K expansion (48K base + 63 x 16K banks)\n");
    }

    bool have_os = false;
    for (int i = 0; i < cfg->n_roms; i++) {
        uint32_t addr = cfg->roms[i].addr;
        if (!a400_load_file_at(s, cfg->roms[i].path, addr)) {
            free(s->axlon_ram); free(s);
            return NULL;
        }
        if (addr >= 0xD800u) have_os = true;
    }
    if (!have_os) {
        fprintf(stderr, "atari400: missing OS ROMs - use -rom roms/a400.zip\n");
        free(s->axlon_ram); free(s);
        return NULL;
    }
    if (cfg->cart_path && !a400_cart_load(&s->cart, cfg->cart_path)) {
        free(s->axlon_ram); free(s);
        return NULL;
    }
    /* The 810s at start: D1:, and up to D8: with -device atari810 given
     * more than once or a disk for a later drive (the setup's atari_drives) */
    a400_sio_init(&s->sio, !cfg->atari810 ? 0 : cfg->atari_drives > 0 ? cfg->atari_drives : 1);
    const char *disk_paths[MOS_ATARI_MAX_DRIVES];
    for (int u = 0; u < MOS_ATARI_MAX_DRIVES; u++) {
        A400Drive *dr = &s->sio.drive[u];
        disk_paths[u] = cfg->atari_disk[u].path;
        if (dr->present && disk_paths[u] &&
            !a400_drive_load(dr, disk_paths[u], cfg->atari_disk[u].readonly,
                             cfg->atari_disk[u].snapshot)) {
            a400_sio_free(&s->sio); a400_cart_eject(&s->cart); free(s->axlon_ram); free(s);
            return NULL;
        }
    }

    antic_init(&s->antic, a400_read, s, cfg->is_pal);
    pokey_init(&s->pokey);
    pia6821_init(&s->pia);

    mos6502_init(&s->cpu);
    s->cpu.mem_read  = a400_cpu_read;
    s->cpu.mem_write = a400_cpu_write;
    s->cpu.mem_ud    = s;
    mos_cpu_apply(&s->cpu, cfg->cpu);

    s->monitor = gemu_monitor_create();
    if (!s->monitor) {
        a400_sio_free(&s->sio); a400_cart_eject(&s->cart); free(s->axlon_ram); free(s);
        return NULL;
    }
    gemu_monitor_set_cpu_state_cb(s->monitor, a400_cpu_state, s);
    gemu_monitor_set_screendump_cb(s->monitor, a400_screendump, s);
    gemu_monitor_bind(s->monitor, "sendkey", a400_cmd_sendkey, s);
    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = a400_mon_read, .write = a400_mon_write, .ud = s,
        .addr_bits = 16, .big_endian = false });

    a400_sio_register(&s->sio, s->monitor, disk_paths);

    GemuMediaDevice cart_dev = {
        .name = "cartridge", .kind = "cartridge", .ud = s,
        .change = a400_cart_media_change, .eject = a400_cart_media_eject,
        .status = a400_cart_media_status,
    };
    if (cfg->cart_path)
        snprintf(cart_dev.file, sizeof(cart_dev.file), "%s", cfg->cart_path);
    gemu_monitor_register_media(s->monitor, &cart_dev);
    a400_keyboard_register(s);

    if (gemu_display_wanted(cfg->display_type)) {
        s->display = gemu_display_create(cfg->display_type, &(GemuDisplayConfig){
            .fb_width    = ANTIC_FB_W,
            .monitor     = s->monitor,
            .fb_height   = ANTIC_FB_H,
            .scale       = cfg->display_scale,
            .renderer    = cfg->display_renderer,
            .actions     = a400_actions,
            .n_actions   = A400_NUM_ACTIONS,
            .ini_section = "atari400",
            .terminal_text = cfg->display_type == GEMU_DISPLAY_CURSES,
        });
    }

    if (!a400_core_build(s)) {   /* the bus first: reset reads the vector */
        atari400_destroy(s);
        return NULL;
    }
    a400_reset(s);
    return s;
}

void atari400_destroy(Atari400State *s) {
    if (!s) return;
    a400_core_free(s);
    gemu_monitor_destroy(s->monitor);
    gemu_display_destroy(s->display);
    a400_sio_free(&s->sio);
    a400_cart_eject(&s->cart);
    free(s->axlon_ram);
    free(s);
}

/* ── Run loop ───────────────────────────────────────────────────────────── */

/* ANTIC keeps only its colour codes (antic.no_argb) while the window draws
 * from them (8-bit frames); chosen between frames.  Going back to ARGB, it
 * is made from the last frame. */
static void a400_pick_frame_kind(Atari400State *s, const MosConfig *cfg) {
    bool indexed = s->display && cfg->display_type != GEMU_DISPLAY_CURSES &&
                   gemu_display_can_render_indexed(s->display);
    if (indexed == s->antic.no_argb) return;
    if (!indexed) antic_refresh_argb(&s->antic);
    s->antic.no_argb = indexed;
}

/* The run loop's hooks (gemu/run.h). */
static void run_reset(void *ud) { a400_reset(ud); }

static void run_step(void *ud, uint32_t n) {
    Atari400State *s = ud;
    a400_fast_refresh(s);
    for (; n; n--)
        a400_insn(s);
    antic_render_frame(&s->antic);   /* the window follows stepping */
}

static void run_input(void *ud, uint32_t held, bool paused) {
    Atari400State *s = ud;
    (void)paused;
    s->held_actions = held;
    if (s->display) {
        uint32_t cp;
        while ((cp = gemu_display_pop_raw_key(s->display)) != 0)
            if (s->cfg->generic_keyboard) a400_queue_char(s, cp);
        if (s->cfg->generic_keyboard) {
            a400_poll_cursor_keys(s);
            if (gemu_display_last_pressed(s->display) & GEMU_ACTION(A400_ACT_BREAK))
                pokey_break_key(&s->pokey);
        }
    }
    a400_key_pump(s);
    a400_pick_frame_kind(s, s->cfg);
}

static void run_frame(void *ud) {
    Atari400State *s = ud;
    a400_run_frame(s);
    if (s->core->stopped)
        antic_render_frame(&s->antic);   /* the window shows where it stopped */
}

static void run_present(void *ud, bool paused) {
    Atari400State *s = ud;
    (void)paused;
    if (!s->display) return;
    if (s->cfg->display_type == GEMU_DISPLAY_CURSES)
        a400_render_curses_text(s);
    else if (s->antic.no_argb)
        gemu_display_render_indexed(s->display, s->antic.pixels, antic_palette_rgb, 0xFFu,
                                    ANTIC_FB_W, ANTIC_FB_H);
    else {
        const GemuBitmap *b = gemu_screen_render(a400_screen(s));
        gemu_display_render(s->display, b->pix, b->width, b->height);
    }
}

void atari400_run(Atari400State *s, const MosConfig *cfg) {
    gemu_run(&(GemuRunLoop){
        .machine = s->core->machine, .monitor = s->monitor, .display = s->display, .ud = s,
        .no_shutdown = cfg->no_shutdown, .idle_ms = 16,
        .reset = run_reset, .step = run_step, .input = run_input,
        .frame = run_frame, .present = run_present,
    });
    printf("atari400: %llu frames, %llu cpu cycles\n",
           (unsigned long long)s->frame, (unsigned long long)s->cpu.cycle_count);
}
