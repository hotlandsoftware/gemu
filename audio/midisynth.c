/*
 * General MIDI synthesizer on a SoundFont 2 bank - see midisynth.h.
 *
 * Voices are rendered in fixed blocks of BLOCK frames.  Envelopes, LFOs,
 * pitch, pan and filter coefficients are evaluated once per block; the
 * voice gain is ramped linearly across the block, so envelope steps never
 * click.  Samples are read with linear interpolation from a 32.32 fixed
 * point position.  Default SF2 modulators are applied in code:
 *   velocity      -> attenuation (concave, 960 cB) and filter cutoff (-2400 c)
 *   CC7, CC11     -> attenuation (concave, 960 cB each)
 *   CC10          -> pan
 *   pitch wheel   -> pitch, scaled by RPN 0 (bend range)
 *   CC1, pressure -> vibrato LFO depth (50 cents each)
 *   CC91          -> reverb send (20 %, added to the zone's own)
 * The reverb is Freeverb (Jezar's public domain design, as FluidSynth 1.x
 * has it) on one mono send bus; channels start at CC91 = 40 (GS, GM2).
 */
#include "midisynth.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef MSYNTH_BLOCK
#define MSYNTH_BLOCK 32
#endif
#define BLOCK      MSYNTH_BLOCK
#define MAX_POLY   256
#define MAX_SLOTS  (MAX_POLY + 32)   /* extra slots for voices fading out */
#define FADE_SEC   0.004f            /* fade of a killed/stolen voice */
#define SILENT_CB  960.0f            /* envelope attenuation that ends a voice */

enum { ST_DELAY, ST_ATTACK, ST_HOLD, ST_DECAY, ST_SUSTAIN, ST_RELEASE, ST_DONE };

typedef struct {
    const Sf2Zone *z;
    uint8_t  active, ch, key, vel;
    uint8_t  released, sustained, dying, filt;
    uint8_t  vstage, mstage, ended;
    uint32_t serial;
    uint64_t pos;                 /* 32.32 sample position */
    float    note_cents, rate_ratio, base_atten, fc_base;
    float    v_delay, v_attack, v_hold, v_decay, v_release, v_sus;
    float    v_t, v_cb;
    float    m_delay, m_attack, m_hold, m_decay, m_release, m_sus;
    float    m_t, m_val, m_rel_start;
    float    vib_delay, vib_inc, vib_phase;
    float    mlfo_delay, mlfo_inc, mlfo_phase;
    float    gl, gr, grv, die;
    float    q_lin, q_gain, last_fc;
    float    b0, b1, b2, a1, a2, x1, x2, y1, y2;
} Voice;

typedef struct {
    uint8_t  program, bank, pressure;
    uint8_t  cc[128];
    uint16_t bend, rpn;
    int      preset;              /* index into bank->presets or -1 */
    int      bend_range;          /* cents */
    float    atten, pan, bend_cents, vib_depth, rev_send;
} Channel;

/* ---- reverb (Freeverb) ------------------------------------------------- */

#define RV_COMBS 8
#define RV_APS   4
#define RV_SPREAD 23
static const int rv_comb_len[RV_COMBS] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
static const int rv_ap_len[RV_APS] = { 556, 441, 341, 225 };

typedef struct {
    float *buf;
    int    len, idx;
    float  store;                 /* combs: the damping filter's */
} RvLine;

typedef struct {
    RvLine comb[2][RV_COMBS], ap[2][RV_APS];
    float *mem;
    float  room, damp, width, level, extra;   /* extra: send added to every voice's */
    float  feedback, damp1, damp2, wet1, wet2;
} Reverb;

static void rv_update(Reverb *r)
{
    r->feedback = r->room * 0.28f + 0.7f;
    r->damp1 = r->damp * 0.4f;
    r->damp2 = 1.0f - r->damp1;
    float wet = r->level * 3.0f / (1.0f + r->width);
    r->wet1 = wet * (r->width / 2.0f + 0.5f);
    r->wet2 = wet * ((1.0f - r->width) / 2.0f);
}

