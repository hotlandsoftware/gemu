#pragma once
/* GEMU's ROMless PC BIOS: an IBM PC/XT-compatible BIOS whose services run
 * in host C, for a machine with an 8088 (or anything that runs real-mode
 * code) and the PC's board chips.
 *
 * The machine maps pcbios_rom()'s 64K at F0000h.  The ROM holds what the
 * guest must find there - the reset vector, the IBM entry points
 * (F000:E05B POST, F000:EC59 INT 13h, ..., the 8x8 font at FA6E), the
 * diskette and video parameter tables, the EGA's mode table - and small
 * stubs whose work is a trap: the bytes FE FF nn, an opcode the 8088 does
 * not use (INC/DEC r/m8's /7).  The machine's unknown-opcode hook passes
 * it to pcbios_trap(), which runs service nn on the CPU's registers.
 * Waits (a key, the boot menu's countdown) are the guest's: the trap
 * halts the CPU with interrupts on and runs again when one has come.
 *
 * The BIOS keeps its state where an IBM BIOS does, in the BIOS data area
 * at 40:0, plus a little of its own (pcbios_state_register()).  It drives
 * the hardware through the CPU's bus and port callbacks; diskettes and
 * hard disks it reads and writes as images (no disk controller needed).
 */
#include "i8086.h"
#include "gemu/drive.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GemuDevice GemuDevice;

#define PCBIOS_ROM_BASE 0xF0000u
#define PCBIOS_ROM_SIZE 0x10000u

typedef enum {
    PCBIOS_VIDEO_NONE,
    PCBIOS_VIDEO_MDA,
    PCBIOS_VIDEO_HERCULES,      /* text as the MDA; its graphics are the program's */
    PCBIOS_VIDEO_CGA,
    PCBIOS_VIDEO_EGA,
    PCBIOS_VIDEO_VGA,           /* an analog colour monitor; mode 7 too, without an MDA */
} PcBiosVideo;

typedef enum {
    PCBIOS_EGA_ECD,             /* Enhanced Color Display: 350-line text */
    PCBIOS_EGA_CD,              /* Color Display: 200 lines */
    PCBIOS_EGA_MONO,            /* Monochrome Display: mode 7 */
} PcBiosEgaMonitor;

#define PCBIOS_MAX_FLOPPIES 4
#define PCBIOS_MAX_HARD_DISKS 4

typedef struct {
    const char *name;           /* the banner: "GEMU Generic 8086 BIOS" */
    uint8_t     model;          /* the byte at F000:FFFE (FEh: XT) */
    uint32_t    ram_kb;         /* conventional memory, up to 640 */
    /* The display adapters: the primary (POST starts on it) and another
     * on the other monitor (one colour, one monochrome), or none. */
    PcBiosVideo video, video2;
    PcBiosEgaMonitor ega_monitor;
    uint32_t    ega_memory_kb;  /* 64, 128 or 256 */
    uint8_t     ega_switches;   /* its configuration switches, as INT 10h 12h reports */
    GemuDrive  *floppy[PCBIOS_MAX_FLOPPIES];   /* drives A:-D: (NULL: not fitted) */
    GemuDrive  *hard_disk[PCBIOS_MAX_HARD_DISKS];   /* 80h-83h */
    uint16_t    com[2];         /* serial ports' bases (0: none) */
    bool        fpu;            /* an 8087 in the socket */
} PcBiosConfig;

typedef struct PcBios PcBios;

/* A BIOS for -boot SPEC (NULL: the defaults), QEMU's syntax:
 * [order=]DRIVES[,once=DRIVES][,menu=on|off][,strict=on|off]
 * [,reboot-timeout=MS][,splash-time=MS], drive letters a, b (diskettes)
 * and c (the first hard disk).  POST's "Press ESC for boot menu." and its
 * wait come with no spec, or menu=on.  NULL, after a message, on a bad
 * spec. */
PcBios *pcbios_new(const char *boot_spec);
void    pcbios_free(PcBios *b);

/* The monitor's boot_set LIST: the order from the next boot on (a
 * once= not yet used is dropped).  False, with err, on a bad list. */
bool    pcbios_boot_set(PcBios *b, const char *list, char *err, size_t errlen);
const char *pcbios_boot_order(const PcBios *b);

/* The machine as it was built; then the ROM to map at F0000h (C0000h: the
 * video ROM's first PCBIOS_VIDEO_ROM_SIZE bytes). */
void    pcbios_configure(PcBios *b, const PcBiosConfig *cfg, X86Cpu *cpu);
const uint8_t *pcbios_rom(const PcBios *b);

/* GEMU's video BIOS on its own: a 16K option ROM for C0000h, for a machine
 * whose system BIOS has no VGA support (IBM's, which calls it from POST:
 * it hooks INT 10h and sets the adapters' modes).  Only cfg's video
 * fields count.  Its traps go through pcbios_trap() too, at C000h. */
#define PCBIOS_VIDEO_ROM_BASE 0xC0000u
#define PCBIOS_VIDEO_ROM_SIZE 0x4000u
PcBios *pcbios_new_video_rom(void);
void    pcbios_configure_video_rom(PcBios *b, const PcBiosConfig *cfg, X86Cpu *cpu);

/* The CPU met FE /7 (IP past the ModRM byte): a BIOS service when it is
 * one of the ROM's traps, which it runs.  False: not a trap. */
bool    pcbios_trap(PcBios *b, X86Cpu *cpu);

/* A hard reset (power-on): the next boot is a cold one.  once= stays used. */
void    pcbios_reset(PcBios *b);

/* The BIOS's own state as a device's save state (call from its init). */
void    pcbios_state_register(PcBios *b, GemuDevice *d);

/* For the machine's banner. */
void    pcbios_describe_disks(const PcBios *b, void (*line)(void *ud, const char *text), void *ud);
