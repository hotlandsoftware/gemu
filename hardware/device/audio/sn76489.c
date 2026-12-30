/* The SN76489 family as a core device: see sn76489.h.
 *
 * Every counter decrements once per sixteen input clocks (one sample of the
 * stream).  A tone channel's output flips each time its counter runs out
 * and reloads N (period 2N samples: clock / (32 N)); the noise channel's
 * counter does the same with 16, 32 or 64, or follows tone 3's, and its
 * shift register steps on each rising edge, its low bit the output.  Noise
 * register taps and length as MAME characterises the parts (sn76496.cpp). */
#include "audio/sn76489.h"
#include "gemu/dev/line.h"
#include "gemu/dev/option.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* A channel at full volume: its square wave about as loud as the PC
 * speaker's (pc_speaker.c), the four together still short of full scale. */
#define SN_CHANNEL_LEVEL 0.2f

typedef struct {
    GemuStream *stream;
    GemuLineIn *enable_in;
    uint32_t    feedback;           /* the shift register's top bit (its length) */
    uint32_t    tap1, tap2;         /* white noise: tap1 XOR tap2 */
    /* chip state */
    uint16_t    period[4];          /* tone N (10 bits); [3] the noise control (3 bits) */
    uint8_t     atten[4];           /* 0 loudest .. 15 off */
    uint16_t    count[4];
    uint8_t     out[4];             /* each channel's square output (noise: the register's bit 0) */
    uint32_t    lfsr;
    uint8_t     latch;              /* register last latched: channel * 2 + (1 = attenuator) */
    bool        enabled;
    float       x1, y1, r;          /* DC blocker */
} Sn;

static float level[16];

static uint16_t tone_period(uint16_t n) { return n ? n : 0x400; }

static uint16_t noise_period(const Sn *p) {
    unsigned rate = p->period[3] & 3;
    return rate == 3 ? tone_period(p->period[2]) : (uint16_t)(16u << rate);
}

static void step_noise(Sn *p) {
    bool white = (p->period[3] & 4) != 0;
    bool fb = white ? ((p->lfsr & p->tap1) != 0) != ((p->lfsr & p->tap2) != 0)
                    : (p->lfsr & 1) != 0;
    p->lfsr = (p->lfsr >> 1) | (fb ? p->feedback : 0);
    p->out[3] = p->lfsr & 1;
}

static void sn_update(void *ud, float *const *outs, unsigned n) {
    Sn *p = ud;
    float *o = outs[0];
    bool follow = (p->period[3] & 3) == 3;
    for (unsigned i = 0; i < n; i++) {
        for (int c = 0; c < 3; c++)
            if (--p->count[c] == 0) {
                p->count[c] = tone_period(p->period[c]);
                p->out[c] ^= 1;
                /* noise following tone 3 steps on its rising edges */
                if (c == 2 && follow && p->out[2]) step_noise(p);
            }
        if (!follow && --p->count[3] == 0) {
            p->count[3] = noise_period(p);
            step_noise(p);
        }
        float x = 0.0f;
        if (p->enabled)
            for (int c = 0; c < 4; c++)
                if (p->out[c]) x += level[p->atten[c]];
        float y = x - p->x1 + p->r * p->y1;     /* the output's coupling */
        if (fabsf(y) < 1e-9f) y = 0.0f;
        p->x1 = x;
        p->y1 = y;
        o[i] = y;
    }
}

static void sn_write(Sn *p, uint8_t v) {
    gemu_stream_update(p->stream);              /* up to now with the old settings */
    if (v & 0x80) {
        p->latch = (uint8_t)((v >> 4) & 7);
        int ch = p->latch >> 1;
        if (p->latch & 1) {
            p->atten[ch] = v & 0x0F;
        } else if (ch < 3) {
            p->period[ch] = (uint16_t)((p->period[ch] & 0x3F0) | (v & 0x0F));
        } else {
            p->period[3] = v & 7;
            p->lfsr = p->feedback;              /* a noise write restarts the register */
        }
        return;
    }
    int ch = p->latch >> 1;                      /* a data byte: the latched register */
    if (p->latch & 1) {
        p->atten[ch] = v & 0x0F;
    } else if (ch < 3) {
        p->period[ch] = (uint16_t)((p->period[ch] & 0x00F) | ((v & 0x3F) << 4));
    } else {
        p->period[3] = v & 7;
        p->lfsr = p->feedback;
    }
}

