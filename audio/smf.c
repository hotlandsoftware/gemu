/*
 * Standard MIDI File parser and sequencer - see smf.h.
 *
 * Timing is exact integer arithmetic: each output frame adds 1e6 * ppqn to
 * the player's accumulator, and a tick passes every tempo * rate units.
 */
#include "smf.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EV_CHAN, EV_TEMPO, EV_SYSEX };

typedef struct {
    uint32_t tick;
    uint8_t  kind, status, d1, d2;
    uint32_t off, len;      /* tempo: off = µs/quarter; sysex: bytes in blob */
    uint32_t track, seq;    /* merge order */
} SmfEvent;

struct SmfSong {
    SmfEvent *ev;
    uint32_t  nev;
    uint8_t  *blob;
    uint32_t  length;
    int       ppqn;
    int       smpte;
};

#define DEFAULT_TEMPO 500000u
#define MAX_TICK      0x7fffffffu

static void seterr(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static uint32_t rd32be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Read a variable-length quantity; returns 0 on overrun. */
static int vlq(const uint8_t *p, size_t n, size_t *off, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (*off >= n) return 0;
        uint8_t b = p[(*off)++];
        v = v << 7 | (b & 0x7f);
        if (!(b & 0x80)) { *out = v; return 1; }
    }
    *out = v;
    return 1;
}

typedef struct {
    SmfEvent *ev;
    uint32_t  n, cap;
    uint8_t  *blob;
    uint32_t  blen, bcap;
} Builder;

static int push(Builder *b, const SmfEvent *e)
{
    if (b->n == b->cap) {
        uint32_t nc = b->cap ? b->cap * 2 : 1024;
        SmfEvent *ne = realloc(b->ev, (size_t)nc * sizeof *ne);
        if (!ne) return 0;
        b->ev = ne;
        b->cap = nc;
    }
    b->ev[b->n++] = *e;
    return 1;
}

static int push_blob(Builder *b, const uint8_t *d, uint32_t n, uint32_t *off)
{
    if (b->blen + n + 1 > b->bcap) {
        uint32_t nc = b->bcap ? b->bcap : 256;
        while (nc < b->blen + n + 1) nc *= 2;
        uint8_t *nb = realloc(b->blob, nc);
        if (!nb) return 0;
        b->blob = nb;
        b->bcap = nc;
    }
    *off = b->blen;
    b->blob[b->blen++] = 0xf0;
    memcpy(b->blob + b->blen, d, n);
    b->blen += n;
    return 1;
}

/* Parse one MTrk body.  Stops quietly at the first malformed event. */
static int parse_track(Builder *b, const uint8_t *p, size_t n, uint32_t track,
                       uint32_t *length)
{
    size_t off = 0;
    uint32_t tick = 0, seq = 0;
    uint8_t running = 0;
    while (off < n) {
        uint32_t dt;
        if (!vlq(p, n, &off, &dt)) break;
        tick = (uint64_t)tick + dt > MAX_TICK ? MAX_TICK : tick + dt;
        if (off >= n) break;
        uint8_t st = p[off];
        SmfEvent e;
        memset(&e, 0, sizeof e);
        e.tick = tick;
        e.track = track;
        if (st == 0xff) {                              /* meta */
            if (off + 2 > n) break;
            uint8_t type = p[off + 1];
            off += 2;
            uint32_t len;
            if (!vlq(p, n, &off, &len) || len > n - off) break;
            if (type == 0x51 && len >= 3) {
                uint32_t t = (uint32_t)p[off] << 16 | p[off + 1] << 8 | p[off + 2];
                if (t) {
                    e.kind = EV_TEMPO;
                    e.off = t;
                    e.seq = seq++;
                    if (!push(b, &e)) return 0;
                }
            }
            off += len;
            if (type == 0x2f) break;
            continue;
        }
        if (st == 0xf0 || st == 0xf7) {                /* sysex / escape */
            off++;
            uint32_t len;
            if (!vlq(p, n, &off, &len) || len > n - off) break;
            if (st == 0xf0) {
                e.kind = EV_SYSEX;
                if (!push_blob(b, p + off, len, &e.off)) return 0;
                e.len = len + 1;
                e.seq = seq++;
                if (!push(b, &e)) return 0;
            }
            off += len;
            running = 0;
            continue;
        }
        if (st & 0x80) {
            if (st > 0xf0) break;                      /* stray realtime/common */
            running = st;
            off++;
        } else if (!running) {
            break;
        }
        int nd = (running & 0xe0) == 0xc0 ? 1 : 2;
        if (off + (size_t)nd > n) break;
        e.kind = EV_CHAN;
        e.status = running;
        e.d1 = p[off] & 0x7f;
        e.d2 = nd == 2 ? p[off + 1] & 0x7f : 0;
        off += (size_t)nd;
        e.seq = seq++;
        if (!push(b, &e)) return 0;
    }
    if (tick > *length) *length = tick;
    return 1;
}

