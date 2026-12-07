/*
 * Pac-Man arcade board - see pacman.h for the hardware.
 *
 * The board is simple to drive: the program does almost everything in the
 * VBLANK interrupt. Each frame the handler reads the controls, moves Pac-Man
 * and the ghosts, rewrites the tiles that changed and the eight sprites,
 * and plays the sound by writing the WSG's registers; the main loop only
 * waits. So the picture is drawn once a frame, at VBLANK, from what the RAM
 * holds then - the hardware does nothing mid-frame that the game relies on.
 *
 * Where the drawing comes from: the tile and sprite ROMs hold 2 bits a
 * pixel in an arrangement made for the hardware's shift registers (half a
 * tile's 8 columns in each nibble of a byte), decoded once at load into
 * plain arrays. The tilemap's cells are not in RAM order either: the
 * playfield runs down the monitor's columns, and the two rows at the top and
 * bottom of the player's screen (score, lives, fruit) are stored apart -
 * see tile_offset().
 *
 * The colours: a pixel's 2 bits index its tile's or sprite's palette in
 * PROM 4A (4 entries each, 64 palettes); the entry is one of 16 colours in
 * PROM 7F, whose byte drives three resistor DACs: red and green 3 bits
 * through 1 k, 470 and 220 ohm, blue 2 bits through 470 and 220. A sprite's
 * pixels whose palette entry is colour 0 (black) are transparent.
 *
 * The four PROMs are not in every ROM set (they rarely failed, so they were
 * often left out of dumps). Without 7F/4A the picture is grey: a palette
 * of the 2-bit values, palette 0 black (the game uses it to hide things).
 * Without 1M the WSG plays eight simple waveforms of GEMU's own instead of
 * Namco's - the game's sounds at their right pitch and rhythm, but not its
 * timbre. 3M (the WSG's sequencer) is modelled rather than read.
 */
#include "pacman.h"
#include "z80_dev.h"
#include "namco_wsg_dev.h"
#include "gemu/dev/device.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"
#include "gemu/screendump.h"
#include "gemu/util.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ── Controls ────────────────────────────────────────────────────────────── */

enum {
    ACT_P1_UP, ACT_P1_DOWN, ACT_P1_LEFT, ACT_P1_RIGHT,
    ACT_P2_UP, ACT_P2_DOWN, ACT_P2_LEFT, ACT_P2_RIGHT,
    ACT_START1, ACT_START2, ACT_COIN1, ACT_COIN2, ACT_SERVICE,
    ACT_RACK_TEST, ACT_TEST,
    ACT_COUNT
};

static const GemuActionDef pacman_actions[ACT_COUNT] = {
    { "p1_up",     GEMU_ACTION(ACT_P1_UP),     "Up" },
    { "p1_down",   GEMU_ACTION(ACT_P1_DOWN),   "Down" },
    { "p1_left",   GEMU_ACTION(ACT_P1_LEFT),   "Left" },
    { "p1_right",  GEMU_ACTION(ACT_P1_RIGHT),  "Right" },
    { "p2_up",     GEMU_ACTION(ACT_P2_UP),     "R" },
    { "p2_down",   GEMU_ACTION(ACT_P2_DOWN),   "F" },
    { "p2_left",   GEMU_ACTION(ACT_P2_LEFT),   "D" },
    { "p2_right",  GEMU_ACTION(ACT_P2_RIGHT),  "G" },
    { "start1",    GEMU_ACTION(ACT_START1),    "1" },
    { "start2",    GEMU_ACTION(ACT_START2),    "2" },
    { "coin1",     GEMU_ACTION(ACT_COIN1),     "5" },
    { "coin2",     GEMU_ACTION(ACT_COIN2),     "6" },
    { "service",   GEMU_ACTION(ACT_SERVICE),   "9" },
    { "rack_test", GEMU_ACTION(ACT_RACK_TEST), "F1" },
    { "test",      GEMU_ACTION(ACT_TEST),      "F2" },
};

/* The joystick bits as IN0/IN1 order them: up, left, right, down. */
enum { JOY_UP = 1, JOY_LEFT = 2, JOY_RIGHT = 4, JOY_DOWN = 8 };

/* Pac-Man's joystick has a 4-way restrictor plate: the stick can't be held
 * on a diagonal, so the game never sees two directions at once. Keys can,
 * so the direction pressed last wins while it is held. */
static uint8_t joy_restrict(uint8_t held, uint8_t prev, uint8_t *last) {
    uint8_t fresh = (uint8_t)(held & ~prev);
    if (fresh) *last = (uint8_t)(fresh & -fresh);
    if (!(held & *last)) *last = (uint8_t)(held & -held);
    return *last;
}

static uint8_t joy_bits(uint32_t h, int first_act) {
    uint8_t j = 0;
    if (h & GEMU_ACTION(first_act + 0)) j |= JOY_UP;
    if (h & GEMU_ACTION(first_act + 1)) j |= JOY_DOWN;
    if (h & GEMU_ACTION(first_act + 2)) j |= JOY_LEFT;
    if (h & GEMU_ACTION(first_act + 3)) j |= JOY_RIGHT;
    return j;
}

/* IN0 and IN1: every input pulls its bit low. The joysticks come through
 * the restrictor (joy_last, updated once a frame in handle_input). */
static uint8_t in0(const PacmanState *s) {
    uint8_t v = (uint8_t)(0xFFu & ~s->joy_last[0]);
    uint32_t h = s->held;
    if (s->rack_test)                  v &= (uint8_t)~0x10u;
    if (h & GEMU_ACTION(ACT_COIN1))    v &= (uint8_t)~0x20u;
    if (h & GEMU_ACTION(ACT_COIN2))    v &= (uint8_t)~0x40u;
    if (h & GEMU_ACTION(ACT_SERVICE))  v &= (uint8_t)~0x80u;
    return v;
}

