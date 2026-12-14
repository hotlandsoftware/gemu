#pragma once
#include "cdp1802.h"
#include "cdp1861.h"
#include "cdp1869.h"
#include "rca.h"
#include "storage/tape.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include <stdlib.h>

/* ── COSMAC VIP machine state ────────────────────────────────────────────── */

#define VIP_MEM_SIZE 65536u

struct RcaVipCore;

typedef struct RcaVipState {
    struct RcaVipCore *core;   /* the core machine (stage R2) */
    Cdp1802 *cpu;              /* the cpu device's */
    Cdp1861 *vdc;              /* the vdc device's (CDP1861), or NULL */
    Cdp1869 *vis;              /* the vis device's (a VP-590's CDP1869), or NULL */
    const RcaConfig *cfg;
    uint8_t  mem[VIP_MEM_SIZE];
    GemuMonitor *monitor;
    GemuDisplay *display;      /* NULL without a window, and before the run */

    /* Compact cassette tape */
    VipTape  tape;

    /* Pixel framebuffer: 1 byte per pixel (0 or 1), 64 wide × 128 tall */
    uint8_t  vram[CDP1861_DISPLAY_W * CDP1861_DISPLAY_H];
    bool     draw_flag;

    /* Hex keypad state */
    uint8_t  keys[16];    /* 1 = pressed */
    int      key_down;    /* most-recent key held, -1 = none */
    int      ascii_key;   /* pending ASCII key, -1 = none */

    /* With the VIP's own monitor ROM at 8000h the board is wired as the real
     * one (vip_monitor_rom()); else as GEMU's has always been. */
    bool     real_wiring;
    bool     boot;        /* since a reset, until OUT 4: the ROM is read at 0000h too */
    bool     hold_c;      /* C held for the frame after a reset: nothing to run at 0000h */
    uint8_t  key_latch;   /* OUT 2: the key EF3 is about */

    /* Simple front-panel inputs used by VIP loaders/monitors. */
    bool     ef2_down;
} RcaVipState;

/* ── Public API ──────────────────────────────────────────────────────────── */

RcaVipState *rca_vip_create(const RcaConfig *cfg);
void         rca_vip_destroy(RcaVipState *s);
void         rca_machine_run(RcaVipState *s, const RcaConfig *cfg);