static int rv_init(Reverb *r, int rate)
{
    double k = (double)rate / 44100.0;
    size_t total = 0;
    int lens[2][RV_COMBS + RV_APS];
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < RV_COMBS; i++)
            total += (size_t)(lens[c][i] = (int)((rv_comb_len[i] + c * RV_SPREAD) * k + 0.5) + 1);
        for (int i = 0; i < RV_APS; i++)
            total += (size_t)(lens[c][RV_COMBS + i] = (int)((rv_ap_len[i] + c * RV_SPREAD) * k + 0.5) + 1);
    }
    if (!(r->mem = calloc(total, sizeof *r->mem)))
        return 0;
    float *m = r->mem;
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < RV_COMBS + RV_APS; i++) {
            RvLine *l = i < RV_COMBS ? &r->comb[c][i] : &r->ap[c][i - RV_COMBS];
            l->buf = m;
            l->len = lens[c][i];
            m += l->len;
        }
    }
    r->room = 0.2f;               /* FluidSynth's defaults */
    r->damp = 0.0f;
    r->width = 0.5f;
    r->level = 0.9f;
    rv_update(r);
    return 1;
}

static void rv_clear(Reverb *r)
{
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < RV_COMBS; i++) {
            memset(r->comb[c][i].buf, 0, sizeof(float) * (size_t)r->comb[c][i].len);
            r->comb[c][i].idx = 0;
            r->comb[c][i].store = 0.0f;
        }
        for (int i = 0; i < RV_APS; i++) {
            memset(r->ap[c][i].buf, 0, sizeof(float) * (size_t)r->ap[c][i].len);
            r->ap[c][i].idx = 0;
        }
    }
}

/* The send bus in, the wet signal added to mix */
static void rv_run(Reverb *r, const float *in, float *mix, int n)
{
    if (r->level <= 0.0f)
        return;
    for (int i = 0; i < n; i++) {
        float x = in[i] * 2.0f * 0.015f;
        float out[2];
        for (int c = 0; c < 2; c++) {
            float acc = 0.0f;
            for (int j = 0; j < RV_COMBS; j++) {
                RvLine *l = &r->comb[c][j];
                float o = l->buf[l->idx];
                l->store = o * r->damp2 + l->store * r->damp1;
                if (fabsf(l->store) < 1e-20f) l->store = 0.0f;
                l->buf[l->idx] = x + l->store * r->feedback;
                if (++l->idx >= l->len) l->idx = 0;
                acc += o;
            }
            for (int j = 0; j < RV_APS; j++) {
                RvLine *l = &r->ap[c][j];
                float b = l->buf[l->idx];
                if (fabsf(b) < 1e-20f) b = 0.0f;
                l->buf[l->idx] = acc + b * 0.5f;
                if (++l->idx >= l->len) l->idx = 0;
                acc = b - acc;
            }
            out[c] = acc;
        }
        mix[2 * i]     += out[0] * r->wet1 + out[1] * r->wet2;
        mix[2 * i + 1] += out[1] * r->wet1 + out[0] * r->wet2;
    }
}

struct MidiSynth {
    const Sf2Bank *bank;
    int      rate, poly;
    float    gain, master;
    uint32_t serial;
    Channel  ch[16];
    Voice    v[MAX_SLOTS];
    float    panl[1001], panr[1001];
    float    mix[BLOCK * 2];      /* the current block, ready for output */
    float    rev_in[BLOCK];       /* the reverb send bus, this block */
    Reverb   rev;
    int      mix_pos;             /* frames of mix already handed out */
};

/* ---- helpers ------------------------------------------------------------ */

static float cb2amp(float cb) { return cb >= 1440.0f ? 0.0f : powf(10.0f, -cb / 200.0f); }
static float amp2cb(float a)  { return a <= 1e-7f ? 1440.0f : -200.0f * log10f(a); }

static float tc2samples(const MidiSynth *s, float tc)
{
    if (tc <= -12000.0f) return 0.0f;
    return (float)s->rate * exp2f(tc / 1200.0f);
}

/* Concave attenuation of a 0..127 controller, cB. */
static float concave_cb(int v)
{
    if (v <= 0) return 1440.0f;
    if (v >= 127) return 0.0f;
    return -400.0f * log10f((float)v / 127.0f);
}