static uint8_t in1(const PacmanState *s) {
    uint8_t v = (uint8_t)(0xFFu & ~s->joy_last[1]);
    uint32_t h = s->held;
    if (s->test_switch)                v &= (uint8_t)~0x10u;
    if (h & GEMU_ACTION(ACT_START1))   v &= (uint8_t)~0x20u;
    if (h & GEMU_ACTION(ACT_START2))   v &= (uint8_t)~0x40u;
    if (s->cocktail)                   v &= (uint8_t)~0x80u;   /* high = upright */
    return v;
}

/* ── DIP switches (DSW1, the 8-way switch at 8P) ─────────────────────────── */

typedef struct {
    const char *name;
    uint8_t     mask;
    const char *values[4];   /* by the field's value, NULL = not a setting */
    const char *what;
} DipDef;

static const DipDef dips[] = {
    { "coinage",    0x03, { "free", "1coin1credit", "1coin2credits", "2coins1credit" }, "coins per credit" },
    { "lives",      0x0C, { "1", "2", "3", "5" }, "Pac-Men a game" },
    { "bonus",      0x30, { "10000", "15000", "20000", "none" }, "score for the extra life" },
    { "difficulty", 0x40, { "hard", "normal" }, "normal or hard (the ghosts' speed-ups)" },
    { "ghostnames", 0x80, { "alternate", "normal" }, "the ghosts' names in the attract mode" },
};
#define N_DIPS (int)(sizeof dips / sizeof *dips)
#define PAC_DSW1_DEFAULT 0xC9   /* 1 coin 1 credit, 3 lives, bonus at 10000, normal, normal */

static unsigned dip_shift(uint8_t mask) { unsigned sh = 0; while (!((mask >> sh) & 1u)) sh++; return sh; }

/* ── Sound ───────────────────────────────────────────────────────────────── */

static void sound_sync(PacmanState *s);

/* Without PROM 1M: eight waveforms of GEMU's own, 32 nibbles each - sine,
 * sine with its octave, triangle, square, sawtooth, a narrow pulse, a sine
 * an octave up and a rough "buzz". Not Namco's. */
static void synth_waveforms(uint8_t *wave) {
    for (int w = 0; w < 8; w++)
        for (int i = 0; i < 32; i++) {
            double ph = i / 32.0, v;
            switch (w) {
            case 0:  v = sin(2 * M_PI * ph); break;
            case 1:  v = 0.7 * sin(2 * M_PI * ph) + 0.3 * sin(4 * M_PI * ph); break;
            case 2:  v = ph < 0.5 ? 4 * ph - 1 : 3 - 4 * ph; break;
            case 3:  v = ph < 0.5 ? 1 : -1; break;
            case 4:  v = 2 * ph - 1; break;
            case 5:  v = ph < 0.25 ? 1 : -1; break;
            case 6:  v = sin(4 * M_PI * ph); break;
            default: v = (i & 4 ? 1 : -1) * (i & 1 ? 0.5 : 1); break;
            }
            int n = (int)lround(7.5 + 7.5 * v);
            wave[w * 32 + i] = (uint8_t)(n < 0 ? 0 : n > 15 ? 15 : n);
        }
}

/* The WSG's DAC, then the board's audio stage: its RC filtering (values not
 * modelled: one pole at 8 kHz takes the edge off the 96 kHz steps) and the
 * coupling capacitor (the DC blocker). */
static void sound_update(void *ud, float *const *out, unsigned n) {
    PacmanState *s = ud;
    const double a = 1.0 - exp(-2.0 * M_PI * 8000.0 / PAC_WSG_RATE);
    for (unsigned i = 0; i < n; i++) {
        double x = namco_wsg_tick(s->wsg) / 360.0;
        s->lp += a * (x - s->lp);
        double y = s->lp - s->dc_x + 0.9995 * s->dc_y;
        s->dc_x = s->lp;
        s->dc_y = y;
        double o = y * 0.9;
        out[0][i] = (float)(o < -1 ? -1 : o > 1 ? 1 : o);
    }
}

/* ── The latch, the watchdog ─────────────────────────────────────────────── */

static void latch_write(PacmanState *s, unsigned bit, bool on) {
    uint8_t before = s->latch;
    s->latch = (uint8_t)(on ? (s->latch | (1u << bit)) : (s->latch & ~(1u << bit)));
    switch (bit) {
    case 0:   /* interrupt enable: low clears the VBLANK flip-flop */
        if (!on) s->cpu->int_line = false;
        break;
    case 1:   /* sound enable */
        sound_sync(s);
        s->wsg->enabled = on;
        break;
    case 7:   /* the coin counter clicks on each pulse */
        if (on && !(before & 0x80u)) s->coins++;
        break;
    default:
        break;
    }
}

/* What PCB reset does: the CPU and the latch (its /CLR is the reset line);
 * the RAM keeps its contents. */
static void board_reset(PacmanState *s) {
    z80_reset(s->cpu);
    s->cpu->int_line = s->cpu->nmi_line = false;
    s->latch = 0;
    sound_sync(s);
    s->wsg->enabled = false;
    s->watchdog = 0;
}

static void power_on(PacmanState *s) {
    /* Static RAM powers up with junk; zeros are as good as any. */
    memset(s->vram, 0, sizeof s->vram);
    memset(s->cram, 0, sizeof s->cram);
    memset(s->ram, 0, sizeof s->ram);
    memset(s->sprite_xy, 0, sizeof s->sprite_xy);
    sound_sync(s);
    namco_wsg_init(s->wsg);
    board_reset(s);
    s->int_vector = 0xFF;
    s->cpu->int_data = 0xFF;
}

