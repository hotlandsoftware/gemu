#pragma once
/*
 * The Super NES controller (SNS-005): twelve buttons in a 16-bit parallel-
 * in, serial-out shift register (two 4021s), on three wires from the
 * console: latch, clock and data.
 *
 * While the latch is high the register follows the buttons and the data
 * line shows the first one (B).  Each clock after the latch falls shifts
 * the next out, in this order (bit n of a report, first read = bit 0):
 *
 *   0 B   1 Y   2 Select  3 Start  4 Up  5 Down  6 Left  7 Right
 *   8 A   9 X  10 L      11 R     12-15 always 0 (another value marks
 *                                       another device: the mouse...)
 *
 * After sixteen the line reads 1 (the 4021s' serial inputs are pulled to
 * that level).  Levels here are as software reads them, 1 = pressed: the
 * console's inverter undone.  The first eight are where an NES pad keeps
 * its own, SNES B and Y in NES A and B's places, so an NES with an adapter
 * reads it as an NES pad with four more buttons.
 *
 * No console in here: the machine wires latch/clock/data to its ports
 * (an NES its $4016 OUT0 and $4016/$4017 reads; a Super NES the same,
 * or its auto-read).
 */
#include <stdbool.h>
#include <stdint.h>

#define SNES_PAD_B      0x0001u
#define SNES_PAD_Y      0x0002u
#define SNES_PAD_SELECT 0x0004u
#define SNES_PAD_START  0x0008u
#define SNES_PAD_UP     0x0010u
#define SNES_PAD_DOWN   0x0020u
#define SNES_PAD_LEFT   0x0040u
#define SNES_PAD_RIGHT  0x0080u
#define SNES_PAD_A      0x0100u
#define SNES_PAD_X      0x0200u
#define SNES_PAD_L      0x0400u
#define SNES_PAD_R      0x0800u
#define SNES_PAD_BUTTONS 0x0FFFu

typedef struct {
    uint16_t buttons;   /* held now (input: the host's) */
    uint16_t shift;     /* the register: bit 0 is on the data line */
    bool     latch;
} SnesPad;

void snes_pad_reset(SnesPad *p);
/* The host's buttons (SNES_PAD_*); while latched the register follows. */
void snes_pad_set_buttons(SnesPad *p, uint16_t buttons);
/* The latch line's level; the register keeps what it held when it fell. */
void snes_pad_latch(SnesPad *p, bool high);
/* The data line (1 = pressed, or past the sixteenth bit). */
unsigned snes_pad_data(const SnesPad *p);
/* One clock: the next bit to the data line (no effect while latched). */
void snes_pad_clock(SnesPad *p);
/* A read as a console's port does it: the data line, then a clock. */
unsigned snes_pad_read(SnesPad *p);
