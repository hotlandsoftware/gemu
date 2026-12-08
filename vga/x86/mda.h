#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* IBM Monochrome Display Adapter (1981): 4KB of text VRAM at physical
 * B0000 (mirrored through B7FFF), registers at 0x3B4/0x3B5 (6845 CRTC
 * index/data, also mirrored at 0x3B0-0x3B3/0x3B6-0x3B7), 0x3B8 mode control
 * and 0x3BA status.  (The printer port at 0x3BC is not modelled.)
 *
 * 80x25 text in a 9x14 cell - 720x350 - on a green-phosphor monitor, with
 * the MDA's attributes: normal, intense, underline, reverse video,
 * invisible and blink.  Character codes 0xC0-0xDF repeat their 8th column
 * into the 9th so box-drawing lines join.
 *
 * The picture colour comes from the monitor's phosphor: green (the IBM
 * 5151, the default), amber or white.
 *
 * Beam timing follows the card in CPU clocks (16.257 MHz dot clock, 882
 * dots x 370 lines): ~259 clocks per scanline, ~49.8 Hz.  Status bit 0 is
 * horizontal retrace and bit 3 the video signal, both of which BIOS POST
 * checks for activity. */

#define MDA_VRAM_SIZE  0x1000u   /* 4 KiB */
#define MDA_WIDTH      720
#define MDA_HEIGHT     350
#define MDA_CLOCKS_PER_FRAME 95806u   /* CPU clocks per frame (~49.8 Hz) */

typedef enum {
    MDA_PHOSPHOR_GREEN,     /* IBM 5151 (P39) */
    MDA_PHOSPHOR_AMBER,
    MDA_PHOSPHOR_WHITE,     /* P4 */
} MdaPhosphor;

typedef struct {
    uint8_t  vram[MDA_VRAM_SIZE];
    MdaPhosphor phosphor;  /* kept across mda_reset() - it's the monitor */
    uint8_t  mode_ctrl;    /* 0x3B8 */
    uint8_t  crtc_index;   /* 0x3B4 */
    uint8_t  crtc[18];     /* 0x3B5, Motorola 6845 R0-R17 */
    uint32_t beam;         /* CPU clocks x 16 into the current frame */
    uint32_t frame;        /* frames since reset, for blinking */
} MdaDevice;

void    mda_reset(MdaDevice *m);
/* Parse "phosphor=green|amber|white" style options (from -vga mda,...).
 * Returns false and fills err for an unknown option or value. */
bool    mda_set_options(MdaDevice *m, const char *opts, char *err, size_t err_len);
uint8_t mda_io_read(MdaDevice *m, uint16_t port);
void    mda_io_write(MdaDevice *m, uint16_t port, uint8_t val);
uint8_t mda_mem_read(const MdaDevice *m, uint32_t addr);  /* addr relative to B0000 */
void    mda_mem_write(MdaDevice *m, uint32_t addr, uint8_t val);

/* Advance the beam by `clocks` CPU clocks (4.77 MHz); returns true when a
 * new frame started. */
bool    mda_tick(MdaDevice *m, uint32_t clocks);
/* The clocks mda_tick() needs to start the next frame (0: the next tick does). */
uint32_t mda_clocks_to_frame(const MdaDevice *m);

/* Render the screen into a 720x350 ARGB framebuffer (font: 256 glyphs x 14
 * bytes, MSB = leftmost pixel). */
void    mda_render(const MdaDevice *m, uint32_t *argb, const uint8_t *font8x14);
/* The same as colour numbers: 0 black, 1 normal, 2 intense (mda_palette()
 * gives the phosphor's colours for them). */
void    mda_render_px(const MdaDevice *m, uint8_t *px, const uint8_t *font8x14);
void    mda_palette(MdaPhosphor p, uint32_t pal[3]);

/* ── Shared with MDA-compatible cards (hercules.c) ───────────────────────── */

/* "phosphor=green|amber|white" for the card named `card` (in messages). */
bool    mda_parse_options(const char *card, const char *opts, MdaPhosphor *phosphor,
                          char *err, size_t err_len);
void    mda_phosphor_colors(MdaPhosphor p, uint32_t *normal, uint32_t *bright);
/* Draw 80x25 MDA text - attributes, blink, cursor, the 9th column - into a
 * 720x350 picture of colour numbers (as mda_render_px()), from vram (cells
 * at (start + n) * 2, wrapped by vram_mask), the 6845's registers and the
 * 3B8 mode control bits. */
void    mda_draw_text_px(const uint8_t *vram, uint32_t vram_mask, const uint8_t crtc[18],
                         uint8_t mode_ctrl, uint32_t frame, uint8_t *px, const uint8_t *font8x14);
/* 16 pixels of colour on (or 0) from bits, the leftmost from bit 15. */
void    mda_put16(uint8_t *o, uint16_t bits, uint8_t on);
/* A 720x350 ARGB frame whose last quarter holds its colour numbers
 * (mda_render_px() at argb + 3 * 720 * 350 bytes): the colours, in place. */
void    mda_px_to_argb(uint32_t *argb, MdaPhosphor phosphor);