static int ev_cmp(const void *a, const void *b)
{
    const SmfEvent *x = a, *y = b;
    if (x->tick != y->tick) return x->tick < y->tick ? -1 : 1;
    if (x->track != y->track) return x->track < y->track ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

SmfSong *smf_parse(const void *data, size_t n, char *err, size_t errlen)
{
    const uint8_t *d = data;
    size_t off = 0;
    /* RIFF RMID wrapper: find the "data" chunk */
    if (d && n >= 20 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "RMID", 4)) {
        size_t o = 12;
        while (o + 8 <= n) {
            uint32_t sz = (uint32_t)d[o + 4] | d[o + 5] << 8 | d[o + 6] << 16 | (uint32_t)d[o + 7] << 24;
            if (!memcmp(d + o, "data", 4)) {
                off = o + 8;
                if (sz < n - off) n = off + sz;
                break;
            }
            if (sz > n - o - 8) break;
            o += 8 + (size_t)sz + (sz & 1);
        }
    }
    if (!d || n < off + 14 || memcmp(d + off, "MThd", 4)) {
        seterr(err, errlen, "not a MIDI file");
        return NULL;
    }
    uint32_t hlen = rd32be(d + off + 4);
    if (hlen < 6 || hlen > n - off - 8) { seterr(err, errlen, "bad MIDI header"); return NULL; }
    int ntracks = d[off + 10] << 8 | d[off + 11];
    int div = d[off + 12] << 8 | d[off + 13];
    int ppqn, smpte = 0;
    if (div & 0x8000) {
        int fps = 256 - (div >> 8), tpf = div & 0xff;
        if (fps == 29) fps = 30;                    /* drop-frame: close enough */
        ppqn = fps * tpf;                           /* ticks per second at a 1 s "quarter" */
        smpte = 1;
    } else {
        ppqn = div;
    }
    if (ppqn <= 0) { seterr(err, errlen, "bad MIDI time division"); return NULL; }
    off += 8 + hlen;

    Builder b = { 0 };
    uint32_t length = 0;
    int found = 0;
    while (off + 8 <= n && (found < ntracks || ntracks == 0)) {
        uint32_t sz = rd32be(d + off + 4);
        size_t avail = n - off - 8;
        if (sz > avail) sz = (uint32_t)avail;        /* truncated: take what is there */
        if (!memcmp(d + off, "MTrk", 4)) {
            if (!parse_track(&b, d + off + 8, sz, (uint32_t)found, &length)) {
                free(b.ev); free(b.blob);
                seterr(err, errlen, "out of memory");
                return NULL;
            }
            found++;
        }
        off += 8 + (size_t)sz;
    }
    if (!found) {
        free(b.ev); free(b.blob);
        seterr(err, errlen, "no tracks");
        return NULL;
    }
    SmfSong *s = calloc(1, sizeof *s);
    if (!s) { free(b.ev); free(b.blob); seterr(err, errlen, "out of memory"); return NULL; }
    if (b.n) qsort(b.ev, b.n, sizeof *b.ev, ev_cmp);
    s->ev = b.ev;
    s->nev = b.n;
    s->blob = b.blob;
    s->length = length;
    s->ppqn = ppqn;
    s->smpte = smpte;
    return s;
}

void smf_free(SmfSong *s)
{
    if (!s) return;
    free(s->ev);
    free(s->blob);
    free(s);
}

uint32_t smf_length_ticks(const SmfSong *s) { return s->length; }

/* The time (microseconds) at a tick, by the song's tempos (as the player
 * goes: a fixed tempo for SMPTE timing) */
