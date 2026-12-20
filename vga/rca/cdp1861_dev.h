#pragma once
/*
 * The CDP1861 as a core device (stage R1): it owns its Cdp1861 and
 * registers its state.  The machine says where the picture's bytes go
 * (gemu_cdp1861_set_pixels), makes the chip the CPU's DMA-out target
 * (gemu_cdp1802_set_dma_target(cpu, cdp1861_dma_out, gemu_cdp1861(d))) and
 * calls cdp1861_sync(gemu_cdp1861(d), cpu) every machine cycle; its
 * interrupt and DMA requests go to the CPU through the 1802's own
 * handshake, and the chip keeps its own place in the picture.
 */
#include "cdp1861.h"
#include "gemu/dev/device.h"

extern const GemuDeviceType gemu_cdp1861_type;

Cdp1861 *gemu_cdp1861(GemuDevice *d);
void     gemu_cdp1861_set_pixels(GemuDevice *d, Cdp1861PixelsFn pixels, void *ud);
