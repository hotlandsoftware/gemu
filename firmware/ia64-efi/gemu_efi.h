#pragma once
/*
 * GEMU EFI: the built-in firmware for IA-64 machines.  It runs in the host,
 * as C, and knows the machine only through the platform table below - none
 * of its files include a machine's headers.  A machine creates it, resets
 * it with the machine, polls it each frame and hands it the keyboard while
 * it owns it; everything else (the boot manager, the shell, later the EFI
 * services, file systems and OS loaders) lives here.
 *
 * The boot manager: a menu (EFI Shell, Boot From... Hard Drive / CD-ROM /
 * Floppy, Reset System, Power Off) that boots in QEMU's -boot order
 * (default: hard disk, CD-ROM, floppy) after 5 seconds without a key.
 *
 * Stage 1 of the plan: the boot manager and the shell, with devices found
 * and read but no OS loader started yet (so the CPU never runs).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GemuEfi GemuEfi;

typedef enum {
    GEMU_EFI_DISK,
    GEMU_EFI_CDROM,
    GEMU_EFI_FLOPPY,
} GemuEfiMedia;

/* A block device the firmware can boot from. */
typedef struct {
    GemuEfiMedia media;
    bool     present;           /* a medium is in it (a disk always is) */
    uint32_t block_size;        /* bytes: 512, or 2048 for a CD */
    uint64_t blocks;
    char     name[48];          /* how menus and `map` show it: "SCSI disk 0" */
} GemuEfiDevice;

/* What the machine provides.  Callbacks get `ud`; any may be NULL (the
 * firmware then does without: no screen, no devices, ...). */
typedef struct {
    void       *ud;
    const char *machine;        /* "generic-ia64" */
    const char *processor;      /* "Itanium (Merced)" */
    uint64_t    ram_size;       /* bytes */

    /* The console: a w x h framebuffer of 0x00RRGGBB pixels to draw in,
     * shown from now on; its pixels, with *stride pixels from one row to
     * the next.  NULL: no screen. */
    uint32_t *(*screen)(void *ud, unsigned w, unsigned h, unsigned *stride);
    /* A monotonic clock in nanoseconds (the countdown, the shell's timers),
     * and the time of day in seconds since 1970 UTC (`date`, `time`). */
    uint64_t  (*clock_ns)(void *ud);
    uint64_t  (*unix_time)(void *ud);

    /* The block devices, 0..count-1, in the machine's order. */
    unsigned  (*device_count)(void *ud);
    bool      (*device_info)(void *ud, unsigned i, GemuEfiDevice *out);
    bool      (*device_read)(void *ud, unsigned i, uint64_t lba, uint32_t count, void *buf);

    /* Asked for by the menu or the shell; the machine resets the firmware
     * (gemu_efi_reset) as part of its own reset. */
    void      (*reset)(void *ud);
    void      (*power_off)(void *ud);
} GemuEfiPlatform;

/* QEMU's -boot, parsed by the machine. */
typedef struct {
    /* Drive letters: a/b the floppy, c the hard disk, d the CD-ROM (others,
     * such as n for the network, are skipped).  "" = the default, "cda". */
    char order[17];
    char once[17];              /* for the first boot only, then order */
    int  menu;                  /* -1 not given, 0 off (boot at once), 1 on */
    bool strict;                /* only the listed drives, not the rest after */
    long reboot_timeout_ms;     /* nothing booted: reset after this; -1 never */
    long splash_time_ms;        /* the countdown, when given; -1 = 5 s */
} GemuEfiBootOptions;

#define GEMU_EFI_SCREEN_W 800u
#define GEMU_EFI_SCREEN_H 600u
#define GEMU_EFI_COUNTDOWN_MS 5000u

/* The platform table is copied; `boot` may be NULL (the defaults). */
GemuEfi *gemu_efi_create(const GemuEfiPlatform *platform, const GemuEfiBootOptions *boot);
void     gemu_efi_destroy(GemuEfi *efi);

/* Power-on and every reset of the machine: the screen, the devices, the
 * menu and its countdown, from the start. */
void     gemu_efi_reset(GemuEfi *efi);
/* Often (each frame) while the machine runs: timers, the countdown. */
void     gemu_efi_poll(GemuEfi *efi);

/* While true, keys go to gemu_efi_key and not the machine's keyboard. */
bool     gemu_efi_owns_keyboard(const GemuEfi *efi);
/* A key pressed or released: an X11 keysym (ASCII for the printable keys;
 * 0xff0d Return, 0xff1b Escape, 0xff52 Up, ...), or a control character
 * (13 or 10 for Enter, 27 Escape, 8 or 127 Backspace). */
void     gemu_efi_key(GemuEfi *efi, uint32_t keysym, bool down);
/* While false the machine leaves its processor stopped: the firmware is
 * at its menu or shell, in the host.  (Always false in stage 1.) */
bool     gemu_efi_cpu_runs(const GemuEfi *efi);

/* The firmware's state for save states: plain bytes (no pointers), the
 * same size for every firmware of this build. */
void    *gemu_efi_state(GemuEfi *efi, size_t *len);

/* The screen as text (for tests and the monitor): row `row`'s characters,
 * trailing blanks dropped; false past the last row. */
bool     gemu_efi_screen_row(const GemuEfi *efi, unsigned row, char *buf, size_t len);
