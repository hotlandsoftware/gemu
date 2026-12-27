#include "generic.h"
#include "generic_vbe.h"
#include "gemu_efi.h"
#include "ia64.h"
#include "ia64_state.h"
#include "vga_ibm_state.h"
#include "serial/ins8250_state.h"
#include "storage/ide_state.h"
#include "gemu/dev/bench.h"
#include "gemu/dev/device.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/state.h"
#include "vga_ibm.h"
#include "rage128.h"
#include "rage128_state.h"
#include "vga.h"
#include "storage/lsi53c895a.h"
#include "network/e100.h"
#include "network/e100_state.h"
#include "audio/pci_audio.h"
#include "audio/pci_audio_state.h"
#include "gemu/audio_out.h"
#include "gemu/net.h"
#include "input/i8042.h"
#include "input/ps2_host.h"
#include "input/ps2_state.h"
#include "vgafont16.h"
#include "gemu/gemu_display.h"
#include "gemu/drive.h"
#include "gemu/monitor.h"
#include "gemu/screendump.h"
#include "gemu/util.h"
#include "serial/ins8250.h"
#include "storage/atapi_cdrom.h"
#include "storage/ata_disk.h"
#include "storage/cmd649.h"
#include "bus/pci.h"
#include "storage/ide.h"
#include "power/acpi_battery.h"
#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The processor's time base: 200 MHz, what the firmware advertises (see the
 * core machine's comment). */
#define GENERIC_ITC_HZ        UINT64_C(200000000)
/* An IA-32 IN or OUT's wait for the I/O space: the same half microsecond
 * as a PCI I/O cycle on the i2000's chipset, at this machine's clock. */
#define GENERIC_IA32_IO_CYCLES 100u
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#endif
#include "gemu/sock.h"
#ifndef _WIN32
#  include <fcntl.h>
#  include <termios.h>
#  include <netinet/tcp.h>
#endif

#define FB_W 640
#define FB_H 400
/* The legacy VGA's picture follows its mode (640x480 for Windows' boot
 * screen and its VGA driver); at most this. */
#define GENERIC_VGA_MAX_W 1024
#define GENERIC_VGA_MAX_H 768
#define INSTR_PER_FRAME 500000
#define GENERIC_ACPI_PM_HZ UINT64_C(3579545)
#define GENERIC_QEMU_RTC_BASE UINT64_C(0x00000000ffef0000)
#define GENERIC_QEMU_RTC_SIZE UINT64_C(0x0000000000002000)

#define GENERIC_KEY_RING 256
#define GENERIC_KEY_PRESS   0x80000000u   /* key_ring: hold the key down */
#define GENERIC_KEY_RELEASE 0x40000000u   /*           let it go (else a tap) */
#define HALT_TRACE_LINES 32
#define HALT_CALL_LINES 32
#define GENERIC_COM1_PORT 0x3F8u

typedef enum {
    GENERIC_SERIAL_NONE = 0,
    GENERIC_SERIAL_STDIO,
    GENERIC_SERIAL_TCP,
} GenericSerialBackend;

struct GenericCore;
static uint32_t generic_acpi_pm_ticks(Ia64GenericState *s);
static uint64_t generic_acpi_pm_read(Ia64GenericState *s, uint32_t off);
static void generic_acpi_pm_write(Ia64GenericState *s, uint32_t off, uint64_t val, unsigned size);
static uint64_t generic_rtc_seconds(Ia64GenericState *s);

struct Ia64GenericState {
    struct GenericCore *core;   /* the core machine (stage I1) */
    GemuMonitor   *monitor;
    GemuDisplay   *display;
    Ia64Cpu        *cpu;

    uint8_t  *ram;
    uint64_t  ram_size;
    uint64_t  efi_clk_ns, efi_clk_tb, efi_clk_host;     /* generic_efi_clock() off host time */
    bool      warned_lost_write;
    bool      warned_pib_mode;      /* an interrupt block mode not modelled */
    uint8_t   rom[GENERIC_ROM_SIZE];
    char      rom_file[512];
    bool      rom_loaded;
    /* The ia64-vpc platform (PCI ECAM, the standard VGA's BARs, NVRAM and
     * RTC windows): QEMU's ia64-firmware.bin, a flat image linked at
     * 0x00100000, or the built-in GEMU EFI (firmware/ia64-efi), `efi`. */
    bool      qemu_firmware;
    GemuEfi  *efi;

    bool         halted;
    Ia64Status halt_status;

    VgaIbm    vga;
    uint32_t  fb[FB_W * FB_H];
    /* With the QEMU firmware the standard VGA's frame buffer and VESA
     * modes (generic_vbe.h) are vbe_vram; its picture is drawn into
     * vbe_out, the legacy VGA's (Windows Setup's text mode) into vga_out.
     * Derived each frame, not state. */
    GenericVbe vbe;
    uint8_t  *vbe_vram;
    uint32_t *vbe_out;
    uint32_t  vga_out[GENERIC_VGA_MAX_W * GENERIC_VGA_MAX_H];
    int       pic_w, pic_h;     /* the picture last rendered (window size) */


    uint32_t iosapic_select;
    uint32_t iosapic_redir[48];      /* 24 redirection entries, low/high */
    uint16_t acpi_pm1_control;
    uint32_t pci_cfg_addr;
    uint8_t  ide_cfg[256];
    /* The ia64-vpc's CMD646 at 0:0.0 (the CMD649 model as a 646): config
     * space, the channels at its BARs and its interrupt status. */
    Cmd649   ide_ctl;
    uint8_t  qemu_vga_cfg[256];
    /* -vga (generic.h): the card in slot 5.  The Rage 128 has its own VGA
     * core (rvga) and shares vbe_vram, which its BAR0 shows; the standard
     * VGA's core and the INT 10h/DISPI side (vbe) are there either way -
     * on the Rage 128 the DISPI registers drive its CRTC. */
    GenericVideo video;
    Vga          rvga;
    Rage128      rage128;
    /* LSI53C895A on PCI 0:4.0 (the slot QEMU's ia64-vpc and its firmware
     * use), with -drive if=scsi disks and CD-ROMs on IDs 0-6. */
    bool        lsi_enabled;
    unsigned    lsi_poll_count;
    /* The 82559 LAN (PCI 0:1.0) and the sound card (0:2.0): see generic.h. */
    bool          nic_enabled;
    E100          nic;
    GemuNic      *net;          /* HOST POINTER: the backend */
    PciAudio      audio;        /* model PCI_AUDIO_NONE: no card */
    GemuAudioOut *audio_out;
    Lsi53c895a  lsi;
    ScsiTarget  scsi[LSI_MAX_TARGETS];
    GemuDrive  *scsi_drive[LSI_MAX_TARGETS];
    bool     warned_sal_unimpl;
    bool     direct_ram_off;    /* memory watches set: no JIT direct RAM */
    /* generic_idle_check() */
    int      idle_skip;         /* -1: not yet read from GEMU_IDLE_SKIP */
    uint64_t idle_dirty, idle_seen[16];
    unsigned idle_n_seen;
    /* Asked for through the ACPI PM block; the run loop acts on them. */
    bool     reset_requested, poweroff_requested;
    /* -device battery: its option string (NULL: none), the device, and
     * the GPE0 block its events come through (ports 2010h-2013h). */
    const char  *battery_opts;
    AcpiBattery *battery;
    uint16_t     gpe_sts, gpe_en;

    /* From a reset until the CPU first runs in virtual mode (PSR.it): the
     * firmware and the boot loaders.  Their time is real time, and -boot
     * chooses the drives they see (generic_boot_*). */
    bool     in_firmware;
    /* -boot: the letters to try this power-on ('c', 'd'; '*' = every
     * drive), the one tried now, and when the firmware gave up on it. */
    bool     boot_given, boot_menu, boot_strict, boot_once_used, menu_pending;
    char     boot_order[17], boot_once[17], boot_seq[4];
    unsigned boot_pos;
    long     boot_reboot_ms;            /* reboot-timeout: -1 = stay halted */
    long     boot_splash_ms;            /* splash-time: -1 = not given */
    bool     boot_menu_given;
    uint64_t boot_failed_ns;            /* 0 = it hasn't */
    char     text_tail[40];             /* the last screen text, for the firmware's messages */
    /* The firmware's NVRAM window (EFI variables: the boot entries) kept in
     * a file, saved when the firmware commits it.  "" = volatile. */
    char     nvram_path[512];
    bool     nvram_warned;
    bool     nvram_foreign;     /* GEMU EFI: the file is someone else's */
    /* PS/2: an 8042 at 60h/64h with the keyboard (IRQ1) and, by default,
     * the mouse (IRQ12) - what the firmware's ACPI tables describe when the
     * handoff block says an i8042 is there. */
    I8042       kbc;
    Ps2Keyboard kbd;
    Ps2Mouse    mouse;
    bool        kbd_irq_sent, aux_irq_sent;  /* the pending byte's edge was raised */
    /* Host side, not state: */
    bool        mouse_enabled;
    uint32_t    keys_held;                    /* ps2_host_actions held */
    uint32_t    key_ring[GENERIC_KEY_RING];   /* typed keys, paced into the keyboard */
    unsigned    key_head, key_tail;
    uint64_t    key_next_tb;
    int         mouse_dx, mouse_dy;           /* motion not yet reported (PS/2 y up) */
    bool        mouse_left, mouse_right;
    uint8_t  qemu_nvram[GENERIC_QEMU_NVRAM_SIZE];

    /* The CMD646's two IDE channels (primary 1F0/3F6, secondary 170/376)
     * and the -drive if=ide devices on them, QEMU's PC numbering: index =
     * channel * 2 + device, so -hda is 0 (primary master), -hdb 1, -cdrom
     * 2 (secondary master), -hdd 3.  Each position is a disk (ide_hd) or a
     * CD-ROM (ide_cd), by its drive's media; ide_drive[i] NULL = nothing
     * there.  The controller is on the PCI bus only with ide_present (some
     * drive).  ide_irq_sent: the interrupt epoch each position last raised
     * (generic_ide_update()).  ide_irq_delivered is no longer used; it stays
     * in the board's state so saves from before the second channel load. */
    IdeChannel ide[2];
    AtaDisk    ide_hd[4];
    AtapiCdrom ide_cd[4];
    GemuDrive *ide_drive[4];
    bool       ide_present;
    uint32_t   ide_irq_sent[4];
    uint32_t   ide_irq_delivered;

    /* -serial: a 16550-style UART at COM1 (port 0x3F8, inside the legacy
     * I/O window). Register semantics ported from i2000's COM1
     * (hardware/machine/ia64/machine_i2000.c) minus its SDL front-panel echo,
     * which doesn't exist on this machine. The point is letting a real
     * Windows kernel debugger (WinDbg/KD) attach over a serial transport
     * instead of us reverse-engineering unsymbolized binaries by hand.
     *
     * Two backends:
     *  - stdio: host's own stdin/stdout, raw byte mode. Simple, but shares
     *    stdout with vga_mirror_to_stdout()'s guest-text echo, so it's
     *    only fit for casual human reading, not a real KD wire protocol.
     *  - tcp: a dedicated listening socket, accepting one client at a
     *    time (reconnectable) - a clean full-duplex byte stream with
     *    nothing else ever written to it. This is the one a real WinDbg
     *    should be pointed at (e.g. via a serial-to-TCP bridge on the
     *    Windows side, the same convention QEMU's "-serial tcp:...,server"
     *    backend uses). */
    bool     serial_enabled;
    GenericSerialBackend serial_backend;
    Ins8250  uart;            /* COM1, a 16450 */
    /* The terminal's side: bytes from the backend (or the monitor's key
     * command) waiting for the UART's receiver. */
    uint8_t  uart_rx[256];
    uint8_t  uart_rx_head, uart_rx_tail;
#ifndef _WIN32
    struct termios uart_saved_term;
    bool           uart_term_raw;
#endif
    gemu_sock_t serial_listen_fd;
    gemu_sock_t serial_client_fd;
};

#define QEMU_IA64_FW_BASE       UINT64_C(0x00100000)
#define QEMU_IA64_HANDOFF_BASE  UINT64_C(0x000FF000)
#define QEMU_IA64_HANDOFF_MAGIC UINT64_C(0x4D41523436414951)

static bool path_ends_with(const char *path, const char *suffix) {
    size_t n = strlen(path), m = strlen(suffix);
    return n >= m && strcmp(path + n - m, suffix) == 0;
}

static void generic_qemu_firmware_reset(Ia64GenericState *s) {
    Ia64Cpu *m = s->cpu;
    if (!s->serial_enabled)
        s->serial_enabled = true;
    ia64_reset(m);
    m->ip = QEMU_IA64_FW_BASE;
    m->br[0] = QEMU_IA64_FW_BASE;
    m->cr[2] = UINT64_C(0x10000);       /* cr.iva */
    m->cr[8] = 0;                       /* cr.pta */
    m->cr[0] = (UINT64_C(1) << 8) | (UINT64_C(1) << 9); /* DCR.dm|dp */
    m->rr[0] = UINT64_C(0x30);
    m->ar[0] = QEMU_IA64_FW_BASE;       /* ar.k0 */
    m->ar[16] = UINT64_C(0xC);          /* ar.rsc: enforced lazy mode */
    m->ar[17] = UINT64_C(0x80000);      /* ar.bsp */
    m->ar[18] = UINT64_C(0x80000);      /* ar.bspstore */
    m->gr_static[1] = QEMU_IA64_FW_BASE;
    m->gr_static[12] = UINT64_C(0x07FFFFF0);
}

/* ── NVRAM file ─────────────────────────────────────────────────────────────
 * As QEMU's ia64-vpc keeps it: the 64 KiB window, saved when the firmware
 * writes "NVCOMMIT" to its last eight bytes, in a file of 64 KiB or of
 * 512 KiB (whose tail is kept as found). */
#define GENERIC_NVRAM_COMMIT_OFFSET (GENERIC_QEMU_NVRAM_SIZE - 8u)
#define GENERIC_NVRAM_COMMIT_MAGIC  UINT64_C(0x54494d4d4f43564e)     /* "NVCOMMIT" */
#define GENERIC_NVRAM_FILE_SIZE     (512u * 1024u)

static long generic_file_size(FILE *f) {
    if (fseek(f, 0, SEEK_END) != 0) return -1;
    long n = ftell(f);
    rewind(f);
    return n;
}

static void generic_nvram_load(Ia64GenericState *s) {
    if (!s->nvram_path[0]) return;
    FILE *f = fopen(s->nvram_path, "rb");
    if (!f) return;                             /* not created yet */
    long n = generic_file_size(f);
    if (n == GENERIC_QEMU_NVRAM_SIZE || n == GENERIC_NVRAM_FILE_SIZE) {
        if (fread(s->qemu_nvram, 1, GENERIC_QEMU_NVRAM_SIZE, f) != GENERIC_QEMU_NVRAM_SIZE)
            memset(s->qemu_nvram, 0, GENERIC_QEMU_NVRAM_SIZE);
    } else if (n > 0) {
        fprintf(stderr, "gemu: ignoring NVRAM '%s': %ld bytes, expected %u or %u\n",
                s->nvram_path, n, GENERIC_QEMU_NVRAM_SIZE, GENERIC_NVRAM_FILE_SIZE);
    }
    fclose(f);
}

