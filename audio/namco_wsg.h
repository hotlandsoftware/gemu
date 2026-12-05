#pragma once
/*
 * Namco's WSG ("waveform sound generator"), the 3-voice sound of Pac-Man,
 * Pengo and their relatives (1980-82), before Namco put it in a custom chip.
 *
 * On the Pac-Man board it is a handful of TTL around a 4-bit RAM - the
 * sound registers - and two 82S126 PROMs: 1M holds the waveforms, 3M the
 * sequence that time-multiplexes one 4-bit adder across the three voices.
 * Every 32 ticks of the 3.072 MHz clock (96 kHz) each voice adds its
 * frequency to its phase accumulator; the top five bits of the accumulator
 * pick one of the 32 samples of the voice's waveform, and the sample (4
 * bits) times the voice's volume (4 bits) goes to the DAC.
 *
 * The registers are 32 nibbles, written by the CPU (5040h-505Fh on
 * Pac-Man; only D0-D3 are wired), never read:
 *
 *   00-04  voice 0 accumulator, 20 bits, low nibble first
 *   05     voice 0 waveform (0-7)
 *   06-09  voice 1 accumulator, bits 4-19 (its bits 0-3 are not stored)
 *   0A     voice 1 waveform
 *   0B-0E  voice 2 accumulator, bits 4-19
 *   0F     voice 2 waveform
 *   10-14  voice 0 frequency, 20 bits, low nibble first
 *   15     voice 0 volume
 *   16-19  voice 1 frequency, bits 4-19
 *   1A     voice 1 volume
 *   1B-1E  voice 2 frequency, bits 4-19
 *   1F     voice 2 volume
 *
 * A voice's pitch is 96000 * frequency / 2^20 waveform periods a second.
 */
#include <stdbool.h>
#include <stdint.h>

#define NAMCO_WSG_VOICES   3
#define NAMCO_WSG_WAVE_LEN 256     /* 8 waveforms x 32 samples, a nibble each */
#define NAMCO_WSG_DIVIDER  32      /* sample rate = chip clock / 32 */

typedef struct NamcoWsg {
    uint8_t  regs[32];              /* as written (low nibble) */
    uint32_t acc[NAMCO_WSG_VOICES]; /* 20-bit phase accumulators */
    bool     enabled;               /* the board's sound enable */
    const uint8_t *wave;            /* HOST POINTER, borrowed: NAMCO_WSG_WAVE_LEN */
} NamcoWsg;

/* Power-on: registers clear, sound disabled, `wave` kept. */
void namco_wsg_init(NamcoWsg *w);
/* A CPU write to register reg (0-31); only the low nibble counts. */
void namco_wsg_write(NamcoWsg *w, unsigned reg, uint8_t v);

/* The voice's frequency (20 bits), waveform (0-7) and volume (0-15), as
 * the registers hold them. */
uint32_t namco_wsg_frequency(const NamcoWsg *w, int voice);
unsigned namco_wsg_waveform(const NamcoWsg *w, int voice);
unsigned namco_wsg_volume(const NamcoWsg *w, int voice);

/* One 96 kHz tick: advances the accumulators and returns the three voices
 * summed, each (sample - 8) * volume: -360..+315, 0 when disabled. */
int namco_wsg_tick(NamcoWsg *w);
