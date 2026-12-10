#pragma once
/*
 * The host's MIDI output: an ALSA sequencer port (midi_out.c), the Windows
 * MIDI mapper (midi_out_winmm.c), or none (midi_out_none.c: builds with
 * neither - apu_midi then plays through its built-in synth only).
 */
#include <stdbool.h>

typedef struct MidiOut MidiOut;

/* ALSA: makes the port and connects it to a software synth already running
 * (FluidSynth, TiMidity...), if there is one.  NULL on failure. */
MidiOut *midi_out_open (void);
void     midi_out_close(MidiOut *m);

/* Whether something plays what is sent: on ALSA, whether anything is
 * connected to the port (now - it may be connected or disconnected at any
 * time); on Windows, always (the mapper has its synth). */
bool midi_out_listened(MidiOut *m);

void midi_out_note_on (MidiOut *m, int ch, int note, int vel);
void midi_out_note_off(MidiOut *m, int ch, int note);
void midi_out_program (MidiOut *m, int ch, int prog);
void midi_out_cc      (MidiOut *m, int ch, int cc, int val);
void midi_out_bend    (MidiOut *m, int ch, int bend);   /* -8192..8191 */
void midi_out_all_off (MidiOut *m);  /* CC 123 on all channels */
