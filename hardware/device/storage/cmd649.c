/* CMD PCI-649 IDE controller: see cmd649.h. */
#include "storage/cmd649.h"
#include "bus/pci.h"
#include <string.h>

/* The BARs' fixed bits: I/O space (bit 0) and their sizes - 8 bytes for a
 * task file, 4 for a control block, 16 for the bus-master registers. */
static const uint32_t bar_masks[5] = {
    UINT32_C(0xfffffff8), UINT32_C(0xfffffffc),
    UINT32_C(0xfffffff8), UINT32_C(0xfffffffc),
    UINT32_C(0xfffffff0),
};

/* The channels' interrupt status, live from their INTRQ (reading the
 * device's status clears it): CFR (50h) bit 2 the primary's, ARTTIM23
 * (57h) bit 4 the secondary's, MRDMODE (71h) bits 2/3 both.  HP-UX's
 * interrupt handlers read them to tell whether a channel interrupted. */
static bool chan_intrq(const Cmd649 *c, unsigned ch) {
    return c->channel[ch] && ide_intrq(c->channel[ch]);
}

static uint8_t read8(const Cmd649 *c, unsigned reg) {
    if (reg == 0x50)
        return (uint8_t)((c->cfg[reg] & ~4u) | (chan_intrq(c, 0) ? 4u : 0u));
    if (reg == 0x57)
        return (uint8_t)((c->cfg[reg] & ~0x10u) | (chan_intrq(c, 1) ? 0x10u : 0u));
    if (reg == 0x71)
        return (uint8_t)((c->cfg[reg] & ~0x0Cu) | (chan_intrq(c, 0) ? 4u : 0u) |
                         (chan_intrq(c, 1) ? 8u : 0u));
    if (reg >= 0x24 && reg < 0x28)
        return 0;                               /* BAR5 is unimplemented */
    if (reg >= 0x10 && reg < 0x24) {
        unsigned bar = (reg - 0x10) / 4;
        uint32_t value;
        memcpy(&value, &c->cfg[0x10 + bar * 4], sizeof(value));
        value = (value & bar_masks[bar]) | 1;
        return (uint8_t)(value >> ((reg & 3) * 8));
    }
    return c->cfg[reg];
}

uint32_t cmd649_cfg_read(const Cmd649 *c, unsigned reg, unsigned size) {
    uint32_t v = 0;
    for (unsigned i = 0; i < size && reg + i < sizeof(c->cfg); i++)
        v |= (uint32_t)read8(c, reg + i) << (i * 8);
    return v;
}

void cmd649_cfg_write(Cmd649 *c, unsigned reg, unsigned size, uint32_t val) {
    for (unsigned i = 0; i < size && reg + i < sizeof(c->cfg); i++) {
        unsigned off = reg + i;
        if (off == 9) {                         /* prog-if: the native-mode bits */
            c->cfg[9] = (uint8_t)((c->cfg[9] & ~5u) | ((val >> (i * 8)) & 5u));
            continue;
        }
        if (off < 4 || (off >= 8 && off < 16) || (off >= 0x24 && off < 0x28))
            continue;                           /* read-only */
        uint8_t b = (uint8_t)(val >> (i * 8));
        if (off == 6 || off == 7) {             /* status: its error bits clear on a 1 */
            c->cfg[off] &= (uint8_t)~b;
            continue;
        }
        if (off == 0x50) b &= ~4u;              /* the live interrupt bits */
        if (off == 0x57) b &= ~0x10u;
        if (off == 0x71) b &= ~0x0Cu;
        c->cfg[off] = b;
        if (off >= 0x10 && off < 0x24)
            c->cfg[off] = read8(c, off);        /* keep the fixed bits */
    }
}

void cmd649_reset(Cmd649 *c) {
    memset(c->cfg, 0, sizeof(c->cfg));
    c->cfg[0x00] = 0x95; c->cfg[0x01] = 0x10;   /* vendor 1095h: CMD */
    c->cfg[0x02] = 0x49; c->cfg[0x03] = 0x06;   /* device 0649h */
    c->cfg[0x08] = 0x02;                        /* revision */
    c->cfg[0x09] = 0x8A;                        /* legacy channels, bus master */
    c->cfg[0x0A] = 0x01;                        /* IDE */
    c->cfg[0x0B] = 0x01;                        /* mass storage */
    c->cfg[0x0E] = 0x00;                        /* normal header */
    for (unsigned bar = 0; bar < 5; bar++)
        c->cfg[0x10 + bar * 4] = 1;             /* I/O BAR, unassigned */
    c->cfg[0x3C] = 15;                          /* interrupt line */
    c->cfg[0x3D] = 0x01;                        /* INTA */
    /* CNTRL: primary and secondary channels enabled.  Drivers (Windows'
     * CmdIde among them) check these before creating channel devices. */
    c->cfg[0x51] = 0x0c;
}

void cmd649_init(Cmd649 *c, IdeChannel *primary, IdeChannel *secondary) {
    c->channel[0] = primary;
    c->channel[1] = secondary;
    cmd649_reset(c);
}