/* ── Bus ─────────────────────────────────────────────────────────────────── */

static void pac_watch_hit(PacmanState *s);

/* The address as the board decodes it: A15 isn't connected, and A13 isn't
 * decoded above 4000h, so 6000h-7FFFh is 4000h-5FFFh. */
static uint16_t pac_decode(uint16_t a) {
    a &= 0x7FFFu;
    return a < 0x4000u ? a : (uint16_t)(0x4000u | (a & 0x1FFFu));
}

static uint8_t pac_peek(const PacmanState *s, uint16_t addr) {
    uint16_t a = pac_decode(addr);
    if (a < 0x4000u) return s->rom[a];
    switch (a & 0xFC00u) {
    case 0x4000: return s->vram[a & 0x3FFu];
    case 0x4400: return s->cram[a & 0x3FFu];
    case 0x4800: return 0xBF;                  /* nothing there */
    case 0x4C00: return s->ram[a & 0x3FFu];
    default: break;
    }
    /* 5000h-5FFFh: the inputs, decoded by A6-A7 (A8-A11 ignored) */
    switch (a & 0xC0u) {
    case 0x00: return in0(s);
    case 0x40: return in1(s);
    case 0x80: return s->dsw1;
    default:   return 0xFF;                    /* DSW2: not fitted on Pac-Man */
    }
}

static uint8_t pac_read(void *ud, uint16_t a) {
    PacmanState *s = ud;
    if (gemu_monitor_check_read(s->monitor, a)) pac_watch_hit(s);
    return pac_peek(s, a);
}

static void pac_write(void *ud, uint16_t addr, uint8_t v) {
    PacmanState *s = ud;
    if (gemu_monitor_check_write(s->monitor, addr)) pac_watch_hit(s);
    uint16_t a = pac_decode(addr);
    if (a < 0x4000u) return;                   /* ROM */
    switch (a & 0xFC00u) {
    case 0x4000: s->vram[a & 0x3FFu] = v; return;
    case 0x4400: s->cram[a & 0x3FFu] = v; return;
    case 0x4800: return;
    case 0x4C00: s->ram[a & 0x3FFu] = v; return;
    default: break;
    }
    unsigned low = a & 0xFFu;
    if (low < 0x40) {
        latch_write(s, low & 7u, v & 1u);      /* the 74LS259: D0 into bit A0-A2 */
    } else if (low < 0x60) {
        sound_sync(s);
        namco_wsg_write(s->wsg, low & 0x1Fu, v);
    } else if (low < 0x70) {
        s->sprite_xy[low & 0x0Fu] = v;
    } else if (low >= 0xC0) {
        s->watchdog = 0;                       /* kicked */
    }
}

static uint8_t pac_in(void *ud, uint16_t port) {
    (void)ud; (void)port;
    return 0xFF;                               /* no input ports */
}

/* Any OUT latches the data bus byte for the interrupt acknowledge. */
static void pac_out(void *ud, uint16_t port, uint8_t v) {
    PacmanState *s = ud;
    (void)port;
    s->int_vector = v;
    s->cpu->int_data = v;
}

/* ── Video ───────────────────────────────────────────────────────────────── */

/* The ROMs' pixel arrangement. A tile is 16 bytes: bytes 8-15 are columns
 * 0-3, bytes 0-7 columns 4-7, a byte per row; in each byte the high nibble
 * holds the pixels' high bits (column 0 in bit 7) and the low nibble their
 * low bits. A sprite is 64 bytes, four 8-row strips of that kind for each
 * half: columns 0-3 at byte 8, 4-7 at 16, 8-11 at 24, 12-15 at 0, rows
 * 8-15 32 bytes on. All in the board's orientation (the monitor's). */
static uint8_t pix_from(uint8_t b, unsigned col) {
    unsigned sh = col & 3u;
    return (uint8_t)((((b >> (7 - sh)) & 1u) << 1) | ((b >> (3 - sh)) & 1u));
}

static void decode_graphics(PacmanState *s) {
    for (int t = 0; t < 256; t++)
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                s->tiles[t][y][x] = pix_from(s->tile_rom[t * 16 + (x < 4 ? 8 : 0) + y], (unsigned)x);
    static const int strip[4] = { 8, 16, 24, 0 };
    for (int n = 0; n < 64; n++)
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                s->sprites[n][y][x] = pix_from(
                    s->sprite_rom[n * 64 + strip[x >> 2] + (y < 8 ? y : 32 + y - 8)], (unsigned)x);
}

/* 7F's colours through the resistor DACs: each bit drives its resistor
 * from TTL into the monitor input; the level is the bits' conductances
 * over all the channel's conductances (1/1000 + 1/470 + 1/220 for red and
 * green, 1/470 + 1/220 for blue), scaled to 0-255. */
static uint8_t dac(uint8_t bits, const double *r, int n) {
    double on = 0, all = 0;
    for (int i = 0; i < n; i++) {
        all += 1.0 / r[i];
        if (bits & (1u << i)) on += 1.0 / r[i];
    }
    return (uint8_t)lround(255.0 * on / all);
}

