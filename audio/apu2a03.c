#include "apu2a03.h"
#include <string.h>
#include <math.h>
#include <stdio.h>

/* ── Static tables ───────────────────────────────────────────────────────── */

static const uint8_t len_table[32] = {
    10,254, 20,  2, 40,  4, 80,  6,
   160,  8, 60, 10, 14, 12, 26, 14,
    12, 16, 24, 18, 48, 20, 96, 22,
   192, 24, 72, 26, 16, 28, 32, 30
};

/* The 2A03's (NTSC) and the 2A07's (PAL) rates, in CPU cycles: [pal] */
const uint16_t apu2a03_noise_periods[2][16] = {
    { 4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068 },
    { 4, 8, 14, 30, 60, 88, 118, 148, 188, 236, 354, 472, 708,  944, 1890, 3778 },
};

static const uint16_t dmc_rate[2][16] = {
    { 428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106,  84,  72,  54 },
    { 398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118,  98,  78,  66,  50 },
};

/* The frame counter's steps, in CPU cycles from the (delayed) $4017 write:
 * quarter, half and quarter frame, then the 4-step sequence's half frame
 * (its IRQ flag set the cycle before to the cycle after; the count restarts
 * after that) or the 5-step's (the count restarts the cycle after). */
typedef struct { uint32_t q1, h1, q2, end4, end5; } FcSteps;
static const FcSteps fc_steps[2] = {
    { 7457, 14913, 22371, 29829, 37281 },    /* 2A03 */
    { 8313, 16627, 24939, 33253, 41565 },    /* 2A07 */
};

const uint8_t apu2a03_duty_seq[4][8] = {
    {0,1,0,0,0,0,0,0},
    {0,1,1,0,0,0,0,0},
    {0,1,1,1,1,0,0,0},
    {1,0,0,1,1,1,1,1},
};

static const uint8_t tri_seq[32] = {
    15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0,
     0, 1, 2, 3, 4, 5,6,7,8,9,10,11,12,13,14,15
};

/* Frame counter step points (CPU cycles, NTSC) */

/* ── Envelope helpers ────────────────────────────────────────────────────── */

static void env_clock(uint8_t *div, uint8_t *dec, bool *start,
                      bool halt, uint8_t vol) {
    if (*start) {
        *start = false;
        *dec   = 15;
        *div   = vol;
    } else if (*div > 0) {
        (*div)--;
    } else {
        *div = vol;
        if (*dec > 0) (*dec)--;
        else if (halt) *dec = 15;
    }
}

static uint8_t env_volume(const bool const_vol, uint8_t vol, uint8_t dec) {
    return const_vol ? vol : dec;
}

/* ── Sweep helper ────────────────────────────────────────────────────────── */

static uint16_t sweep_target(uint16_t period, uint8_t shift,
                              bool neg, int ch) {
    uint16_t delta = period >> shift;
    if (neg) return (uint16_t)(period - delta - (ch == 0 ? 1 : 0));
    return (uint16_t)(period + delta);
}

static bool sweep_mute(uint16_t period, uint8_t shift, bool neg, int ch) {
    if (period < 8) return true;
    uint16_t t = sweep_target(period, shift, neg, ch);
    return t > 0x7FF;
}

/* ── Channel output ──────────────────────────────────────────────────────── */

static float pulse_out(const ApuPulse *p, int ch, bool en, bool sweep_enabled) {
    if (!en || p->len == 0) return 0.0f;
    if (p->timer_period < 8) return 0.0f;
    if (sweep_enabled &&
        sweep_mute(p->timer_period, p->sweep_shift, p->sweep_neg, ch)) return 0.0f;
    if (!apu2a03_duty_seq[p->duty][p->seq]) return 0.0f;
    return (float)env_volume(p->const_vol, p->vol, p->env_dec);
}

static float tri_out(const ApuTri *t, bool en) {
    if (!en || t->len == 0 || t->lin == 0) return 0.0f;
    if (t->timer_period < 2) return 0.0f; /* silence ultra-high freq */
    return (float)tri_seq[t->seq];
}

static float noise_out(const ApuNoise *n, bool en) {
    if (!en || n->len == 0) return 0.0f;
    if (n->lfsr & 1) return 0.0f;
    return (float)env_volume(n->const_vol, n->vol, n->env_dec);
}

