#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "gemu/display.h"
#include "i8086.h"

typedef enum {
    X86_MACHINE_IBM5150,
    X86_MACHINE_IOPENER, /* data/machine/x86/iopener.xml - not implemented yet */
    X86_MACHINE_GENERIC8086, /* an IBM-compatible PC on GEMU's ROMless BIOS */
    X86_MACHINE_IBMPCJR, /* the IBM PCjr: machine_ibmpcjr.c */
} X86MachineType;

typedef enum {
    X86_VGA_CGA,
    X86_VGA_MDA,
    X86_VGA_HERCULES,
    X86_VGA_EGA,        /* its BIOS at C0000h (the ROM set's "ega" region) */
    X86_VGA_STD,        /* -vga std: a VGA; its BIOS GEMU's, at C0000h on the 5150 */
} X86VgaType;

/* The EGA and the VGA: the same ports, memory and BIOS slot. */
static inline bool x86_vga_ega_like(X86VgaType t) { return t == X86_VGA_EGA || t == X86_VGA_STD; }

/* The MDA and Hercules both drive a monochrome monitor from ports
 * 3B0h-3BFh: a PC has one of them, and a CGA beside it.  (An EGA is
 * either, by its monitor: see x86_vga_mono_opts().) */
static inline bool x86_vga_mono(X86VgaType t) { return t == X86_VGA_MDA || t == X86_VGA_HERCULES; }

/* The same with the card's options: an EGA set for the monochrome
 * monitor (monitor=mono) takes 3B0h-3BFh, otherwise 3D0h-3DFh. */
static inline bool x86_vga_mono_opts(X86VgaType t, const char *opts) {
    if (t != X86_VGA_EGA) return x86_vga_mono(t);
    for (const char *p = opts; p && *p; ) {
        if (strncmp(p, "monitor=mono", 12) == 0 && (p[12] == ',' || !p[12])) return true;
        p = strchr(p, ',');
        if (p) p++;
    }
    return false;
}

#define X86_MAX_ROM_LOADS 8
#define X86_MAX_ISA_CARDS 8   /* -device cards in the slots */

typedef enum {
    X86_HDC_NONE,
    X86_HDC_IBM,        /* -device ibm-fixed-disk: IBM Fixed Disk Adapter */
} X86HdcType;

typedef struct {
    const char *path;
    const char *region; /* "bios", "basic", ... - NULL for single-image machines */
} X86RomLoad;

typedef struct X86Config {
    X86RomLoad      roms[X86_MAX_ROM_LOADS];
    int             n_roms;
    X86MachineType  machine;
    X86CpuType      cpu;
    X86VgaType      vga;
    const char     *vga_opts;   /* -vga NAME,opts: card options (e.g. phosphor=amber) */
    bool            has_vga2;   /* a second card from -device (the other of CGA/MDA) */
    X86VgaType      vga2;
    const char     *vga2_opts;
    X86HdcType      hdc;        /* hard disk controller (-device) */
    const char     *hdc_opts;   /* its options (romfile=, interleave=) */
    int             mouse_com;  /* -device msmouse: on COM1 or COM2 (0 = none) */
    bool            fpu;        /* -device 8087 (the generic-8086's by default) */
    const char     *isa_cards[X86_MAX_ISA_CARDS]; /* other -device TYPE[,opts]: ISA cards */
    int             n_isa_cards;
    const char     *machine_opts; /* -M ibm5150,OPTS: DIP switch settings */
    const char     *boot;       /* generic-8086: -boot (QEMU's syntax) */
    uint32_t        ram_size; /* bytes */
    GemuDisplayType display_type;
    int             display_scale;
    bool            no_shutdown;
} X86Config;