static float lfo_tri(float ph)   /* phase 0..1 -> triangle starting at 0 going up */
{
    return ph < 0.25f ? 4.0f * ph : ph < 0.75f ? 2.0f - 4.0f * ph : 4.0f * ph - 4.0f;
}

/* ---- channels ----------------------------------------------------------- */

static void ch_update(Channel *c)
{
    c->atten = concave_cb(c->cc[7]) + concave_cb(c->cc[11]);
    c->pan = (float)(c->cc[10] - 64) * (500.0f / 64.0f);
    c->bend_cents = (float)((int)c->bend - 8192) * (float)c->bend_range / 8192.0f;
    c->vib_depth = (float)c->cc[1] * (50.0f / 127.0f) + (float)c->pressure * (50.0f / 127.0f);
    c->rev_send = (float)c->cc[91] * (200.0f / 127.0f);
}

static void ch_resolve(MidiSynth *s, int n)
{
    Channel *c = &s->ch[n];
    const Sf2Bank *b = s->bank;
    int idx;
    if (n == 9) {
        idx = sf2_find_preset(b, 128, c->program);
        if (idx < 0) idx = sf2_find_preset(b, 128, 0);
        if (idx < 0) idx = sf2_find_preset(b, 0, c->program);
    } else {
        idx = sf2_find_preset(b, c->bank, c->program);
        if (idx < 0) idx = sf2_find_preset(b, 0, c->program);
    }
    if (idx < 0) idx = sf2_find_preset(b, 0, 0);
    if (idx < 0) idx = b->npresets > 0 ? 0 : -1;
    c->preset = idx;
}

static void ch_reset_controllers(Channel *c)
{
    c->cc[1] = 0;
    c->cc[11] = 127;
    c->cc[64] = c->cc[65] = c->cc[66] = c->cc[67] = 0;
    c->bend = 8192;
    c->pressure = 0;
    c->rpn = 0x3fff;
    c->cc[100] = c->cc[101] = 127;
    ch_update(c);
}

static void ch_defaults(MidiSynth *s, int n)
{
    Channel *c = &s->ch[n];
    memset(c, 0, sizeof *c);
    c->cc[7] = 100;
    c->cc[10] = 64;
    c->cc[91] = 40;
    c->bend_range = 200;
    ch_reset_controllers(c);
    ch_resolve(s, n);
}

/* ---- voices ------------------------------------------------------------- */

static void voice_release(Voice *v)
{
    if (v->released) return;
    v->released = 1;
    v->sustained = 0;
    v->vstage = ST_RELEASE;
    v->v_t = 0.0f;
    v->mstage = ST_RELEASE;
    v->m_t = 0.0f;
    v->m_rel_start = v->m_val;
}

static void voice_kill(Voice *v)
{
    if (!v->dying) { v->dying = 1; v->die = 1.0f; }
}

static Voice *voice_alloc(MidiSynth *s, uint32_t serial)
{
    int count = 0;
    Voice *victim = NULL;
    float best = 0.0f;
    for (int i = 0; i < MAX_SLOTS; i++) {
        Voice *v = &s->v[i];
        if (!v->active || v->dying) continue;
        count++;
        if (v->serial == serial) continue;
        float score = v->gl + v->gr;
        if (v->released) score *= 0.25f;
        if (!victim || score < best || (score == best && v->serial < victim->serial)) {
            victim = v;
            best = score;
        }
    }
    if (count >= s->poly) {
        if (!victim) return NULL;
        voice_kill(victim);
    }
    for (int i = 0; i < MAX_SLOTS; i++)
        if (!s->v[i].active) return &s->v[i];
    /* every slot busy: hard-cut the most faded dying voice */
    Voice *d = NULL;
    for (int i = 0; i < MAX_SLOTS; i++)
        if (s->v[i].dying && (!d || s->v[i].die < d->die)) d = &s->v[i];
    return d;
}

