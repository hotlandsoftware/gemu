#pragma once
#include "cdp1802.h"
#include <stdint.h>
#include <stdbool.h>

/* A byte of the picture as it arrives by DMA: display line 0 to
 * CDP1861_DISPLAY_H - 1, byte column 0 to CDP1861_BYTES_PER_LINE - 1, eight
 * dots (bit 7 the leftmost).  The machine draws it where it keeps its
 * picture. */
typedef void (*Cdp1861PixelsFn)(void *ud, int line, int col, uint8_t byte);

typedef struct Cdp1861 {
    uint16_t lines_total;    /* 262 = NTSC, 312 = PAL; set before first sync */
    uint16_t line_counter;
    uint8_t  mcycle;         /* machine-cycle counter within scan line (0-13) */
    bool     display_on;     /* set via IN 1 (enable) / OUT 1 (disable) */
    bool     int_fired;      /* true after interrupt fired this frame; gates DMA */
    bool     int_with_display; /* wiring: no interrupt while the display is off */
    uint16_t display_addr;   /* byte position within the framebuffer (0..1023) */

    Cdp1861PixelsFn pixels;  /* where the picture's bytes go (the machine's) */
    void    *pixels_ud;
} Cdp1861;

void cdp1861_init(Cdp1861 *vdc, Cdp1861PixelsFn pixels, void *pixels_ud);
/* The CPU's DMA-out target for this chip (gemu_cdp1802_set_dma_target(cpu,
 * cdp1861_dma_out, vdc)): the byte placed in the picture (pixels), and the
 * chip's address moved on. */
void cdp1861_dma_out(uint8_t *byte, void *vdc);
void cdp1861_reset(Cdp1861 *vdc);

/* Called once per CPU machine cycle (from cpu->on_sync). */
void cdp1861_sync(Cdp1861 *vdc, Cdp1802 *cpu);

/*
 * Enable/disable the display.
 *
 * On the COSMAC VIP: IN 1 enables, OUT 1 disables (SC lines of the 1802 drive
 * the CDP1861 enable pin directly). Q output is NOT the display enable -
 * Q drives the audio tone generator.
 */
static inline void cdp1861_set_display(Cdp1861 *vdc, bool on) {
    if (!on) {
        vdc->display_addr = 0;
        vdc->int_fired    = false;
    }
    vdc->display_on = on;
}
