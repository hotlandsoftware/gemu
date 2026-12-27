#pragma once
#include <stdbool.h>
#include <stdint.h>

/* IBM Enhanced Graphics Adapter (1984), and the Video Graphics Array (1987)
 * that grew from it.
 *
 * The EGA: the sequencer, the 6845-style CRT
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
 * video and intensity.
 *
 * The VGA (ega_init_vga(), as on an 8-bit ISA card such as IBM's PS/2
 * Display Adapter): 256K, every register readable (3CCh the miscellaneous
 * output, 3CAh feature control, 3C1h the attribute data, 3C5h/3CFh/3x5h
 * the rest), attribute register 14h (colour select), the DAC (3C6h pixel
 * mask, 3C7h/3C8h read/write index, 3C9h data: 256 colours of 18 bits)
 * the attribute controller's colours go through, the CRTC's tenth bits
 * (overflow bits 5-7, maximum scan line bit 6), double scanning, the
 * cursor's on/off bit and doubleword addressing, chain 4, write mode 3,
 * the 256-colour shifter (graphics mode bit 6, 2 dots a pixel), eight
 * character maps, the 25.175 and 28.322 MHz clocks, and the CRTC
 * registers 0-7's write protect.  No monitor choice: an analog colour
 * one, which shows up to 800x600. */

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

    /* the VGA's */
    bool     vga;
    uint8_t  attr_csel;         /* attribute 14h: colour select */
    uint8_t  pel_mask;          /* 3C6h */
    uint8_t  dac[256][3];       /* red, green, blue: 6 bits each */
    uint8_t  dac_write, dac_read;   /* the indexes 3C8h and 3C7h set */
    uint8_t  dac_part;          /* the component 3C9h does next */
    uint8_t  dac_reading;       /* 3C7h last (reads), not 3C8h (writes) */
    uint8_t  dac_rgb[3];        /* a write's components so far */
} EgaDevice;

void    ega_init(EgaDevice *e, EgaMonitor monitor, uint32_t memory_kb);
void    ega_init_vga(EgaDevice *e);     /* a VGA instead */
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
 * lines doubled (so 640x400) and 40-column / 320-pixel modes' dots doubled
 * (the VGA scans them twice itself). */
void     ega_screen_size(const EgaDevice *e, int *w, int *h);
void     ega_render(const EgaDevice *e, uint32_t *argb, int w, int h);
/* A one-line summary for the monitor's info. */
void     ega_describe(const EgaDevice *e, char *buf, unsigned len);