static void build_colors(PacmanState *s) {
    if (!s->have_palette || !s->have_lookup) {
        /* Grey: the 2-bit value is the shade; palette 0 all black. */
        static const uint32_t grey[4] = { 0xFF000000u, 0xFF555555u, 0xFFAAAAAAu, 0xFFFFFFFFu };
        for (int i = 0; i < 4; i++) s->colors[i] = grey[i];
        for (int c = 0; c < 64; c++)
            for (int p = 0; p < 4; p++) s->prom_lookup[c * 4 + p] = (uint8_t)(c ? p : 0);
        return;
    }
    static const double rg[3] = { 1000, 470, 220 }, b[2] = { 470, 220 };
    for (int i = 0; i < 32; i++) {
        uint8_t v = s->prom_palette[i];
        s->colors[i] = 0xFF000000u | (uint32_t)dac(v & 7u, rg, 3) << 16 |
                       (uint32_t)dac((v >> 3) & 7u, rg, 3) << 8 | dac((v >> 6) & 3u, b, 2);
    }
}

/* The video RAM offset of the tile at column col (0-35) and row row (0-27)
 * of the board's 288 x 224 picture. Columns 2-33 are the playfield,
 * column-major from 040h; columns 0-1 (the player's top two rows) are at
 * 3C0h and 3E0h and columns 34-35 (the bottom two) at 000h and 020h, a row
 * each, two tiles at each end of those rows off the screen. */
static unsigned tile_offset(int col, int row) {
    int r = row + 2, c = col - 2;
    return (unsigned)((c & 0x20) ? r + ((c & 0x1F) << 5) : c + (r << 5));
}

static void draw_sprite(PacmanState *s, int n, int sx, int sy) {
    uint8_t attr = s->ram[0x3F0 + 2 * n];
    unsigned color = s->ram[0x3F1 + 2 * n] & 0x1Fu;
    const uint8_t (*spr)[16] = s->sprites[attr >> 2];
    bool fx = attr & 1u, fy = attr & 2u;
    for (int y = 0; y < 16; y++) {
        int py = sy + y;
        if (py < 0 || py >= PAC_NATIVE_H) continue;
        for (int x = 0; x < 16; x++) {
            int px = sx + x;
            /* The sprites aren't shown over the player's top and bottom
             * two rows (the board's first and last two columns). */
            if (px < 16 || px >= PAC_NATIVE_W - 16) continue;
            uint8_t ci = s->prom_lookup[color * 4 + spr[fy ? 15 - y : y][fx ? 15 - x : x]] & 0x0Fu;
            if (ci) s->native_fb[py * PAC_NATIVE_W + px] = s->colors[ci];
        }
    }
}

static void render(PacmanState *s) {
    /* The tiles: opaque, a palette (colour RAM bits 0-4) each. */
    for (int row = 0; row < 28; row++)
        for (int col = 0; col < 36; col++) {
            unsigned off = tile_offset(col, row);
            const uint8_t (*t)[8] = s->tiles[s->vram[off]];
            const uint8_t *lut = &s->prom_lookup[(s->cram[off] & 0x1Fu) * 4];
            for (int y = 0; y < 8; y++) {
                uint32_t *o = &s->native_fb[(row * 8 + y) * PAC_NATIVE_W + col * 8];
                for (int x = 0; x < 8; x++) o[x] = s->colors[lut[t[y][x]] & 0x0Fu];
            }
        }
    /* The sprites, 7 first so that 0 is on top. Their position registers
     * count from the far corner: x = 272 - X, y = Y - 31. Sprites 0-2 come
     * out a pixel off on the real board; drawn a line lower here they
     * match it (MAME's observation). Each is drawn again 256 to the left
     * for the wrap the counters give. */
    for (int n = 7; n >= 0; n--) {
        int sx = 272 - s->sprite_xy[2 * n + 1];
        int sy = s->sprite_xy[2 * n] - 31 + (n <= 2 ? 1 : 0);
        draw_sprite(s, n, sx, sy);
        draw_sprite(s, n, sx - 256, sy);
    }
    /* Flip screen (cocktail, player 2's turn): the picture turned round. */
    bool flip = s->latch & 0x08u;
    /* The monitor is on its side, turned clockwise: the board's top-left
     * is the player's top-right. */
    for (int y = 0; y < PAC_NATIVE_H; y++)
        for (int x = 0; x < PAC_NATIVE_W; x++) {
            uint32_t p = flip ? s->native_fb[(PAC_NATIVE_H - 1 - y) * PAC_NATIVE_W + (PAC_NATIVE_W - 1 - x)]
                              : s->native_fb[y * PAC_NATIVE_W + x];
            s->screen_fb[x * PAC_SCREEN_W + (PAC_SCREEN_W - 1 - y)] = p;
        }
}

/* ── Stepping ────────────────────────────────────────────────────────────── */

static void vblank(PacmanState *s) {
    render(s);
    if (s->latch & 1u) s->cpu->int_line = true;
    /* The watchdog counts VBLANKs; 16 without a kick reset the board. */
    if (++s->watchdog >= 16) {
        if (s->watchdog_resets++ < 3)
            fprintf(stderr, "pacman: watchdog reset at PC %04X\n", s->cpu->pc);
        board_reset(s);
    }
    s->frames++;
    s->frame_done = true;
}

/* One instruction, then the scanlines it passed. */
static void pac_insn(void *ud) {
    PacmanState *s = ud;
    z80_step(s->cpu);
    while (s->cpu->cycles >= s->next_line) {
        s->next_line += PAC_LINE_CYCLES;
        if (++s->line == PAC_LINES) s->line = 0;
        if (s->line == PAC_VBLANK_LINE) vblank(s);
    }
}

/* ── Monitor ─────────────────────────────────────────────────────────────── */

static bool pac_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    if (addr > 0xFFFF) return false;
    *val = pac_peek(ud, (uint16_t)addr);
    return true;
}

