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
 * Booting: the firmware finds the EFI system partitions (GPT, MBR or a CD's
 * El Torito image, FAT inside), loads \EFI\BOOT\BOOTIA64.EFI or a Boot####
 * option's loader into guest RAM and starts the processor in it.  The EFI
 * services the loader calls are small guest stubs whose break.m traps into
 * this firmware (gemu_efi_call): the machine passes those breaks on.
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
    /* Where it is, for its EFI device path: PCI device and function of its
     * controller, and on that controller a SCSI target and LUN, or (ATAPI)
     * channel 0/1 and drive 0 master / 1 slave. */
    bool     atapi;
    uint8_t  pci_dev, pci_fn;
    uint16_t target, lun;
} GemuEfiDevice;

/* Processor registers, for gemu_efi_call's arguments and results. */
#define GEMU_EFI_REG_GR(n) (n)              /* r0-r127, the current frame's */
#define GEMU_EFI_REG_CR(n) (0x100u + (n))   /* cr.iip is GEMU_EFI_REG_CR(19) */
#define GEMU_EFI_REG_IP    0x200u

/* Where the processor starts an image: physical mode, as at a SAL handoff
 * to an OS loader (psr.ic and psr.ac, register bank 1, ar.rsc 0). */
typedef struct {
    uint64_t ip;                /* a bundle */
    uint64_t sp;                /* r12: the memory stack's top, 16 below it */
    uint64_t bsp;               /* ar.bsp/ar.bspstore: the register stack */
    uint64_t iva;               /* cr.iva: the firmware's vector table */
} GemuEfiCpuStart;

/* break.m GEMU_EFI_BREAK: the firmware's services, the service in r2. */
#define GEMU_EFI_BREAK UINT64_C(0x100010)

/* Address space that isn't RAM, for the memory map an OS loader gets. */
typedef enum {
    GEMU_EFI_REGION_RESERVED,   /* RAM the OS must leave alone (low memory) */
    GEMU_EFI_REGION_MMIO,       /* device registers */
    GEMU_EFI_REGION_MMIO_RUNTIME, /* ... that the runtime services use too */
    GEMU_EFI_REGION_IO_PORTS,   /* the memory-mapped I/O port space */
} GemuEfiRegionKind;

typedef struct {
    uint64_t base, size;
    GemuEfiRegionKind kind;
} GemuEfiRegion;

/* The machine's hardware, as the OS is told of it: the memory map's other
 * regions, and the ACPI and SMBIOS tables.  A zero means "none". */
#define GEMU_EFI_MAX_REGIONS 16
typedef struct {
    GemuEfiRegion region[GEMU_EFI_MAX_REGIONS];
    unsigned n_region;
    unsigned cpus;              /* processor objects (1 enabled: the boot CPU) */
    uint64_t local_sapic;       /* the processors' interrupt block */
    uint64_t io_sapic;          /* one I/O SAPIC, its interrupts from GSI 0 */
    uint16_t acpi_pm_port;      /* PM1 event (+4 control, +8 timer, +0xC reset) */
    uint8_t  sci_irq;
    uint8_t  reset_value;       /* written to acpi_pm_port + 0xC to reset */
    uint16_t gpe0_port;         /* GPE0: 2 status bytes, then 2 enable bytes (raise the SCI) */
    /* A laptop battery and AC adapter: acpi_battery.h's registers here,
     * their events on GPE 0 (needs gpe0_port); the machine is a mobile
     * one.  (No _S4: Windows for Itanium can't hibernate, and with one
     * offered its powercfg /hibernate crashes.) */
    uint16_t battery_port;
    uint64_t pci_ecam;          /* bus 0's configuration space; buses 0-255 */
    uint64_t pci_io_size;       /* the root bridge's I/O ports, from 0 */
    uint64_t pci_mem_base, pci_mem_size;
    bool pci_vga_window;        /* the root bridge also decodes A0000-BFFFF (a VGA on it) */
    unsigned pci_slots;         /* routed devices 0..slots-1: INTA-D of device */
    unsigned pci_gsi;           /*   d go to GSI pci_gsi + (d + pin) % 4 */
    bool     ps2;               /* an 8042: ports 60/64, IRQs 1 and 12 */
    bool     ps2_mouse;         /*   with a mouse on its aux port (else not listed) */
    uint64_t uart;              /* a memory-mapped 16550 */
    uint8_t  uart_irq;
    const char *vendor, *product;   /* SMBIOS: "GEMU", "generic-ia64" */
} GemuEfiHardware;

/* What the machine provides.  Callbacks get `ud`; any may be NULL (the
 * firmware then does without: no screen, no devices, ...). */
