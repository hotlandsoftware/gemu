#pragma once
/*
 * The CDP1802 as a core device (stage R1): it owns its Cdp1802 and
 * registers its state.  The machine sets the memory (cdp1802's mem and
 * mem_mask, or mem_read/mem_write) and the callbacks after adding it, and
 * names the one place DMA-out bytes go (gemu_cdp1802_set_dma_target: the
 * video chip's callback), so the DMA queue can be refilled after a load.
 * The EF inputs stay fields the machine sets (it does so every machine
 * cycle); interrupt and DMA requests stay cdp1802_request_irq/_dma_out,
 * the chip's own handshake.
 *
 * gemu_cdp1802_exec() makes it the machine's executor at hz machine
 * cycles a second (gemu/dev/cpu_exec.h): a step is one machine cycle, with
 * the machine's extras (the EF inputs, the beam), NULL = cdp1802_step; the
 * stop hooks run only at an instruction's fetch.
 */
#include "cdp1802.h"
#include "gemu/dev/cpu_exec.h"
#include <stdbool.h>
#include <stdint.h>

extern const GemuDeviceType gemu_cdp1802_type;

Cdp1802 *gemu_cdp1802(GemuDevice *d);
void     gemu_cdp1802_set_dma_target(GemuDevice *d, void (*cb)(uint8_t *byte, void *ud), void *ud);

/* The monitor's step: n instructions, a machine cycle at a time through
 * cycle(ud) (the machine's, with its extras), each to its end - at most
 * 1024 cycles, in case of IDL. */
void gemu_cdp1802_step_insns(const Cdp1802 *cpu, uint32_t n, void (*cycle)(void *ud), void *ud);

GemuExecutor *gemu_cdp1802_exec(GemuDevice *d, uint64_t hz, const GemuCpuHooks *h);
GemuCpuEnd    gemu_cdp1802_ended(GemuDevice *d);