static float dmc_out(const ApuDmc *d, bool en) {
    (void)en;
    return (float)(d->level & 0x7F);
}

/* ── NES non-linear mixer ────────────────────────────────────────────────── */

static float mix(float p1, float p2, float tri, float noi, float dmc) {
    float pulse_out = 0.0f;
    if (p1 + p2 > 0.0f)
        pulse_out = 95.88f / (8128.0f / (p1 + p2) + 100.0f);

    float tnd = tri / 8227.0f + noi / 12241.0f + dmc / 22638.0f;
    float tnd_out = 0.0f;
    if (tnd > 0.0f)
        tnd_out = 159.79f / (1.0f / tnd + 100.0f);

    return pulse_out + tnd_out;
}

/* ── Frame counter sequencer ─────────────────────────────────────────────── */

static void clock_envelopes(Apu2a03 *a) {
    env_clock(&a->pulse[0].env_div, &a->pulse[0].env_dec,
              &a->pulse[0].env_start, a->pulse[0].halt, a->pulse[0].vol);
    env_clock(&a->pulse[1].env_div, &a->pulse[1].env_dec,
              &a->pulse[1].env_start, a->pulse[1].halt, a->pulse[1].vol);
    env_clock(&a->noise.env_div, &a->noise.env_dec,
              &a->noise.env_start, a->noise.halt, a->noise.vol);
    /* Triangle linear counter */
    if (a->tri.lin_reload)
        a->tri.lin = a->tri.lin_load;
    else if (a->tri.lin > 0)
        a->tri.lin--;
    if (!a->tri.halt) a->tri.lin_reload = false;
}

static void clock_lengths_sweep(Apu2a03 *a) {
    /* Length counters */
    for (int i = 0; i < 2; i++)
        if (!a->pulse[i].halt && a->pulse[i].len > 0) a->pulse[i].len--;
    if (!a->tri.halt && a->tri.len > 0) a->tri.len--;
    if (!a->noise.halt && a->noise.len > 0) a->noise.len--;

    /* Sweep units */
    for (int i = 0; i < 2; i++) {
        ApuPulse *p = &a->pulse[i];
        if (a->sweep_enabled && p->sweep_div == 0 && p->sweep_en && p->sweep_shift > 0
            && !sweep_mute(p->timer_period, p->sweep_shift, p->sweep_neg, i)) {
            p->timer_period = sweep_target(p->timer_period, p->sweep_shift,
                                           p->sweep_neg, i);
        }
        if (p->sweep_div == 0 || p->sweep_reload) {
            p->sweep_div    = p->sweep_period;
            p->sweep_reload = false;
        } else {
            p->sweep_div--;
        }
    }
}

static void clock_frame(Apu2a03 *a, bool half) {
    clock_envelopes(a);
    if (half) clock_lengths_sweep(a);
    if (a->frame_tap) a->frame_tap(a->write_tap_ud, half);
}

/* ── APU tick (one CPU cycle) ────────────────────────────────────────────── */