static bool pac_mon_write(void *ud, uint64_t addr, uint8_t val) {
    PacmanState *s = ud;
    if (addr > 0xFFFF) return false;
    uint16_t a = pac_decode((uint16_t)addr);
    switch (a & 0xFC00u) {
    case 0x4000: s->vram[a & 0x3FFu] = val; return true;
    case 0x4400: s->cram[a & 0x3FFu] = val; return true;
    case 0x4C00: s->ram[a & 0x3FFu] = val; return true;
    default: return false;
    }
}

static void pac_mon_cpu_state(void *ud, char *buf, size_t len) {
    z80_format_state(((const PacmanState *)ud)->cpu, buf, len);
}

static uint8_t dis_peek(void *ud, uint16_t a) { return pac_peek(ud, a); }

static GemuMonCmd cmd_disas(GemuMonitor *mon, const char *args, void *ud) {
    PacmanState *s = ud;
    char a1[64] = "", a2[32] = "";
    sscanf(args, "%63s %31s", a1, a2);
    uint64_t addr = s->cpu->pc;
    if (a1[0] && !gemu_monitor_parse_addr(mon, a1, &addr)) {
        gemu_monitor_printf(mon, "disas: bad address '%s'\n", a1);
        return GEMU_MON_NONE;
    }
    int count = a2[0] ? atoi(a2) : 16;
    if (count <= 0 || count > 1000) count = 16;
    uint16_t pc = (uint16_t)addr;
    for (int i = 0; i < count; i++) {
        const char *label = gemu_monitor_symbol_name(mon, pc);
        if (label) gemu_monitor_printf(mon, "        %s:\n", label);
        char text[64], bytes[16] = "";
        int len = z80_disasm(dis_peek, s, pc, text, sizeof(text));
        for (int b = 0; b < len; b++)
            snprintf(bytes + strlen(bytes), sizeof(bytes) - strlen(bytes), "%02X ",
                     dis_peek(s, (uint16_t)(pc + b)));
        gemu_monitor_printf(mon, "%s%04X  %-12s %s\n", pc == s->cpu->pc ? ">" : " ", pc, bytes, text);
        pc = (uint16_t)(pc + len);
    }
    return GEMU_MON_NONE;
}

/* dip [<name> <value>]: the DIP switches and the board's other switches. */
static GemuMonCmd cmd_dip(GemuMonitor *mon, const char *args, void *ud) {
    PacmanState *s = ud;
    char name[32] = "", val[32] = "";
    int n = sscanf(args, "%31s %31s", name, val);
    if (n == 2 && strcmp(name, "list")) {
        for (int i = 0; i < N_DIPS; i++) {
            if (strcmp(name, dips[i].name)) continue;
            for (unsigned v = 0; v < 4; v++)
                if (dips[i].values[v] && !strcasecmp(val, dips[i].values[v])) {
                    s->dsw1 = (uint8_t)((s->dsw1 & ~dips[i].mask) | (v << dip_shift(dips[i].mask)));
                    gemu_monitor_printf(mon, "%s = %s (the game reads the switches at reset)\n",
                                        name, dips[i].values[v]);
                    return GEMU_MON_NONE;
                }
            gemu_monitor_printf(mon, "dip: %s is one of:", name);
            for (unsigned v = 0; v < 4; v++)
                if (dips[i].values[v]) gemu_monitor_printf(mon, " %s", dips[i].values[v]);
            gemu_monitor_printf(mon, "\n");
            return GEMU_MON_NONE;
        }
        bool on = !strcmp(val, "on") || !strcmp(val, "1");
        if (!on && strcmp(val, "off") && strcmp(val, "0")) {
            gemu_monitor_printf(mon, "dip: unknown '%s %s' (dip lists them)\n", name, val);
            return GEMU_MON_NONE;
        }
        if (!strcmp(name, "cabinet") || !strcmp(name, "cocktail")) { s->cocktail = on; return GEMU_MON_NONE; }
        if (!strcmp(name, "test"))      { s->test_switch = on; return GEMU_MON_NONE; }
        if (!strcmp(name, "rack_test")) { s->rack_test = on; return GEMU_MON_NONE; }
        gemu_monitor_printf(mon, "dip: unknown switch '%s' (dip lists them)\n", name);
        return GEMU_MON_NONE;
    }
    gemu_monitor_printf(mon, "DSW1 = %02X\n", s->dsw1);
    for (int i = 0; i < N_DIPS; i++) {
        unsigned v = (s->dsw1 & dips[i].mask) >> dip_shift(dips[i].mask);
        gemu_monitor_printf(mon, "  %-11s %-14s  %s\n", dips[i].name,
                            dips[i].values[v] ? dips[i].values[v] : "?", dips[i].what);
    }
    gemu_monitor_printf(mon, "  %-11s %-14s  upright (off) or cocktail table (on)\n", "cocktail",
                        s->cocktail ? "on" : "off");
    gemu_monitor_printf(mon, "  %-11s %-14s  the service-mode switch (also F2)\n", "test",
                        s->test_switch ? "on" : "off");
    gemu_monitor_printf(mon, "  %-11s %-14s  skip levels while on (also F1, held)\n", "rack_test",
                        s->rack_test ? "on" : "off");
    gemu_monitor_printf(mon, "usage: dip <name> <value>\n");
    return GEMU_MON_NONE;
}

