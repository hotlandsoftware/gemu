#pragma once

/* The "standard VGA" PCI card of QEMU and Bochs (1234:1111): a VGA core plus
 * the Bochs VBE extensions ("DISPI": linear frame buffer modes up to 32 bits
 * a pixel), so a free video BIOS - SeaBIOS's SeaVGABIOS, vgabios-stdvga.bin -
 * can drive it.  What a machine needs instead of a real card and that card's
 * own BIOS.
 *
 * The card owns its PCI configuration space and address decode, like
 * rage128.h: BAR0 the frame buffer (prefetchable), BAR2 a 4 KiB register
 * block (the VGA ports at 400h, the VBE registers at 500h, QEMU's extended
 * registers at 600h), the expansion ROM, the legacy VGA ports 3B0-3DF, the
 * VBE index/data ports 1CE/1CF and the 0xA0000 window.
 *
 * VBE registers (index at 1CEh, data at 1CFh, 16 bits each), as the Bochs
 * interface defines them: ID, XRES, YRES, BPP, ENABLE, BANK, VIRT_WIDTH,
 * VIRT_HEIGHT, X_OFFSET, Y_OFFSET and the read-only VIDEO_MEMORY_64K. */

#include "vga.h"

#include <stdbool.h>
#include <stdint.h>

#define STDVGA_VENDOR_ID     0x1234u
#define STDVGA_DEVICE_ID     0x1111u
#define STDVGA_VRAM_SIZE     0x01000000u   /* 16 MiB, QEMU's default */
#define STDVGA_MMIO_BAR_SIZE 0x1000u
#define STDVGA_ROM_BAR_SIZE  0x10000u      /* SeaVGABIOS is 36-40 KiB */

enum {
    STDVGA_VBE_ID, STDVGA_VBE_XRES, STDVGA_VBE_YRES, STDVGA_VBE_BPP,
    STDVGA_VBE_ENABLE, STDVGA_VBE_BANK, STDVGA_VBE_VIRT_WIDTH,
    STDVGA_VBE_VIRT_HEIGHT, STDVGA_VBE_X_OFFSET, STDVGA_VBE_Y_OFFSET,
    STDVGA_VBE_NREGS,
    STDVGA_VBE_VIDEO_MEMORY_64K = STDVGA_VBE_NREGS   /* read-only */
};
/* ENABLE bits */
#define STDVGA_VBE_ENABLED    0x01u
#define STDVGA_VBE_GETCAPS    0x02u
#define STDVGA_VBE_8BIT_DAC   0x20u
#define STDVGA_VBE_LFB        0x40u
#define STDVGA_VBE_NOCLEARMEM 0x80u

/* The largest mode the card offers (GETCAPS); the host's picture limit. */
typedef struct {
    uint32_t max_w, max_h;
    /* Ticks at clock_hz, for input status 1's retrace bit; required. */
    uint64_t (*clock)(void *opaque);
    uint64_t clock_hz;
    void *opaque;
} StdVgaWiring;

typedef struct StdVga {
    StdVgaWiring wiring;              /* HOST POINTERS */
    Vga *vga;                         /* HOST POINTER, borrowed */
    const uint8_t *rom;               /* HOST POINTER, borrowed: BIOS image */
    uint32_t rom_len;
    uint8_t cfg[256];                 /* PCI configuration space */
    uint16_t vbe_index;
    uint16_t vbe_latch;               /* a data word arriving a byte at a time */
    uint16_t vbe[STDVGA_VBE_NREGS];
    /* The DAC as the guest sees it with VBE's 8-bit DAC on (the VGA core
     * keeps 6 bits): every 3C9 write lands here too. */
    uint8_t dac8[256][3];
    uint8_t dac8_widx, dac8_wsub, dac8_ridx, dac8_rsub;
} StdVga;

/* Power-on. `vga` is borrowed, already set up with vga_init(); its VRAM is
 * the frame buffer. */
void stdvga_init(StdVga *s, Vga *vga, const StdVgaWiring *wiring);
/* PCIRST#: configuration space and registers to power-on; VRAM is kept. */
void stdvga_reset(StdVga *s);
/* The video BIOS image (borrowed). Until one is set there is no ROM BAR. */
void stdvga_set_rom(StdVga *s, const uint8_t *rom, uint32_t len);

/* The PCI function (bus/pci.h): config space, memory and I/O. */
struct PciFunctionOps;
extern const struct PciFunctionOps stdvga_pci_ops;

/* The VBE mode's picture into an ARGB8888 frame buffer; false while VBE is
 * off (the caller shows the VGA core's picture with vga_blit_ex). */
bool stdvga_scanout(StdVga *s, uint32_t *fb, uint32_t fb_w, uint32_t fb_h,
                    uint32_t *out_w, uint32_t *out_h);

/* Save state (state.h): everything but the host pointers; the VGA core and
 * the VRAM are the machine's to register. */
typedef struct GemuDevice GemuDevice;
bool stdvga_state_add(GemuDevice *d, const char *prefix, StdVga *s);
