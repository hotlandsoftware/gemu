#pragma once
/*
 * The Z80 as a core device (stage Z1): it owns its Z80 and registers its
 * state.  The machine wires the bus and I/O (gemu_z80(d)->read, write, in,
 * out, ud) after adding it.  /INT and /NMI stay the chip's fields
 * (int_line, nmi_line): the boards set them from their own devices, and a
 * line would cost a call for nothing.
 *
 * gemu_z80_exec() makes it the machine's executor at hz T-states a second:
 * a run executes instructions until its budget is spent, or a hook or the
 * machine ends it (gemu/dev/cpu_exec.h; a step is an instruction, NULL =
 * z80_step).  gemu_z80_set_hooks() changes the hooks between runs
 * (a machine sets stop_before only while breakpoints are set).
 * gemu_z80_end_run(), from inside an instruction (an I/O write, a
 * watchpoint), ends the run after it, as a hook would.
 * The device counts the instructions it runs (gemu_z80_insns, saved).
 * gemu_z80_ended() says why the last run ended.
 */
#include "z80.h"
#include "gemu/dev/cpu_exec.h"
#include <stdbool.h>
#include <stdint.h>

extern const GemuDeviceType gemu_z80_type;

Z80 *gemu_z80(GemuDevice *d);

GemuExecutor *gemu_z80_exec(GemuDevice *d, uint64_t hz, const GemuCpuHooks *h);
void          gemu_z80_set_hooks(GemuDevice *d, const GemuCpuHooks *h);
void          gemu_z80_end_run(GemuDevice *d, GemuCpuEnd why);
GemuCpuEnd    gemu_z80_ended(GemuDevice *d);
uint64_t      gemu_z80_insns(GemuDevice *d);