/* sendkey <action>[-<action>...] [frames]: hold controls for some frames. */
static GemuMonCmd cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    PacmanState *s = ud;
    char keys[256] = "";
    int frames = 10;
    if (sscanf(args, "%255s %d", keys, &frames) < 1) {
        gemu_monitor_printf(mon, "usage: sendkey <action>[-<action>...] [frames]\n");
        return GEMU_MON_NONE;
    }
    uint32_t mask = 0;
    for (char *tok = strtok(keys, "-"); tok; tok = strtok(NULL, "-")) {
        int i;
        for (i = 0; i < ACT_COUNT; i++) if (!strcmp(pacman_actions[i].name, tok)) break;
        if (i == ACT_COUNT) {
            gemu_monitor_printf(mon, "sendkey: unknown action '%s'; one of:", tok);
            for (i = 0; i < ACT_COUNT; i++) gemu_monitor_printf(mon, " %s", pacman_actions[i].name);
            gemu_monitor_printf(mon, "\n");
            return GEMU_MON_NONE;
        }
        mask |= pacman_actions[i].bit;
    }
    s->inject_mask = mask;
    s->inject_frames = frames > 0 ? frames : 1;
    return GEMU_MON_NONE;
}

/* frame [n]: run n frames (default 1), then pause. */
static GemuMonCmd cmd_frame(GemuMonitor *mon, const char *args, void *ud) {
    PacmanState *s = ud;
    (void)mon;
    int n = args[0] ? atoi(args) : 1;
    s->stop_frames = n > 0 ? (uint32_t)n : 1u;
    return GEMU_MON_CONT;
}

static bool pac_screendump(void *ud, const char *path) {
    PacmanState *s = ud;
    return gemu_screendump_argb(path, s->screen_fb, PAC_SCREEN_W, PAC_SCREEN_H);
}

/* ── Input ───────────────────────────────────────────────────────────────── */

static void handle_input(PacmanState *s) {
    uint32_t h = s->held;
    if (s->inject_frames > 0) { h |= s->inject_mask; s->inject_frames--; }
    uint32_t pressed = h & ~s->prev_held;
    uint32_t prev = s->prev_held;
    s->prev_held = h;
    s->held = h;
    joy_restrict(joy_bits(h, ACT_P1_UP), joy_bits(prev, ACT_P1_UP), &s->joy_last[0]);
    joy_restrict(joy_bits(h, ACT_P2_UP), joy_bits(prev, ACT_P2_UP), &s->joy_last[1]);
    s->rack_test = (h & GEMU_ACTION(ACT_RACK_TEST)) != 0;
    if (pressed & GEMU_ACTION(ACT_TEST)) {
        s->test_switch = !s->test_switch;
        printf("pacman: test switch %s\n", s->test_switch ? "on (service mode)" : "off");
    }
}

/* ── Setup ───────────────────────────────────────────────────────────────── */

static bool load_file(const char *path, uint8_t *dst, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "pacman: cannot open '%s'\n", path); return false; }
    size_t n = fread(dst, 1, size, f);
    fclose(f);
    if (n != size) { fprintf(stderr, "pacman: '%s' is %zu bytes, not %zu\n", path, n, size); return false; }
    return true;
}

static bool load_roms(PacmanState *s, const Z80Config *cfg) {
    unsigned have_prog = 0;
    bool have_tiles = false, have_sprites = false;
    for (int i = 0; i < cfg->n_roms; i++) {
        const Z80RomLoad *r = &cfg->roms[i];
        if (!r->region) {
            fprintf(stderr, "pacman: '%s': use -rom DIR or the .zip so the ROMs are identified\n", r->path);
            return false;
        }
        bool ok = true;
        if (!strcmp(r->region, "program") && r->addr < 0x4000 && !(r->addr & 0xFFF)) {
            ok = load_file(r->path, s->rom + r->addr, 0x1000);
            have_prog |= 1u << (r->addr >> 12);
        } else if (!strcmp(r->region, "tiles")) {
            ok = have_tiles = load_file(r->path, s->tile_rom, sizeof s->tile_rom);
        } else if (!strcmp(r->region, "sprites")) {
            ok = have_sprites = load_file(r->path, s->sprite_rom, sizeof s->sprite_rom);
        } else if (!strcmp(r->region, "palette")) {
            ok = s->have_palette = load_file(r->path, s->prom_palette, sizeof s->prom_palette);
        } else if (!strcmp(r->region, "lookup")) {
            ok = s->have_lookup = load_file(r->path, s->prom_lookup, sizeof s->prom_lookup);
        } else if (!strcmp(r->region, "wave")) {
            ok = s->have_wave = load_file(r->path, s->prom_wave, sizeof s->prom_wave);
        }   /* "timing" (3M): the WSG's sequencer, modelled, not read */
        if (!ok) return false;
    }
    if (have_prog != 0xF || !have_tiles || !have_sprites) {
        fprintf(stderr, "pacman: the program ROMs (6E 6F 6H 6J) and the graphics ROMs (5E 5F) are required\n");
        return false;
    }
    if (!s->have_palette || !s->have_lookup)
        fprintf(stderr, "pacman: colour PROMs 82s123.7f and 82s126.4a not found - the picture is grey\n");
    if (!s->have_wave) {
        fprintf(stderr, "pacman: sound PROM 82s126.1m not found - the sound uses stand-in waveforms\n");
        synth_waveforms(s->prom_wave);
    }
    return true;
}

/* ── The core machine ────────────────────────────────────────────────────────
 * board (pacman-board): the RAM, the latch, the inputs, the video timing
 * and the sound's stream; cpu (z80): the executor at 3.072 MHz, an
 * instruction at a time through pac_insn; wsg (namco-wsg). The "program"
 * space is the monitor's view of the memory; the CPU's own accesses go
 * through pac_read/pac_write. */
typedef struct PacmanCore {
    GemuMachine *machine;
    GemuDevice  *board, *cpu, *wsg;
    GemuSpace   *prog;
    GemuStream  *sound;
    GemuScreen  *screen;
} PacmanCore;

static void sound_sync(PacmanState *s) {
    if (s->core && s->core->sound) gemu_stream_update(s->core->sound);
}