static inline void tick_one(Apu2a03 *a) {
    a->cycle++;
    a->apu_clk = !a->apu_clk;

    /* Triangle: clocked every CPU cycle */
    if (a->tri.timer > 0) {
        a->tri.timer--;
    } else {
        a->tri.timer = a->tri.timer_period;
        if (a->tri.len > 0 && a->tri.lin > 0)
            a->tri.seq = (a->tri.seq + 1) & 31;
    }

    /* Pulse, noise, DMC: clocked every 2 CPU cycles (APU clock) */
    if (a->apu_clk) {
        for (int i = 0; i < 2; i++) {
            ApuPulse *p = &a->pulse[i];
            if (p->timer > 0) {
                p->timer--;
            } else {
                p->timer = p->timer_period;
                p->seq   = (p->seq + 1) & 7;
            }
        }

        /* Noise */
        if (a->noise.timer > 0) {
            a->noise.timer--;
        } else {
            a->noise.timer = a->noise.period;
            uint8_t feedback = a->noise.mode
                ? ((a->noise.lfsr >> 6) & 1) ^ (a->noise.lfsr & 1)
                : ((a->noise.lfsr >> 1) & 1) ^ (a->noise.lfsr & 1);
            a->noise.lfsr = (uint16_t)((a->noise.lfsr >> 1) | (feedback << 14));
        }

    }

    /* DMC: its timer is clocked by the APU, on get (even) cycles, so the
     * rate table's CPU-cycle periods are halved and a DMA it asks for always
     * halts the CPU on a put cycle.  The output unit runs whether or not the
     * channel is enabled; $4015 only starts and stops the memory reader. */
    if (a->dmc_enabled) {
        if ((a->cycle & 1u) != 0) {
            /* put cycle: the timer holds */
        } else if (a->dmc.timer > 0) {
            a->dmc.timer--;
        } else {
            a->dmc.timer = (uint16_t)(a->dmc.period / 2u - 1u);
            if (!a->dmc.silence) {
                if (a->dmc.shift & 1) {
                    if (a->dmc.level <= 125) a->dmc.level += 2;
                } else {
                    if (a->dmc.level >= 2)   a->dmc.level -= 2;
                }
            }
            a->dmc.shift >>= 1;
            if (--a->dmc.bits_rem == 0) {
                a->dmc.bits_rem = 8;
                if (a->dmc.buf_empty) {
                    a->dmc.silence = true;
                } else {
                    a->dmc.silence  = false;
                    a->dmc.shift    = a->dmc.sample_buf;
                    a->dmc.buf_empty = true;
                }
            }
        }
        /* The memory reader refills an empty buffer ("reload" DMA); after a
         * $4015 enable the first fetch waits out start_delay. */
        if (a->dmc.start_delay && --a->dmc.start_delay) {
            /* waiting */
        } else if (a->dmc.buf_empty && a->dmc.bytes_rem > 0) {
            if (a->dma_external) {
                a->dmc.dma_pending = true;
            } else if (a->mem_read) {
                apu2a03_dmc_fill(a, a->mem_read(a->dmc.cur_addr, a->mem_ud));
            }
        }
    }

    /* Frame counter (fc_steps; on the 2A03 the 4-step sequence is 7457 Q,
     * 14913 H, 22371 Q, 29829 H with the IRQ flag on 29828-29830, the
     * 5-step's ends 37281 H).  "get" cycles are the even ones (apu2a03.h). */
    {
        const FcSteps *fs = &fc_steps[a->pal];
        bool get = (a->cycle & 1u) == 0;
        if (a->fc_clear_pending && !get) {   /* cleared going from put into get */
            a->fc_irq = false;
            a->fc_clear_pending = false;
        }
        if (a->fc_write_delay && --a->fc_write_delay == 0) {
            a->fc_mode = (a->fc_new >> 7) & 1;
            a->fc_div = 0;
            if (a->fc_mode) clock_frame(a, true);   /* 5-step: clocks at once */
        }
        uint32_t t = ++a->fc_div;
        bool irq_cycle = false;
        if (t == fs->q1 || t == fs->q2) clock_frame(a, false);
        else if (t == fs->h1) clock_frame(a, true);
        if (!a->fc_mode) {
            if (t == fs->end4) clock_frame(a, true);
            if (t >= fs->end4 - 1 && t <= fs->end4 + 1) irq_cycle = true;
            if (t == fs->end4 + 1) a->fc_div = 0;
        } else {
            if (t == fs->end5) clock_frame(a, true);
            if (t == fs->end5 + 1) a->fc_div = 0;
        }
        if (irq_cycle && a->frame_irq_enabled && !a->fc_irq_inhibit)
            a->fc_irq = true;
    }

    /* Sample generation */
    a->sample_acc += 1.0;
    if (a->sample_acc >= a->clock_pps) {
        a->sample_acc -= a->clock_pps;
        if (a->frame_n < 1024) {
            float s = mix(
                pulse_out(&a->pulse[0], 0, a->ch_en[0], a->sweep_enabled),
                pulse_out(&a->pulse[1], 1, a->ch_en[1], a->sweep_enabled),
                tri_out(&a->tri,           a->ch_en[2]),
                noise_out(&a->noise,       a->ch_en[3]),
                dmc_out(&a->dmc,           a->dmc_enabled && a->ch_en[4])
            );
            if (a->mute_chip) s = 0.0f;
            s += a->ext_in;
            if (a->mute_out) s = 0.0f;
            a->frame_buf[a->frame_n++] = s;
        }
    }
}

