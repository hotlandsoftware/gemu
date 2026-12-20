#pragma once
/*
 * The Apple I's terminal (its video section): 24 rows of 40 characters
 * from the Signetics 2513 character ROM (or a built-in look-alike), the
 * cursor, and the keys typed waiting for the PIA.  Shown in the GEMU
 * window; with curses or no display it keeps the text (the machine prints
 * instead).  The machine (machine_apple1.c) feeds it the characters PB0-6
 * carries and takes the keys from it.
 */
#include "mos6502cfg.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include <stdbool.h>
#include <stdint.h>

#define A1_COLS        40
#define A1_ROWS        24
#define A1_CELL_W      7
#define A1_CELL_H      8
#define A1_SCALE       3     /* the window's size unless -scale is given */
#define A1_FB_W        (A1_COLS * A1_CELL_W)
#define A1_FB_H        (A1_ROWS * A1_CELL_H)
#define A1_CHARGEN_SIZE 512u

/* The terminal (the Apple I's video section): 24 rows of 40 characters,
 * the cursor, the keys typed and the character ROM; shown in the GEMU
 * window (gd: NULL for curses, which prints, or no display at all). */
struct Apple1Display {
    GemuDisplay  *gd;
    uint8_t       px[A1_FB_W * A1_FB_H];  /* the last picture: 0 black, 1 white */
    bool          shown;                  /* gd has been given px */
    uint8_t       screen[A1_ROWS][A1_COLS];
    int           row;
    int           col;
    bool          dirty;
    bool          cursor_phase;
    bool          quit;
    uint8_t       kbuf[64];
    int           khead;
    int           ktail;
    uint8_t       chargen[A1_CHARGEN_SIZE];
    bool          have_chargen;
    MosCharGenType cg;
};

typedef struct Apple1Display Apple1Display;

Apple1Display *apple1_display_create(const MosConfig *cfg, GemuMonitor *monitor);
void    apple1_display_destroy(Apple1Display *d);
/* Blank, the cursor home, no keys waiting. */
void    apple1_display_clear(Apple1Display *d);
/* A character to the screen: CR moves to the next line, scrolling. */
void    apple1_display_putc(Apple1Display *d, uint8_t ch);

/* The keys typed, in order (64 waiting at most). */
void    apple1_display_kpush(Apple1Display *d, uint8_t ch);
bool    apple1_display_key_available(Apple1Display *d);
uint8_t apple1_display_read_key(Apple1Display *d);

/* The window's events: typed characters queued, close noted (d->quit), and
 * the menu's Reset (reset(ud), before the keys typed with it). */
void    apple1_display_poll(Apple1Display *d, void (*reset)(void *ud), void *ud);
/* To the window, when the text or the cursor's blink changed. */
void    apple1_display_render(Apple1Display *d, bool paused);
void    apple1_display_set_paused(Apple1Display *d, bool paused);
/* The terminal as ARGB, A1_FB_W x A1_FB_H, the cursor shown or not. */
void    apple1_display_render_argb(const Apple1Display *d, uint32_t *argb, int stride, bool cursor_phase);
