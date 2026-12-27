/* GEMU EFI's description of the machine for the OS: the ACPI tables (RSDP,
 * XSDT/RSDT, FADT, FACS, DSDT, MADT, MCFG) and SMBIOS, built from the
 * platform's GemuEfiHardware.  Their layout follows what Windows for
 * Itanium accepts from qemu-system-ia64's firmware on the same machine. */
#include "efi_priv.h"

#include <stdio.h>
#include <string.h>

/* ── AML ──────────────────────────────────────────────────────────────── */

typedef struct {
    uint8_t  b[4096];
    unsigned n;
    unsigned open[16];          /* where each open PkgLength's body starts */
    unsigned depth;
    bool     full;
} Aml;

static void aml_byte(Aml *a, uint8_t v) {
    if (a->n < sizeof a->b) a->b[a->n++] = v;
    else a->full = true;
}
static void aml_bytes(Aml *a, const void *p, unsigned n) {
    for (unsigned i = 0; i < n; i++) aml_byte(a, ((const uint8_t *)p)[i]);
}
static void aml_le(Aml *a, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++) aml_byte(a, (uint8_t)(v >> (8 * i)));
}

/* A PkgLength: opened before its body, then (closed) written in front of
 * it in as few bytes as it fits. */
static void aml_open(Aml *a) {
    if (a->depth < 16) a->open[a->depth++] = a->n;
    else a->full = true;
}
static void aml_close(Aml *a) {
    if (!a->depth || a->full) { a->full = true; return; }
    unsigned start = a->open[--a->depth], body = a->n - start, k = 1;
    while (k < 4 && body + k >= (k == 1 ? 0x40u : 1u << (4 + 8 * (k - 1)))) k++;
    unsigned len = body + k;
    if (a->n + k > sizeof a->b) { a->full = true; return; }
    memmove(a->b + start + k, a->b + start, body);
    a->n += k;
    if (k == 1) {
        a->b[start] = (uint8_t)len;
    } else {
        a->b[start] = (uint8_t)((k - 1) << 6 | (len & 15));
        for (unsigned i = 1; i < k; i++) a->b[start + i] = (uint8_t)(len >> (4 + 8 * (i - 1)));
    }
}

/* A name: "\_SB_", "\_SB_.PCI0" or "UAR0" (segments of 4). */
static void aml_name(Aml *a, const char *path) {
    if (*path == '\\') aml_byte(a, *path++);
    size_t len = strlen(path);
    unsigned segs = (unsigned)(len + 1) / 5;
    if (segs == 2) aml_byte(a, 0x2E);                   /* DualNamePrefix */
    else if (segs > 2) { aml_byte(a, 0x2F); aml_byte(a, (uint8_t)segs); }
    for (size_t i = 0; i < len; i++)
        if (path[i] != '.') aml_byte(a, (uint8_t)path[i]);
}

static void aml_int(Aml *a, uint64_t v) {
    if (v == 0) aml_byte(a, 0x00);
    else if (v == 1) aml_byte(a, 0x01);
    else if (v <= 0xFF) { aml_byte(a, 0x0A); aml_le(a, v, 1); }
    else if (v <= 0xFFFF) { aml_byte(a, 0x0B); aml_le(a, v, 2); }
    else if (v <= 0xFFFFFFFF) { aml_byte(a, 0x0C); aml_le(a, v, 4); }
    else { aml_byte(a, 0x0E); aml_le(a, v, 8); }
}

/* "PNP0A03" as its 32-bit EISA ID. */
static uint32_t eisa_id(const char *id) {
    uint32_t v = (uint32_t)((id[0] - 0x40) << 10 | (id[1] - 0x40) << 5 | (id[2] - 0x40)) << 16;
    for (int i = 3; i < 7; i++) {
        char c = id[i];
        v |= (uint32_t)(c <= '9' ? c - '0' : c - 'A' + 10) << (4 * (6 - i));
    }
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}

