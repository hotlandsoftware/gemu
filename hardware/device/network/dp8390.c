/* National Semiconductor DP8390 NIC.  See dp8390.h for the scope and the
 * datasheet references. */
#include "dp8390.h"
#include <string.h>

static void update_irq(Dp8390 *c) {
    if (c->w.irq)
        c->w.irq(c->w.opaque, (c->r.isr & c->r.imr & 0x7F) != 0);
}

static unsigned page(const Dp8390 *c) { return c->r.cr >> 6; }

/* ── Power-on and reset ─────────────────────────────────────────────────── */

void dp8390_init(Dp8390 *c, const Dp8390Wiring *w) {
    memset(&c->r, 0, sizeof c->r);
    c->w = *w;
    dp8390_reset(c);
}

void dp8390_reset(Dp8390 *c) {
    /* DS 6.0: the NIC goes offline, ISR's RST is set, the remote DMA is
     * aborted; interrupts are masked and the loopback mode internal */
    c->r.cr = DP8390_CR_STP | DP8390_CR_RD_ABORT;
    c->r.isr = DP8390_ISR_RST;
    c->r.imr = 0;
    c->r.tcr = 0;
    c->r.transmitting = 0;
    update_irq(c);
}

/* ── Tally counters (DS 7.10): count to 192, interrupt from 128 ──────────── */

static void tally(Dp8390 *c, unsigned which) {
    if (c->r.cntr[which] < 192) c->r.cntr[which]++;
    if (c->r.cntr[which] & 0x80) {
        c->r.isr |= DP8390_ISR_CNT;
        update_irq(c);
    }
}

/* ── CRCs ───────────────────────────────────────────────────────────────── */

uint32_t dp8390_fcs(const uint8_t *p, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

unsigned dp8390_hash(const uint8_t addr[6]) {
    /* the CRC the receiver works out as the address shifts in, bit 0 of
     * each byte first; its top six bits index the 64 multicast bits */
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 6; i++) {
        uint8_t b = addr[i];
        for (int k = 0; k < 8; k++, b >>= 1) {
            uint32_t carry = (crc >> 31) ^ (b & 1u);
            crc <<= 1;
            if (carry) crc ^= 0x04C11DB7u;
        }
    }
    return crc >> 26;
}

/* ── The address filter (DS 4.1) ────────────────────────────────────────── */

/* 0 if the frame isn't for this station, else the RSR's PRX (and PHY for a
 * multicast or broadcast). */
static uint8_t address_match(const Dp8390 *c, const uint8_t *d) {
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    if (!memcmp(d, bcast, 6))
        return (c->r.rcr & DP8390_RCR_AB) ? DP8390_RSR_PRX | DP8390_RSR_PHY : 0;
    if (d[0] & 1) {
        unsigned h = dp8390_hash(d);
        bool hit = (c->r.rcr & DP8390_RCR_AM) && (c->r.mar[h >> 3] >> (h & 7) & 1);
        return hit ? DP8390_RSR_PRX | DP8390_RSR_PHY : 0;
    }
    if ((c->r.rcr & DP8390_RCR_PRO) || !memcmp(d, c->r.par, 6))
        return DP8390_RSR_PRX;
    return 0;
}

/* ── Remote DMA (DS 10.0) ───────────────────────────────────────────────── */

static void rdma_advance(Dp8390 *c) {
    c->r.rsar++;
    if (c->r.pstop && c->r.rsar == (uint16_t)(c->r.pstop << 8))
        c->r.rsar = (uint16_t)(c->r.pstart << 8);
    if (c->r.rbcr && --c->r.rbcr == 0) {
        c->r.isr |= DP8390_ISR_RDC;
        update_irq(c);
    }
}

uint8_t dp8390_dma_read(Dp8390 *c) {
    uint8_t v = c->w.mem_read(c->w.opaque, c->r.rsar);
    rdma_advance(c);
    return v;
}

