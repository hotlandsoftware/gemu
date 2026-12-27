/* GEMU EFI's PCI I/O protocol (EFI 1.10's EFI_PCI_IO_PROTOCOL): a handle
 * for each function on bus 0, with the protocol and the function's device
 * path, PciRoot(0)/Pci(dev,fn).  OS loaders that find their devices this
 * way rather than by ACPI and the ECAM window see what is there.
 *
 * Each protocol block is boot services data:
 *   +0    PollMem PollIo Mem.Read Mem.Write Io.Read Io.Write Pci.Read
 *         Pci.Write CopyMem Map Unmap AllocateBuffer FreeBuffer Flush
 *         GetLocation Attributes GetBarAttributes SetBarAttributes
 *   +144  RomSize, RomImage (0: no option ROM image is kept)
 *   +160  the firmware's own: "PCIO", then bus, device, function
 * so a call finds its function from This.  The BARs are read from the
 * function's configuration space at each call: the OS may move them.
 * DMA is to and from RAM as it is (Map hands back the host address). */
#include "efi_priv.h"

#include <string.h>

#define PCIIO_ROM_SIZE 144u
#define PCIIO_PRIV     160u
#define PCIIO_SIZE     168u
#define PCIIO_MAGIC    0x4F494350u                  /* "PCIO" */
#define PCIIO_FNS      18u

#define EFI_TIMEOUT    EFI_ERR(18)

/* EFI_PCI_IO_PROTOCOL_ATTRIBUTE_*: what the command register enables */
#define ATTR_IO         UINT64_C(0x0100)
#define ATTR_MEMORY     UINT64_C(0x0200)
#define ATTR_BUS_MASTER UINT64_C(0x0400)

static const uint8_t guid_pci_io[16] =                /* 4cf5b200-68b8-4ca5-9eec-b23e3f50029a */
    { 0x00, 0xb2, 0xf5, 0x4c, 0xb8, 0x68, 0xa5, 0x4c,
      0x9e, 0xec, 0xb2, 0x3e, 0x3f, 0x50, 0x02, 0x9a };

typedef struct {
    unsigned bus, dev, fn;
} PciLoc;

static bool have_bus(const GemuEfi *e) {
    return e->p.bus_read && e->p.bus_write && e->p.hw.pci_ecam;
}

static uint64_t ecam(const GemuEfi *e, const PciLoc *l, unsigned off) {
    return e->p.hw.pci_ecam + ((uint64_t)l->bus << 20) + ((uint64_t)l->dev << 15) +
           ((uint64_t)l->fn << 12) + off;
}

static uint32_t cfg_rd(GemuEfi *e, const PciLoc *l, unsigned off, unsigned size) {
    return (uint32_t)e->p.bus_read(e->p.ud, ecam(e, l, off), size);
}

static void cfg_wr(GemuEfi *e, const PciLoc *l, unsigned off, uint32_t v, unsigned size) {
    e->p.bus_write(e->p.ud, ecam(e, l, off), v, size);
}

/* The function a call's This is, or false (not one of ours). */
static bool loc_of(GemuEfi *e, uint64_t this, PciLoc *l) {
    this = EFI_PHYS(this);
    if (!have_bus(e) || !efi_mem_ok(e, this, PCIIO_SIZE) ||
        efi_rd(e, this + PCIIO_PRIV, 4) != PCIIO_MAGIC)
        return false;
    l->bus = (unsigned)efi_rd(e, this + PCIIO_PRIV + 4, 1);
    l->dev = (unsigned)efi_rd(e, this + PCIIO_PRIV + 5, 1);
    l->fn = (unsigned)efi_rd(e, this + PCIIO_PRIV + 6, 1);
    return true;
}

/* BAR `i` as programmed: its base, its size (from the all-ones probe,
 * the register put back after) and whether it is I/O.  False if there is
 * no such BAR. */