void apu2a03_tick(Apu2a03 *a) { tick_one(a); }

/* ── Batched run ─────────────────────────────────────────────────────────────
 * apu2a03_run() moves the channel timers on arithmetically between the
 * cycles where anything else happens - an output sample, a frame counter
 * step, a DMC timer expiry - and runs those through tick_one(), so the
 * result is the same as ticking every cycle.  Unusual states (a pending
 * $4017 write or flag clear, the DMC's start delay, an internal DMC fetch)
 * just tick. */

/* A down counter reloaded with `period` after reaching 0, clocked n times:
 * returns how often it reloaded. */
static inline uint32_t count_down(uint16_t *timer, uint16_t period, uint32_t n) {
    if (n <= *timer) { *timer = (uint16_t)(*timer - n); return 0; }
    uint32_t r = n - *timer - 1u;
    *timer = (uint16_t)(period - r % (period + 1u));
    return 1u + r / (period + 1u);
}

/* n cycles in which none of the events above happens. */
static void fast_forward(Apu2a03 *a, uint32_t n) {
    uint32_t e = count_down(&a->tri.timer, a->tri.timer_period, n);
    if (e && a->tri.len > 0 && a->tri.lin > 0) a->tri.seq = (uint8_t)((a->tri.seq + e) & 31u);

    uint32_t clocks = a->apu_clk ? n / 2u : (n + 1u) / 2u;   /* cycles with apu_clk set */
    if (n & 1u) a->apu_clk = !a->apu_clk;
    for (int i = 0; i < 2; i++) {
        ApuPulse *p = &a->pulse[i];
        e = count_down(&p->timer, p->timer_period, clocks);
        p->seq = (uint8_t)((p->seq + e) & 7u);
    }
    for (e = count_down(&a->noise.timer, a->noise.period, clocks); e; e--) {
        uint8_t feedback = a->noise.mode
            ? ((a->noise.lfsr >> 6) & 1) ^ (a->noise.lfsr & 1)
            : ((a->noise.lfsr >> 1) & 1) ^ (a->noise.lfsr & 1);
        a->noise.lfsr = (uint16_t)((a->noise.lfsr >> 1) | (feedback << 14));
    }

    if (a->dmc_enabled) {
        /* even (get) cycles among cycle+1 .. cycle+n: no expiry among them */
        uint32_t gets = (uint32_t)(((a->cycle + n) >> 1) - (a->cycle >> 1));
        a->dmc.timer = (uint16_t)(a->dmc.timer - gets);
        if (a->dmc.buf_empty && a->dmc.bytes_rem > 0) a->dmc.dma_pending = true;
    }
    a->fc_div += n;
    a->sample_acc += (double)n;   /* exact: the same as n additions of 1.0 */
    a->cycle += n;
}

/* Cycles from now to the next event's tick (1 = the next cycle). */
static uint64_t next_event(const Apu2a03 *a) {
    /* the next output sample: sample_acc + d >= clock_pps */
    double room = a->clock_pps - a->sample_acc;
    uint64_t d = room < 1.0 ? 1u : (uint64_t)room;
    if (a->sample_acc + (double)d < a->clock_pps) d++;
    while (d > 1 && a->sample_acc + (double)(d - 1) >= a->clock_pps) d--;

    const FcSteps *fs = &fc_steps[a->pal];
    const uint32_t steps4[] = { fs->q1, fs->h1, fs->q2, fs->end4 - 1, fs->end4, fs->end4 + 1 };
    const uint32_t steps5[] = { fs->q1, fs->h1, fs->q2, fs->end5, fs->end5 + 1 };
    const uint32_t *st = a->fc_mode ? steps5 : steps4;
    int n = a->fc_mode ? 5 : 6;
    uint64_t f = 1;                               /* past them all: just tick */
    for (int i = 0; i < n; i++)
        if (st[i] > a->fc_div) { f = st[i] - a->fc_div; break; }
    if (f < d) d = f;

    if (a->dmc_enabled) {
        /* the timer expires on the get cycle where it is 0 */
        uint64_t first_get = ((a->cycle + 1u) & 1u) ? 2u : 1u;
        uint64_t x = first_get + 2u * a->dmc.timer;
        if (x < d) d = x;
    }
    return d;
}