typedef struct {
    void       *ud;
    const char *machine;        /* "generic-ia64" */
    const char *processor;      /* "Itanium (Merced)" */
    uint64_t    ram_size;       /* bytes */

    /* The console: a w x h framebuffer of 0x00RRGGBB pixels to draw in,
     * shown from now on and cleared to black; its pixels, with *stride
     * pixels from one row to the next.  w x h is 800x600, or a mode an
     * image picks through the Graphics Output Protocol: 640x480, 1024x768
     * or 1280x1024.  NULL: no screen. */
    uint32_t *(*screen)(void *ud, unsigned w, unsigned h, unsigned *stride);
    /* Where the guest sees those pixels (a linear frame buffer's physical
     * address), for the Graphics Output and UGA Draw protocols; 0: the
     * guest can't, and there are no such protocols. */
    uint64_t  screen_base;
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

    /* For booting (all needed, or the firmware boots nothing): */
    /* Guest RAM from physical address 0, ram_size bytes, for the firmware
     * to read and write directly. */
    uint8_t  *(*ram)(void *ud);
    /* The ranges of it that are RAM (below ram_size; the rest of it is
     * holes, such as the legacy VGA window): range i, false past the last. */
    bool      (*ram_range)(void *ud, unsigned i, uint64_t *base, uint64_t *size);
    /* Block writes; NULL: the devices are read-only. */
    bool      (*device_write)(void *ud, unsigned i, uint64_t lba, uint32_t count,
                              const void *buf);
    /* Reset the processor into `start`; it runs while gemu_efi_cpu_runs. */
    void      (*cpu_start)(void *ud, const GemuEfiCpuStart *start);
    uint64_t  (*cpu_get)(void *ud, unsigned reg);
    void      (*cpu_set)(void *ud, unsigned reg, uint64_t value);  /* GRs r1-r31 */
    /* Code was written to guest RAM [addr, addr+len): drop what the
     * processor cached of it.  May be NULL. */
    void      (*code_written)(void *ud, uint64_t addr, uint64_t len);
    /* The OS called ExitBootServices: the console is its now, so the
     * machine puts the display back the way the OS expects to find it
     * (plain VGA rather than the firmware's framebuffer): text of
     * cols x rows, the console mode its loader was told it had (ELILO hands
     * that to Linux), or 0 x 0 if it never asked - a PC's 80x25 (Windows
     * expects that).  May be NULL. */
    void      (*exit_boot)(void *ud, unsigned cols, unsigned rows);
    /* The physical address a data access to `va` reaches now (the
     * processor's translation as it stands, physical if that is off),
     * without faulting it; false if it isn't mapped.  For the runtime
     * services, which the OS calls with its own virtual pointers.  NULL:
     * pointers are taken as physical. */
    bool      (*translate)(void *ud, uint64_t va, uint64_t *pa);
    /* The non-volatile variables (the boot entries, BootOrder, ...)
     * changed: `data` is all of them, for the machine to keep (a file) and
     * give back with gemu_efi_load_nvram.  NULL: they last until the
     * machine is switched off. */
    void      (*nvram_write)(void *ud, const void *data, size_t len);
    /* PAL and SAL: the break.m immediates the machine answers as PAL_PROC
     * (static calls, returning with br b0) and SAL_PROC (br.ret), for the
     * SAL system table's entry points; 0 if it has none. */
    uint64_t  pal_break, sal_break;
    /* The break.m immediate the processor answers as the floating-point
     * software assist (FPSWA, the OS's handler for FP faults it can't
     * finish), called with br.ret; 0: no FPSWA protocol. */
    uint64_t  fpswa_break;
    GemuEfiHardware hw;
    /* The devices, for the PCI I/O protocol (one on each function of bus
     * 0, configured through hw.pci_ecam): physical addresses past RAM -
     * configuration space and the memory BARs - and the I/O ports.  Sizes
     * 1, 2, 4 or 8 (8 for memory only).  NULL: no PCI I/O protocol. */
    uint64_t  (*bus_read)(void *ud, uint64_t addr, unsigned size);
    void      (*bus_write)(void *ud, uint64_t addr, uint64_t val, unsigned size);
    uint64_t  (*io_read)(void *ud, uint16_t port, unsigned size);
    void      (*io_write)(void *ud, uint16_t port, uint64_t val, unsigned size);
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
/* The non-volatile variables as nvram_write gave them, before the reset
 * that should see them; false (nothing changed) if `data` isn't such a
 * store.  At most GEMU_EFI_NVRAM_MAX bytes. */
bool     gemu_efi_load_nvram(GemuEfi *efi, const void *data, size_t len);
#define GEMU_EFI_NVRAM_MAX (16u + 32768u + 4u)
/* Often (each frame) while the machine runs: timers, the countdown. */
void     gemu_efi_poll(GemuEfi *efi);

/* While true, keys go to gemu_efi_key and not the machine's keyboard. */
bool     gemu_efi_owns_keyboard(const GemuEfi *efi);
/* A key pressed or released: an X11 keysym (ASCII for the printable keys;
 * 0xff0d Return, 0xff1b Escape, 0xff52 Up, ...), or a control character
 * (13 or 10 for Enter, 27 Escape, 8 or 127 Backspace). */
void     gemu_efi_key(GemuEfi *efi, uint32_t keysym, bool down);
/* While false the machine leaves its processor stopped: the firmware is
 * at its menu or shell, in the host. */
bool     gemu_efi_cpu_runs(const GemuEfi *efi);
/* The processor ran break.m GEMU_EFI_BREAK (or GEMU_EFI_BREAK + 1, the
 * vector table's): the firmware does the service, sets the results, and
 * execution goes on after the break.  False if the firmware has nothing
 * running that would make that call (the break is then the guest's). */
bool     gemu_efi_call(GemuEfi *efi, uint64_t imm);

/* The firmware's state for save states: plain bytes (no pointers), the
 * same size for every firmware of this build. */
void    *gemu_efi_state(GemuEfi *efi, size_t *len);

/* The screen as text (for tests and the monitor): row `row`'s characters,
 * trailing blanks dropped; false past the last row. */
bool     gemu_efi_screen_row(const GemuEfi *efi, unsigned row, char *buf, size_t len);