static bool bar_of(GemuEfi *e, const PciLoc *l, unsigned i, uint64_t *base, uint64_t *size,
                   bool *io, bool *prefetch) {
    if (i > 5) return false;
    unsigned off = 0x10 + 4 * i;
    uint32_t lo = cfg_rd(e, l, off, 4);
    cfg_wr(e, l, off, 0xFFFFFFFFu, 4);
    uint32_t mask = cfg_rd(e, l, off, 4);
    cfg_wr(e, l, off, lo, 4);
    if (!mask || mask == 0xFFFFFFFFu) return false;
    *io = lo & 1;
    *prefetch = !*io && (lo & 8);
    if (*io) {
        *base = lo & ~UINT32_C(3);
        *size = (uint32_t)~(mask & ~UINT32_C(3)) + 1u;
        *size &= 0xFFFF;
        if (!*size) *size = 0x10000;
        return true;
    }
    uint64_t hi_mask = 0xFFFFFFFFu, hi = 0;
    if (((lo >> 1) & 3) == 2) {                        /* 64-bit: i and i + 1 */
        if (i == 5) return false;
        hi = cfg_rd(e, l, off + 4, 4);
        cfg_wr(e, l, off + 4, 0xFFFFFFFFu, 4);
        hi_mask = cfg_rd(e, l, off + 4, 4);
        cfg_wr(e, l, off + 4, (uint32_t)hi, 4);
    } else {
        hi_mask = 0xFFFFFFFFu;
    }
    *base = (hi << 32) | (lo & ~UINT32_C(0xF));
    *size = ~((hi_mask << 32) | (mask & ~UINT32_C(0xF))) + 1;
    return true;
}

static unsigned width_bytes(uint64_t width) {
    return 1u << (width & 3);
}

/* An access's buffer, `count` items of `n` bytes (one, for a Fill). */
static bool buf_ok(GemuEfi *e, uint64_t buf, uint64_t width, uint64_t count) {
    unsigned n = width_bytes(width);
    if (!count) return true;
    if (count > 0x10000000u) return false;
    return efi_mem_ok(e, buf, width >= 8 ? n : count * n);
}

enum { SPACE_MEM, SPACE_IO, SPACE_CFG };

static uint64_t space_rd(GemuEfi *e, int space, uint64_t a, unsigned n, const PciLoc *l) {
    switch (space) {
    case SPACE_MEM: return e->p.bus_read(e->p.ud, a, n);
    case SPACE_IO:  return e->p.io_read ? e->p.io_read(e->p.ud, (uint16_t)a, n)
                                        : (n == 8 ? ~UINT64_C(0) : (UINT64_C(1) << 8 * n) - 1);
    default:        return cfg_rd(e, l, (unsigned)a, n);
    }
}

static void space_wr(GemuEfi *e, int space, uint64_t a, uint64_t v, unsigned n,
                     const PciLoc *l) {
    switch (space) {
    case SPACE_MEM: e->p.bus_write(e->p.ud, a, v, n); break;
    case SPACE_IO:  if (e->p.io_write) e->p.io_write(e->p.ud, (uint16_t)a, v, n); break;
    default:        cfg_wr(e, l, (unsigned)a, (uint32_t)v, n); break;
    }
}

/* `count` accesses of a width (0-3 Uint8..Uint64, 4-7 the same as a FIFO
 * - the address stays - and 8-11 as a Fill - the buffer's first item
 * each time) from `at`. */
static void transfer(GemuEfi *e, int space, bool write, uint64_t width, uint64_t at,
                     uint64_t count, uint64_t buf, const PciLoc *l) {
    unsigned n = width_bytes(width);
    bool fifo = width >= 4 && width < 8, fill = width >= 8;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t a = at + (fifo ? 0 : i * n), b = buf + (fill ? 0 : i * n);
        if (write)
            space_wr(e, space, a, efi_rd(e, b, n), n, l);
        else
            efi_wr(e, b, space_rd(e, space, a, n, l), n);
    }
}

/* Mem.Read/Write, Io.Read/Write: This, Width, BarIndex, Offset, Count,
 * Buffer. */
static void bar_access(GemuEfi *e, EfiCall *c, bool want_io, bool write) {
    PciLoc l;
    uint64_t width = c->a[1], bar = c->a[2] & 0xFF, off = c->a[3], count = c->a[4],
             buf = c->a[5];
    uint64_t base, size;
    bool io, pf;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || width > 11 || (want_io && (width & 3) == 3) ||
        !buf_ok(e, buf, width, count))
        return;
    if (!bar_of(e, &l, (unsigned)bar, &base, &size, &io, &pf) || io != want_io) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    unsigned n = width_bytes(width);
    uint64_t span = width >= 4 && width < 8 ? n : count * n;
    if (count && (off > size || span > size - off)) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    transfer(e, io ? SPACE_IO : SPACE_MEM, write, width, base + off, count, buf, &l);
    c->status = EFI_SUCCESS;
}