static void generic_nvram_commit(Ia64GenericState *s) {
    if (!s->nvram_path[0]) return;
    static uint8_t file[GENERIC_NVRAM_FILE_SIZE];
    size_t len = GENERIC_NVRAM_FILE_SIZE;
    memset(file, 0, sizeof file);
    FILE *f = fopen(s->nvram_path, "rb");
    if (f) {
        long n = generic_file_size(f);
        if (n == GENERIC_NVRAM_FILE_SIZE) {
            if (fread(file, 1, len, f) != len) memset(file, 0, sizeof file);
        } else if (n == GENERIC_QEMU_NVRAM_SIZE) {
            len = GENERIC_QEMU_NVRAM_SIZE;
        } else if (n > 0) {
            if (!s->nvram_warned)
                fprintf(stderr, "gemu: not saving NVRAM over '%s': %ld bytes, expected %u or %u\n",
                        s->nvram_path, n, GENERIC_QEMU_NVRAM_SIZE, GENERIC_NVRAM_FILE_SIZE);
            s->nvram_warned = true;
            fclose(f);
            return;
        }
        fclose(f);
    }
    memcpy(file, s->qemu_nvram, GENERIC_QEMU_NVRAM_SIZE);
    /* Written aside and renamed over, so a crash can't leave half a store. */
    char tmp[sizeof s->nvram_path + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", s->nvram_path);
    f = fopen(tmp, "wb");
    bool ok = f && fwrite(file, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok)
        remove(tmp);
    else
        ok = gemu_replace_file(tmp, s->nvram_path);
    if (!ok) {
        if (!s->nvram_warned)
            fprintf(stderr, "gemu: failed to save NVRAM '%s'\n", s->nvram_path);
        s->nvram_warned = true;
    }
}

static void generic_write_qemu_handoff(Ia64GenericState *s) {
    uint64_t words[10] = {
        QEMU_IA64_HANDOFF_MAGIC, 9, s->ram_size,
        1, /* VGA console */
        0, /* IDE DMA disabled until the generic BMDMA model is complete */
        0, 0, /* no separate debug UART */
        1, /* an i8042: PS/2 keyboard and mouse at 60h/64h */
        1, /* one processor */
        s->nvram_path[0] != 0, /* NVRAM persistent: kept in a file */
    };
    memcpy(s->ram + QEMU_IA64_HANDOFF_BASE, words, sizeof(words));
}

static uint64_t size_mask(unsigned size) {
    return size >= 8 ? ~0ull : (UINT64_C(1) << (size * 8)) - 1;
}

static void generic_raise_irq(Ia64GenericState *s, unsigned irq) {
    if (irq >= 24)
        return;
    uint32_t low = s->iosapic_redir[irq * 2];
    uint8_t vector = (uint8_t)low;
    if (!(low & (1u << 16)) && vector >= 0x10)
        ia64_raise_external(s->cpu, vector);
}

static uint64_t generic_now(void *ctx) {
    return ((Ia64GenericState *)ctx)->cpu->ninsts;
}

static bool generic_ide_is_cd(const Ia64GenericState *s, unsigned i) {
    return s->ide_drive[i] && gemu_drive_media(s->ide_drive[i]) == GEMU_DRIVE_MEDIA_CDROM;
}

static uint32_t generic_ide_epoch(const Ia64GenericState *s, unsigned i) {
    return generic_ide_is_cd(s, i) ? atapi_cdrom_irq_epoch(&s->ide_cd[i])
                                   : ata_disk_irq_epoch(&s->ide_hd[i]);
}

/* A channel in native mode (its prog-if bit, which an OS may set; the
 * CMD646 starts with both in compatibility mode) interrupts on the
 * controller's INTA# - GSI 16, the firmware's _PRT entry for slot 0 -
 * which is what an ACPI OS uses; in compatibility mode on IRQ14 (primary)
 * or IRQ15 (secondary).  A native channel also raises its
 * legacy IRQ: an I/O SAPIC entry nobody programmed is masked and takes
 * nothing, and a driver that set one up expects it. */
static bool generic_ide_native(const Ia64GenericState *s, unsigned ch) {
    const uint8_t *cfg = s->qemu_firmware ? s->ide_ctl.cfg : s->ide_cfg;
    return (cfg[0x09] >> (ch * 2)) & 1;
}

static void generic_ide_raise(Ia64GenericState *s, unsigned ch) {
    generic_raise_irq(s, ch ? 15 : 14);
    if (generic_ide_native(s, ch))
        generic_raise_irq(s, GENERIC_IDE_GSI);
}

/* Each channel's interrupt follows its selected device's INTRQ: each new
 * interrupt is raised once, as soon as it is visible (the drives have no
 * latency here). */
static void generic_ide_update(Ia64GenericState *s) {
    for (unsigned i = 0; i < 4; i++)
        if (generic_ide_is_cd(s, i)) atapi_cdrom_poll(&s->ide_cd[i]);
    for (unsigned ch = 0; ch < 2; ch++) {
        IdeDevice *sel = ide_selected(&s->ide[ch]);
        if (!sel || !ide_intrq(&s->ide[ch]))
            continue;
        unsigned i = ch * 2 + (sel == s->ide[ch].dev[1]);
        uint32_t epoch = generic_ide_epoch(s, i);
        if (epoch != s->ide_irq_sent[i]) {
            s->ide_irq_sent[i] = epoch;
            generic_ide_raise(s, ch);
        }
    }
}

/* An I/O SAPIC entry (re)programmed while a channel's INTRQ is up: real
 * hardware presents the level at once. */
static void generic_ide_rte_written(Ia64GenericState *s, unsigned gsi) {
    for (unsigned ch = 0; ch < 2; ch++)
        if (ide_intrq(&s->ide[ch]) &&
            (gsi == (ch ? 15u : 14u) || (gsi == GENERIC_IDE_GSI && generic_ide_native(s, ch))))
            generic_raise_irq(s, gsi);
}

/* An I/O port of the CMD646 - a channel at its BARs (or, in legacy mode,
 * the legacy ports), or the bus-master block - read or written. */
static bool generic_ide_io(Ia64GenericState *s, bool write, unsigned port, unsigned size,
                           uint64_t *v) {
    if (!s->ide_present || port > 0xFFFF ||
        !cmd649_pci_ops.io_access(&s->ide_ctl, write, (uint16_t)port, size, v))
        return false;
    if (size == 1 && getenv("IDE_DEBUG"))       /* not the data port's words */
        fprintf(stderr, "IDE: io %s port=%#x size=%u val=%#" PRIx64 "\n",
                write ? "write" : "read", port, size, *v);
    generic_ide_update(s);
    return true;
}

static void generic_serial_tx(Ia64GenericState *s, uint8_t byte);

/* COM1's terminal: output to the -serial backend; input from uart_rx,
 * offered only while the receive register is empty so nothing typed or
 * sent is overrun.  With clock_hz 0 a character takes one tick, and the
 * UART is ticked at every register access and serial poll. */
static void generic_uart_tx(void *dev, uint8_t b) {
    generic_serial_tx(dev, b);
}
static bool generic_uart_rx(void *dev, uint8_t *b) {
    Ia64GenericState *s = dev;
    if ((s->uart.lsr & 0x01) || s->uart_rx_head == s->uart_rx_tail)
        return false;
    *b = s->uart_rx[s->uart_rx_head++];
    return true;
}
static void generic_uart_init(Ia64GenericState *s) {
    s->uart = (Ins8250){
        .model = INS8250_16450, .clock_hz = 0,
        .dev_tx = generic_uart_tx, .dev_rx = generic_uart_rx, .dev = s,
        .modem_in = 0xB0,                      /* CTS, DSR, DCD */
    };
    ins8250_reset(&s->uart);
}

/* IA-64 HAL never uses IN/OUT; it reaches "legacy" I/O ports by computing a
 * memory address within a platform-supplied I/O-space window using the
 * architecturally-standard *sparse* encoding (see the Itanium Software
 * Conventions / DIG64 legacy I/O space convention, also implemented in
 * reference/qemu-system-ia64's hw/ia64/ia64_pci.c ia64_pci_sparse_io_port()):
 *   encoded = ((port >> 2) << 12) | port
 * Our own firmware (gemu-efi) was written against this same window but
 * always used a plain dense/linear offset (encoded == port) instead, since
 * we control both ends - that's fine right up until real Windows HAL code
 * (e.g. kdcom.dll servicing a KD-over-COM1 request, the first thing that
 * ever exercises legacy port I/O here) computes a sparse address for the
 * exact same port and gets back nothing, because nothing ever decoded it.
 * The two conventions self-disambiguate: a real sparse encoding requires
 * bits 11:2 of the low 12 bits to equal bits 9:0 of (encoded>>12), which an
 * ordinary dense port number (small, no bits above 11 set) essentially
 * never satisfies, so dense offsets pass through unchanged. */
static uint64_t sparse_io_decode(uint64_t off) {
    uint64_t group = off >> 12;
    uint64_t low = off & 0xfff;
    if ((group & 0x3ff) == (low >> 2))
        return (group << 2) | (low & 3);
    return off;
}

static uint8_t *qemu_pci_cfg_space(Ia64GenericState *s, unsigned bus,
                                   unsigned dev, unsigned fun) {
    if (bus != 0 || fun != 0)
        return NULL;
    if (dev == 0 && s->ide_present)
        return s->ide_ctl.cfg;
    if (dev == GENERIC_VIDEO_PCI_DEV)
        return s->video == GENERIC_VIDEO_STD ? s->qemu_vga_cfg : NULL;
    return NULL;
}

static uint64_t qemu_pci_cfg_read(Ia64GenericState *s, uint64_t addr,
                                  unsigned size) {
    uint64_t off = addr - GENERIC_QEMU_PCI_ECAM_BASE;
    unsigned bus = (unsigned)(off >> 20) & 0xff;
    unsigned dev = (unsigned)(off >> 15) & 0x1f;
    unsigned fun = (unsigned)(off >> 12) & 7;
    unsigned reg = (unsigned)off & 0xfff;
    if (s->lsi_enabled && bus == 0 && dev == GENERIC_LSI_PCI_DEV && fun == 0)
        return reg + size <= 256 ? lsi53c895a_cfg_read(&s->lsi, reg, size) : 0;
    if (bus == 0 && fun == 0 && dev == GENERIC_NIC_PCI_DEV)
        return s->nic_enabled && reg + size <= 256 ? e100_cfg_read(&s->nic, reg, size)
                                                   : size_mask(size);
    if (bus == 0 && fun == 0 && dev == GENERIC_AUDIO_PCI_DEV)
        return reg + size <= 256 ? pci_audio_cfg_read(&s->audio, reg, size)
                                 : size_mask(size);
    if (s->ide_present && bus == 0 && dev == 0 && fun == 0) {
        uint32_t v = reg + size <= 256 ? cmd649_cfg_read(&s->ide_ctl, reg, size) : 0;
        if (getenv("IDE_DEBUG"))
            fprintf(stderr, "IDE: cmd646 cfg read reg=%#x size=%u -> %#x\n", reg, size, v);
        return v;
    }
    if (s->video == GENERIC_VIDEO_RAGE128 && bus == 0 && dev == GENERIC_VIDEO_PCI_DEV && fun == 0)
        return reg + size <= 256 ? rage128_cfg_read(&s->rage128, reg, size) : size_mask(size);
    uint8_t *cfg = qemu_pci_cfg_space(s, bus, dev, fun);
    if (getenv("IDE_DEBUG")) {
        static unsigned n;
        if (n++ < 300)
            fprintf(stderr, "IDE: pci cfg read bus=%u dev=%u fun=%u reg=%#x size=%u cfg=%p\n",
                    bus, dev, fun, reg, size, (void *)cfg);
    }
    if (!cfg || reg + size > 256)
        return size_mask(size);

    /* PCI BAR sizing probes write all ones and expect the implemented
     * address mask on the following read. */
    if (size == 4 && reg >= 0x10 && reg <= 0x24) {
        uint32_t bar;
        memcpy(&bar, cfg + reg, 4);
        if (bar == UINT32_MAX) {
            static const uint32_t ide_masks[5] = {
                0xfffffff9u, 0xfffffffdu, 0xfffffff9u,
                0xfffffffdu, 0xfffffff1u
            };
            if (dev == 0 && reg <= 0x20)
                return ide_masks[(reg - 0x10) / 4];
            if (dev == 5 && reg == 0x10)
                return 0xff000008u;       /* 16 MiB prefetchable FB */
            if (dev == 5 && reg == 0x18)
                return 0xffff0000u;       /* VGA MMIO register window */
            return 0;
        }
    }
    uint64_t v = 0;
    memcpy(&v, cfg + reg, size);
    return v;
}

static void qemu_pci_cfg_write(Ia64GenericState *s, uint64_t addr,
                               uint64_t val, unsigned size) {
    uint64_t off = addr - GENERIC_QEMU_PCI_ECAM_BASE;
    unsigned bus = (unsigned)(off >> 20) & 0xff;
    unsigned dev = (unsigned)(off >> 15) & 0x1f;
    unsigned fun = (unsigned)(off >> 12) & 7;
    unsigned reg = (unsigned)off & 0xfff;
    if (s->lsi_enabled && bus == 0 && dev == GENERIC_LSI_PCI_DEV && fun == 0) {
        if (reg + size <= 256) lsi53c895a_cfg_write(&s->lsi, reg, size, (uint32_t)val);
        return;
    }
    if (bus == 0 && fun == 0 && dev == GENERIC_NIC_PCI_DEV) {
        if (s->nic_enabled && reg + size <= 256)
            e100_cfg_write(&s->nic, reg, size, (uint32_t)val);
        return;
    }
    if (bus == 0 && fun == 0 && dev == GENERIC_AUDIO_PCI_DEV) {
        if (reg + size <= 256) pci_audio_cfg_write(&s->audio, reg, size, (uint32_t)val);
        return;
    }
    if (s->ide_present && bus == 0 && dev == 0 && fun == 0) {
        if (getenv("IDE_DEBUG"))
            fprintf(stderr, "IDE: cmd646 cfg write reg=%#x size=%u val=%#x\n", reg, size,
                    (unsigned)val);
        if (reg + size <= 256) cmd649_cfg_write(&s->ide_ctl, reg, size, (uint32_t)val);
        return;
    }
    if (s->video == GENERIC_VIDEO_RAGE128 && bus == 0 && dev == GENERIC_VIDEO_PCI_DEV && fun == 0) {
        if (reg + size <= 256) rage128_cfg_write(&s->rage128, reg, size, (uint32_t)val);
        return;
    }
    uint8_t *cfg = qemu_pci_cfg_space(s, bus, dev, fun);
    if (!cfg || reg + size > 256 || reg < 4)
        return;
    memcpy(cfg + reg, &val, size);
}

/* ── SAL_PROC for QEMU's ia64-firmware.bin ──────────────────────────────────
 * That firmware's SAL entry (the SAL system table's entrypoint descriptor)
 * is the stub "break.m 0x100005; br.ret": the platform answers SAL calls,
 * as its reference emulator does.  Arguments are the stacked in0-in7
 * (r32 = function, r33-r39), results r8-r11 (status, value 0-2).  Values
 * follow the reference firmware's own C SAL (reference/qemu-system-ia64/
 * roms/ia64-firmware/firmware.c) for a machine with no RAS records:
 * SAL 3.0, 100 MHz platform base clock (PAL_FREQ_RATIOS' ITC 2/1 is the
 * 200 MHz GENERIC_ITC_HZ), PCI configuration through the ECAM window.
 * Windows' HAL calls it in virtual mode once it is up; before this, every
 * call was a Break fault and Windows stopped with 0x8E (C000001D). */
#define SAL_OK              UINT64_C(0)
#define SAL_NOT_IMPLEMENTED ((uint64_t)-1)
#define SAL_INVALID_ARG     ((uint64_t)-2)
#define SAL_NO_INFORMATION  ((uint64_t)-5)

static bool sal_pci_decode(uint64_t addr, uint64_t size, uint64_t type,
                           uint64_t *ecam) {
    uint64_t seg, bus, dev, fn, off;
    if ((size != 1 && size != 2 && size != 4) || type > 1)
        return false;
    if (type == 0) {
        if (addr >> 32) return false;
        off = addr & 0xff; fn = (addr >> 8) & 7; dev = (addr >> 11) & 0x1f;
        bus = (addr >> 16) & 0xff; seg = (addr >> 24) & 0xff;
    } else {
        if (addr >> 44) return false;
        off = (addr & 0xff) | (((addr >> 8) & 0xf) << 8); fn = (addr >> 12) & 7;
        dev = (addr >> 15) & 0x1f; bus = (addr >> 20) & 0xff;
        seg = (addr >> 28) & 0xffff;
    }
    if ((off & (size - 1)) || off + size > 0x1000 || seg != 0)
        return false;
    *ecam = GENERIC_QEMU_PCI_ECAM_BASE + (bus << 20) + (dev << 15) + (fn << 12) + off;
    return true;
}

static bool generic_firmware_call(void *ud, Ia64Cpu *m, uint64_t imm) {
    Ia64GenericState *s = ud;
    if (s->efi && imm == GEMU_EFI_BREAK) {
        /* GEMU EFI's services; once it has the machine back (the image
         * returned or faulted) the processor stops here. */
        bool done = gemu_efi_call(s->efi, imm);
        if (done && !gemu_efi_cpu_runs(s->efi)) {
            ia64_request_exit(m);
            if (getenv("GEMU_EFI_DUMP")) {          /* how the image got there */
                ia64_dump_calls(m, 64, stderr);
                ia64_dump_trace(m, 400, stderr);
            }
        }
        return done;
    }
    if (!s->qemu_firmware || imm != UINT64_C(0x100005))
        return false;
    uint64_t fid = (uint32_t)ia64_gr(m, 32), a[8];
    for (unsigned i = 1; i < 8; i++)
        a[i] = ia64_gr(m, 32 + i);
    uint64_t st = SAL_OK, v0 = 0, v1 = 0, v2 = 0;
    uint64_t ecam;
    switch (fid) {
    case 0x01000000:                    /* SAL_SET_VECTORS */
    case 0x01000005:                    /* SAL_MC_SET_PARAMS */
    case 0x01000006:                    /* SAL_REGISTER_PHYSICAL_ADDR */
    case 0x01000009:                    /* SAL_CACHE_INIT */
        break;
    case 0x01000008:                    /* SAL_CACHE_FLUSH: no caches modeled */
        if (a[1] < 1 || a[1] > 4) st = SAL_INVALID_ARG;
        break;
    case 0x01000001:                    /* SAL_GET_STATE_INFO: no records */
        st = a[1] > 4 ? SAL_INVALID_ARG : SAL_NO_INFORMATION;
        break;
    case 0x01000002:                    /* SAL_GET_STATE_INFO_SIZE */
        if (a[1] > 4) st = SAL_INVALID_ARG;
        else v0 = 512;                  /* IA64_RAS_MAX_RECORD_SIZE */
        break;
    case 0x01000003:                    /* SAL_CLEAR_STATE_INFO */
        if (a[1] > 4) st = SAL_INVALID_ARG;
        break;
    case 0x01000010:                    /* SAL_PCI_CONFIG_READ */
        if (!sal_pci_decode(a[1], a[2], a[3], &ecam)) st = SAL_INVALID_ARG;
        else v0 = qemu_pci_cfg_read(s, ecam, (unsigned)a[2]);
        break;
    case 0x01000011:                    /* SAL_PCI_CONFIG_WRITE */
        if (!sal_pci_decode(a[1], a[2], a[4], &ecam)) st = SAL_INVALID_ARG;
        else qemu_pci_cfg_write(s, ecam, a[3], (unsigned)a[2]);
        break;
    case 0x01000012:                    /* SAL_FREQ_BASE */
        if (a[1] > 2) { st = SAL_INVALID_ARG; v0 = v1 = UINT64_MAX; }
        else { v0 = a[1] == 0 ? UINT64_C(100000000) : UINT64_MAX; v1 = UINT64_MAX; }
        break;
    default:                            /* MC_RENDEZ, UPDATE_PAL, ... */
        st = SAL_NOT_IMPLEMENTED;
        if (!s->warned_sal_unimpl) {
            s->warned_sal_unimpl = true;
            fprintf(stderr, "generic-ia64: SAL function %#" PRIx64
                    " not implemented\n", fid);
        }
        break;
    }
    if (getenv("GENERIC_SAL_DEBUG"))
        fprintf(stderr, "SAL %#" PRIx64 "(%#" PRIx64 ", %#" PRIx64 ", %#" PRIx64
                ") -> %#" PRIx64 " %#" PRIx64 "\n", fid, a[1], a[2], a[3], st, v0);
    ia64_ia32_gr_write(m, 8, st);
    ia64_ia32_gr_write(m, 9, v0);
    ia64_ia32_gr_write(m, 10, v1);
    ia64_ia32_gr_write(m, 11, v2);
    return true;
}

/* ── PS/2 ──────────────────────────────────────────────────────────────────
 * IRQ1 and IRQ12 (ISA, edge, GSIs 1 and 12) rise once for each byte the
 * 8042 has ready for that port, with its interrupt enabled in the command
 * byte; reading the data port makes the next byte a new edge. */
static void generic_kbc_update(Ia64GenericState *s) {
    i8042_sync_translate(&s->kbc);
    bool k = i8042_kbd_pending(&s->kbc) && (s->kbc.command_byte & 0x01);
    if (k && !s->kbd_irq_sent) generic_raise_irq(s, 1);
    s->kbd_irq_sent = k;
    bool a = i8042_aux_pending(&s->kbc) && i8042_aux_irq_enabled(&s->kbc);
    if (a && !s->aux_irq_sent) generic_raise_irq(s, 12);
    s->aux_irq_sent = a;
}

static void generic_kbc_wire(Ia64GenericState *s) {
    s->kbc.kbd = &s->kbd;
    s->kbc.aux = s->mouse_enabled ? &s->mouse : NULL;
    i8042_sync_translate(&s->kbc);
}

static void generic_ps2_reset(Ia64GenericState *s) {
    ps2_keyboard_init(&s->kbd);
    ps2_mouse_init(&s->mouse);
    i8042_init(&s->kbc, NULL, NULL);
    generic_kbc_wire(s);
    s->kbd_irq_sent = s->aux_irq_sent = false;
    s->key_head = s->key_tail = 0;
    s->mouse_dx = s->mouse_dy = 0;
    s->mouse_left = s->mouse_right = false;
}

/* A typed key (ASCII, or a keysym from the monitor), or with
 * GENERIC_KEY_PRESS/RELEASE a key held down or let go (sendkey's
 * modifiers): queued, and sent to the keyboard no faster than a quick
 * typist - Windows' keyboard class driver drops keys past its 100-event
 * buffer otherwise.  False if the queue is full. */
static bool generic_key_queue(Ia64GenericState *s, uint32_t keysym) {
    unsigned next = (s->key_tail + 1) % GENERIC_KEY_RING;
    if (next == s->key_head) return false;
    s->key_ring[s->key_tail] = keysym;
    s->key_tail = next;
    return true;
}

#define GENERIC_KEY_TAP_TICKS (UINT64_C(200000000) / 50)   /* 20 ms of the 200 MHz ITC */
static void generic_ps2_feed(Ia64GenericState *s) {
    if (s->efi && gemu_efi_owns_keyboard(s->efi)) {
        /* The firmware has the keyboard: no pacing (it takes them all). */
        while (s->key_head != s->key_tail) {
            uint32_t k = s->key_ring[s->key_head];
            s->key_head = (s->key_head + 1) % GENERIC_KEY_RING;
            uint32_t sym = k & ~(GENERIC_KEY_PRESS | GENERIC_KEY_RELEASE);
            if (!(k & GENERIC_KEY_RELEASE)) gemu_efi_key(s->efi, sym, true);
            if (!(k & GENERIC_KEY_PRESS)) gemu_efi_key(s->efi, sym, false);
        }
        return;
    }
    uint64_t now = ia64_get_time_base(s->cpu);
    while (s->key_head != s->key_tail && ps2_keyboard_room(&s->kbd) >= 12 &&
           now >= s->key_next_tb) {
        uint32_t k = s->key_ring[s->key_head];
        s->key_head = (s->key_head + 1) % GENERIC_KEY_RING;
        if (k & (GENERIC_KEY_PRESS | GENERIC_KEY_RELEASE)) {
            ps2_keyboard_key(&s->kbd, k & ~(GENERIC_KEY_PRESS | GENERIC_KEY_RELEASE),
                             (k & GENERIC_KEY_PRESS) != 0);
            s->key_next_tb = now + GENERIC_KEY_TAP_TICKS;
            continue;
        }
        ps2_keyboard_tap(&s->kbd, k);
        /* A tapped capital brings its own Shift make/break: re-assert a
         * Shift the user is still holding. */
        if (s->keys_held & GEMU_ACTION(PS2_HOST_KEY_LSHIFT))
            ps2_keyboard_key(&s->kbd, 0xffe1, true);
        if (s->keys_held & GEMU_ACTION(PS2_HOST_KEY_RSHIFT))
            ps2_keyboard_key(&s->kbd, 0xffe2, true);
        s->key_next_tb = now + GENERIC_KEY_TAP_TICKS;
    }
    /* One mouse packet at a time, sent when the 8042 is empty: motion
     * arriving meanwhile accumulates. */
    if (s->mouse_enabled && !s->mouse.streaming)
        s->mouse_dx = s->mouse_dy = 0;          /* not reporting: drop the backlog */
    if (s->mouse_enabled && s->mouse.streaming && i8042_empty(&s->kbc) &&
        (s->mouse_dx || s->mouse_dy || s->mouse_left != s->mouse.left ||
         s->mouse_right != s->mouse.right)) {
        int dx = s->mouse_dx < -127 ? -127 : s->mouse_dx > 127 ? 127 : s->mouse_dx;
        int dy = s->mouse_dy < -127 ? -127 : s->mouse_dy > 127 ? 127 : s->mouse_dy;
        ps2_mouse_report(&s->mouse, dx, dy, s->mouse_left, s->mouse_right, NULL, NULL);
        s->mouse_dx -= dx;
        s->mouse_dy -= dy;
    }
    generic_kbc_update(s);
}

/* GPE0 (with -device battery): bit 0 is the battery's.  The SCI is a
 * level: raised while a status bit is set and enabled - on the event, and
 * again when the OS enables one already set, or clears one of several. */
#define GENERIC_GPE0_PORT     0x2010u
#define GENERIC_BATTERY_PORT  0x2020u

static void generic_sci_update(Ia64GenericState *s) {
    if (s->gpe_sts & s->gpe_en)
        generic_raise_irq(s, 9);
}

static void generic_battery_notify(void *ud) {
    Ia64GenericState *s = ud;
    s->gpe_sts |= 1;
    generic_sci_update(s);
}

static void generic_battery_power_lost(void *ud, const char *why) {
    Ia64GenericState *s = ud;
    printf("generic: power lost: %s\n", why);
    fflush(stdout);
    s->poweroff_requested = true;
    ia64_request_exit(s->cpu);
}

static uint64_t generic_ns(const Ia64GenericState *s);
static uint64_t generic_battery_now(void *ud) { return generic_ns(ud); }

/* The GPE0 block's and the battery's ports; false for any other. */
static bool generic_battery_io_(Ia64GenericState *s, bool write, unsigned port, unsigned size,
                                uint64_t *v);
/* BATTERY_DEBUG=1: each access, as the OS's AML makes it */
static bool generic_battery_io(Ia64GenericState *s, bool write, unsigned port, unsigned size,
                               uint64_t *v) {
    if (!generic_battery_io_(s, write, port, size, v))
        return false;
    if (getenv("BATTERY_DEBUG"))
        fprintf(stderr, "battery: %s port=%#x size=%u val=%#" PRIx64 " gpe sts=%#x en=%#x\n",
                write ? "write" : "read", port, size, *v, s->gpe_sts, s->gpe_en);
    return true;
}

static bool generic_battery_io_(Ia64GenericState *s, bool write, unsigned port, unsigned size,
                                uint64_t *v) {
    if (!s->battery)
        return false;
    if (port >= GENERIC_GPE0_PORT && port + size <= GENERIC_GPE0_PORT + 4) {
        for (unsigned i = 0; i < size; i++) {
            unsigned off = port - GENERIC_GPE0_PORT + i, sh = (off & 1) * 8;
            uint16_t *reg = off < 2 ? &s->gpe_sts : &s->gpe_en;
            if (!write) {
                if (!i) *v = 0;
                *v |= (uint64_t)((*reg >> sh) & 0xFF) << (8 * i);
            } else {
                uint16_t b = (uint16_t)(((*v >> (8 * i)) & 0xFF) << sh);
                *reg = off < 2 ? (uint16_t)(*reg & ~b)                        /* write 1 to clear */
                               : (uint16_t)((*reg & ~(0xFFu << sh)) | b);
            }
        }
        if (write) generic_sci_update(s);
        return true;
    }
    if (port >= GENERIC_BATTERY_PORT && port + size <= GENERIC_BATTERY_PORT + ACPI_BATTERY_SIZE) {
        unsigned off = port - GENERIC_BATTERY_PORT;
        if (size != 4 || (off & 3)) {           /* the AML's DWordAcc; anything else: nothing */
            if (!write) *v = size_mask(size);
        } else if (write) {
            acpi_battery_write(s->battery, off, (uint32_t)*v);
        } else {
            *v = acpi_battery_read(s->battery, off);
        }
        return true;
    }
    return false;
}

static uint64_t legacy_io_read(Ia64GenericState *s, unsigned port, unsigned size) {
    static unsigned debug_reads;
    if (getenv("GENERIC_DEBUG") && debug_reads++ < 128)
        fprintf(stderr, "generic: io read port=%04X size=%u\n", port, size);
    if (getenv("IDE_DEBUG") &&
        ((port >= 0x1F0 && port <= 0x1F7) || port == 0x3F6 ||
         (port >= 0x170 && port <= 0x177) || port == 0x376)) {
        static unsigned n;
        if (n++ < 300)
            fprintf(stderr, "IDE: read port=%04X size=%u ip=%016" PRIX64 " ninsts=%" PRIu64 "\n",
                    port, size, s->cpu->ip, s->cpu->ninsts);
    }
    if (port == 0xCF8 && size == 4) return s->pci_cfg_addr;
    if (port >= 0x2000 && port + size <= 0x2000 + GENERIC_ACPI_PM_SIZE)
        return generic_acpi_pm_read(s, port - 0x2000);
    {
        uint64_t v;
        if (generic_battery_io(s, false, port, size, &v))
            return v;
    }

    if (port == 0x60 || port == 0x64) {
        uint8_t v;
        if (port == 0x60) {
            v = i8042_read_data(&s->kbc);
            s->kbd_irq_sent = s->aux_irq_sent = false;   /* the next byte is a new edge */
        } else {
            v = i8042_read_status(&s->kbc);
        }
        generic_kbc_update(s);
        return v;
    }
    if (s->lsi_enabled) {
        uint64_t v;
        if (lsi53c895a_io_access(&s->lsi, false, (uint16_t)port, size, &v))
            return v;
    }
    {
        uint64_t v;
        if (s->nic_enabled && e100_io_access(&s->nic, false, (uint16_t)port, size, &v))
            return v;
        if (pci_audio_io_access(&s->audio, false, (uint16_t)port, size, &v))
            return v;
    }
    if (s->qemu_firmware && s->video != GENERIC_VIDEO_NONE) {
        uint64_t v;
        if (generic_vbe_io(&s->vbe, false, (uint16_t)port, size, &v))
            return v;
    }
    if (s->video == GENERIC_VIDEO_RAGE128) {
        uint64_t v;
        if (rage128_io_access(&s->rage128, false, (uint16_t)port, size, &v))
            return v;
    }
    if (s->video == GENERIC_VIDEO_STD && port >= 0x3B0 && port + size <= 0x3E0) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++)
            v |= (uint64_t)vga_ibm_io_read(&s->vga, (uint16_t)(port + i)) << (i * 8);
        return v;
    }
    if (port >= 0xCFC && port + size <= 0xD00) {
        uint32_t a = s->pci_cfg_addr;
        if (!(a & 0x80000000u)) return size_mask(size);
        unsigned bus = (a >> 16) & 0xff, dev = (a >> 11) & 0x1f;
        unsigned fun = (a >> 8) & 7, reg = (a & 0xfc) + port - 0xCFC;
        if (bus == 0 && dev == 4 && fun == 0 && reg + size <= sizeof(s->ide_cfg)) {
            uint64_t v = 0; memcpy(&v, s->ide_cfg + reg, size); return v;
        }
        return size_mask(size);
    }
    uint64_t ide_v = 0;
    if (generic_ide_io(s, false, (unsigned)port, size, &ide_v))
        return ide_v;
    if (s->serial_enabled && port >= GENERIC_COM1_PORT && port < GENERIC_COM1_PORT + 8) {
        ins8250_tick(&s->uart, 1);
        return ins8250_read(&s->uart, port - GENERIC_COM1_PORT);
    }
    if (port == 0x1F7 || port == 0x3F6 || port == 0x177 || port == 0x376) return 0;
    return size_mask(size);
}

static void legacy_io_write(Ia64GenericState *s, unsigned port, uint64_t val, unsigned size) {
    static unsigned debug_writes;
    if (getenv("GENERIC_DEBUG") && debug_writes++ < 128)
        fprintf(stderr, "generic: io write port=%04X size=%u val=%08" PRIX64 "\n",
                port, size, val);
    if (getenv("IDE_DEBUG") &&
        ((port >= 0x1F0 && port <= 0x1F7) || port == 0x3F6 ||
         (port >= 0x170 && port <= 0x177) || port == 0x376)) {
        static unsigned n;
        if (n++ < 300)
            fprintf(stderr, "IDE: write port=%04X size=%u val=%" PRIX64 " ip=%016" PRIX64 " ninsts=%" PRIu64 "\n",
                    port, size, val, s->cpu->ip, s->cpu->ninsts);
    }
    if (port == 0xCF8 && size == 4) { s->pci_cfg_addr = (uint32_t)val; return; }
    if (port >= 0x2000 && port + size <= 0x2000 + GENERIC_ACPI_PM_SIZE) {
        generic_acpi_pm_write(s, port - 0x2000, val, size);
        return;
    }
    if (generic_battery_io(s, true, port, size, &val))
        return;

    if (port == 0x60 || port == 0x64) {
        if (port == 0x60) i8042_write_data(&s->kbc, (uint8_t)val);
        else              i8042_write_command(&s->kbc, (uint8_t)val);
        generic_kbc_update(s);
        return;
    }
    if (s->lsi_enabled && lsi53c895a_io_access(&s->lsi, true, (uint16_t)port, size, &val))
        return;
    if (s->nic_enabled && e100_io_access(&s->nic, true, (uint16_t)port, size, &val))
        return;
    if (pci_audio_io_access(&s->audio, true, (uint16_t)port, size, &val))
        return;
    if (s->qemu_firmware && s->video != GENERIC_VIDEO_NONE &&
        generic_vbe_io(&s->vbe, true, (uint16_t)port, size, &val))
        return;
    if (s->video == GENERIC_VIDEO_RAGE128 &&
        rage128_io_access(&s->rage128, true, (uint16_t)port, size, &val))
        return;
    if (s->video == GENERIC_VIDEO_STD && port >= 0x3B0 && port + size <= 0x3E0) {
        for (unsigned i = 0; i < size; i++)
            vga_ibm_io_write(&s->vga, (uint16_t)(port + i),
                             (uint8_t)(val >> (i * 8)));
        return;
    }
    if (port >= 0xCFC && port + size <= 0xD00) {
        uint32_t a = s->pci_cfg_addr;
        unsigned bus = (a >> 16) & 0xff, dev = (a >> 11) & 0x1f;
        unsigned fun = (a >> 8) & 7, reg = (a & 0xfc) + port - 0xCFC;
        if ((a & 0x80000000u) && bus == 0 && dev == 4 && fun == 0 &&
            reg + size <= sizeof(s->ide_cfg))
            for (unsigned i = 0; i < size; i++)
                if (reg + i >= 4 && !((reg + i) >= 8 && (reg + i) < 16))
                    s->ide_cfg[reg + i] = (uint8_t)(val >> (i * 8));
        return;
    }
    uint64_t ide_v = val;
    if (generic_ide_io(s, true, (unsigned)port, size, &ide_v))
        return;
    if (s->serial_enabled && port >= GENERIC_COM1_PORT && port < GENERIC_COM1_PORT + 8) {
        ins8250_tick(&s->uart, 1);
        ins8250_write(&s->uart, port - GENERIC_COM1_PORT, (uint8_t)val);
        return;
    }
}