static void aml_name_int(Aml *a, const char *name, uint64_t v) {
    aml_byte(a, 0x08);
    aml_name(a, name);
    aml_int(a, v);
}
static void aml_name_eisa(Aml *a, const char *name, const char *id) {
    aml_byte(a, 0x08);
    aml_name(a, name);
    aml_byte(a, 0x0C);
    aml_le(a, eisa_id(id), 4);
}
static void aml_device(Aml *a, const char *name) {
    aml_byte(a, 0x5B); aml_byte(a, 0x82);
    aml_open(a);
    aml_name(a, name);
}
static void aml_scope(Aml *a, const char *name) {
    aml_byte(a, 0x10);
    aml_open(a);
    aml_name(a, name);
}

static void aml_string(Aml *a, const char *str) {
    aml_byte(a, 0x0D);
    aml_bytes(a, str, (unsigned)strlen(str) + 1);
}
static void aml_name_string(Aml *a, const char *name, const char *str) {
    aml_byte(a, 0x08);
    aml_name(a, name);
    aml_string(a, str);
}
static void aml_method(Aml *a, const char *name, uint8_t flags) {
    aml_byte(a, 0x14);
    aml_open(a);
    aml_name(a, name);
    aml_byte(a, flags);
}
/* Method (name) { Return (value) }, value a name. */
static void aml_method_return(Aml *a, const char *name, const char *value) {
    aml_method(a, name, 0);
    aml_byte(a, 0xA4);
    aml_name(a, value);
    aml_close(a);
}
/* Store (src, Index (pkg, i)): src a name. */
static void aml_store_index(Aml *a, const char *src, const char *pkg, unsigned i) {
    aml_byte(a, 0x70);
    aml_name(a, src);
    aml_byte(a, 0x88);
    aml_name(a, pkg);
    aml_int(a, i);
    aml_byte(a, 0x00);                                  /* no target */
}
/* If (And (Local0, mask)) { Notify (dev, value) } */
static void aml_if_notify(Aml *a, unsigned mask, const char *dev, unsigned value) {
    aml_byte(a, 0xA0);
    aml_open(a);
    aml_byte(a, 0x7B);
    aml_byte(a, 0x60);
    aml_int(a, mask);
    aml_byte(a, 0x00);
    aml_byte(a, 0x86);
    aml_name(a, dev);
    aml_int(a, value);
    aml_close(a);
}
/* Name (_PCL, Package () { \_SB }): what the power source powers. */
static void aml_pcl(Aml *a) {
    aml_byte(a, 0x08);
    aml_name(a, "_PCL");
    aml_byte(a, 0x12);
    aml_open(a);
    aml_byte(a, 1);
    aml_name(a, "\\_SB_");
    aml_close(a);
}

/* Name (_CRS, ResourceTemplate () {...}): the descriptors in `r`, n bytes,
 * then the end tag. */
static void aml_crs(Aml *a, const uint8_t *r, unsigned n) {
    aml_byte(a, 0x08);
    aml_name(a, "_CRS");
    aml_byte(a, 0x11);                                  /* Buffer */
    aml_open(a);
    aml_int(a, n + 2);
    aml_bytes(a, r, n);
    aml_byte(a, 0x79);                                  /* end tag, no checksum */
    aml_byte(a, 0x00);
    aml_close(a);
}

