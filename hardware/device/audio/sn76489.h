#pragma once
/* Texas Instruments SN76489 family sound generator as a core device: three
 * square-wave tone channels and a noise channel, each with a 2 dB-step
 * attenuator; written a byte at a time (latch/data), never read.
 *
 * Types: "sn76496" (the IBM PCjr's: 17-bit noise register tapped at bits 2
 * and 3) and "sn76489" (15-bit, tapped at bits 0 and 1).  Option clock: the
 * input clock, Hz (default 3579545, the PCjr's 14.31818 MHz / 4); the
 * counters run at a sixteenth of it, a tone's frequency is clock / (32 N).
 *
 * Input line enable: when low the output is silent (the PCjr's audio
 * multiplexer selecting another source); the chip keeps running.  Its
 * stream "out" is mono at clock / 16, updated to the moment of every write.
 * The machine maps gemu_sn76489_io (any offset writes the chip). */
#include "gemu/dev/device.h"
#include "gemu/dev/space.h"

extern const GemuDeviceType gemu_sn76496_type;
extern const GemuDeviceType gemu_sn76489_type;
extern const GemuHandlers   gemu_sn76489_io;

/* A byte written to the chip (as gemu_sn76489_io does). */
void gemu_sn76489_write(GemuDevice *d, uint8_t val);