/* -serial stdio: put the host terminal (if any) into raw, byte-at-a-time
 * mode so a reader riding on COM1 sees a clean pipe with no line
 * buffering/echo/signal-generation in the way. Piped stdin (the common
 * case for scripted use) isn't a tty, so this is a no-op there - already
 * exactly the raw stream we want.
 *
 * NOTE: stdout is shared with vga_mirror_to_stdout()'s guest-text echo,
 * so this backend is for casual human reading only - a real KD session
 * needs the tcp backend below, which owns a stream nothing else writes
 * to. */
static bool generic_serial_open_stdio(Ia64GenericState *s) {
#ifndef _WIN32
    if (isatty(STDIN_FILENO)) {
        struct termios raw;
        if (tcgetattr(STDIN_FILENO, &s->uart_saved_term) == 0) {
            raw = s->uart_saved_term;
            raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | ISIG);
            raw.c_iflag &= (tcflag_t)~(IXON | ICRNL);
            raw.c_cc[VMIN] = 0;
            raw.c_cc[VTIME] = 0;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
                s->uart_term_raw = true;
        }
    }
    int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags >= 0)
        fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
#else
    (void)s;                       /* the console is left as it is */
#endif
    return true;
}

/* -serial tcp:HOST:PORT: a dedicated listening socket, always in "server"
 * mode, accepting one client at a time and going back to listening if it
 * disconnects (a long KD session is worth surviving a WinDbg restart).
 * Nothing but COM1 TX ever touches this fd - unlike stdio, it's a clean
 * wire a real debugger protocol can ride on. */
static bool generic_serial_open_tcp(Ia64GenericState *s, const char *host, int port) {
    char err[128];
    gemu_sock_t fd = gemu_tcp_listen(host, port, 1, err, sizeof err);
    if (fd == GEMU_BAD_SOCK) {
        fprintf(stderr, "generic: -serial tcp: %s\n", err);
        return false;
    }
    gemu_sock_nonblock(fd, true);
    s->serial_listen_fd = fd;
    s->serial_client_fd = GEMU_BAD_SOCK;
    fprintf(stderr, "generic: -serial tcp listening on %s:%d\n", host, port);
    return true;
}

/* Parses "stdio" or "tcp:HOST:PORT" and brings the corresponding backend
 * up. Returns false (with a message already printed) on a bad spec. */
static bool generic_serial_configure(Ia64GenericState *s, const char *spec) {
    s->uart.lcr = 0x03;   /* 8N1, matches real BIOS/HAL COM1 defaults */
    if (strcmp(spec, "stdio") == 0) {
        s->serial_backend = GENERIC_SERIAL_STDIO;
        s->serial_enabled = generic_serial_open_stdio(s);
        return s->serial_enabled;
    }
    if (strncmp(spec, "tcp:", 4) == 0) {
        char target[128];
        snprintf(target, sizeof(target), "%s", spec + 4);
        char *colon = strrchr(target, ':');
        if (!colon || colon == target || colon[1] == '\0') {
            fprintf(stderr, "generic: -serial: expected tcp:HOST:PORT\n");
            return false;
        }
        *colon++ = '\0';
        char *end = NULL;
        long port = strtol(colon, &end, 10);
        if (port <= 0 || port > 65535 || (end && *end != '\0')) {
            fprintf(stderr, "generic: -serial: invalid port '%s'\n", colon);
            return false;
        }
        s->serial_backend = GENERIC_SERIAL_TCP;
        s->serial_enabled = generic_serial_open_tcp(s, target, (int)port);
        return s->serial_enabled;
    }
    fprintf(stderr, "generic: -serial: unknown backend '%s' (use stdio or tcp:HOST:PORT)\n", spec);
    return false;
}

static void generic_serial_disable(Ia64GenericState *s) {
    if (s->serial_backend == GENERIC_SERIAL_STDIO) {
#ifndef _WIN32
        if (s->uart_term_raw)
            tcsetattr(STDIN_FILENO, TCSANOW, &s->uart_saved_term);
#endif
    } else if (s->serial_backend == GENERIC_SERIAL_TCP) {
        if (s->serial_client_fd != GEMU_BAD_SOCK)
            gemu_sock_close(s->serial_client_fd);
        if (s->serial_listen_fd != GEMU_BAD_SOCK)
            gemu_sock_close(s->serial_listen_fd);
#ifdef _WIN32
        WSACleanup();
#endif
    }
}

/* Pumps whatever the transport has waiting into the COM1 RX ring,
 * dropping bytes if the guest hasn't drained the buffer (same "drop if
 * full" policy as the keyboard FIFO - a debugger transport that overruns
 * a 256-byte ring without the guest polling has bigger problems). */
static void generic_serial_poll(Ia64GenericState *s) {
    if (!s->serial_enabled)
        return;
    ins8250_tick(&s->uart, 1);
    /* While in loopback self-test, RX must reflect only looped-back TX
     * bytes - draining the real transport here too would corrupt the test
     * with whatever the debugger/host happens to send during it. */
    if (s->uart.mcr & 0x10)
        return;
    uint8_t buf[64];
    if (s->serial_backend == GENERIC_SERIAL_STDIO) {
#ifndef _WIN32
        ssize_t n;
        while ((n = read(STDIN_FILENO, buf, sizeof(buf))) > 0) {
            for (ssize_t i = 0; i < n; i++) {
                uint8_t next = (uint8_t)(s->uart_rx_tail + 1);
                if (next != s->uart_rx_head)
                    s->uart_rx[s->uart_rx_tail++] = buf[i];
            }
        }
#endif
        return;
    }
    if (s->serial_backend == GENERIC_SERIAL_TCP) {
        if (s->serial_client_fd == GEMU_BAD_SOCK) {
            gemu_sock_t c = accept(s->serial_listen_fd, NULL, NULL);
            if (c != GEMU_BAD_SOCK) {
                gemu_sock_nonblock(c, true);
                int one = 1;
                setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
                s->serial_client_fd = c;
                fprintf(stderr, "generic: -serial tcp: client connected\n");
            }
        }
        if (s->serial_client_fd != GEMU_BAD_SOCK) {
            for (;;) {
                int n = recv(s->serial_client_fd, (char *)buf, sizeof(buf), 0);
                if (n > 0) {
                    for (int i = 0; i < n; i++) {
                        uint8_t next = (uint8_t)(s->uart_rx_tail + 1);
                        if (next != s->uart_rx_head)
                            s->uart_rx[s->uart_rx_tail++] = buf[i];
                    }
                    continue;
                }
                if (n == 0) {
                    fprintf(stderr, "generic: -serial tcp: client disconnected\n");
                    gemu_sock_close(s->serial_client_fd);
                    s->serial_client_fd = GEMU_BAD_SOCK;
                }
                break;
            }
        }
    }
}

/* COM1 TX: the only thing ever allowed to write to the tcp backend's
 * client socket, and (see generic_serial_open_stdio()'s comment) one of
 * two things that write to stdout under the stdio backend. */
static void generic_serial_tx(Ia64GenericState *s, uint8_t byte) {
    if (s->serial_backend == GENERIC_SERIAL_STDIO) {
        fputc((int)byte, stdout);
        fflush(stdout);
    } else if (s->serial_backend == GENERIC_SERIAL_TCP) {
        if (s->serial_client_fd == GEMU_BAD_SOCK)
            return;
        if (send(s->serial_client_fd, (const char *)&byte, 1, MSG_NOSIGNAL) <= 0) {
            gemu_sock_close(s->serial_client_fd);
            s->serial_client_fd = GEMU_BAD_SOCK;
        }
    }
}

/* ── Drives ────────────────────────────────────────────────────────────────
 *
 * if=ide (the default interface, so -hda/-cdrom and -drive without if=):
 * the CMD646's channels, QEMU PC numbering - ide0-hd0 (index 0, -hda) and
 * ide0-hd1 on the primary, ide1-cd0 (index 2, -cdrom) and ide1-hd1 on the
 * secondary.  if=scsi: the LSI53C895A.  Anything else stays unclaimed and
 * is rejected by gemu_drive_check_unclaimed(). */

static const char *const generic_ide_pos[4] = {
    "primary master", "primary slave", "secondary master", "secondary slave",
};

static bool generic_claim_drives(Ia64GenericState *s) {
    for (unsigned i = 0; i < 4; i++) {
        s->ide_drive[i] = gemu_drive_get(GEMU_DRIVE_IF_IDE, (int)(i / 2), (int)(i % 2));
        if (s->ide_drive[i]) s->ide_present = true;
    }
    /* if=scsi: the LSI53C895A's bus, unit = SCSI ID (7 is the adapter). */
    for (unsigned id = 0; id < LSI_MAX_TARGETS - 1; id++) {
        s->scsi_drive[id] = gemu_drive_get(GEMU_DRIVE_IF_SCSI, 0, (int)id);
        if (s->scsi_drive[id]) s->lsi_enabled = true;
    }
    return true;
}

/* ── -boot ──────────────────────────────────────────────────────────────────
 * The firmware boots its NVRAM's BootNext, then BootOrder, then the CD-ROM
 * (or, with none, the disk) as removable media; it has no boot-device
 * setting of its own.  So -boot chooses what it can see: for 'c' the SCSI
 * CD-ROMs are hidden from it, for 'd' the SCSI disks, until the CPU first
 * runs in virtual mode (the OS has taken over: Windows then finds every
 * drive).  When the firmware gives up ("System halted."), the machine
 * resets to the next letter, and - unless strict=on - last to all drives
 * as without -boot; with reboot-timeout it starts over after that long. */

static bool generic_boot_onoff(const char *key, const char *val, bool *out) {
    if (!strcmp(val, "on")) *out = true;
    else if (!strcmp(val, "off")) *out = false;
    else {
        fprintf(stderr, "gemu: -boot: %s must be on or off, not '%s'\n", key, val);
        return false;
    }
    return true;
}

static bool generic_boot_parse(Ia64GenericState *s, const char *spec) {
    s->boot_reboot_ms = -1;
    s->boot_splash_ms = -1;
    if (!spec) return true;
    s->boot_given = true;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", spec);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        if (eq) *eq = '\0';
        const char *key = eq ? tok : "order", *val = eq ? eq + 1 : tok;
        if (!strcmp(key, "order") || !strcmp(key, "once")) {
            size_t n = strlen(val);
            if (!n || n > 16 || strspn(val, "abcdefghijklmnop") != n) {
                fprintf(stderr, "gemu: -boot: invalid boot device list '%s' (drive letters: "
                        "c the first hard disk, d the first CD-ROM)\n", val);
                return false;
            }
            snprintf(!strcmp(key, "once") ? s->boot_once : s->boot_order, 17, "%s", val);
        } else if (!strcmp(key, "menu")) {
            if (!generic_boot_onoff(key, val, &s->boot_menu)) return false;
            s->boot_menu_given = true;
        } else if (!strcmp(key, "strict")) {
            if (!generic_boot_onoff(key, val, &s->boot_strict)) return false;
        } else if (!strcmp(key, "reboot-timeout")) {
            char *end;
            long ms = strtol(val, &end, 10);
            if (*end || end == val || ms < -1 || ms > 65535) {
                fprintf(stderr, "gemu: -boot: reboot-timeout is -1 (never) to 65535 ms, not '%s'\n", val);
                return false;
            }
            s->boot_reboot_ms = ms;
        } else if (!strcmp(key, "splash-time")) {
            /* GEMU EFI's countdown; QEMU's firmware has none */
            char *end;
            long ms = strtol(val, &end, 10);
            if (*end || end == val || ms < 0 || ms > 65535) {
                fprintf(stderr, "gemu: -boot: splash-time is 0 to 65535 ms, not '%s'\n", val);
                return false;
            }
            s->boot_splash_ms = ms;
        } else if (!strcmp(key, "splash")) {
            /* no boot splash on this machine */
        } else {
            fprintf(stderr, "gemu: -boot: Invalid parameter '%s'\n", key);
            return false;
        }
    }
    return true;
}

/* The drives the firmware sees for the letter tried now (all of them once
 * the OS runs). */
static void generic_boot_apply(Ia64GenericState *s) {
    /* GEMU EFI does -boot itself: every drive stays on its bus */
    char l = !s->efi && s->in_firmware && s->boot_seq[0] ? s->boot_seq[s->boot_pos] : '*';
    for (unsigned i = 0; i < 4; i++) {
        bool cd = generic_ide_is_cd(s, i);
        bool hide = !s->ide_drive[i] || (l == 'c' && cd) || (l == 'd' && !cd);
        s->ide[i / 2].dev[i % 2] = hide ? NULL
                                 : cd ? &s->ide_cd[i].ide : &s->ide_hd[i].ide;
    }
    if (!s->lsi_enabled || s->efi) return;
    for (unsigned id = 0; id < LSI_MAX_TARGETS - 1; id++) {
        if (!s->scsi_drive[id]) continue;
        bool cd = gemu_drive_media(s->scsi_drive[id]) == GEMU_DRIVE_MEDIA_CDROM;
        bool hide = (l == 'c' && cd) || (l == 'd' && !cd);
        s->lsi.targets[id] = hide ? NULL : &s->scsi[id];
    }
}

/* At power-on and every reset: once= for the first boot, then order=. */
static void generic_boot_start(Ia64GenericState *s) {
    s->in_firmware = true;
    if (s->efi) {
        gemu_efi_reset(s->efi);
        generic_boot_apply(s);                  /* the drives onto their buses */
        return;
    }
    s->boot_failed_ns = 0;
    s->menu_pending = false;
    s->text_tail[0] = '\0';
    s->boot_pos = 0;
    s->boot_seq[0] = '\0';
    if (s->boot_given) {
        const char *list = s->boot_once[0] && !s->boot_once_used ? s->boot_once : s->boot_order;
        unsigned n = 0;
        for (const char *p = list; *p && n < 2; p++)
            if ((*p == 'c' || *p == 'd') && !memchr(s->boot_seq, *p, n))
                s->boot_seq[n++] = *p;
        if (!s->boot_strict || !n) s->boot_seq[n++] = '*';
        s->boot_seq[n] = '\0';
    }
    generic_boot_apply(s);
}

/* The firmware's screen text: "System halted." ends a boot that found
 * nothing; the EFI shell prompt is where menu=on presses F2. */
static bool tail_is(const char *tail, const char *end) {
    size_t t = strlen(tail), e = strlen(end);
    return t >= e && !memcmp(tail + t - e, end, e);
}

static void generic_boot_text(Ia64GenericState *s, uint8_t c) {
    size_t n = strlen(s->text_tail);
    if (n == sizeof s->text_tail - 1) {
        memmove(s->text_tail, s->text_tail + 1, n - 1);
        n--;
    }
    s->text_tail[n] = (char)c;
    s->text_tail[n + 1] = '\0';
    if (tail_is(s->text_tail, "System halted.") && !s->boot_failed_ns)
        s->boot_failed_ns = gemu_host_ns() | 1;
    else if (s->boot_menu && tail_is(s->text_tail, "for the EFI shell."))
        s->menu_pending = true;
}

static const char *boot_letter_name(char l) {
    return l == 'c' ? "the hard disk" : l == 'd' ? "the CD-ROM" : "any drive";
}

static void generic_machine_reset(Ia64GenericState *s);

/* Each frame: the OS taking over, menu=on's key, a boot that failed. */
static void generic_boot_poll(Ia64GenericState *s) {
    if (s->in_firmware && ((s->cpu->psr >> 36) & 1)) {
        s->in_firmware = false;
        /* Windows' x86 BIOS emulator takes its copy of the interrupt table
         * later; the firmware clears the start of memory as it begins. */
        if (s->qemu_firmware && s->video != GENERIC_VIDEO_NONE)
            generic_vbe_install_vector(s->ram);
        if (s->boot_once[0]) s->boot_once_used = true;
        generic_boot_apply(s);
    }
    if (s->menu_pending) {
        s->menu_pending = false;
        ps2_keyboard_key(&s->kbd, 0xffbf, true);         /* F2 */
        ps2_keyboard_key(&s->kbd, 0xffbf, false);
    }
    if (!s->boot_failed_ns || !s->boot_given) return;
    char now = s->boot_seq[s->boot_pos], next = s->boot_seq[s->boot_pos + 1];
    if (next) {
        fprintf(stderr, "gemu: -boot: no boot from %s; trying %s\n",
                boot_letter_name(now), boot_letter_name(next));
        unsigned pos = s->boot_pos + 1;
        generic_machine_reset(s);
        s->boot_pos = pos;
        generic_boot_apply(s);
    } else if (s->boot_reboot_ms >= 0 &&
               gemu_host_ns() - s->boot_failed_ns >= (uint64_t)s->boot_reboot_ms * 1000000u) {
        fprintf(stderr, "gemu: -boot: nothing to boot; rebooting (reboot-timeout)\n");
        generic_machine_reset(s);
    }
}

/* ── LSI53C895A ────────────────────────────────────────────────────────────
 * INTA# of slot 4 is GSI 16 in the firmware's _PRT, level triggered; the
 * I/O SAPIC model delivers edges, so a rising edge raises it. */
static inline bool generic_in_vga_hole(uint64_t addr, unsigned size);

static void generic_lsi_irq(void *opaque, bool level) {
    if (level)
        generic_raise_irq(opaque, GENERIC_LSI_GSI);
}

static bool generic_lsi_dma_read(void *opaque, uint64_t addr, void *buf, uint32_t len) {
    Ia64GenericState *s = opaque;
    uint8_t *p = buf;
    if (addr + len <= s->ram_size && !generic_in_vga_hole(addr, len)) {
        memcpy(p, s->ram + addr, len);
        return true;
    }
    for (uint32_t i = 0; i < len; i++)
        p[i] = (uint8_t)ia64_bus_read(s->cpu, addr + i, 1);
    return true;
}

/* Through the CPU's bus write, which retires decoded code the data replaces
 * (drivers loaded from disk). */
static bool generic_lsi_dma_write(void *opaque, uint64_t addr, const void *buf, uint32_t len) {
    Ia64GenericState *s = opaque;
    const uint8_t *p = buf;
    while (len) {
        unsigned n = (len >= 8 && !(addr & 7)) ? 8 : 1;
        uint64_t v = 0;
        memcpy(&v, p, n);
        ia64_bus_write(s->cpu, addr, v, n);
        p += n; addr += n; len -= n;
    }
    return true;
}

static void generic_lsi_setup(Ia64GenericState *s) {
    LsiWiring w = {
        .irq = generic_lsi_irq, .dma_read = generic_lsi_dma_read,
        .dma_write = generic_lsi_dma_write, .opaque = s,
    };
    lsi53c895a_init(&s->lsi, &w);
    s->lsi.debug = getenv("LSI_DEBUG") != NULL;
    for (unsigned id = 0; id < LSI_MAX_TARGETS; id++) {
        if (!s->scsi_drive[id]) continue;
        scsi_target_init(&s->scsi[id], s->scsi_drive[id],
                         gemu_drive_media(s->scsi_drive[id]) == GEMU_DRIVE_MEDIA_CDROM,
                         (uint8_t)id);
        s->scsi[id].debug = s->lsi.debug;
        s->lsi.targets[id] = &s->scsi[id];
    }
    /* Assigned as QEMU's ia64-vpc does: the firmware reads BAR1 and expects
     * it at its fixed address. */
    lsi53c895a_assign(&s->lsi, GENERIC_LSI_IO_BASE, GENERIC_LSI_MMIO_BASE,
                      GENERIC_LSI_RAM_BASE, GENERIC_LSI_GSI);
}

/* ── 82559 LAN and PCI sound card ──────────────────────────────────────────
 * Both are the i2000's models (hardware/device/network/e100.c,
 * hardware/device/audio/pci_audio.c), clocked by the time base, bus masters
 * through the LSI's DMA path. */
static uint64_t generic_dev_clock(void *opaque) {
    Ia64GenericState *s = opaque;
    return s->cpu ? ia64_get_time_base(s->cpu) : 0;
}
static bool generic_dev_dma_read(void *opaque, uint64_t addr, void *buf, unsigned len) {
    return generic_lsi_dma_read(opaque, addr, buf, len);
}
static bool generic_dev_dma_write(void *opaque, uint64_t addr, const void *buf, unsigned len) {
    return generic_lsi_dma_write(opaque, addr, buf, len);
}

static void generic_nic_irq(void *opaque, bool level) {
    if (level)
        generic_raise_irq(opaque, GENERIC_NIC_GSI);
}
static bool generic_nic_tx(void *opaque, const uint8_t *frame, size_t len) {
    Ia64GenericState *s = opaque;
    return s->net ? gemu_nic_send(s->net, frame, len) : true;
}
static size_t generic_nic_rx(void *opaque, uint8_t *frame, size_t cap) {
    Ia64GenericState *s = opaque;
    return s->net ? gemu_nic_recv(s->net, frame, cap) : 0;
}
/* Monitor "set_link": plug or unplug the cable. */
static void generic_nic_link(void *opaque, bool up) {
    Ia64GenericState *s = opaque;
    if (s->nic_enabled)
        e100_set_link(&s->nic, up);
}

static void generic_audio_irq(void *opaque, bool level) {
    if (level)
        generic_raise_irq(opaque, GENERIC_AUDIO_GSI);
}
static bool generic_audio_read(void *opaque, uint64_t addr, void *buf, unsigned len) {
    Ia64GenericState *s = opaque;
    return addr <= s->ram_size && len <= s->ram_size - addr &&
           generic_dev_dma_read(s, addr, buf, len);
}
static bool generic_audio_write(void *opaque, uint64_t addr, const void *buf, unsigned len) {
    Ia64GenericState *s = opaque;
    return addr <= s->ram_size && len <= s->ram_size - addr &&
           generic_dev_dma_write(s, addr, buf, len);
}
static void generic_audio_output(void *opaque, const float *samples, size_t frames) {
    Ia64GenericState *s = opaque;
    gemu_audio_queue(s->audio_out, samples, frames * 2);
}

/* BARs, interrupt line and decode as firmware would set them (see generic.h:
 * this firmware leaves devices it has no driver for unprogrammed). */
static void generic_nic_assign(Ia64GenericState *s) {
    if (!s->nic_enabled) return;
    e100_cfg_write(&s->nic, 0x10, 4, GENERIC_NIC_MMIO_BASE);
    e100_cfg_write(&s->nic, 0x14, 4, GENERIC_NIC_IO_BASE);
    e100_cfg_write(&s->nic, 0x18, 4, GENERIC_NIC_FLASH_BASE);
    e100_cfg_write(&s->nic, 0x3C, 1, GENERIC_NIC_GSI);
    e100_cfg_write(&s->nic, 0x04, 2, 0x0007);         /* I/O, memory, bus master */
}
static void generic_audio_assign(Ia64GenericState *s) {
    if (s->audio.model == PCI_AUDIO_NONE) return;
    bool cs = s->audio.model == PCI_AUDIO_CS4281;
    pci_audio_cfg_write(&s->audio, 0x10, 4, cs ? GENERIC_AUDIO_MMIO_BASE : GENERIC_AUDIO_MIXER_IO);
    pci_audio_cfg_write(&s->audio, 0x14, 4, cs ? GENERIC_AUDIO_FIFO_BASE : GENERIC_AUDIO_BM_IO);
    pci_audio_cfg_write(&s->audio, 0x3C, 1, GENERIC_AUDIO_GSI);
    pci_audio_cfg_write(&s->audio, 0x04, 1, 0x07);
}


/* ── -vga rage128 ───────────────────────────────────────────────────────────
 * The Rage 128 (vga/multi/rage128.c, the i2000's card) in slot 5, its BARs
 * where ia64-vpc puts its ATI (generic.h), its VRAM vbe_vram.  No ATI video
 * BIOS runs: GEMU EFI and the INT 10h stub (generic_vbe.c) set its modes
 * through the DISPI registers, which program its CRTC here, as
 * qemu-system-ia64's ATI keeps Bochs' registers; the stub's ROM carries the
 * ATI tables its drivers read. */
static void generic_rage_irq(void *opaque, bool level) {
    if (level)
        generic_raise_irq(opaque, GENERIC_VIDEO_GSI);
}