void dp8390_dma_write(Dp8390 *c, uint8_t v) {
    c->w.mem_write(c->w.opaque, c->r.rsar, v);
    rdma_advance(c);
}

/* ── Transmit (DS 9.0) ──────────────────────────────────────────────────── */

static void tx_begin(Dp8390 *c) {
    unsigned len = c->r.tbcr < DP8390_MAX_FRAME ? c->r.tbcr : DP8390_MAX_FRAME;
    c->r.transmitting = 1;
    unsigned fcs = (c->r.tcr & DP8390_TCR_CRC) ? 0 : 4;
    unsigned times = 8 + len + fcs + 12;      /* preamble, frame, FCS, gap */
    if (c->w.tx_start)
        c->w.tx_start(c->w.opaque, times);
    else
        dp8390_tx_done(c);
}

void dp8390_tx_done(Dp8390 *c) {
    if (!c->r.transmitting)
        return;
    c->r.transmitting = 0;
    unsigned len = c->r.tbcr < DP8390_MAX_FRAME ? c->r.tbcr : DP8390_MAX_FRAME;
    uint8_t frame[DP8390_MAX_FRAME + 4];
    uint16_t a = (uint16_t)(c->r.tpsr << 8);
    for (unsigned i = 0; i < len; i++)
        frame[i] = c->w.mem_read(c->w.opaque, (uint16_t)(a + i));
    if (c->r.tcr & DP8390_TCR_LB) {
        /* loopback (DS 12.0): the frame comes back through the receiver
         * into the FIFO, not the ring; the RSR says whether its address
         * would have been taken */
        unsigned n = len;
        if (!(c->r.tcr & DP8390_TCR_CRC)) {
            uint32_t f = dp8390_fcs(frame, len);
            for (int i = 0; i < 4; i++) frame[n++] = (uint8_t)(f >> (8 * i));
        }
        for (unsigned i = 0; i < 8; i++)
            c->r.fifo[i] = n >= 8 ? frame[n - 8 + i] : (i < n ? frame[i] : 0);
        c->r.fifo_pos = 0;
        c->r.rsr = len >= 6 ? address_match(c, frame) : 0;
    } else {
        if (c->w.tx) c->w.tx(c->w.opaque, frame, len);
        c->r.frames_out++;
    }
    c->r.tsr = DP8390_TSR_PTX;
    c->r.ncr = 0;
    c->r.cr &= (uint8_t)~DP8390_CR_TXP;
    c->r.isr |= DP8390_ISR_PTX;
    update_irq(c);
}

/* ── Receive (DS 8.0) ───────────────────────────────────────────────────── */

bool dp8390_rx_running(const Dp8390 *c) {
    return (c->r.cr & (DP8390_CR_STA | DP8390_CR_STP)) == DP8390_CR_STA &&
           !(c->r.tcr & DP8390_TCR_LB);
}

