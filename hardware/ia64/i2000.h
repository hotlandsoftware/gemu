#pragma once

#include "gemu/display.h"
#include "audio/pci_audio.h"
#include "cpu_id.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * HP i2000 - Itanium (Merced) workstation, Intel 460GX chipset.
 *
 * Skeleton physical memory map (what exists so far):
 *
 *   0x0000000000000000 +--------------------------+
 *                      | SDRAM (default 2 GiB,    |
 *                      | i2000 max 2 GiB)         |
 *          ram_size    +--------------------------+
 *                      | (open bus - 460GX SAC/   |
 *                      |  PXB/IFB decode later)   |
 *   0x000000007FF00000 +--------------------------+
 *                      | chipset scratch (1 MiB), |
 *                      | always backed regardless |
 *                      | of ram_size for legacy   |
 *                      | firmware/snapshot        |
 *                      | compatibility            |
 *   0x0000000080000000 +--------------------------+
 *                      | (open bus)               |
 *   0x00000000FFC00000 +--------------------------+
 *                      | 4 MiB firmware flash     |
 *                      | (PAL + SAL + EFI, e.g.   |
 *                      |  bios130.BIN)            |
 *   0x0000000100000000 +--------------------------+
 *
 * The flash tail carries the architected IA-64 entry bundles: PALE
 * entrypoints at 0xFFFFFF80..0xFFFFFFB0 (PALE_RESET fetch begins at
 * IP = 0xFFFFFFB0, 4 GiB - 0x50), firmware pointer slots below
 * 0xFFFFFFF0, and the IA-32 compatibility reset vector at 0xFFFFFFF0.
 */

#define I2000_FLASH_SIZE   0x400000u                              /* 4 MiB */
#define I2000_FLASH_BASE   (0x100000000ull - I2000_FLASH_SIZE)    /* 0xFFC00000 */
#define I2000_RAM_MAX      0x80000000ull                          /* 2 GiB */
#define IA64_RESET_VECTOR  0xFFFFFFB0ull

typedef enum { IA64_RTC_LOCALTIME, IA64_RTC_UTC, IA64_RTC_DATE } Ia64RtcBase;

typedef struct {
    uint64_t        ram_size;
    /* Disks come from the shared drive table (gemu/drive.h): ide0-hd0
     * (-hda) and ide1-cd0 (-cdrom), claimed by ia64_i2000_create(). */
    GemuDisplayType display_type;
    int             display_scale;
    const char     *vga;
    bool            no_shutdown;
    bool            menu_disabled; /* machine XML's menu="disabled" */
    bool            mouse_enabled; /* -device mouse (i2000 only) */
    struct GemuNic *nic;            /* the onboard 82559 LAN (gemu/net.h), NULL = -nic none */
    bool            jit;            /* -accel jit (default) vs interpreter */
    Ia64CpuId       cpu_id;         /* -cpu merced,family=... overrides */
    PciAudioModel   sound;          /* -soundhw: onboard CS4281 or alternate */
    /* Option ROMs found by -rom DIR (SHA-256 matched), or NULL. */
    const char     *video_rom;      /* the display card's video BIOS */
    const char     *nic_rom;        /* 82559 EFI UNDI driver */
    /* -nvram FILE: the firmware's flash database and RTC battery RAM, loaded
     * and saved there instead of the per-firmware default in the config
     * directory.  NULL = the default. */
    const char     *nvram;
    /* -rtc base=: where the battery clock starts at every power-on. The RTC
     * keeps calendar time with no zone, as a PC's does: localtime (default,
     * what Windows expects), utc, or a fixed date, rtc_base_seconds - a
     * count from 1970-01-01T00:00:00 in the clock's own terms. */
    Ia64RtcBase     rtc_base;
    int64_t         rtc_base_seconds;
} Ia64Config;

typedef struct Ia64I2000State Ia64I2000State;

Ia64I2000State *ia64_i2000_create(const Ia64Config *cfg);
void            ia64_i2000_run(Ia64I2000State *s, const Ia64Config *cfg);
void            ia64_i2000_destroy(Ia64I2000State *s);

/* Load a firmware flash image (at most 4 MiB, top-aligned into the flash
 * window so the reset bundles land at their architected addresses). */
bool ia64_i2000_load_firmware(Ia64I2000State *s, const char *path);
/* Install the display card's video BIOS image (PCI expansion ROM). False if
 * the machine has no display card or the file is not a ROM image. */
bool ia64_i2000_load_video_rom(Ia64I2000State *s, const char *path);

/* Physical address space accessors for platform integration and tests. */
uint8_t ia64_i2000_phys_read8 (Ia64I2000State *s, uint64_t addr);
void    ia64_i2000_phys_write8(Ia64I2000State *s, uint64_t addr, uint8_t val);
uint32_t ia64_i2000_phys_read32(Ia64I2000State *s, uint64_t addr);
void     ia64_i2000_phys_write32(Ia64I2000State *s, uint64_t addr, uint32_t val);