static void voice_start(MidiSynth *s, const Sf2Zone *z, int ch, int key, int vel, uint32_t serial)
{
    Voice *v = voice_alloc(s, serial);
    if (!v) return;
    memset(v, 0, sizeof *v);
    int k = z->fixed_key >= 0 ? z->fixed_key : key;
    int vl = z->fixed_vel >= 0 ? z->fixed_vel : vel;
    v->z = z;
    v->active = 1;
    v->ch = (uint8_t)ch;
    v->key = (uint8_t)key;
    v->vel = (uint8_t)vl;
    v->serial = serial;
    v->pos = (uint64_t)z->start << 32;
    v->note_cents = (float)(k - z->root_key) * z->scale_tuning + z->tune;
    v->rate_ratio = (float)z->sample_rate / (float)s->rate;
    v->base_atten = z->attenuation + concave_cb(vl);

    float kd = (float)(60 - k);
    v->v_delay   = tc2samples(s, z->vol_delay);
    v->v_attack  = tc2samples(s, z->vol_attack);
    v->v_hold    = tc2samples(s, z->vol_hold + z->vol_key_hold * kd);
    v->v_decay   = tc2samples(s, z->vol_decay + z->vol_key_decay * kd);
    v->v_release = tc2samples(s, z->vol_release);
    if (v->v_release < 0.002f * (float)s->rate) v->v_release = 0.002f * (float)s->rate;
    v->v_sus = z->vol_sustain;
    v->vstage = ST_DELAY;
    v->v_cb = 1440.0f;

    v->m_delay   = tc2samples(s, z->mod_delay);
    v->m_attack  = tc2samples(s, z->mod_attack);
    v->m_hold    = tc2samples(s, z->mod_hold + z->mod_key_hold * kd);
    v->m_decay   = tc2samples(s, z->mod_decay + z->mod_key_decay * kd);
    v->m_release = tc2samples(s, z->mod_release);
    v->m_sus = 1.0f - z->mod_sustain / 1000.0f;
    v->mstage = ST_DELAY;

    v->vib_delay  = tc2samples(s, z->vib_delay);
    v->vib_inc    = 8.176f * exp2f(z->vib_freq / 1200.0f) / (float)s->rate;
    v->mlfo_delay = tc2samples(s, z->mlfo_delay);
    v->mlfo_inc   = 8.176f * exp2f(z->mlfo_freq / 1200.0f) / (float)s->rate;

    v->fc_base = z->filter_fc;
    if (z->filter_fc < 13500.0f)
        v->fc_base -= 2400.0f * (1.0f - (float)vl / 127.0f);
    v->filt = z->filter_fc < 13500.0f || z->modenv_to_fc != 0.0f || z->mlfo_to_fc != 0.0f;
    /* spec: Q is the peak height above DC gain at the cutoff, so 0 cB = Q 1 */
    v->q_lin = powf(10.0f, z->filter_q / 200.0f);
    v->q_gain = v->q_lin > 1.0f ? 1.0f / sqrtf(v->q_lin) : 1.0f;
    v->last_fc = -1.0f;
}

/* Advance the volume envelope by n samples; leaves v_cb at the new point. */
static void vol_env(Voice *v, float n)
{
    v->v_t += n;
    for (;;) {
        switch (v->vstage) {
        case ST_DELAY:
            if (v->v_t < v->v_delay) { v->v_cb = 1440.0f; return; }
            v->v_t -= v->v_delay; v->vstage = ST_ATTACK; continue;
        case ST_ATTACK:
            if (v->v_t < v->v_attack) { v->v_cb = amp2cb(v->v_t / v->v_attack); return; }
            v->v_t -= v->v_attack; v->vstage = ST_HOLD; continue;
        case ST_HOLD:
            if (v->v_t < v->v_hold) { v->v_cb = 0.0f; return; }
            v->v_t -= v->v_hold; v->vstage = ST_DECAY; continue;
        case ST_DECAY: {
            float cb = v->v_decay > 0.0f ? v->v_t / v->v_decay * 1000.0f : 1e9f;
            if (cb < v->v_sus) { v->v_cb = cb; return; }
            v->vstage = ST_SUSTAIN; continue;
        }
        case ST_SUSTAIN:
            v->v_cb = v->v_sus;
            if (v->v_cb >= SILENT_CB) v->vstage = ST_DONE;
            return;
        case ST_RELEASE: {
            /* v_cb holds the level the release started from on entry */
            float start = v->v_cb;
            v->v_cb = start + n / v->v_release * 1000.0f;
            v->v_t = 0.0f;
            if (v->v_cb >= SILENT_CB) v->vstage = ST_DONE;
            return;
        }
        default:
            v->v_cb = 1440.0f;
            return;
        }
    }
}

