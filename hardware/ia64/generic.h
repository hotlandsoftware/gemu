#pragma once

#include "gemu/display.h"
#include "audio/pci_audio.h"
#include "cpu_id.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * Generic Itanium PC - a GEMU test platform, not modeling any real machine.
 * Its firmware is GEMU EFI (firmware/ia64-efi), built in and used when no
 * -bios is given, or QEMU's ia64-firmware.bin (-bios), the ia64-vpc
 * machine's.  Both run on the ia64-vpc platform: PCI configuration through
 * ECAM, the standard VGA's BARs, the NVRAM and RTC windows (the
 * GENERIC_QEMU_* addresses below).  Any other -bios image is a flash ROM,
 * top-aligned under 4 GiB as the map shows.
 *
 * Physical memory map:
 *
 *   0x0000000000000000 +--------------------------+
 *                      | SDRAM (default 512 MiB)  |
 *          ram_size    +--------------------------+
 *                      | open bus                 |
 *   0x00000000000A0000 +--------------------------+
 *                      | VGA VRAM aperture         | (standard legacy
 *   0x00000000000C0000 +--------------------------+  0xA0000-0xBFFFF hole,
 *                      | open bus                 |   same convention real
 *   0x00000000C0000000 +--------------------------+  PC firmware expects)
 *                      | VGA control registers,   |
 *                      | memory-mapped 1:1 by     |
 *                      | legacy port number - see |
 *                      | GENERIC_VGA_IO_BASE      |
 *   0x00000000C0000030 +--------------------------+
 *                      | open bus                 |
 *   0x00000000FFF00000 +--------------------------+
 *                      | firmware ROM (1 MiB,     |
 *                      | top-aligned so its last  |
 *                      | bundle lands at the      |
 *                      | architected reset vector)|
 *   0x0000000100000000 +--------------------------+
 *
 * Unlike i2000, there's no legacy IA-32 real-mode reset path to model:
 * the firmware starts in native IA-64 mode.
 */

#define GENERIC_RAM_MAX      0x80000000ull                       /* 2 GiB */
#define GENERIC_ROM_SIZE      0x400000u                          /* 4 MiB, matches -h's "top-aligned, max 4 MiB" */
#define GENERIC_ROM_BASE      (0x100000000ull - GENERIC_ROM_SIZE)
#define GENERIC_VGA_IO_BASE   0x00000000C0000000ull
#define GENERIC_VGA_IO_SIZE   0x30u                    /* ports 3B0h-3DFh */

/* The standard VGA's linear frame buffer (its 16 MiB BAR0), where
 * qemu-system-ia64's EFI firmware draws its GOP modes and Windows its VESA
 * modes (generic_vbe.h). */
#define GENERIC_QEMU_VGA_FB_BASE 0x00000000C4000000ull
#define GENERIC_QEMU_VGA_FB_SIZE 0x01000000u
#define GENERIC_QEMU_VGA_MMIO_BASE 0x00000000C8000000ull
#define GENERIC_QEMU_VGA_MMIO_SIZE 0x10000u
/* The display card's slot and INTA# (GSI 16 + 5 % 4, by the _PRT). */
#define GENERIC_VIDEO_PCI_DEV 5u
#define GENERIC_VIDEO_GSI     17u
/* -vga rage128: ATI's card where qemu-system-ia64's ia64-vpc puts its ATI -
 * slot 5, the frame buffer (a 64 MiB window on 16 MiB of VRAM) at
 * GENERIC_QEMU_VGA_FB_BASE, the registers at GENERIC_QEMU_VGA_MMIO_BASE -
 * and its block I/O here. */
#define GENERIC_RAGE128_IO_BASE 0xC600u
#define GENERIC_RAGE128_DEVICE_ID 0x5046u  /* Rage 128 PF, as QEMU ia64-vpc */
#define GENERIC_QEMU_PCI_ECAM_BASE 0x0000007FF0000000ull
#define GENERIC_QEMU_PCI_ECAM_SIZE 0x10000000ull
#define GENERIC_QEMU_NVRAM_BASE 0x00000000FFF00000ull
#define GENERIC_QEMU_NVRAM_SIZE 0x10000u

