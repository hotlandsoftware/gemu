#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CDP1869_SCREEN_W 360
#define CDP1869_SCREEN_H 312
#define CDP1869_VISIBLE_W 240
#define CDP1869_VISIBLE_H 216
#define CDP1869_PAGE_RAM_SIZE 0x800
#define CDP1869_CHAR_RAM_SIZE 0x800

/* The beam, in lines of the frame, as the chip's PAL/NTSC pin selects
 * (MAME's cdp1869): PREDISPLAY goes active a line before the display
 * starts and ends with it; the CPU may use page and character RAM outside
 * the display.  How many of the CPU's machine cycles a line lasts is the
 * board's (its CPU clock against the chip's): cdp1869_set_timing(). */
#define CDP1869_PAL_LINES               312
#define CDP1869_PAL_PREDISPLAY_START    43
#define CDP1869_PAL_DISPLAY_START       44
#define CDP1869_PAL_DISPLAY_END         260
#define CDP1869_NTSC_LINES              262
#define CDP1869_NTSC_PREDISPLAY_START   35
#define CDP1869_NTSC_DISPLAY_START      36
#define CDP1869_NTSC_DISPLAY_END        228

typedef struct Cdp1869 {
    uint8_t  page_ram[CDP1869_PAGE_RAM_SIZE];
    uint8_t  char_ram[CDP1869_CHAR_RAM_SIZE];
    uint8_t  pcb_ram[CDP1869_CHAR_RAM_SIZE];
    uint8_t  bitmap[CDP1869_VISIBLE_W * CDP1869_VISIBLE_H];

    bool     prd;            /* PREDISPLAY active (cdp1869_beam()) */
    bool     non_display;
    bool     dispoff;
    bool     fresvert;
    bool     freshorz;
    bool     cmem;
    bool     dblpage;
    bool     line16;
    bool     line9;
    bool     cfc;
    uint8_t  col;
    uint8_t  bkg;
    uint16_t pma;
    uint16_t hma;
    uint16_t page_ram_mask;
    uint16_t page_mask;
    uint16_t max_page;
    uint8_t  char_stride;
    bool     block_cpu_access;
    uint8_t  q;
    uint8_t  pcb;
    bool     dirty;

    /* Tone generator (programmed via OUT4 using memory address bus) */
    uint8_t  tone_amp;       /* 0-15 */
    uint8_t  tone_freq_sel;  /* 0-7, prescaler = 512 >> tone_freq_sel */
    bool     tone_off;
    uint8_t  tone_div;       /* 0-127 */

    /* The beam as the chip counts it, for a board that has it do so
     * (cdp1869_sync()): line, and machine cycle within it. */
    uint16_t lc;
    uint8_t  mc;

    /* The board's timing (cdp1869_set_timing(); configuration, not saved):
     * the frame's length in the CPU's machine cycles and, in those, where
     * PREDISPLAY and the display start and where both end. */
    bool     ntsc;
    unsigned frame_mcycles, lines;
    unsigned t_predisplay, t_display, t_display_end;
} Cdp1869;

void    cdp1869_init(Cdp1869 *vis);
void    cdp1869_reset(Cdp1869 *vis);
void    cdp1869_set_page_ram_mask(Cdp1869 *vis, uint16_t mask);
void    cdp1869_set_char_stride(Cdp1869 *vis, uint8_t stride);
void    cdp1869_set_block_cpu_access(Cdp1869 *vis, bool block);
uint8_t cdp1869_char_read(Cdp1869 *vis, uint16_t offset);
void    cdp1869_char_write(Cdp1869 *vis, uint16_t offset, uint8_t data);
uint8_t cdp1869_page_read(Cdp1869 *vis, uint16_t offset);
void    cdp1869_page_write(Cdp1869 *vis, uint16_t offset, uint8_t data);
void    cdp1869_out(Cdp1869 *vis, uint8_t port, uint16_t ma, uint8_t data);
void    cdp1869_render(Cdp1869 *vis);

/* The board's side of the timing: the PAL/NTSC pin, and how many of the
 * CPU's machine cycles a frame takes.  PAL, 312 lines of 14, until set. */
void     cdp1869_set_timing(Cdp1869 *vis, bool ntsc, unsigned frame_mcycles);
/* The beam at machine cycle `cycle` (0 .. frame_mcycles - 1) of the frame:
 * non_display and prd follow it (the display off: no display, no
 * PREDISPLAY).  The board wires prd where its board does (EF1, INT). */
void     cdp1869_beam(Cdp1869 *vis, unsigned cycle);
/* The machine cycle at which the display, and PREDISPLAY, end. */
unsigned cdp1869_display_end(const Cdp1869 *vis);
/* For a board that has the chip count the beam itself: one machine cycle
 * (cdp1869_beam() at lc/mc, then on). */
void     cdp1869_sync(Cdp1869 *vis);