/* Resource descriptors. */
static unsigned res_qword(uint8_t *r, uint8_t type, uint8_t flags, uint8_t type_flags,
                          uint64_t min, uint64_t len) {
    r[0] = 0x8A; r[1] = 43; r[2] = 0;
    r[3] = type;                                        /* 0 memory, 1 I/O */
    r[4] = flags;                                       /* MinFixed, MaxFixed (+ consumer) */
    r[5] = type_flags;
    uint64_t v[5] = { 0, min, min + len - 1, 0, len };
    for (unsigned i = 0; i < 5; i++)
        for (unsigned j = 0; j < 8; j++) r[6 + 8 * i + j] = (uint8_t)(v[i] >> (8 * j));
    return 46;
}
static unsigned res_io(uint8_t *r, uint16_t port) {
    r[0] = 0x47; r[1] = 1;                              /* decodes 16 bits */
    r[2] = r[4] = (uint8_t)port;
    r[3] = r[5] = (uint8_t)(port >> 8);
    r[6] = 1; r[7] = 1;                                 /* alignment, length */
    return 8;
}
static unsigned res_irq(uint8_t *r, unsigned irq) {
    r[0] = 0x22;
    r[1] = (uint8_t)(1u << irq);
    r[2] = (uint8_t)((1u << irq) >> 8);
    return 3;
}

/* A Control Method Battery and an AC adapter, in \_SB, reading the
 * machine's registers at `port` (hardware/device/power/acpi_battery.h:
 * eleven dwords, in the order of the Field). */
static void battery_aml(Aml *a, uint16_t port) {
    static const char fields[][5] = { "BSTA", "BSTS", "BRAT", "BREM", "BVOL", "BDCP",
                                      "BFCC", "BWRN", "BLOW", "BPSR", "BEVT" };
    aml_byte(a, 0x5B); aml_byte(a, 0x80);              /* OperationRegion (BATR, SystemIO, ..) */
    aml_name(a, "BATR");
    aml_byte(a, 0x01);
    aml_int(a, port);
    aml_int(a, 4 * (sizeof fields / sizeof fields[0]));
    aml_byte(a, 0x5B); aml_byte(a, 0x81);              /* Field (BATR, DWordAcc, NoLock, Preserve) */
    aml_open(a);
    aml_name(a, "BATR");
    aml_byte(a, 0x03);
    for (unsigned i = 0; i < sizeof fields / sizeof fields[0]; i++) {
        aml_bytes(a, fields[i], 4);
        aml_byte(a, 32);
    }
    aml_close(a);

    aml_device(a, "BAT0");
    aml_name_eisa(a, "_HID", "PNP0C0A");
    aml_name_int(a, "_UID", 1);
    aml_pcl(a);
    aml_method_return(a, "_STA", "BSTA");
    /* _BIF: mWh; capacities from the registers; rechargeable, Li-ion */
    aml_byte(a, 0x08);
    aml_name(a, "PBIF");
    aml_byte(a, 0x12);
    aml_open(a);
    aml_byte(a, 13);
    aml_int(a, 0);                                      /* power unit: mW/mWh */
    aml_int(a, 0xFFFFFFFF);                             /* design capacity */
    aml_int(a, 0xFFFFFFFF);                             /* last full charge */
    aml_int(a, 1);                                      /* rechargeable */
    aml_int(a, 0xFFFFFFFF);                             /* design voltage */
    aml_int(a, 0);                                      /* warning */
    aml_int(a, 0);                                      /* low */
    aml_int(a, 1);                                      /* granularity, low to warning */
    aml_int(a, 1);                                      /*   warning to full */
    aml_string(a, "GEMU Battery");
    aml_string(a, "1");
    aml_string(a, "LION");
    aml_string(a, "GEMU");
    aml_close(a);
    aml_method(a, "_BIF", 0);
    aml_store_index(a, "BDCP", "PBIF", 1);
    aml_store_index(a, "BFCC", "PBIF", 2);
    aml_store_index(a, "BVOL", "PBIF", 4);
    aml_store_index(a, "BWRN", "PBIF", 5);
    aml_store_index(a, "BLOW", "PBIF", 6);
    aml_byte(a, 0xA4);
    aml_name(a, "PBIF");
    aml_close(a);
    /* _BST: state, rate, remaining, voltage */
    aml_byte(a, 0x08);
    aml_name(a, "PBST");
    aml_byte(a, 0x12);
    aml_open(a);
    aml_byte(a, 4);
    for (int i = 0; i < 4; i++) aml_int(a, 0);
    aml_close(a);
    aml_method(a, "_BST", 0);
    aml_store_index(a, "BSTS", "PBST", 0);
    aml_store_index(a, "BRAT", "PBST", 1);
    aml_store_index(a, "BREM", "PBST", 2);
    aml_store_index(a, "BVOL", "PBST", 3);
    aml_byte(a, 0xA4);
    aml_name(a, "PBST");
    aml_close(a);
    aml_close(a);                                       /* BAT0 */

    aml_device(a, "ADP0");
    aml_name_string(a, "_HID", "ACPI0003");
    aml_pcl(a);
    aml_method_return(a, "_PSR", "BPSR");
    aml_close(a);                                       /* ADP0 */
}

