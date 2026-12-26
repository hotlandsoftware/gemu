#pragma once
/*
 * CMD Technology PCI-649 IDE controller: the PCI function and its two IDE
 * channels (ide.h) at the legacy addresses.
 *
 * Config space: vendor 1095h, device 0649h, revision 2, class 01 01 8A
 * (mass storage, IDE, both channels in legacy mode with bus mastering
 * advertised).  BARs 0-4 are I/O BARs (task file, control, task file,
 * control, bus master) whose type and alignment bits are fixed, so a
 * sizing probe reads the size mask back; BAR5 is unimplemented.  Identity,
 * revision, class and header type are read-only; the status register's
 * bits clear on a written 1.  CNTRL (51h) resets with both channels
 * enabled, which drivers check before creating them.  generic-ia64 uses
 * it as that machine's CMD646 (the 649's predecessor, same registers),
 * changing the identity bytes after a reset.
 *
 * I/O: each channel at its BARs once they're assigned and I/O decoding is
 * enabled - the task file at BAR0/BAR2, alternate status / device control
 * at BAR1/BAR3 + 2 - and, in legacy (compatibility) mode, also at 1F0h-1F7h
 * and 3F6h, or 170h-177h and 376h.  Software may switch a channel to native
 * PCI mode (prog-if bits 0 and 2, which bits 1 and 3 say are programmable),
 * which drops its legacy ports.  HP-UX drives the legacy-mode channels at
 * their BARs, as the i2000's CMD649 evidently answers there; the firmware
 * and Windows use the legacy ports.  The bus-master engine isn't modelled:
 * its registers (BAR4) read the channels' interrupt status and nothing
 * else, as do the interrupt bits in config 50h, 57h and 71h - live from
 * the channels' INTRQ, so nothing beyond cfg is state.  A
 * channel wired as NULL isn't decoded at all, leaving its ports to the
 * machine.  The BAR windows reach the machine through io (the machine's own
 * handler for both ways in), or straight to the channels without one.
 */
#include "storage/ide.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    IdeChannel *channel[2];     /* wiring: primary, secondary (NULL: none) */
    uint8_t     cfg[256];
    /* wiring: BAR-decoded accesses go here when set (the machine's handler
     * for the legacy ports too); not state */
    bool      (*io)(void *ud, bool write, uint16_t port, unsigned size, uint64_t *val);
    void       *io_ud;
} Cmd649;

void     cmd649_init(Cmd649 *c, IdeChannel *primary, IdeChannel *secondary);
void     cmd649_reset(Cmd649 *c);
uint32_t cmd649_cfg_read(const Cmd649 *c, unsigned reg, unsigned size);
void     cmd649_cfg_write(Cmd649 *c, unsigned reg, unsigned size, uint32_t val);
/* The function's config space on a PCI bus (bus/pci.h); its I/O is the
 * legacy decode below, which the machine routes itself. */
struct PciFunctionOps;
extern const struct PciFunctionOps cmd649_pci_ops;

/* Which channel and register (ide.h numbering) a port is - legacy or BAR,
 * as each channel's mode says - or false if the controller doesn't decode
 * it. */
bool     cmd649_decode(const Cmd649 *c, uint16_t port, unsigned *channel, unsigned *reg);
bool     cmd649_io_read(Cmd649 *c, uint16_t port, unsigned size, uint64_t *val);
bool     cmd649_io_write(Cmd649 *c, uint16_t port, unsigned size, uint64_t val);