unsigned dp8390_receive(Dp8390 *c, const uint8_t *frame, size_t len) {
    if (!dp8390_rx_running(c))
        return 0;
    unsigned times = 8 + (unsigned)len + 4 + 12;
    if (len < 14 || len + 4 > DP8390_MAX_FRAME)
        return times;                          /* not a frame the receiver keeps */
    uint8_t rsr = address_match(c, frame);
    if (!rsr)
        return times;
    if (c->r.rcr & DP8390_RCR_MON) {           /* checked and counted, not kept */
        c->r.rsr = rsr | DP8390_RSR_DIS;
        return times;
    }
    /* the header's byte count covers itself, the frame and the FCS (DS 8.2) */
    unsigned count = 4 + (unsigned)len + 4;
    unsigned pages = (count + 255) / 256;
    unsigned start = c->r.pstart, stop = c->r.pstop;
    if (stop <= start || c->r.curr < start || c->r.curr >= stop) {
        c->r.frames_dropped++;                 /* no ring set up */
        return times;
    }
    unsigned ring = stop - start;
    unsigned free = c->r.curr < c->r.bnry ? (unsigned)(c->r.bnry - c->r.curr)
                                          : ring - (unsigned)(c->r.curr - c->r.bnry);
    if (pages >= free) {
        /* the ring is full: the frame is lost (DS 8.3) */
        c->r.rsr = DP8390_RSR_MPA;
        c->r.isr |= DP8390_ISR_OVW;
        c->r.frames_dropped++;
        tally(c, 2);
        update_irq(c);
        return times;
    }
    unsigned next = c->r.curr + pages;
    if (next >= stop) next = start + (next - stop);
    uint16_t hdr = (uint16_t)(c->r.curr << 8);
    c->w.mem_write(c->w.opaque, hdr, rsr);
    c->w.mem_write(c->w.opaque, (uint16_t)(hdr + 1), (uint8_t)next);
    c->w.mem_write(c->w.opaque, (uint16_t)(hdr + 2), (uint8_t)count);
    c->w.mem_write(c->w.opaque, (uint16_t)(hdr + 3), (uint8_t)(count >> 8));
    uint32_t fcs = dp8390_fcs(frame, len);
    uint32_t a = hdr + 4u;
    for (unsigned i = 0; i < count - 4; i++) {
        uint8_t b = i < len ? frame[i] : (uint8_t)(fcs >> (8 * (i - len)));
        if (a >= stop << 8) a = start << 8;
        c->w.mem_write(c->w.opaque, (uint16_t)a, b);
        a++;
    }
    c->r.curr = (uint8_t)next;
    c->r.rsr = rsr;
    c->r.frames_in++;
    c->r.isr |= DP8390_ISR_PRX;
    update_irq(c);
    return times;
}

/* ── Registers (DS 7.0) ─────────────────────────────────────────────────── */

static void write_cr(Dp8390 *c, uint8_t v) {
    uint8_t old = c->r.cr;
    if (!(v & (DP8390_CR_STA | DP8390_CR_STP)))
        v |= old & (DP8390_CR_STA | DP8390_CR_STP);
    if (v & DP8390_CR_STP)
        v &= (uint8_t)~DP8390_CR_STA;
    bool start_tx = (v & DP8390_CR_TXP) && (v & DP8390_CR_STA) && !c->r.transmitting;
    c->r.cr = (uint8_t)((v & ~DP8390_CR_TXP) | (c->r.transmitting || start_tx ? DP8390_CR_TXP : 0));
    if (v & DP8390_CR_STP)
        c->r.isr |= DP8390_ISR_RST;
    else
        c->r.isr &= (uint8_t)~DP8390_ISR_RST;
    switch (v & DP8390_CR_RD) {
    case DP8390_CR_RD_READ:
    case DP8390_CR_RD_WRITE:
        if (!c->r.rbcr) c->r.isr |= DP8390_ISR_RDC;
        break;
    case DP8390_CR_RD_SEND: {
        /* the packet at BNRY, header and all; the next packet after it */
        uint16_t a = (uint16_t)(c->r.bnry << 8);
        c->r.rsar = a;
        c->r.rbcr = (uint16_t)(c->w.mem_read(c->w.opaque, (uint16_t)(a + 2)) |
                               c->w.mem_read(c->w.opaque, (uint16_t)(a + 3)) << 8);
        c->r.rnpp = c->w.mem_read(c->w.opaque, (uint16_t)(a + 1));
        break;
    }
    }
    update_irq(c);
    if (start_tx)
        tx_begin(c);
}