uint64_t smf_us_at(const SmfSong *s, uint32_t tick)
{
    if (s->ppqn <= 0)
        return 0;
    uint64_t us = 0;
    uint32_t tempo = s->smpte ? 1000000u : DEFAULT_TEMPO, at = 0;
    for (uint32_t i = 0; i < s->nev && s->ev[i].tick < tick; i++) {
        const SmfEvent *e = &s->ev[i];
        if (e->kind != EV_TEMPO || s->smpte)
            continue;
        us += (uint64_t)(e->tick - at) * tempo / (uint64_t)s->ppqn;
        at = e->tick;
        tempo = e->off ? e->off : DEFAULT_TEMPO;
    }
    us += (uint64_t)(tick - at) * tempo / (uint64_t)s->ppqn;
    return us;
}
int smf_ppqn(const SmfSong *s) { return s->ppqn; }
uint32_t smf_tick(const SmfPlayer *p) { return p->tick; }
bool smf_playing(const SmfPlayer *p) { return p->playing != 0; }

/* ---- channel state chase ----------------------------------------------- */

typedef struct {
    uint8_t  prog, pressure, cc[128], set[128];
    uint16_t bend, rpn;
    int      range;
} ChaseCh;

typedef struct {
    ChaseCh  ch[16];
    uint32_t tempo;
    int32_t  master_sysex;   /* event index of the last master volume, -1 */
} Chase;

static void chase_ch_reset(ChaseCh *c)
{
    memset(c, 0, sizeof *c);
    c->cc[7] = 100; c->cc[10] = 64; c->cc[11] = 127;
    c->set[1] = c->set[7] = c->set[10] = c->set[11] = c->set[64] = 1;
    c->bend = 8192;
    c->rpn = 0x3fff;
    c->range = 200;
}

static int is_gm_reset(const uint8_t *d, uint32_t n)
{
    d++; n--;                                   /* skip our F0 */
    return (n >= 4 && d[0] == 0x7e && d[2] == 0x09 && (d[3] == 1 || d[3] == 3))
        || (n >= 8 && d[0] == 0x41 && d[2] == 0x42 && d[3] == 0x12 && d[4] == 0x40
            && d[5] == 0 && d[6] == 0x7f && d[7] == 0)
        || (n >= 7 && d[0] == 0x43 && (d[1] & 0xf0) == 0x10 && d[2] == 0x4c
            && d[3] == 0 && d[4] == 0 && d[5] == 0x7e && d[6] == 0);
}

/* State in effect after events [0, upto). */
static void chase(const SmfSong *s, uint32_t upto, Chase *c)
{
    for (int i = 0; i < 16; i++) chase_ch_reset(&c->ch[i]);
    c->tempo = s->smpte ? 1000000u : DEFAULT_TEMPO;
    c->master_sysex = -1;
    if (upto > s->nev) upto = s->nev;
    for (uint32_t i = 0; i < upto; i++) {
        const SmfEvent *e = &s->ev[i];
        if (e->kind == EV_TEMPO) {
            if (!s->smpte) c->tempo = e->off;
            continue;
        }
        if (e->kind == EV_SYSEX) {
            const uint8_t *d = s->blob + e->off;
            if (is_gm_reset(d, e->len)) {
                for (int k = 0; k < 16; k++) chase_ch_reset(&c->ch[k]);
            } else if (e->len >= 7 && d[1] == 0x7f && d[3] == 0x04 && d[4] == 0x01) {
                c->master_sysex = (int32_t)i;
            }
            continue;
        }
        ChaseCh *ch = &c->ch[e->status & 15];
        switch (e->status & 0xf0) {
        case 0xb0:
            switch (e->d1) {
            case 6:  if (ch->rpn == 0) ch->range = e->d2 * 100 + ch->range % 100; break;
            case 38: if (ch->rpn == 0) ch->range = ch->range / 100 * 100 + (e->d2 > 99 ? 99 : e->d2); break;
            case 98: case 99: ch->rpn = 0x3fff; break;
            case 100: ch->rpn = (uint16_t)((ch->rpn & 0x3f80) | e->d2); break;
            case 101: ch->rpn = (uint16_t)((ch->rpn & 0x7f) | e->d2 << 7); break;
            case 121:
                ch->cc[1] = 0; ch->cc[11] = 127; ch->cc[64] = 0;
                ch->cc[65] = ch->cc[66] = ch->cc[67] = 0;
                ch->bend = 8192; ch->pressure = 0; ch->rpn = 0x3fff;
                break;
            default:
                if (e->d1 < 120) { ch->cc[e->d1] = e->d2; ch->set[e->d1] = 1; }
                break;
            }
            break;
        case 0xc0: ch->prog = e->d1; break;
        case 0xd0: ch->pressure = e->d1; break;
        case 0xe0: ch->bend = (uint16_t)(e->d1 | e->d2 << 7); break;
        }
    }
}

