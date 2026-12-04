#pragma once
/*
 * Standard MIDI File parser and sequencer driving a MidiSynth.
 *
 * smf_parse() merges all tracks (format 0, 1 and 2 alike) into one
 * immutable, time-ordered event list.  SMPTE time division is supported by
 * treating it as a fixed tempo (tempo events are then ignored).
 *
 * The player's whole state is the plain SmfPlayer struct (no pointers), so
 * it can be copied into a savestate as bytes; after loading one, call
 * smf_restore() to bring the synth's channel state back in line.
 */
#include "midisynth.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct SmfSong SmfSong;

SmfSong *smf_parse(const void *data, size_t n, char *err, size_t errlen);
void     smf_free(SmfSong *s);
uint32_t smf_length_ticks(const SmfSong *s);   /* tick of the last event */
uint64_t smf_us_at(const SmfSong *s, uint32_t tick);  /* the time at a tick (by its tempos) */
int      smf_ppqn(const SmfSong *s);           /* ticks per quarter note */

typedef struct {
    uint32_t ev;           /* index of the next event to send */
    uint32_t tick;         /* current position, whole ticks ... */
    int64_t  acc;          /* ... plus acc / (tempo * rate) of a tick */
    uint32_t tempo;        /* microseconds per quarter note */
    int32_t  rate;         /* output sample rate */
    int32_t  loop_start;   /* ticks */
    int32_t  loop_end;     /* ticks, -1 = song end */
    uint8_t  loop;         /* bool */
    uint8_t  playing;      /* bool */
    uint8_t  fresh;        /* at the next render: reset the synth's channels and
                              apply the state as of `ev` (after play/seek) */
    uint8_t  phase;        /* synth block phase (msynth_phase) after the last render */
} SmfPlayer;

/* Start playing from the beginning.  loop_start/loop_end are ticks, -1 for
 * song start / song end; they only matter if loop is set.  The synth's
 * sounding notes are faded out and its channels reset (GM reset) at the
 * first smf_render(). */
void smf_play(SmfPlayer *p, const SmfSong *s, int rate, bool loop,
              int32_t loop_start_tick, int32_t loop_end_tick);

/* Move the position to `tick` (e.g. a tune's start offset after smf_play).
 * No notes are sent for the skipped part; at the next smf_render the
 * synth's sounding notes are faded out and its channels set up as the
 * skipped events left them (programs, controllers, bend, tempo).  `syn` is
 * not touched here (so it is fine to msynth_reset it afterwards). */
void smf_seek(SmfPlayer *p, const SmfSong *s, MidiSynth *syn, uint32_t tick);

/* Stop: the synth's sounding notes are faded out quickly. */
void smf_stop(SmfPlayer *p, MidiSynth *syn);

/* Advance by `frames`, sending due events to the synth at sample accuracy,
 * and write the synth's output (interleaved stereo) to out.  When stopped
 * this just renders the synth (so release tails finish). */
void smf_render(SmfPlayer *p, const SmfSong *s, MidiSynth *syn, float *out, int frames);

/* After restoring *p from a savestate: reset the synth and re-apply the
 * programs, controllers, pitch bends (and tempo) in effect at the player's
 * position, without sounding any notes. */
void smf_restore(SmfPlayer *p, const SmfSong *s, MidiSynth *syn);

uint32_t smf_tick(const SmfPlayer *p);
bool     smf_playing(const SmfPlayer *p);   /* false once a non-looping song ended */
