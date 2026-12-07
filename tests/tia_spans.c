/* The TIA's shortcuts (vga/mos/tia.c: quiet HBLANK, idle spans and what
 * they run through) against the TIA a colour clock at a time: two TIAs get
 * the same random register writes at random times, one with its debug view
 * on, which runs every clock through tick() and changes nothing else but
 * the view's own buffers.  The whole state is compared after every run.
 * Run: ninja check-tia_spans */
#include "tia.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }

static bool same_bytes(const Tia *a, const Tia *b, size_t from, size_t to) {
    return !memcmp((const char *)a + from, (const char *)b + from, to - from);
}

/* Everything but the debug view (its flag and buffers) and the padding in
 * the delayed writes. */
static bool same(const Tia *a, const Tia *b) {
    if (!same_bytes(a, b, 0, offsetof(Tia, dq)) || a->dq_n != b->dq_n) return false;
    for (int i = 0; i < a->dq_n; i++)
        if (a->dq[i].when != b->dq[i].when || a->dq[i].reg != b->dq[i].reg ||
            a->dq[i].val != b->dq[i].val)
            return false;
    return same_bytes(a, b, offsetof(Tia, dq_n), offsetof(Tia, debug_view)) &&
           !memcmp(&a->sound.ch, &b->sound.ch, sizeof a->sound.ch) &&
           a->sound.buf_n == b->sound.buf_n &&
           !memcmp(a->sound.buf, b->sound.buf, sizeof(float) * (size_t)a->sound.buf_n) &&
           a->sound_clock == b->sound_clock;
}

/* A register write, weighted the way the shortcuts care about: graphics
 * and enables often off, so objects draw nothing; positions, HMOVE, sizes,
 * playfield, now and then the blanks and a new frame. */
static void pick(uint8_t *reg, uint8_t *val) {
    uint32_t r = rnd() % 100;
    uint8_t v = (uint8_t)rnd();
    if (r < 12)      { *reg = (uint8_t)(0x1B + rnd() % 2); v = (rnd() % 3) ? 0 : v; }  /* GRP0/1 */
    else if (r < 20) { *reg = (uint8_t)(0x1D + rnd() % 3); v = (rnd() % 3) ? 0 : 2; }  /* ENAM0/1, ENABL */
    else if (r < 30) { *reg = (uint8_t)(0x10 + rnd() % 5); }                          /* RESP0..RESBL */
    else if (r < 36) { *reg = 0x2A; }                                                  /* HMOVE */
    else if (r < 44) { *reg = (uint8_t)(0x20 + rnd() % 5); }                          /* HMP0..HMBL */
    else if (r < 50) { *reg = (uint8_t)(0x04 + rnd() % 2); }                          /* NUSIZ0/1 */
    else if (r < 58) { *reg = (uint8_t)(0x0D + rnd() % 3); }                          /* PF0-2 */
    else if (r < 62) { *reg = 0x0A; }                                                  /* CTRLPF */
    else if (r < 66) { *reg = 0x01; v = (rnd() % 4) ? 0 : v; }                         /* VBLANK */
    else if (r < 67) { *reg = 0x00; v = (rnd() % 2) ? 2 : 0; }                         /* VSYNC */
    else             { *reg = (uint8_t)(rnd() % 0x2D); }
    *val = v;
}

int main(void) {
    static Tia a, b;
    unsigned long runs = 0;
    for (int seed = 1; seed <= 8; seed++) {
        rs = 0x9E3779B97F4A7C15ull * (uint64_t)seed;
        tia_init(&a);
        tia_init(&b);
        b.debug_view = true;   /* every clock through tick() */
        for (int i = 0; i < 25000; i++) {
            uint32_t k = rnd() % 8 == 0 ? rnd() % 400 + 1 : rnd() % 40 + 1;
            uint64_t target = a.clock + k;
            tia_run(&a, target);
            tia_run(&b, target);
            runs++;
            if (!same(&a, &b)) {
                fprintf(stderr, "seed %d, run %d: the TIAs differ at clock %llu (line %d, clock %d)\n",
                        seed, i, (unsigned long long)a.clock, a.scanline, a.hctr);
            }
            CHECK(same(&a, &b));
            for (int w = (int)(rnd() % 3); w > 0; w--) {
                uint8_t reg, val;
                pick(&reg, &val);
                CHECK(tia_write(&a, reg, val) == tia_write(&b, reg, val));
            }
        }
    }
    printf("tia_spans: %lu runs, %u checks passed\n", runs, checks);
    return 0;
}
