#pragma once
/*
 * General MIDI software synthesizer playing an Sf2Bank (see sf2.h).
 *
 * 16 channels, channel 10 (index 9) is drums (bank 128).  Fully
 * deterministic: the output depends only on the bank, the rate and the
 * sequence of calls (messages and render lengths).  Not thread-safe; the
 * bank must outlive the synth.
 */
#include "sf2.h"
#include <stddef.h>
#include <stdint.h>

typedef struct MidiSynth MidiSynth;

MidiSynth *msynth_new(const Sf2Bank *bank, int rate);  /* output sample rate */
void msynth_free(MidiSynth *s);

/* All voices off at once, controllers and programs to GM defaults. */
void msynth_reset(MidiSynth *s);

/* A short channel message: note on/off, CC, program, channel pressure,
 * pitch bend (polyphonic aftertouch is ignored).  Status must be 0x80-0xEF. */
void msynth_msg(MidiSynth *s, uint8_t status, uint8_t d1, uint8_t d2);

/* A system exclusive message, with or without its leading F0.  Recognised:
 * GM/GM2 system on, GS reset, XG system on (all reset the channels) and
 * universal master volume; everything else is ignored. */
void msynth_sysex(MidiSynth *s, const uint8_t *d, size_t n);

/* Writes (not adds) `frames` interleaved stereo frames, nominal -1..1.
 * Synthesis runs in fixed 32-frame blocks: the output does not depend on
 * how calls are split, and messages take effect at the next block boundary
 * (<= 31 frames late). */
void msynth_render(MidiSynth *s, float *out, int frames);

void msynth_set_gain(MidiSynth *s, float g);          /* default 0.5 (GM songs peak ~ -1..-3 dBFS) */
/* The reverb (Freeverb): room size 0..1, damping 0..1, stereo width,
 * level 0..1 (0: off).  Default 0.2, 0, 0.5, 0.9 (FluidSynth's).  Each
 * voice sends its zone's reverbEffectsSend plus 20 % of CC91 (40 at reset). */
void msynth_set_reverb(MidiSynth *s, float room, float damp, float width, float level);
/* Added to every voice's reverb send, 0..1 (default 0): reverb for songs
 * that set CC91 low or to 0. */
void msynth_set_reverb_send(MidiSynth *s, float extra);
void msynth_set_polyphony(MidiSynth *s, int voices);  /* 1..256, default 64 */
int  msynth_active_voices(const MidiSynth *s);

/* Position inside the current 32-frame block.  Savestate code can store it
 * and put it back (after msynth_reset) so a restored synth quantizes
 * messages to the same grid; the rest of the block is then silent.
 * smf_render/smf_restore already do this through SmfPlayer.phase. */
int  msynth_phase(const MidiSynth *s);
void msynth_set_phase(MidiSynth *s, int phase);
