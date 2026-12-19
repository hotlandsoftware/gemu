#pragma once
#include "mos6502.h"
#include "mos6502cfg.h"
#include "antic.h"
#include "pokey.h"
#include "controller/pia6821.h"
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
 * Timing: 262 scanlines x 114 CPU cycles (NTSC); VBI NMI at scanline 248;
 * WSYNC stalls the CPU to the end of the current scanline.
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

/* An Atari 810 (D1: to D8:): its disk, an ATR image held in memory.  Sector
 * writes go to the image's file as they happen - not with snapshot=on, nor
 * to a write-protected disk, which refuses them as the drive does. */
typedef struct {
    struct Atari400State *s;  /* the machine (its media slot's callbacks) */
    int       unit;           /* 1-8: D1: to D8: */
    bool      present;        /* an 810 in this bay (-device atari810, device_add) */
    uint8_t  *data;           /* ATR payload (the 16-byte header stripped); NULL: no disk */
    size_t    size;
    uint16_t  sector_size;    /* 128, or 256 (double density) */
    uint32_t  sectors;
    FILE     *file;           /* the image, to write sectors back to; NULL: they aren't */
    bool      readonly;       /* write-protected: readonly=on, or a file that can't be written */
    bool      snapshot;       /* snapshot=on: writes stay in memory */
} A400Drive;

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
    uint8_t *cart;
    uint32_t cart_size;
    uint16_t cart_base;     /* $A000 (8K) or $8000 (16K); 0 = no cart */
    uint32_t cart_type;     /* CAR header type; 0 for a raw image */
    uint8_t  cart_bank;     /* active 8K bank for bank-switched carts */
    bool     cart_enabled;

    uint8_t *axlon_ram;     /* banks 1-63; bank 0 is ram[$4000-$7FFF] */
    uint8_t  axlon_bank;

    A400Drive drive[MOS_ATARI_MAX_DRIVES];   /* the bays D1: to D8: and their 810s */

    bool     wsync;         /* WSYNC written; stall to end of scanline */
    int      line;          /* the beam: scanline, 0..lines_total-1 */
    bool     line_begun;    /* its start (VCOUNT, the VBI, POKEY's tick) done */
    uint64_t frame_start;   /* cpu.cycle_count when this frame began */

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
