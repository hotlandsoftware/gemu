#pragma once

/* generic-ia64's VESA BIOS Extensions: the Bochs "DISPI" registers of the
 * standard VGA (1234:1111) on its own frame buffer, and an INT 10h video
 * BIOS for Windows' x86 BIOS emulator.
 *
 * Windows for Itanium has no driver for this card, so it uses its standard
 * VGA driver, whose display DLLs include framebuf.dll: given VESA modes it
 * draws 8, 16 and 32 bits a pixel into a linear frame buffer.  It asks for
 * them through INT 10h, which the HAL runs in its own x86 emulator against
 * the real-mode interrupt table and the option ROM at C0000.  There is no
 * x86 video BIOS on this machine, so the ROM generic_vbe_install_rom() puts
 * there is a stub that passes each call to generic_vbe_io() (ports
 * 1E0h-1EFh) and copies its data to and from the caller's buffer:
 *
 *   write 1E0-1EA   AX BX CX DX DI ES (writing AX starts a call)
 *   read  1E8 1EC   where the input is in ES, and how many words
 *   write 1EE       the input, a word at a time
 *   write 1EC 4547h run the call
 *   read  1EA 1EC   where the output goes in ES, and how many words
 *   read  1EE       the output, a word at a time
 *   read  1E0-1E6   AX BX CX DX as the call left them
 *
 * The stub's source is in the comment above generic_vbe_stub in
 * generic_vbe.c.  Only the machine's own code touches guest RAM: the ROM
 * at reset and the INT 10h vector when the OS takes over (the firmware
 * clears the first bytes of memory as it starts).  GEMU_VBE_DEBUG=1 prints
 * each call to stderr.
 *
 * The DISPI registers are at ports 1CEh (index) and 1CFh/1D0h (data, the
 * firmware uses 1D0h) and at 500h in the card's register BAR; QEMU's
 * firmware draws its own console through them. */

#include "vga_ibm.h"

#include <stdbool.h>
#include <stdint.h>

#define GENERIC_VBE_VRAM_SIZE  0x01000000u        /* 16 MiB, the FB BAR */
#define GENERIC_VBE_MAX_W      1600u
#define GENERIC_VBE_MAX_H      1200u
#define GENERIC_VBE_ROM_BASE   0x000C0000u
#define GENERIC_VBE_ROM_SIZE   0x800u
#define GENERIC_VBE_IVT_SIZE   0x400u             /* RAM it needs below 1 MiB */

enum {
    GENERIC_DISPI_ID, GENERIC_DISPI_XRES, GENERIC_DISPI_YRES, GENERIC_DISPI_BPP,
    GENERIC_DISPI_ENABLE, GENERIC_DISPI_BANK, GENERIC_DISPI_VIRT_WIDTH,
    GENERIC_DISPI_VIRT_HEIGHT, GENERIC_DISPI_X_OFFSET, GENERIC_DISPI_Y_OFFSET,
    GENERIC_DISPI_NREGS,
    GENERIC_DISPI_VIDEO_MEMORY_64K = GENERIC_DISPI_NREGS     /* read-only */
};
#define GENERIC_DISPI_ENABLED    0x01u
#define GENERIC_DISPI_GETCAPS    0x02u
#define GENERIC_DISPI_LFB        0x40u
#define GENERIC_DISPI_NOCLEARMEM 0x80u

#define GENERIC_VBE_BUF_WORDS 512u

typedef struct GenericVbe {
    VgaIbm  *vga;                     /* HOST POINTER, borrowed */
    uint8_t *vram;                    /* HOST POINTER: GENERIC_VBE_VRAM_SIZE */
    uint32_t lfb_base;                /* the frame buffer's bus address */
    uint16_t index;
    uint16_t dispi[GENERIC_DISPI_NREGS];
    /* INT 10h */
    uint16_t req[6];                  /* AX BX CX DX DI ES */
    uint16_t res[4];                  /* AX BX CX DX */
    bool     ran;
    uint16_t in_n, out_n, out_pos;
    uint16_t in[GENERIC_VBE_BUF_WORDS], out[GENERIC_VBE_BUF_WORDS];
    uint8_t  mode;                    /* the legacy BIOS mode (0Fh) */
    uint16_t vbe_mode;                /* 0: a legacy mode; else 4F03's BX */
    uint8_t  cursor_row, cursor_col, cursor_start, cursor_end;
} GenericVbe;

/* Power-on; `vga` and `vram` are borrowed (vram is the FB BAR's memory). */
void generic_vbe_init(GenericVbe *v, VgaIbm *vga, uint8_t *vram, uint32_t lfb_base);
/* Reset: DISPI off, no call in progress, legacy mode 3.  VRAM is kept. */
void generic_vbe_reset(GenericVbe *v);
/* The video BIOS ROM at C0000 (ram holds at least 1 MiB). */
void generic_vbe_install_rom(uint8_t *ram);
/* The INT 10h vector, pointing into it. */
void generic_vbe_install_vector(uint8_t *ram);

/* An I/O port access: true if it is one of the DISPI or INT 10h ports. */
bool generic_vbe_io(GenericVbe *v, bool write, uint16_t port, unsigned size, uint64_t *val);
/* The DISPI registers in the register BAR (offset from 500h). */
uint16_t generic_vbe_dispi_read(GenericVbe *v, unsigned index);
void     generic_vbe_dispi_write(GenericVbe *v, unsigned index, uint16_t val);

bool generic_vbe_enabled(const GenericVbe *v);
/* The banked window at A0000 while DISPI is on: the VRAM byte behind
 * physical address addr, or NULL. */
uint8_t *generic_vbe_window(GenericVbe *v, uint64_t addr);
/* The DISPI mode's picture into ARGB8888 (at most GENERIC_VBE_MAX_W x
 * GENERIC_VBE_MAX_H); false while DISPI is off or the depth is planar. */
bool generic_vbe_scanout(const GenericVbe *v, uint32_t *out, unsigned *w, unsigned *h);