static void generic_rage_assign(Ia64GenericState *s) {
    rage128_cfg_write(&s->rage128, 0x10, 4, (uint32_t)GENERIC_QEMU_VGA_FB_BASE);
    rage128_cfg_write(&s->rage128, 0x14, 4, GENERIC_RAGE128_IO_BASE);
    rage128_cfg_write(&s->rage128, 0x18, 4, (uint32_t)GENERIC_QEMU_VGA_MMIO_BASE);
    rage128_cfg_write(&s->rage128, 0x3C, 1, GENERIC_VIDEO_GSI);
    rage128_cfg_write(&s->rage128, 0x04, 2, 0x0007);  /* I/O, memory, bus master */
}

/* A card register, through its register BAR as the machine placed it. */
static uint32_t rage_reg(Ia64GenericState *s, uint32_t off) {
    uint64_t v = 0;
    rage128_mem_access(&s->rage128, false, GENERIC_QEMU_VGA_MMIO_BASE + off, 4, &v);
    return (uint32_t)v;
}
static void rage_reg_set(Ia64GenericState *s, uint32_t off, uint32_t v) {
    uint64_t x = v;
    rage128_mem_access(&s->rage128, true, GENERIC_QEMU_VGA_MMIO_BASE + off, 4, &x);
}

enum {
    R128_CRTC_GEN_CNTL = 0x050, R128_CRTC_EXT_CNTL = 0x054, R128_PALETTE_INDEX = 0x0B0,
    R128_PALETTE_DATA = 0x0B4, R128_CRTC_H_TOTAL_DISP = 0x200, R128_CRTC_V_TOTAL_DISP = 0x208,
    R128_CRTC_OFFSET = 0x224, R128_CRTC_PITCH = 0x22C,
};

/* The DISPI mode onto the CRTC: on, the extended display at that size,
 * depth, pitch and start; off, the VGA core's picture again. */
static void generic_rage_mode(void *opaque) {
    Ia64GenericState *s = opaque;
    const uint16_t *d = s->vbe.dispi;
    static const uint8_t pix[33] = { [8] = 2, [15] = 3, [16] = 4, [24] = 5, [32] = 6 };
    unsigned bpp = d[GENERIC_DISPI_BPP], pw = bpp <= 32 ? pix[bpp] : 0;
    uint32_t gen = rage_reg(s, R128_CRTC_GEN_CNTL);
    if (!(d[GENERIC_DISPI_ENABLE] & GENERIC_DISPI_ENABLED) || !pw ||
        !d[GENERIC_DISPI_XRES] || !d[GENERIC_DISPI_YRES]) {
        rage_reg_set(s, R128_CRTC_GEN_CNTL, gen & ~(UINT32_C(1) << 24));
        return;
    }
    unsigned w = d[GENERIC_DISPI_XRES], h = d[GENERIC_DISPI_YRES];
    unsigned bypp = bpp == 15 ? 2 : bpp / 8, vw = d[GENERIC_DISPI_VIRT_WIDTH];
    uint32_t htot = w / 8 + 40, vtot = h + 45;           /* blanking: not shown */
    rage_reg_set(s, R128_CRTC_H_TOTAL_DISP, (uint32_t)(w / 8 - 1) << 16 | htot);
    rage_reg_set(s, R128_CRTC_V_TOTAL_DISP, (uint32_t)(h - 1) << 16 | vtot);
    rage_reg_set(s, R128_CRTC_PITCH, (vw + 7) / 8);
    rage_reg_set(s, R128_CRTC_OFFSET, (uint32_t)d[GENERIC_DISPI_Y_OFFSET] * vw * bypp +
                                      (uint32_t)d[GENERIC_DISPI_X_OFFSET] * bypp);
    rage_reg_set(s, R128_CRTC_EXT_CNTL, rage_reg(s, R128_CRTC_EXT_CNTL) & ~(UINT32_C(1) << 10));
    gen = (gen & ~UINT32_C(0x700)) | (uint32_t)pw << 8 | UINT32_C(3) << 24;
    rage_reg_set(s, R128_CRTC_GEN_CNTL, gen);
}

/* The stub's view of the card's VGA (generic_vbe.h's GenericVgaOps). */
static uint8_t rage_io_read(void *o, uint16_t port) {
    uint64_t v = 0xFF;
    rage128_io_access(&((Ia64GenericState *)o)->rage128, false, port, 1, &v);
    return (uint8_t)v;
}
static void rage_io_write(void *o, uint16_t port, uint8_t val) {
    uint64_t v = val;
    rage128_io_access(&((Ia64GenericState *)o)->rage128, true, port, 1, &v);
}
static uint8_t rage_mem_read(void *o, uint32_t off) {
    uint64_t v = 0xFF;
    rage128_mem_access(&((Ia64GenericState *)o)->rage128, false, 0xA0000 + off, 1, &v);
    return (uint8_t)v;
}
static void rage_mem_write(void *o, uint32_t off, uint8_t val) {
    uint64_t v = val;
    rage128_mem_access(&((Ia64GenericState *)o)->rage128, true, 0xA0000 + off, 1, &v);
}
static bool rage_text_mode(void *o) { return vga_text_mode(&((Ia64GenericState *)o)->rvga); }
static void rage_dac_get(void *o, unsigned i, uint8_t rgb[3]) {
    memcpy(rgb, &((Ia64GenericState *)o)->rvga.dac[(i & 0xFF) * 3], 3);
}
/* The VGA DAC and the extended modes' palette are one on the card. */
static void rage_dac_set(void *o, unsigned i, const uint8_t rgb[3]) {
    Ia64GenericState *s = o;
    i &= 0xFF;
    memcpy(&s->rvga.dac[i * 3], rgb, 3);
    rage_reg_set(s, R128_PALETTE_INDEX, i);
    rage_reg_set(s, R128_PALETTE_DATA, (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2]);
}
static uint8_t rage_attr_get(void *o, unsigned i) {
    return ((Ia64GenericState *)o)->rvga.attr[i & 0x1F];
}

static void generic_rage_setup(Ia64GenericState *s) {
    vga_init(&s->rvga, s->vbe_vram, GENERIC_VBE_VRAM_SIZE);
    Rage128Wiring w = { .clock = generic_dev_clock, .clock_hz = GENERIC_ITC_HZ,
                        .irq = generic_rage_irq, .opaque = s };
    rage128_init(&s->rage128, &s->rvga, &w);
    /* The Rage 128 PF (AGP 4x) that QEMU's ia64-vpc machine has, not the
     * i2000's PCI Rage 128 GL: software for that machine checks the ID. */
    s->rage128.device_id = GENERIC_RAGE128_DEVICE_ID;
    rage128_reset(&s->rage128);
    generic_rage_assign(s);
    GenericVgaOps ops = {
        .opaque = s, .io_read = rage_io_read, .io_write = rage_io_write,
        .mem_read = rage_mem_read, .mem_write = rage_mem_write, .text_mode = rage_text_mode,
        .dac_get = rage_dac_get, .dac_set = rage_dac_set, .attr_get = rage_attr_get,
        .mode_changed = generic_rage_mode,
    };
    GenericVbeCard card = {
        .vendor = RAGE128_VENDOR_ID, .device = s->rage128.device_id,
        .subsys_vendor = (uint16_t)rage128_cfg_read(&s->rage128, 0x2C, 2),
        .subsys_id = (uint16_t)rage128_cfg_read(&s->rage128, 0x2E, 2),
        .product = "Rage 128 PF",
    };
    generic_vbe_init(&s->vbe, &ops, s->vbe_vram, (uint32_t)GENERIC_QEMU_VGA_FB_BASE, &card);
}

/* Its bus master (the CCE's command fetch) reads and writes RAM only. */
static bool generic_rage_dma_read(void *opaque, uint64_t addr, void *buf, unsigned len) {
    Ia64GenericState *s = opaque;
    if (addr >= s->ram_size || len > s->ram_size - addr) return false;
    return generic_dev_dma_read(s, addr, buf, len);
}
static bool generic_rage_dma_write(void *opaque, uint64_t addr, const void *buf, unsigned len) {
    Ia64GenericState *s = opaque;
    if (addr >= s->ram_size || len > s->ram_size - addr) return false;
    return generic_dev_dma_write(s, addr, buf, len);
}

/* The video BIOS ROM at C0000 for the card (none for -vga none). */
static void generic_video_rom(Ia64GenericState *s) {
    if (s->video != GENERIC_VIDEO_NONE)
        generic_vbe_install_rom(&s->vbe, s->ram);
}

static void generic_devices_setup(Ia64GenericState *s, const GenericConfig *cfg) {
    if (cfg->nic) {
        s->nic_enabled = true;
        s->net = cfg->nic;
        E100Config nic_cfg = {0};
        gemu_nic_mac(cfg->nic, nic_cfg.mac);
        E100Wiring w = { .clock = generic_dev_clock, .clock_hz = GENERIC_ITC_HZ,
                         .irq = generic_nic_irq, .dma_read = generic_dev_dma_read,
                         .dma_write = generic_dev_dma_write, .tx = generic_nic_tx,
                         .rx = generic_nic_rx, .opaque = s };
        e100_init(&s->nic, &nic_cfg, &w);
        e100_set_link(&s->nic, gemu_nic_link_up(cfg->nic));
        gemu_nic_set_link_cb(cfg->nic, generic_nic_link, s);
        generic_nic_assign(s);
    }
    PciAudioWiring aw = { .opaque = s, .clock = generic_dev_clock,
                          .clock_hz = GENERIC_ITC_HZ, .read = generic_audio_read,
                          .write = generic_audio_write, .irq = generic_audio_irq,
                          .output = generic_audio_output };
    pci_audio_init(&s->audio, cfg->sound, &aw);
    generic_audio_assign(s);
    if (cfg->sound != PCI_AUDIO_NONE)
        s->audio_out = gemu_audio_open_channels(pci_audio_name(cfg->sound), 48000, 2);
}

/* Regular device work: received frames and timers, audio DMA.  Their INTA#
 * is level triggered but this I/O SAPIC model takes edges, so an interrupt
 * still asserted (raised while masked, or a new event before the driver's
 * acknowledge) is raised again; PCI drivers expect shared lines and ignore
 * an interrupt that isn't theirs. */
static void generic_devices_poll(Ia64GenericState *s) {
    if (s->video == GENERIC_VIDEO_RAGE128) {
        const Rage128Dma dma = { generic_rage_dma_read, generic_rage_dma_write, s };
        rage128_cce_tick(&s->rage128, &dma);
        rage128_tick(&s->rage128);
        if (s->rage128.irq_out)
            generic_raise_irq(s, GENERIC_VIDEO_GSI);
    }
    if (s->nic_enabled) {
        e100_poll(&s->nic);
        if (e100_irq(&s->nic))
            generic_raise_irq(s, GENERIC_NIC_GSI);
    }
    if (s->audio.model != PCI_AUDIO_NONE) {
        pci_audio_poll(&s->audio);
        if (s->audio.irq_level)
            generic_raise_irq(s, GENERIC_AUDIO_GSI);
    }
}

static void generic_devices_reset(Ia64GenericState *s) {
    if (s->nic_enabled) {
        e100_reset(&s->nic);
        generic_nic_assign(s);
    }
    if (s->audio.model != PCI_AUDIO_NONE) {
        pci_audio_reset(&s->audio);
        generic_audio_assign(s);
        gemu_audio_flush(s->audio_out);
    }
}

/* ── Physical address space ─────────────────────────────────────────────── */

/* The legacy VGA memory hole (A0000-BFFFF): the RAM fast paths must leave
 * it to vga_mem_window(), or Windows' text-mode writes (B8000) land in
 * plain RAM and never reach the VGA. */
static inline bool generic_in_vga_hole(uint64_t addr, unsigned size) {
    return addr < 0xC0000 && addr + size > 0xA0000;
}

/* The display card's frame buffer is at GENERIC_QEMU_VGA_FB_BASE, its 16
 * MiB plain memory (vbe_vram): the standard VGA's always is; the Rage 128's
 * while its BAR0 stays where the machine put it, with memory decode on. */
static bool generic_fb_at_home(const Ia64GenericState *s) {
    if (s->video == GENERIC_VIDEO_STD) return true;
    uint64_t fb, fbs, rb, rs;
    return s->video == GENERIC_VIDEO_RAGE128 &&
           rage128_mem_ranges(&s->rage128, &fb, &fbs, &rb, &rs) &&
           fb == GENERIC_QEMU_VGA_FB_BASE;
}

/* The JIT's direct-RAM pages: all of RAM below the MMIO windows except the
 * VGA hole, unless memory watches want every access through bus_write(). */
static uint8_t *generic_direct_page(void *ud, uint64_t pa_page, uint16_t *slow_off) {
    Ia64GenericState *s = ud;
    if (!s->direct_ram_off && s->qemu_firmware && generic_fb_at_home(s) &&
        pa_page >= GENERIC_QEMU_VGA_FB_BASE &&
        pa_page + 0x1000 <= GENERIC_QEMU_VGA_FB_BASE + GENERIC_QEMU_VGA_FB_SIZE) {
        *slow_off = 0xFFFF;             /* the frame buffer: plain memory */
        return s->vbe_vram + (pa_page - GENERIC_QEMU_VGA_FB_BASE);
    }
    if (s->direct_ram_off || pa_page + 0x1000 > s->ram_size ||
        pa_page + 0x1000 > GENERIC_IOSAPIC_BASE ||
        (pa_page >= 0xA0000 && pa_page < 0xC0000))
        return NULL;
    *slow_off = 0xFFFF;
    return s->ram + pa_page;
}

static bool vga_mem_window(Ia64GenericState *s, uint64_t addr, unsigned size,
                           uint32_t *voff) {
    uint32_t base, wsize;
    vga_ibm_aperture(&s->vga, &base, &wsize);
    if (addr < base || addr + size > (uint64_t)base + wsize)
        return false;
    *voff = (uint32_t)(addr - base);
    return true;
}

/* The standard VGA's VESA window at A0000 while a DISPI mode is on. */
static uint8_t *generic_vbe_bank(Ia64GenericState *s, uint64_t addr, unsigned size) {
    if (!s->qemu_firmware || addr < 0xA0000 || addr >= 0xB0000)
        return NULL;
    uint8_t *p = generic_vbe_window(&s->vbe, addr);
    return p && generic_vbe_window(&s->vbe, addr + size - 1) == p + size - 1 ? p : NULL;
}

/* The standard VGA's register BAR, as QEMU lays it out: the VGA ports
 * 3C0h-3DFh at 400h, the DISPI registers at 500h. */
static uint64_t generic_vga_mmio_read(Ia64GenericState *s, uint32_t off, unsigned size) {
    uint64_t v = 0;
    if (off >= 0x400 && off + size <= 0x420) {
        for (unsigned i = 0; i < size; i++)
            v |= (uint64_t)vga_ibm_io_read(&s->vga, (uint16_t)(0x3C0 + off - 0x400 + i)) << (i * 8);
    } else if (off >= 0x500 && off + size <= 0x500 + 2 * (GENERIC_DISPI_VIDEO_MEMORY_64K + 1) &&
               size == 2 && !(off & 1)) {
        v = generic_vbe_dispi_read(&s->vbe, (off - 0x500) / 2);
    }
    return v;
}

static void generic_vga_mmio_write(Ia64GenericState *s, uint32_t off, uint64_t val, unsigned size) {
    if (off >= 0x400 && off + size <= 0x420) {
        for (unsigned i = 0; i < size; i++)
            vga_ibm_io_write(&s->vga, (uint16_t)(0x3C0 + off - 0x400 + i), (uint8_t)(val >> (i * 8)));
    } else if (off >= 0x500 && off + size <= 0x500 + 2 * GENERIC_DISPI_NREGS && size == 2 && !(off & 1)) {
        generic_vbe_dispi_write(&s->vbe, (off - 0x500) / 2, (uint16_t)val);
    }
}

/* The ACPI PM block (the firmware's ports 2000h-200Fh): PM1 status/enable,
 * PM1 control, the PM timer, and the reset register at +0Ch.  The
 * firmware's ResetSystem writes 1 to the reset register (cold/warm reset)
 * or sets SLP_EN in PM1 control (shutdown) and then spins until the
 * hardware acts; so does Windows' own shutdown through the FADT. */
static uint64_t generic_acpi_pm_read(Ia64GenericState *s, uint32_t off) {
    if (off < 4)
        return 0;                               /* PM1 status/enable */
    if (off < 6)
        return s->acpi_pm1_control | 1u;        /* SCI_EN: ACPI mode active */
    if (off >= 8 && off < 12)
        return generic_acpi_pm_ticks(s);
    return 0;
}

static void generic_acpi_pm_write(Ia64GenericState *s, uint32_t off, uint64_t val,
                                  unsigned size) {
    for (unsigned i = 0; i < size; i++, off++) {
        uint8_t b = (uint8_t)(val >> (8 * i));
        if (off == 4 || off == 5) {
            unsigned sh = (off - 4) * 8;
            uint16_t v = (uint16_t)((s->acpi_pm1_control & ~(0xFFu << sh)) | ((unsigned)b << sh));
            if (v & 0x2000u) {                  /* SLP_EN: S5, the only state offered */
                s->poweroff_requested = true;
                ia64_request_exit(s->cpu);
                v &= (uint16_t)~0x2000u;
            }
            s->acpi_pm1_control = v | 1u;
        } else if (off == 0x0C && b == 0x01) {  /* reset register */
            s->reset_requested = true;
            ia64_request_exit(s->cpu);
        }
    }
}

static bool acpi_pm_window(uint64_t addr, unsigned size, uint32_t *off) {
    uint64_t base = GENERIC_ACPI_PM_BASE;
    if (addr >= GENERIC_LEGACY_IO_BASE + 0x2000 &&
        addr + size <= GENERIC_LEGACY_IO_BASE + 0x2000 + GENERIC_ACPI_PM_SIZE)
        base = GENERIC_LEGACY_IO_BASE + 0x2000;
    if (addr < base || addr + size > base + GENERIC_ACPI_PM_SIZE)
        return false;
    *off = (uint32_t)(addr - base);
    return true;
}

/* RAM accesses of the bus's sizes; a memcpy() of a variable size would be a
 * byte loop. */
static inline uint64_t ram_load(const uint8_t *p, unsigned size) {
    switch (size) {
    case 1: return *p;
    case 2: { uint16_t v; memcpy(&v, p, 2); return v; }
    case 4: { uint32_t v; memcpy(&v, p, 4); return v; }
    case 8: { uint64_t v; memcpy(&v, p, 8); return v; }
    default: { uint64_t v = 0; memcpy(&v, p, size); return v; }
    }
}
static inline void ram_store(uint8_t *p, uint64_t v, unsigned size) {
    switch (size) {
    case 1: *p = (uint8_t)v; break;
    case 2: { uint16_t w = (uint16_t)v; memcpy(p, &w, 2); break; }
    case 4: { uint32_t w = (uint32_t)v; memcpy(p, &w, 4); break; }
    case 8: memcpy(p, &v, 8); break;
    default: memcpy(p, &v, size); break;
    }
}

/* The processor interrupt block: an 8-byte store at (id << 12 | eid << 4)
 * interrupts that processor - vector in bits 7:0, delivery mode in 10:8
 * (0 INT, 2 PMI, 4 NMI, 5 INIT, 7 ExtINT).  Linux sends itself one at boot
 * (check_sal_cache_flush) and waits for it; stores for other processors
 * find none here.  Reads are 0. */
static void generic_pib_write(Ia64GenericState *s, uint64_t addr, uint64_t val) {
    uint64_t off = addr - GENERIC_PIB_BASE, lid = s->cpu->cr[IA64_CR_LID];
    if (((off >> 12) & 0xFF) != ((lid >> 24) & 0xFF) ||
        ((off >> 4) & 0xFF) != ((lid >> 16) & 0xFF))
        return;
    unsigned mode = (unsigned)((val >> 8) & 7);
    if (mode == 0) {
        ia64_raise_external(s->cpu, (uint8_t)val);
    } else if (mode == 7) {
        ia64_raise_external(s->cpu, 0);       /* ExtINT: the 8259's, as its line */
    } else if (!s->warned_pib_mode) {
        s->warned_pib_mode = true;
        fprintf(stderr, "generic-ia64: interrupt block delivery mode %u not modelled\n", mode);
    }
}

static uint64_t bus_read(void *ud, uint64_t addr, unsigned size) {
    Ia64GenericState *s = ud;
    uint32_t voff;
    /* Fast path for the hottest case (ordinary RAM), ahead of the ~13
     * MMIO range checks below. Bounded by the lowest MMIO base rather than
     * ram_size alone, since ram_size isn't clamped to GENERIC_RAM_MAX - an
     * oversized -m would otherwise let this shadow a real MMIO range. */
    {
        uint64_t ram_fast_max = s->ram_size < GENERIC_IOSAPIC_BASE
                               ? s->ram_size : GENERIC_IOSAPIC_BASE;
        if (addr + size <= ram_fast_max && !generic_in_vga_hole(addr, size))
            return ram_load(s->ram + addr, size);
    }
    if (addr >= GENERIC_PIB_BASE && addr + size <= GENERIC_PIB_BASE + GENERIC_PIB_SIZE)
        return 0;
    if (s->qemu_firmware && addr >= GENERIC_QEMU_PCI_ECAM_BASE &&
        addr + size <= GENERIC_QEMU_PCI_ECAM_BASE + GENERIC_QEMU_PCI_ECAM_SIZE)
        return qemu_pci_cfg_read(s, addr, size);
    if (s->qemu_firmware && addr >= GENERIC_QEMU_NVRAM_BASE &&
        addr + size <= GENERIC_QEMU_NVRAM_BASE + GENERIC_QEMU_NVRAM_SIZE) {
        uint64_t v = 0;
        memcpy(&v, s->qemu_nvram + (addr - GENERIC_QEMU_NVRAM_BASE), size);
        return v;
    }
    if (s->qemu_firmware && addr >= GENERIC_QEMU_RTC_BASE &&
        addr + size <= GENERIC_QEMU_RTC_BASE + GENERIC_QEMU_RTC_SIZE) {
        /*
         * Match ia64-vpc's firmware RTC: one coherent, aligned 64-bit
         * seconds-since-the-Unix-epoch register at offset zero.  EFI
         * RuntimeServices.GetTime depends on this after the OS loader has
         * taken over; returning open-bus all-ones makes its elapsed-time
         * loops permanent.
         */
        if (addr == GENERIC_QEMU_RTC_BASE && size == sizeof(uint64_t))
            return generic_rtc_seconds(s);
        return 0;
    }
    if (s->video == GENERIC_VIDEO_RAGE128 && addr >= 0x100000 &&
        rage128_mem_claims(&s->rage128, addr)) {
        uint64_t v;
        if (rage128_mem_access(&s->rage128, false, addr, size, &v))
            return v;
    }
    if (s->video == GENERIC_VIDEO_STD && s->qemu_firmware && addr >= GENERIC_QEMU_VGA_FB_BASE &&
        addr + size <= GENERIC_QEMU_VGA_FB_BASE + GENERIC_QEMU_VGA_FB_SIZE)
        return ram_load(s->vbe_vram + (addr - GENERIC_QEMU_VGA_FB_BASE), size);
    if (s->video == GENERIC_VIDEO_STD && s->qemu_firmware && addr >= GENERIC_QEMU_VGA_MMIO_BASE &&
        addr + size <= GENERIC_QEMU_VGA_MMIO_BASE + GENERIC_QEMU_VGA_MMIO_SIZE)
        return generic_vga_mmio_read(s, (uint32_t)(addr - GENERIC_QEMU_VGA_MMIO_BASE), size);
    if (s->lsi_enabled) {
        uint64_t v;
        if (lsi53c895a_mem_access(&s->lsi, false, addr, size, &v))
            return v;
    }
    {
        uint64_t v;
        if (s->nic_enabled && e100_mem_access(&s->nic, false, addr, size, &v))
            return v;
        if (pci_audio_mem_access(&s->audio, false, addr, size, &v))
            return v;
    }
    if (s->qemu_firmware && addr >= GENERIC_QEMU_UART_BASE &&
        addr + size <= GENERIC_QEMU_UART_BASE + GENERIC_QEMU_UART_SIZE)
        return legacy_io_read(s, (unsigned)(GENERIC_COM1_PORT + (addr - GENERIC_QEMU_UART_BASE)), size);
    if (addr >= GENERIC_LEGACY_IO_BASE &&
        addr + size <= GENERIC_LEGACY_IO_BASE + GENERIC_LEGACY_IO_SPARSE_SIZE)
        return legacy_io_read(s, (unsigned)sparse_io_decode(addr - GENERIC_LEGACY_IO_BASE), size);
    if (acpi_pm_window(addr, size, &voff))
        return generic_acpi_pm_read(s, voff);
    if (addr >= GENERIC_IOSAPIC_BASE &&
        addr + size <= GENERIC_IOSAPIC_BASE + GENERIC_IOSAPIC_SIZE) {
        uint32_t off = (uint32_t)(addr - GENERIC_IOSAPIC_BASE);
        if (off < 4)
            return s->iosapic_select;
        if (off >= 0x10 && off < 0x18) {
            uint32_t reg = s->iosapic_select & 0xFFu;
            if (reg == 0)
                return 0;                    /* ID 0 */
            if (reg == 1)
                return 0x00170011u;          /* v1.1, entries 0..23 */
            if (reg >= 0x10 && reg < 0x40)
                return s->iosapic_redir[reg - 0x10];
            return 0;
        }
        return 0;
    }
    uint8_t *bank = s->video != GENERIC_VIDEO_NONE ? generic_vbe_bank(s, addr, size) : NULL;
    if (bank)
        return ram_load(bank, size);
    if (s->video == GENERIC_VIDEO_RAGE128 && generic_in_vga_hole(addr, size)) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++) {
            uint64_t b = 0xFF;
            rage128_mem_access(&s->rage128, false, addr + i, 1, &b);
            v |= (b & 0xFF) << (i * 8);
        }
        return v;
    }
    if (s->video == GENERIC_VIDEO_STD && vga_mem_window(s, addr, size, &voff)) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++)
            v |= (uint64_t)vga_ibm_mem_read(&s->vga, voff + i) << (i * 8);
        return v;
    }
    if (s->video != GENERIC_VIDEO_NONE && addr >= GENERIC_VGA_IO_BASE &&
        addr + size <= GENERIC_VGA_IO_BASE + GENERIC_VGA_IO_SIZE) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++) {
            uint16_t port = (uint16_t)(0x3B0 + (addr - GENERIC_VGA_IO_BASE) + i);
            uint64_t b = 0xFF;
            if (s->video == GENERIC_VIDEO_RAGE128)
                rage128_io_access(&s->rage128, false, port, 1, &b);
            else
                b = vga_ibm_io_read(&s->vga, port);
            v |= (b & 0xFF) << (i * 8);
        }
        return v;
    }
    if (addr + size <= s->ram_size) {
        uint64_t v = 0;
        memcpy(&v, s->ram + addr, size);
        return v;
    }
    if (addr >= GENERIC_ROM_BASE && addr + size <= GENERIC_ROM_BASE + GENERIC_ROM_SIZE) {
        uint64_t v = 0;
        memcpy(&v, s->rom + (addr - GENERIC_ROM_BASE), size);
        return v;
    }
    return ~0ull;
}