/* The DSDT's body: the processors, the PCI root bridge with its windows
 * and interrupt routing, and the legacy devices on it. */
static void dsdt_body(GemuEfi *e, Aml *a) {
    const GemuEfiHardware *hw = &e->p.hw;
    uint8_t r[256];
    unsigned n;

    /* _S5: soft off */
    aml_byte(a, 0x08);
    aml_name(a, "_S5_");
    aml_byte(a, 0x12);
    aml_open(a);
    aml_byte(a, 4);
    for (int i = 0; i < 4; i++) aml_int(a, 0);
    aml_close(a);

    aml_scope(a, "\\_SB_");
    unsigned cpus = hw->cpus ? hw->cpus : 1;
    for (unsigned i = 0; i < cpus && i < 64; i++) {
        char name[5];
        snprintf(name, sizeof name, "CPU%c", i < 10 ? '0' + i : 'A' + i - 10);
        aml_byte(a, 0x5B); aml_byte(a, 0x83);           /* Processor */
        aml_open(a);
        aml_name(a, name);
        aml_byte(a, (uint8_t)i);
        aml_le(a, 0, 4);                                /* no P_BLK */
        aml_byte(a, 0);
        aml_byte(a, 0x14);                              /* Method (_STA) */
        aml_open(a);
        aml_name(a, "_STA");
        aml_byte(a, 0);
        aml_byte(a, 0xA4);                              /* Return */
        aml_int(a, i == 0 ? 0x0F : 0);                  /* only the boot processor runs */
        aml_close(a);
        aml_close(a);
    }

    aml_device(a, "PCI0");
    aml_name_eisa(a, "_HID", "PNP0A03");
    aml_name_int(a, "_SEG", 0);
    aml_name_int(a, "_BBN", 0);
    aml_name_int(a, "_UID", 0);
    n = 0;
    /* WordBusNumber: buses 0-255 */
    static const uint8_t bus[16] = { 0x88, 13, 0, 2, 0x0C, 0, 0, 0, 0, 0, 0xFF, 0, 0, 0, 0, 1 };
    memcpy(r, bus, sizeof bus);
    n += sizeof bus;
    if (hw->pci_io_size) n += res_qword(r + n, 1, 0x0C, 0x03, 0, hw->pci_io_size);
    /* A VGA claims the legacy frame buffer window: without it in the
     * bridge's windows Windows can't give the PCI VGA its resources (Code
     * 12) and falls back to the 16-colour VgaSave driver. */
    if (hw->pci_vga_window) n += res_qword(r + n, 0, 0x0C, 0x01, 0xA0000, 0x20000);
    if (hw->pci_mem_size) n += res_qword(r + n, 0, 0x0C, 0x01, hw->pci_mem_base, hw->pci_mem_size);
    aml_crs(a, r, n);
    /* _PRT: device d's INTA-D to GSI pci_gsi + (d + pin) % 4 */
    aml_byte(a, 0x08);
    aml_name(a, "_PRT");
    aml_byte(a, 0x12);
    aml_open(a);
    unsigned slots = hw->pci_slots > 32 ? 32 : hw->pci_slots;
    aml_byte(a, (uint8_t)(slots * 4));
    for (unsigned d = 0; d < slots; d++)
        for (unsigned pin = 0; pin < 4; pin++) {
            aml_byte(a, 0x12);
            aml_open(a);
            aml_byte(a, 4);
            aml_int(a, (uint64_t)d << 16 | 0xFFFF);
            aml_int(a, pin);
            aml_int(a, 0);
            aml_int(a, hw->pci_gsi + (d + pin) % 4);
            aml_close(a);
        }
    aml_close(a);

    if (hw->uart) {
        aml_device(a, "UAR0");
        aml_name_eisa(a, "_HID", "PNP0501");
        aml_name_int(a, "_UID", 0);
        n = res_qword(r, 0, 0x0D, 0x01, hw->uart, 8);
        n += res_irq(r + n, hw->uart_irq);
        aml_crs(a, r, n);
        aml_close(a);
    }
    if (hw->ps2) {
        aml_device(a, "PS2K");
        aml_name_eisa(a, "_HID", "PNP0303");
        n = res_io(r, 0x60);
        n += res_io(r + n, 0x64);
        n += res_irq(r + n, 1);
        aml_crs(a, r, n);
        aml_close(a);
    }
    if (hw->ps2 && hw->ps2_mouse) {             /* as a BIOS lists only a mouse it found */
        aml_device(a, "PS2M");
        aml_name_eisa(a, "_HID", "PNP0F13");
        n = res_irq(r, 12);
        aml_crs(a, r, n);
        aml_close(a);
    }
    aml_close(a);                                       /* PCI0 */
    if (hw->battery_port && hw->gpe0_port)
        battery_aml(a, hw->battery_port);
    aml_close(a);                                       /* \_SB */

    /* GPE 0: the battery's events, as the Notify()s they stand for (an
     * edge: the OS clears the status before it runs _E00). */
    if (hw->battery_port && hw->gpe0_port) {
        aml_scope(a, "\\_GPE");
        aml_method(a, "_E00", 0);
        aml_byte(a, 0x70);                              /* Store (BEVT, Local0) */
        aml_name(a, "\\_SB_.BEVT");
        aml_byte(a, 0x60);
        aml_byte(a, 0x70);                              /* Store (Local0, BEVT): taken */
        aml_byte(a, 0x60);
        aml_name(a, "\\_SB_.BEVT");
        aml_if_notify(a, 2, "\\_SB_.BAT0", 0x81);      /* inserted or removed */
        aml_if_notify(a, 1, "\\_SB_.BAT0", 0x80);      /* status */
        aml_if_notify(a, 4, "\\_SB_.ADP0", 0x80);      /* AC */
        aml_close(a);
        aml_close(a);
    }
}

