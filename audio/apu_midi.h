#pragma once
#include "apu2a03.h"
#include "midi_out.h"
#include "midisynth.h"
#include "sf2.h"
#include <stdbool.h>
#include <stdint.h>

/* The 2A03 APU as MIDI (-soundhw 2a03,output=midi / midi-mariones).
 *
 * APU_MIDI_MARIONES: BasicNES's MIDI (pAPUMidi.bas, reference/bnes), as it
 * is: twice a frame the register values as written - a channel written to
 * since plays its note again, from its period (the triangle's as if it
 * were a pulse's, an octave up) and the low four bits of its first register
 * as velocity; square, square, recorder and gunshot on MIDI channels 1-4;
 * nester's length table counted in frames.
 *
 * APU_MIDI: the APU's channel state, read after the writes and at each
 * frame counter step (240 Hz):
 *   - each pulse duty cycle has its own instrument, on its own MIDI channel
 *     (pulse 1: channels 1-4, pulse 2: 5-8, by duty 12.5/25/50/75 %);
 *     the triangle is channel 9, the noise and DMC are drums (channel 10)
 *   - the exact pitch, sweeps and vibrato as pitch bend (range 12
 *     semitones, set with RPN 0); a new note where the game restarts one
 *     (a write to $4003/$4007/$400B), the duty changes or the pitch leaves
 *     the bend range
 *   - the volume and its envelope as expression (CC11), notes off when the
 *     length counter, the linear counter or the volume silence them
 *   - noise hits and DMC samples as drums (a DMC sample: the drum given to
 *     its address the first time it plays)
 *
 * The events go to the host's MIDI output (midi_out.h) and, unless a synth
 * was already connected to that when it opened, to a built-in SoundFont
 * synth as well, which the machine plays in place of the APU's own sound
 * (apu_midi_render()).  That one stays quiet while anything is connected
 * to the host output, so a synth connected later takes over. */
typedef enum { APU_MIDI, APU_MIDI_MARIONES } ApuMidiMode;

typedef struct {
    int     pos;           /* the sample of the APU's stream it lands on */
    uint8_t status, d1, d2;
} ApuMidiEvent;

typedef struct {
    ApuMidiMode mode;
    MidiOut *out;
    const Apu2a03 *apu;

    /* APU_MIDI_MARIONES: BasicNES's state, its names */
    struct {
        uint8_t  sound[0x14];     /* Sound(): $4000-$4013 as written */
        uint8_t  ctrl;            /* SoundCtrl: $4015 as written */
        bool     chwrite[4];      /* ChannelWrite() */
        int32_t  tones[4], volume[4], last_frame[4], stop_tones[4];
        int32_t  frames;          /* Frames */
        uint8_t  half;            /* half frames: two updates, then Frames + 1 */
    } bn;

    /* APU_MIDI: what each APU channel sounds as (P1 P2 Tri Noise DMC) */
    struct {
        int8_t  key, ch;   /* the MIDI note sounding and its channel; key -1: none */
        uint8_t level;     /* noise: its volume when last looked at */
    } v[5];
    uint8_t  restart;      /* channels a write restarted (bit per channel) */
    int      write_pos[4]; /* where the first write since the last look came (-1: none) */
    int16_t  bend[16];     /* per MIDI channel, as last sent (-1: never) */
    int16_t  expr[16];
    uint16_t dmc_addr[8];  /* DMC sample addresses, in the order first played */
    int      n_dmc;

    /* The built-in synth (NULL: none - a synth was connected) */
    Sf2Bank      *bank;
    bool          nes_bank;     /* the generated one (nes_sf2.h): no reverb */
    uint8_t       ch_vol[16];   /* APU_MIDI: the synth's CC7 per channel (balance()) */
    MidiSynth    *synth;
    ApuMidiEvent  ev[512];      /* waiting for apu_midi_render(), by pos */
    int           n_ev;
    bool          quiet;        /* something is connected to the host output */
    unsigned      until_check;  /* samples until that is looked at again */
} ApuMidi;

/* Opens the host output and sets the instruments up; then, unless a synth
 * is connected to the output already, loads the built-in synth's
 * SoundFont: `soundfont` ("nes": the generated one, nes_sf2.h), else
 * sf2/default.sf2 in GEMU's settings folder, else the system's General MIDI
 * SoundFont (FluidR3_GM, as distributions install it), else the generated
 * one.  Set the APU's write_tap and frame_tap after. */
void apu_midi_open (ApuMidi *m, ApuMidiMode mode, const char *soundfont, const Apu2a03 *apu);
void apu_midi_close(ApuMidi *m);
void apu_midi_tap  (uint16_t addr, uint8_t val, void *ud); /* Apu2a03.write_tap */
void apu_midi_frame(void *ud, bool half);                 /* Apu2a03.frame_tap */

/* n mono samples of the built-in synth into out, the events up to each
 * one played in time; then `used` samples of the APU's stream are counted
 * as handed on (the events still waiting move back by that many). */
void apu_midi_render(ApuMidi *m, float *out, unsigned n, unsigned used);

/* Every note off and the instruments set again (after a state load). */
void apu_midi_silence(ApuMidi *m);