/* Modulation envelope value now, then advance by n. */
static float mod_env(Voice *v, float n)
{
    float val;
    for (;;) {
        switch (v->mstage) {
        case ST_DELAY:
            if (v->m_t < v->m_delay) { val = 0.0f; goto out; }
            v->m_t -= v->m_delay; v->mstage = ST_ATTACK; continue;
        case ST_ATTACK:
            if (v->m_t < v->m_attack) { val = v->m_t / v->m_attack; goto out; }
            v->m_t -= v->m_attack; v->mstage = ST_HOLD; continue;
        case ST_HOLD:
            if (v->m_t < v->m_hold) { val = 1.0f; goto out; }
            v->m_t -= v->m_hold; v->mstage = ST_DECAY; continue;
        case ST_DECAY:
            val = v->m_decay > 0.0f ? 1.0f - v->m_t / v->m_decay : -1.0f;
            if (val > v->m_sus) goto out;
            v->mstage = ST_SUSTAIN; continue;
        case ST_SUSTAIN:
            val = v->m_sus; goto out;
        case ST_RELEASE:
            val = v->m_release > 0.0f ? v->m_rel_start - v->m_t / v->m_release : 0.0f;
            if (val < 0.0f) val = 0.0f;
            goto out;
        default:
            val = 0.0f; goto out;
        }
    }
out:
    v->m_val = val;
    v->m_t += n;
    return val;
}

static float lfo(float *delay, float *phase, float inc, int n)
{
    if (*delay > 0.0f) { *delay -= (float)n; return 0.0f; }
    float val = lfo_tri(*phase);
    *phase += inc * (float)n;
    *phase -= floorf(*phase);
    return val;
}

static void voice_filter_coefs(MidiSynth *s, Voice *v, float fc)
{
    if (fc < 1500.0f) fc = 1500.0f;
    if (fc > 13500.0f) fc = 13500.0f;
    if (fabsf(fc - v->last_fc) < 1.0f) return;
    v->last_fc = fc;
    float hz = 8.176f * exp2f(fc / 1200.0f);
    if (hz > 0.45f * (float)s->rate) hz = 0.45f * (float)s->rate;
    float w = 2.0f * 3.14159265f * hz / (float)s->rate;
    float cs = cosf(w), sn = sinf(w);
    float alpha = sn / (2.0f * v->q_lin);
    float a0 = 1.0f + alpha;
    v->b1 = (1.0f - cs) / a0 * v->q_gain;
    v->b0 = v->b2 = v->b1 * 0.5f;
    v->a1 = -2.0f * cs / a0;
    v->a2 = (1.0f - alpha) / a0;
}