static uint32_t bar(const Cmd649 *c, unsigned n) {
    uint32_t v;
    memcpy(&v, &c->cfg[0x10 + n * 4], sizeof v);
    return v & bar_masks[n];
}
static bool native(const Cmd649 *c, unsigned ch) {
    return (c->cfg[9] & (ch ? 4u : 1u)) != 0;
}

bool cmd649_decode(const Cmd649 *c, uint16_t port, unsigned *channel, unsigned *reg) {
    static const uint16_t base[2] = { 0x1F0, 0x170 };
    for (unsigned ch = 0; ch < 2; ch++) {
        if (!c->channel[ch])
            continue;
        /* at its BARs once assigned, while I/O decoding is on, in either
         * mode (HP-UX drives a legacy-mode channel there); at the legacy
         * ports only in legacy mode */
        uint32_t cmd = bar(c, ch * 2), ctl = bar(c, ch * 2 + 1);
        if (c->cfg[4] & 1) {
            if (cmd && port >= cmd && port <= cmd + 7) {
                *channel = ch;
                *reg = port - cmd;
                return true;
            }
            if (ctl && port == ctl + 2) {
                *channel = ch;
                *reg = 8;
                return true;
            }
        }
        if (native(c, ch))
            continue;
        if (port >= base[ch] && port <= base[ch] + 7) {
            *channel = ch;
            *reg = port - base[ch];
            return true;
        }
        if (port == base[ch] + 0x206) {         /* 3F6h, 376h */
            *channel = ch;
            *reg = 8;
            return true;
        }
    }
    return false;
}

bool cmd649_io_read(Cmd649 *c, uint16_t port, unsigned size, uint64_t *val) {
    unsigned ch, reg;
    if (!cmd649_decode(c, port, &ch, &reg))
        return false;
    *val = ide_read(c->channel[ch], reg, size);
    return true;
}

bool cmd649_io_write(Cmd649 *c, uint16_t port, unsigned size, uint64_t val) {
    unsigned ch, reg;
    if (!cmd649_decode(c, port, &ch, &reg))
        return false;
    ide_write(c->channel[ch], reg, val, size);
    return true;
}

static uint32_t pci_cfg_read_op(const void *d, unsigned reg, unsigned size) {
    return cmd649_cfg_read(d, reg, size);
}
/* The channels' assigned BARs, while I/O decoding is on (the legacy ports
 * are the machine's own windows). */
static unsigned pci_windows_op(const void *d, PciWindow *w) {
    const Cmd649 *c = d;
    unsigned n = 0;
    if (!(c->cfg[4] & 1))
        return 0;
    for (unsigned ch = 0; ch < 2; ch++) {
        uint32_t cmd = bar(c, ch * 2), ctl = bar(c, ch * 2 + 1);
        if (cmd) w[n++] = (PciWindow){ .io = true, .base = cmd, .size = 8 };
        if (ctl) w[n++] = (PciWindow){ .io = true, .base = ctl, .size = 4 };
    }
    if (bar(c, 4))
        w[n++] = (PciWindow){ .io = true, .base = bar(c, 4), .size = 16 };
    return n;
}
/* The bus-master block (BAR4): per channel (0 and 8) command, status, PRD
 * pointer.  No DMA engine (the devices don't offer DMA, so drivers move data
 * by PIO); status reports the channel's INTRQ in bit 2 - what an interrupt
 * handler checks (HP-UX's) - with both drives DMA-capable (5, 6) as the
 * firmware leaves them; writes (command, clearing status bits, the PRD
 * pointer) change nothing.  Not state: nothing here is stored. */
static bool bm_access(Cmd649 *c, bool write, uint16_t port, unsigned size, uint64_t *val) {
    uint32_t base = bar(c, 4);
    if (!base || !(c->cfg[4] & 1) || port < base || port + size > base + 16)
        return false;
    if (write)
        return true;
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++) {
        unsigned off = port - base + i, ch = off >> 3;
        uint8_t b = (off & 7) == 2 ? (uint8_t)(0x60u | (chan_intrq(c, ch) ? 4u : 0u)) : 0;
        v |= (uint64_t)b << (8 * i);
    }
    *val = v;
    return true;
}

static bool pci_io_op(void *d, bool write, uint16_t port, unsigned size, uint64_t *val) {
    Cmd649 *c = d;
    if (bm_access(c, write, port, size, val))
        return true;
    if (c->io)
        return c->io(c->io_ud, write, port, size, val);
    return write ? cmd649_io_write(c, port, size, *val) : cmd649_io_read(c, port, size, val);
}
static void pci_cfg_write_op(void *d, unsigned reg, unsigned size, uint32_t val) {
    cmd649_cfg_write(d, reg, size, val);
}
const PciFunctionOps cmd649_pci_ops = {
    .name = "CMD PCI-649", .cfg_read = pci_cfg_read_op, .cfg_write = pci_cfg_write_op,
    .io_access = pci_io_op, .windows = pci_windows_op,
};
