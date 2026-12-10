/* The 2A03's own sounds as a SoundFont - see nes_sf2.h. */
#include "nes_sf2.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Lead 2 (sawtooth), Lead 8 (bass + lead), Lead 1 (square), Lead 5 (charang):
 * thin and buzzy to round and hollow, the way the duty cycles go */
const uint8_t nes_sf2_pulse_prog[4] = { 81, 87, 80, 84 };

/* long mode: hi-hats high up, then snares, a clap, floor toms for the
 * rumble; short mode (the metallic buzz): open hi-hat, ride */
const uint8_t nes_sf2_noise_key[2][16] = {
    { 42, 42, 42, 44, 44, 38, 38, 38, 40, 40, 39, 39, 41, 41, 43, 43 },
    { 46, 46, 46, 46, 46, 46, 46, 46, 51, 51, 51, 51, 51, 51, 51, 51 },
};

/* bass drum, snare, the toms, crashes */
const uint8_t nes_sf2_dmc_key[NES_SF2_DMC_KEYS] = { 35, 38, 45, 47, 48, 50, 49, 57 };

/* the APU's tables (apu2a03.c) */
static const uint8_t duty_seq[4][8] = {
    {0,1,0,0,0,0,0,0}, {0,1,1,0,0,0,0,0}, {0,1,1,1,1,0,0,0}, {1,0,0,1,1,1,1,1},
};
static const uint16_t noise_period[16] = {
    4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068
};

#define CYCLE  256          /* samples in a pulse or triangle cycle */
#define RATE   44100u
#define AMP    16000.0      /* peak to peak */
#define PAD    64           /* zeros after the samples (sf2.c's SAMPLE_PAD) */

/* timecents for t seconds */
static float tc(double t) { return (float)(1200.0 * log2(t)); }

static Sf2Zone zone(uint32_t start, uint32_t len, bool loop, uint32_t rate) {
    Sf2Zone z;
    memset(&z, 0, sizeof z);
    z.lokey = 0; z.hikey = 127; z.lovel = 0; z.hivel = 127;
    z.fixed_key = z.fixed_vel = -1;
    z.loop_mode = loop ? 1 : 0;
    z.root_key = 60;
    z.start = z.loop_start = start;
    z.end = z.loop_end = start + len;
    z.sample_rate = rate;
    z.scale_tuning = 100;
    z.filter_fc = 13500;
    z.vol_delay = z.vol_attack = z.vol_hold = z.vol_decay = -12000;
    z.vol_release = tc(0.01);
    z.mod_delay = z.mod_attack = z.mod_hold = z.mod_decay = z.mod_release = -12000;
    z.vib_delay = z.mlfo_delay = -12000;
    return z;
}

/* A drum: one key, no transposing, fading out over `decay` s (to -96 dB). */
static Sf2Zone drum(uint32_t start, uint32_t len, bool loop, uint32_t rate, int key,
                    double decay) {
    Sf2Zone z = zone(start, len, loop, rate);
    z.lokey = z.hikey = z.root_key = (uint8_t)key;
    z.scale_tuning = 0;
    z.vol_decay = tc(decay);
    z.vol_sustain = 1440;
    z.vol_release = tc(0.03);
    return z;
}

/* The noise LFSR from 1: n steps of its output (1 = the volume comes
 * through), and its period. */
static uint32_t lfsr_run(bool mode, int16_t *out, uint32_t n) {
    uint16_t r = 1;
    uint32_t period = 0;
    for (uint32_t i = 0; i < n; i++) {
        out[i] = (int16_t)((r & 1) ? -AMP / 2 : AMP / 2);   /* a pulse's swing */
        uint16_t fb = mode ? ((r >> 6) & 1) ^ (r & 1) : ((r >> 1) & 1) ^ (r & 1);
        r = (uint16_t)((r >> 1) | (fb << 14));
        if (r == 1 && !period) period = i + 1;
    }
    return period ? period : n;
}