static void voice_render(MidiSynth *s, Voice *v, float *mix, int n)
{
    const Sf2Zone *z = v->z;
    const Channel *c = &s->ch[v->ch];

    float vib = lfo(&v->vib_delay, &v->vib_phase, v->vib_inc, n);
    float ml = lfo(&v->mlfo_delay, &v->mlfo_phase, v->mlfo_inc, n);
    float me = mod_env(v, (float)n);

    float cents = v->note_cents + c->bend_cents + vib * (z->vib_to_pitch + c->vib_depth)
                + ml * z->mlfo_to_pitch + me * z->modenv_to_pitch;
    double ratio = exp2((double)cents / 1200.0) * v->rate_ratio;
    if (ratio > 4096.0) ratio = 4096.0;
    uint64_t step = (uint64_t)(ratio * 4294967296.0);

    vol_env(v, (float)n);
    float atten = v->v_cb + v->base_atten + c->atten + ml * z->mlfo_to_vol;
    float amp = cb2amp(atten) * s->master * (1.0f / 32768.0f);
    if (v->dying) {
        v->die -= (float)n / (FADE_SEC * (float)s->rate);
        if (v->die < 0.0f) v->die = 0.0f;
        amp *= v->die;
    }
    float pan = z->pan + c->pan;
    if (pan < -500.0f) pan = -500.0f;
    if (pan > 500.0f) pan = 500.0f;
    int pi = (int)(pan + 500.5f);
    float tl = amp * s->panl[pi], tr = amp * s->panr[pi];
    float gl = v->gl, gr = v->gr;
    float dl = (tl - gl) / (float)n, dr = (tr - gr) / (float)n;
    float send = (z->reverb_send + c->rev_send) * 0.001f + s->rev.extra;
    float trv = amp * (send > 1.0f ? 1.0f : send);
    float grv = v->grv, drv = (trv - grv) / (float)n;
    float *rev = s->rev_in;

    if (v->filt)
        voice_filter_coefs(s, v, v->fc_base + me * z->modenv_to_fc + ml * z->mlfo_to_fc);

    const int16_t *d = s->bank->samples;
    uint64_t pos = v->pos;
    uint32_t ls = z->loop_start, le = z->loop_end, end = z->end, len = le - ls;
    int looping = z->loop_mode == 1 || (z->loop_mode == 3 && !v->released);
    float b0 = v->b0, b1 = v->b1, b2 = v->b2, a1 = v->a1, a2 = v->a2;
    float x1 = v->x1, x2 = v->x2, y1 = v->y1, y2 = v->y2;
    int i;
    for (i = 0; i < n; i++) {
        uint32_t ip = (uint32_t)(pos >> 32);
        int s0, s1;
        if (looping) {
            if (ip >= le) {
                uint32_t np = ls + (ip - ls) % len;
                pos = ((uint64_t)np << 32) | (uint32_t)pos;
                ip = np;
            }
            s0 = d[ip];
            s1 = ip + 1 >= le ? d[ls] : d[ip + 1];
        } else {
            if (ip >= end) { v->ended = 1; break; }
            s0 = d[ip];
            s1 = ip + 1 < end ? d[ip + 1] : 0;
        }
        float fr = (float)(uint32_t)pos * (1.0f / 4294967296.0f);
        float x = (float)s0 + (float)(s1 - s0) * fr;
        if (v->filt) {
            float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x; y2 = y1; y1 = y;
            x = y;
        }
        gl += dl;
        gr += dr;
        grv += drv;
        mix[2 * i]     += x * gl;
        mix[2 * i + 1] += x * gr;
        rev[i]         += x * grv;
        pos += step;
    }
    if (fabsf(y1) < 1e-12f) y1 = 0.0f;
    if (fabsf(y2) < 1e-12f) y2 = 0.0f;
    v->x1 = x1; v->x2 = x2; v->y1 = y1; v->y2 = y2;
    v->pos = pos;
    v->gl = tl;
    v->gr = tr;
    v->grv = trv;
    if (v->ended || v->vstage == ST_DONE || (v->dying && v->die <= 0.0f))
        v->active = 0;
}

/* ---- public ------------------------------------------------------------- */

MidiSynth *msynth_new(const Sf2Bank *bank, int rate)
{
    if (!bank || rate < 8000 || rate > 384000) return NULL;
    MidiSynth *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->bank = bank;
    s->rate = rate;
    s->poly = 64;
    s->gain = 0.5f;
    s->mix_pos = BLOCK;
    if (!rv_init(&s->rev, rate)) {
        free(s);
        return NULL;
    }
    for (int i = 0; i <= 1000; i++) {
        float a = (float)i / 1000.0f * 1.57079633f;
        s->panl[i] = cosf(a);
        s->panr[i] = sinf(a);
    }
    msynth_reset(s);
    return s;
}

void msynth_free(MidiSynth *s)
{
    if (s)
        free(s->rev.mem);
    free(s);
}

void msynth_reset(MidiSynth *s)
{
    memset(s->v, 0, sizeof s->v);
    rv_clear(&s->rev);
    s->master = 1.0f;
    for (int i = 0; i < 16; i++) ch_defaults(s, i);
}

void msynth_set_gain(MidiSynth *s, float g) { s->gain = g; }

