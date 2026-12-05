/* Namco WSG: see namco_wsg.h. */
#include "namco_wsg.h"
#include <string.h>

void namco_wsg_init(NamcoWsg *w) {
    const uint8_t *wave = w->wave;
    memset(w, 0, sizeof *w);
    w->wave = wave;
}

/* Each voice has five registers in each half: voice v's accumulator nibble
 * n (n = 0 for bits 0-3) is register 5v + n, its waveform 5v + 5; its
 * frequency nibble n is 10h + 5v + n, its volume 10h + 5v + 5. Voices 1 and
 * 2 have no nibble 0: that register belongs to the voice before. */
static unsigned acc_base(int v)  { return v == 0 ? 0x00 : (unsigned)(v * 5 + 0); }
static unsigned freq_base(int v) { return v == 0 ? 0x10 : (unsigned)(v * 5 + 0x10); }

void namco_wsg_write(NamcoWsg *w, unsigned reg, uint8_t v) {
    reg &= 31u;
    v &= 0x0Fu;
    w->regs[reg] = v;
    /* An accumulator nibble: the CPU overwrites that part of the count
     * (the game zeroes them when it starts a sound). */
    for (int voice = 0; voice < NAMCO_WSG_VOICES; voice++) {
        unsigned base = acc_base(voice);
        unsigned first = voice == 0 ? 0 : 1, last = 4;   /* nibbles stored */
        for (unsigned n = first; n <= last; n++) {
            if (reg != base + n) continue;
            unsigned sh = 4 * n;
            w->acc[voice] = (w->acc[voice] & ~(0xFu << sh)) | ((uint32_t)v << sh);
        }
    }
}

uint32_t namco_wsg_frequency(const NamcoWsg *w, int voice) {
    unsigned base = freq_base(voice);
    uint32_t f = 0;
    for (unsigned n = voice == 0 ? 0 : 1; n <= 4; n++)
        f |= (uint32_t)w->regs[base + n] << (4 * n);
    return f;
}

unsigned namco_wsg_waveform(const NamcoWsg *w, int voice) {
    return w->regs[acc_base(voice) + 5] & 7u;
}

unsigned namco_wsg_volume(const NamcoWsg *w, int voice) {
    return w->regs[freq_base(voice) + 5];
}

int namco_wsg_tick(NamcoWsg *w) {
    int sum = 0;
    for (int v = 0; v < NAMCO_WSG_VOICES; v++) {
        w->acc[v] = (w->acc[v] + namco_wsg_frequency(w, v)) & 0xFFFFFu;
        unsigned vol = namco_wsg_volume(w, v);
        if (!vol || !w->wave) continue;
        unsigned idx = namco_wsg_waveform(w, v) * 32u + (w->acc[v] >> 15);
        sum += ((int)(w->wave[idx] & 0x0Fu) - 8) * (int)vol;
    }
    return w->enabled ? sum : 0;
}
