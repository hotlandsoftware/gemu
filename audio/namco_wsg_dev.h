#pragma once
/*
 * The Namco WSG as a core device: it owns its NamcoWsg and registers its
 * state (the registers, the accumulators, the enable). The board writes
 * the registers, sets the waveform PROM and ticks it from its own stream,
 * since what follows the DAC (the filter, the amplifier) is the board's.
 */
#include "namco_wsg.h"
#include "gemu/dev/device.h"

extern const GemuDeviceType gemu_namco_wsg_type;

NamcoWsg *gemu_namco_wsg(GemuDevice *d);