void msynth_set_reverb(MidiSynth *s, float room, float damp, float width, float level)
{
    Reverb *r = &s->rev;
    r->room = room < 0.0f ? 0.0f : room > 1.0f ? 1.0f : room;
    r->damp = damp < 0.0f ? 0.0f : damp > 1.0f ? 1.0f : damp;
    r->width = width < 0.0f ? 0.0f : width > 100.0f ? 100.0f : width;
    r->level = level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level;
    rv_update(r);
}

void msynth_set_reverb_send(MidiSynth *s, float extra)
{
    s->rev.extra = extra < 0.0f ? 0.0f : extra > 1.0f ? 1.0f : extra;
}

int msynth_phase(const MidiSynth *s) { return s->mix_pos % BLOCK; }

void msynth_set_phase(MidiSynth *s, int phase)
{
    phase %= BLOCK;
    if (phase < 0) phase += BLOCK;
    memset(s->mix, 0, sizeof s->mix);
    s->mix_pos = phase ? phase : BLOCK;
}

void msynth_set_polyphony(MidiSynth *s, int n)
{
    s->poly = n < 1 ? 1 : n > MAX_POLY ? MAX_POLY : n;
}

int msynth_active_voices(const MidiSynth *s)
{
    int n = 0;
    for (int i = 0; i < MAX_SLOTS; i++) n += s->v[i].active && !s->v[i].dying;
    return n;
}

static void note_off(MidiSynth *s, int ch, int key)
{
    for (int i = 0; i < MAX_SLOTS; i++) {
        Voice *v = &s->v[i];
        if (!v->active || v->dying || v->released || v->ch != ch || v->key != key) continue;
        if (s->ch[ch].cc[64] >= 64) v->sustained = 1;
        else voice_release(v);
    }
}

static void note_on(MidiSynth *s, int ch, int key, int vel)
{
    Channel *c = &s->ch[ch];
    if (c->preset < 0) return;
    const Sf2Preset *p = &s->bank->presets[c->preset];
    const Sf2Zone *zs = s->bank->zones + p->zone_first;

    for (int i = 0; i < MAX_SLOTS; i++) {        /* same note again: release it */
        Voice *v = &s->v[i];
        if (v->active && !v->dying && v->ch == ch && v->key == key) voice_release(v);
    }
    uint32_t serial = ++s->serial;
    for (uint32_t zi = 0; zi < p->zone_count; zi++) {   /* exclusive classes */
        const Sf2Zone *z = &zs[zi];
        if (!z->exclusive_class || key < z->lokey || key > z->hikey
            || vel < z->lovel || vel > z->hivel)
            continue;
        for (int i = 0; i < MAX_SLOTS; i++) {
            Voice *v = &s->v[i];
            if (v->active && v->ch == ch && v->serial != serial
                && v->z->exclusive_class == z->exclusive_class)
                voice_kill(v);
        }
    }
    for (uint32_t zi = 0; zi < p->zone_count; zi++) {
        const Sf2Zone *z = &zs[zi];
        if (key < z->lokey || key > z->hikey || vel < z->lovel || vel > z->hivel) continue;
        voice_start(s, z, ch, key, vel, serial);
    }
}

static void all_sound_off(MidiSynth *s, int ch)
{
    for (int i = 0; i < MAX_SLOTS; i++)
        if (s->v[i].active && (ch < 0 || s->v[i].ch == ch)) voice_kill(&s->v[i]);
}

static void sustain_off(MidiSynth *s, int ch)
{
    for (int i = 0; i < MAX_SLOTS; i++) {
        Voice *v = &s->v[i];
        if (v->active && v->ch == ch && v->sustained) voice_release(v);
    }
}