/* Send the chased state to the synth (no notes). */
static void chase_apply(const SmfSong *s, const Chase *c, MidiSynth *syn)
{
    if (c->master_sysex >= 0) {
        const SmfEvent *e = &s->ev[c->master_sysex];
        msynth_sysex(syn, s->blob + e->off, e->len);
    }
    for (int i = 0; i < 16; i++) {
        const ChaseCh *ch = &c->ch[i];
        uint8_t b = (uint8_t)(0xb0 | i);
        msynth_msg(syn, b, 0, ch->cc[0]);
        msynth_msg(syn, (uint8_t)(0xc0 | i), ch->prog, 0);
        for (int k = 1; k < 120; k++) {
            if (!ch->set[k]) continue;
            if (k == 6 || k == 38 || k == 32 || (k >= 96 && k <= 101)) continue;
            msynth_msg(syn, b, (uint8_t)k, ch->cc[k]);
        }
        msynth_msg(syn, b, 101, 0);
        msynth_msg(syn, b, 100, 0);
        msynth_msg(syn, b, 6, (uint8_t)(ch->range / 100 > 127 ? 127 : ch->range / 100));
        msynth_msg(syn, b, 38, (uint8_t)(ch->range % 100));
        msynth_msg(syn, b, 101, (uint8_t)(ch->rpn >> 7));
        msynth_msg(syn, b, 100, (uint8_t)(ch->rpn & 0x7f));
        msynth_msg(syn, (uint8_t)(0xd0 | i), ch->pressure, 0);
        msynth_msg(syn, (uint8_t)(0xe0 | i), (uint8_t)(ch->bend & 0x7f), (uint8_t)(ch->bend >> 7));
    }
}

/* ---- player ------------------------------------------------------------- */

static void send_event(const SmfSong *s, const SmfEvent *e, SmfPlayer *p, MidiSynth *syn)
{
    switch (e->kind) {
    case EV_CHAN:
        msynth_msg(syn, e->status, e->d1, e->d2);
        break;
    case EV_TEMPO:
        if (!s->smpte && e->off != p->tempo) {
            /* keep the fraction of the current tick */
            p->acc = (int64_t)((double)p->acc * (double)e->off / (double)p->tempo);
            p->tempo = e->off;
        }
        break;
    case EV_SYSEX:
        msynth_sysex(syn, s->blob + e->off, e->len);
        break;
    }
}

static void notes_off(MidiSynth *syn)
{
    for (int i = 0; i < 16; i++) {
        msynth_msg(syn, (uint8_t)(0xb0 | i), 64, 0);
        msynth_msg(syn, (uint8_t)(0xb0 | i), 123, 0);
    }
}

static uint32_t first_event_at(const SmfSong *s, uint32_t tick)
{
    uint32_t lo = 0, hi = s->nev;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (s->ev[mid].tick < tick) lo = mid + 1; else hi = mid;
    }
    return lo;
}

void smf_play(SmfPlayer *p, const SmfSong *s, int rate, bool loop,
              int32_t loop_start_tick, int32_t loop_end_tick)
{
    memset(p, 0, sizeof *p);
    p->rate = rate > 0 ? rate : 44100;
    p->tempo = s->smpte ? 1000000u : DEFAULT_TEMPO;
    p->loop = loop;
    int32_t len = (int32_t)(s->length > MAX_TICK ? MAX_TICK : s->length);
    if (loop_end_tick > len) loop_end_tick = -1;
    if (loop_end_tick == 0) loop_end_tick = -1;
    int32_t end = loop_end_tick < 0 ? len : loop_end_tick;
    if (loop_start_tick < 0 || loop_start_tick >= end) loop_start_tick = 0;
    p->loop_start = loop_start_tick;
    p->loop_end = loop_end_tick;
    p->playing = 1;
    p->fresh = 1;
}

void smf_stop(SmfPlayer *p, MidiSynth *syn)
{
    p->playing = 0;
    p->fresh = 0;
    if (!syn)
        return;
    for (int i = 0; i < 16; i++) {
        msynth_msg(syn, (uint8_t)(0xb0 | i), 64, 0);
        msynth_msg(syn, (uint8_t)(0xb0 | i), 120, 0);
    }
}