static uint8_t read_reg(Dp8390 *c, unsigned reg, bool peek) {
    reg &= 15;
    if (reg == 0)
        return c->r.cr;
    switch (page(c)) {
    case 0:
        switch (reg) {
        case 0x01: return 0;                   /* CLDA0: the local DMA address */
        case 0x02: return c->r.curr;           /* CLDA1 */
        case 0x03: return c->r.bnry;
        case 0x04: return c->r.tsr;
        case 0x05: return c->r.ncr;
        case 0x06: {
            uint8_t v = c->r.fifo[c->r.fifo_pos & 7];
            if (!peek) c->r.fifo_pos++;
            return v;
        }
        case 0x07: return c->r.isr;
        case 0x08: return (uint8_t)c->r.rsar;  /* CRDA0 */
        case 0x09: return (uint8_t)(c->r.rsar >> 8);
        case 0x0C: return c->r.rsr;
        case 0x0D: case 0x0E: case 0x0F: {     /* tallies: cleared by the read */
            uint8_t v = c->r.cntr[reg - 0x0D];
            if (!peek) c->r.cntr[reg - 0x0D] = 0;
            return v;
        }
        default:   return 0xFF;                /* 0Ah-0Bh: reserved */
        }
    case 1:
        if (reg <= 6) return c->r.par[reg - 1];
        if (reg == 7) return c->r.curr;
        return c->r.mar[reg - 8];
    case 2:
        switch (reg) {
        case 0x01: return c->r.pstart;
        case 0x02: return c->r.pstop;
        case 0x03: return (uint8_t)c->r.rnpp;
        case 0x04: return c->r.tpsr;
        case 0x05: return c->r.curr;           /* LNPP */
        case 0x06: return c->r.curr;           /* address counter, upper */
        case 0x07: return 0;                   /* ... lower */
        case 0x0C: return c->r.rcr;
        case 0x0D: return c->r.tcr;
        case 0x0E: return c->r.dcr;
        case 0x0F: return c->r.imr;
        default:   return 0xFF;
        }
    default:
        return 0xFF;                           /* page 3: not the DP8390's */
    }
}

uint8_t dp8390_read(Dp8390 *c, unsigned reg) { return read_reg(c, reg, false); }
uint8_t dp8390_peek(const Dp8390 *c, unsigned reg) { return read_reg((Dp8390 *)c, reg, true); }

void dp8390_write(Dp8390 *c, unsigned reg, uint8_t v) {
    reg &= 15;
    if (reg == 0) {
        write_cr(c, v);
        return;
    }
    switch (page(c)) {
    case 0:
        switch (reg) {
        case 0x01: c->r.pstart = v; break;
        case 0x02: c->r.pstop = v; break;
        case 0x03: c->r.bnry = v; break;
        case 0x04: c->r.tpsr = v; break;
        case 0x05: c->r.tbcr = (uint16_t)((c->r.tbcr & 0xFF00) | v); break;
        case 0x06: c->r.tbcr = (uint16_t)((c->r.tbcr & 0x00FF) | v << 8); break;
        case 0x07: c->r.isr &= (uint8_t)~(v & 0x7F); update_irq(c); break;
        case 0x08: c->r.rsar = (uint16_t)((c->r.rsar & 0xFF00) | v); break;
        case 0x09: c->r.rsar = (uint16_t)((c->r.rsar & 0x00FF) | v << 8); break;
        case 0x0A: c->r.rbcr = (uint16_t)((c->r.rbcr & 0xFF00) | v); break;
        case 0x0B: c->r.rbcr = (uint16_t)((c->r.rbcr & 0x00FF) | v << 8); break;
        case 0x0C: c->r.rcr = v & 0x3F; break;
        case 0x0D: c->r.tcr = v & 0x1F; break;
        case 0x0E: c->r.dcr = v & 0x7F; break;
        case 0x0F: c->r.imr = v & 0x7F; update_irq(c); break;
        }
        break;
    case 1:
        if (reg <= 6) c->r.par[reg - 1] = v;
        else if (reg == 7) c->r.curr = v;
        else c->r.mar[reg - 8] = v;
        break;
    case 2:
        if (reg == 0x03) c->r.rnpp = v;        /* the rest: diagnostics, not kept */
        break;
    default:
        break;
    }
}