/* Every character the guest ever puts on screen - our own boot manager's
 * text and SETUPLDR.EFI's own ConOut->OutputString calls alike - passes
 * through here, since both ultimately write to the same VGA text plane.
 * Mirroring it to host stdout here (rather than in every assembly
 * routine that prints something) gives a "COM1"-style debug log for
 * free, with no firmware-side bookkeeping and nothing to remember to
 * wire up for future text output paths. */
static void generic_boot_text(Ia64GenericState *s, uint8_t c);

static bool generic_text_mode(Ia64GenericState *s) {
    switch (s->video) {
    case GENERIC_VIDEO_STD:     return vga_ibm_is_text_mode(&s->vga);
    case GENERIC_VIDEO_RAGE128: return vga_text_mode(&s->rvga);
    default:                    return false;
    }
}

static void vga_mirror_to_stdout(Ia64GenericState *s, uint32_t voff, uint8_t val) {
    if (!generic_text_mode(s) || (voff & 1) != 0)
        return;   /* only even offsets are the character plane (odd = attribute) */
    if (s->in_firmware && val >= 0x20 && val < 0x7F)
        generic_boot_text(s, val);
    if (val >= 0x20 && val < 0x7F)
        putchar((int)val);
    else if (val == '\n' || val == '\r')
        putchar('\n');
}

static void bus_write(void *ud, uint64_t addr, uint64_t val, unsigned size) {
    Ia64GenericState *s = ud;
    if (addr <= UINT32_MAX &&
        gemu_monitor_check_write(s->monitor, (uint32_t)addr))
        fprintf(stderr, "generic: write watch hit ip=%016" PRIX64
                " pa=%08" PRIX64 " size=%u value=%016" PRIX64 "\n",
                s->cpu ? s->cpu->ip : 0, addr, size, val);
    uint32_t voff;
    /* See the matching fast path in bus_read(). */
    {
        uint64_t ram_fast_max = s->ram_size < GENERIC_IOSAPIC_BASE
                               ? s->ram_size : GENERIC_IOSAPIC_BASE;
        if (addr + size <= ram_fast_max && !generic_in_vga_hole(addr, size)) {
            ram_store(s->ram + addr, val, size);
            return;
        }
    }
    if (addr >= GENERIC_PIB_BASE && addr + size <= GENERIC_PIB_BASE + GENERIC_PIB_SIZE) {
        if (size == 8) generic_pib_write(s, addr, val);
        return;
    }
    if (s->qemu_firmware && addr >= GENERIC_QEMU_PCI_ECAM_BASE &&
        addr + size <= GENERIC_QEMU_PCI_ECAM_BASE + GENERIC_QEMU_PCI_ECAM_SIZE) {
        qemu_pci_cfg_write(s, addr, val, size);
        return;
    }
    if (s->qemu_firmware && addr >= GENERIC_QEMU_NVRAM_BASE &&
        addr + size <= GENERIC_QEMU_NVRAM_BASE + GENERIC_QEMU_NVRAM_SIZE) {
        /* The commit sentinel saves the store (not itself stored). */
        if (addr == GENERIC_QEMU_NVRAM_BASE + GENERIC_NVRAM_COMMIT_OFFSET && size == 8 &&
            val == GENERIC_NVRAM_COMMIT_MAGIC) {
            generic_nvram_commit(s);
            return;
        }
        memcpy(s->qemu_nvram + (addr - GENERIC_QEMU_NVRAM_BASE), &val, size);
        return;
    }
    if (s->qemu_firmware && addr >= GENERIC_QEMU_RTC_BASE &&
        addr + size <= GENERIC_QEMU_RTC_BASE + GENERIC_QEMU_RTC_SIZE) {
        /* Platform RTC is read-only, as on the reference ia64-vpc. */
        return;
    }
    if (s->video == GENERIC_VIDEO_RAGE128 && addr >= 0x100000 &&
        rage128_mem_claims(&s->rage128, addr) &&
        rage128_mem_access(&s->rage128, true, addr, size, &val))
        return;
    if (s->video == GENERIC_VIDEO_STD && s->qemu_firmware && addr >= GENERIC_QEMU_VGA_FB_BASE &&
        addr + size <= GENERIC_QEMU_VGA_FB_BASE + GENERIC_QEMU_VGA_FB_SIZE) {
        ram_store(s->vbe_vram + (addr - GENERIC_QEMU_VGA_FB_BASE), val, size);
        return;
    }
    if (s->video == GENERIC_VIDEO_STD && s->qemu_firmware && addr >= GENERIC_QEMU_VGA_MMIO_BASE &&
        addr + size <= GENERIC_QEMU_VGA_MMIO_BASE + GENERIC_QEMU_VGA_MMIO_SIZE) {
        generic_vga_mmio_write(s, (uint32_t)(addr - GENERIC_QEMU_VGA_MMIO_BASE), val, size);
        return;
    }
    if (s->lsi_enabled && lsi53c895a_mem_access(&s->lsi, true, addr, size, &val))
        return;
    if (s->nic_enabled && e100_mem_access(&s->nic, true, addr, size, &val))
        return;
    if (pci_audio_mem_access(&s->audio, true, addr, size, &val))
        return;
    if (s->qemu_firmware && addr >= GENERIC_QEMU_UART_BASE &&
        addr + size <= GENERIC_QEMU_UART_BASE + GENERIC_QEMU_UART_SIZE) {
        legacy_io_write(s, (unsigned)(GENERIC_COM1_PORT + (addr - GENERIC_QEMU_UART_BASE)), val, size);
        return;
    }
    if (addr >= GENERIC_LEGACY_IO_BASE &&
        addr + size <= GENERIC_LEGACY_IO_BASE + GENERIC_LEGACY_IO_SPARSE_SIZE) {
        legacy_io_write(s, (unsigned)sparse_io_decode(addr - GENERIC_LEGACY_IO_BASE), val, size);
        return;
    }
    if (acpi_pm_window(addr, size, &voff)) {
        generic_acpi_pm_write(s, voff, val, size);
        return;
    }
    if (addr >= GENERIC_IOSAPIC_BASE &&
        addr + size <= GENERIC_IOSAPIC_BASE + GENERIC_IOSAPIC_SIZE) {
        uint32_t off = (uint32_t)(addr - GENERIC_IOSAPIC_BASE);
        if (off < 4)
            s->iosapic_select = (uint32_t)val;
        else if (off >= 0x10 && off < 0x18) {
            uint32_t reg = s->iosapic_select & 0xFFu;
            if (reg >= 0x10 && reg < 0x40)
                s->iosapic_redir[reg - 0x10] = (uint32_t)val;
            /* A level may already be active when NT unmasks/reprograms its
             * redirection entry.  Real I/O SAPIC hardware presents it
             * immediately; the old edge-only model silently discarded it. */
            if (reg >= 0x10 && reg < 0x40 && !(reg & 1))
                generic_ide_rte_written(s, (reg - 0x10) / 2);
            if (reg == 0x10 + 9 * 2)            /* the SCI */
                generic_sci_update(s);
        }
        return;
    }
    uint8_t *bank = generic_vbe_bank(s, addr, size);
    if (bank) {
        ram_store(bank, val, size);
        return;
    }
    if (s->video == GENERIC_VIDEO_RAGE128 && generic_in_vga_hole(addr, size)) {
        for (unsigned i = 0; i < size; i++) {
            uint64_t b = (uint8_t)(val >> (i * 8));
            rage128_mem_access(&s->rage128, true, addr + i, 1, &b);
            if (addr + i >= 0xB8000)
                vga_mirror_to_stdout(s, (uint32_t)(addr + i - 0xB8000), (uint8_t)b);
        }
        fflush(stdout);
        return;
    }
    if (s->video == GENERIC_VIDEO_STD && vga_mem_window(s, addr, size, &voff)) {
        for (unsigned i = 0; i < size; i++) {
            uint8_t b = (uint8_t)(val >> (i * 8));
            vga_ibm_mem_write(&s->vga, voff + i, b);
            vga_mirror_to_stdout(s, voff + i, b);
        }
        fflush(stdout);
        return;
    }
    if (s->video != GENERIC_VIDEO_NONE && addr >= GENERIC_VGA_IO_BASE &&
        addr + size <= GENERIC_VGA_IO_BASE + GENERIC_VGA_IO_SIZE) {
        for (unsigned i = 0; i < size; i++) {
            uint16_t port = (uint16_t)(0x3B0 + (addr - GENERIC_VGA_IO_BASE) + i);
            uint64_t b = (uint8_t)(val >> (i * 8));
            if (s->video == GENERIC_VIDEO_RAGE128)
                rage128_io_access(&s->rage128, true, port, 1, &b);
            else
                vga_ibm_io_write(&s->vga, port, (uint8_t)b);
        }
        return;
    }
    if (addr + size <= s->ram_size) {
        memcpy(s->ram + addr, &val, size);
        return;
    }
    /* A store to an address that is neither RAM, nor a device, nor ROM goes
     * nowhere and reads back as all-ones.  That is what real open bus does,
     * but silently losing guest writes turns a firmware bug (a memory map
     * that over-reports RAM, say) into a mystery, so say it once. */
    if (addr < GENERIC_ROM_BASE && !s->warned_lost_write) {
        s->warned_lost_write = true;
        fprintf(stderr, "gemu: warning: dropped a %u-byte write to %#" PRIx64
                ", above the top of RAM (%#" PRIx64 "); reads there return "
                "all-ones\n", size, addr, s->ram_size);
    }
    /* ROM: read-only, like real (unprogrammed) flash - writes are dropped. */
}

/* Code and data share the same view - our own firmware, no legacy shadow
 * dance to model (see hardware/ia64/generic.h). */
static uint64_t bus_fetch(void *ud, uint64_t addr, unsigned size) {
    return bus_read(ud, addr, size);
}

static bool bus_fill(void *ud, uint64_t addr, uint8_t val, uint64_t len) {
    Ia64GenericState *s = ud;
    if (addr + len <= s->ram_size) {
        memset(s->ram + addr, val, (size_t)len);
        return true;
    }
    return false;
}

/* The CMD646 as the firmware leaves it: the CMD649 model (the 646's
 * successor, same registers) with the 646's identity - device 0646h,
 * revision 7, as the reference machine's - BARs at the legacy addresses,
 * bus-master block at C000h, I/O decoding on.  CNTRL (51h) has both
 * channels enabled: Windows' cmdide.sys creates no channel otherwise.
 * Both channels are in compatibility mode (prog-if 8Ah, native mode
 * selectable), as a PC BIOS leaves them, on IRQ 14 and 15: with prog-if
 * 8Fh (both native, the reference machine's) Server 2008 R2 drives the
 * primary but never creates the secondary channel - the -cdrom one - and
 * Setup finds no CD drive.  QEMU's firmware uses the legacy ports either
 * way. */
static void generic_cmd646_reset(Ia64GenericState *s) {
    Cmd649 *c = &s->ide_ctl;
    cmd649_init(c, &s->ide[0], &s->ide[1]);
    c->cfg[0x02] = 0x46; c->cfg[0x03] = 0x06;
    c->cfg[0x08] = 0x07;
    c->cfg[0x09] = 0x8A;
    static const uint32_t bars[5] = { 0x1f1, 0x3f5, 0x171, 0x375, 0xc001 };
    memcpy(c->cfg + 0x10, bars, sizeof bars);
    c->cfg[0x04] = 0x01;
    c->cfg[0x3C] = 14;
}

/* The ia64-vpc platform both firmwares run on.  PCI bus 0: CMD646 IDE in
 * slot 0 and standard VGA in slot 5, as wired by the reference ia64-vpc
 * machine. */
static void generic_vpc_setup(Ia64GenericState *s) {
    s->qemu_firmware = true;
    generic_cmd646_reset(s);

    memset(s->qemu_vga_cfg, 0, sizeof(s->qemu_vga_cfg));
    s->qemu_vga_cfg[0x00] = 0x34; s->qemu_vga_cfg[0x01] = 0x12;
    s->qemu_vga_cfg[0x02] = 0x11; s->qemu_vga_cfg[0x03] = 0x11;
    s->qemu_vga_cfg[0x04] = 0x03;
    s->qemu_vga_cfg[0x0b] = 0x03;
    { uint32_t fb = 0xc4000008u, mmio = 0xc8000000u;
      memcpy(s->qemu_vga_cfg + 0x10, &fb, 4);
      memcpy(s->qemu_vga_cfg + 0x18, &mmio, 4); }
    s->qemu_vga_cfg[0x3d] = 1;
}

/* ── GEMU EFI ───────────────────────────────────────────────────────────────
 * The built-in firmware (firmware/ia64-efi), without -bios: what it knows of
 * this machine is the table below.  Its console is the standard VGA in a
 * DISPI mode; its devices are the SCSI targets by ID, then the IDE CD-ROM. */
static uint32_t *generic_efi_screen(void *ud, unsigned w, unsigned h, unsigned *stride) {
    Ia64GenericState *s = ud;
    if (w > GENERIC_VBE_MAX_W || h > GENERIC_VBE_MAX_H) return NULL;
    generic_vbe_dispi_write(&s->vbe, GENERIC_DISPI_ENABLE, 0);
    generic_vbe_dispi_write(&s->vbe, GENERIC_DISPI_XRES, (uint16_t)w);
    generic_vbe_dispi_write(&s->vbe, GENERIC_DISPI_YRES, (uint16_t)h);
    generic_vbe_dispi_write(&s->vbe, GENERIC_DISPI_BPP, 32);
    generic_vbe_dispi_write(&s->vbe, GENERIC_DISPI_ENABLE,
                            GENERIC_DISPI_ENABLED | GENERIC_DISPI_LFB);
    *stride = generic_vbe_dispi_read(&s->vbe, GENERIC_DISPI_VIRT_WIDTH);
    return (uint32_t *)s->vbe_vram;
}

static bool generic_cpu_runs(const Ia64GenericState *s);
static bool generic_host_time(const Ia64GenericState *s);

/* GEMU EFI's clock.  Under GEMU_CPI or a benchmark window the time base
 * follows the instruction count, and so does the firmware's time while the
 * processor runs - a loader's Stall() and timer events then take the same
 * instructions every run; at the menu (no processor) it is host time. */
static uint64_t generic_efi_clock(void *ud) {
    Ia64GenericState *s = ud;
    uint64_t now = gemu_host_ns();
    if (generic_host_time(s))
        return now;
    uint64_t tb = ia64_get_time_base(s->cpu);
    if (!s->efi_clk_ns)
        s->efi_clk_ns = now;
    else if (generic_cpu_runs(s))
        s->efi_clk_ns += (tb - s->efi_clk_tb) * (UINT64_C(1000000000) / GENERIC_ITC_HZ);
    else
        s->efi_clk_ns += now - s->efi_clk_host;
    s->efi_clk_tb = tb;
    s->efi_clk_host = now;
    return s->efi_clk_ns;
}

static uint64_t generic_efi_time(void *ud) {
    return generic_rtc_seconds(ud);
}

/* Device i: a SCSI target (*id its SCSI ID), then the IDE devices (*id
 * LSI_MAX_TARGETS + their index). */
static GemuDrive *generic_efi_drive(Ia64GenericState *s, unsigned i, unsigned *id) {
    for (unsigned t = 0; t < LSI_MAX_TARGETS - 1; t++)
        if (s->scsi_drive[t] && !i--) {
            *id = t;
            return s->scsi_drive[t];
        }
    for (unsigned t = 0; t < 4; t++)
        if (s->ide_drive[t] && !i--) {
            *id = LSI_MAX_TARGETS + t;
            return s->ide_drive[t];
        }
    return NULL;
}

static unsigned generic_efi_device_count(void *ud) {
    Ia64GenericState *s = ud;
    unsigned n = 0;
    for (unsigned i = 0; i < 4; i++)
        n += s->ide_drive[i] != NULL;
    for (unsigned id = 0; id < LSI_MAX_TARGETS - 1; id++)
        n += s->scsi_drive[id] != NULL;
    return n;
}

static bool generic_efi_device_info(void *ud, unsigned i, GemuEfiDevice *out) {
    Ia64GenericState *s = ud;
    unsigned id;
    GemuDrive *d = generic_efi_drive(s, i, &id);
    if (!d) return false;
    bool cd = gemu_drive_media(d) == GEMU_DRIVE_MEDIA_CDROM;
    out->media = cd ? GEMU_EFI_CDROM : GEMU_EFI_DISK;
    out->present = gemu_drive_inserted(d);
    out->block_size = cd ? 2048 : 512;
    out->blocks = gemu_drive_size(d) / out->block_size;
    if (id < LSI_MAX_TARGETS) {
        snprintf(out->name, sizeof out->name, "SCSI %s (ID %u)", cd ? "CD-ROM" : "disk", id);
        out->pci_dev = GENERIC_LSI_PCI_DEV;
        out->target = (uint16_t)id;
    } else {
        unsigned idx = id - LSI_MAX_TARGETS;
        snprintf(out->name, sizeof out->name, "IDE %s (%s)", cd ? "CD-ROM" : "disk",
                 generic_ide_pos[idx]);
        out->atapi = true;                      /* the CMD646 at 00:00.0 */
        out->pci_dev = 0;
        out->target = (uint16_t)idx;            /* channel * 2 + device */
    }
    return true;
}

static bool generic_efi_device_write(void *ud, unsigned i, uint64_t lba, uint32_t count,
                                     const void *buf) {
    Ia64GenericState *s = ud;
    unsigned id;
    GemuDrive *d = generic_efi_drive(s, i, &id);
    if (!d || !gemu_drive_inserted(d) || gemu_drive_media(d) == GEMU_DRIVE_MEDIA_CDROM)
        return false;
    return gemu_drive_write(d, lba * 512, buf, (size_t)count * 512);
}

static uint8_t *generic_efi_ram(void *ud) {
    return ((Ia64GenericState *)ud)->ram;
}

/* RAM below the MMIO windows, around the legacy VGA window and ROM area. */
static bool generic_efi_ram_range(void *ud, unsigned i, uint64_t *base, uint64_t *size) {
    Ia64GenericState *s = ud;
    uint64_t top = s->ram_size < GENERIC_IOSAPIC_BASE ? s->ram_size : GENERIC_IOSAPIC_BASE;
    if (i == 0) { *base = 0; *size = 0xA0000; return true; }
    if (i == 1 && top > 0x100000) { *base = 0x100000; *size = top - 0x100000; return true; }
    return false;
}

/* The processor as a SAL hands it to an OS loader (as QEMU's firmware
 * does): physical mode with psr.ic, psr.ac and register bank 1, region
 * IDs 0x1000-0x1007 with 4 KB pages, ar.rsc 0, the firmware's vectors. */
static void generic_efi_cpu_start(void *ud, const GemuEfiCpuStart *st) {
    Ia64GenericState *s = ud;
    Ia64Cpu *m = s->cpu;
    ia64_reset(m);
    m->ip = st->ip;
    m->psr = (UINT64_C(1) << 3) | (UINT64_C(1) << 13) | (UINT64_C(1) << 44);
    m->cr[0] = 4;                               /* cr.dcr: lc */
    m->cr[2] = st->iva;                         /* cr.iva */
    m->cr[8] = 0x3C;                            /* cr.pta: 32 KB VHPT, off */
    for (unsigned r = 0; r < 8; r++)
        m->rr[r] = UINT64_C(0x100030) | (uint64_t)r << 8;
    m->ar[16] = 0;                              /* ar.rsc */
    m->ar[17] = m->ar[18] = st->bsp;            /* ar.bsp, ar.bspstore */
    m->gr_static[12] = st->sp;
    ia64_flush_translation_cache(m);
    s->halted = false;
}

static uint64_t generic_efi_cpu_get(void *ud, unsigned reg) {
    Ia64Cpu *m = ((Ia64GenericState *)ud)->cpu;
    if (reg < 128) return ia64_gr(m, reg);
    if (reg >= GEMU_EFI_REG_CR(0) && reg < GEMU_EFI_REG_CR(128)) return m->cr[reg - GEMU_EFI_REG_CR(0)];
    if (reg == GEMU_EFI_REG_IP) return m->ip;
    return 0;
}

static void generic_efi_cpu_set(void *ud, unsigned reg, uint64_t v) {
    Ia64Cpu *m = ((Ia64GenericState *)ud)->cpu;
    if (reg >= 1 && reg < 32) ia64_ia32_gr_write(m, reg, v);
}

static void generic_efi_code_written(void *ud, uint64_t addr, uint64_t len) {
    (void)addr; (void)len;
    ia64_flush_translation_cache(((Ia64GenericState *)ud)->cpu);
}

static bool generic_efi_device_read(void *ud, unsigned i, uint64_t lba, uint32_t count,
                                    void *buf) {
    Ia64GenericState *s = ud;
    unsigned id;
    GemuDrive *d = generic_efi_drive(s, i, &id);
    if (!d || !gemu_drive_inserted(d)) return false;
    uint64_t bs = gemu_drive_media(d) == GEMU_DRIVE_MEDIA_CDROM ? 2048 : 512;
    return gemu_drive_read(d, lba * bs, buf, (size_t)(count * bs));
}

/* The card's VGA, through the INT 10h side's ops (either core). */
static void gv_out(Ia64GenericState *s, uint16_t port, uint8_t v) {
    s->vbe.ops.io_write(s->vbe.ops.opaque, port, v);
}
static uint8_t gv_in(Ia64GenericState *s, uint16_t port) {
    return s->vbe.ops.io_read(s->vbe.ops.opaque, port);
}
static void gv_mem(Ia64GenericState *s, uint32_t off, uint8_t v) {   /* off from A0000h */
    s->vbe.ops.mem_write(s->vbe.ops.opaque, off, v);
}

static void vga_ix(Ia64GenericState *s, uint16_t port, uint8_t i, uint8_t v) {
    gv_out(s, port, i);
    gv_out(s, (uint16_t)(port + 1), v);
}

/* 80x25 colour text (mode 3, 8x16 cells), as a PC's VGA BIOS leaves it -
 * the values QEMU's ia64 firmware programs at ExitBootServices - or the
 * same with cols x rows cells (8 dots wide), the firmware console's size,
 * when the OS was told that is its console (Linux's vgacon, from ELILO). */
