#pragma once
#include "mos6502.h"
#include "mos6502cfg.h"
#include "antic.h"
#include "pokey.h"
#include "controller/pia6821.h"
#include "a400_cart.h"
#include "a400_sio.h"
#include "gemu/monitor.h"
#include "gemu/gemu_display.h"
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

/*
 * Atari 400 - 6502 @ 1.79 MHz, ANTIC + GTIA video, POKEY keyboard/sound,
 * 6520 PIA joystick ports, 10 KB OS ROM. Reference: MAME a400 driver,
 * Atari 400/800 OS listings (rev A/B), De Re Atari.
 *
 * Memory map ($0000-$FFFF, CPU-visible):
 *   $0000-ram_top  RAM (8-48 KB, -m; default 48 KB compatibility profile)
 *   $8000-$BFFF    cartridge ROM when inserted (-cartridge); raw 4/8/16 KB
 *                  images and CAR type 41/42 Maxflash images are supported
 *   $D000-$D0FF    GTIA registers
 *   $D200-$D2FF    POKEY registers
 *   $D300-$D3FF    PIA (joystick ports, active-low directions)
 *   $D400-$D4FF    ANTIC registers
 *   $D800-$FFFF    OS ROM (co12399b at $D800, co12499 at $E000,
 *                  co14599 at $F000)
 *   everything else reads $FF (open bus), writes ignored
 *
 * Timing: ANTIC keeps the beam (antic.h: antic_line_begin()/_end()) - 262
 * or 312 scanlines of 114 CPU cycles, the VBI NMI at scanline 248, WSYNC
 * to the end of the line - and POKEY divides the CPU clock for its timers
 * itself (pokey_run()).  The machine only runs the CPU for the cycles each
 * line leaves it and hands POKEY the cycles that passed.
 * The cartridge slot and its kinds: a400/a400_cart.h.  The 810s (SIO, high
 * level): a400/a400_sio.h.
 * An Atari 810 SIO floppy drive (D1:) is attached by default and may be
 * removed with `-device none`; each `-device atari810` is a drive, up to
 * eight (D1: to D8:), and a disk given for drive N (-fdb, -drive
 * if=floppy,index=N) adds the drives up to it.  While it runs, drives
 * plug into the bays d1-d8 (device_add atari810,bus=d5; Blocks > Add
 * drive...) and out (device_del d5; Remove drive).
 * `-device axlon1056` adds 1008 KB of Axlon-compatible RAM banked into
 * $4000-$7FFF; writes to $CFC0-$CFFF (conventionally $CFFF), or its
 * $0FC0-$0FFF mirror, select bank 0-63 (bank 0 is base RAM).
 *
 * Keyboard: host characters (display raw-key queue, window or VNC / monitor
 * `sendkey`) are translated to POKEY scan codes and paced a few frames
 * apart so the OS debounce logic registers each one.  Ctrl+arrows send the
 * Atari cursor-movement codes; plain arrows and Left Alt drive joystick 1.
 */

#define ATARI400_CPU_HZ_NTSC 1789790.0
#define ATARI400_CPU_HZ_PAL  1773447.0

#define ATARI400_OS_SIZE   0x2800u   /* $D800-$FFFF */
#define ATARI400_RAM_MAX   0xC000u   /* 48 KB */
#define A400_AXLON_BANK_SIZE 0x4000u /* bank window at $4000-$7FFF */
#define A400_AXLON_EXT_BANKS 63u     /* 63 extra banks = 1008 KB */

enum {
    A400_ACT_UP = 0,
    A400_ACT_DOWN,
    A400_ACT_LEFT,
    A400_ACT_RIGHT,
    A400_ACT_FIRE,
    A400_ACT_START,
    A400_ACT_SELECT,
    A400_ACT_OPTION,
    A400_ACT_BREAK,
    A400_NUM_ACTIONS,
};

#define A400_KEYQ_LEN 64

struct A400Core;
struct Atari400State;

typedef struct Atari400State {
    struct A400Core *core;  /* the core machine (stage T) */
    Mos6502  cpu;
    Antic    antic;
    Pokey    pokey;
    Pia6821  pia;
    const MosConfig *cfg;

    uint8_t  ram[ATARI400_RAM_MAX];
    uint32_t ram_size;
    uint8_t  os_rom[ATARI400_OS_SIZE];
    A400Cart cart;          /* the slot (a400_cart.h) */

    uint8_t *axlon_ram;     /* banks 1-63; bank 0 is ram[$4000-$7FFF] */
    uint8_t  axlon_bank;

    A400Sio  sio;           /* the bays D1: to D8: and their 810s (a400_sio.h) */

    uint64_t line_end;      /* cpu.cycle_count where the beam's line ends (ANTIC has the line) */

    /* Keyboard pacing: queued POKEY codes, one every few frames */
    uint8_t  keyq[A400_KEYQ_LEN];
    int      keyq_head, keyq_tail;
    int      key_hold_frames;   /* >0: key down, counting to release */
    int      key_gap_frames;    /* >0: wait before next queued key */

    uint32_t held_actions;
    bool     prev_arrow[4]; /* ctrl+arrow edge detection */

    GemuDisplay   *display;
    GemuMonitor   *monitor;

    uint64_t frame;
} Atari400State;

/* machine_atari400.c: ANTIC's core screen (stage T4) */
struct GemuScreen *a400_screen(Atari400State *s);

Atari400State *atari400_create (const MosConfig *cfg);
void           atari400_run    (Atari400State *s, const MosConfig *cfg);
void           atari400_destroy(Atari400State *s);
