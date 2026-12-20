#pragma once
/*
 * The KIM-1's cassette, for the monitor's DUMPT ($1800) and LOADT ($1873),
 * which are trapped (kim1_mon.c): the block and ID the monitor keeps at
 * $17F5-$17F9 saved to or loaded from -tape FILE - a .kim image (the
 * monitor's record: '*', ID, start, end, the bytes, '/', checksum, two
 * EOTs) or a .wav of the tones the 6530-003's routines send.  Success
 * leaves $00 in $FA and $FB, failure $FF.
 */
#include "kim1.h"

void kim1_tape_save(Kim1State *s);
void kim1_tape_load(Kim1State *s);