static void loop_jump(SmfPlayer *p, const SmfSong *s, MidiSynth *syn)
{
    notes_off(syn);
    uint32_t idx = first_event_at(s, (uint32_t)p->loop_start);
    Chase c;
    chase(s, idx, &c);
    chase_apply(s, &c, syn);
    p->tempo = c.tempo;
    p->tick = (uint32_t)p->loop_start;
    p->acc = 0;
    p->ev = idx;
}

void smf_render(SmfPlayer *p, const SmfSong *s, MidiSynth *syn, float *out, int frames)
{
    int done = 0;
    if (p->ev > s->nev) p->ev = s->nev;
    if (p->tempo == 0) p->tempo = DEFAULT_TEMPO;
    if (p->rate <= 0) p->rate = 44100;
    if (p->playing && p->fresh) {
        /* fade out what was sounding, reset the channels, and set them up
         * as of the start position (smf_seek) */
        static const uint8_t gm_on[] = { 0xf0, 0x7e, 0x7f, 0x09, 0x01, 0xf7 };
        msynth_sysex(syn, gm_on, sizeof gm_on);
        if (p->ev > 0) {
            Chase c;
            chase(s, p->ev, &c);
            chase_apply(s, &c, syn);
        }
        p->fresh = 0;
    }
    const int64_t inc = (int64_t)1000000 * s->ppqn;
    int guard = 0;
    while (done < frames) {
        int n = frames - done;
        if (n > 65536) n = 65536;
        if (p->playing) {
            int explicit_end = p->loop && p->loop_end >= 0;
            uint32_t end = explicit_end ? (uint32_t)p->loop_end : s->length;
            while (p->ev < s->nev && s->ev[p->ev].tick <= p->tick
                   && (s->ev[p->ev].tick < end || !explicit_end)) {
                send_event(s, &s->ev[p->ev], p, syn);
                p->ev++;
            }
            if (p->tick >= end && (explicit_end || p->ev >= s->nev)) {
                if (p->loop && end > (uint32_t)p->loop_start && guard++ < 4) {
                    loop_jump(p, s, syn);
                    continue;
                }
                p->playing = 0;
                notes_off(syn);
            }
        }
        if (p->playing) {
            int explicit_end = p->loop && p->loop_end >= 0;
            uint32_t next = explicit_end ? (uint32_t)p->loop_end : s->length;
            if (p->ev < s->nev && s->ev[p->ev].tick < next) next = s->ev[p->ev].tick;
            /* frames until position reaches `next` */
            int64_t thr = (int64_t)p->tempo * p->rate;
            double units = (double)(next - p->tick) * (double)thr - (double)p->acc;
            if (units < (double)n * (double)inc) {
                int64_t u = (int64_t)(next - p->tick) * thr - p->acc;
                int64_t f = (u + inc - 1) / inc;
                if (f < 1) f = 1;
                if (f < n) n = (int)f;
            }
            msynth_render(syn, out + 2 * done, n);
            p->acc += (int64_t)n * inc;
            int64_t t = p->acc / thr;
            p->acc -= t * thr;
            p->tick = (uint64_t)p->tick + (uint64_t)t > MAX_TICK ? MAX_TICK : p->tick + (uint32_t)t;
            guard = 0;
        } else {
            msynth_render(syn, out + 2 * done, n);
        }
        done += n;
    }
    p->phase = (uint8_t)msynth_phase(syn);
}

void smf_seek(SmfPlayer *p, const SmfSong *s, MidiSynth *syn, uint32_t tick)
{
    (void)syn;
    if (tick > s->length) tick = s->length;
    uint32_t idx = first_event_at(s, tick);
    Chase c;
    chase(s, idx, &c);
    p->tempo = c.tempo;
    p->tick = tick;
    p->acc = 0;
    p->ev = idx;
    p->fresh = 1;       /* the next smf_render resets the synth and applies the state */
}

void smf_restore(SmfPlayer *p, const SmfSong *s, MidiSynth *syn)
{
    msynth_reset(syn);
    msynth_set_phase(syn, p->phase);
    if (p->ev > s->nev) p->ev = s->nev;
    if (!p->playing) return;
    Chase c;
    chase(s, p->ev, &c);
    chase_apply(s, &c, syn);
    if (!s->smpte && p->tempo == 0) p->tempo = c.tempo;
    p->fresh = 0;
}
