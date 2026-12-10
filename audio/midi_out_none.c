/* No host MIDI output in this build (neither ALSA nor WinMM): apu_midi
 * plays through its built-in synth alone. */
#include "midi_out.h"
#include <stddef.h>

MidiOut *midi_out_open(void) { return NULL; }
void midi_out_close(MidiOut *m) { (void)m; }
bool midi_out_listened(MidiOut *m) { (void)m; return false; }
void midi_out_note_on(MidiOut *m, int ch, int note, int vel) { (void)m; (void)ch; (void)note; (void)vel; }
void midi_out_note_off(MidiOut *m, int ch, int note) { (void)m; (void)ch; (void)note; }
void midi_out_program(MidiOut *m, int ch, int prog) { (void)m; (void)ch; (void)prog; }
void midi_out_cc(MidiOut *m, int ch, int cc, int val) { (void)m; (void)ch; (void)cc; (void)val; }
void midi_out_bend(MidiOut *m, int ch, int bend) { (void)m; (void)ch; (void)bend; }
void midi_out_all_off(MidiOut *m) { (void)m; }
