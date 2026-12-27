/* The DP8390 core (hardware/device/network/dp8390.c) on an NE1000-like
 * board: the probe drivers do, the PROM through remote DMA, the receive
 * ring (headers, FCS, wrapping, overflow), the address filter, transmit
 * timing and loopback, the counters and the interrupt line.
 * Run: ninja check-dp8390 */
#include "network/dp8390.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

/* the board: PROM at 0000h (16 bytes, repeated), RAM at 2000h-3FFFh */
static uint8_t prom[16] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56, [14] = 0x57, [15] = 0x57 };
static uint8_t ram[0x2000];
static bool irq;
static unsigned tx_times;
static uint8_t sent[2048];
static size_t sent_len;
static int sent_count;

static uint8_t mem_read(void *o, uint16_t a) {
    (void)o;
    if (a < 0x2000) return prom[a & 15];
    return a < 0x4000 ? ram[a - 0x2000] : 0xFF;
}
static void mem_write(void *o, uint16_t a, uint8_t v) {
    (void)o;
    if (a >= 0x2000 && a < 0x4000) ram[a - 0x2000] = v;
}
static void irq_out(void *o, bool level) { (void)o; irq = level; }
static void tx_start(void *o, unsigned t) { (void)o; tx_times = t; }
static void tx_out(void *o, const uint8_t *f, size_t len) {
    (void)o;
    memcpy(sent, f, len);
    sent_len = len;
    sent_count++;
}

static Dp8390 c;
#define RD(r)    dp8390_read(&c, (r))
#define WR(r, v) dp8390_write(&c, (r), (v))

static void remote(uint16_t addr, uint16_t count, uint8_t cmd) {
    WR(0x08, (uint8_t)addr); WR(0x09, (uint8_t)(addr >> 8));
    WR(0x0A, (uint8_t)count); WR(0x0B, (uint8_t)(count >> 8));
    WR(0x00, cmd);
}

static uint8_t station[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };

