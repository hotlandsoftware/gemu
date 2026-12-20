#pragma once
/*
 * The 6502 as a core device (stage M1): it owns its Mos6502, registers its
 * state, and has two input lines, "nmi" (an edge: a rise latches an NMI)
 * and "irq" (the level, wired-OR by the core).  Option "variant" (6502,
 * 2a03, 2a07, 6501, 6507) applies the pin and ALU differences
 * (mos_cpu_apply).  The machine wires the bus (gemu_mos6502(d)->mem_read,
 * mem_write, mem_ud) after adding it.
 *
 * gemu_mos6502_exec() makes it the machine's executor (or one of them) at
 * hz: a run executes instructions until its budget is spent, or a hook
 * stops it (gemu/dev/cpu_exec.h; a step is an instruction, NULL =
 * mos6502_step).  gemu_mos6502_ended() says why the last run ended.
 */
#include "mos6502.h"
#include "mos6502cfg.h"
#include "gemu/dev/cpu_exec.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern const GemuDeviceType gemu_mos6502_type;

Mos6502 *gemu_mos6502(GemuDevice *d);

/* The device's options for a MosCpuType ("variant=2a03"), for
 * gemu_device_add(); the variant's name is this device's to know. */
void gemu_mos6502_variant_opts(char *buf, size_t len, MosCpuType type);

GemuExecutor *gemu_mos6502_exec(GemuDevice *d, uint64_t hz, const GemuCpuHooks *h);
GemuCpuEnd    gemu_mos6502_ended(GemuDevice *d);
