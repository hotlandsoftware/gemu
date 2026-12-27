#pragma once
#include <stdbool.h>
#include <stdint.h>

/* IBM Enhanced Graphics Adapter (1984): the sequencer, the 6845-style CRT
 * controller, the graphics controller and the attribute controller, over
 * four planes of up to 64K (the 64K card, or 128K/256K with the Graphics
 * Memory Expansion Card).  Its BIOS (a 16K option ROM at C0000h) programs
 * it all; the registers are write-only, as on the card.
 *
 * Ports: 3C0h attribute controller (index/data flip-flop, reset by reading
 * input status 1), 3C2h miscellaneous output (write) / input status 0
 * (read: the configuration switch the clock select bits pick, and the
 * vertical interrupt), 3C4h/3C5h sequencer, 3CCh/3CAh graphics position
 * registers, 3CEh/3CFh graphics controller; and, at 3Bxh or 3Dxh as the
 * miscellaneous output's bit 0 says, 3x4h/3x5h CRTC, 3xAh feature control
 * (write) / input status 1 (read: display enable, vertical retrace).
 *
 * Memory: A0000h-BFFFFh, the part graphics controller register 6 maps.
 *
 * Timing follows the CRTC registers at the selected dot clock (14.318 MHz
 * for 200-line modes, 16.257 MHz for 350-line ones), counted in CPU clocks
 * of the 4.77 MHz PC; a frame begins at vertical retrace, which also raises
 * the vertical interrupt when the CRTC enables it (IRQ 2).
 *
 * The monitor decides what the colour outputs mean: the Enhanced Color
 * Display (5154) shows 64 colours in 350-line modes and IRGB (16) in 200-line
 * ones; the Color Display (5153) IRGB always; the Monochrome Display (5151)
 * video and intensity. */

#define EGA_PLANE_MAX 0x10000u

typedef enum {
    EGA_MONITOR_ECD,    /* IBM 5154 Enhanced Color Display: switches 1001 */
    EGA_MONITOR_CD,     /* IBM 5153 Color Display, 80 columns: switches 0111 */
    EGA_MONITOR_MONO,   /* IBM 5151 Monochrome Display: switches 1011 */
} EgaMonitor;

typedef struct {
    uint8_t  vram[4][EGA_PLANE_MAX];
    uint32_t plane_size;        /* 16K, 32K or 64K a plane: the card's memory / 4 */
    EgaMonitor monitor;
    uint8_t  switches;          /* the configuration switches, SW1 = bit 3 */

    uint8_t  misc;              /* 3C2h */
    uint8_t  feature;           /* 3xAh */
    uint8_t  seq_index, seq[5];
    uint8_t  crtc_index, crtc[25];
    uint8_t  gc_index, gc[9];
    uint8_t  gc_pos[2];         /* 3CCh, 3CAh: the graphics position registers */
    uint8_t  attr_index, attr[0x14];
    uint8_t  attr_flip;         /* 1: the next 3C0h write is data */
    uint8_t  latch[4];

    uint32_t dot;               /* dot clocks into the frame */
    uint32_t dot_frac;          /* the CPU clock's fraction of one */
    uint32_t frame;             /* frames since reset, for blinking */
    uint8_t  vint;              /* the vertical interrupt is pending */
} EgaDevice;

void    ega_init(EgaDevice *e, EgaMonitor monitor, uint32_t memory_kb);
void    ega_reset(EgaDevice *e);
/* port: the full port number.  False: not a port the EGA decodes now (a
 * CRTC address the miscellaneous output didn't select). */
bool    ega_io_read(EgaDevice *e, uint16_t port, uint8_t *val);
void    ega_io_write(EgaDevice *e, uint16_t port, uint8_t val);

/* addr: physical.  ega_mem_decoded: the graphics controller maps it now. */
bool    ega_mem_decoded(const EgaDevice *e, uint32_t addr);
uint8_t ega_mem_read(EgaDevice *e, uint32_t addr);         /* loads the latches */
uint8_t ega_mem_peek(const EgaDevice *e, uint32_t addr);   /* the monitor's view: plane 0-3 by read map */
void    ega_mem_write(EgaDevice *e, uint32_t addr, uint8_t val);

/* Advance by `clocks` CPU clocks of cpu_hz; true when a frame (vertical
 * retrace) began.  ega_irq(): the vertical interrupt's line. */
bool     ega_tick(EgaDevice *e, uint32_t clocks, uint32_t cpu_hz);
uint32_t ega_clocks_to_frame(const EgaDevice *e, uint32_t cpu_hz);
bool     ega_irq(const EgaDevice *e);

/* The picture as the monitor shows it: width x height, with 200-line modes'
 * lines doubled (so 640x400) and 40-column / 320-pixel modes' dots doubled. */
void     ega_screen_size(const EgaDevice *e, int *w, int *h);
void     ega_render(const EgaDevice *e, uint32_t *argb, int w, int h);
/* A one-line summary for the monitor's info. */
void     ega_describe(const EgaDevice *e, char *buf, unsigned len);