static size_t make_frame(uint8_t *f, const uint8_t dst[6], size_t len, uint8_t fill) {
    memcpy(f, dst, 6);
    static const uint8_t src[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
    memcpy(f + 6, src, 6);
    f[12] = 0x08; f[13] = 0x00;
    for (size_t i = 14; i < len; i++) f[i] = (uint8_t)(fill + i);
    return len;
}

/* Read the packet at BNRY+1 the way a driver does; returns its count. */
static unsigned take_packet(uint8_t *hdr, uint8_t *data) {
    uint8_t next = RD(0x03) + 1;
    if (next >= 0x40) next = 0x26;
    remote((uint16_t)(next << 8), 4, 0x0A);
    for (int i = 0; i < 4; i++) hdr[i] = dp8390_dma_read(&c);
    unsigned count = hdr[2] | hdr[3] << 8;
    remote((uint16_t)((next << 8) + 4), (uint16_t)(count - 4), 0x0A);
    for (unsigned i = 0; i < count - 4; i++) data[i] = dp8390_dma_read(&c);
    WR(0x07, DP8390_ISR_RDC);
    uint8_t bnry = hdr[1] - 1;
    if (bnry < 0x26) bnry = 0x3F;
    WR(0x03, bnry);
    return count;
}

int main(void) {
    Dp8390Wiring w = { mem_read, mem_write, irq_out, tx_start, tx_out, NULL };
    dp8390_init(&c, &w);

    /* after reset: stopped, RST set, no interrupt */
    CHECK(RD(0x00) == 0x21 && (RD(0x07) & DP8390_ISR_RST) && !irq);

    /* Linux ne.c's probe: page 1 MAR5 written, page 0 counter 0 reads 0
     * on its second read (the first clears it) */
    c.r.cntr[0] = 5;
    WR(0x00, 0x61);                            /* page 1, stop */
    WR(0x0D, 0xFF);
    CHECK(c.r.mar[5] == 0xFF);
    WR(0x00, 0x21);
    CHECK(RD(0x0D) == 5 && RD(0x0D) == 0);

    /* the PROM: 32 bytes from 0, as byte reads (the NE1000's width) */
    uint8_t sa[32];
    WR(0x0E, 0x48);                            /* DCR: byte-wide */
    remote(0, 32, 0x0A);
    for (int i = 0; i < 32; i++) sa[i] = dp8390_dma_read(&c);
    CHECK(!memcmp(sa, station, 6) && sa[14] == 0x57 && sa[15] == 0x57 && sa[16] == 0x52);
    CHECK(RD(0x07) & DP8390_ISR_RDC);          /* the count ran out */
    WR(0x07, 0xFF);
    CHECK(!(RD(0x07) & DP8390_ISR_RDC) && !(RD(0x07) & DP8390_ISR_RST));  /* (0Ah started it) */

    /* remote write and read back, wrapping from PSTOP to PSTART */
    WR(0x01, 0x26); WR(0x02, 0x40);
    remote(0x3FFE, 4, 0x12);
    for (int i = 0; i < 4; i++) dp8390_dma_write(&c, (uint8_t)(0xA0 + i));
    CHECK(ram[0x1FFE] == 0xA0 && ram[0x1FFF] == 0xA1 && ram[0x0600] == 0xA2 && ram[0x0601] == 0xA3);
    CHECK(RD(0x08) == 0x02 && RD(0x09) == 0x26);   /* CRDA: where it got to */

    /* set the ring up and start, as a driver does */
    WR(0x03, 0x26);                            /* BNRY */
    WR(0x00, 0x61);
    for (int i = 0; i < 6; i++) WR(0x01 + i, station[i]);
    WR(0x07, 0x27);                            /* CURR */
    for (int i = 0; i < 8; i++) WR(0x08 + i, 0);
    WR(0x00, 0x22);                            /* page 0, start */
    WR(0x0C, DP8390_RCR_AB);
    WR(0x0D, 0);
    WR(0x07, 0xFF);
    WR(0x0F, 0x3F);
    CHECK(dp8390_rx_running(&c) && !(RD(0x07) & DP8390_ISR_RST) && !irq);

    /* a frame for this station: header, frame, FCS, interrupt */
    uint8_t f[1600], hdr[4], got[1600];
    size_t n = make_frame(f, station, 100, 1);
    CHECK(dp8390_receive(&c, f, n) == 8 + 100 + 4 + 12);
    CHECK(irq && (RD(0x07) & DP8390_ISR_PRX));
    CHECK(c.r.curr == 0x28);
    unsigned count = take_packet(hdr, got);
    CHECK(hdr[0] == DP8390_RSR_PRX && hdr[1] == 0x28 && count == 4 + 100 + 4);
    CHECK(!memcmp(got, f, 100));
    uint32_t fcs = dp8390_fcs(f, 100);
    CHECK(got[100] == (uint8_t)fcs && got[103] == (uint8_t)(fcs >> 24));
    WR(0x07, DP8390_ISR_PRX);
    CHECK(!irq);

    /* the filter: other stations no; broadcast with AB; multicast through
     * the hash with AM; anything with PRO */
    static const uint8_t other[6] = { 0x02, 0, 0, 0, 0, 9 };
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    static const uint8_t mcast[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
    n = make_frame(f, other, 60, 2);
    dp8390_receive(&c, f, n);
    CHECK(c.r.curr == 0x28 && !(RD(0x07) & DP8390_ISR_PRX));
    n = make_frame(f, bcast, 60, 3);
    dp8390_receive(&c, f, n);
    CHECK(c.r.curr == 0x29);
    count = take_packet(hdr, got);
    CHECK(hdr[0] == (DP8390_RSR_PRX | DP8390_RSR_PHY));
    WR(0x0C, 0);
    dp8390_receive(&c, f, n);                  /* broadcast refused now */
    CHECK(c.r.curr == 0x29);
    n = make_frame(f, mcast, 60, 4);
    WR(0x0C, DP8390_RCR_AM);
    dp8390_receive(&c, f, n);
    CHECK(c.r.curr == 0x29);                   /* its hash bit is clear */
    unsigned h = dp8390_hash(mcast);
    CHECK(h < 64);
    WR(0x00, 0x62);
    WR(0x08 + (h >> 3), (uint8_t)(1u << (h & 7)));
    WR(0x00, 0x22);
    dp8390_receive(&c, f, n);
    CHECK(c.r.curr == 0x2A);
    take_packet(hdr, got);
    n = make_frame(f, other, 60, 5);
    WR(0x0C, DP8390_RCR_PRO);
    dp8390_receive(&c, f, n);
    CHECK(c.r.curr == 0x2B);
    take_packet(hdr, got);
    WR(0x0C, DP8390_RCR_AB);
    WR(0x07, 0xFF);

    /* full-size frames: 6 pages each; the ring (26 pages) wraps */
    for (int k = 0; k < 6; k++) {
        n = make_frame(f, station, 1514, (uint8_t)(0x40 + k));
        dp8390_receive(&c, f, n);
        count = take_packet(hdr, got);
        CHECK(count == 4 + 1514 + 4 && !memcmp(got, f, 1514));
    }
    CHECK(c.r.frames_dropped == 0);

    /* overflow: five back to back with no room for the fifth */
    WR(0x07, 0xFF);
    uint8_t cur0 = c.r.curr;
    for (int k = 0; k < 5; k++) {
        n = make_frame(f, station, 1514, (uint8_t)k);
        dp8390_receive(&c, f, n);
    }
    CHECK((RD(0x07) & DP8390_ISR_OVW) && irq);
    CHECK(c.r.frames_dropped == 1 && c.r.cntr[2] == 1 && (c.r.rsr & DP8390_RSR_MPA));
    CHECK(c.r.curr != cur0);
    for (int k = 0; k < 4; k++) {              /* the four that fitted, in order */
        take_packet(hdr, got);
        make_frame(f, station, 1514, (uint8_t)k);
        CHECK(!memcmp(got, f, 1514));
    }
    CHECK(RD(0x0F) == 1 && RD(0x0F) == 0);     /* missed packets, cleared by the read */
    WR(0x07, 0xFF);

    /* transmit: from TPSR, TBCR bytes, after the wire time */
    n = make_frame(f, other, 60, 6);
    remote(0x2000, (uint16_t)n, 0x12);
    for (size_t i = 0; i < n; i++) dp8390_dma_write(&c, f[i]);
    WR(0x04, 0x20);
    WR(0x05, (uint8_t)n); WR(0x06, 0);
    WR(0x00, 0x26);                            /* start + transmit */
    CHECK(tx_times == 8 + 60 + 4 + 12 && (RD(0x00) & DP8390_CR_TXP));
    CHECK(sent_count == 0 && !(RD(0x07) & DP8390_ISR_PTX));
    dp8390_tx_done(&c);
    CHECK(sent_count == 1 && sent_len == 60 && !memcmp(sent, f, 60));
    CHECK((RD(0x07) & DP8390_ISR_PTX) && RD(0x04) == DP8390_TSR_PTX && !(RD(0x00) & DP8390_CR_TXP));
    CHECK(irq);
    WR(0x07, 0xFF);

    /* loopback: the frame comes back through the FIFO, not the wire or
     * the ring; its last bytes are the FCS */
    WR(0x0D, 0x02);                            /* internal loopback */
    CHECK(!dp8390_rx_running(&c));
    n = make_frame(f, station, 64, 7);
    remote(0x2000, (uint16_t)n, 0x12);
    for (size_t i = 0; i < n; i++) dp8390_dma_write(&c, f[i]);
    WR(0x05, (uint8_t)n);
    uint8_t curr = c.r.curr;
    WR(0x00, 0x26);
    dp8390_tx_done(&c);
    CHECK(sent_count == 1 && c.r.curr == curr);
    CHECK((RD(0x07) & DP8390_ISR_PTX) && (RD(0x0C) & DP8390_RSR_PRX));
    fcs = dp8390_fcs(f, n);
    uint8_t fifo[8];
    for (int i = 0; i < 8; i++) fifo[i] = RD(0x06);
    CHECK(fifo[3] == f[63] && fifo[4] == (uint8_t)fcs && fifo[7] == (uint8_t)(fcs >> 24));
    WR(0x0D, 0x00);
    WR(0x07, 0xFF);

    /* stop: the receiver is off and nothing is offered; reset port */
    WR(0x00, 0x21);
    CHECK(!dp8390_rx_running(&c) && (RD(0x07) & DP8390_ISR_RST));
    CHECK(dp8390_receive(&c, f, 60) == 0);
    WR(0x00, 0x22);
    dp8390_reset(&c);
    CHECK(RD(0x00) == 0x21 && RD(0x07) == DP8390_ISR_RST && !irq && c.r.pstart == 0x26);

    /* the counters interrupt at 128 */
    WR(0x00, 0x22);
    WR(0x0F, DP8390_ISR_CNT);
    c.r.cntr[2] = 127;
    uint8_t cur = c.r.curr;                    /* BNRY just ahead: one page free */
    WR(0x03, (uint8_t)(cur + 1 >= 0x40 ? 0x26 : cur + 1));
    n = make_frame(f, station, 1514, 0);
    dp8390_receive(&c, f, n);
    CHECK(c.r.cntr[2] == 128 && (RD(0x07) & DP8390_ISR_CNT) && irq);

    printf("dp8390: %u checks ok\n", checks);
    return 0;
}