/* ── The tables ───────────────────────────────────────────────────────── */

static void put(uint8_t *p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static uint8_t sum8(const uint8_t *p, unsigned n) {
    uint8_t s = 0;
    for (unsigned i = 0; i < n; i++) s = (uint8_t)(s + p[i]);
    return s;
}

static void sdt_header(uint8_t *t, const char *sig, unsigned len, uint8_t rev) {
    memcpy(t, sig, 4);
    put(t + 4, len, 4);
    t[8] = rev;
    memcpy(t + 10, "GEMU  ", 6);
    memcpy(t + 16, "GEMUEFI ", 8);
    put(t + 24, 1, 4);
    memcpy(t + 28, "GEMU", 4);
    put(t + 32, 1, 4);
}
static void sdt_sum(uint8_t *t) {
    unsigned len = (unsigned)(t[4] | t[5] << 8 | t[6] << 16 | (unsigned)t[7] << 24);
    t[9] = 0;
    t[9] = (uint8_t)-sum8(t, len);
}

/* A Generic Address Structure: I/O ports. */
static void gas_io(uint8_t *p, unsigned bits, uint64_t port) {
    p[0] = 1;
    p[1] = (uint8_t)bits;
    put(p + 4, port, 8);
}

/* The tables in one ACPI-reclaim block, FACS in NVS; their RSDP as the
 * ACPI 2.0 and 1.0 configuration tables.  0 if it can't. */
uint64_t efi_acpi_build(GemuEfi *e) {
    const GemuEfiHardware *hw = &e->p.hw;
    if (!hw->io_sapic) return 0;                        /* nothing to describe */
    static Aml a;
    memset(&a, 0, sizeof a);
    dsdt_body(e, &a);
    if (a.full || a.depth) return 0;

    unsigned cpus = hw->cpus ? hw->cpus : 1;
    enum { RSDP = 0, XSDT = 0x40, RSDT = 0x80, FADT = 0xC0, MADT = 0x200, MCFG = 0x400,
           DSDT = 0x480 };
    unsigned madt_len = 44 + 12 * cpus + 16, dsdt_len = 36 + a.n;
    unsigned size = DSDT + dsdt_len;
    if (MADT + madt_len > MCFG) return 0;
    uint64_t base = efi_alloc_fw(e, size, EfiACPIReclaimMemory);
    uint64_t facs = efi_alloc_fw(e, 64, EfiACPIMemoryNVS);
    uint8_t *t = base ? efi_mem(e, base, size) : NULL, *f = facs ? efi_mem(e, facs, 64) : NULL;
    if (!t || !f) return 0;
    memset(t, 0, size);
    memset(f, 0, 64);

    memcpy(f, "FACS", 4);
    put(f + 4, 64, 4);
    f[32] = 1;                                          /* version */

    uint8_t *d = t + DSDT;
    sdt_header(d, "DSDT", dsdt_len, 2);
    memcpy(d + 36, a.b, a.n);
    sdt_sum(d);

    uint8_t *p = t + FADT;
    sdt_header(p, "FACP", 244, 3);
    put(p + 36, facs, 4);
    put(p + 40, base + DSDT, 4);
    p[45] = hw->battery_port ? 2 : 4;                   /* profile: mobile, or enterprise server */
    put(p + 46, hw->sci_irq, 2);
    if (hw->acpi_pm_port) {
        uint16_t pm = hw->acpi_pm_port;
        put(p + 56, pm, 4);                             /* PM1a event */
        put(p + 64, pm + 4u, 4);                        /* PM1a control */
        put(p + 76, pm + 8u, 4);                        /* PM timer */
        p[88] = 4; p[89] = 2; p[91] = 4;
        gas_io(p + 116, 8, pm + 0xCu);                  /* reset register */
        p[128] = hw->reset_value;
        gas_io(p + 148, 32, pm);
        gas_io(p + 172, 16, pm + 4u);
        gas_io(p + 208, 32, pm + 8u);
    }
    if (hw->gpe0_port) {
        put(p + 80, hw->gpe0_port, 4);                  /* GPE0 block */
        p[92] = 4;
        gas_io(p + 220, 32, hw->gpe0_port);
    }
    /* WBINVD, a control-method sleep button, the reset register, and
     * sleeping by SLP_TYP - as the firmware Windows already knows here. */
    put(p + 112, 0x0001 | 0x0020 | (hw->acpi_pm_port ? 0x0400 : 0) | 0x2000, 4);
    put(p + 132, facs, 8);
    put(p + 140, base + DSDT, 8);
    sdt_sum(p);

    p = t + MADT;
    sdt_header(p, "APIC", madt_len, 2);
    put(p + 36, hw->local_sapic, 4);
    uint8_t *m = p + 44;
    for (unsigned i = 0; i < cpus; i++, m += 12) {
        m[0] = 7; m[1] = 12;                            /* local SAPIC */
        m[2] = (uint8_t)i;                              /* processor object */
        m[3] = (uint8_t)i;                              /* its id (eid 0) */
        put(m + 8, i == 0, 4);                          /* enabled: the boot one */
    }
    m[0] = 6; m[1] = 16;                                /* I/O SAPIC */
    put(m + 8, hw->io_sapic, 8);
    sdt_sum(p);

    unsigned n_tables = 2;
    uint64_t tables[3] = { base + FADT, base + MADT, 0 };
    if (hw->pci_ecam) {
        p = t + MCFG;
        sdt_header(p, "MCFG", 60, 1);
        put(p + 44, hw->pci_ecam, 8);
        p[55] = 0xFF;                                   /* buses 0-255 */
        sdt_sum(p);
        tables[n_tables++] = base + MCFG;
    }

    p = t + XSDT;
    sdt_header(p, "XSDT", 36 + 8 * n_tables, 1);
    for (unsigned i = 0; i < n_tables; i++) put(p + 36 + 8 * i, tables[i], 8);
    sdt_sum(p);
    p = t + RSDT;
    sdt_header(p, "RSDT", 36 + 4 * n_tables, 1);
    for (unsigned i = 0; i < n_tables; i++) put(p + 36 + 4 * i, tables[i], 4);
    sdt_sum(p);

    p = t + RSDP;
    memcpy(p, "RSD PTR ", 8);
    memcpy(p + 9, "GEMU  ", 6);
    p[15] = 2;
    put(p + 16, base + RSDT, 4);
    put(p + 20, 36, 4);
    put(p + 24, base + XSDT, 8);
    p[8] = (uint8_t)-sum8(p, 20);
    p[32] = (uint8_t)-sum8(p, 36);
    return base + RSDP;
}

/* ── SMBIOS ───────────────────────────────────────────────────────────── */

typedef struct {
    uint8_t  b[1024];
    unsigned n, count, max;
} Smb;

/* One structure: its formatted part (type, length, handle filled in),
 * then its strings. */
static void smb_add(Smb *s, uint8_t type, uint16_t handle, const uint8_t *body, unsigned len,
                    const char *const *strs, unsigned n_strs) {
    unsigned start = s->n;
    if (s->n + 4 + len + 2 > sizeof s->b) return;
    s->b[s->n++] = type;
    s->b[s->n++] = (uint8_t)(4 + len);
    s->b[s->n++] = (uint8_t)handle;
    s->b[s->n++] = (uint8_t)(handle >> 8);
    memcpy(s->b + s->n, body, len);
    s->n += len;
    for (unsigned i = 0; i < n_strs; i++) {
        size_t l = strlen(strs[i]);
        if (s->n + l + 2 > sizeof s->b) break;
        memcpy(s->b + s->n, strs[i], l + 1);
        s->n += (unsigned)l + 1;
    }
    if (!n_strs) s->b[s->n++] = 0;
    s->b[s->n++] = 0;
    s->count++;
    if (s->n - start > s->max) s->max = s->n - start;
}

uint64_t efi_smbios_build(GemuEfi *e) {
    const GemuEfiHardware *hw = &e->p.hw;
    const char *vendor = hw->vendor ? hw->vendor : "GEMU";
    const char *product = hw->product ? hw->product : (e->p.machine ? e->p.machine : "IA-64");
    const char *cpu = e->p.processor ? e->p.processor : "Itanium";
    uint64_t kb = e->p.ram_size >> 10, mb = e->p.ram_size >> 20;
    static Smb s;
    memset(&s, 0, sizeof s);

    /* 0: the firmware */
    uint8_t b0[20] = { 1, 2, 0x00, 0xE8, 3, 0, 0x08 };     /* characteristics: not given */
    b0[16] = 0; b0[17] = 3;                             /* release 0.3 */
    b0[18] = 0xFF; b0[19] = 0xFF;                       /* no embedded controller */
    const char *s0[] = { vendor, "GEMU EFI " EFI_VERSION, "12/23/2026" };
    smb_add(&s, 0, 0x0000, b0, sizeof b0, s0, 3);
    /* 1: the system */
    uint8_t b1[23] = { 1, 2, 3, 4 };
    b1[20] = 6;                                         /* woken by: power switch */
    b1[21] = 5; b1[22] = 6;                             /* SKU, family */
    const char *s1[] = { vendor, product, "1.0", "0", product, "Virtual Machine" };
    smb_add(&s, 1, 0x0100, b1, sizeof b1, s1, 6);
    /* 3: the enclosure */
    uint8_t b3[18] = { 1, 1, 2, 3, 4, 3, 3, 3, 2 };     /* other; safe; no security */
    const char *s3[] = { vendor, "1.0", "0", "0" };
    smb_add(&s, 3, 0x0300, b3, sizeof b3, s3, 4);
    /* 4: the processor (family 0x82: Itanium) */
    uint8_t b4[38] = { 1, 3, 0x82, 2 };
    b4[12] = 3;                                         /* version string */
    b4[20] = 0x41;                                      /* populated, enabled */
    b4[21] = 1;                                         /* upgrade: other */
    for (int i = 22; i < 28; i++) b4[i] = 0xFF;         /* no cache handles */
    b4[28] = 4; b4[29] = 5; b4[30] = 6;                 /* serial, asset tag, part */
    b4[31] = b4[32] = b4[33] = 1;                       /* cores, enabled, threads */
    b4[34] = 4;                                         /* 64-bit capable */
    b4[36] = 0x82;
    const char *s4[] = { "CPU 0", "Intel", cpu, "0", "0", "0" };
    smb_add(&s, 4, 0x0400, b4, sizeof b4, s4, 6);
    /* 16: the memory array; 17: its one device; 19: where it is */
    uint8_t b16[19] = { 3, 3, 3 };                      /* board, system memory, no ECC */
    put(b16 + 3, kb > 0xFFFFFFFFu ? 0x80000000u : kb, 4);
    b16[7] = 0xFE; b16[8] = 0xFF;                       /* no error information */
    b16[9] = 1;
    smb_add(&s, 16, 0x1000, b16, sizeof b16, NULL, 0);
    uint8_t b17[30] = { 0x00, 0x10, 0xFE, 0xFF, 64, 0, 64, 0 };
    put(b17 + 8, mb < 0x7FFF ? mb : 0x7FFF, 2);
    b17[10] = 9;                                        /* form factor: DIMM */
    b17[12] = 1; b17[13] = 2;                           /* locator strings */
    b17[14] = 7;                                        /* type: RAM */
    b17[15] = 2; b17[16] = 0;                           /* detail: unknown */
    const char *s17[] = { "DIMM 0", "BANK 0" };
    smb_add(&s, 17, 0x1100, b17, sizeof b17, s17, 2);
    uint8_t b19[27] = { 0 };
    put(b19 + 4, kb ? kb - 1 : 0, 4);
    b19[8] = 0x00; b19[9] = 0x10;                       /* the array, 0x1000 */
    b19[10] = 1;
    smb_add(&s, 19, 0x1300, b19, sizeof b19, NULL, 0);
    /* 32: booted without errors; 127: the end */
    uint8_t b32[7] = { 0 };
    smb_add(&s, 32, 0x2000, b32, sizeof b32, NULL, 0);
    static const uint8_t none[1] = { 0 };
    smb_add(&s, 127, 0x7F00, none, 0, NULL, 0);

    uint64_t at = efi_alloc_fw(e, 32 + s.n, EfiRuntimeServicesData);
    uint8_t *p = at ? efi_mem(e, at, 32 + s.n) : NULL;
    if (!p) return 0;
    memset(p, 0, 32);
    memcpy(p + 32, s.b, s.n);
    memcpy(p, "_SM_", 4);
    p[5] = 0x1F;
    p[6] = 2; p[7] = 7;                                 /* SMBIOS 2.7 */
    put(p + 8, s.max, 2);
    memcpy(p + 16, "_DMI_", 5);
    put(p + 22, s.n, 2);
    put(p + 24, at + 32, 4);
    put(p + 28, s.count, 2);
    p[30] = 0x27;
    p[21] = (uint8_t)-sum8(p + 16, 15);
    p[4] = (uint8_t)-sum8(p, 0x1F);
    return at;
}
