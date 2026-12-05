#pragma once
/*
 * Pac-Man (Namco 1980; Midway's licensed US version): the arcade board.
 *
 *   CPU      Z80A at 18.432 MHz / 6 = 3.072 MHz
 *   ROM      16 KB of program in four 2532s (6E 6F 6H 6J) at 0000h
 *   RAM      1 KB video RAM (tile numbers), 1 KB colour RAM (a palette per
 *            tile), 1 KB work RAM whose last 16 bytes are the sprites'
 *            numbers and colours; the sprites' positions are 16 more
 *            write-only bytes at 5060h
 *   Video    36 x 28 tiles of 8 x 8 (5E: 256 tiles) and 8 sprites of
 *            16 x 16 (5F: 64 sprites), 2 bits a pixel; a 4-colour palette
 *            per tile/sprite from PROM 4A (64 palettes), each of its
 *            entries one of the 16 colours of PROM 7F (3 bits red, 3 green,
 *            2 blue, through resistors). 288 x 224, the monitor turned on its
 *            side: the player sees 224 x 288
 *   Timing   6.144 MHz pixel clock, 384 x 264 a frame: 60.61 Hz; the CPU
 *            gets 192 T-states a line, 50,688 a frame
 *   Sound    the Namco WSG (audio/namco_wsg.h): 3 voices, waveforms in
 *            PROM 1M, 96 kHz
 *
 * Memory (A15 is not connected: 8000h-FFFFh is 0000h-7FFFh again):
 *   0000-3FFF  program ROM
 *   4000-43FF  video RAM          4400-47FF  colour RAM
 *   4800-4BFF  nothing (reads BFh)
 *   4C00-4FEF  work RAM           4FF0-4FFF  sprite number/flip, colour
 *   5000-503F  R: IN0  joystick 1, rack test, coins, service (active low)
 *              W: the 74LS259 latch, a bit per address 5000-5007:
 *                 0 interrupt enable, 1 sound enable, 2 (unused), 3 flip
 *                 screen, 4-5 start lamps, 6 coin lockout, 7 coin counter
 *   5040-507F  R: IN1  joystick 2, test switch, starts, cabinet type
 *              W: 5040-505F the WSG's registers, 5060-506F sprite x/y
 *   5080-50BF  R: DSW1, the DIP switches (coins, lives, bonus, difficulty,
 *              ghost names)
 *   50C0-50FF  W: kick the watchdog (16 frames without one: reset)
 *   6000-7FFF  4000-5FFF again
 * I/O: a write to any port is the interrupt vector (the byte the board puts
 * on the data bus when the Z80 acknowledges, IM 2).
 *
 * The interrupt: VBLANK (line 224) sets a flip-flop that pulls /INT while
 * latch bit 0 is set; writing 0 to bit 0 clears it, which the game's
 * handler does first thing.
 */
#include "z80.h"
#include "z80cfg.h"
#include "namco_wsg.h"
#include "gemu/monitor.h"
#include "gemu/gemu_display.h"
#include "gemu/audio_out.h"
#include <stdbool.h>
#include <stdint.h>

#define PAC_CLOCK_HZ    3072000u     /* 18.432 MHz / 6 */
#define PAC_LINE_CYCLES 192          /* 384 pixels at 6.144 MHz, in CPU clocks */
#define PAC_LINES       264
#define PAC_VBLANK_LINE 224
#define PAC_NATIVE_W    288          /* as the board draws it */
#define PAC_NATIVE_H    224
#define PAC_SCREEN_W    224          /* as the player sees it (monitor rotated) */
#define PAC_SCREEN_H    288
#define PAC_WSG_RATE    (PAC_CLOCK_HZ / 32)   /* 96 kHz */
#define PAC_AUDIO_RATE  48000

struct PacmanCore;

typedef struct PacmanState {
    struct PacmanCore *core;
    Z80          *cpu;              /* the devices' chips */
    NamcoWsg     *wsg;
    const Z80Config *cfg;
    double        clock_hz;

    /* The ROMs and PROMs */
    uint8_t   rom[0x4000];
    uint8_t   tile_rom[0x1000], sprite_rom[0x1000];
    uint8_t   prom_palette[32];     /* 7F: 82S123 */
    uint8_t   prom_lookup[256];     /* 4A: 82S126 */
    uint8_t   prom_wave[256];       /* 1M: 82S126 */
    bool      have_palette, have_lookup, have_wave;

    /* RAM and the board's latches */
    uint8_t   vram[0x400], cram[0x400], ram[0x400];   /* ram: 4C00-4FFF */
    uint8_t   sprite_xy[16];        /* 5060-506F */
    uint8_t   latch;                /* the 74LS259, bit n = 5000h + n */
    uint8_t   int_vector;
    uint8_t   watchdog;             /* frames since the last kick */
    uint32_t  watchdog_resets;
    uint8_t   dsw1;
    bool      rack_test, test_switch, cocktail;
    uint32_t  coins;                /* the coin counter's clicks */

    /* Video timing */
    uint16_t  line;
    uint64_t  next_line;            /* T-state the next line starts */
    uint64_t  frames;
    bool      frame_done;
    uint64_t  step_to;
    uint32_t  stop_frames;          /* monitor "frame N": pause after N */

    /* Decoded graphics and the colours (from the ROMs/PROMs; not saved) */
    uint8_t   tiles[256][8][8];     /* [tile][y][x] 2-bit pixels, the board's orientation */
    uint8_t   sprites[64][16][16];
    uint32_t  colors[32];           /* 7F's colours as ARGB */
    uint32_t  native_fb[PAC_NATIVE_H * PAC_NATIVE_W];
    uint32_t  screen_fb[PAC_SCREEN_W * PAC_SCREEN_H];

    /* Controls */
    uint32_t  held, prev_held, inject_mask;
    int       inject_frames;
    uint8_t   joy_last[2];          /* the 4-way restrictor: last direction pressed */

    /* Audio: the WSG at 96 kHz, then the board's filter */
    GemuAudioOut *audio_dev;
    double    lp, dc_x, dc_y;

    GemuDisplay *display;
    GemuMonitor *monitor;
} PacmanState;

PacmanState *pacman_create (const Z80Config *cfg);
void         pacman_run    (PacmanState *s, const Z80Config *cfg);
void         pacman_destroy(PacmanState *s);