void gemu_sn76489_write(GemuDevice *d, uint8_t val) { sn_write(d->priv, val); }

static void io_w8(void *ud, uint64_t off, uint8_t v) { (void)off; gemu_sn76489_write(ud, v); }
const GemuHandlers gemu_sn76489_io = { .w8 = io_w8 };

static void enable_changed(void *ud, int idx, bool lvl) {
    (void)idx;
    Sn *p = ud;
    if (lvl == p->enabled) return;
    gemu_stream_update(p->stream);
    p->enabled = lvl;
}

static const GemuOptionDef sn_opts[] = {
    { "clock", "the input clock, Hz", GEMU_OPT_INT, "3579545", 100000, 8000000, NULL },
    { NULL, NULL, 0, NULL, 0, 0, NULL },
};

static bool sn_init_common(GemuDevice *d, uint32_t feedback, uint32_t tap1, uint32_t tap2) {
    Sn *p = d->priv;
    if (level[0] == 0.0f)                        /* 2 dB per step, 15 off */
        for (int i = 0; i < 15; i++)
            level[i] = SN_CHANNEL_LEVEL * powf(10.0f, -0.1f * (float)i);
    p->feedback = feedback;
    p->tap1 = tap1;
    p->tap2 = tap2;
    unsigned rate = (unsigned)(gemu_opt_int(d, "clock") / 16);
    p->r = (float)(1.0 - 2.0 * 3.14159265358979 * 20.0 / rate);
    if (!(p->stream = gemu_stream_new(d, "out", 1, rate, sn_update, p)) ||
        !(p->enable_in = gemu_line_in(d, "enable", enable_changed, p, 0)))
        return false;
    gemu_line_in_set_default(p->enable_in, true);
    return GEMU_STATE_ARRAY(d, "period", p->period) && GEMU_STATE_ARRAY(d, "atten", p->atten) &&
           GEMU_STATE_ARRAY(d, "count", p->count) && GEMU_STATE_ARRAY(d, "out", p->out) &&
           GEMU_STATE_VAR(d, "lfsr", p->lfsr) && GEMU_STATE_VAR(d, "latch", p->latch) &&
           GEMU_STATE_VAR(d, "enabled", p->enabled) && GEMU_STATE_VAR(d, "x1", p->x1) &&
           GEMU_STATE_VAR(d, "y1", p->y1);
}

static bool sn76496_init(GemuDevice *d) { return sn_init_common(d, 0x10000u, 0x04u, 0x08u); }
static bool sn76489_init(GemuDevice *d) { return sn_init_common(d, 0x4000u, 0x01u, 0x02u); }

/* Power-on: the attenuators are undefined on the chip (the PCjr's POST
 * turns them off first thing); here they start off. */
static void sn_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    Sn *p = d->priv;
    gemu_stream_update(p->stream);
    for (int c = 0; c < 4; c++) {
        p->period[c] = 0;
        p->atten[c] = 15;
        p->count[c] = 1;
        p->out[c] = 0;
    }
    p->lfsr = p->feedback;
    p->latch = 0;
    p->enabled = gemu_line_in_level(p->enable_in);
}

static void sn_describe(GemuDevice *d, char *buf, size_t len) {
    const Sn *p = d->priv;
    static const char *const rate[] = { "/512", "/1024", "/2048", "tone 3" };
    snprintf(buf, len,
             "tone 1 N=%u att %u, tone 2 N=%u att %u, tone 3 N=%u att %u\n"
             "noise %s %s att %u; output %s",
             p->period[0], p->atten[0], p->period[1], p->atten[1], p->period[2], p->atten[2],
             (p->period[3] & 4) ? "white" : "periodic", rate[p->period[3] & 3], p->atten[3],
             p->enabled ? "enabled" : "muted (multiplexer)");
}

const GemuDeviceType gemu_sn76496_type = {
    .name = "sn76496", .desc = "TI SN76496 sound generator", .size = sizeof(Sn),
    .options = sn_opts, .init = sn76496_init, .reset = sn_reset, .describe = sn_describe,
};
const GemuDeviceType gemu_sn76489_type = {
    .name = "sn76489", .desc = "TI SN76489 sound generator", .size = sizeof(Sn),
    .options = sn_opts, .init = sn76489_init, .reset = sn_reset, .describe = sn_describe,
};
