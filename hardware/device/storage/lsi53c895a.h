#pragma once
/*
 * LSI Logic (Symbios) 53C895A PCI Ultra2 SCSI controller (1000:0012).
 *
 * Both Windows Server 2003 / XP 64-bit (sym_hi.sys, an inbox driver) and
 * QEMU's ia64-firmware.bin (its SCSI boot path) drive this part, and it
 * is a plain PCI function, so any machine with a PCI bus can carry one.
 *
 * Modelled: the PCI function (BAR0 256-byte I/O registers, BAR1 1 KiB
 * memory registers, BAR2 8 KiB on-chip SCRIPTS RAM, INTA#), the register
 * file and the SCRIPTS processor - block moves in every phase, the I/O
 * instructions (select, disconnect, wait reselect, set/clear), register
 * read/write/read-modify-write, jump/call/return/interrupt with carry,
 * phase and data compares, memory move, load/store, table indirect and
 * 40-bit/64-bit table-indirect addressing, phase-mismatch jumps
 * (CCNTL0.ENPMJ) - SCSI and DMA interrupts, ISTAT SIGP/SEM/ABRT/SRST and
 * SCSI bus reset.  Message out: identify, the queue tags, abort/bus device
 * reset, and SDTR/WDTR/PPR answered with the asked-for (clamped) values.
 *
 * Not modelled: low-level (non-SCRIPTS) SCSI bus control, target mode,
 * timers beyond an immediate general-purpose timer interrupt, parity,
 * disconnection: targets are scsi_target.h's, which finish every command
 * at once, so a connection is never broken and reselection never happens.
 *
 * The SCRIPTS processor runs from register writes (DSP, DCNTL.STD, ISTAT
 * SIGP after WAIT RESELECT) for at most LSI_SCRIPTS_BUDGET instructions; a
 * script still running then (a driver polling memory, say) continues at the
 * next lsi53c895a_poll(), which the machine calls regularly.
 *
 * Bus-master accesses - SCRIPTS fetches, table reads, data moves - go
 * through the wiring's dma_read / dma_write, except those that hit the
 * device's own enabled BARs (SCRIPTS RAM, registers), which it serves
 * itself.
 *
 * Derived from QEMU's hw/scsi/lsi53c895a.c (Copyright (c) 2006
 * CodeSourcery, written by Paul Brook, licensed under the LGPL).
 */
#include <stdbool.h>
#include <stdint.h>
#include "storage/scsi_target.h"

#define LSI_VENDOR_ID  0x1000u
#define LSI_DEVICE_ID  0x0012u
#define LSI_IO_SIZE    0x100u
#define LSI_MMIO_SIZE  0x400u
#define LSI_RAM_SIZE   0x2000u
#define LSI_MAX_TARGETS 8               /* IDs 0-7; the host is usually 7 */
#define LSI_SCRIPTS_BUDGET 10000

typedef struct {
    void (*irq)(void *opaque, bool level);      /* INTA#; required */
    /* Bus-master access to the machine's physical address space; false is a
     * master abort (a read then returns all ones). Required. */
    bool (*dma_read)(void *opaque, uint64_t addr, void *buf, uint32_t len);
    bool (*dma_write)(void *opaque, uint64_t addr, const void *buf, uint32_t len);
    void *opaque;
} LsiWiring;

typedef struct Lsi53c895a {
    LsiWiring   wiring;                         /* HOST POINTERS */
    ScsiTarget *targets[LSI_MAX_TARGETS];       /* HOST POINTERS; NULL: no device */
    bool        debug;                          /* log commands and interrupts */

    uint8_t  pci[256];                          /* configuration space */
    bool     irq_level;

    /* SCRIPTS processor and bus state */
    int      carry;
    uint8_t  status;                            /* of the current command */
    uint8_t  msg_action;
    uint8_t  msg_len;
    uint8_t  msg[8];                            /* MSG IN bytes queued */
    uint8_t  waiting;
    uint8_t  current_lun;
    uint32_t select_tag;                        /* target ID << 8 | tag */
    bool     connected_cmd;                     /* a command is in progress */
    uint32_t dma_len;                           /* data phase bytes left */

    /* Registers */
    uint32_t dsa, temp, dnad, dbc;
    uint8_t  istat0, istat1, dcmd, dstat, dien, sist0, sist1, sien0, sien1;
    uint8_t  mbox0, mbox1, dfifo, ctest2, ctest3, ctest4, ctest5, ccntl0, ccntl1;
    uint32_t dsp, dsps;
    uint8_t  dmode, dcntl, scntl0, scntl1, scntl2, scntl3, sstat0, sstat1;
    uint8_t  scid, sxfer, socl, sdid, ssid, sfbr, sbcl, stest1, stest2, stest3;
    uint8_t  sidl, stime0, respid0, respid1, sbr;
    uint32_t mmrs, mmws, sfs, drs, sbms, dbms, dnad64, pmjad1, pmjad2;
    uint32_t rbc, ua, ia, sbc, csbc, adder;
    uint32_t scratch[18];                       /* SCRATCHA - SCRATCHR */

    uint8_t  script_ram[LSI_RAM_SIZE];
} Lsi53c895a;

/* Power on: configuration space and registers at their reset values, BARs
 * unassigned.  targets[] are the caller's to fill (and keep). */
void lsi53c895a_init(Lsi53c895a *s, const LsiWiring *w);
/* PCI reset (RST#): registers and BARs; the wiring and targets stay. */
void lsi53c895a_reset(Lsi53c895a *s);
void lsi53c895a_rebind(Lsi53c895a *s, const LsiWiring *w);
/* Program BARs as firmware would: I/O, registers, SCRIPTS RAM (0 leaves a
 * BAR unassigned), and enable I/O, memory and bus mastering. */
void lsi53c895a_assign(Lsi53c895a *s, uint32_t io, uint32_t mmio, uint32_t ram,
                       uint8_t irq_line);
/* Continue a script that ran out of its instruction budget. */
void lsi53c895a_poll(Lsi53c895a *s);

uint32_t lsi53c895a_cfg_read(const Lsi53c895a *s, unsigned reg, unsigned size);
void     lsi53c895a_cfg_write(Lsi53c895a *s, unsigned reg, unsigned size, uint32_t val);
/* Memory and I/O accesses: false when the address isn't the device's. */
bool lsi53c895a_mem_access(Lsi53c895a *s, bool write, uint64_t addr, unsigned size, uint64_t *val);
bool lsi53c895a_io_access(Lsi53c895a *s, bool write, uint16_t port, unsigned size, uint64_t *val);
bool lsi53c895a_mem_claims(const Lsi53c895a *s, uint64_t addr);

struct PciFunctionOps;
extern const struct PciFunctionOps lsi53c895a_pci_ops;

/* Save-state registration (lsi53c895a_state.c): every member but the
 * wiring and target pointers, prefixed by `prefix`. */
struct GemuDevice;
bool lsi53c895a_state_add(struct GemuDevice *d, const char *prefix, Lsi53c895a *s);