void pci_mem_read(GemuEfi *e, EfiCall *c)  { bar_access(e, c, false, false); }
void pci_mem_write(GemuEfi *e, EfiCall *c) { bar_access(e, c, false, true); }
void pci_io_read(GemuEfi *e, EfiCall *c)   { bar_access(e, c, true, false); }
void pci_io_write(GemuEfi *e, EfiCall *c)  { bar_access(e, c, true, true); }

/* Pci.Read/Write: This, Width, Offset (into the 256 bytes), Count, Buffer. */
static void cfg_access(GemuEfi *e, EfiCall *c, bool write) {
    PciLoc l;
    uint64_t width = c->a[1], off = c->a[2] & 0xFFFFFFFFu, count = c->a[3], buf = c->a[4];
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || width > 11 || (width & 3) == 3 ||
        !buf_ok(e, buf, width, count))
        return;
    unsigned n = width_bytes(width);
    uint64_t span = width >= 4 && width < 8 ? n : count * n;
    if (count && (off >= 0x100 || span > 0x100 - off || (off & (n - 1)))) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    transfer(e, SPACE_CFG, write, width, off, count, buf, &l);
    c->status = EFI_SUCCESS;
}

void pci_cfg_read(GemuEfi *e, EfiCall *c)  { cfg_access(e, c, false); }
void pci_cfg_write(GemuEfi *e, EfiCall *c) { cfg_access(e, c, true); }

/* PollMem/PollIo: This, Width, BarIndex, Offset, Mask, Value, Delay,
 * Result.  The devices don't change while the firmware waits, so one
 * look decides: a match, or (with a Delay) EFI_TIMEOUT. */
static void poll(GemuEfi *e, EfiCall *c, bool want_io) {
    PciLoc l;
    uint64_t width = c->a[1], bar = c->a[2] & 0xFF, off = c->a[3], mask = c->a[4],
             value = c->a[5], delay = c->a[6], result = c->a[7];
    uint64_t base, size;
    bool io, pf;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || width > 3 || !efi_mem_ok(e, result, 8)) return;
    if (!bar_of(e, &l, (unsigned)bar, &base, &size, &io, &pf) || io != want_io ||
        off > size || width_bytes(width) > size - off) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    uint64_t v = space_rd(e, io ? SPACE_IO : SPACE_MEM, base + off, width_bytes(width), &l);
    efi_wr(e, result, v, 8);
    c->status = !delay || (v & mask) == value ? EFI_SUCCESS : EFI_TIMEOUT;
}

void pci_poll_mem(GemuEfi *e, EfiCall *c) { poll(e, c, false); }
void pci_poll_io(GemuEfi *e, EfiCall *c)  { poll(e, c, true); }

/* CopyMem: This, Width, DestBarIndex, DestOffset, SrcBarIndex, SrcOffset,
 * Count - memory BARs, the regions may overlap. */
void pci_copy_mem(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    uint64_t width = c->a[1], count = c->a[6];
    uint64_t db, ds, sb, ss;
    bool dio, sio, pf;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || width > 3) return;
    if (!bar_of(e, &l, (unsigned)(c->a[2] & 0xFF), &db, &ds, &dio, &pf) ||
        !bar_of(e, &l, (unsigned)(c->a[4] & 0xFF), &sb, &ss, &sio, &pf) || dio || sio) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    unsigned n = width_bytes(width);
    uint64_t doff = c->a[3], soff = c->a[5];
    if (count > 0x10000000u || doff > ds || soff > ss || count * n > ds - doff ||
        count * n > ss - soff) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    uint64_t d = db + doff, s = sb + soff;
    bool down = d > s && d < s + count * n;            /* overlapping: from the end */
    for (uint64_t i = 0; i < count; i++) {
        uint64_t k = down ? count - 1 - i : i;
        e->p.bus_write(e->p.ud, d + k * n, e->p.bus_read(e->p.ud, s + k * n, n), n);
    }
    c->status = EFI_SUCCESS;
}

