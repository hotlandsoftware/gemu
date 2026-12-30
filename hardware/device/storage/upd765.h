#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "gemu/drive.h"

/* NEC uPD765 floppy disk controller on the IBM PC diskette adapter:
 * 0x3F2 digital output register (drive select, controller reset, DMA/IRQ
 * enable, motors), 0x3F4 main status register, 0x3F5 data register.
 *
 * Implements the command set PC BIOS and DOS use - specify, sense drive
 * status, recalibrate, seek, sense interrupt status, read data, write data,
 * format track, read ID - with data moved by DMA (channel 2 on the PC) and
 * completion signalled on the interrupt line (IRQ6).  Disk images come from
 * the block layer; geometry is inferred from the image size (160K, 180K,
 * 320K, 360K, 720K, 1.2M, 1.44M).
 *
 * With pio set (the PCjr), SPECIFY's ND bit is honoured: read, write and
 * format then have a real execution phase, the CPU moving each byte through
 * the data register (status EXM, RQM once a byte is due, about every 32 us
 * as at 250 kbit/s) and the command ending at EOT with EN, there being no
 * terminal count.  An overrun (a byte not taken in time) is not modelled:
 * the controller waits. */

typedef struct {
    /* Machine wiring */
    GemuDrive *drive[4];                     /* NULL = no drive in that unit */
    void (*set_irq)(void *ud, bool level);
    /* One DMA cycle: memory -> controller (write/format) or controller ->
     * memory (read).  Return false if DMA isn't ready; *tc = terminal count. */
    bool (*dma_from_mem)(void *ud, uint8_t *val, bool *tc);
    bool (*dma_to_mem)(void *ud, uint8_t val, bool *tc);
    void *ud;

    /* State */
    uint8_t  dor;
    uint8_t  cmd[9];
    int      cmd_len, cmd_need;
    uint8_t  res[7];
    int      res_len, res_pos;
    uint8_t  pcn[4];                         /* present cylinder per drive */
    uint32_t busy;                           /* CPU clocks until the result phase */
    bool     irq_after;                      /* raise IRQ when busy ends */
    bool     irq;
    /* Interrupt status for sense interrupt status (reset/seek/recalibrate) */
    uint8_t  int_st0[4], int_pcn[4];
    int      n_int;

    /* Non-DMA mode (saved only when pio is set: see above) */
    bool     pio;                            /* ND may be used (wiring) */
    bool     nd;                             /* SPECIFY's ND bit */
    uint8_t  xop;                            /* execution phase: 0 none, 1 read, 2 write, 3 format */
    bool     xready;                         /* RQM: a byte is due */
    uint32_t xwait;                          /* CPU clocks until it is */
    uint16_t xpos, xlen;                     /* in xbuf: the sector, or format's 4-byte ID */
    uint8_t  xbuf[512];
    /* C H R N EOT, the head, the drive, MT, ST0, the sectors format has left */
    uint8_t  xC, xH, xR, xN, xeot, xhead, xds, xmt, xst0, xsc;
} Upd765;

void    upd765_reset(Upd765 *f);
uint8_t upd765_read(Upd765 *f, uint16_t port);
void    upd765_write(Upd765 *f, uint16_t port, uint8_t val);
void    upd765_tick(Upd765 *f, uint32_t cpu_clocks);
