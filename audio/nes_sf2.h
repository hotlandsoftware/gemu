#pragma once
/*
 * A SoundFont made in code that sounds like the 2A03 itself, for
 * apu_midi's built-in synth (-soundfont nes, and where there's no General
 * MIDI SoundFont): pure pulse waves at the four duty cycles, the APU's
 * 32-step triangle, its noise (both LFSR modes), and for the DMC's drums a
 * kick and toms made from swept sines.
 *
 * Its presets sit at the General MIDI programs apu_midi gives the NES
 * channels (below), so the same MIDI stream plays on a GM synth with GM
 * instruments, or here with the NES's own waves.
 */
#include "sf2.h"
#include <stdint.h>

/* The GM programs (0-based) for the pulse duty cycles 12.5, 25, 50, 75 %
 * and the triangle; the presets of these programs in the bank. */
extern const uint8_t nes_sf2_pulse_prog[4];
#define NES_SF2_TRI_PROG 38          /* Synth Bass 1 */

/* The GM drum (key) for the noise channel, by mode (0 long, 1 short) and
 * period index; and the drums the DMC's samples get, in the order they
 * first play. */
extern const uint8_t nes_sf2_noise_key[2][16];
#define NES_SF2_DMC_KEYS 8
extern const uint8_t nes_sf2_dmc_key[NES_SF2_DMC_KEYS];

/* The bank (sf2_free() frees it); `cpu_hz` sets the noise's pitch. */
Sf2Bank *nes_sf2_bank(double cpu_hz);
