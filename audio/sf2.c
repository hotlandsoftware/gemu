/*
 * SoundFont 2 loader - see sf2.h.
 *
 * Written from the SoundFont 2.01/2.04 specification.  Every count, index
 * and size read from the file is bounds-checked; a damaged zone is skipped
 * rather than failing the whole bank where that is possible.
 */
#include "sf2.h"
#include "dls.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLE_PAD 64   /* zero samples after the data, for interpolation */

enum {
    G_START = 0, G_END = 1, G_LSTART = 2, G_LEND = 3, G_START_C = 4,
    G_MLFO_PITCH = 5, G_VIB_PITCH = 6, G_MENV_PITCH = 7, G_FC = 8, G_Q = 9,
    G_MLFO_FC = 10, G_MENV_FC = 11, G_END_C = 12, G_MLFO_VOL = 13,
    G_CHORUS = 15, G_REVERB = 16,
    G_PAN = 17, G_MLFO_DELAY = 21, G_MLFO_FREQ = 22, G_VIB_DELAY = 23,
    G_VIB_FREQ = 24, G_MENV_DELAY = 25, G_MENV_ATTACK = 26, G_MENV_HOLD = 27,
    G_MENV_DECAY = 28, G_MENV_SUSTAIN = 29, G_MENV_RELEASE = 30,
    G_MENV_KHOLD = 31, G_MENV_KDECAY = 32, G_VENV_DELAY = 33,
    G_VENV_ATTACK = 34, G_VENV_HOLD = 35, G_VENV_DECAY = 36,
    G_VENV_SUSTAIN = 37, G_VENV_RELEASE = 38, G_VENV_KHOLD = 39,
    G_VENV_KDECAY = 40, G_INSTRUMENT = 41, G_KEYRANGE = 43, G_VELRANGE = 44,
    G_LSTART_C = 45, G_KEYNUM = 46, G_VELOCITY = 47, G_ATTEN = 48,
    G_LEND_C = 50, G_COARSE = 51, G_FINE = 52, G_SAMPLEID = 53,
    G_SAMPLEMODES = 54, G_SCALETUNE = 56, G_EXCLUSIVE = 57, G_ROOTKEY = 58,
    G_COUNT = 61
};

/* A zone's generator set: values plus which ones it sets. */
typedef struct {
    int32_t v[G_COUNT];
    uint8_t set[G_COUNT];
} GenSet;

typedef struct { const uint8_t *p; uint32_t n; } Chunk;

typedef struct {
    char    name[21];
    uint16_t program, bank, bag;
} RawPhdr;