static void pac_watch_hit(PacmanState *s) {
    if (s->core) gemu_z80_end_run(s->core->cpu, GEMU_Z80_STOPPED);
}

static void pac_board_describe(GemuDevice *d, char *buf, size_t len) {
    const PacmanState *s = *(PacmanState **)d->priv;
    snprintf(buf, len, "line %u, frame %llu; latch %02X (irq %s, sound %s%s); vector %02X; "
             "watchdog %u; DSW1 %02X; coins %u",
             s->line, (unsigned long long)s->frames, s->latch, s->latch & 1 ? "on" : "off",
             s->latch & 2 ? "on" : "off", s->latch & 8 ? ", flipped" : "", s->int_vector,
             s->watchdog, s->dsw1, s->coins);
}

/* After a load: the picture follows from the RAM (a save is taken at a
 * frame's end, so it is the frame that was showing), the data bus byte
 * from the vector latch. */
static void pac_board_post_load(GemuDevice *d) {
    PacmanState *s = *(PacmanState **)d->priv;
    s->cpu->int_data = s->int_vector;
    render(s);
}

static const GemuDeviceType pac_board_type = {
    .name = "pacman-board", .desc = "Pac-Man board (RAM, latch, inputs, video timing)",
    .size = sizeof(PacmanState *), .describe = pac_board_describe,
    .post_load = pac_board_post_load,
};

#define B(field) ok &= GEMU_STATE_MEMBER(d, "", s, field)
/* Saved: the RAM, the latches, the switches, the timing, the filter. Not
 * saved: the ROMs and what is decoded from them, the keys held. */
static bool pac_board_state(PacmanState *s, GemuDevice *d) {
    bool ok = true;
    B(vram); B(cram); B(ram); B(sprite_xy); B(latch); B(int_vector); B(watchdog);
    B(dsw1); B(rack_test); B(test_switch); B(cocktail); B(coins);
    B(line); B(next_line); B(frames); B(joy_last);
    B(lp); B(dc_x); B(dc_y);
    return ok;
}
#undef B

static uint64_t pac_insns(const PacmanState *s) { return gemu_z80_insns(s->core->cpu); }

static bool hook_stop_before(void *ud) {
    PacmanState *s = ud;
    return gemu_monitor_check_exec(s->monitor, s->cpu->pc);
}
static bool hook_done(void *ud) {
    PacmanState *s = ud;
    return s->step_to ? pac_insns(s) >= s->step_to : s->frame_done;
}

static void pac_set_hooks(PacmanState *s) {
    GemuZ80Hooks h = { .insn = pac_insn, .done = hook_done, .ud = s };
    if (!s->step_to && gemu_monitor_has_exec_breakpoints(s->monitor)) h.stop_before = hook_stop_before;
    gemu_z80_set_hooks(s->core->cpu, &h);
}

static void pac_screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip) {
    PacmanState *s = ud;
    for (int y = clip->y0; y < clip->y1; y++)
        memcpy(bmp->pix + (size_t)y * (size_t)bmp->stride, s->screen_fb + (size_t)y * PAC_SCREEN_W,
               PAC_SCREEN_W * sizeof(uint32_t));
}

static void pac_sound_out(void *ud, const float *samples, size_t frames) {
    gemu_audio_queue(ud, samples, frames);
}

static bool pac_core_build(PacmanState *s) {
    PacmanCore *c = s->core = calloc(1, sizeof *c);
    if (!c || !(c->machine = gemu_machine_new("pacman"))) return false;
    bool ok = (c->board = gemu_device_add(c->machine, &pac_board_type, "board", NULL, NULL)) &&
              (c->cpu = gemu_device_add(c->machine, &gemu_z80_type, "cpu", NULL, NULL)) &&
              (c->wsg = gemu_device_add(c->machine, &gemu_namco_wsg_type, "wsg", NULL, NULL));
    if (ok) {
        *(PacmanState **)c->board->priv = s;
        ok = pac_board_state(s, c->board) &&
             (c->sound = gemu_stream_new(c->board, "sound", 1, PAC_WSG_RATE, sound_update, s)) &&
             gemu_machine_init(c->machine);
    }
    if (ok) {
        s->cpu = gemu_z80(c->cpu);
        s->wsg = gemu_namco_wsg(c->wsg);
        s->wsg->wave = s->prom_wave;
        s->cpu->read = pac_read;  s->cpu->write = pac_write;
        s->cpu->in = pac_in;      s->cpu->out = pac_out;
        s->cpu->ud = s;
        GemuSpace *p = c->prog = gemu_space_new(c->machine, "program", 16, 8, GEMU_LITTLE_ENDIAN);
        ok = p &&
             gemu_space_map_ram(p, 0x0000, sizeof s->rom, s->rom, GEMU_MAP_READONLY, 0) &&
             gemu_space_map_ram(p, 0x4000, sizeof s->vram, s->vram, 0, 0) &&
             gemu_space_map_ram(p, 0x4400, sizeof s->cram, s->cram, 0, 0) &&
             gemu_space_map_ram(p, 0x4C00, sizeof s->ram, s->ram, 0, 0) &&
             gemu_z80_exec(c->cpu, (uint64_t)s->clock_hz, NULL) &&
             (c->screen = gemu_screen_new(c->board, "screen")) &&
             gemu_screen_set_size(c->screen, PAC_SCREEN_W, PAC_SCREEN_H);
    }
    if (ok) {
        gemu_screen_set_update(c->screen, pac_screen_update, s);
        pac_set_hooks(s);
        ok = gemu_machine_start(c->machine);
    }
    if (!ok) {
        fprintf(stderr, "pacman: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    return true;
}

PacmanState *pacman_create(const Z80Config *cfg) {
    PacmanState *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->cfg = cfg;
    s->clock_hz = cfg->clock_hz;
    s->monitor = gemu_monitor_create();
    if (!load_roms(s, cfg)) { pacman_destroy(s); return NULL; }
    decode_graphics(s);
    build_colors(s);
    if (!pac_core_build(s)) { pacman_destroy(s); return NULL; }

    s->dsw1 = PAC_DSW1_DEFAULT;
    s->next_line = PAC_LINE_CYCLES;
    power_on(s);

    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = pac_mon_read, .write = pac_mon_write, .ud = s,
        .addr_bits = 16, .big_endian = false });
    gemu_monitor_set_cpu_state_cb(s->monitor, pac_mon_cpu_state, s);
    gemu_monitor_set_screendump_cb(s->monitor, pac_screendump, s);
    gemu_monitor_register_rom(s->monitor, 0x0000, sizeof s->rom, "program ROM");
    gemu_monitor_bind(s->monitor, "disas", cmd_disas, s);
    gemu_monitor_bind(s->monitor, "dipswitch", cmd_dip, s);
    gemu_monitor_bind(s->monitor, "sendkey", cmd_sendkey, s);
    gemu_monitor_bind(s->monitor, "frame", cmd_frame, s);
    gemu_monitor_attach_machine(s->monitor, s->core->machine, "program");

    if (gemu_display_wanted(cfg->display_type)) {
        GemuDisplayConfig dc = {
            .fb_width = PAC_SCREEN_W, .fb_height = PAC_SCREEN_H,
            .scale = cfg->display_scale,
            .aspect_w = 3, .aspect_h = 4,    /* a 4:3 tube on its side */
            .actions = pacman_actions, .n_actions = ACT_COUNT,
            .ini_section = "pacman",
            .monitor = s->monitor,
        };
        s->display = gemu_display_create(cfg->display_type, &dc);
        if (!s->display) { pacman_destroy(s); return NULL; }
        s->audio_dev = gemu_audio_open("pacman", PAC_AUDIO_RATE);
        if (!s->audio_dev) fprintf(stderr, "pacman: no audio (continuing silently)\n");
    }
    gemu_mixer_set_output(s->core->machine, PAC_AUDIO_RATE, 1,
                          s->audio_dev ? pac_sound_out : NULL, s->audio_dev);
    return s;
}