void apu2a03_run(Apu2a03 *a, uint64_t to) {
    while (a->cycle < to) {
        if (a->fc_write_delay || a->fc_clear_pending ||
            (a->dmc_enabled && (a->dmc.start_delay ||
                                (!a->dma_external && a->dmc.buf_empty && a->dmc.bytes_rem > 0)))) {
            tick_one(a);
            continue;
        }
        uint64_t left = to - a->cycle, d = next_event(a);
        if (d <= left) {
            if (d > 1) fast_forward(a, (uint32_t)(d - 1));
            tick_one(a);
        } else {
            fast_forward(a, (uint32_t)left);
        }
    }
}

uint64_t apu2a03_until_event(const Apu2a03 *a) {
    if (a->fc_write_delay || a->fc_clear_pending) return 0;
    uint64_t best = 1u << 30;   /* nothing pending: "a long way off" */
    if (!a->fc_mode && a->frame_irq_enabled && !a->fc_irq_inhibit) {
        uint32_t irq_at = fc_steps[a->pal].end4 - 1u;   /* the IRQ flag's first cycle */
        best = a->fc_div < irq_at ? irq_at - a->fc_div : 1;
    }
    if (a->dmc_enabled) {
        if (a->dmc.start_delay) return 0;
        if (a->dmc.buf_empty) {
            if (a->dmc.bytes_rem > 0 && !a->dmc.dma_pending) return 0;
        } else if (a->dmc.bytes_rem > 0) {
            /* the buffer empties (and the reader asks for a DMA) on the
             * bits_rem-th timer expiry; the timer counts on even cycles */
            uint64_t k = (uint64_t)a->dmc.timer + 1u + (uint64_t)(a->dmc.bits_rem - 1u) * (a->dmc.period / 2u);
            uint64_t ticks = 2u * k - (a->cycle & 1u);
            if (ticks - 1u < best) best = ticks - 1u;
        }
    }
    return best;
}

/* ── Register writes ─────────────────────────────────────────────────────── */

/* Register writes land on CPU cycle a->cycle + 1: the machine has brought
 * the APU up to the cycle before (apu2a03.h). */