static void seterr(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Find sub-chunk `id` inside [p, p+n) (a chunk list). */
static int find_chunk(const uint8_t *p, size_t n, const char *id, Chunk *out)
{
    size_t off = 0;
    while (off + 8 <= n) {
        uint32_t sz = rd32(p + off + 4);
        size_t avail = n - off - 8;
        if (sz > avail) sz = (uint32_t)avail;          /* truncated: clamp */
        if (!memcmp(p + off, id, 4)) {
            out->p = p + off + 8;
            out->n = sz;
            return 1;
        }
        off += 8 + (size_t)sz + (sz & 1);
    }
    return 0;
}

/* Find "LIST" chunk of the given list type. */
static int find_list(const uint8_t *p, size_t n, const char *type, Chunk *out)
{
    size_t off = 0;
    while (off + 8 <= n) {
        uint32_t sz = rd32(p + off + 4);
        size_t avail = n - off - 8;
        if (sz > avail) sz = (uint32_t)avail;
        if (!memcmp(p + off, "LIST", 4) && sz >= 4 && !memcmp(p + off + 8, type, 4)) {
            out->p = p + off + 12;
            out->n = sz - 4;
            return 1;
        }
        off += 8 + (size_t)sz + (sz & 1);
    }
    return 0;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Generator defaults (instrument level). */
static void gen_defaults(GenSet *g)
{
    memset(g, 0, sizeof *g);
    g->v[G_FC] = 13500;
    g->v[G_MLFO_DELAY] = g->v[G_VIB_DELAY] = -12000;
    g->v[G_MENV_DELAY] = g->v[G_MENV_ATTACK] = g->v[G_MENV_HOLD] = -12000;
    g->v[G_MENV_DECAY] = g->v[G_MENV_RELEASE] = -12000;
    g->v[G_VENV_DELAY] = g->v[G_VENV_ATTACK] = g->v[G_VENV_HOLD] = -12000;
    g->v[G_VENV_DECAY] = g->v[G_VENV_RELEASE] = -12000;
    g->v[G_KEYRANGE] = 127 << 8;
    g->v[G_VELRANGE] = 127 << 8;
    g->v[G_KEYNUM] = -1;
    g->v[G_VELOCITY] = -1;
    g->v[G_SCALETUNE] = 100;
    g->v[G_ROOTKEY] = -1;
}

/* Preset-level defaults: all additive generators start at 0. */
static void gen_zero(GenSet *g)
{
    memset(g, 0, sizeof *g);
    g->v[G_KEYRANGE] = 127 << 8;
    g->v[G_VELRANGE] = 127 << 8;
}

static void gen_overlay(GenSet *dst, const GenSet *src)
{
    for (int i = 0; i < G_COUNT; i++)
        if (src->set[i]) { dst->v[i] = src->v[i]; dst->set[i] = 1; }
}

/* Parse generators [first, last) of a gen chunk into g (overriding).
 * Returns the terminal generator's value (instrument / sampleID) or -1. */
static int32_t parse_gens(const Chunk *gen, uint32_t first, uint32_t last,
                          int terminal, GenSet *g)
{
    uint32_t ngen = gen->n / 4;
    if (last > ngen) last = ngen;
    for (uint32_t i = first; i < last; i++) {
        const uint8_t *r = gen->p + i * 4;
        uint16_t oper = rd16(r);
        uint16_t amt = rd16(r + 2);
        if (oper >= G_COUNT) continue;
        if (oper == G_KEYRANGE || oper == G_VELRANGE) {
            int lo = amt & 0xff, hi = amt >> 8;
            if (lo > 127) lo = 127;
            if (hi > 127) hi = 127;
            g->v[oper] = lo | hi << 8;
        } else {
            g->v[oper] = (int16_t)amt;
            if (oper == terminal) { g->set[oper] = 1; return amt; }
        }
        g->set[oper] = 1;
    }
    return -1;
}

static int is_preset_gen(int i)
{
    switch (i) {
    case G_START: case G_END: case G_LSTART: case G_LEND: case G_START_C:
    case G_END_C: case G_LSTART_C: case G_LEND_C: case G_KEYNUM:
    case G_VELOCITY: case G_SAMPLEMODES: case G_EXCLUSIVE: case G_ROOTKEY:
    case G_INSTRUMENT: case G_SAMPLEID: case G_KEYRANGE: case G_VELRANGE:
        return 0;
    default:
        return 1;
    }
}

typedef struct {
    Sf2Zone  *z;
    uint32_t  n, cap;
} ZoneVec;

static int zv_push(ZoneVec *v, const Sf2Zone *z)
{
    if (v->n == v->cap) {
        uint32_t nc = v->cap ? v->cap * 2 : 256;
        Sf2Zone *nz = realloc(v->z, (size_t)nc * sizeof *nz);
        if (!nz) return 0;
        v->z = nz;
        v->cap = nc;
    }
    v->z[v->n++] = *z;
    return 1;
}

/* Build a zone from final (summed) generator values. Returns 0 to skip. */
static int make_zone(Sf2Zone *z, const int32_t *g, const uint8_t *shdr,
                     uint32_t nsamples, int klo, int khi, int vlo, int vhi)
{
    uint32_t s_start = rd32(shdr + 20), s_end = rd32(shdr + 24);
    uint32_t s_ls = rd32(shdr + 28), s_le = rd32(shdr + 32);
    uint32_t s_rate = rd32(shdr + 36);
    uint8_t  s_pitch = shdr[40];
    int8_t   s_corr = (int8_t)shdr[41];
    uint16_t s_type = rd16(shdr + 46);

    if (s_type & 0x8000) return 0;                /* ROM sample */
    memset(z, 0, sizeof *z);
    z->lokey = (uint8_t)klo; z->hikey = (uint8_t)khi;
    z->lovel = (uint8_t)vlo; z->hivel = (uint8_t)vhi;

    int64_t st = (int64_t)s_start + g[G_START] + (int64_t)g[G_START_C] * 32768;
    int64_t en = (int64_t)s_end + g[G_END] + (int64_t)g[G_END_C] * 32768;
    int64_t ls = (int64_t)s_ls + g[G_LSTART] + (int64_t)g[G_LSTART_C] * 32768;
    int64_t le = (int64_t)s_le + g[G_LEND] + (int64_t)g[G_LEND_C] * 32768;
    if (st < 0) st = 0;
    if (en > nsamples) en = nsamples;
    if (en <= st + 1) return 0;
    if (ls < st) ls = st;
    if (le > en) le = en;
    z->start = (uint32_t)st; z->end = (uint32_t)en;
    int mode = g[G_SAMPLEMODES] & 3;
    if (mode == 2) mode = 0;
    if (le - ls < 2) { mode = 0; ls = st; le = en; }
    z->loop_start = (uint32_t)ls; z->loop_end = (uint32_t)le;
    z->loop_mode = (uint8_t)mode;
    if (s_rate < 400) s_rate = 400;
    if (s_rate > 200000) s_rate = 200000;
    z->sample_rate = s_rate;

    int root = g[G_ROOTKEY] >= 0 && g[G_ROOTKEY] <= 127 ? g[G_ROOTKEY]
             : s_pitch <= 127 ? s_pitch : 60;
    z->root_key = (uint8_t)root;
    z->fixed_key = (int8_t)(g[G_KEYNUM] >= 0 && g[G_KEYNUM] <= 127 ? g[G_KEYNUM] : -1);
    z->fixed_vel = (int8_t)(g[G_VELOCITY] >= 1 && g[G_VELOCITY] <= 127 ? g[G_VELOCITY] : -1);
    z->exclusive_class = g[G_EXCLUSIVE];
    z->tune = (float)(clampi(g[G_COARSE], -120, 120) * 100
                      + clampi(g[G_FINE], -99, 99) + s_corr);
    z->scale_tuning = (float)clampi(g[G_SCALETUNE], 0, 1200);
    z->attenuation = (float)clampi(g[G_ATTEN], 0, 1440);
    z->pan = (float)clampi(g[G_PAN], -500, 500);
    z->chorus_send = (float)clampi(g[G_CHORUS], 0, 1000);
    z->reverb_send = (float)clampi(g[G_REVERB], 0, 1000);
    z->filter_fc = (float)clampi(g[G_FC], 1500, 13500);
    z->filter_q = (float)clampi(g[G_Q], 0, 960);

    z->vol_delay   = (float)clampi(g[G_VENV_DELAY], -12000, 5000);
    z->vol_attack  = (float)clampi(g[G_VENV_ATTACK], -12000, 8000);
    z->vol_hold    = (float)clampi(g[G_VENV_HOLD], -12000, 5000);
    z->vol_decay   = (float)clampi(g[G_VENV_DECAY], -12000, 8000);
    z->vol_sustain = (float)clampi(g[G_VENV_SUSTAIN], 0, 1440);
    z->vol_release = (float)clampi(g[G_VENV_RELEASE], -12000, 8000);
    z->vol_key_hold  = (float)clampi(g[G_VENV_KHOLD], -1200, 1200);
    z->vol_key_decay = (float)clampi(g[G_VENV_KDECAY], -1200, 1200);

    z->mod_delay   = (float)clampi(g[G_MENV_DELAY], -12000, 5000);
    z->mod_attack  = (float)clampi(g[G_MENV_ATTACK], -12000, 8000);
    z->mod_hold    = (float)clampi(g[G_MENV_HOLD], -12000, 5000);
    z->mod_decay   = (float)clampi(g[G_MENV_DECAY], -12000, 8000);
    z->mod_sustain = (float)clampi(g[G_MENV_SUSTAIN], 0, 1000);
    z->mod_release = (float)clampi(g[G_MENV_RELEASE], -12000, 8000);
    z->mod_key_hold  = (float)clampi(g[G_MENV_KHOLD], -1200, 1200);
    z->mod_key_decay = (float)clampi(g[G_MENV_KDECAY], -1200, 1200);
    z->modenv_to_pitch = (float)clampi(g[G_MENV_PITCH], -12000, 12000);
    z->modenv_to_fc    = (float)clampi(g[G_MENV_FC], -12000, 12000);

    z->vib_delay    = (float)clampi(g[G_VIB_DELAY], -12000, 5000);
    z->vib_freq     = (float)clampi(g[G_VIB_FREQ], -16000, 4500);
    z->vib_to_pitch = (float)clampi(g[G_VIB_PITCH], -12000, 12000);
    z->mlfo_delay    = (float)clampi(g[G_MLFO_DELAY], -12000, 5000);
    z->mlfo_freq     = (float)clampi(g[G_MLFO_FREQ], -16000, 4500);
    z->mlfo_to_pitch = (float)clampi(g[G_MLFO_PITCH], -12000, 12000);
    z->mlfo_to_fc    = (float)clampi(g[G_MLFO_FC], -12000, 12000);
    z->mlfo_to_vol   = (float)clampi(g[G_MLFO_VOL], -960, 960);
    return 1;
}

static int preset_cmp(const void *a, const void *b)
{
    const Sf2Preset *x = a, *y = b;
    if (x->bank != y->bank) return x->bank < y->bank ? -1 : 1;
    if (x->program != y->program) return x->program < y->program ? -1 : 1;
    /* duplicates: keep file order (zone_first grows with file order) */
    return x->zone_first < y->zone_first ? -1 : x->zone_first > y->zone_first;
}

Sf2Bank *sf2_load_mem(const void *data, size_t n, char *err, size_t errlen)
{
    const uint8_t *d = data;
    if (d && n >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "DLS ", 4))
        return dls_load_mem(data, n, err, errlen);   /* gm.dls and the like */
    if (!d || n < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "sfbk", 4)) {
        seterr(err, errlen, "not a SoundFont 2 or DLS file");
        return NULL;
    }
    size_t body = rd32(d + 4);
    if (body < 4) { seterr(err, errlen, "bad RIFF size"); return NULL; }
    if (body > n - 8) body = n - 8;
    const uint8_t *p = d + 12;
    size_t pn = body - 4;

    Chunk sdta, pdta, smpl;
    if (!find_list(p, pn, "pdta", &pdta)) { seterr(err, errlen, "no pdta list"); return NULL; }
    if (!find_list(p, pn, "sdta", &sdta) || !find_chunk(sdta.p, sdta.n, "smpl", &smpl)) {
        seterr(err, errlen, "no sample data");
        return NULL;
    }
    Chunk phdr, pbag, pgen, inst, ibag, igen, shdr;
    struct { const char *id; Chunk *c; uint32_t rec; } need[] = {
        { "phdr", &phdr, 38 }, { "pbag", &pbag, 4 }, { "pgen", &pgen, 4 },
        { "inst", &inst, 22 }, { "ibag", &ibag, 4 }, { "igen", &igen, 4 },
        { "shdr", &shdr, 46 },
    };
    for (size_t i = 0; i < sizeof need / sizeof need[0]; i++) {
        if (!find_chunk(pdta.p, pdta.n, need[i].id, need[i].c)) {
            seterr(err, errlen, "missing %s chunk", need[i].id);
            return NULL;
        }
        if (need[i].c->n / need[i].rec < 1) {
            seterr(err, errlen, "empty %s chunk", need[i].id);
            return NULL;
        }
    }
    uint32_t nphdr = phdr.n / 38, npbag = pbag.n / 4, npgen = pgen.n / 4;
    uint32_t ninst = inst.n / 22, nibag = ibag.n / 4, nigen = igen.n / 4;
    uint32_t nshdr = shdr.n / 46;
    if (nphdr < 2 || ninst < 2 || nshdr < 2) {
        seterr(err, errlen, "no presets, instruments or samples");
        return NULL;
    }

    Sf2Bank *b = calloc(1, sizeof *b);
    if (!b) { seterr(err, errlen, "out of memory"); return NULL; }
    b->nsamples = smpl.n / 2;
    b->samples = calloc((size_t)b->nsamples + SAMPLE_PAD, sizeof(int16_t));
    b->presets = calloc(nphdr - 1, sizeof *b->presets);
    if (!b->samples || !b->presets) goto oom;
    for (uint32_t i = 0; i < b->nsamples; i++)
        b->samples[i] = (int16_t)rd16(smpl.p + i * 2);

    ZoneVec zv = { 0 };
    for (uint32_t pi = 0; pi + 1 < nphdr; pi++) {
        const uint8_t *ph = phdr.p + pi * 38;
        Sf2Preset *pr = &b->presets[b->npresets];
        memcpy(pr->name, ph, 20);
        pr->name[20] = 0;
        pr->program = rd16(ph + 20);
        pr->bank = rd16(ph + 22);
        pr->zone_first = zv.n;
        uint32_t bag0 = rd16(ph + 24), bag1 = rd16(ph + 38 + 24);
        if (bag1 > npbag - 1) bag1 = npbag - 1;   /* last pbag is terminal */
        GenSet pglobal;
        gen_zero(&pglobal);
        for (uint32_t bi = bag0; bi < bag1; bi++) {
            uint32_t g0 = rd16(pbag.p + bi * 4), g1 = rd16(pbag.p + (bi + 1) * 4);
            if (g1 > npgen) g1 = npgen;
            GenSet loc;
            gen_zero(&loc);
            int32_t ins = parse_gens(&pgen, g0, g1, G_INSTRUMENT, &loc);
            if (ins < 0) {
                if (bi == bag0) gen_overlay(&pglobal, &loc);
                continue;
            }
            if ((uint32_t)ins + 1 >= ninst) continue;
            GenSet pz = pglobal;
            gen_overlay(&pz, &loc);
            int pklo = pz.v[G_KEYRANGE] & 0xff, pkhi = pz.v[G_KEYRANGE] >> 8;
            int pvlo = pz.v[G_VELRANGE] & 0xff, pvhi = pz.v[G_VELRANGE] >> 8;

            const uint8_t *ih = inst.p + ins * 22;
            uint32_t ib0 = rd16(ih + 20), ib1 = rd16(ih + 22 + 20);
            if (ib1 > nibag - 1) ib1 = nibag - 1;
            GenSet iglobal;
            gen_defaults(&iglobal);
            for (uint32_t ii = ib0; ii < ib1; ii++) {
                uint32_t h0 = rd16(ibag.p + ii * 4), h1 = rd16(ibag.p + (ii + 1) * 4);
                if (h1 > nigen) h1 = nigen;
                GenSet il;
                memset(&il, 0, sizeof il);
                int32_t sid = parse_gens(&igen, h0, h1, G_SAMPLEID, &il);
                if (sid < 0) {
                    if (ii == ib0) gen_overlay(&iglobal, &il);
                    continue;
                }
                if ((uint32_t)sid + 1 >= nshdr) continue;
                GenSet iz = iglobal;
                gen_overlay(&iz, &il);
                int klo = iz.v[G_KEYRANGE] & 0xff, khi = iz.v[G_KEYRANGE] >> 8;
                int vlo = iz.v[G_VELRANGE] & 0xff, vhi = iz.v[G_VELRANGE] >> 8;
                if (klo < pklo) klo = pklo;
                if (khi > pkhi) khi = pkhi;
                if (vlo < pvlo) vlo = pvlo;
                if (vhi > pvhi) vhi = pvhi;
                if (klo > khi || vlo > vhi) continue;
                int32_t fin[G_COUNT];
                for (int k = 0; k < G_COUNT; k++)
                    fin[k] = iz.v[k] + (is_preset_gen(k) ? pz.v[k] : 0);
                Sf2Zone z;
                if (!make_zone(&z, fin, shdr.p + sid * 46, b->nsamples, klo, khi, vlo, vhi))
                    continue;
                if (!zv_push(&zv, &z)) { free(zv.z); goto oom; }
            }
        }
        pr->zone_count = zv.n - pr->zone_first;
        b->npresets++;
    }
    b->zones = zv.z;
    b->nzones = zv.n;
    if (!b->nzones) {
        sf2_free(b);
        seterr(err, errlen, "no playable zones");
        return NULL;
    }
    qsort(b->presets, (size_t)b->npresets, sizeof *b->presets, preset_cmp);
    return b;
oom:
    sf2_free(b);
    seterr(err, errlen, "out of memory");
    return NULL;
}

Sf2Bank *sf2_load_file(const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) { seterr(err, errlen, "cannot open %s", path); return NULL; }
    long sz = -1;
    if (!fseek(f, 0, SEEK_END)) sz = ftell(f);
    if (sz <= 0 || fseek(f, 0, SEEK_SET)) {
        fclose(f);
        seterr(err, errlen, "cannot read %s", path);
        return NULL;
    }
    void *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); seterr(err, errlen, "out of memory"); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    Sf2Bank *b = sf2_load_mem(buf, got, err, errlen);
    free(buf);
    return b;
}

void sf2_free(Sf2Bank *b)
{
    if (!b) return;
    free(b->samples);
    free(b->presets);
    free(b->zones);
    free(b);
}

int sf2_find_preset(const Sf2Bank *b, int bank, int program)
{
    int lo = 0, hi = b->npresets - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const Sf2Preset *p = &b->presets[mid];
        int c = p->bank != bank ? (p->bank < bank ? -1 : 1)
              : p->program != program ? (p->program < program ? -1 : 1) : 0;
        if (c == 0) {
            while (mid > 0 && b->presets[mid - 1].bank == bank
                   && b->presets[mid - 1].program == program)
                mid--;
            return mid;
        }
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}