static void generic_vga_text_mode(Ia64GenericState *s, unsigned cols, unsigned rows) {
    if (cols < 40 || cols > 132 || rows < 12 || rows > 60 || (cols == 80 && rows == 25))
        cols = 80, rows = 25;
    static const uint8_t seq[] = { 0x03, 0x01, 0x03, 0x00, 0x02 };
    static const uint8_t crtc[] = {
        0x5f, 0x4f, 0x50, 0x82, 0x55, 0x81, 0xbf, 0x1f, 0x00, 0x4f, 0x0d, 0x0e, 0x00,
        0x00, 0x00, 0x00, 0x9c, 0x8e, 0x8f, 0x28, 0x1f, 0x96, 0xb9, 0xa3, 0xff,
    };
    static const uint8_t attr[] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39,
        0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x0c, 0x00, 0x0f, 0x08,
    };
    static const uint8_t gfx[] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0e, 0x00, 0xff };
    static const uint8_t dac[16][3] = {
        { 0x00, 0x00, 0x00 }, { 0x00, 0x00, 0x2a }, { 0x00, 0x2a, 0x00 }, { 0x00, 0x2a, 0x2a },
        { 0x2a, 0x00, 0x00 }, { 0x2a, 0x00, 0x2a }, { 0x2a, 0x15, 0x00 }, { 0x2a, 0x2a, 0x2a },
        { 0x15, 0x15, 0x15 }, { 0x15, 0x15, 0x3f }, { 0x15, 0x3f, 0x15 }, { 0x15, 0x3f, 0x3f },
        { 0x3f, 0x15, 0x15 }, { 0x3f, 0x15, 0x3f }, { 0x3f, 0x3f, 0x15 }, { 0x3f, 0x3f, 0x3f },
    };
    /* The font into plane 2: 32 bytes a character, through A0000. */
    static const uint8_t font_seq[] = { 0x01, 0, 0x04, 0, 0x07 };
    static const uint8_t font_gfx[] = { 0x00, 0x00, 0, 0x00, 0x02, 0x00, 0x00, 0x00, 0xff };
    vga_ix(s, 0x3C4, 0x00, 0x01);
    for (uint8_t i = 1; i < 5; i++) if (i != 1 && i != 3) vga_ix(s, 0x3C4, i, font_seq[i]);
    vga_ix(s, 0x3C4, 0x00, 0x03);
    for (uint8_t i = 0; i < 9; i++) if (i != 2) vga_ix(s, 0x3CE, i, font_gfx[i]);
    for (unsigned ch = 0; ch < 256; ch++)
        for (unsigned row = 0; row < 32; row++)
            gv_mem(s, ch * 32 + row, row < 16 ? vgafont16[ch * 16 + row] : 0);

    gv_out(s, 0x3C2, 0x67);
    for (uint8_t i = 0; i < sizeof seq; i++) vga_ix(s, 0x3C4, i, seq[i]);
    vga_ix(s, 0x3D4, 0x11, crtc[0x11] & 0x7F);
    for (uint8_t i = 0; i < sizeof crtc; i++) vga_ix(s, 0x3D4, i, crtc[i]);
    if (cols != 80 || rows != 25) {
        unsigned vde = rows * 16 - 1;                       /* display ends */
        vga_ix(s, 0x3D4, 0x01, (uint8_t)(cols - 1));
        vga_ix(s, 0x3D4, 0x12, (uint8_t)vde);
        vga_ix(s, 0x3D4, 0x07, (uint8_t)((crtc[7] & ~0x42) | (vde >> 8 & 1) << 1 |
                                          (vde >> 9 & 1) << 6));
        vga_ix(s, 0x3D4, 0x13, (uint8_t)(cols / 2));        /* the row pitch, in words */
    }
    for (uint8_t i = 0; i < sizeof gfx; i++) vga_ix(s, 0x3CE, i, gfx[i]);
    for (uint8_t i = 0; i < sizeof attr; i++) {
        (void)gv_in(s, 0x3DA);
        gv_out(s, 0x3C0, i);
        gv_out(s, 0x3C0, attr[i]);
    }
    gv_out(s, 0x3C6, 0xFF);
    for (uint8_t i = 0; i < 16; i++) {
        gv_out(s, 0x3C8, i);
        for (unsigned k = 0; k < 3; k++) gv_out(s, 0x3C9, dac[i][k]);
    }
    (void)gv_in(s, 0x3DA);
    gv_out(s, 0x3C0, 0x20);                                 /* the palette on: display */
    for (uint32_t cell = 0; cell < cols * rows; cell++) {   /* B8000: blank, light grey */
        gv_mem(s, 0x18000 + cell * 2, ' ');
        gv_mem(s, 0x18000 + cell * 2 + 1, 0x07);
    }
}

/* The OS took the console: off with the firmware's DISPI framebuffer and
 * the standard VGA in text mode, as OS loaders (Windows Setup's) expect to
 * find it; the OS's boot video reprograms it as it likes. */
static void generic_efi_exit_boot(void *ud, unsigned cols, unsigned rows) {
    Ia64GenericState *s = ud;
    if (s->video == GENERIC_VIDEO_NONE) return;
    generic_vbe_dispi_write(&s->vbe, GENERIC_DISPI_ENABLE, 0);
    generic_vga_text_mode(s, cols, rows);
}

static bool generic_efi_translate(void *ud, uint64_t va, uint64_t *pa) {
    return ia64_probe_data_pa(((Ia64GenericState *)ud)->cpu, va, pa);
}

static void generic_efi_reset(void *ud) {
    ((Ia64GenericState *)ud)->reset_requested = true;
}

static void generic_efi_power_off(void *ud) {
    ((Ia64GenericState *)ud)->poweroff_requested = true;
}

/* GEMU EFI's non-volatile variables, in the NVRAM file whole: written
 * aside and renamed over, as generic_nvram_commit does. */
static void generic_efi_nvram_write(void *ud, const void *data, size_t len) {
    Ia64GenericState *s = ud;
    if (!s->nvram_path[0] || s->nvram_foreign) return;
    char tmp[sizeof s->nvram_path + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", s->nvram_path);
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok)
        remove(tmp);
    else
        ok = gemu_replace_file(tmp, s->nvram_path);
    if (!ok && !s->nvram_warned) {
        fprintf(stderr, "gemu: failed to save NVRAM '%s'\n", s->nvram_path);
        s->nvram_warned = true;
    }
}

/* Gives the firmware what the file holds; a file that isn't GEMU EFI's
 * (QEMU's firmware's, say) is left alone, not saved over. */
static void generic_efi_nvram_load(Ia64GenericState *s) {
    if (!s->nvram_path[0]) return;
    FILE *f = fopen(s->nvram_path, "rb");
    if (!f) return;                             /* not created yet */
    static uint8_t buf[GEMU_EFI_NVRAM_MAX + 1];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (n && !gemu_efi_load_nvram(s->efi, buf, n)) {
        fprintf(stderr, "gemu: '%s' isn't GEMU EFI's NVRAM; using none, and not saving over it\n",
                s->nvram_path);
        s->nvram_foreign = true;
    }
}

/* GEMU EFI's PCI I/O protocol reaches the I/O BARs through these. */
static uint64_t generic_efi_io_read(void *ud, uint16_t port, unsigned size) {
    return legacy_io_read(ud, port, size);
}

static void generic_efi_io_write(void *ud, uint16_t port, uint64_t val, unsigned size) {
    legacy_io_write(ud, port, val, size);
}

static bool generic_efi_create(Ia64GenericState *s) {
    GemuEfiPlatform p = {
        .ud = s, .machine = "generic-ia64",
        .processor = s->cpu->model->processor,
        .ram_size = s->ram_size,
        .screen = s->video == GENERIC_VIDEO_NONE ? NULL : generic_efi_screen,
        .clock_ns = generic_efi_clock,
        /* the card's FB BAR (the standard VGA's or the Rage 128's) */
        .screen_base = s->video == GENERIC_VIDEO_NONE ? 0 : GENERIC_QEMU_VGA_FB_BASE,
        .unix_time = generic_efi_time,
        .device_count = generic_efi_device_count, .device_info = generic_efi_device_info,
        .device_read = generic_efi_device_read,
        .reset = generic_efi_reset, .power_off = generic_efi_power_off,
        .ram = generic_efi_ram, .ram_range = generic_efi_ram_range,
        .device_write = generic_efi_device_write,
        .cpu_start = generic_efi_cpu_start, .cpu_get = generic_efi_cpu_get,
        .cpu_set = generic_efi_cpu_set, .code_written = generic_efi_code_written,
        .exit_boot = generic_efi_exit_boot, .translate = generic_efi_translate,
        .nvram_write = generic_efi_nvram_write,
        .pal_break = UINT64_C(0x100000),        /* Merced's own PAL (pal_dispatch) */
        .sal_break = UINT64_C(0x100005),        /* generic_firmware_call */
        .fpswa_break = UINT64_C(0x100001),      /* the core's FPSWA (ia64.c) */
        .bus_read = bus_read, .bus_write = bus_write,
        .io_read = generic_efi_io_read, .io_write = generic_efi_io_write,
        /* The ia64-vpc layout, as qemu-system-ia64's firmware describes it
         * to Windows: low memory kept (the x86 emulator's vectors, the VBE
         * stub at C0000), the device windows, the 8042, COM1's MMIO alias. */
        .hw = {
            .region = {
                { 0, 0xA0000, GEMU_EFI_REGION_RESERVED },
                { 0xA0000, 0x20000, GEMU_EFI_REGION_MMIO },
                { 0xC0000, 0x40000, GEMU_EFI_REGION_MMIO },   /* option ROMs: HAL maps the VGA BIOS from it */
                { GENERIC_IOSAPIC_BASE, GENERIC_IOSAPIC_SIZE, GEMU_EFI_REGION_MMIO },
                { GENERIC_VGA_IO_BASE, 0x11000000, GEMU_EFI_REGION_MMIO }, /* to D0FFFFFF */
                { 0xFEE00000, 0x200000, GEMU_EFI_REGION_MMIO },           /* local SAPIC */
                { GENERIC_QEMU_PCI_ECAM_BASE, GENERIC_QEMU_PCI_ECAM_SIZE,
                  GEMU_EFI_REGION_MMIO_RUNTIME },
                { GENERIC_QEMU_UART_BASE, GENERIC_QEMU_UART_SIZE, GEMU_EFI_REGION_MMIO },
                { GENERIC_LEGACY_IO_BASE, GENERIC_LEGACY_IO_SPARSE_SIZE,
                  GEMU_EFI_REGION_IO_PORTS },
            },
            .n_region = 9,
            .cpus = 4,
            .local_sapic = 0xFEE00000,
            .io_sapic = GENERIC_IOSAPIC_BASE,
            .acpi_pm_port = 0x2000, .sci_irq = 9, .reset_value = 1,
            .gpe0_port = s->battery_opts ? GENERIC_GPE0_PORT : 0,
            .battery_port = s->battery_opts ? GENERIC_BATTERY_PORT : 0,
            .pci_ecam = GENERIC_QEMU_PCI_ECAM_BASE,
            .pci_io_size = 0x1000000,
            .pci_mem_base = 0xC1000000, .pci_mem_size = 0x10000000,
            .pci_vga_window = true,
            .pci_slots = 7, .pci_gsi = GENERIC_LSI_GSI,
            .ps2 = true, .ps2_mouse = s->mouse_enabled,
            .uart = GENERIC_QEMU_UART_BASE, .uart_irq = 4,
            .vendor = "GEMU", .product = "generic-ia64",
        },
    };
    GemuEfiBootOptions b = {
        .menu = s->boot_menu_given ? s->boot_menu : -1,
        .strict = s->boot_strict,
        .reboot_timeout_ms = s->boot_reboot_ms,
        .splash_time_ms = s->boot_splash_ms,
    };
    snprintf(b.order, sizeof b.order, "%s", s->boot_order);
    snprintf(b.once, sizeof b.once, "%s", s->boot_once);
    if (!(s->efi = gemu_efi_create(&p, &b))) return false;
    generic_efi_nvram_load(s);
    s->serial_enabled = true;           /* COM1 is described: as with QEMU's firmware */
    generic_vpc_setup(s);
    s->rom_loaded = true;
    snprintf(s->rom_file, sizeof s->rom_file, "(built-in GEMU EFI)");
    generic_video_rom(s);
    return true;
}

/* The keys held down changed (the display's): to the firmware while it
 * has the keyboard, else the PS/2 keyboard. */
static void generic_keys_update(Ia64GenericState *s, uint32_t held) {
    if (s->efi && gemu_efi_owns_keyboard(s->efi)) {
        uint32_t changed = s->keys_held ^ held;
        for (unsigned i = 0; i < PS2_HOST_KEY_COUNT; i++)
            if (changed & GEMU_ACTION(i))
                gemu_efi_key(s->efi, ps2_host_keysyms[i], (held & GEMU_ACTION(i)) != 0);
    } else {
        ps2_host_keys_update(&s->kbd, s->keys_held, held);
    }
    s->keys_held = held;
}

/* ── Firmware loading ────────────────────────────────────────────────────── */

bool ia64_generic_load_firmware(Ia64GenericState *s, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "gemu: cannot open firmware '%s'\n", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || (uint64_t)len > GENERIC_ROM_SIZE) {
        fprintf(stderr, "gemu: firmware '%s' is %ld bytes (expected at most %u)\n",
                path, len, GENERIC_ROM_SIZE);
        fclose(f);
        return false;
    }
    // TODO: better way of doing this
    if (path_ends_with(path, "ia64-firmware.bin")) {
        if (QEMU_IA64_FW_BASE + (uint64_t)len > s->ram_size) {
            fprintf(stderr, "gemu: rom does not fit in guest RAM\n");
            fclose(f);
            return false;
        }
        size_t rd = fread(s->ram + QEMU_IA64_FW_BASE, 1, (size_t)len, f);
        fclose(f);
        if (rd != (size_t)len) {
            fprintf(stderr, "gemu: short read on firmware '%s'\n", path);
            return false;
        }
        s->qemu_firmware = true;
        generic_vpc_setup(s);
        s->rom_loaded = true;
        snprintf(s->rom_file, sizeof(s->rom_file), "%s", path);
        generic_write_qemu_handoff(s);
        generic_qemu_firmware_reset(s);
        generic_video_rom(s);
        gemu_monitor_register_rom(s->monitor, (uint32_t)QEMU_IA64_FW_BASE,
                                  (uint32_t)len, path);
        return true;
    }
    uint32_t off = GENERIC_ROM_SIZE - (uint32_t)len;
    memset(s->rom, 0xFF, off);
    size_t rd = fread(s->rom + off, 1, (size_t)len, f);
    fclose(f);
    if (rd != (size_t)len) {
        fprintf(stderr, "gemu: short read on firmware '%s'\n", path);
        return false;
    }
    snprintf(s->rom_file, sizeof(s->rom_file), "%s", path);
    s->rom_loaded = true;
    /* Every firmware needs to know how much RAM actually exists, not just
     * ia64-firmware.bin: a ROM-resident EFI has no other way to find out, and
     * a memory map that over-reports RAM sends the OS to write into addresses
     * this machine silently drops (see generic_mem_write). */
    generic_write_qemu_handoff(s);
    gemu_monitor_register_rom(s->monitor, (uint32_t)(GENERIC_ROM_BASE + off),
                              (uint32_t)len, path);
    return true;
}

/* ── Monitor / display glue ──────────────────────────────────────────────── */

static void generic_cpu_state(void *ud, char *buf, size_t buf_len) {
    Ia64GenericState *s = ud;
    ia64_dump_state(s->cpu, buf, buf_len);
}

/* The Rage 128's picture: its own CRTC's scan-out when that is on, else its
 * VGA core's mode. */
static const uint32_t *generic_rage_render(Ia64GenericState *s) {
    uint32_t w = 0, h = 0, y0, y1;
    rage128_tick(&s->rage128);
    if (rage128_scanout(&s->rage128, s->vbe_out, GENERIC_VBE_MAX_W, GENERIC_VBE_MAX_H,
                        &w, &h, true, &y0, &y1) && w && h) {
        for (uint32_t y = 1; y < h; y++)        /* rows were GENERIC_VBE_MAX_W apart */
            memmove(&s->vbe_out[y * w], &s->vbe_out[y * GENERIC_VBE_MAX_W], w * sizeof *s->vbe_out);
        s->pic_w = (int)w;
        s->pic_h = (int)h;
        return s->vbe_out;
    }
    if (vga_blit_ex(&s->rvga, s->vga_out, GENERIC_VGA_MAX_W, GENERIC_VGA_MAX_H, 640, 480, 1,
                    &w, &h, true, &y0, &y1) && w && h) {
        if (w > GENERIC_VGA_MAX_W) w = GENERIC_VGA_MAX_W;
        if (h > GENERIC_VGA_MAX_H) h = GENERIC_VGA_MAX_H;
        for (uint32_t y = 1; y < h; y++)
            memmove(&s->vga_out[y * w], &s->vga_out[y * GENERIC_VGA_MAX_W], w * sizeof *s->vga_out);
        s->pic_w = (int)w;
        s->pic_h = (int)h;
        return s->vga_out;
    }
    memset(s->fb, 0, sizeof s->fb);
    return s->fb;
}

/* The picture to show: our firmware draws through the legacy VGA; the
 * QEMU firmware draws in a DISPI mode (its GOP), and so does Windows in a
 * VESA mode; otherwise the legacy VGA's mode - Windows' HAL and Setup set
 * one, and write B8000/A0000 - is what's on screen. */
static const uint32_t *generic_render_frame(Ia64GenericState *s) {
    s->pic_w = FB_W;
    s->pic_h = FB_H;
    if (s->video == GENERIC_VIDEO_NONE) {                 /* no signal */
        memset(s->fb, 0, sizeof s->fb);
        return s->fb;
    }
    if (s->video == GENERIC_VIDEO_RAGE128)
        return generic_rage_render(s);
    if (!s->qemu_firmware) {
        vga_ibm_render(&s->vga, s->fb, FB_W, FB_H, vgafont16);
        return s->fb;
    }
    unsigned vw, vh;
    if (generic_vbe_scanout(&s->vbe, s->vbe_out, &vw, &vh)) {
        s->pic_w = (int)vw;
        s->pic_h = (int)vh;
        return s->vbe_out;
    }
    if (!vga_ibm_mode_set(&s->vga))
        return (const uint32_t *)s->vbe_vram;     /* FB_W x FB_H x 32 */
    int w, h;
    vga_ibm_picture_size(&s->vga, &w, &h);
    s->pic_w = w < 64 ? 64 : w > GENERIC_VGA_MAX_W ? GENERIC_VGA_MAX_W : w;
    s->pic_h = h < 64 ? 64 : h > GENERIC_VGA_MAX_H ? GENERIC_VGA_MAX_H : h;
    vga_ibm_render(&s->vga, s->vga_out, s->pic_w, s->pic_h, vgafont16);
    return s->vga_out;
}

static bool generic_screendump(void *ud, const char *path) {
    Ia64GenericState *s = ud;
    const uint32_t *px = generic_render_frame(s);
    return gemu_screendump_argb(path, px, s->pic_w, s->pic_h);
}

/* ── Monitor memory view and commands ────────────────────────────────────── */

/* x/xp/peek/poke/memsave see guest RAM only; everything else reads as "--". */
static bool generic_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    Ia64GenericState *s = ud;
    if (addr >= s->ram_size) return false;
    *val = s->ram[addr];
    return true;
}

static bool generic_mon_write(void *ud, uint64_t addr, uint8_t val) {
    Ia64GenericState *s = ud;
    if (addr >= s->ram_size) return false;
    s->ram[addr] = val;
    return true;
}

/* monitor "trace N": stderr-trace the next N executed slots */
static GemuMonCmd generic_cmd_trace(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    uint64_t n;
    if (sscanf(args, "%" SCNu64, &n) != 1) {
        gemu_monitor_printf(mon, "usage: trace <count>\n");
        return GEMU_MON_NONE;
    }
    s->cpu->trace_n = n;
    gemu_monitor_printf(mon, "tracing next %" PRIu64 " slots to stderr\n", n);
    return GEMU_MON_NONE;
}

/* monitor "history [N]": dump the most recently executed slots to stderr */
static GemuMonCmd generic_cmd_history(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    (void)mon;
    unsigned count = 128;
    (void)sscanf(args, "%u", &count);
    if (count > IA64_TRACE_HISTORY) count = IA64_TRACE_HISTORY;
    ia64_dump_trace(s->cpu, count, stderr);
    return GEMU_MON_NONE;
}

/* monitor "calls": dump the full call history to stderr */
static GemuMonCmd generic_cmd_calls(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    (void)mon;
    (void)args;
    ia64_dump_calls(s->cpu, IA64_CALL_HISTORY, stderr);
    return GEMU_MON_NONE;
}

/* monitor "input": the 8042, the mouse, and the host input waiting */
static GemuMonCmd generic_cmd_input(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    (void)args;
    i8042_monitor_print(mon, &s->kbc);
    gemu_monitor_printf(mon, "mouse: attached=%d streaming=%d host motion=(%d,%d) "
                        "keys queued=%u held=%08x\n",
                        s->mouse_enabled, s->mouse.streaming, s->mouse_dx, s->mouse_dy,
                        (s->key_tail - s->key_head + GENERIC_KEY_RING) % GENERIC_KEY_RING, s->keys_held);
    return GEMU_MON_NONE;
}

/* Key names for "key" and "sendkey" (QEMU's, and a few more): ASCII, or
 * X11 keysyms for keys without it. */
static const struct { const char *name; uint32_t keysym; } generic_key_names[] = {
    { "enter", '\r' }, { "ret", '\r' }, { "space", ' ' }, { "spc", ' ' },
    { "escape", 0x1b }, { "esc", 0x1b }, { "tab", '\t' }, { "backspace", '\b' },
    { "delete", 0xffff }, { "insert", 0xff63 }, { "home", 0xff50 }, { "end", 0xff57 },
    { "pgup", 0xff55 }, { "pgdn", 0xff56 }, { "menu", 0xff67 },
    { "up", 0xff52 }, { "down", 0xff54 }, { "left", 0xff51 }, { "right", 0xff53 },
    { "f1", 0xffbe }, { "f2", 0xffbf }, { "f3", 0xffc0 }, { "f4", 0xffc1 },
    { "f5", 0xffc2 }, { "f6", 0xffc3 }, { "f7", 0xffc4 }, { "f8", 0xffc5 },
    { "f9", 0xffc6 }, { "f10", 0xffc7 }, { "f11", 0xffc8 }, { "f12", 0xffc9 },
    { "minus", '-' }, { "equal", '=' }, { "comma", ',' }, { "dot", '.' },
    { "slash", '/' }, { "backslash", '\\' }, { "semicolon", ';' },
    { "apostrophe", '\'' }, { "grave_accent", '`' },
    { "bracket_left", '[' }, { "bracket_right", ']' },
};

/* Modifiers for combos such as "ctrl-alt-delete" and "shift-f10". */
static const struct { const char *name; uint32_t keysym; } generic_mod_names[] = {
    { "shift", 0xffe1 }, { "shift_r", 0xffe2 }, { "ctrl", 0xffe3 },
    { "ctrl_r", 0xffe4 }, { "alt", 0xffe9 }, { "alt_r", 0xffea },
    { "altgr", 0xffea }, { "meta_l", 0xffeb }, { "meta_r", 0xffec },
    { "win", 0xffeb },
};

/* A key name or single character (len bytes of name); 0 if neither. */
static uint32_t generic_lookup_key(const char *name, size_t len) {
    for (size_t i = 0; i < sizeof generic_key_names / sizeof generic_key_names[0]; i++)
        if (strlen(generic_key_names[i].name) == len &&
            strncmp(name, generic_key_names[i].name, len) == 0)
            return generic_key_names[i].keysym;
    return len == 1 ? (unsigned char)name[0] : 0;
}

static uint32_t generic_lookup_mod(const char *name, size_t len) {
    for (size_t i = 0; i < sizeof generic_mod_names / sizeof generic_mod_names[0]; i++)
        if (strlen(generic_mod_names[i].name) == len &&
            strncmp(name, generic_mod_names[i].name, len) == 0)
            return generic_mod_names[i].keysym;
    return 0;
}

static GemuMonCmd generic_cmd_key(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    /* The PS/2 keyboard, as typed in the window: a character or a key name. */
    uint32_t k = *args ? generic_lookup_key(args, strlen(args)) : 0;
    if (k)
        generic_key_queue(s, k);
    else
        gemu_monitor_printf(mon, "usage: key <character|enter|space|escape|tab|f1-f12|"
                            "up|down|left|right|...>\n");
    return GEMU_MON_NONE;
}

/* "mod-mod-key": the modifiers held down around a tap of the key.  False
 * (nothing queued) unless every part before the last '-' is a modifier and
 * the last a key, so text with dashes in it is typed as it is. */
static bool generic_send_combo(Ia64GenericState *s, const char *tok) {
    uint32_t mods[8];
    unsigned nmods = 0;
    const char *p = tok;
    for (const char *dash; (dash = strchr(p, '-')) && dash[1]; p = dash + 1) {
        uint32_t m = generic_lookup_mod(p, (size_t)(dash - p));
        if (!m || nmods == sizeof mods / sizeof mods[0])
            return false;
        mods[nmods++] = m;
    }
    uint32_t key = generic_lookup_key(p, strlen(p));
    if (!nmods || !key)
        return false;
    for (unsigned i = 0; i < nmods; i++)
        generic_key_queue(s, mods[i] | GENERIC_KEY_PRESS);
    generic_key_queue(s, key);
    for (unsigned i = nmods; i-- > 0; )
        generic_key_queue(s, mods[i] | GENERIC_KEY_RELEASE);
    return true;
}

/* monitor "sendkey KEYS...": QEMU's combos (ctrl-alt-delete, shift-f10),
 * key names (ret, esc, f8, ...), a lone modifier (alt, win), or text. */
static GemuMonCmd generic_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    if (!*args) {
        gemu_monitor_printf(mon, "usage: sendkey <keys|text>...  e.g. sendkey ret, "
                                 "sendkey ctrl-alt-delete, sendkey shift-f10, "
                                 "sendkey desk.cpl ret\n");
        return GEMU_MON_NONE;
    }
    char buf[256];
    snprintf(buf, sizeof buf, "%s", args);
    bool full = false;
    for (char *tok = strtok(buf, " \t"); tok && !full; tok = strtok(NULL, " \t")) {
        if (generic_send_combo(s, tok))
            continue;
        uint32_t k = generic_lookup_key(tok, strlen(tok));
        uint32_t m = generic_lookup_mod(tok, strlen(tok));
        if (strlen(tok) > 1 && k)
            full = !generic_key_queue(s, k);
        else if (m)
            full = !generic_key_queue(s, m | GENERIC_KEY_PRESS) ||
                   !generic_key_queue(s, m | GENERIC_KEY_RELEASE);
        else
            for (const char *c = tok; *c && !full; c++)
                full = !generic_key_queue(s, (unsigned char)*c);
    }
    unsigned after = (s->key_tail - s->key_head + GENERIC_KEY_RING) % GENERIC_KEY_RING;
    if (full || after == GENERIC_KEY_RING - 1)
        gemu_monitor_printf(mon, "sendkey: keyboard queue full (%u keys queued; "
                                 "try again shortly)\n", after);
    return GEMU_MON_NONE;
}

