#pragma once
/*
 * TIA - Television Interface Adaptor (Atari 2600 video, sound and inputs).
 *
 * Emulated one color clock at a time: 228 clocks per scanline, 68 of them
 * horizontal blank, 3 per CPU cycle.  The machine runs the TIA up to the
 * CPU's current cycle before every bus access, so register writes land on
 * the exact color clock they do on hardware.
 *
 * Objects (two players, two missiles, the ball) are modelled the way the
 * chip builds them: each has a 160-state position counter clocked once per
 * visible color clock, plus the extra clocks HMOVE sends during horizontal
 * blank.  A start decode on the counter (and, for players and missiles, the
 * NUSIZ copy decodes 16/32/64 clocks later) begins drawing after a fixed
 * delay.  That reproduces the documented behaviour: RESPx in the visible
 * area places a player 5 pixels on (missiles and ball 4), RESPx during
 * HBLANK puts it at pixel 3 (2), the main copy isn't drawn on the line it
 * was reset on, HMOVE moves objects by its value with the 8-clock HBLANK
 * extension ("comb"), and HMOVE late in a line moves them 8 further.
 * Register writes take effect after the chip's per-register delays.
 *
 * Frames are delimited by VSYNC (or forced after TIA_MAX_LINES lines when a
 * program never sends one).  Each frame is stored as COLUxx values per
 * scanline; the machine picks the visible window and palette.
 */
#include "tia_sound.h"
#include <stdbool.h>
#include <stdint.h>

#define TIA_LINE_CLOCKS 228
#define TIA_HBLANK      68
#define TIA_WIDTH       160
#define TIA_MAX_LINES   320
#define TIA_NTSC_LINES  262   /* a standard NTSC frame (the program decides) */
#define TIA_CLOCKS_PER_CPU 3  /* the 6507's clock is the colour clock / 3 */
#define TIA_SOUND_DIV   114   /* the sound's clock: colour clock / 114, two a line */

typedef struct {
    uint8_t counter;     /* position counter, 0-159 */
    bool    rendering;   /* a copy is being drawn */
    int8_t  render;      /* render counter: negative during the start delay */
    uint8_t sample;      /* players: graphics bit being shown, 0-7 */
    uint8_t copy;        /* which copy is drawing (1 = main) */
    uint8_t decode;      /* NUSIZ decode table */
    uint8_t width;       /* missiles/ball: pixels; players: clocks per bit (divider) */
    uint8_t eff_width;   /* missile/ball width in "starfield" HMOVE mode */
    uint8_t divider_pending;     /* players: NUSIZ size change in progress */
    int8_t  divider_change;      /* players: clocks until it takes effect, -1 = none */
    uint8_t trip;        /* players: render value of the first pixel (0, or 1 when wide) */
    bool    on;          /* output this color clock */
    bool    moving;      /* receiving HMOVE clocks */
    uint8_t hm_clocks;   /* HMOVE clocks this object takes: (HMxx >> 4) ^ 8 */
    uint8_t last_move;   /* ball: counter at the last HMOVE clock */
} TiaObject;

typedef struct {
    uint64_t when;       /* color clock the write takes effect on */
    uint8_t  reg, val;
} TiaDelayedWrite;

#define TIA_DELAY_QUEUE 16