void pacman_destroy(PacmanState *s) {
    if (!s) return;
    if (s->core) {
        gemu_machine_free(s->core->machine);
        free(s->core);
    }
    gemu_audio_close(s->audio_dev);
    gemu_display_destroy(s->display);
    gemu_monitor_destroy(s->monitor);
    free(s);
}

/* ── Run loop ────────────────────────────────────────────────────────────── */

/* One frame: the controls, then the machine to the next VBLANK (a run is
 * given two frames' T-states, in case of a breakpoint); its sound goes out. */
static void pacman_frame(PacmanState *s) {
    handle_input(s);
    GemuMachine *m = s->core->machine;
    s->frame_done = false;
    pac_set_hooks(s);
    uint64_t budget = 2ull * PAC_LINES * PAC_LINE_CYCLES;
    gemu_machine_run_until(m, gemu_machine_time(m) + gemu_clocks((uint64_t)s->clock_hz, budget));
    gemu_mixer_run(m);
}

static void pacman_step(PacmanState *s, uint32_t n) {
    if (!n) return;
    GemuMachine *m = s->core->machine;
    s->step_to = pac_insns(s) + n;
    pac_set_hooks(s);
    while (pac_insns(s) < s->step_to)
        gemu_machine_run_until(m, gemu_machine_time(m) + gemu_clocks((uint64_t)s->clock_hz, 1000000));
    s->step_to = 0;
}

void pacman_run(PacmanState *s, const Z80Config *cfg) {
    gemu_monitor_start(s->monitor);
    GemuMachine *m = s->core->machine;
    bool quit = false;
    while (!quit) {
        s->held = 0;
        if (s->display) {
            s->held = gemu_display_poll(s->display);
            if (gemu_display_should_quit(s->display)) break;
            if (gemu_display_reset_requested(s->display)) {
                gemu_display_clear_flags(s->display);
                board_reset(s);
            }
        }
        GemuMonCmd cmd;
        while ((cmd = gemu_monitor_poll(s->monitor)) != GEMU_MON_NONE) {
            if (cmd == GEMU_MON_QUIT) {
                if (cfg->no_shutdown) gemu_monitor_shutdown_or_pause(s->monitor, true);
                else { quit = true; break; }
            } else if (cmd == GEMU_MON_RESET) {
                board_reset(s);
            } else if (cmd == GEMU_MON_STEP) {
                pacman_step(s, gemu_monitor_step_count(s->monitor));
            }
        }
        if (quit) break;
        bool paused = gemu_monitor_is_paused(s->monitor);
        if (s->display) gemu_display_set_paused(s->display, paused);

        if (!paused) {
            pacman_frame(s);
            if (s->stop_frames && --s->stop_frames == 0) gemu_monitor_pause(s->monitor);
        }
        if (s->display) gemu_display_render(s->display, s->screen_fb, PAC_SCREEN_W, PAC_SCREEN_H);

        if (!paused) {
            gemu_machine_pace(m, 0);
        } else {
            gemu_machine_pace_reset(m);
            gemu_sleep_ms(16);
        }
    }
    gemu_monitor_stop(s->monitor);
    printf("pacman: %llu frames, %llu T-states, %llu instructions\n",
           (unsigned long long)s->frames, (unsigned long long)s->cpu->cycles,
           (unsigned long long)pac_insns(s));
}