static GemuMonCmd generic_cmd_regpoke(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    unsigned reg;
    uint64_t val;
    if (sscanf(args, "%u %" SCNx64, &reg, &val) == 2 && reg < 128) {
        ia64_ia32_gr_write(s->cpu, reg, val);
        gemu_monitor_printf(mon, "regpoke r%u = 0x%" PRIx64 "\n", reg, val);
    } else {
        gemu_monitor_printf(mon, "regpoke: bad args (usage: regpoke <regnum> <hexvalue>)\n");
    }
    return GEMU_MON_NONE;
}

/* monitor "dump ADDR LEN FILE" (both hex): guest RAM to a file */
static GemuMonCmd generic_cmd_dump(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    uint64_t daddr, dlen;
    char path[256];
    if (sscanf(args, "%" SCNx64 " %" SCNx64 " %255s", &daddr, &dlen, path) != 3) {
        gemu_monitor_printf(mon, "usage: dump <addr> <len> <file>\n");
        return GEMU_MON_NONE;
    }
    if (daddr + dlen > s->ram_size) {
        gemu_monitor_printf(mon, "dump: range out of bounds\n");
        return GEMU_MON_NONE;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        gemu_monitor_printf(mon, "cannot open %s\n", path);
        return GEMU_MON_NONE;
    }
    fwrite(s->ram + daddr, 1, dlen, f);
    fclose(f);
    gemu_monitor_printf(mon, "dumped 0x%" PRIX64 " bytes from 0x%" PRIX64 " to %s\n",
                        dlen, daddr, path);
    return GEMU_MON_NONE;
}

static GemuMonCmd generic_cmd_vhptstats(GemuMonitor *mon, const char *args,
                                        void *ud) {
    (void)args;
    (void)ud;
    uint64_t calls, disabled, hit, unmapped, tagfail, np;
    ia64_vhpt_stats(&calls, &disabled, &hit, &unmapped, &tagfail, &np);
    gemu_monitor_printf(mon, "vhpt: calls=%" PRIu64 " disabled=%" PRIu64
                        " hit=%" PRIu64 " unmapped=%" PRIu64 " tagfail=%" PRIu64
                        " np=%" PRIu64 "\n",
                        calls, disabled, hit, unmapped, tagfail, np);
    return GEMU_MON_NONE;
}

static GemuMonCmd generic_cmd_faultstats(GemuMonitor *mon, const char *args,
                                         void *ud) {
    (void)args;
    (void)ud;
    uint64_t counts[0x5B] = {0};
    ia64_fault_stats(counts, sizeof(counts) / sizeof(counts[0]));
    static const struct { unsigned slot; const char *name; } vectors[] = {
        { 0x00, "vhpt" }, { 0x04, "itlb" }, { 0x08, "dtlb" },
        { 0x0c, "alt-itlb" }, { 0x10, "alt-dtlb" },
        { 0x14, "nested-dtlb" }, { 0x20, "dirty" },
        { 0x24, "iaccess" }, { 0x28, "daccess" },
        { 0x2c, "break" }, { 0x30, "extint" },
        { 0x50, "page-not-present" }, { 0x54, "general" },
        { 0x56, "nat" }, { 0x57, "spec" }, { 0x5a, "unaligned" },
    };
    gemu_monitor_printf(mon, "faults:");
    for (unsigned i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++)
        if (counts[vectors[i].slot])
            gemu_monitor_printf(mon, " %s=%" PRIu64, vectors[i].name,
                                counts[vectors[i].slot]);
    gemu_monitor_printf(mon, "\n");
    return GEMU_MON_NONE;
}

static GemuMonCmd generic_cmd_vgareg(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    (void)args;
    if (s->video == GENERIC_VIDEO_NONE) {
        gemu_monitor_printf(mon, "vga: none (-vga none)\n");
        return GEMU_MON_NONE;
    }
    if (s->video == GENERIC_VIDEO_RAGE128) {
        const Vga *g = &s->rvga;
        gemu_monitor_printf(mon, "vga: Rage 128's core, misc_output=%02x text_mode=%d\n",
                            g->misc, vga_text_mode(g));
        gemu_monitor_printf(mon, "seq[0-7]:");
        for (int i = 0; i < 8; i++) gemu_monitor_printf(mon, " %02x", g->seq[i]);
        gemu_monitor_printf(mon, "\ngc[0-15]:");
        for (int i = 0; i < 16; i++) gemu_monitor_printf(mon, " %02x", g->gc[i]);
        gemu_monitor_printf(mon, "\ncrtc[0-31]:");
        for (int i = 0; i < 32; i++) gemu_monitor_printf(mon, " %02x", g->crtc[i]);
        gemu_monitor_printf(mon, "\n");
        return GEMU_MON_NONE;
    }
    gemu_monitor_printf(mon, "vga: misc_output=%02x text_mode=%d mode_set=%d\n",
                        s->vga.misc_output, vga_ibm_is_text_mode(&s->vga),
                        vga_ibm_mode_set(&s->vga));
    gemu_monitor_printf(mon, "seq[0-7]:");
    for (int i = 0; i < 8; i++) gemu_monitor_printf(mon, " %02x", s->vga.seq[i]);
    gemu_monitor_printf(mon, "\n");
    gemu_monitor_printf(mon, "gc[0-15]:");
    for (int i = 0; i < 16; i++) gemu_monitor_printf(mon, " %02x", s->vga.gc[i]);
    gemu_monitor_printf(mon, "\n");
    gemu_monitor_printf(mon, "crtc[0-31]:");
    for (int i = 0; i < 32; i++) gemu_monitor_printf(mon, " %02x", s->vga.crtc[i]);
    gemu_monitor_printf(mon, "\n");
    return GEMU_MON_NONE;
}

static GemuMonCmd generic_cmd_vgapeek(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    unsigned plane;
    unsigned off;
    unsigned count;
    if (sscanf(args, "%u %x %u", &plane, &off, &count) == 3 &&
        plane < 4 && count <= 256) {
        gemu_monitor_printf(mon, "vgapeek plane=%u off=0x%x:", plane, off);
        for (unsigned i = 0; i < count; i++)
            gemu_monitor_printf(mon, " %02x", s->vga.vram[plane][off + i]);
        gemu_monitor_printf(mon, "\n");
    } else {
        gemu_monitor_printf(mon, "usage: vgapeek <plane 0-3> <hex offset> <count>\n");
    }
    return GEMU_MON_NONE;
}

static GemuMonCmd generic_cmd_audio(GemuMonitor *mon, const char *args, void *ud) {
    Ia64GenericState *s = ud;
    (void)args;
    pci_audio_monitor_print(mon, &s->audio);
    gemu_monitor_printf(mon, "  host=%s queued=%u underruns=%u\n",
        s->audio_out ? "open" : "closed",
        gemu_audio_queued(s->audio_out), gemu_audio_underruns(s->audio_out));
    return GEMU_MON_NONE;
}

static void generic_monitor_setup(Ia64GenericState *s) {
    GemuMonitor *mon = s->monitor;
    gemu_monitor_bind(mon, "trace",      generic_cmd_trace, s);
    gemu_monitor_bind(mon, "history",    generic_cmd_history, s);
    gemu_monitor_bind(mon, "calls",      generic_cmd_calls, s);
    gemu_monitor_bind(mon, "key",        generic_cmd_key, s);
    gemu_monitor_bind(mon, "sendkey",    generic_cmd_sendkey, s);
    gemu_monitor_bind(mon, "input",      generic_cmd_input, s);
    gemu_monitor_bind(mon, "regpoke",    generic_cmd_regpoke, s);
    gemu_monitor_bind(mon, "dump",       generic_cmd_dump, s);
    gemu_monitor_bind(mon, "vhptstats",  generic_cmd_vhptstats, s);
    gemu_monitor_bind(mon, "faultstats", generic_cmd_faultstats, s);
    gemu_monitor_bind(mon, "vgareg",     generic_cmd_vgareg, s);
    gemu_monitor_bind(mon, "audio",      generic_cmd_audio, s);
    gemu_monitor_bind(mon, "vgapeek",    generic_cmd_vgapeek, s);
    gemu_monitor_set_memory(mon, &(GemuMonMemory){
        .read = generic_mon_read, .write = generic_mon_write, .ud = s,
        .addr_bits = 64, .big_endian = false });
}

static void generic_report_halt(Ia64GenericState *s) {
    Ia64Cpu *m = s->cpu;
    char buf[4096];
    fprintf(stderr, "\ngeneric: CPU halted after %" PRIu64 " instructions\n"
                    "generic: %s\n",
            m->ninsts, m->halt_msg);
    fprintf(stderr, "generic: recent instruction slots:\n");
    ia64_dump_trace(m, HALT_TRACE_LINES, stderr);
    fprintf(stderr, "generic: recent calls/returns:\n");
    ia64_dump_calls(m, HALT_CALL_LINES, stderr);
    ia64_dump_state(m, buf, sizeof(buf));
    fputs(buf, stderr);
}

/* ── The core machine (stage I1) ─────────────────────────────────────────────
 * board (generic-board): the I/O SAPIC's registers, PM1 control, the PCI
 * configuration spaces, NVRAM, the firmware's framebuffer, COM1's input
 * queue; ram; cpu (the Merced, the machine's executor); vga; ide (the
 * channel, the CD-ROM and its drive); com1 (the 16450).
 *
 * Time is the processor's time base: ITC ticks at 200 MHz (what the
 * firmware advertises), each instruction slot charging one.  A run executes
 * slots until the time base has moved on by its budget, so the machine's
 * time is the time base's.  Like the i2000's, the time base also follows
 * host time: when the guest runs slower than real time the run loop owes
 * it the difference, and a run pays that first.  The ACPI PM timer and the
 * RTC read the time base (the RTC from the host's time at power-on, or
 * GEMU_FIXED_TIME); GEMU_CPI=n charges n ticks a slot and owes nothing, so
 * the guest takes the same path however fast the host is.
 * Before stage I the ITC, the PM timer and the RTC read the host's clock
 * directly, the ITC only between runs of 500,000 slots, stepped one at a
 * time through the interpreter; now the slots run through the processor's
 * fast path (the JIT with -accel jit), slot by slot only while breakpoints
 * or watchpoints are set. */
/* GENERIC_ITC_HZ (the time base's rate) is defined at the top of the file. */
/* Slots per fast-path run: devices raise their interrupts as they happen
 * and the timer is the processor's own, so this only paces the polled
 * work (a SCSI script waiting on memory) - long enough that the JIT stays
 * in translated code. */
#define GENERIC_IRQ_QUANTUM   2048u

typedef struct GenericCore {
    GemuMachine  *machine;
    GemuDevice   *board, *ram, *cpu, *vga, *ide, *com1;
    GemuExecutor *exec;
    uint64_t      run_tb;       /* the time base when the run began */
    uint64_t      owed;         /* ticks host time is ahead of the time base */
    unsigned      slot_ticks;
    bool          host_time;    /* follow host time (not GEMU_CPI) */
    uint64_t      rtc_epoch;    /* seconds since 1970 at time base 0 */
    GemuBench    *bench;        /* GEMU_PROFILE: slots per second, hot code */
    uint64_t      prof_busy_ns, prof_skip, prof_last_ns;  /* GEMU_PROFILE: running, idle skips */
} GenericCore;

static uint64_t generic_ns(const Ia64GenericState *s) {
    return ia64_get_time_base(s->cpu) * (UINT64_C(1000000000) / GENERIC_ITC_HZ);
}

static uint32_t generic_acpi_pm_ticks(Ia64GenericState *s) {
    uint64_t ns = generic_ns(s);
    return (uint32_t)((ns / UINT64_C(1000000000)) * GENERIC_ACPI_PM_HZ +
                      (ns % UINT64_C(1000000000)) * GENERIC_ACPI_PM_HZ /
                          UINT64_C(1000000000));
}

static uint64_t generic_rtc_seconds(Ia64GenericState *s) {
    return s->core->rtc_epoch + generic_ns(s) / UINT64_C(1000000000);
}

#define GENERIC_DEVICE_TYPE(var, tname, tdesc) \
    static const GemuDeviceType var = { .name = tname, .desc = tdesc }
GENERIC_DEVICE_TYPE(generic_board_type, "generic-board",
                    "generic IA-64 board: I/O SAPIC, PCI configuration, NVRAM, framebuffer");
GENERIC_DEVICE_TYPE(generic_ram_type, "generic-ram", "main memory");
GENERIC_DEVICE_TYPE(generic_cpu_type, "generic-merced", "Itanium (Merced) processor");
GENERIC_DEVICE_TYPE(generic_vga_type, "generic-vga", "IBM-compatible VGA");
GENERIC_DEVICE_TYPE(generic_vbe_type, "generic-vbe", "standard VGA's VESA modes");
GENERIC_DEVICE_TYPE(generic_rage_type, "generic-rage128", "ATI Rage 128 (VGA)");
GENERIC_DEVICE_TYPE(generic_efi_type, "gemu-efi", "built-in GEMU EFI firmware");
GENERIC_DEVICE_TYPE(generic_ide_type, "generic-ide", "IDE channel and ATAPI CD-ROM");
GENERIC_DEVICE_TYPE(generic_com1_type, "generic-com1", "COM1 16450");
GENERIC_DEVICE_TYPE(generic_lsi_type, "lsi53c895a", "LSI53C895A SCSI controller");
GENERIC_DEVICE_TYPE(generic_nic_type, "e100", "Intel 82559 LAN");
GENERIC_DEVICE_TYPE(generic_audio_type, "pci-audio", "PCI sound card");
extern const GemuDeviceType acpi_battery_type;    /* power/acpi_battery.c */

/* The sound card's model is fixed by -soundhw: a state from another is
 * refused rather than loaded into the wrong register file. */
static void generic_audio_model_save(void *ud, GemuStateWriter *w) {
    gemu_state_write_u32(w, (uint32_t)((PciAudio *)ud)->model);
}
static bool generic_audio_model_check(void *ud, GemuStateReader *r) {
    uint32_t model;
    if (!gemu_state_read_u32(r, &model) || model != (uint32_t)((PciAudio *)ud)->model) {
        gemu_state_refuse(r, "the snapshot's sound card differs from -soundhw");
        return false;
    }
    return true;
}
static bool generic_audio_model_load(void *ud, GemuStateReader *r) {
    return generic_audio_model_check(ud, r);
}
GENERIC_DEVICE_TYPE(generic_kbc_type, "generic-8042", "keyboard controller");
GENERIC_DEVICE_TYPE(generic_keyboard_type, "ps2-keyboard", "PS/2 keyboard");
GENERIC_DEVICE_TYPE(generic_mouse_type, "ps2-mouse", "PS/2 mouse");

#define B(field) ok &= GEMU_STATE_MEMBER(d, "", s, field)
/* The board's state.  Not saved: the firmware (loaded), the host side of
 * the serial port, the display. */
static bool generic_board_state(Ia64GenericState *s, GemuDevice *d) {
    bool ok = true;
    B(halted); B(iosapic_select); B(iosapic_redir); B(acpi_pm1_control); B(pci_cfg_addr);
    B(ide_cfg);
    /* the CMD646's config space, under its name from before the model */
    ok &= gemu_state_add_named(d, "", "qemu_ide_cfg", s->ide_ctl.cfg, sizeof s->ide_ctl.cfg, 1);
    B(qemu_vga_cfg); B(qemu_nvram); B(fb);
    B(ide_irq_delivered); B(uart_rx); B(uart_rx_head); B(uart_rx_tail);
    return ok;
}
#undef B

static GemuDevice *generic_part(Ia64GenericState *s, const GemuDeviceType *type, const char *name) {
    return gemu_device_add(s->core->machine, type, name, NULL, NULL);
}

/* The standard VGA's VESA side: registers, the INT 10h call in progress, VRAM. */
static bool generic_vbe_state_add(GemuDevice *d, GenericVbe *v) {
    return GEMU_STATE_MEMBER(d, "", v, index) && GEMU_STATE_MEMBER(d, "", v, dispi) &&
           GEMU_STATE_MEMBER(d, "", v, req) && GEMU_STATE_MEMBER(d, "", v, res) &&
           GEMU_STATE_MEMBER(d, "", v, ran) && GEMU_STATE_MEMBER(d, "", v, in_n) &&
           GEMU_STATE_MEMBER(d, "", v, out_n) && GEMU_STATE_MEMBER(d, "", v, out_pos) &&
           GEMU_STATE_MEMBER(d, "", v, in) && GEMU_STATE_MEMBER(d, "", v, out) &&
           GEMU_STATE_MEMBER(d, "", v, mode) && GEMU_STATE_MEMBER(d, "", v, vbe_mode) &&
           GEMU_STATE_MEMBER(d, "", v, cursor_row) && GEMU_STATE_MEMBER(d, "", v, cursor_col) &&
           GEMU_STATE_MEMBER(d, "", v, cursor_start) && GEMU_STATE_MEMBER(d, "", v, cursor_end) &&
           gemu_state_add(d, "vram", v->vram, 1, GENERIC_VBE_VRAM_SIZE);
}

static bool generic_state_register(Ia64GenericState *s) {
    GenericCore *c = s->core;
    bool ok = generic_board_state(s, c->board) && ia64_state_add(c->cpu, s->cpu);
    ok &= (c->ram = generic_part(s, &generic_ram_type, "ram")) &&
          gemu_state_add(c->ram, "ram", s->ram, 1, (size_t)s->ram_size);
    ok &= (c->vga = generic_part(s, &generic_vga_type, "vga")) &&
          vga_ibm_state_add(c->vga, "", &s->vga);
    GemuDevice *vbe;
    ok &= (vbe = generic_part(s, &generic_vbe_type, "vbe")) && generic_vbe_state_add(vbe, &s->vbe);
    if (s->video == GENERIC_VIDEO_RAGE128) {
        GemuDevice *r;
        ok &= (r = generic_part(s, &generic_rage_type, "rage128")) &&
              vga_state_add(r, "vga.", &s->rvga) && rage128_state_add(r, "", &s->rage128);
    }
    ok &= (c->com1 = generic_part(s, &generic_com1_type, "com1")) &&
          ins8250_state_add(c->com1, "", &s->uart);
    GemuDevice *d;
    ok &= (d = generic_part(s, &generic_kbc_type, "kbc")) &&
          i8042_state_add(d, "", &s->kbc) &&
          GEMU_STATE_MEMBER(d, "", s, kbd_irq_sent) &&
          GEMU_STATE_MEMBER(d, "", s, aux_irq_sent);
    ok &= (d = generic_part(s, &generic_keyboard_type, "keyboard")) &&
          ps2_keyboard_state_add(d, "", &s->kbd);
    if (s->mouse_enabled)
        ok &= (d = generic_part(s, &generic_mouse_type, "mouse")) &&
              ps2_mouse_state_add(d, "", &s->mouse);
    if (s->lsi_enabled) {
        GemuDevice *d = generic_part(s, &generic_lsi_type, "lsi");
        ok &= d && lsi53c895a_state_add(d, "", &s->lsi);
        for (unsigned id = 0; id < LSI_MAX_TARGETS; id++)
            if (s->scsi_drive[id]) {
                char name[16];
                snprintf(name, sizeof name, "scsi%u", id);
                ok &= d && gemu_drive_add_state(d, name, &s->scsi_drive[id]);
            }
    }
    if (s->nic_enabled)
        ok &= (d = generic_part(s, &generic_nic_type, "lan")) && e100_state_add(d, "", &s->nic);
    if (s->efi) {
        size_t len;
        void *st = gemu_efi_state(s->efi, &len);
        ok &= (d = generic_part(s, &generic_efi_type, "efi")) && gemu_state_add(d, "efi", st, 1, len);
    }
    if (s->audio.model != PCI_AUDIO_NONE)
        ok &= (d = generic_part(s, &generic_audio_type, "audio")) &&
              gemu_state_add_custom(d, "card", generic_audio_model_save,
                                    generic_audio_model_check, generic_audio_model_load,
                                    &s->audio) &&
              pci_audio_state_add(d, "", &s->audio);
    if (s->battery_opts) {
        /* its options are checked here: a bad one stops the machine */
        d = gemu_device_add(c->machine, &acpi_battery_type, "battery", NULL, s->battery_opts);
        if (d) {
            AcpiBattery *b = s->battery = acpi_battery_of(d);
            b->host = s;
            b->notify = generic_battery_notify;
            b->power_lost = generic_battery_power_lost;
            b->now_ns = generic_battery_now;
        }
        ok &= d && GEMU_STATE_MEMBER(d, "gpe.", s, gpe_sts) &&
              GEMU_STATE_MEMBER(d, "gpe.", s, gpe_en);
    }
    if (s->ide_present) {
        ok &= (c->ide = generic_part(s, &generic_ide_type, "ide")) &&
              ide_channel_state_add(c->ide, "ch0.", &s->ide[0]) &&
              ide_channel_state_add(c->ide, "ch1.", &s->ide[1]) &&
              gemu_state_add(c->ide, "irq_sent", s->ide_irq_sent, 1, sizeof s->ide_irq_sent);
        for (unsigned i = 0; i < 4 && c->ide; i++) {
            if (!s->ide_drive[i]) continue;
            char name[16];
            snprintf(name, sizeof name, generic_ide_is_cd(s, i) ? "cd%u." : "hd%u.", i);
            ok &= generic_ide_is_cd(s, i) ? atapi_cdrom_state_add(c->ide, name, &s->ide_cd[i])
                                          : ata_disk_state_add(c->ide, name, &s->ide_hd[i]);
            snprintf(name, sizeof name, "ide%u", i);
            ok &= gemu_drive_add_state(c->ide, name, &s->ide_drive[i]);
        }
    }
    return ok;
}

static bool generic_cpu_runs(const Ia64GenericState *s);

/* A halt: the CPU stopped at an instruction it can't run. */
static bool generic_after_step(Ia64GenericState *s, Ia64Status st) {
    /* Reset or power off asked for: the firmware now spins waiting for it
     * (not a dead loop to report); leave the slice so the run loop acts. */
    if (s->reset_requested || s->poweroff_requested) return false;
    if (!generic_cpu_runs(s)) return false;     /* GEMU EFI took the machine back */
    if (st == IA64_OK) return true;
    s->halted = true;
    s->halt_status = st;
    generic_report_halt(s);
    return false;
}

/* Slots until the run's budget is spent: the fast path, or slot by slot
 * while breakpoints or watchpoints are set. */
static void generic_idle_check(Ia64GenericState *s, uint64_t limit);

static void generic_run_slice(Ia64GenericState *s) {
    GenericCore *c = s->core;
    bool check_exec = gemu_monitor_has_exec_breakpoints(s->monitor);
    bool check_mem = gemu_monitor_has_mem_breakpoints(s->monitor);
    if (check_mem != s->direct_ram_off) {       /* watches need every access on the bus */
        s->direct_ram_off = check_mem;
        ia64_direct_ram_changed(s->cpu);
    }
    for (;;) {
        uint64_t ran = ia64_get_time_base(s->cpu) - c->run_tb;
        uint64_t budget = gemu_executor_budget(c->exec);
        if (ran >= budget)
            return;
        uint64_t left = (budget - ran + c->slot_ticks - 1) / c->slot_ticks;
        if (!check_exec && !check_mem) {
            unsigned q = left < GENERIC_IRQ_QUANTUM ? (unsigned)left : GENERIC_IRQ_QUANTUM;
            unsigned n = 0;
            if (!generic_after_step(s, ia64_run_fast_range(s->cpu, q, &n, 0, 0, 0, 0)))
                break;
            generic_idle_check(s, budget - ran > (uint64_t)n * c->slot_ticks
                                  ? budget - ran - (uint64_t)n * c->slot_ticks : 0);
            if (!(++s->lsi_poll_count & 7)) {
                if (s->lsi_enabled) lsi53c895a_poll(&s->lsi);
                generic_devices_poll(s);
            }
            continue;
        }
        if (check_exec && gemu_monitor_check_exec(s->monitor, (uint32_t)s->cpu->ip))
            break;
        if (!generic_after_step(s, ia64_step(s->cpu)))
            break;
        if (check_mem && gemu_monitor_is_paused(s->monitor))
            break;
    }
    gemu_machine_stop(c->machine);
}

/* Idle skipping (as the i2000's GEMU_IDLE_SKIP, but on by default: this
 * machine models no particular hardware's timing).  Windows idles in a busy
 * loop, so a guest waiting for its timer burns host time at wall-clock
 * speed.  A quantum that wrote no memory and ended in an architectural state
 * already seen at the end of another such quantum is in a loop only an
 * interrupt can end: the time base moves straight on to the timer deadline,
 * at most `limit` ticks (the rest of the run), and the run loop sleeps
 * until real time catches up.  GEMU_IDLE_SKIP=0 turns it off. */