static void control(MidiSynth *s, int ch, int cc, int val)
{
    Channel *c = &s->ch[ch];
    switch (cc) {
    case 6:
        if (c->rpn == 0) c->bend_range = val * 100 + c->bend_range % 100;
        break;
    case 38:
        if (c->rpn == 0) c->bend_range = c->bend_range / 100 * 100 + (val > 99 ? 99 : val);
        break;
    case 64:
        if (val < 64) sustain_off(s, ch);
        break;
    case 98: case 99:
        c->rpn = 0x3fff;
        break;
    case 100:
        c->rpn = (uint16_t)((c->rpn & 0x3f80) | val);
        break;
    case 101:
        c->rpn = (uint16_t)((c->rpn & 0x7f) | val << 7);
        break;
    case 120:
        all_sound_off(s, ch);
        return;
    case 121:
        ch_reset_controllers(c);
        sustain_off(s, ch);
        return;
    case 123: case 124: case 125: case 126: case 127:
        for (int i = 0; i < MAX_SLOTS; i++) {
            Voice *v = &s->v[i];
            if (v->active && !v->dying && v->ch == ch && !v->released) {
                if (c->cc[64] >= 64) v->sustained = 1;
                else voice_release(v);
            }
        }
        return;
    }
    if (cc == 0) c->bank = (uint8_t)val;
    c->cc[cc] = (uint8_t)val;
    ch_update(c);
}

void msynth_msg(MidiSynth *s, uint8_t status, uint8_t d1, uint8_t d2)
{
    int ch = status & 15;
    d1 &= 127;
    d2 &= 127;
    Channel *c = &s->ch[ch];
    switch (status & 0xf0) {
    case 0x80: note_off(s, ch, d1); break;
    case 0x90: if (d2) note_on(s, ch, d1, d2); else note_off(s, ch, d1); break;
    case 0xb0: control(s, ch, d1, d2); break;
    case 0xc0: c->program = d1; ch_resolve(s, ch); break;
    case 0xd0: c->pressure = d1; ch_update(c); break;
    case 0xe0: c->bend = (uint16_t)(d1 | d2 << 7); ch_update(c); break;
    default: break;
    }
}

void msynth_sysex(MidiSynth *s, const uint8_t *d, size_t n)
{
    if (!d) return;
    if (n && d[0] == 0xf0) { d++; n--; }
    int reset = 0;
    if (n >= 4 && d[0] == 0x7e && d[2] == 0x09 && (d[3] == 0x01 || d[3] == 0x03))
        reset = 1;                                       /* GM / GM2 on */
    else if (n >= 8 && d[0] == 0x41 && d[2] == 0x42 && d[3] == 0x12 && d[4] == 0x40
             && d[5] == 0x00 && d[6] == 0x7f && d[7] == 0x00)
        reset = 1;                                       /* GS reset */
    else if (n >= 7 && d[0] == 0x43 && (d[1] & 0xf0) == 0x10 && d[2] == 0x4c
             && d[3] == 0 && d[4] == 0 && d[5] == 0x7e && d[6] == 0)
        reset = 1;                                       /* XG system on */
    else if (n >= 6 && d[0] == 0x7f && d[2] == 0x04 && d[3] == 0x01) {
        int vol = (d[4] & 127) | (d[5] & 127) << 7;      /* master volume */
        s->master = (float)vol / 16383.0f;
    }
    if (reset) {
        all_sound_off(s, -1);
        for (int i = 0; i < 16; i++) ch_defaults(s, i);
    }
}

void msynth_render(MidiSynth *s, float *out, int frames)
{
    /* Always synthesize whole BLOCKs, so the output does not depend on how
     * the caller splits its render calls; messages take effect at the next
     * block boundary (at most BLOCK-1 frames late). */
    while (frames > 0) {
        if (s->mix_pos == BLOCK) {
            memset(s->mix, 0, sizeof s->mix);
            memset(s->rev_in, 0, sizeof s->rev_in);
            for (int i = 0; i < MAX_SLOTS; i++)
                if (s->v[i].active) voice_render(s, &s->v[i], s->mix, BLOCK);
            rv_run(&s->rev, s->rev_in, s->mix, BLOCK);
            for (int i = 0; i < 2 * BLOCK; i++) s->mix[i] *= s->gain;
            s->mix_pos = 0;
        }
        int n = BLOCK - s->mix_pos;
        if (n > frames) n = frames;
        memcpy(out, s->mix + 2 * s->mix_pos, sizeof(float) * 2 * (size_t)n);
        s->mix_pos += n;
        out += 2 * n;
        frames -= n;
    }
}