/* Map: This, Operation, HostAddress, *NumberOfBytes, *DeviceAddress,
 * *Mapping.  The devices see RAM where the processor does. */
void pci_map(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || c->a[1] > 2 || !efi_mem_ok(e, c->a[3], 8) ||
        !efi_mem_ok(e, c->a[4], 8) || !efi_mem_ok(e, c->a[5], 8))
        return;
    uint64_t host = EFI_PHYS(c->a[2]);
    efi_wr(e, c->a[4], host, 8);
    efi_wr(e, c->a[5], host ? host : 1, 8);             /* not NULL */
    c->status = EFI_SUCCESS;
}

/* AllocateBuffer: This, Type (AllocateAnyPages), MemoryType, Pages,
 * *HostAddress, Attributes - below 4 GiB, for 32-bit devices. */
void pci_allocate_buffer(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || !efi_mem_ok(e, c->a[4], 8)) return;
    if (c->a[1] != 0) { c->status = EFI_UNSUPPORTED; return; }
    if (c->a[2] != EfiBootServicesData && c->a[2] != EfiRuntimeServicesData) return;
    uint64_t a = efi_alloc_pages(e, EFI_ALLOC_MAX, (uint32_t)c->a[2], c->a[3],
                                 UINT64_C(0xFFFFFFFF));
    if (!a) { c->status = EFI_OUT_OF_RESOURCES; return; }
    efi_wr(e, c->a[4], a, 8);
    c->status = EFI_SUCCESS;
}

/* FreeBuffer: This, Pages, HostAddress. */
void pci_free_buffer(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l)) return;
    c->status = efi_free_pages(e, EFI_PHYS(c->a[2]), c->a[1]) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

/* GetLocation: This, *Segment, *Bus, *Device, *Function (UINTNs). */
void pci_get_location(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l)) return;
    for (unsigned i = 1; i <= 4; i++)
        if (!efi_mem_ok(e, c->a[i], 8)) return;
    efi_wr(e, c->a[1], 0, 8);
    efi_wr(e, c->a[2], l.bus, 8);
    efi_wr(e, c->a[3], l.dev, 8);
    efi_wr(e, c->a[4], l.fn, 8);
    c->status = EFI_SUCCESS;
}

/* Attributes: This, Operation (0 Get, 1 Set, 2 Enable, 3 Disable,
 * 4 Supported), Attributes, *Result - the command register's I/O,
 * memory and bus master enables. */
void pci_attributes(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    uint64_t op = c->a[1], attrs = c->a[2], result = c->a[3];
    const uint64_t all = ATTR_IO | ATTR_MEMORY | ATTR_BUS_MASTER;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || op > 4) return;
    uint32_t cmd = cfg_rd(e, &l, 4, 2);
    uint64_t now = (cmd & 1 ? ATTR_IO : 0) | (cmd & 2 ? ATTR_MEMORY : 0) |
                   (cmd & 4 ? ATTR_BUS_MASTER : 0);
    if (op == 0 || op == 4) {
        if (!efi_mem_ok(e, result, 8)) return;
        efi_wr(e, result, op == 0 ? now : all, 8);
        c->status = EFI_SUCCESS;
        return;
    }
    if (attrs & ~all) { c->status = EFI_UNSUPPORTED; return; }
    uint64_t want = op == 1 ? attrs : op == 2 ? now | attrs : now & ~attrs;
    cmd = (cmd & ~UINT32_C(7)) | (want & ATTR_IO ? 1 : 0) | (want & ATTR_MEMORY ? 2 : 0) |
          (want & ATTR_BUS_MASTER ? 4 : 0);
    cfg_wr(e, &l, 4, cmd, 2);
    c->status = EFI_SUCCESS;
}

/* GetBarAttributes: This, BarIndex, *Supports, **Resources - an ACPI
 * QWORD address space descriptor and the end tag, in pool the caller
 * frees. */