void apu2a03_write(Apu2a03 *a, uint16_t addr, uint8_t v) {
    switch (addr) {
    /* ── Pulse 1 ─────── */
    case 0x4000:
        a->pulse[0].duty      = v >> 6;
        a->pulse[0].halt      = (v >> 5) & 1;
        a->pulse[0].const_vol = (v >> 4) & 1;
        a->pulse[0].vol       = v & 0xF;
        break;
    case 0x4001:
        if (!a->sweep_enabled) break;
        a->pulse[0].sweep_en     = (v >> 7) & 1;
        a->pulse[0].sweep_period = (v >> 4) & 7;
        a->pulse[0].sweep_neg    = (v >> 3) & 1;
        a->pulse[0].sweep_shift  = v & 7;
        a->pulse[0].sweep_reload = true;
        break;
    case 0x4002:
        a->pulse[0].timer_period = (a->pulse[0].timer_period & 0x700) | v;
        break;
    case 0x4003:
        a->pulse[0].timer_period = (a->pulse[0].timer_period & 0xFF) | ((uint16_t)(v & 7) << 8);
        if (a->ch_en[0]) a->pulse[0].len = len_table[v >> 3];
        a->pulse[0].env_start = true;
        a->pulse[0].seq       = 0;
        break;
    /* ── Pulse 2 ─────── */
    case 0x4004:
        a->pulse[1].duty      = v >> 6;
        a->pulse[1].halt      = (v >> 5) & 1;
        a->pulse[1].const_vol = (v >> 4) & 1;
        a->pulse[1].vol       = v & 0xF;
        break;
    case 0x4005:
        if (!a->sweep_enabled) break;
        a->pulse[1].sweep_en     = (v >> 7) & 1;
        a->pulse[1].sweep_period = (v >> 4) & 7;
        a->pulse[1].sweep_neg    = (v >> 3) & 1;
        a->pulse[1].sweep_shift  = v & 7;
        a->pulse[1].sweep_reload = true;
        break;
    case 0x4006:
        a->pulse[1].timer_period = (a->pulse[1].timer_period & 0x700) | v;
        break;
    case 0x4007:
        a->pulse[1].timer_period = (a->pulse[1].timer_period & 0xFF) | ((uint16_t)(v & 7) << 8);
        if (a->ch_en[1]) a->pulse[1].len = len_table[v >> 3];
        a->pulse[1].env_start = true;
        a->pulse[1].seq       = 0;
        break;
    /* ── Triangle ────── */
    case 0x4008:
        a->tri.halt      = (v >> 7) & 1;
        a->tri.lin_load  = v & 0x7F;
        break;
    case 0x400A:
        a->tri.timer_period = (a->tri.timer_period & 0x700) | v;
        break;
    case 0x400B:
        a->tri.timer_period = (a->tri.timer_period & 0xFF) | ((uint16_t)(v & 7) << 8);
        if (a->ch_en[2]) a->tri.len = len_table[v >> 3];
        a->tri.lin_reload = true;
        break;
    /* ── Noise ──────── */
    case 0x400C:
        a->noise.halt      = (v >> 5) & 1;
        a->noise.const_vol = (v >> 4) & 1;
        a->noise.vol       = v & 0xF;
        break;
    case 0x400E:
        a->noise.mode   = (v >> 7) & 1;
        a->noise.period = apu2a03_noise_periods[a->pal][v & 0xF];
        break;
    case 0x400F:
        if (a->ch_en[3]) a->noise.len = len_table[v >> 3];
        a->noise.env_start = true;
        break;
    /* ── DMC ─────────── */
    case 0x4010:
        if (!a->dmc_enabled) { a->dmc.irq_flag = false; break; }
        a->dmc.irq_en   = (v >> 7) & 1;
        a->dmc.loop     = (v >> 6) & 1;
        a->dmc.rate_idx = v & 0xF;
        a->dmc.period   = dmc_rate[a->pal][v & 0xF];
        if (!a->dmc.irq_en) a->dmc.irq_flag = false;
        break;
    case 0x4011:
        if (!a->dmc_enabled) break;
        a->dmc.level = v & 0x7F;
        break;
    case 0x4012:
        if (!a->dmc_enabled) break;
        a->dmc.start_addr = (uint16_t)(0xC000 + ((uint16_t)v << 6));
        break;
    case 0x4013:
        if (!a->dmc_enabled) break;
        a->dmc.start_len = (uint16_t)((v << 4) + 1);
        break;
    /* ── Status ──────── */
    case 0x4015:
        for (int i = 0; i < 5; i++) {
            a->ch_en[i] = (v >> i) & 1;
            if (i == 4 && !a->dmc_enabled) a->ch_en[i] = false;
            if (!a->ch_en[i]) {
                if (i < 2) a->pulse[i].len = 0;
                else if (i == 2) a->tri.len = 0;
                else if (i == 3) a->noise.len = 0;
                else { a->dmc.bytes_rem = 0; a->dmc.start_delay = 0; }
            } else if (i == 4 && a->dmc.bytes_rem == 0) {
                a->dmc.cur_addr  = a->dmc.start_addr;
                a->dmc.bytes_rem = a->dmc.start_len;
                /* the first fetch comes 2 or 3 cycles later (get/put) */
                if (a->dmc.buf_empty) a->dmc.start_delay = ((a->cycle + 1u) & 1u) ? 3 : 2;
            }
        }
        if (!a->ch_en[4] && a->dmc.dma_pending) {
            a->dmc.dma_pending = false;
            a->dmc.dma_abort = true;
        }
        a->dmc.irq_flag = false;
        break;
    /* ── Frame counter ─ */
    case 0x4017:
        /* the inhibit flag acts at once; the sequence restarts 3 or 4
         * cycles later, depending on whether this is a get or put cycle */
        a->fc_irq_inhibit = ((v >> 6) & 1) || !a->frame_irq_enabled;
        if (a->fc_irq_inhibit) { a->fc_irq = false; a->fc_clear_pending = false; }
        a->fc_new = v;
        a->fc_write_delay = ((a->cycle + 1u) & 1u) ? 4 : 3;
        break;
    }
    if (a->write_tap) a->write_tap(addr, v, a->write_tap_ud);
}