Sf2Bank *nes_sf2_bank(double cpu_hz) {
    enum { N_LONG = 32767, N_SHORT = 32767, N_KICK = RATE * 3 / 10 };
    uint32_t total = 5 * CYCLE + N_LONG + N_SHORT + N_KICK;
    Sf2Bank *b = calloc(1, sizeof *b);
    int16_t *s = b ? calloc(total + PAD, sizeof *s) : NULL;
    Sf2Zone *zones = calloc(16 + 128, sizeof *zones);
    Sf2Preset *pre = calloc(8, sizeof *pre);
    if (!b || !s || !zones || !pre) {
        free(b); free(s); free(zones); free(pre);
        return NULL;
    }
    b->samples = s; b->nsamples = total;
    b->zones = zones; b->presets = pre;

    /* one cycle each: the pulses (no DC: the output's own coupling takes
     * it off), then the triangle's 32 steps */
    uint32_t at = 0, pulse_at[4], tri_at;
    for (int d = 0; d < 4; d++) {
        double high = 0;
        for (int k = 0; k < 8; k++) high += duty_seq[d][k];
        high /= 8.0;
        pulse_at[d] = at;
        for (int i = 0; i < CYCLE; i++)
            s[at++] = (int16_t)lrint((duty_seq[d][i * 8 / CYCLE] - high) * AMP);
    }
    tri_at = at;
    for (int i = 0; i < CYCLE; i++) {
        int step = i * 32 / CYCLE;
        int v = step < 16 ? 15 - step : step - 16;
        s[at++] = (int16_t)lrint((v - 7.5) / 15.0 * AMP);
    }
    uint32_t long_at = at, long_n = lfsr_run(false, s + at, N_LONG);
    at += N_LONG;
    uint32_t short_at = at, short_n = lfsr_run(true, s + at, N_SHORT);
    at += N_SHORT;
    /* the kick: a sine falling from 135 to 45 Hz, fading out */
    uint32_t kick_at = at;
    double ph = 0;
    for (uint32_t i = 0; i < N_KICK; i++) {
        double t = (double)i / RATE;
        ph += 2 * M_PI * (45.0 + 90.0 * exp(-t / 0.04)) / RATE;
        s[at++] = (int16_t)lrint(sin(ph) * exp(-t / 0.12) * AMP);
    }

    /* the cycle (CYCLE samples at RATE) is f0; key 60 is to sound at
     * middle C */
    float c4 = (float)(1200.0 * log2(261.6255653 / ((double)RATE / CYCLE)));
    uint32_t nz = 0;
    int np = 0;
    struct { int prog; uint32_t start; float atten; } tonal[] = {
        { nes_sf2_pulse_prog[0], pulse_at[0], 0 }, { nes_sf2_pulse_prog[1], pulse_at[1], 0 },
        { nes_sf2_pulse_prog[2], pulse_at[2], 0 }, { nes_sf2_pulse_prog[3], pulse_at[3], 0 },
        /* the triangle is 1.6 times a pulse in the APU's mix; the cycle
         * here is twice */
        { NES_SF2_TRI_PROG, tri_at, 19 },
        { 74, tri_at, 19 },   /* midi-mariones' (BasicNES's) triangle: Recorder */
    };
    for (size_t i = 0; i < sizeof tonal / sizeof *tonal; i++) {
        Sf2Zone z = zone(tonal[i].start, CYCLE, true, RATE);
        z.tune = c4;
        z.attenuation = tonal[i].atten;
        zones[nz] = z;
        pre[np] = (Sf2Preset){ .bank = 0, .program = (uint16_t)tonal[i].prog,
                               .zone_first = nz++, .zone_count = 1 };
        snprintf(pre[np].name, sizeof pre[np].name, "NES %d", tonal[i].prog);
        np++;
    }
    /* midi-mariones' (BasicNES's) noise: Gunshot, a melodic channel playing
     * the period's tone - the noise, faster for higher notes: its key 81 is
     * period index 1 (what BasicNES makes of it) */
    {
        Sf2Zone z = zone(long_at, long_n, true, (uint32_t)lrint(cpu_hz / noise_period[1]));
        z.root_key = 81;
        zones[nz] = z;
        pre[np] = (Sf2Preset){ .bank = 0, .program = 127, .zone_first = nz++, .zone_count = 1 };
        snprintf(pre[np].name, sizeof pre[np].name, "NES noise");
        np++;
    }

    /* the drum kit: the noise at its period for each of its keys, then the
     * DMC's drums */
    uint32_t kit = nz;
    bool have[128] = { false };
    for (int mode = 0; mode < 2; mode++)
        for (int p = 0; p < 16; p++) {
            int key = nes_sf2_noise_key[mode][p];
            if (have[key]) continue;
            have[key] = true;
            uint32_t rate = (uint32_t)lrint(cpu_hz / noise_period[p]);
            zones[nz++] = mode ? drum(short_at, short_n, true, rate, key, 0.4)
                               : drum(long_at, long_n, true, rate, key, 0.6);
        }
    static const struct { uint8_t key; int16_t tune; } dmc[] = {
        { 35, 0 }, { 45, 1200 }, { 47, 1500 }, { 48, 1700 }, { 50, 1900 },
    };
    for (size_t i = 0; i < sizeof dmc / sizeof *dmc; i++) {
        if (have[dmc[i].key]) continue;
        have[dmc[i].key] = true;
        Sf2Zone z = drum(kick_at, N_KICK, false, RATE, dmc[i].key, 1.0);
        z.tune = dmc[i].tune;
        z.attenuation = 60;   /* a pulse's swing */
        zones[nz++] = z;
    }
    for (int i = 0; i < NES_SF2_DMC_KEYS; i++) {   /* the rest: crashes */
        int key = nes_sf2_dmc_key[i];
        if (have[key]) continue;
        have[key] = true;
        zones[nz++] = drum(long_at, long_n, true, (uint32_t)lrint(cpu_hz / noise_period[0]),
                           key, 1.5);
    }
    pre[np] = (Sf2Preset){ .bank = 128, .program = 0, .zone_first = kit,
                           .zone_count = nz - kit };
    snprintf(pre[np].name, sizeof pre[np].name, "NES drums");
    np++;
    b->nzones = nz;

    /* sorted by (bank, program), as sf2_find_preset() wants */
    for (int i = 1; i < np; i++)
        for (int j = i; j > 0 && (pre[j - 1].bank > pre[j].bank ||
                 (pre[j - 1].bank == pre[j].bank && pre[j - 1].program > pre[j].program)); j--) {
            Sf2Preset t = pre[j]; pre[j] = pre[j - 1]; pre[j - 1] = t;
        }
    b->npresets = np;
    return b;
}