void pci_get_bar_attributes(GemuEfi *e, EfiCall *c) {
    PciLoc l;
    uint64_t base, size;
    bool io, pf;
    c->status = EFI_INVALID_PARAMETER;
    if (!loc_of(e, c->a[0], &l) || (!c->a[2] && !c->a[3])) return;
    if (!bar_of(e, &l, (unsigned)(c->a[1] & 0xFF), &base, &size, &io, &pf)) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    if (c->a[2]) {
        if (!efi_mem_ok(e, c->a[2], 8)) return;
        efi_wr(e, c->a[2], io ? ATTR_IO : ATTR_MEMORY, 8);
    }
    if (c->a[3]) {
        if (!efi_mem_ok(e, c->a[3], 8)) return;
        uint64_t d = efi_alloc_pool(e, EfiBootServicesData, 48);
        if (!d) { c->status = EFI_OUT_OF_RESOURCES; return; }
        uint8_t *m = efi_mem(e, d, 48);
        if (!m) { c->status = EFI_OUT_OF_RESOURCES; return; }
        memset(m, 0, 48);
        m[0] = 0x8A;                                    /* QWORD address space */
        m[1] = 0x2B;
        m[3] = io ? 1 : 0;                              /* I/O : memory */
        m[5] = pf ? 0x06 : 0;                           /* prefetchable */
        uint64_t gran = io ? 0 : (base + size - 1) >> 32 ? 64 : 32;
        uint64_t q[5] = { gran, base, base + size - 1, 0, size };
        for (unsigned i = 0; i < 5; i++)
            for (unsigned b = 0; b < 8; b++) m[6 + 8 * i + b] = (uint8_t)(q[i] >> 8 * b);
        m[46] = 0x79;                                   /* the end tag */
        efi_wr(e, c->a[3], d, 8);
    }
    c->status = EFI_SUCCESS;
}

/* ── The handles ───────────────────────────────────────────────────────── */

static uint64_t device_path(GemuEfi *e, const PciLoc *l) {
    static const uint8_t acpi[12] = { 2, 1, 12, 0, 0xD0, 0x41, 0x03, 0x0A, 0, 0, 0, 0 };
    uint64_t a = efi_alloc_fw(e, 12 + 6 + 4, EfiBootServicesData);
    uint8_t *m = a ? efi_mem(e, a, 22) : NULL;
    if (!m) return 0;
    memcpy(m, acpi, 12);                                /* PciRoot(0): PNP0A03 */
    const uint8_t pci[6] = { 1, 1, 6, 0, (uint8_t)l->fn, (uint8_t)l->dev };
    memcpy(m + 12, pci, 6);
    const uint8_t end[4] = { 0x7F, 0xFF, 4, 0 };
    memcpy(m + 18, end, 4);
    return a;
}

static bool add_function(GemuEfi *e, const PciLoc *l) {
    uint64_t p = efi_alloc_fw(e, PCIIO_SIZE, EfiBootServicesData);
    uint64_t dp = device_path(e, l);
    uint64_t h = p && dp ? efi_new_handle(e) : 0;
    if (!h) return false;
    for (unsigned i = 0; i < PCIIO_FNS; i++)
        efi_wr(e, p + 8 * i, efi_fn(e, EFI_SVC_PciIoPollMem + i), 8);
    efi_wr(e, p + PCIIO_ROM_SIZE, 0, 8);
    efi_wr(e, p + PCIIO_ROM_SIZE + 8, 0, 8);
    efi_wr(e, p + PCIIO_PRIV, PCIIO_MAGIC, 4);
    efi_wr(e, p + PCIIO_PRIV + 4, l->bus, 1);
    efi_wr(e, p + PCIIO_PRIV + 5, l->dev, 1);
    efi_wr(e, p + PCIIO_PRIV + 6, l->fn, 1);
    return efi_install(e, h, efi_guid_device_path, dp) && efi_install(e, h, guid_pci_io, p);
}

bool efi_pci_init(GemuEfi *e) {
    if (!have_bus(e)) return true;
    for (unsigned dev = 0; dev < 32; dev++) {
        for (unsigned fn = 0; fn < 8; fn++) {
            PciLoc l = { 0, dev, fn };
            uint32_t id = cfg_rd(e, &l, 0, 4);
            if ((id & 0xFFFF) == 0xFFFF || (id & 0xFFFF) == 0) {
                if (fn == 0) break;                     /* no device here */
                continue;
            }
            if (!add_function(e, &l)) return false;
            if (fn == 0 && !(cfg_rd(e, &l, 0x0E, 1) & 0x80)) break;   /* single function */
        }
    }
    return true;
}
