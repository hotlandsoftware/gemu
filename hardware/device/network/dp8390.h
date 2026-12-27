#pragma once

/* National Semiconductor DP8390 Network Interface Controller: the Ethernet
 * MAC of the Novell NE1000/NE2000, the 3Com 3C503, the WD8003 and their
 * clones (and, with extensions, the RTL8019/RTL8029).
 *
 * "DS" in the comments is the DP8390D/NS32490D NIC datasheet (National,
 * 1995).
 *
 * The core is the chip alone: its three register pages, the receive buffer
 * ring and remote DMA in the board's local memory, the address filter
 * (physical, broadcast, the 64-bit multicast hash, promiscuous), the
 * interrupt status and mask, the tally counters and loopback.  The board
 * around it supplies:
 *   - its local memory (mem_read/mem_write: the 16-bit local address space,
 *     where the board decodes its RAM and station address PROM);
 *   - the interrupt line (irq);
 *   - time: tx_start says a transmission began and how many byte times it
 *     takes on the wire; the board calls dp8390_tx_done() when that has
 *     passed.  The board also offers received frames to dp8390_receive() at
 *     the pace they arrive (dp8390_rx_running() says whether the receiver is
 *     on);
 *   - the wire (tx), where frames go without their FCS.
 *
 * Dp8390Regs is plain data, the chip's whole state, for a machine to save
 * as raw bytes; the wiring holds host pointers and is set again after a
 * load. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Command register (DS 7.1) */
#define DP8390_CR_STP   0x01    /* stop */
#define DP8390_CR_STA   0x02    /* start */
#define DP8390_CR_TXP   0x04    /* transmit packet */
#define DP8390_CR_RD    0x38    /* remote DMA command: */
#define DP8390_CR_RD_READ  0x08
#define DP8390_CR_RD_WRITE 0x10
#define DP8390_CR_RD_SEND  0x18 /*   send packet */
#define DP8390_CR_RD_ABORT 0x20 /*   abort/complete */
#define DP8390_CR_PS    0xC0    /* page select */

/* Interrupt status / mask (DS 7.2, 7.4) */
#define DP8390_ISR_PRX  0x01    /* packet received */
#define DP8390_ISR_PTX  0x02    /* packet transmitted */
#define DP8390_ISR_RXE  0x04    /* receive error */
#define DP8390_ISR_TXE  0x08    /* transmit error */
#define DP8390_ISR_OVW  0x10    /* receive buffer overwrite warning */
#define DP8390_ISR_CNT  0x20    /* a tally counter's top bit set */
#define DP8390_ISR_RDC  0x40    /* remote DMA complete */
#define DP8390_ISR_RST  0x80    /* reset status (not an interrupt) */

/* Transmit configuration (DS 7.6) */
#define DP8390_TCR_CRC  0x01    /* inhibit the CRC */
#define DP8390_TCR_LB   0x06    /* loopback mode: 0 = normal */

/* Receive configuration (DS 7.7) */
#define DP8390_RCR_SEP  0x01    /* save errored packets */
#define DP8390_RCR_AR   0x02    /* accept runts */
#define DP8390_RCR_AB   0x04    /* accept broadcast */
#define DP8390_RCR_AM   0x08    /* accept multicast (through the hash) */
#define DP8390_RCR_PRO  0x10    /* promiscuous physical */
#define DP8390_RCR_MON  0x20    /* monitor: check, count, don't buffer */

/* Data configuration (DS 7.5) */
#define DP8390_DCR_WTS  0x01    /* word-wide DMA */

/* Status bits: transmit (DS 7.8) and receive (DS 7.9) */
#define DP8390_TSR_PTX  0x01
#define DP8390_RSR_PRX  0x01    /* received intact */
#define DP8390_RSR_MPA  0x10    /* missed packet */
#define DP8390_RSR_PHY  0x20    /* multicast or broadcast */
#define DP8390_RSR_DIS  0x40    /* receiver disabled (monitor mode) */

/* The longest frame the chip sends from the buffer (a jabbering
 * transmit is cut here) and that the receiver keeps, FCS included. */
#define DP8390_MAX_FRAME 1522u

typedef struct {
    uint8_t  cr, isr, imr, dcr, tcr, rcr, tsr, rsr, ncr;
    uint8_t  pstart, pstop, bnry, curr, tpsr;
    uint8_t  par[6], mar[8];
    uint8_t  cntr[3];          /* frame alignment, CRC, missed packet tallies */
    uint8_t  fifo[8];          /* the last bytes through the FIFO (loopback) */
    uint8_t  fifo_pos;         /* next FIFO register read */
    uint8_t  transmitting;     /* a transmission is on the wire */
    uint16_t tbcr, rsar, rbcr;
    uint16_t rnpp;             /* the next packet the send-packet command fetches */
    /* not the chip's: what the board's "info" shows */
    uint32_t frames_out, frames_in, frames_dropped, frames_ignored;
} Dp8390Regs;

typedef struct {
    uint8_t (*mem_read)(void *opaque, uint16_t addr);
    void    (*mem_write)(void *opaque, uint16_t addr, uint8_t v);
    void    (*irq)(void *opaque, bool level);
    /* A transmission of `byte_times` byte times (preamble, frame, FCS and
     * the interframe gap) began: call dp8390_tx_done() when it has passed. */
    void    (*tx_start)(void *opaque, unsigned byte_times);
    /* One frame, without FCS, onto the wire (NULL: nothing is attached). */
    void    (*tx)(void *opaque, const uint8_t *frame, size_t len);
    void    *opaque;
} Dp8390Wiring;

typedef struct {
    Dp8390Regs   r;
    Dp8390Wiring w;
} Dp8390;

/* Power-on: everything cleared, then the reset state. */
void dp8390_init(Dp8390 *c, const Dp8390Wiring *w);
/* The RESET input (the board's reset port): stopped, ISR's RST set,
 * interrupts masked; the address and ring registers keep their values. */
void dp8390_reset(Dp8390 *c);

/* Register reg (0-15) on the page CR selects. */
uint8_t dp8390_read(Dp8390 *c, unsigned reg);
void    dp8390_write(Dp8390 *c, unsigned reg, uint8_t v);
/* The same with no side effects (the monitor). */
uint8_t dp8390_peek(const Dp8390 *c, unsigned reg);

/* One byte of remote DMA through the board's data port: from or to the
 * remote address, which advances (and wraps from PSTOP to PSTART) while the
 * byte count counts down to remote DMA complete. */
uint8_t dp8390_dma_read(Dp8390 *c);
void    dp8390_dma_write(Dp8390 *c, uint8_t v);

/* The transmission tx_start announced has ended. */
void dp8390_tx_done(Dp8390 *c);

/* The receiver is on: started, not stopped, not in loopback. */
bool dp8390_rx_running(const Dp8390 *c);
/* A frame from the wire (no FCS; at least 60 bytes, as the wire pads it):
 * filtered, then stored in the ring with its FCS.  Returns how many byte
 * times it took on the wire (for pacing the next), 0 if it was not offered
 * (the receiver is off). */
unsigned dp8390_receive(Dp8390 *c, const uint8_t *frame, size_t len);

/* The Ethernet FCS of len bytes (CRC-32, as sent: least significant byte
 * first). */
uint32_t dp8390_fcs(const uint8_t *p, size_t len);
/* The multicast hash bit (0-63) of a destination address (DS 11.0). */
unsigned dp8390_hash(const uint8_t addr[6]);
