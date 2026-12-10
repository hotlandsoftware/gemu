#pragma once
/*
 * DLS (Downloadable Sounds) Level 1 banks as an Sf2Bank, for the synth
 * (midisynth.h) - Windows' gm.dls (the GS sound set Microsoft's GS
 * Wavetable Synth plays) among them.  sf2_load_mem()/sf2_load_file() call
 * this for a RIFF "DLS " file, so a .dls goes wherever a .sf2 does.
 *
 * Instruments become presets (drum kits bank 128, the others the bank's
 * MSB), regions zones; the articulation (the volume and modulation
 * envelopes, the LFO, pan) is turned into the SF2 zone values.
 */
#include "sf2.h"
#include <stddef.h>

Sf2Bank *dls_load_mem(const void *data, size_t n, char *err, size_t errlen);
