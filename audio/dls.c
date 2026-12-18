/* DLS Level 1 banks - see dls.h. */
#include "dls.h"
#include "gemu/bytes.h"
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLE_PAD 64   /* zeros after the samples, as sf2.c leaves */

static void seterr(char *err, size_t errlen, const char *fmt, ...) {
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

/* ── RIFF ────────────────────────────────────────────────────────────────── */

typedef struct { const uint8_t *p; uint32_t n; } Ck;   /* a chunk's data */

/* The chunks in [p, p+n) one by one: *at starts at 0.  For a LIST, the
 * data starts after its type, which goes into type. */
static bool next_ck(const uint8_t *p, uint32_t n, uint32_t *at, char id[5], char type[5], Ck *c) {
    if (*at + 8 > n) return false;
    const uint8_t *h = p + *at;
    uint32_t sz = gemu_get_le32(h + 4);
    if (sz > n - *at - 8) sz = n - *at - 8;
    memcpy(id, h, 4); id[4] = 0;
    type[0] = 0;
    c->p = h + 8; c->n = sz;
    if (!strcmp(id, "LIST") && sz >= 4) {
        memcpy(type, h + 8, 4); type[4] = 0;
        c->p += 4; c->n -= 4;
    }
    *at += 8 + sz + (sz & 1);
    return true;
}

/* The first chunk `id` (or LIST of type `id`) in [p, p+n). */
static bool find_ck(Ck in, const char *id, Ck *out) {
    uint32_t at = 0;
    char cid[5], type[5];
    Ck c;
    while (next_ck(in.p, in.n, &at, cid, type, &c))
        if (!strcmp(cid, id) || (!strcmp(cid, "LIST") && !strcmp(type, id))) {
            *out = c;
            return true;
        }
    return false;
}

/* ── Articulation: DLS connections into SF2 values ───────────────────────── */

typedef struct {
    float eg1_attack, eg1_decay, eg1_sustain, eg1_release;   /* tc; sustain cB */
    float eg2_attack, eg2_decay, eg2_sustain, eg2_release;   /* tc; sustain 0.1 % of decrease */
    float eg1_key_decay, eg2_key_decay;                      /* tc per key */
    float lfo_freq, lfo_delay;                               /* abs cents, tc */
    float lfo_pitch, lfo_atten, eg2_pitch;                   /* cents, cB, cents */
    float pan;                                               /* 0.1 % */
} Art;

static void art_defaults(Art *a) {
    memset(a, 0, sizeof *a);
    a->eg1_attack = a->eg1_decay = a->eg1_release = -12000;
    a->eg2_attack = a->eg2_decay = a->eg2_release = -12000;
    a->lfo_freq = -851;          /* 5 Hz */
    a->lfo_delay = -12000;
}

/* DLS times are timecents x 65536; 0x80000000 is "none" */
static float tcv(int32_t v) {
    if (v == INT32_MIN) return -12000;
    float t = (float)v / 65536.0f;
    return t < -12000 ? -12000 : t > 8000 ? 8000 : t;
}

enum {
    SRC_NONE = 0, SRC_LFO = 1, SRC_KEYNUM = 3, SRC_EG2 = 5,
    DST_ATTEN = 1, DST_PITCH = 3, DST_PAN = 4,
    DST_LFO_FREQ = 0x104, DST_LFO_DELAY = 0x105,
    DST_EG1_ATTACK = 0x206, DST_EG1_DECAY = 0x207, DST_EG1_RELEASE = 0x209, DST_EG1_SUSTAIN = 0x20A,
    DST_EG2_ATTACK = 0x30A, DST_EG2_DECAY = 0x30B, DST_EG2_RELEASE = 0x30D, DST_EG2_SUSTAIN = 0x30E,
};

static void art_read(Art *a, Ck c) {
    if (c.n < 8) return;
    uint32_t cb = gemu_get_le32(c.p), n = gemu_get_le32(c.p + 4);
    if (cb > c.n) return;
    for (uint32_t i = 0; i < n && cb + 12 * (i + 1) <= c.n; i++) {
        const uint8_t *k = c.p + cb + 12 * i;
        uint16_t src = gemu_get_le16(k), ctl = gemu_get_le16(k + 2), dst = gemu_get_le16(k + 4);
        int32_t scale = (int32_t)gemu_get_le32(k + 8);
        float v = (float)scale / 65536.0f;
        if (src == SRC_NONE && ctl == SRC_NONE) {
            switch (dst) {
            case DST_PAN:         a->pan = v; break;
            case DST_LFO_FREQ:    a->lfo_freq = v; break;
            case DST_LFO_DELAY:   a->lfo_delay = tcv(scale); break;
            case DST_EG1_ATTACK:  a->eg1_attack = tcv(scale); break;
            case DST_EG1_DECAY:   a->eg1_decay = tcv(scale); break;
            case DST_EG1_RELEASE: a->eg1_release = tcv(scale); break;
            /* the level in 0.1 %, along the envelope's 96 dB */
            case DST_EG1_SUSTAIN: a->eg1_sustain = (1000.0f - v) * 0.96f; break;
            case DST_EG2_ATTACK:  a->eg2_attack = tcv(scale); break;
            case DST_EG2_DECAY:   a->eg2_decay = tcv(scale); break;
            case DST_EG2_RELEASE: a->eg2_release = tcv(scale); break;
            case DST_EG2_SUSTAIN: a->eg2_sustain = 1000.0f - v; break;
            }
        } else if (src == SRC_LFO && ctl == SRC_NONE) {
            if (dst == DST_PITCH) a->lfo_pitch = v;
            else if (dst == DST_ATTEN) a->lfo_atten = -v;
        } else if (src == SRC_EG2 && ctl == SRC_NONE && dst == DST_PITCH) {
            a->eg2_pitch = v;
        } else if (src == SRC_KEYNUM && ctl == SRC_NONE) {
            /* the scale is over the 128 keys */
            if (dst == DST_EG1_DECAY) a->eg1_key_decay = v / 128.0f;
            else if (dst == DST_EG2_DECAY) a->eg2_key_decay = v / 128.0f;
        }
        /* velocity to attack time, the mod wheel's vibrato depth: the
         * synth's own (it has CC1 -> vibrato built in) */
    }
}

/* An instrument's or region's articulation, if it has one. */
static bool art_of(Ck list, Art *a) {
    Ck lart, art;
    if (!find_ck(list, "lart", &lart) || !find_ck(lart, "art1", &art)) return false;
    art_read(a, art);
    return true;
}

/* ── Waves ───────────────────────────────────────────────────────────────── */

typedef struct {
    uint32_t start, len, rate;
    Ck       wsmp;     /* the wave's own, if any (n = 0: none) */
} Wave;

/* A wsmp chunk: unity note, fine tune (cents), gain (cB) and its loop. */
typedef struct {
    int      unity;
    float    fine, atten;
    bool     loop, loop_release;
    uint32_t loop_start, loop_len;
} Wsmp;

static void wsmp_read(Ck c, Wsmp *w) {
    memset(w, 0, sizeof *w);
    w->unity = 60;
    if (c.n < 20) return;
    uint32_t cb = gemu_get_le32(c.p);
    w->unity = gemu_get_le16(c.p + 4) & 127;
    w->fine = (float)(int16_t)gemu_get_le16(c.p + 6);
    w->atten = -(float)(int32_t)gemu_get_le32(c.p + 8) / 65536.0f;
    uint32_t loops = gemu_get_le32(c.p + 16);
    if (loops && cb + 16 <= c.n) {
        const uint8_t *l = c.p + cb;
        w->loop = true;
        w->loop_release = gemu_get_le32(l + 4) == 1;
        w->loop_start = gemu_get_le32(l + 8);
        w->loop_len = gemu_get_le32(l + 12);
    }
}

/* ── The bank ────────────────────────────────────────────────────────────── */

static int preset_cmp(const void *a, const void *b) {
    const Sf2Preset *x = a, *y = b;
    if (x->bank != y->bank) return x->bank < y->bank ? -1 : 1;
    if (x->program != y->program) return x->program < y->program ? -1 : 1;
    return x->zone_first < y->zone_first ? -1 : x->zone_first > y->zone_first;
}

Sf2Bank *dls_load_mem(const void *data, size_t size, char *err, size_t errlen) {
    const uint8_t *d = data;
    if (!d || size < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "DLS ", 4)) {
        seterr(err, errlen, "not a DLS file");
        return NULL;
    }
    uint32_t body = gemu_get_le32(d + 4);
    if (body > size - 8) body = (uint32_t)(size - 8);
    Ck top = { d + 12, body - 4 }, lins, wvpl, ptbl;
    if (!find_ck(top, "lins", &lins) || !find_ck(top, "wvpl", &wvpl) || !find_ck(top, "ptbl", &ptbl)) {
        seterr(err, errlen, "missing lins, wvpl or ptbl");
        return NULL;
    }

    /* the pool table: offsets of the waves from the start of wvpl's data */
    if (ptbl.n < 8 || gemu_get_le32(ptbl.p) > ptbl.n) { seterr(err, errlen, "bad ptbl"); return NULL; }
    uint32_t ncues = gemu_get_le32(ptbl.p + 4), cb = gemu_get_le32(ptbl.p);
    if (ncues > (ptbl.n - cb) / 4) ncues = (ptbl.n - cb) / 4;
    Wave *waves = calloc(ncues ? ncues : 1, sizeof *waves);
    if (!waves) { seterr(err, errlen, "out of memory"); return NULL; }

    /* first the sizes, then the samples */
    uint64_t total = 0;
    struct { Ck data; int bits; } *src = calloc(ncues ? ncues : 1, sizeof *src);
    if (!src) { free(waves); seterr(err, errlen, "out of memory"); return NULL; }
    for (uint32_t i = 0; i < ncues; i++) {
        uint32_t off = gemu_get_le32(ptbl.p + cb + 4 * i);
        if (off + 12 > wvpl.n) continue;
        uint32_t at = off;
        char id[5], type[5];
        Ck wave, fmt, dat;
        if (!next_ck(wvpl.p, wvpl.n, &at, id, type, &wave) || strcmp(type, "wave")) continue;
        if (!find_ck(wave, "fmt ", &fmt) || !find_ck(wave, "data", &dat) || fmt.n < 16) continue;
        uint16_t tag = gemu_get_le16(fmt.p), chans = gemu_get_le16(fmt.p + 2), bits = gemu_get_le16(fmt.p + 14);
        if (tag != 1 || chans < 1 || (bits != 8 && bits != 16)) continue;   /* PCM only */
        uint32_t frame = chans * bits / 8;
        waves[i].len = dat.n / frame;
        waves[i].rate = gemu_get_le32(fmt.p + 4);
        if (!find_ck(wave, "wsmp", &waves[i].wsmp)) waves[i].wsmp.n = 0;
        src[i].data = dat;
        src[i].bits = bits | chans << 8;
        total += waves[i].len;
    }
    if (total > 0x7FFFFFFF) total = 0;

    Sf2Bank *b = calloc(1, sizeof *b);
    int16_t *s = b ? calloc((size_t)total + SAMPLE_PAD, sizeof *s) : NULL;
    if (!b || !s) {
        free(b); free(s); free(waves); free(src);
        seterr(err, errlen, "out of memory");
        return NULL;
    }
    b->samples = s;
    b->nsamples = (uint32_t)total;
    uint32_t at = 0;
    for (uint32_t i = 0; i < ncues; i++) {
        if (!waves[i].len) continue;
        int bits = src[i].bits & 0xFF, chans = src[i].bits >> 8;
        const uint8_t *p = src[i].data.p;
        waves[i].start = at;
        for (uint32_t k = 0; k < waves[i].len; k++, p += chans * bits / 8)
            s[at++] = bits == 16 ? (int16_t)gemu_get_le16(p) : (int16_t)((p[0] - 128) << 8);
    }
    free(src);

    /* the instruments and their regions */
    uint32_t ninst = 0, nrgn = 0, a1 = 0;
    char id[5], type[5];
    Ck c;
    while (next_ck(lins.p, lins.n, &a1, id, type, &c)) {
        if (strcmp(type, "ins ")) continue;
        ninst++;
        Ck lrgn;
        if (find_ck(c, "lrgn", &lrgn)) {
            uint32_t a2 = 0;
            Ck r;
            while (next_ck(lrgn.p, lrgn.n, &a2, id, type, &r)) nrgn++;
        }
    }
    b->presets = calloc(ninst ? ninst : 1, sizeof *b->presets);
    b->zones = calloc(nrgn ? nrgn : 1, sizeof *b->zones);
    if (!b->presets || !b->zones) {
        sf2_free(b); free(waves);
        seterr(err, errlen, "out of memory");
        return NULL;
    }

    a1 = 0;
    while (next_ck(lins.p, lins.n, &a1, id, type, &c)) {
        if (strcmp(type, "ins ")) continue;
        Ck insh, lrgn, info, inam;
        if (!find_ck(c, "insh", &insh) || insh.n < 12 || !find_ck(c, "lrgn", &lrgn)) continue;
        uint32_t bank = gemu_get_le32(insh.p + 4), prog = gemu_get_le32(insh.p + 8) & 127;
        Sf2Preset *pr = &b->presets[b->npresets];
        pr->bank = (bank & 0x80000000u) ? 128 : (uint16_t)((bank >> 8) & 127);
        pr->program = (uint16_t)prog;
        pr->zone_first = b->nzones;
        if (find_ck(c, "INFO", &info) && find_ck(info, "INAM", &inam)) {
            size_t n = inam.n < sizeof pr->name - 1 ? inam.n : sizeof pr->name - 1;
            memcpy(pr->name, inam.p, n);
            pr->name[n] = 0;
        }
        Art ins_art;
        art_defaults(&ins_art);
        art_of(c, &ins_art);

        uint32_t a2 = 0;
        Ck r;
        while (next_ck(lrgn.p, lrgn.n, &a2, id, type, &r)) {
            if (strcmp(type, "rgn ") && strcmp(type, "rgn2")) continue;
            Ck rgnh, wlnk, wsmpc;
            if (!find_ck(r, "rgnh", &rgnh) || rgnh.n < 12 || !find_ck(r, "wlnk", &wlnk) || wlnk.n < 12)
                continue;
            uint32_t wi = gemu_get_le32(wlnk.p + 8);
            if (wi >= ncues || !waves[wi].len) continue;
            const Wave *w = &waves[wi];
            Wsmp ws;
            wsmp_read(find_ck(r, "wsmp", &wsmpc) ? wsmpc : w->wsmp, &ws);
            Art a = ins_art;
            if (!art_of(r, &a)) a = ins_art;

            Sf2Zone *z = &b->zones[b->nzones];
            memset(z, 0, sizeof *z);
            int klo = gemu_get_le16(rgnh.p), khi = gemu_get_le16(rgnh.p + 2), vlo = gemu_get_le16(rgnh.p + 4), vhi = gemu_get_le16(rgnh.p + 6);
            z->lokey = (uint8_t)(klo > 127 ? 127 : klo); z->hikey = (uint8_t)(khi > 127 ? 127 : khi);
            z->lovel = (uint8_t)(vlo > 127 ? 127 : vlo); z->hivel = (uint8_t)(vhi > 127 ? 127 : vhi);
            if (z->hivel == 0) z->hivel = 127;   /* DLS 1 files leave it 0 at times */
            z->fixed_key = z->fixed_vel = -1;
            z->exclusive_class = gemu_get_le16(rgnh.p + 10);
            z->start = w->start;
            z->end = w->start + w->len;
            z->loop_start = z->start; z->loop_end = z->end;
            if (ws.loop && ws.loop_len >= 2 && ws.loop_start + ws.loop_len <= w->len) {
                z->loop_mode = ws.loop_release ? 3 : 1;
                z->loop_start = w->start + ws.loop_start;
                z->loop_end = z->loop_start + ws.loop_len;
            }
            z->root_key = (uint8_t)ws.unity;
            z->sample_rate = w->rate < 400 ? 400 : w->rate;
            z->tune = ws.fine;
            z->scale_tuning = 100;
            z->attenuation = ws.atten;
            z->pan = a.pan < -500 ? -500 : a.pan > 500 ? 500 : a.pan;
            z->filter_fc = 13500;
            z->vol_delay = z->vol_hold = -12000;
            z->vol_attack = a.eg1_attack; z->vol_decay = a.eg1_decay;
            z->vol_sustain = a.eg1_sustain < 0 ? 0 : a.eg1_sustain > 1440 ? 1440 : a.eg1_sustain;
            z->vol_release = a.eg1_release;
            z->vol_key_decay = a.eg1_key_decay;
            z->mod_delay = z->mod_hold = -12000;
            z->mod_attack = a.eg2_attack; z->mod_decay = a.eg2_decay;
            z->mod_sustain = a.eg2_sustain < 0 ? 0 : a.eg2_sustain > 1000 ? 1000 : a.eg2_sustain;
            z->mod_release = a.eg2_release;
            z->mod_key_decay = a.eg2_key_decay;
            z->modenv_to_pitch = a.eg2_pitch;
            /* DLS 1 has one LFO, for pitch and volume both */
            z->vib_delay = z->mlfo_delay = a.lfo_delay;
            z->vib_freq = z->mlfo_freq = a.lfo_freq;
            z->vib_to_pitch = a.lfo_pitch;
            z->mlfo_to_vol = a.lfo_atten;
            b->nzones++;
        }
        pr->zone_count = b->nzones - pr->zone_first;
        if (pr->zone_count) b->npresets++;
    }
    free(waves);
    if (!b->npresets) {
        sf2_free(b);
        seterr(err, errlen, "no instruments");
        return NULL;
    }
    qsort(b->presets, (size_t)b->npresets, sizeof *b->presets, preset_cmp);
    return b;
}