/* The LSI53C895A SCSI controller where QEMU's ia64-vpc puts it: PCI 0:4.0,
 * BARs at fixed addresses (its firmware reads BAR1 and requires this one),
 * INTA# routed to GSI 16 by the firmware's _PRT. */
#define GENERIC_LSI_PCI_DEV    4u
#define GENERIC_LSI_IO_BASE    0xC200u
#define GENERIC_LSI_MMIO_BASE  0xC1030000u
#define GENERIC_LSI_RAM_BASE   0xC1032000u
#define GENERIC_LSI_GSI        16u
/* The CMD646 IDE controller at PCI 0:0.0: INTA# (a channel in native
 * mode) reaches GSI 16 + 0 % 4 by the same _PRT, shared with the LSI. */
#define GENERIC_IDE_GSI        16u
/* The Intel 82559 LAN (-nic, default on a user-mode backend) and the PCI
 * sound card (-soundhw, default CS4281) - the i2000's onboard pair, which
 * XP/2003 64-bit drive with inbox drivers (net557.inf, wdma_cwr.inf).  The
 * firmware's _PRT routes slot N INTA# to GSI 16 + N % 4 and lists slots 0-6
 * (0 the CMD646, 4 the LSI, 5 the VGA); it doesn't program the BARs of
 * devices it has no driver for, so they are assigned as the LSI's are,
 * inside its PCI0 _CRS window (C1000000-D0FFFFFF, I/O 0-FFFF). */
#define GENERIC_NIC_PCI_DEV     1u
#define GENERIC_NIC_GSI         17u
#define GENERIC_NIC_MMIO_BASE   0xC1040000u     /* CSRs, 4 KiB */
#define GENERIC_NIC_IO_BASE     0xC300u         /* CSRs, 64 ports */
#define GENERIC_NIC_FLASH_BASE  0xC1100000u     /* flash window, 1 MiB */
#define GENERIC_AUDIO_PCI_DEV   2u
#define GENERIC_AUDIO_GSI       18u
#define GENERIC_AUDIO_MMIO_BASE 0xC1050000u     /* CS4281 registers, 4 KiB */
#define GENERIC_AUDIO_FIFO_BASE 0xC1060000u     /* CS4281 FIFO RAM, 64 KiB */
#define GENERIC_AUDIO_MIXER_IO  0xC400u         /* AC'97: mixer, 256 ports */
#define GENERIC_AUDIO_BM_IO     0xC500u         /* AC'97: bus master, 64 ports */

#define GENERIC_QEMU_UART_BASE 0x00000047F0000000ull
#define GENERIC_QEMU_UART_SIZE 0x8u

/* The processor interrupt block's delivery region (the local SAPIC block
 * GEMU EFI's MADT names): a CPU interrupts one by storing to it. */
#define GENERIC_PIB_BASE      0x00000000FEE00000ull
#define GENERIC_PIB_SIZE      0x100000ull

/* Minimal Intel 82093-style I/O SAPIC.  IA-64 Windows requires one during
 * HAL phase one even before any routed PCI interrupt is enabled. */
#define GENERIC_IOSAPIC_BASE  0x0000000080110000ull
#define GENERIC_IOSAPIC_SIZE  0x100u
#define GENERIC_ACPI_PM_BASE   0x0000000080112000ull
#define GENERIC_ACPI_PM_SIZE   0x10u
#define GENERIC_LEGACY_IO_BASE 0x000000800010000000ull
/* Real IA-64 HAL never addresses this window with a plain linear port
 * offset - it uses the architectural "sparse I/O space" encoding (see
 * sparse_io_decode() in machine_generic_ia64.c), which needs ~4 bytes of
 * address space per port bit rather than 1. Sized to comfortably cover
 * every port (the LSI53C895A's BAR0 sits at 0xC200) once sparse-encoded,
 * matching reference/qemu-system-ia64's IA64_PCI_IO_SIZE convention. */