uint8_t apu2a03_read(Apu2a03 *a, uint16_t addr) {
    if (addr != 0x4015) return 0;
    uint8_t s = 0;
    if (a->pulse[0].len > 0) s |= 0x01;
    if (a->pulse[1].len > 0) s |= 0x02;
    if (a->tri.len      > 0) s |= 0x04;
    if (a->noise.len    > 0) s |= 0x08;
    if (a->dmc_enabled && a->dmc.bytes_rem > 0) s |= 0x10;
    if (a->frame_irq_enabled && a->fc_irq)      s |= 0x40;
    if (a->dmc_enabled && a->dmc.irq_flag)      s |= 0x80;
    /* clears the frame flag at the next get cycle; the DMC's flag is
     * cleared by writing $4015 or $4010 */
    if (a->fc_irq) a->fc_clear_pending = true;
    return s;
}

void apu2a03_dmc_fill(Apu2a03 *a, uint8_t byte) {
    a->dmc.dma_pending = false;
    if (a->dmc.bytes_rem == 0) return;   /* disabled while the DMA ran */
    a->dmc.sample_buf = byte;
    a->dmc.buf_empty  = false;
    a->dmc.cur_addr   = (a->dmc.cur_addr == 0xFFFF) ? 0x8000 : (uint16_t)(a->dmc.cur_addr + 1);
    if (--a->dmc.bytes_rem == 0) {
        if (a->dmc.loop) {
            a->dmc.cur_addr  = a->dmc.start_addr;
            a->dmc.bytes_rem = a->dmc.start_len;
        } else if (a->dmc.irq_en) {
            a->dmc.irq_flag = true;
        }
    }
}

/* ── Init / reset / destroy ──────────────────────────────────────────────── */

void apu2a03_reset(Apu2a03 *a) {
    /* Silence all channels, keep audio device and external hooks */
    GemuAudioOut *dev = a->audio_dev;
    double pps              = a->clock_pps;
    uint8_t (*mr)(uint16_t, void*) = a->mem_read;
    void *mu = a->mem_ud;
    void (*tap)(uint16_t, uint8_t, void*) = a->write_tap;
    void *tu = a->write_tap_ud;
    void (*ftap)(void *, bool) = a->frame_tap;
    bool sweep_enabled = a->sweep_enabled;
    bool dmc_enabled = a->dmc_enabled;
    bool frame_irq_enabled = a->frame_irq_enabled;
    bool dma_external = a->dma_external;
    bool pal = a->pal;
    memset(a, 0, sizeof(*a));
    a->dma_external = dma_external;
    a->pal          = pal;
    a->audio_dev    = dev;
    a->clock_pps    = pps;
    a->mem_read     = mr;
    a->mem_ud       = mu;
    a->write_tap    = tap;
    a->write_tap_ud = tu;
    a->frame_tap    = ftap;
    a->sweep_enabled = sweep_enabled;
    a->dmc_enabled = dmc_enabled;
    a->frame_irq_enabled = frame_irq_enabled;
    a->noise.lfsr = 1;
    a->dmc.bits_rem = 8;
    a->dmc.buf_empty = true;
    a->dmc.silence   = true;
}

bool apu2a03_init(Apu2a03 *a, uint32_t cpu_clock_hz) {
    memset(a, 0, sizeof(*a));
    a->noise.lfsr    = 1;
    a->dmc.bits_rem  = 8;
    a->dmc.buf_empty = true;
    a->dmc.silence   = true;
    a->sweep_enabled = true;
    a->dmc_enabled = true;
    a->frame_irq_enabled = true;
    a->clock_pps     = (double)cpu_clock_hz / (double)APU2A03_SAMPLE_RATE;

    a->audio_dev = gemu_audio_open("apu", (int)APU2A03_SAMPLE_RATE);
    return a->audio_dev != NULL;
}

void apu2a03_destroy(Apu2a03 *a) {
    gemu_audio_close(a->audio_dev);
    a->audio_dev = NULL;
}
