/* The Super NES controller's shift register (snes_pad.h). */
#include "input/snes_pad.h"

void snes_pad_reset(SnesPad *p) {
    p->shift = 0xFFFFu;   /* nothing latched yet: as after sixteen reads */
    p->latch = false;
}

void snes_pad_set_buttons(SnesPad *p, uint16_t buttons) {
    p->buttons = buttons & SNES_PAD_BUTTONS;
    if (p->latch) p->shift = p->buttons;
}

void snes_pad_latch(SnesPad *p, bool high) {
    p->latch = high;
    if (high) p->shift = p->buttons;
}

unsigned snes_pad_data(const SnesPad *p) {
    return p->latch ? (p->buttons & 1u) : (p->shift & 1u);
}

void snes_pad_clock(SnesPad *p) {
    if (!p->latch) p->shift = (uint16_t)((p->shift >> 1) | 0x8000u);
}

unsigned snes_pad_read(SnesPad *p) {
    unsigned bit = snes_pad_data(p);
    snes_pad_clock(p);
    return bit;
}