typedef struct Tia {
    uint64_t clock;      /* color clocks run since power-on */
    int      hctr;       /* color clock within the line, 0-227 */
    int      scanline;   /* line within the current frame */
    bool     hblank;
    bool     ext_hblank; /* HMOVE extended this line's HBLANK to 76 clocks */

    /* Registers */
    uint8_t  vsync, vblank;
    uint8_t  nusiz[2], colup[2], colupf, colubk, ctrlpf, pf[3];
    bool     refp[2];
    uint8_t  grp_new[2], grp_old[2];
    bool     enam[2], enabl_new, enabl_old;
    bool     vdelp[2], vdelbl, resmp[2];

    TiaObject p[2], m[2], bl;
    bool     pf_bit;     /* playfield bit latched for the current 4-clock column */
    bool     pf_reflect; /* CTRLPF reflect, latched at the start of each half */

    bool     movement;   /* HMOVE in progress */
    uint8_t  movement_clock;

    uint8_t  cx[8];      /* collision latches as read: CXM0P..CXPPMM, bits 7/6 */

    /* Inputs */
    bool     fire[2];        /* INPT4/INPT5 buttons, true = pressed */
    bool     latch_inputs;   /* VBLANK bit 6 */
    bool     latch[2];       /* latched button state, false once pressed */
    uint64_t pot_start;      /* clock the paddle capacitors were released */
    uint32_t pot_charge[4];  /* clocks for INPT0-3 to charge; UINT32_MAX = never */

    TiaDelayedWrite dq[TIA_DELAY_QUEUE];
    int      dq_n;

    /* Frame output: COLUxx per pixel (bit 0 clear), 0 = black. */
    uint8_t  fb[2][TIA_MAX_LINES][TIA_WIDTH];
    int      draw;            /* fb being drawn; the other holds the last frame */
    bool     frame_ready;     /* a frame finished since the machine last looked */
    uint64_t frame_count;
    int      frame_lines;     /* lines in the last frame */
    int      vsync_end_line;  /* line VSYNC ended on, current frame */
    int      first_lit, last_lit;            /* lines with VBLANK off, current frame */
    int      done_first_lit, done_last_lit;  /* same, last finished frame */
    int      done_vsync_end;
    bool     line_lit;

    /* Debugging */
    bool     debug_colors;   /* fixed colour per object, blanking shown grey */
    uint8_t  hide;           /* TIA_HIDE_* objects left out of the picture */
    bool     debug_view;     /* fill dbg[] below */
    /* Every color clock of every line (HBLANK included), for the debugger's
     * full-frame view: the colour, with bit 0 set where the TV is blanked
     * (HBLANK, VBLANK) and the picture would be black. */
    uint8_t  dbg[2][TIA_MAX_LINES][TIA_LINE_CLOCKS];
    uint8_t  dbg_vsync[2][TIA_MAX_LINES];   /* VSYNC was on during the line */

    TiaSound sound;
    uint64_t sound_clock;   /* colour clocks the sound has run (lazy) */
} Tia;

#define TIA_HIDE_P0 0x01u
#define TIA_HIDE_P1 0x02u
#define TIA_HIDE_M0 0x04u
#define TIA_HIDE_M1 0x08u
#define TIA_HIDE_BL 0x10u
#define TIA_HIDE_PF 0x20u

/* The TIA's colour clock at a CPU cycle. */
static inline uint64_t tia_clock_at(uint64_t cpu_cycle) {
    return cpu_cycle * TIA_CLOCKS_PER_CPU;
}
/* WSYNC: the CPU cycles the 6507 is held (RDY low) from the TIA's clock now
 * to the start of the next line. */
static inline uint32_t tia_wsync_cycles(const Tia *t) {
    int left = (TIA_LINE_CLOCKS - t->hctr) % TIA_LINE_CLOCKS;
    return (uint32_t)(left + TIA_CLOCKS_PER_CPU - 1) / TIA_CLOCKS_PER_CPU;
}

/* Horizontal position (0-159) where an object's main copy next starts. */
int     tia_object_x(const Tia *t, const TiaObject *o, int start_delay);

void    tia_init(Tia *t);
void    tia_reset(Tia *t);    /* registers and counters; keeps the sound device */
/* Run until clock reaches target. */
void    tia_run(Tia *t, uint64_t target);
/* Returns true for WSYNC: the CPU must halt until the line ends. */
bool    tia_write(Tia *t, uint16_t addr, uint8_t val);
/* bus: the last value on the data bus, which supplies the undriven bits. */
uint8_t tia_read(Tia *t, uint16_t addr, uint8_t bus);
/* Pure read for the debugger (no side effects). */
uint8_t tia_peek(const Tia *t, uint16_t addr);
/* The last finished frame. */
static inline const uint8_t (*tia_frame(const Tia *t))[TIA_WIDTH] {
    return (const uint8_t (*)[TIA_WIDTH])t->fb[t->draw ^ 1];
}
/* The frame in progress, every color clock (debug view). */
static inline const uint8_t (*tia_dbg_frame(const Tia *t, bool current))[TIA_LINE_CLOCKS] {
    return (const uint8_t (*)[TIA_LINE_CLOCKS])t->dbg[current ? t->draw : t->draw ^ 1];
}