#define GENERIC_LEGACY_IO_SPARSE_SIZE 0x4000000ull   /* all 64K ports */

/* -vga: the display card in PCI slot 5. */
typedef enum {
    GENERIC_VIDEO_STD,          /* the standard VGA (1234:1111), the default */
    GENERIC_VIDEO_RAGE128,      /* ATI Rage 128 */
    GENERIC_VIDEO_NONE,         /* none: no VGA, no INT 10h ROM, no EFI screen */
} GenericVideo;

typedef struct {
    uint64_t        ram_size;
    GemuDisplayType display_type;
    int             display_scale;
    bool            no_shutdown;
    /* Disks come from the shared drive table (gemu/drive.h): IDE by
     * default, on the CMD646's two channels (-hda ide0-hd0, -cdrom
     * ide1-cd0); if=scsi puts one on the LSI53C895A. */
    const char     *cpu;        /* NULL or "merced" (default), "mckinley" */
    Ia64CpuId       cpu_id;     /* -cpu NAME,family=... overrides */
    /* -serial SPEC: attach a 16550-style COM1 UART (port 0x3F8, inside
     * the legacy I/O window - see GENERIC_LEGACY_IO_BASE) to a host
     * transport, for a real Windows kernel debugger (WinDbg/KD) to
     * attach to over a serial transport. NULL = no UART. SPEC is one of:
     *   "stdio"          host's own stdin/stdout, raw byte mode (shares
     *                     stdout with the VGA-mirror text echo - casual
     *                     use only, not a clean KD wire)
     *   "tcp:HOST:PORT"  a dedicated listening socket, one reconnectable
     *                     client at a time - the one to point a real
     *                     debugger at */
    const char     *serial_spec;
    bool            menu_disabled; /* machine XML's menu="disabled" */
    bool            mouse_enabled; /* PS/2 mouse on the 8042's aux port (default) */
    /* -device battery[,OPTIONS]: a laptop battery and AC adapter
     * (hardware/device/power/acpi_battery.h), in GEMU EFI's ACPI tables.
     * NULL = none; else the options ("" for the defaults). */
    const char     *battery;
    /* -nvram FILE: the firmware's NVRAM store (EFI variables, so the boot
     * entries); NULL = ~/.gemu/generic-ia64-efi.nvram (GEMU EFI) or
     * generic-ia64.nvram (-bios), "none" = memory only. */
    const char     *nvram;
    bool            jit;           /* -accel jit: the dynamic translator for the
                                    * processor's fast path */
    struct GemuNic *nic;           /* the 82559 LAN (gemu/net.h), NULL = -nic none */
    PciAudioModel   sound;         /* -soundhw: CS4281 (default), AC'97 or none */
    /* -boot, as QEMU's: [order=]DRIVES[,once=DRIVES][,menu=on|off]
     * [,strict=on|off][,reboot-timeout=MS][,splash=..][,splash-time=..];
     * c is the first hard disk, d the first CD-ROM (GEMU EFI: a the
     * floppy).  NULL = the firmware's own order (GEMU EFI: disk, CD-ROM,
     * floppy; QEMU's: its NVRAM's BootOrder, then the CD). */
    const char     *boot;
    /* No -bios: run GEMU EFI (firmware/ia64-efi), not a loaded image. */
    bool            builtin_firmware;
    GenericVideo    video;         /* -vga std (default), rage128 or none */
} GenericConfig;

typedef struct Ia64GenericState Ia64GenericState;

Ia64GenericState *ia64_generic_create(const GenericConfig *cfg);
void               ia64_generic_run(Ia64GenericState *s, const GenericConfig *cfg);
void               ia64_generic_destroy(Ia64GenericState *s);

bool ia64_generic_load_firmware(Ia64GenericState *s, const char *path);