static void generic_idle_check(Ia64GenericState *s, uint64_t limit) {
    GemuBench *bench = s->core->bench;
    if (gemu_profile_on(bench)) {               /* GEMU_PROFILE=1: a line a second */
        gemu_profile_sample(bench, s->cpu->ip, false);
        gemu_profile_tick(bench);
    }
    if (s->idle_skip < 0) {
        const char *e = getenv("GEMU_IDLE_SKIP");
        s->idle_skip = !e || strcmp(e, "0") != 0;
    }
    if (!s->idle_skip) return;
    /* Sound still playing: skipping time would play the card's buffers
     * faster than the host does. */
    if (s->audio_out && gemu_audio_queued(s->audio_out)) return;
    Ia64Cpu *cpu = s->cpu;
    uint64_t dirty = ia64_idle_dirty(cpu);
    if (dirty != s->idle_dirty || cpu->ext_pending_count || cpu->timer_pending) {
        s->idle_dirty = dirty;
        s->idle_n_seen = 0;
        return;
    }
    uint64_t h = ia64_state_hash(cpu);
    bool repeat = false;
    for (unsigned i = 0; i < s->idle_n_seen && i < 16; i++)
        repeat |= s->idle_seen[i] == h;
    if (!repeat) {
        s->idle_seen[s->idle_n_seen++ % 16] = h;
        return;
    }
    s->idle_n_seen = 0;
    /* The interval timer must be armed, unmasked and still ahead. */
    uint64_t itm = cpu->cr[1], itv = cpu->cr[72], itc = ia64_get_itc(cpu);
    if (!itm || (itv & (UINT64_C(1) << 16)) || (int64_t)(itm - itc) <= 0) return;
    uint64_t delta = itm - itc;
    if (delta > GENERIC_ITC_HZ) delta = GENERIC_ITC_HZ;
    if (delta > limit) delta = limit;
    if (delta) ia64_advance_itc(cpu, delta);
    s->core->prof_skip += delta;
}

static uint64_t generic_cpu_run(void *ud, uint64_t budget) {
    Ia64GenericState *s = ud;
    GenericCore *c = s->core;
    uint64_t start = ia64_get_time_base(s->cpu);
    c->run_tb = start;
    if (c->owed) {
        uint64_t pay = c->owed < budget ? c->owed : budget;
        ia64_advance_itc(s->cpu, pay);
        c->owed -= pay;
    }
    if (!s->halted && ia64_get_time_base(s->cpu) - start < budget) {
        bool prof = gemu_profile_on(c->bench);
        uint64_t t0 = prof ? gemu_host_ns() : 0;
        generic_run_slice(s);
        if (prof) {             /* how much of the wall the processor ran, and skipped */
            uint64_t t1 = gemu_host_ns();
            c->prof_busy_ns += t1 - t0;
            if (!c->prof_last_ns) c->prof_last_ns = t1;
            if (t1 - c->prof_last_ns >= UINT64_C(1000000000)) {
                fprintf(stderr, "profile-time: busy %5.1f%%, idle-skipped %.0f ms of guest time\n",
                        100.0 * (double)c->prof_busy_ns / (double)(t1 - c->prof_last_ns),
                        (double)c->prof_skip * 1e3 / GENERIC_ITC_HZ);
                c->prof_busy_ns = c->prof_skip = 0;
                c->prof_last_ns = t1;
            }
        }
    }
    return ia64_get_time_base(s->cpu) - start;
}

static uint64_t generic_cpu_elapsed(void *ud) {
    Ia64GenericState *s = ud;
    return ia64_get_time_base(s->cpu) - s->core->run_tb;
}

/* GEMU_PROFILE and the benchmark window GEMU_BENCH_WARMUP..GEMU_BENCH_NINSTS
 * (gemu/dev/bench.h), counted in slots.  A window runs the time base off the
 * instruction count (as GEMU_CPI=1), so the guest takes the same path however
 * fast the host is; with GEMU_FIXED_TIME pinning the clock too, the IP and
 * RAM fingerprint at its end shows a speed-up left emulation exactly as it
 * was. */
static uint64_t generic_bench_count(void *ud) { return ((Ia64GenericState *)ud)->cpu->ninsts; }
static uint64_t generic_bench_pc(void *ud) { return ((Ia64GenericState *)ud)->cpu->ip; }
static void generic_bench_report(void *ud, FILE *f, double per_sec) {
    Ia64GenericState *s = ud;
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (uint64_t i = 0; i + 8 <= s->ram_size; i += 8) {
        uint64_t w;
        memcpy(&w, s->ram + i, 8);
        h = (h ^ w) * UINT64_C(0x100000001b3);
    }
    fprintf(f, " bundles/sec=%.0f ip=%016" PRIX64 " ram=%016" PRIX64, per_sec / 3.0, s->cpu->ip, h);
}

static bool generic_core_build(Ia64GenericState *s, const GenericConfig *cfg) {
    GenericCore *c = s->core = calloc(1, sizeof *c);
    if (!c || !(c->machine = gemu_machine_new("generic-ia64")) ||
        !(c->board = gemu_device_add(c->machine, &generic_board_type, "board", NULL, NULL)) ||
        !(c->cpu = gemu_device_add(c->machine, &generic_cpu_type, "cpu", NULL, NULL)))
        return false;
    bool registered = generic_state_register(s);
    if (!registered && gemu_machine_error(c->machine)[0]) {   /* before init replaces it */
        fprintf(stderr, "generic: core machine: %s\n", gemu_machine_error(c->machine));
        return false;
    }
    if (!gemu_machine_init(c->machine) || !registered) {
        fprintf(stderr, "generic: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    const char *cpi_text = getenv("GEMU_CPI");
    unsigned cpi = cpi_text ? (unsigned)strtoul(cpi_text, NULL, 0) : 0;
    c->slot_ticks = cpi ? cpi : 1;
    c->host_time = !cpi;
    ia64_set_cycles_per_slot(s->cpu, c->slot_ticks);
    ia64_set_external_itc(s->cpu, false);
    ia64_set_accel(s->cpu, cfg->jit ? IA64_ACCEL_JIT : IA64_ACCEL_INTERPRETER);
    if (cfg->jit)
        ia64_set_direct_ram(s->cpu, generic_direct_page);
    const char *fixed = getenv("GEMU_FIXED_TIME");
    time_t now = time(NULL);
    c->rtc_epoch = fixed ? strtoull(fixed, NULL, 0) : (now < 0 ? 0 : (uint64_t)now);
    static const GemuExecutorOps cpu_ops = {
        .run = generic_cpu_run, .elapsed = generic_cpu_elapsed,
    };
    static const GemuBenchOps bench_ops = {
        .unit = "slots", .count = generic_bench_count, .pc = generic_bench_pc,
        .report = generic_bench_report,
    };
    GemuBenchOps ops = bench_ops;
    ops.ud = s;
    if (!(c->bench = gemu_bench_new(&ops)) ||
        !(c->exec = gemu_executor_new(c->cpu, GENERIC_ITC_HZ, &cpu_ops, s)) ||
        !gemu_machine_start(c->machine))
        return false;
    if (gemu_bench_target(c->bench))            /* a window: time from the slot count */
        c->host_time = false;
    gemu_monitor_attach_machine(s->monitor, c->machine, NULL);
    return true;
}

static void generic_core_free(Ia64GenericState *s) {
    if (!s->core) return;
    gemu_machine_free(s->core->machine);
    gemu_bench_free(s->core->bench);
    free(s->core);
    s->core = NULL;
}


static bool generic_host_time(const Ia64GenericState *s) {
    return !s->core || s->core->host_time;
}

/* The processor runs, unless GEMU EFI is at its menu or shell (in the host). */
static bool generic_cpu_runs(const Ia64GenericState *s) {
    return !s->efi || gemu_efi_cpu_runs(s->efi);
}

/* A frame's worth of running: what the time base owes host time, then
 * INSTR_PER_FRAME slots. */
static void generic_frame(Ia64GenericState *s) {
    GenericCore *c = s->core;
    if (s->halted) return;
    uint64_t ticks = c->owed + (uint64_t)INSTR_PER_FRAME * c->slot_ticks;
    gemu_machine_run_until(c->machine, gemu_machine_time(c->machine) + gemu_clocks(GENERIC_ITC_HZ, ticks));
    c->owed = 0;            /* a stopped run leaves the rest to the next frame's sums */
}

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

/* -cpu ...,vendor=,family=,model=,stepping=,archrev= (cpu_id.h). */
static void generic_apply_cpu_id(Ia64Cpu *m, const Ia64CpuId *id) {
    if (id->vendor[0])   ia64_set_cpu_vendor(m, id->vendor);
    if (id->has_family)  ia64_set_cpu_family(m, id->family);
    if (id->has_model)   ia64_set_cpu_model(m, id->model);
    if (id->has_stepping) ia64_set_cpu_revision(m, id->stepping);
    if (id->has_archrev) ia64_set_cpu_archrev(m, id->archrev);
}

Ia64GenericState *ia64_generic_create(const GenericConfig *cfg) {
    Ia64GenericState *s = calloc(1, sizeof(*s));
    if (s) {
        generic_uart_init(s);
        s->idle_skip = -1;
    }
    if (!s)
        return NULL;

    s->ram_size = cfg->ram_size;
    s->ram = calloc(1, (size_t)s->ram_size);
    if (!s->ram) {
        fprintf(stderr, "gemu: cannot allocate %" PRIu64 " MiB guest RAM\n",
                cfg->ram_size >> 20);
        ia64_generic_destroy(s);
        return NULL;
    }
    memset(s->rom, 0xFF, sizeof(s->rom));
    vga_ibm_reset(&s->vga);
    s->vbe_vram = calloc(1, GENERIC_VBE_VRAM_SIZE);
    s->vbe_out = calloc((size_t)GENERIC_VBE_MAX_W * GENERIC_VBE_MAX_H, sizeof *s->vbe_out);
    if (!s->vbe_vram || !s->vbe_out) {
        fprintf(stderr, "gemu: cannot allocate video memory\n");
        ia64_generic_destroy(s);
        return NULL;
    }
    s->video = cfg->video;
    if (s->video == GENERIC_VIDEO_RAGE128) {
        generic_rage_setup(s);
    } else {
        GenericVgaOps ops;
        generic_vbe_ibm_ops(&ops, &s->vga);
        generic_vbe_init(&s->vbe, &ops, s->vbe_vram, (uint32_t)GENERIC_QEMU_VGA_FB_BASE, NULL);
    }
    s->mouse_enabled = cfg->mouse_enabled;
    s->battery_opts = cfg->battery;
    generic_ps2_reset(s);
    /* -nvram FILE, or the default in the config directory; "none" keeps
     * the store in memory only. */
    if (!cfg->nvram)        /* GEMU EFI's variables aren't in QEMU's format */
        gemu_config_path(s->nvram_path, sizeof(s->nvram_path),
                         cfg->builtin_firmware ? "generic-ia64-efi.nvram" : "generic-ia64.nvram");
    else if (strcmp(cfg->nvram, "none") != 0)
        snprintf(s->nvram_path, sizeof(s->nvram_path), "%s", cfg->nvram);
    if (!cfg->builtin_firmware)
        generic_nvram_load(s);

    Ia64Bus bus = {
        .ud = s, .ram_size = s->ram_size,
        .read = bus_read, .fetch = bus_fetch, .write = bus_write,
        .fill = bus_fill, .firmware_call = generic_firmware_call
    };
    s->cpu = ia64_create(&bus);
    if (!s->cpu) {
        ia64_generic_destroy(s);
        return NULL;
    }
    const Ia64Model *model = ia64_model_find(cfg->cpu);
    if (!model) {
        fprintf(stderr, "gemu: generic-ia64 has no CPU model '%s'\n", cfg->cpu);
        ia64_generic_destroy(s);
        return NULL;
    }
    ia64_set_model(s->cpu, model);
    /* Windows for Itanium refuses to proceed past "pre-B3 stepping" -
     * real historical behavior. This machine doesn't run i2000's
     * firmware, so its cpuid revision cross-check doesn't apply here
     * (see the comment on cpuid[3] in cpu/ia64/ia64.c). */
    ia64_set_cpu_revision(s->cpu, 6);
    s->cpu->ia32_int10_shim = true;   /* no video BIOS ROM to dispatch to */
    ia64_set_ia32_io_cycles(s->cpu, GENERIC_IA32_IO_CYCLES);
    generic_apply_cpu_id(s->cpu, &cfg->cpu_id);

    s->monitor = gemu_monitor_create();
    generic_monitor_setup(s);
    gemu_monitor_set_cpu_state_cb(s->monitor, generic_cpu_state, s);
    gemu_monitor_set_screendump_cb(s->monitor, generic_screendump, s);

    if (!generic_claim_drives(s)) {
        ia64_generic_destroy(s);
        return NULL;
    }
    for (unsigned i = 0; i < 4; i++)
        if (s->ide_drive[i]) gemu_drive_attach_monitor(s->ide_drive[i], s->monitor);
    for (unsigned id = 0; id < LSI_MAX_TARGETS; id++)
        if (s->scsi_drive[id]) gemu_drive_attach_monitor(s->scsi_drive[id], s->monitor);
    if (s->lsi_enabled)
        generic_lsi_setup(s);
    if (!generic_boot_parse(s, cfg->boot) ||
        (cfg->builtin_firmware && !generic_efi_create(s))) {
        ia64_generic_destroy(s);
        return NULL;
    }
    if (s->ide_present) {
        /* PCI bus 0, device 4, function 0: a compatibility-mode PIIX IDE
         * controller matching the device path exported by our EFI ROM. */
        s->ide_cfg[0x00] = 0x86; s->ide_cfg[0x01] = 0x80;
        s->ide_cfg[0x02] = 0x10; s->ide_cfg[0x03] = 0x70;
        s->ide_cfg[0x04] = 0x01;
        s->ide_cfg[0x09] = 0x80; s->ide_cfg[0x0A] = 0x01;
        s->ide_cfg[0x0B] = 0x01;
        s->ide_cfg[0x0E] = 0x00;
        s->ide_cfg[0x3C] = 14; s->ide_cfg[0x3D] = 1;
        bool bound = false;
        for (unsigned i = 0; i < 4; i++) {
            if (!s->ide_drive[i]) continue;
            if (generic_ide_is_cd(s, i)) {
                atapi_cdrom_init(&s->ide_cd[i], &(AtapiCdromConfig){
                    .drive = s->ide_drive[i], .now = generic_now, .ctx = s, .latency = 0,
                    .debug = getenv("IDE_DEBUG") != NULL,
                });
                if (!bound)         /* the monitor's atapistate: the first CD */
                    atapi_cdrom_monitor_bind(s->monitor, "atapistate", &s->ide_cd[i]);
                bound = true;
            } else {
                ata_disk_init(&s->ide_hd[i], &(AtaDiskConfig){
                    .drive = s->ide_drive[i], .now = generic_now, .ctx = s, .latency = 0,
                    .debug = getenv("ATA_DEBUG") != NULL,
                });
            }
        }
    }
    /* After the IDE devices exist: -boot hides some from the firmware by
     * taking them off their channel. */
    generic_boot_start(s);
    ide_reset(&s->ide[0]);
    ide_reset(&s->ide[1]);
    generic_devices_setup(s, cfg);

    if (!generic_core_build(s, cfg)) {
        ia64_generic_destroy(s);
        return NULL;
    }

    s->serial_listen_fd = GEMU_BAD_SOCK;
    s->serial_client_fd = GEMU_BAD_SOCK;
    if (cfg->serial_spec && !generic_serial_configure(s, cfg->serial_spec)) {
        ia64_generic_destroy(s);
        return NULL;
    }

    if (gemu_display_wanted(cfg->display_type)) {
        GemuDisplayConfig dc = {
            .fb_width = FB_W,
            .monitor = s->monitor,
            .fb_height = FB_H,
            .scale = cfg->display_scale,
            /* Keys without ASCII, as the i2000 takes them (input/ps2_host.h);
             * typed text arrives as raw keys. */
            .actions = ps2_host_actions,
            .n_actions = PS2_HOST_KEY_COUNT,
            .no_menu = cfg->menu_disabled,
            /* Click-to-capture, as on the i2000: the guest draws its own
             * pointer. */
            .capture_pointer = cfg->mouse_enabled,
        };
        s->display = gemu_display_create(cfg->display_type, &dc);
        if (!s->display) {
            ia64_generic_destroy(s);
            return NULL;
        }
    }
    return s;
}

void ia64_generic_destroy(Ia64GenericState *s) {
    if (!s)
        return;
    if (s->serial_enabled) generic_serial_disable(s);
    if (s->display) gemu_display_destroy(s->display);
    generic_core_free(s);
    gemu_audio_close(s->audio_out);
    if (s->net) gemu_nic_set_link_cb(s->net, NULL, NULL);
    if (s->monitor) gemu_monitor_destroy(s->monitor);
    if (s->cpu) ia64_destroy(s->cpu);
    /* The drive table owns the drives; just stop them calling back here. */
    for (unsigned i = 0; i < 4; i++)
        if (generic_ide_is_cd(s, i)) atapi_cdrom_free(&s->ide_cd[i]);
    gemu_efi_destroy(s->efi);
    free(s->vbe_vram);
    free(s->vbe_out);
    free(s->ram);
    free(s);
}

/* The reset button (monitor system_reset, the window's Reset). */
static void generic_machine_reset(Ia64GenericState *s) {
    s->reset_requested = s->poweroff_requested = false;
    s->gpe_sts = s->gpe_en = 0;
    if (s->efi) {
        ia64_reset(s->cpu);               /* idle until it starts a loader */
        generic_video_rom(s);
    } else if (s->qemu_firmware) {
        generic_write_qemu_handoff(s);
        generic_qemu_firmware_reset(s);
        generic_video_rom(s);
    } else {
        ia64_reset(s->cpu);
    }
    vga_ibm_reset(&s->vga);
    generic_vbe_reset(&s->vbe);
    if (s->video == GENERIC_VIDEO_RAGE128) {
        rage128_reset(&s->rage128);
        generic_rage_assign(s);
    }
    generic_ps2_reset(s);
    if (s->lsi_enabled) {
        lsi53c895a_reset(&s->lsi);
        lsi53c895a_assign(&s->lsi, GENERIC_LSI_IO_BASE, GENERIC_LSI_MMIO_BASE,
                          GENERIC_LSI_RAM_BASE, GENERIC_LSI_GSI);
    }
    generic_devices_reset(s);
    if (s->qemu_firmware)
        generic_cmd646_reset(s);
    for (unsigned i = 0; i < 4; i++) {
        if (!s->ide_drive[i]) continue;
        if (generic_ide_is_cd(s, i)) atapi_cdrom_reset(&s->ide_cd[i]);
        else ata_disk_reset(&s->ide_hd[i]);
    }
    generic_boot_start(s);
    ide_reset(&s->ide[0]);
    ide_reset(&s->ide[1]);
    s->halted = false;
    printf("generic: processor reset, IP=0x%016" PRIX64 "\n", s->cpu->ip);
}

void ia64_generic_run(Ia64GenericState *s, const GenericConfig *cfg) {
    gemu_monitor_start(s->monitor);
    /* The time base follows host time (see the core machine's comment):
     * each frame works out the ticks elapsed host time has added and owes
     * the time base what it is behind by. */
    GenericCore *c = s->core;
    uint64_t itc_last_ns = gemu_host_ns();
    uint64_t itc_fraction = 0;
    uint64_t itc_target = ia64_get_time_base(s->cpu);
    uint64_t itc_seen = itc_target;

    bool running = true;
    while (running) {
        GemuMonCmd cmd;
        while ((cmd = gemu_monitor_poll(s->monitor)) != GEMU_MON_NONE) {
            switch (cmd) {
            case GEMU_MON_QUIT:
                running = false;
                break;
            case GEMU_MON_RESET:
                generic_machine_reset(s);
                break;
            case GEMU_MON_STEP: {
                uint32_t n = gemu_monitor_step_count(s->monitor);
                if (n == 0) n = 1;
                s->halted = false;
                for (uint32_t i = 0; i < n && !s->halted; i++) {
                    if (gemu_monitor_check_exec(s->monitor, (uint32_t)s->cpu->ip))
                        break;
                    Ia64Status st = ia64_step(s->cpu);
                    if (st != IA64_OK) {
                        s->halted = true;
                        s->halt_status = st;
                        generic_report_halt(s);
                    }
                }
                char buf[128];
                snprintf(buf, sizeof(buf), "IP=0x%016" PRIX64 " insts=%" PRIu64 "\n",
                         s->cpu->ip, s->cpu->ninsts);
                fputs(buf, stdout);
                break;
            }
            default:
                break;
            }
            if (!running)
                break;
        }
        if (!running)
            break;

        /* loadvm restores these CPU settings too: reassert them. */
        ia64_set_external_itc(s->cpu, false);
        ia64_set_cycles_per_slot(s->cpu, c->slot_ticks);
        uint64_t now_ns = gemu_host_ns();
        uint64_t time_base = ia64_get_time_base(s->cpu);
        if (time_base < itc_seen)           /* loadvm: re-anchor */
            itc_target = time_base;
        itc_seen = time_base;
        if (!c->host_time) {
            itc_last_ns = now_ns;
        } else if (gemu_monitor_is_paused(s->monitor) || s->halted || !generic_cpu_runs(s)) {
            itc_last_ns = now_ns;
            itc_target = time_base;
            c->owed = 0;
        } else {
            /* Exact ticks for the elapsed host time, the remainder carried
             * (in 1/10^9 ticks); the span bounded so the product can't
             * overflow.  A guest ahead of real time owes nothing. */
            uint64_t elapsed_ns = now_ns - itc_last_ns;
            if (elapsed_ns > UINT64_C(10000000000))
                elapsed_ns = UINT64_C(10000000000);
            itc_fraction += elapsed_ns * GENERIC_ITC_HZ;
            uint64_t ticks = itc_fraction / UINT64_C(1000000000);
            itc_fraction %= UINT64_C(1000000000);
            itc_last_ns = now_ns;
            itc_target += ticks;
            /* A guest ahead of real time waits for it, a little at a time:
             * the ITC is the guest's clock (the firmware's "press a key"
             * countdowns, Windows' time of day), and a CPU spinning faster
             * than real time - an idle loop, or idle skipping - would run
             * it fast.  Only when far ahead is it let go. */
            uint64_t ahead = time_base - itc_target;
            if (time_base < itc_target)
                c->owed = itc_target - time_base;
            else if (ahead < GENERIC_ITC_HZ / 2) {
                uint64_t ms = ahead / (GENERIC_ITC_HZ / 1000);
                if (ms) gemu_sleep_ms((unsigned)(ms < 10 ? ms : 10));
            } else
                itc_target = time_base;
        }

        if (!gemu_monitor_is_paused(s->monitor) && !s->halted) {
            generic_boot_poll(s);
            generic_ps2_feed(s);
            if (s->efi) gemu_efi_poll(s->efi);
            if (s->battery) acpi_battery_poll(s->battery);
            if (generic_cpu_runs(s)) generic_frame(s);
            if (gemu_bench_check(s->core->bench))
                exit(0);
        }
        if (s->reset_requested)
            generic_machine_reset(s);
        if (s->poweroff_requested) {
            s->poweroff_requested = false;
            if (cfg->no_shutdown) {
                gemu_monitor_shutdown_or_pause(s->monitor, true);
            } else {
                printf("generic: powered off\n");
                break;
            }
        }

        generic_serial_poll(s);

        if (s->display) {
            /* The keyboard is the PS/2 one (QEMU's firmware reads it too,
             * with the handoff's i8042 flag; GEMU EFI is handed the keys):
             * held keys without ASCII as they change, typed text paced in. */
            generic_keys_update(s, gemu_display_poll(s->display));
            uint32_t cp;
            while ((cp = gemu_display_pop_raw_key(s->display)) != 0) {
                if (cp <= 0x7F)
                    generic_key_queue(s, cp);
            }
            if (s->mouse_enabled) {
                GemuPointerState p = gemu_display_get_pointer(s->display);
                /* Bounded so a long stall can't build up a flood; host y is
                 * down, PS/2 y is up. */
                s->mouse_dx += p.rel_x;
                s->mouse_dy -= p.rel_y;
                if (s->mouse_dx > 1000) s->mouse_dx = 1000;
                if (s->mouse_dx < -1000) s->mouse_dx = -1000;
                if (s->mouse_dy > 1000) s->mouse_dy = 1000;
                if (s->mouse_dy < -1000) s->mouse_dy = -1000;
                s->mouse_left = p.button;
                s->mouse_right = p.right_button;
            }
            if (gemu_display_should_quit(s->display)) {
                if (cfg->no_shutdown) gemu_display_clear_flags(s->display);
                else running = false;
            }
            if (gemu_display_reset_requested(s->display)) {
                generic_machine_reset(s);
                gemu_display_clear_flags(s->display);
            }
        }
        /* A frame is a few ms of guest time: draw at 60 Hz, not per frame,
         * and only sleep when the CPU isn't running (a 1 ms sleep a frame
         * was a quarter of the time). */
        bool idle = s->halted || gemu_monitor_is_paused(s->monitor);
        if (s->display) {
            static uint64_t last_frame_ns;
            uint64_t frame_ns = gemu_host_ns();
            if (idle || frame_ns - last_frame_ns >= UINT64_C(16666667)) {
                last_frame_ns = frame_ns;
                gemu_display_set_paused(s->display, idle);
                const uint32_t *px = generic_render_frame(s);
                gemu_display_set_size(s->display, s->pic_w, s->pic_h, 0, 0);
                gemu_display_render(s->display, px, s->pic_w, s->pic_h);
            }
        }
        if (idle)
            gemu_sleep_ms(30);
        else if (!generic_cpu_runs(s))
            gemu_sleep_ms(10);                  /* GEMU EFI at its menu */
    }
    gemu_monitor_stop(s->monitor);
}
