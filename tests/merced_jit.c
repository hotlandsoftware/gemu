/* Differential test: -accel jit against the interpreter.
 *
 * Generates random IA-64 programs from the instructions the translator
 * handles natively or by direct call (A-unit ALU and compares, zxt/sxt,
 * tbit/extr/dep.z/shrp, movl, loads/stores with post-increment, br.cond,
 * br.cloop, plus a system instruction that takes the full helper path),
 * runs each from the same random register state - static, banked and
 * rotating stacked GRs, rotating predicates, NaT bits, a timer deadline -
 * through merced_run_fast() under both engines, and compares the whole
 * architectural state and memory.  Faults land on dead-loop bundles, so
 * fault delivery is compared too.
 *
 * Run with: python3 tools/ia64/run_merced_jit_test.py [programs] [seed] */
#include "merced.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_SIZE   (1u << 20)
#define CODE_BASE  0x20000u
#define DATA_BASE  0x80000u
#define DATA_SIZE  0x10000u
#define N_BUNDLES  48

typedef struct {
    uint8_t *ram;
} Mem;

static uint64_t mem_read(void *ud, uint64_t addr, unsigned size) {
    Mem *m = ud;
    uint64_t v = 0;
    if (addr < RAM_SIZE && addr + size <= RAM_SIZE)
        memcpy(&v, m->ram + addr, size);
    else
        v = size == 8 ? ~UINT64_C(0) : (UINT64_C(1) << (size * 8)) - 1;
    return v;
}

static void mem_write(void *ud, uint64_t addr, uint64_t v, unsigned size) {
    Mem *m = ud;
    if (addr < RAM_SIZE && addr + size <= RAM_SIZE)
        memcpy(m->ram + addr, &v, size);
}

static uint8_t *mem_page(void *ud, uint64_t pa_page, uint16_t *slow_off) {
    Mem *m = ud;
    *slow_off = 0xFFFF;
    return pa_page + 0x1000 <= RAM_SIZE ? m->ram + pa_page : NULL;
}

/* ── random source (xorshift64*) ──────────────────────────────────────── */
static uint64_t rng_state;
static uint64_t rnd(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * UINT64_C(2685821657736338717);
}
static unsigned rn(unsigned n) { return (unsigned)(rnd() % n); }
static bool chain_mode;      /* gen_chain_program() instead of random code */
static bool call_mode;       /* gen_call_program(): calls, alloc, returns */
static bool alat_mode;       /* destinations mostly r40/r41: ld.a, writes, ld.c */
static bool be_mode;         /* PSR.be: big-endian data references (HP-UX) */
static uint64_t prime_raw;   /* instruction mode: an M slot run first (fills the host TLB) */

/* ── encoders ─────────────────────────────────────────────────────────── */
#define F(v, lo, w) ((((uint64_t)(v)) & ((UINT64_C(1) << (w)) - 1)) << (lo))

static const uint64_t NOP_MI = UINT64_C(1) << 27;     /* nop.m / nop.i */
static const uint64_t NOP_B  = F(2, 37, 4);

static void put_bundle(uint8_t *at, unsigned tmpl, uint64_t s0, uint64_t s1,
                       uint64_t s2) {
    uint64_t lo = tmpl | (s0 << 5) | (s1 << 46);
    uint64_t hi = (s1 >> 18) | (s2 << 23);
    memcpy(at, &lo, 8);
    memcpy(at + 8, &hi, 8);
}

/* "nop.m; nop.i; br self": merced_step() halts on it (MERCED_HALT_DEADLOOP) */
static void put_deadloop(uint8_t *at) {
    put_bundle(at, 0x10, NOP_MI, NOP_MI, F(4, 37, 4));
}

/* Registers: never r2/r3 as a destination (the memory base pointers). */
static unsigned rsrc(void) {
    switch (rn(4)) {
    case 0:  return rn(16);
    case 1:  return 16 + rn(16);
    default: return 32 + rn(96);
    }
}
static unsigned rdst(void) {
    if (alat_mode && rn(2)) return 40 + rn(2);
    unsigned r;
    do r = rsrc(); while (r == 2 || r == 3);
    return r;
}
static unsigned rqp(void) { return rn(2) ? 0 : rn(64); }
static unsigned rpr(void) { return rn(64); }

/* A-unit instruction (valid in M and I slots) */
static uint64_t gen_alu(void) {
    unsigned qp = rqp();
    switch (rn(14)) {
    case 12: {                                  /* A6 eq/ne and A7 parallel */
        unsigned tb = rn(2), ta = tb ? rn(2) : 1;
        unsigned r2 = tb && rn(4) ? 0 : rsrc();     /* A7 wants r0 */
        return F(0xC + rn(3),37,4) | F(tb,36,1) | F(rn(2),34,2) | F(ta,33,1) |
               F(rpr(),27,6) | F(rsrc(),20,7) | F(r2,13,7) | F(rn(2),12,1) |
               F(rpr(),6,6) | F(qp,0,6);
    }
    case 13: {                                  /* A8 eq/ne parallel imm */
        unsigned imm = rn(256);
        return F(0xC + rn(3),37,4) | F(imm >> 7,36,1) | F(2 + rn(2),34,2) |
               F(1,33,1) | F(rpr(),27,6) | F(rsrc(),20,7) | F(imm,13,7) |
               F(rn(2),12,1) | F(rpr(),6,6) | F(qp,0,6);
    }
    case 9:                                     /* A1 addp4 */
        return F(8,37,4) | F(2,29,4) | F(rsrc(),20,7) | F(rsrc(),13,7) |
               F(rdst(),6,7) | F(qp,0,6);
    case 10:                                    /* A2 shladdp4 */
        return F(8,37,4) | F(6,29,4) | F(rn(4),27,2) |
               F(rsrc(),20,7) | F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    case 11: {                                  /* A4 addp4 imm14 */
        unsigned imm = rn(1u << 14);
        return F(8,37,4) | F(imm >> 13,36,1) | F(3,34,2) | F(imm >> 7,27,6) |
               F(rsrc(),20,7) | F(imm,13,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 0: {                                   /* A1 add/sub/logic */
        static const uint8_t x4x2b[][2] = { {0,0},{0,1},{1,1},{1,0},
                                            {3,0},{3,1},{3,2},{3,3} };
        unsigned k = rn(8);
        return F(8,37,4) | F(x4x2b[k][0],29,4) | F(x4x2b[k][1],27,2) |
               F(rsrc(),20,7) | F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 1:                                     /* A2 shladd */
        return F(8,37,4) | F(4,29,4) | F(rn(4),27,2) |
               F(rsrc(),20,7) | F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    case 2: {                                   /* A3 imm8 sub/logic */
        unsigned imm = rn(256);
        bool sub = rn(5) == 0;
        return F(8,37,4) | F(imm >> 7,36,1) | F(sub ? 9 : 0xB,29,4) |
               F(sub ? 1 : rn(4),27,2) | F(rsrc(),20,7) | F(imm,13,7) |
               F(rdst(),6,7) | F(qp,0,6);
    }
    case 3: {                                   /* A4 adds imm14 */
        unsigned imm = rn(1u << 14);
        return F(8,37,4) | F(imm >> 13,36,1) | F(2,34,2) | F(imm >> 7,27,6) |
               F(rsrc(),20,7) | F(imm,13,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 4: {                                   /* A5 addl imm22 */
        unsigned imm = rn(1u << 22);
        return F(9,37,4) | F(imm >> 21,36,1) | F(imm >> 7,27,9) |
               F(imm >> 16,22,5) | F(rn(4),20,2) | F(imm,13,7) |
               F(rdst(),6,7) | F(qp,0,6);
    }
    case 5: case 6: {                           /* A6 cmp reg */
        return F(0xC + rn(3),37,4) | F(rn(2),34,2) | F(rpr(),27,6) |
               F(rsrc(),20,7) | F(rsrc(),13,7) | F(rn(2),12,1) |
               F(rpr(),6,6) | F(qp,0,6);
    }
    default: {                                  /* A8 cmp imm */
        unsigned imm = rn(256);
        return F(0xC + rn(3),37,4) | F(imm >> 7,36,1) | F(2 + rn(2),34,2) |
               F(rpr(),27,6) | F(rsrc(),20,7) | F(imm,13,7) |
               F(rn(2),12,1) | F(rpr(),6,6) | F(qp,0,6);
    }
    }
}

/* I-unit-only instructions, including native bit fields and transfers. */
static uint64_t gen_i(void) {
    unsigned qp = rqp();
    switch (rn(15)) {
    case 12: {                                  /* mov pr = r2, mask17 */
        unsigned mask = rn(1u << 17);
        return F(3,33,3) | F(mask >> 16,36,1) | F(mask >> 8,24,8) |
               F(rsrc(),13,7) | F(mask >> 1,6,7) | F(qp,0,6);
    }
    case 13: {                                  /* mov pr.rot = imm44 */
        uint64_t imm = rnd();
        return F(2,33,3) | F(imm >> 27,36,1) | F(imm,6,27) | F(qp,0,6);
    }
    case 14: {                                  /* shl, shr.u, shr (I7/I5) */
        static const uint8_t x2bc[][2] = { {0,1}, {0,0}, {2,0} };
        unsigned k = rn(3);
        return F(7,37,4) | F(1,36,1) | F(1,33,1) | F(x2bc[k][1],30,2) |
               F(x2bc[k][0],28,2) | F(rsrc(),20,7) | F(rsrc(),13,7) |
               F(rdst(),6,7) | F(qp,0,6);
    }
    case 10: {                                  /* chk.s.i r2, a few bundles on */
        unsigned imm = 1 + rn(4);
        return F(1,33,3) | F(imm >> 7,20,13) | F(rsrc(),13,7) | F(imm,6,7) |
               F(qp,0,6);
    }
    case 0: {                                   /* zxt/sxt */
        static const uint8_t x6[] = { 0x10, 0x11, 0x12, 0x14, 0x15, 0x16 };
        return F(x6[rn(6)],27,6) | F(rsrc(),20,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 1:                                     /* tbit/tnat (normal / unc) */
        return F(5,37,4) | F(rpr(),27,6) | F(rsrc(),20,7) | F(rn(64),14,6) |
               F(rn(2),13,1) | F(rn(2),12,1) | F(rpr(),6,6) | F(qp,0,6);
    case 2:                                     /* extr / extr.u */
        return F(5,37,4) | F(1,34,2) | F(rn(64),27,6) | F(rsrc(),20,7) |
               F(rn(64),14,6) | F(rn(2),13,1) | F(rdst(),6,7) | F(qp,0,6);
    case 3:                                     /* dep.z reg / imm8 */
        return F(5,37,4) | F(rn(2),36,1) | F(1,34,2) | F(1,33,1) |
               F(rn(64),27,6) | F(rn(2),26,1) | F(rn(64),20,6) |
               F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    case 4:                                     /* shrp */
        return F(5,37,4) | F(3,34,2) | F(rn(64),27,6) | F(rsrc(),20,7) |
               F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    case 5:                                     /* mov r1 = pr */
        return F(0x33,27,6) | F(rdst(),6,7) | F(qp,0,6);
    case 6:                                     /* dep r / imm1 */
        if (rn(2)) {
            unsigned cpos = rn(64);
            return F(4,37,4) | F(cpos >> 5,36,1) | F(cpos >> 3,34,2) |
                   F(cpos >> 2,33,1) | F(cpos,31,2) | F(rn(16),27,4) |
                   F(rsrc(),20,7) | F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
        }
        return F(5,37,4) | F(rn(2),36,1) | F(3,34,2) | F(1,33,1) |
               F(rn(64),27,6) | F(rsrc(),20,7) | F(rn(64),14,6) |
               F(rdst(),6,7) | F(qp,0,6);
    case 7:                                     /* mov r = ip / b */
        return F(rn(2) ? 0x30 : 0x31,27,6) | F(rn(8),13,3) |
               F(rdst(),6,7) | F(qp,0,6);
    case 8:                                     /* mov b = r */
        return F(7,33,3) | F(rsrc(),13,7) | F(rn(8),6,3) | F(qp,0,6);
    case 9: {                                   /* PFS, LC, EC transfers */
        unsigned ar = rn(16) ? 64 + rn(3) : rn(128);
        unsigned kind = rn(3), imm = rn(256);
        /* Loop bodies must terminate; full-width LC writes are exercised
         * separately in the single-instruction cases below. */
        if (ar == 65 && kind != 0) { kind = 2; imm &= 3; }
        return F(kind == 0 ? 0x32 : kind == 1 ? 0x2A : 0x0A,27,6) |
               F(kind == 2 ? imm >> 7 : 0,36,1) | F(ar,20,7) |
               F(kind == 2 ? imm : rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    default:
        return gen_alu();
    }
}

/* M-unit instruction */
static uint64_t gen_m(void) {
    unsigned qp = rqp();
    unsigned base = alat_mode ? 3 : 2 + rn(2);
    unsigned pick = rn(20);
    if (alat_mode && rn(2)) pick = 11 + rn(2);
    switch (pick) {
    case 19: {                                  /* M16 cmpxchg, xchg, fetchadd */
        static const uint8_t x6s[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
                                       0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
                                       0x12, 0x13, 0x16, 0x17 };
        unsigned x6 = x6s[rn(16)];
        /* x = 3 with x6 <= 3 are the M21 check loads */
        return F(4,37,4) | F(x6,30,6) | F(rn(4),28,2) | F(1,27,1) |
               F(base,20,7) | (x6 >= 0x12 ? F(rn(8),13,3) : F(rsrc(),13,7)) |
               F(rdst(),6,7) | F(qp,0,6);
    }
    case 18: {                                  /* mov r1 = cr3 / mov r1 = psr */
        static const unsigned crs[] = { 0, 1, 2, 8, 16, 17, 20, 21, 64, 66, 72, 65 };
        unsigned cr = crs[rn(rn(8) ? 11 : 12)];     /* cr.ivr now and then */
        unsigned x6 = rn(4) ? 0x24 : 0x25;
        return F(1,37,4) | F(x6,27,6) | F(cr,20,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 16: {                                  /* lfetch (.excl/.fault) */
        unsigned x6 = 0x2C + rn(4), imm = rn(512);
        switch (rn(3)) {
        case 0:                                 /* no update */
            return F(6,37,4) | F(x6,30,6) | F(base,20,7) | F(qp,0,6);
        case 1:                                 /* register update */
            return F(6,37,4) | F(1,36,1) | F(x6,30,6) | F(rsrc(),20,7) |
                   F(rsrc(),13,7) | F(qp,0,6);
        default:                                /* imm9 update */
            return F(7,37,4) | F(imm >> 8,36,1) | F(x6,30,6) |
                   F(imm >> 7,27,1) | F(rsrc(),20,7) | F(imm,13,7) | F(qp,0,6);
        }
    }
    case 17: {                                  /* chk.s.m r2, a few bundles on */
        unsigned imm = 1 + rn(4);
        return F(1,37,4) | F(1,33,3) | F(imm >> 7,20,13) | F(rsrc(),13,7) |
               F(imm,6,7) | F(qp,0,6);
    }
    case 14: case 15: {                         /* stf.spill / ldf.fill */
        bool st = pick == 14;
        unsigned fr = rn(128), x6 = st ? 0x3B : 0x1B;
        switch (rn(3)) {
        case 0:
            return F(6,37,4) | F(x6,30,6) | F(base,20,7) |
                   (st ? F(fr,13,7) : F(fr,6,7)) | F(qp,0,6);
        case 1:                                 /* register postincrement */
            return F(6,37,4) | F(1,36,1) | F(x6,30,6) | F(base,20,7) |
                   (st ? F(fr,13,7) | F(rsrc(),6,7) : F(rsrc(),13,7) | F(fr,6,7)) |
                   F(qp,0,6);
        default: {                              /* immediate postincrement */
            unsigned imm = 16 * rn(32);         /* mostly stays aligned */
            return F(7,37,4) | F(imm >> 8,36,1) | F(x6,30,6) |
                   F(imm >> 7,27,1) | F(base,20,7) |
                   (st ? F(fr,13,7) | F(imm,6,7) : F(imm,13,7) | F(fr,6,7)) |
                   F(qp,0,6);
        }
        }
    }
    case 13:                                    /* fc */
        return F(1,37,4) | F(0x30,27,6) | F(base,20,7) | F(qp,0,6);
    case 11:                                    /* ld.s, ld.a, ld.sa: ALAT entries */
    case 12: {                                  /* ld.c.clr / .nc / .clr.acq */
        static const uint8_t x6s[] = { 0x04, 0x08, 0x0C, 0x20, 0x24, 0x28 };
        unsigned x6 = x6s[rn(6)] + rn(4);
        if (alat_mode)                          /* same address, r2 never moves */
            return F(4,37,4) | F(x6,30,6) | F(2,20,7) | F(40 + rn(2),6,7) |
                   F(qp,0,6);
        switch (rn(3)) {
        case 0:                                 /* no update */
            return F(4,37,4) | F(x6,30,6) | F(base,20,7) | F(rdst(),6,7) |
                   F(qp,0,6);
        case 1:                                 /* register postincrement */
            return F(4,37,4) | F(1,36,1) | F(x6,30,6) | F(base,20,7) |
                   F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
        default: {                              /* immediate postincrement */
            unsigned imm = rn(512);
            return F(5,37,4) | F(imm >> 8,36,1) | F(x6,30,6) |
                   F(imm >> 7,27,1) | F(base,20,7) | F(imm,13,7) |
                   F(rdst(),6,7) | F(qp,0,6);
        }
        }
    }
    case 0: case 1:                             /* ld1-8 (+ reg postinc) */
        return F(4,37,4) | F(rn(4) ? 0 : 1,36,1) | F(rn(4),30,6) |
               F(base,20,7) | F(rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    case 2: {                                   /* ld imm postinc */
        unsigned imm = rn(512);
        return F(5,37,4) | F(imm >> 8,36,1) | F(rn(4),30,6) | F(imm >> 7,27,1) |
               F(base,20,7) | F(imm,13,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 3:                                     /* st1-8 */
        return F(4,37,4) | F(0x30 + rn(4),30,6) | F(base,20,7) |
               F(rsrc(),13,7) | F(qp,0,6);
    case 4: {                                   /* st imm postinc */
        unsigned imm = rn(512);
        return F(5,37,4) | F(imm >> 8,36,1) | F(0x30 + rn(4),30,6) |
               F(imm >> 7,27,1) | F(base,20,7) | F(rsrc(),13,7) |
               F(imm,6,7) | F(qp,0,6);
    }
    case 6:                                     /* setf.sig f1 = r2 */
        return F(6,37,4) | F(1,27,1) | F(0x1C,30,6) | F(rsrc(),13,7) |
               F(rn(128),6,7) | F(qp,0,6);
    case 7:                                     /* getf.sig r1 = f2 */
        return F(4,37,4) | F(1,27,1) | F(0x1C,30,6) | F(rn(128),13,7) |
               F(rdst(),6,7) | F(qp,0,6);
    case 10: {                                  /* synchronous barriers */
        static const uint8_t x6[] = { 0x20, 0x22, 0x23, 0x33 };
        return F(x6[rn(4)],27,6) | F(qp,0,6);
    }
    case 8: {                                   /* CCV, UNAT, FPSR transfers */
        static const unsigned ars[] = {32, 36, 40};
        unsigned ar = rn(16) ? ars[rn(3)] : rn(128);
        unsigned kind = rn(3), imm = rn(256);
        return F(kind == 2 ? 0 : 1,37,4) |
               F(kind == 0 ? 0x22 : kind == 1 ? 0x2A : 0x28,27,6) |
               F(kind == 2 ? imm >> 7 : 0,36,1) | F(ar,20,7) |
               F(kind == 2 ? imm : rsrc(),13,7) | F(rdst(),6,7) | F(qp,0,6);
    }
    case 5:
        if (rn(4) == 0)                         /* mov.m ar.ccv = r */
            return F(1,37,4) | F(0x2A,27,6) | F(32,20,7) | F(rsrc(),13,7) |
                   F(qp,0,6);
        return gen_alu();
    default:
        return gen_alu();
    }
}

/* F-unit instruction: the multiply-adds NT uses for integer multiply and
 * divide (fma/fms/fnma, xma.l/h/hu) and fmerge. Any FR, so writes to f0/f1
 * and disabled FP banks fault too. */
static uint64_t gen_f(void) {
    unsigned qp = rqp();
    unsigned f1 = rn(128), f2 = rn(128), f3 = rn(128), f4 = rn(128);
    switch (rn(4)) {
    case 0: case 1: {                           /* fma/fms/fnma (.s/.d), sf */
        static const unsigned maj[] = { 8, 9, 0xA, 0xB, 0xC, 0xD };
        return F(maj[rn(6)],37,4) | F(rn(2),36,1) | F(rn(4),34,2) |
               F(f4,27,7) | F(f3,20,7) | F(f2,13,7) | F(f1,6,7) | F(qp,0,6);
    }
    case 2: {                                   /* xma.l / xma.h / xma.hu */
        static const unsigned x2[] = { 0, 3, 2 };
        return F(0xE,37,4) | F(1,36,1) | F(x2[rn(3)],34,2) |
               F(f4,27,7) | F(f3,20,7) | F(f2,13,7) | F(f1,6,7) | F(qp,0,6);
    }
    default:                                    /* fmerge.s / .ns / .se */
        return F(0,37,4) | F(0x10 + rn(3),27,6) | F(f3,20,7) | F(f2,13,7) |
               F(f1,6,7) | F(qp,0,6);
    }
}

static uint64_t gen_b(unsigned at, unsigned n_bundles) {
    unsigned qp = rn(16) ? 1 + rn(63) : 0;    /* rarely unconditional */
    unsigned target = at + 1 + rn(n_bundles + 1 - at); /* forward, or past
                                                         * the loop branch */
    int64_t disp = (int64_t)target - (int64_t)at;     /* in bundles */
    switch (rn(4)) {
    case 0:  return NOP_B;
    case 1:                                            /* br.cloop */
        return F(4,37,4) | F((uint64_t)disp >> 20,36,1) | F(disp,13,20) |
               F(5,6,3);
    default:                                           /* br.cond */
        return F(4,37,4) | F((uint64_t)disp >> 20,36,1) | F(disp,13,20) |
               F(qp,0,6);
    }
}

static void gen_program(uint8_t *ram) {
    static const uint8_t tmpls[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
                                     0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D,
                                     0x0E, 0x0F, 0x10, 0x11, 0x18, 0x19 };
    for (unsigned i = 0; i < N_BUNDLES; i++) {
        uint8_t *at = ram + CODE_BASE + 16 * i;
        unsigned t = tmpls[rn(sizeof tmpls)];
        uint64_t s[3];
        if (t == 0x04 || t == 0x05) {                  /* MLX movl */
            uint64_t imm = rnd();
            s[0] = rn(2) ? gen_m() : NOP_MI;
            s[1] = (imm >> 22) & ((UINT64_C(1) << 41) - 1);
            s[2] = F(6,37,4) | F(imm >> 63,36,1) | F(imm >> 7,27,9) |
                   F(imm >> 16,22,5) | F(imm >> 21,21,1) | F(imm,13,7) |
                   F(rdst(),6,7) | F(rqp(),0,6);
        } else {
            static const char *units[] = { [0x00] = "MII", [0x01] = "MII",
                [0x02] = "MII", [0x03] = "MII", [0x08] = "MMI",
                [0x09] = "MMI", [0x0A] = "MMI", [0x0B] = "MMI",
                [0x0C] = "MFI", [0x0D] = "MFI", [0x0E] = "MMF", [0x0F] = "MMF",
                [0x10] = "MIB", [0x11] = "MIB", [0x18] = "MMB",
                [0x19] = "MMB" };
            for (unsigned k = 0; k < 3; k++) {
                char u = units[t][k];
                s[k] = rn(6) == 0 ? (u == 'B' ? NOP_B : NOP_MI)
                     : u == 'M' ? gen_m() : u == 'I' ? gen_i()
                     : u == 'F' ? gen_f()
                     : gen_b(i, N_BUNDLES);
            }
        }
        put_bundle(at, t, s[0], s[1], s[2]);
    }
    /* loop back to the start ar.lc more times: re-entered blocks */
    int64_t back = -(int64_t)N_BUNDLES;
    /* br.cloop, or br.ctop (btype 7), which also rotates the registers and
     * predicates each iteration, as software-pipelined loops do */
    put_bundle(ram + CODE_BASE + 16 * N_BUNDLES, 0x11, NOP_MI, NOP_MI,
               F(4,37,4) | F((uint64_t)back >> 20,36,1) | F(back,13,20) |
               F(rn(2) ? 7 : 5,6,3));
}

/* ── state ────────────────────────────────────────────────────────────── */

static void init_state(Merced *m, uint64_t seed) {
    rng_state = seed * UINT64_C(0x9E3779B97F4A7C15) + 1;
    for (unsigned r = 1; r < 32; r++) {
        m->gr_static[r] = rnd();
        m->nat_static[r] = rn(30) == 0;
    }
    for (unsigned r = 0; r < 16; r++) {
        m->gr_bank0[r] = rnd();
        m->nat_bank0[r] = rn(30) == 0;
    }
    for (unsigned r = 0; r < MERCED_RSE_CAPACITY; r++) {
        m->gr_stack[r] = rnd();
        m->nat_stack[r] = rn(30) == 0;
    }
    /* memory base pointers (r2, r3 in both banks): valid, no NaT */
    m->gr_static[2] = DATA_BASE + DATA_SIZE / 4 + rn(DATA_SIZE / 2);
    m->gr_static[3] = DATA_BASE + DATA_SIZE / 4 + rn(DATA_SIZE / 2);
    if (seed & 1) {                   /* exercise the inline memory path */
        m->gr_static[2] &= ~UINT64_C(7);
        m->gr_static[3] &= ~UINT64_C(7);
    }
    m->nat_static[2] = m->nat_static[3] = 0;
    m->pr = rnd() | 1;
    unsigned sor = rn(13);                             /* sor*8 <= 96 */
    uint64_t rrb_gr = sor ? rn(sor * 8) : 0;
    uint64_t rrb_pr = rn(48);
    if (rn(8) == 0) {               /* bases rotation never produces */
        rrb_gr = rn(128);
        rrb_pr = rn(64);
    }
    /* a frame smaller than 96 sometimes, so stacked writes can be out of
     * frame (Illegal Operation) */
    unsigned sof = rn(4) ? 96 : sor * 8 + rn(96 - sor * 8 + 1);
    uint64_t rrb_fr = rn(8) ? rn(96) : rn(128);
    m->cfm = sof | ((uint64_t)sor << 14) | (rrb_gr << 18) | (rrb_fr << 25) |
             (rrb_pr << 32);
    for (unsigned f = 2; f < 128; f++) {        /* some FP state */
        m->fr[f].sig = rnd();
        m->fr[f].exp = (uint32_t)(rnd() & 0x1FFFF);
        m->fr[f].sign = (uint8_t)rn(2);
        m->fr[f].nat = rn(20) == 0;
    }
    m->bof = rn(MERCED_RSE_CAPACITY);
    m->bof_total = 100000 + rn(100000);
    m->rse_flushed_regs = (int64_t)(m->bof_total + rn(200));
    /* physical mode, interruption collection on, interrupts off, bank? */
    m->psr = (UINT64_C(1) << 13) | (rn(2) ? UINT64_C(1) << 44 : 0);
    if (rn(4) == 0) m->psr |= UINT64_C(1) << 18;      /* dfl */
    if (rn(4) == 0) m->psr |= UINT64_C(1) << 19;      /* dfh */
    if (rn(8) == 0) m->psr |= UINT64_C(1) << 43;      /* ed: speculative loads defer */
    if (be_mode) m->psr |= UINT64_C(1) << 1;           /* be */
    m->ar[32] = rnd();                                 /* ar.ccv */
    m->ar[36] = rnd();                                 /* ar.unat */
    m->ar[40] = rnd();                                 /* ar.fpsr */
    m->ar[64] = rnd();                                 /* ar.pfs */
    m->ar[65] = rn(4);                                 /* ar.lc */
    m->ar[66] = rn(4);                                 /* ar.ec */
    m->ar[44] = rnd() >> 8;                            /* ar.itc */
    m->cr[1] = rn(2) ? m->ar[44] + 20 + rn(300) : 0;   /* cr.itm */
    m->cr[2] = 0;                                      /* cr.iva */
    m->cr[0] = rnd() & ~UINT64_C(0x3F);                /* dcr etc.: read back */
    m->cr[8] = rnd();
    m->cr[64] = rnd() & UINT64_C(0xFFFF0000);          /* lid */
    if (rn(16) == 0) m->psr |= UINT64_C(3) << 32;      /* cpl 3: privileged faults */
    /* Debug breakpoints: PSR.db with every pair disarmed (as Windows runs)
     * must not change anything; armed pairs must fault identically. */
    if (rn(4) == 0) {
        m->psr |= UINT64_C(1) << 24;                   /* db */
        switch (rn(4)) {
        case 0:                                        /* DBR on a data word */
            m->dbr[0] = DATA_BASE + 8 * rn(DATA_SIZE / 8);
            m->dbr[1] = (UINT64_C(1) << 63 | UINT64_C(1) << 62) * rn(2) +
                        (rn(2) ? UINT64_C(1) << 63 : UINT64_C(1) << 62) +
                        (UINT64_C(0xF) << 56) + UINT64_C(0x00FFFFFFFFFFFFF8);
            break;
        case 1:                                        /* IBR on a bundle */
            m->ibr[0] = CODE_BASE + 16 * rn(8);
            m->ibr[1] = (UINT64_C(1) << 63) | (UINT64_C(0xF) << 56) |
                        UINT64_C(0x00FFFFFFFFFFFFF0);
            break;
        default:                                       /* disarmed */
            m->dbr[0] = DATA_BASE;
            m->dbr[1] = UINT64_C(0xF) << 56;
            break;
        }
    }
    if (chain_mode) {
        m->ar[65] = 500 + rn(3000);                    /* thousands of iterations */
        m->cr[1] = rn(2) ? m->ar[44] + rn(5000) : 0;   /* a deadline mid-run */
    }
    if (call_mode) {
        m->ar[65] = 50 + rn(400);
        m->cr[1] = rn(2) ? m->ar[44] + rn(5000) : 0;
        /* a backing store in RAM, the clean partition sometimes holding
         * the frames returned into (mandatory fills) */
        m->rse_anchor_addr = 0xC0000 + 8 * rn(64);
        m->rse_anchor_regs = (int64_t)m->bof_total - rn(300);
        m->rse_flushed_regs = (int64_t)m->bof_total - (rn(2) ? 0 : rn(200));
    }
    m->ip = CODE_BASE;
    m->group_start = 1;
}

/* Block chaining (mj_gen_chain()): a loop through several blocks, entered
 * thousands of times, so blocks continue straight into each other through
 * taken branches, not-taken fall-through and the 8-bundle block limit,
 * under random budgets and timer deadlines. */

static uint64_t a4_adds(unsigned r1, int imm, unsigned r3) {
    unsigned u = (unsigned)imm & 0x3FFF;
    return F(8,37,4) | F(u >> 13,36,1) | F(2,34,2) | F(u >> 7,27,6) |
           F(r3,20,7) | F(u,13,7) | F(r1,6,7);
}

static void gen_chain_program(uint8_t *ram) {
    uint8_t *c = ram + CODE_BASE;
    const uint64_t xor12 = F(8,37,4) | F(0xB,29,4) | F(3,27,2) | F(12,20,7) |
                           F(1,13,7) | F(12,6,7);          /* xor r12 = 1, r12 */
    const uint64_t cmpeq = F(0xE,37,4) | F(2,34,2) | F(7,27,6) | F(12,20,7) |
                           F(6,6,6);                       /* cmp.eq p6,p7 = 0, r12 */
    put_bundle(c + 0x00, 0x00, a4_adds(8, 1, 8), xor12, cmpeq);
    /* (p6) br.cond +2 bundles: taken every other iteration */
    put_bundle(c + 0x10, 0x10, a4_adds(9, 7, 9), NOP_MI,
               F(4,37,4) | F(2,13,20) | F(6,0,6));
    put_bundle(c + 0x20, 0x00, a4_adds(10, -1, 10), a4_adds(11, 3, 11), NOP_MI);
    for (unsigned k = 3; k < 11; k++)                      /* a full 8-bundle block */
        put_bundle(c + 16 * k, 0x00, a4_adds(11, (int)k, 11),
                   a4_adds(13, (int)k, 13), a4_adds(14, 1, 14));
    int64_t back = -11;                                    /* br.cloop to bundle 0 */
    put_bundle(c + 16 * 11, 0x10, a4_adds(9, 1, 9), NOP_MI,
               F(4,37,4) | F((uint64_t)back >> 20,36,1) | F(back,13,20) | F(5,6,3));
}

/* Calls and returns (mj_gen_brcall(), mj_icall_fast(), mj_ret_fast(),
 * mj_gen_alloc()): a loop calling a recursive function by br.call target25
 * and br.call b6.  The function allocates a random frame - large ones force
 * mandatory spills on the way down and fills on the way back - saves b0 and
 * ar.pfs in locals, recurses four deep and returns. */
static void gen_call_program(uint8_t *ram) {
    uint8_t *c = ram + CODE_BASE;
    const uint64_t func = CODE_BASE + 16 * 16;
    unsigned sol = 3 + rn(20), sof = sol + 1 + rn(96 - sol), sor = rn(sof / 8 + 1);
    uint64_t imm = func;
    /* main */
    put_bundle(c + 0x00, 0x01, a4_adds(10, 0, 0), NOP_MI, NOP_MI);
    put_bundle(c + 0x10, 0x05, NOP_MI, (imm >> 22) & ((UINT64_C(1) << 41) - 1),
               F(6,37,4) | F(imm >> 63,36,1) | F(imm >> 7,27,9) |
               F(imm >> 16,22,5) | F(imm >> 21,21,1) | F(imm,13,7) | F(20,6,7));
    put_bundle(c + 0x20, 0x01, NOP_MI, F(7,33,3) | F(20,13,7) | F(6,6,3), NOP_MI);
    put_bundle(c + 0x30, 0x11, a4_adds(8, 1, 8), NOP_MI,
               F(5,37,4) | F(16 - 3,13,20));                /* br.call b0 = func */
    put_bundle(c + 0x40, 0x01, a4_adds(10, 0, 0), NOP_MI, NOP_MI);
    put_bundle(c + 0x50, 0x11, NOP_MI, NOP_MI, F(1,37,4) | F(6,13,3)); /* br.call b0 = b6 */
    int64_t back = -6;
    put_bundle(c + 0x60, 0x11, a4_adds(9, 1, 9), NOP_MI,
               F(4,37,4) | F((uint64_t)back >> 20,36,1) | F(back,13,20) | F(5,6,3));
    /* func: alloc r34 = ar.pfs, sof, sol, sor; mov r33 = b0 */
    uint8_t *f = c + 16 * 16;
    put_bundle(f + 0x00, 0x01, F(1,37,4) | F(6,33,3) | F(sor,27,4) | F(sol,20,7) |
               F(sof,13,7) | F(34,6,7), F(0x31,27,6) | F(0,13,3) | F(33,6,7), NOP_MI);
    /* cmp.lt p7,p6 = 3, r10; adds r10 = 1, r10 */
    put_bundle(f + 0x10, 0x01, F(0xC,37,4) | F(2,34,2) | F(6,27,6) | F(10,20,7) |
               F(3,13,7) | F(7,6,6), a4_adds(10, 1, 10), NOP_MI);
    /* adds r35 = 1, r32; (p6) br.call b0 = func */
    put_bundle(f + 0x20, 0x11, a4_adds(35, 1, 32), NOP_MI,
               F(5,37,4) | F((uint64_t)-2 >> 20,36,1) | F(-2,13,20) | F(6,0,6));
    /* adds r10 = -1, r10; mov ar.pfs = r34; mov b0 = r33 */
    put_bundle(f + 0x30, 0x01, a4_adds(10, -1, 10),
               F(0x2A,27,6) | F(64,20,7) | F(34,13,7), F(7,33,3) | F(33,13,7) | F(0,6,3));
    put_bundle(f + 0x40, 0x11, NOP_MI, NOP_MI, F(0x21,27,6) | F(0,13,3) | F(4,6,3)); /* br.ret */
}

static uint8_t *fresh_ram(uint64_t seed) {
    uint8_t *ram = malloc(RAM_SIZE);
    for (unsigned a = 0; a < RAM_SIZE; a += 16)
        put_deadloop(ram + a);
    rng_state = seed * UINT64_C(0xD1B54A32D192ED03) + 7;
    for (unsigned a = 0; a < DATA_SIZE; a += 8) {
        uint64_t v = rnd();
        memcpy(ram + DATA_BASE + a, &v, 8);
    }
    if (chain_mode) gen_chain_program(ram);
    else if (call_mode) gen_call_program(ram);
    else gen_program(ram);
    return ram;
}

/* Everything architectural, with host-only caches cleared. */
static void normalize(Merced *m) {
    memset(&m->bus, 0, sizeof(m->bus));
    m->translation_cache = NULL;
    m->bundle_cache_valid = m->bundle_cache_translation_valid = false;
    m->bundle_cache_va = m->bundle_cache_pa = 0;
    m->bundle_cache_lo = m->bundle_cache_hi = 0;
    m->bundle_cache_tmpl = 0;
    memset(m->bundle_cache_slots, 0, sizeof(m->bundle_cache_slots));
    m->itr_hint = m->dtr_hint = m->itc_hint = m->dtc_hint = 0;
    m->alat_lines = 0;          /* a derived filter: either engine may tighten it */
    memset(&m->itc_ix, 0, sizeof(m->itc_ix));   /* derived lookup index */
    memset(&m->dtc_ix, 0, sizeof(m->dtc_ix));
    /* An FP register's tail padding isn't state: a register built in a
     * local and returned or copied by value (the FMA fast path) carries
     * whatever the host compiler left there - garbage with mingw on
     * Windows - so clear it before the byte comparison. */
    const size_t used = offsetof(MercedFpReg, nat) + sizeof(m->fr[0].nat);
    for (size_t i = 0; i < sizeof m->fr / sizeof m->fr[0]; i++)
        memset((uint8_t *)&m->fr[i] + used, 0, sizeof(MercedFpReg) - used);
}

static int compare_run_boundaries(Mem mem[2], Merced *cpu[2], unsigned budget) {
    Merced *state[2] = {malloc(sizeof(Merced)), malloc(sizeof(Merced))};
    int bad = 0;
    for (unsigned round = 0; round < 32; round++) {
        unsigned ran[2] = {0, 0};
        MercedStatus status[2] = {MERCED_OK, MERCED_OK};
        while (ran[0] < budget && status[0] == MERCED_OK) {
            status[0] = merced_step(cpu[0]);
            ran[0]++;
        }
        status[1] = merced_run_fast(cpu[1], budget, &ran[1], 0, 0);
        for (int e = 0; e < 2; e++) {
            memcpy(state[e], cpu[e], sizeof(Merced));
            normalize(state[e]);
        }
        if (status[0] != status[1] || ran[0] != ran[1] ||
            memcmp(state[0], state[1], sizeof(Merced)) ||
            memcmp(mem[0].ram, mem[1].ram, RAM_SIZE)) {
            fprintf(stderr, "run boundary: budget=%u round=%u differs\n", budget, round);
            bad = 1;
            break;
        }
        if (status[0] != MERCED_OK) break;
    }
    free(state[0]);
    free(state[1]);
    return bad;
}

/* Facts must survive only dominating checks/writes: cover skipped clears,
 * NaT-producing overwrites, helper returns, ALAT hits, frame shrinkage and
 * larger later destinations, including banked/rotating registers. The
 * forwarding cases also cover T0 clobbers before/after a guest GR read. */
static int block_fact_cases(void) {
    static const unsigned budgets[] = {1, 7, 24, 64};
    static const unsigned frames[] = {8, 9, 20};
    unsigned cases = 0;
    for (unsigned form = 0; form < 30; form++)
    for (unsigned pred = 0; pred < 2; pred++)
    for (unsigned bank = 0; bank < 2; bank++)
    for (unsigned rotate = 0; rotate < 2; rotate++)
    for (unsigned frame = 0; frame < sizeof(frames) / sizeof(frames[0]); frame++)
    for (unsigned k = 0; k < sizeof(budgets) / sizeof(budgets[0]); k++) {
        Mem mem[2];
        Merced *cpu[2];
        for (int e = 0; e < 2; e++) {
            mem[e].ram = calloc(1, RAM_SIZE);
            for (unsigned a = 0; a < RAM_SIZE; a += 16)
                put_deadloop(mem[e].ram + a);
            MercedBus bus = { .ud = &mem[e], .ram_size = RAM_SIZE,
                              .read = mem_read, .write = mem_write };
            Merced *m = cpu[e] = merced_create(&bus);
            if (e) {
                merced_set_accel(m, MERCED_ACCEL_JIT);
                merced_set_direct_ram(m, mem_page);
            }
            m->ip = CODE_BASE;
            m->psr = (UINT64_C(1) << 13) | ((uint64_t)bank << 44);
            m->pr = pred ? 3 : 1;
            m->cfm = frames[frame];
            if (rotate) m->cfm |= F(1,14,4) | F(7,18,7) | F(43,32,6);
            m->bof = MERCED_RSE_CAPACITY - 4;
            m->bof_total = 100000;
            m->rse_flushed_regs = m->bof_total + 96;
            memset(m->nat_static, 1, sizeof(m->nat_static));
            memset(m->nat_bank0, 1, sizeof(m->nat_bank0));
            memset(m->nat_stack, 1, sizeof(m->nat_stack));
            m->nat_static[0] = m->nat_static[2] = m->nat_static[6] = 0;
            if (form == 5) m->nat_static[6] = 1; /* deferred ld.s sets NaT */
            m->gr_static[2] = DATA_BASE;
            m->gr_static[5] = form == 25 ? DATA_BASE : 0x1234; /* NaT source */
            m->gr_static[6] = DATA_BASE + 1;
            m->ar[36] = UINT64_MAX;               /* ld8.fill restores NaT */
            m->ar[44] = 100;
            m->cr[1] = k == 1 ? 113 : 0;
            m->cr[2] = 0x40000;
            m->group_start = 1;
            uint8_t *c = mem[e].ram + CODE_BASE;
            uint64_t ld = F(4,37,4) | F(3,30,6) | F(2,20,7);
            put_bundle(c, 0x01, ld | F(11,6,7), a4_adds(19, 1, 0), NOP_MI);
            if (form == 7)
                put_bundle(c, 0x01, ld | F(8,30,6) | F(40,6,7),
                           a4_adds(19, 1, 0), NOP_MI);
            put_bundle(c + 0x10, 0x01, a4_adds(40, 1, form == 7 ? 5 : 19) |
                       (form == 1 ? 1 : 0), NOP_MI, NOP_MI);
            uint64_t change = a4_adds(40, 2, 40);
            if (form == 2) change = a4_adds(40, 0, 5) | 1;
            if (form == 3) change = F(4,37,4) | F(0x1B,30,6) |
                                    F(2,20,7) | F(40,6,7);
            if (form == 4) change = F(1,37,4) | F(6,33,3) |
                                    F(4,13,7) | F(8,6,7); /* alloc: shrink */
            if (form == 5) change = F(4,37,4) | F(7,30,6) |
                                    F(6,20,7) | F(40,6,7);
            if (form == 6) change = ld | F(40,6,7);
            if (form == 7) change = F(4,37,4) | F(0x27,30,6) |
                                    F(2,20,7) | F(40,6,7); /* ld8.c.nc */
            put_bundle(c + 0x20, 0x01, change, NOP_MI, NOP_MI);
            put_bundle(c + 0x30, 0x01, a4_adds(38, 1, 40), NOP_MI, NOP_MI);
            put_bundle(c + 0x40, 0x01, a4_adds(19, 2, 38), NOP_MI, NOP_MI);
            /* This requires a larger frame than the earlier dominating check. */
            put_bundle(c + 0x50, 0x01, a4_adds(51, 3, 19), NOP_MI, NOP_MI);
            if (form == 8) {
                /* A pre-existing ALAT hit skips a write into a clean frame.
                 * It proves neither a clear NaT bit nor a dirty boundary. */
                m->alat[0].valid = true;
                m->alat[0].reg = 36;
                m->alat[0].phys_addr = DATA_BASE;
                m->alat[0].size = 8;
                m->alat_valid_mask = 1;
                merced_alat_changed(m);
                put_bundle(c + 0x10, 0x01, F(4,37,4) | F(0x27,30,6) |
                           F(2,20,7) | F(36,6,7), NOP_MI, NOP_MI);
                put_bundle(c + 0x20, 0x01, a4_adds(40, 1, 0), NOP_MI, NOP_MI);
                put_bundle(c + 0x30, 0x01, a4_adds(38, 1, 36), NOP_MI, NOP_MI);
            }
            if (form >= 9) {
                unsigned source = form == 10 || form == 17 || form == 18 ||
                                  form == 19 ? 5 : 19;
                put_bundle(c + 0x10, 0x01, a4_adds(40, 1, source), NOP_MI, NOP_MI);
                if (form == 22 || form == 23) {
                    /* Only the second source has NaT, so the result's NaT
                     * remains in T3 instead of the usual T1. */
                    uint64_t add = F(8,37,4) | F(19,20,7) | F(5,13,7) | F(40,6,7);
                    put_bundle(c + 0x10, 0x01, add, NOP_MI, NOP_MI);
                }
                if (form >= 24)
                    put_bundle(c + 0x10, 0x01,
                               a4_adds(40, form == 27 ? 1 : 0, form == 25 ? 5 : 2),
                               NOP_MI, NOP_MI);
                uint64_t op = a4_adds(38, 7, 40);
                bool i_unit = false, use_result = true;
                switch (form) {
                case 9:  /* cached value is the second T0/T2 operand */
                case 10: /* both operands alias, with a nonzero NaT */
                    op = F(8,37,4) | F(form == 9 ? 19 : 40,20,7) |
                         F(40,13,7) | F(38,6,7);
                    break;
                case 11: /* a skipped producer must not publish its result */
                    op |= 1;
                    break;
                case 12: /* compare overwrites T0 but writes no GR */
                    op = F(0xE,37,4) | F(9,27,6) | F(5,20,7) |
                         F(19,13,7) | F(8,6,6);
                    use_result = false;
                    break;
                case 13: /* dep imm overwrites T0 before reading its background */
                    op = F(5,37,4) | F(3,34,2) | F(1,33,1) | F(1,36,1) |
                         F(7,27,6) | F(40,20,7) | F(63,14,6) | F(38,6,7);
                    i_unit = true;
                    break;
                case 14: /* a full helper returns a status in T0 */
                    op = F(0x32,27,6) | F(44,20,7) | F(11,6,7); /* ar.itc */
                    i_unit = true;
                    use_result = false;
                    break;
                case 15: /* inline RAM accesses reuse the integer temporaries */
                    op = ld | F(11,6,7);
                    use_result = false;
                    break;
                case 16: /* a different result replaces the previously cached GR */
                    op = F(0x30,27,6) | F(11,6,7); /* mov r11 = ip */
                    i_unit = true;
                    use_result = false;
                    break;
                case 17: /* dep modifies its first input before reading the second */
                    op = F(4,37,4) | F(7,27,4) | F(3,31,2) | F(1,33,1) |
                         F(3,34,2) | F(1,36,1) | F(19,13,7) |
                         F(40,20,7) | F(38,6,7);
                    i_unit = true;
                    break;
                case 18: /* extract forwards both a value and its nonzero NaT */
                    op = F(5,37,4) | F(1,34,2) | F(7,27,6) |
                         F(40,20,7) | F(4,14,6) | F(38,6,7);
                    i_unit = true;
                    break;
                case 19: /* shrp's second operand is the cached result */
                    op = F(5,37,4) | F(3,34,2) | F(8,27,6) |
                         F(19,20,7) | F(40,13,7) | F(38,6,7);
                    i_unit = true;
                    break;
                case 20: /* a discarded r0 result cannot keep the old T0 mapping */
                    op = a4_adds(0, 2, 40);
                    use_result = false;
                    break;
                case 21: /* mov b0 = r5 loads T0 without producing a GR result */
                    op = F(7,33,3) | F(5,13,7);
                    i_unit = true;
                    use_result = false;
                    break;
                case 22: /* cached T3 NaT must move to the first source's T1 */
                    break;
                case 23: /* cached T3 NaT must survive the first source load */
                    op = F(8,37,4) | F(5,20,7) | F(40,13,7) | F(38,6,7);
                    break;
                case 24: /* a RAM hit consumes the computed address */
                case 25: /* ld.s's PSR test must not corrupt the forwarded NaT */
                case 27: /* a misaligned address takes the slow fault path */
                case 28: /* a skipped memory operation leaves no cached value */
                    op = F(4,37,4) | F(form == 25 ? 7 : 3,30,6) |
                         F(40,20,7) | F(11,6,7) | (form == 28 ? 1 : 0);
                    use_result = false;
                    break;
                case 26: /* store with post-increment replaces the base */
                    op = F(5,37,4) | F(0x33,30,6) | F(40,20,7) |
                         F(19,13,7) | F(8,6,7);
                    use_result = false;
                    break;
                case 29: /* load into its own base, then post-increment it */
                    op = F(5,37,4) | F(3,30,6) | F(40,20,7) |
                         F(8,13,7) | F(40,6,7);
                    use_result = false;
                    break;
                }
                put_bundle(c + 0x20, 0x01, i_unit ? NOP_MI : op,
                           i_unit ? op : NOP_MI, NOP_MI);
                put_bundle(c + 0x30, 0x01, a4_adds(40, 1, use_result ? 38 : 40),
                           NOP_MI, NOP_MI);
                put_bundle(c + 0x40, 0x01, a4_adds(19, 2, 40), NOP_MI, NOP_MI);
            }
        }
        int bad = compare_run_boundaries(mem, cpu, budgets[k]);
        for (int e = 0; e < 2; e++) {
            merced_destroy(cpu[e]);
            free(mem[e].ram);
        }
        if (bad) {
            fprintf(stderr, "block facts: form=%u pred=%u bank=%u rotate=%u frame=%u\n",
                    form, pred, bank, rotate, frame);
            return 1;
        }
        cases++;
    }
    printf("merced_jit: %u block-fact cases identical at every run boundary\n", cases);
    return 0;
}

/* Compare at every run boundary, including a timer deadline or fault after
 * several successful RAM accesses.  The JIT may defer their IP and counters
 * internally, but a helper, interruption or return must see exact state. */
static int memory_sync_cases(void) {
    unsigned cases = 0;
    for (unsigned mode = 0; mode < 7; mode++)
    for (unsigned budget = 1; budget <= 40; budget++)
    for (unsigned deadline = 0; deadline <= 30; deadline += 5) {
        Mem mem[2];
        Merced *cpu[2];
        for (int e = 0; e < 2; e++) {
            mem[e].ram = calloc(1, RAM_SIZE);
            for (unsigned a = 0; a < RAM_SIZE; a += 16)
                put_deadloop(mem[e].ram + a);
            MercedBus bus = { .ud = &mem[e], .ram_size = RAM_SIZE,
                              .read = mem_read, .write = mem_write };
            cpu[e] = merced_create(&bus);
            if (e) {
                merced_set_accel(cpu[e], MERCED_ACCEL_JIT);
                merced_set_direct_ram(cpu[e], mem_page);
            }
            Merced *m = cpu[e];
            m->ip = CODE_BASE;
            m->psr = (UINT64_C(1) << 13) | (UINT64_C(1) << 14); /* ic, i */
            m->gr_static[2] = DATA_BASE;
            m->gr_static[4] = mode == 4 ? CODE_BASE + 0x70 : DATA_BASE + 8;
            m->gr_static[5] = DATA_BASE;
            m->nat_static[5] = 1;              /* false-predicated load */
            m->gr_static[6] = DATA_BASE + (mode == 1 ? 0x1000 : mode == 2 ? 1 : 0);
            m->nat_static[6] = mode == 3;
            m->gr_static[7] = mode == 4 ? CODE_BASE + 0xF00 : DATA_BASE + 8;
            m->cfm = mode == 5 ? 4 : 96;
            m->ar[44] = 100;
            m->cr[1] = deadline ? 100 + deadline : 0;
            m->cr[2] = 0x40000;                /* IVA, handlers are dead loops */
            m->cr[72] = 0x40;                  /* ITV, unmasked */
            merced_set_cycles_per_slot(m, budget & 1 ? 1 : 3);
            uint8_t *c = mem[e].ram + CODE_BASE;
            uint64_t ld = F(4,37,4) | F(3,30,6) | F(2,20,7) | F(10,6,7);
            uint64_t st = F(4,37,4) | F(0x33,30,6); /* st8, source r0 */
            put_bundle(c + 0x00, 0x09, st | F(7,20,7), ld, a4_adds(9, 1, 9));
            put_bundle(c + 0x10, 0x09, ld, ld, a4_adds(9, 1, 9));
            /* mov r11 = ar.itc must observe both preceding loads. */
            put_bundle(c + 0x20, 0x09, st | F(2,20,7), ld,
                       F(0x32,27,6) | F(44,20,7) | F(11,6,7));
            put_bundle(c + 0x30, 0x09,
                       F(4,37,4) | F(3,30,6) | F(5,20,7) | F(10,6,7) | 1,
                       F(4,37,4) | F(0xB,30,6) | F(2,20,7) | F(12,6,7), NOP_MI);
            put_bundle(c + 0x40, 0x09, st | F(2,20,7),
                       F(4,37,4) | F(0x23,30,6) | F(2,20,7) | F(12,6,7), NOP_MI);
            put_bundle(c + 0x50, 0x09, ld,
                       F(4,37,4) | F(3,30,6) | F(6,20,7) |
                       F(mode == 5 ? 40 : 10,6,7), a4_adds(9, 1, 9));
            /* The code-page store is already in the host TLB: it changes
             * the following bundle and must exit with all slots charged. */
            put_bundle(c + 0x60, 0x09, ld, st | F(4,20,7), a4_adds(9, 1, 9));
            if (mode == 6) {
                /* Compile B before C's back edge, then overwrite B on
                 * each pass.  Chaining must stop using B when its code
                 * changes and find the replacement block. */
                uint8_t replacement[16];
                put_bundle(replacement, 0x11, a4_adds(9, 3, 9), NOP_MI,
                           F(4,37,4) | F(2,13,20));
                memcpy(&m->gr_static[8], replacement, 8);
                m->gr_static[2] = CODE_BASE + 0x10;
                m->ar[65] = 3;
                put_bundle(c, 0x11, NOP_MI, NOP_MI, F(4,37,4) | F(1,13,20));
                put_bundle(c + 0x10, 0x11, a4_adds(9, 1, 9), NOP_MI,
                           F(4,37,4) | F(2,13,20));
                put_bundle(c + 0x30, 0x11, st | F(2,20,7) | F(8,13,7), NOP_MI,
                           F(4,37,4) | F(1,36,1) | F(-2,13,20) | F(5,6,3));
                put_deadloop(c + 0x40);
            }
        }
        int bad = compare_run_boundaries(mem, cpu, budget);
        for (int e = 0; e < 2; e++) {
            merced_destroy(cpu[e]);
            free(mem[e].ram);
        }
        if (bad) {
            fprintf(stderr, "memory sync: mode=%u deadline=%u\n", mode, deadline);
            return 1;
        }
        cases++;
    }
    printf("merced_jit: %u memory sync cases identical at every run boundary\n", cases);
    return 0;
}

/* System-instruction fast paths must preserve privilege faults, predicate
 * suppression, group-boundary IRQ delivery and nonempty TLB purges. */
static int system_sync_cases(void) {
    static const unsigned budgets[] = {1, 2, 3, 7, 24, 64};
    unsigned cases = 0;
    for (unsigned form = 0; form < 3; form++)
    for (unsigned cpl = 0; cpl < 4; cpl++)
    for (unsigned pending = 0; pending < 9; pending++)
    for (unsigned pred = 0; pred < 2; pred++)
    for (unsigned k = 0; k < sizeof(budgets) / sizeof(budgets[0]); k++) {
        Mem mem[2];
        Merced *cpu[2];
        for (int e = 0; e < 2; e++) {
            mem[e].ram = calloc(1, RAM_SIZE);
            for (unsigned a = 0; a < RAM_SIZE; a += 16)
                put_deadloop(mem[e].ram + a);
            MercedBus bus = { .ud = &mem[e], .ram_size = RAM_SIZE,
                              .read = mem_read, .write = mem_write };
            cpu[e] = merced_create(&bus);
            if (e) {
                merced_set_accel(cpu[e], MERCED_ACCEL_JIT);
                merced_set_direct_ram(cpu[e], mem_page);
            }
            Merced *m = cpu[e];
            m->ip = CODE_BASE;
            m->psr = (UINT64_C(1) << 13) | ((uint64_t)cpl << 32);
            if (form == 1) m->psr |= UINT64_C(1) << 14;
            m->pr = pred ? 3 : 1;
            m->psr_ic_inflight = 1;
            m->ar[44] = 100;
            m->cr[2] = 0x40000;              /* IVA */
            m->cr[72] = 0x40;               /* ITV */
            merced_set_external_itc(m, k & 1);
            if (pending == 6) m->cr[1] = 106; /* deadline inside the code */
            if (pending == 1) m->timer_pending = 1;
            if (pending == 2 || pending == 3) merced_raise_external(m, 0x50);
            if (pending == 3) m->cr[66] = UINT64_C(1) << 16; /* masked */
            if (pending == 7) {
                m->timer_pending = 1;
                m->cr[72] |= UINT64_C(1) << 16;
            }
            if (pending == 8) {
                merced_raise_external(m, 0x50);
                m->psr &= ~(UINT64_C(1) << 13); /* PSR.ic masks delivery */
            }
            if (pending == 4 || pending == 5) {
                MercedTlbEntry *t = pending == 4 ? &m->dtc[0] : &m->itc[0];
                t->valid = t->pending_purge = 1;
                m->tlb_purge_pending = 1;
                merced_tlb_changed(m);
            }
            uint64_t raw = (form == 2 ? F(0x30,27,6)
                                     : F(form == 0 ? 6 : 7,27,4) | F(1 << 14,6,21)) | 1;
            uint8_t *c = mem[e].ram + CODE_BASE;
            put_bundle(c, 0x01, a4_adds(9, 1, 9), a4_adds(9, 1, 9), NOP_MI);
            put_bundle(c + 0x10, 0x01, raw, a4_adds(9, 1, 9), NOP_MI);
            put_bundle(c + 0x20, 0x01, raw,
                       F(0x32,27,6) | F(44,20,7) | F(11,6,7), NOP_MI);
        }
        int bad = compare_run_boundaries(mem, cpu, budgets[k]);
        for (int e = 0; e < 2; e++) {
            merced_destroy(cpu[e]);
            free(mem[e].ram);
        }
        if (bad) {
            fprintf(stderr, "system sync: form=%u cpl=%u pending=%u pred=%u\n",
                    form, cpl, pending, pred);
            return 1;
        }
        cases++;
    }
    printf("merced_jit: %u system sync cases identical at every run boundary\n", cases);
    return 0;
}

/* A successful FMA may defer its counters, but faults, traps, disabled
 * banks, suppressed predicates and ITC reads must still see precise state. */
static int fma_sync_cases(void) {
    static const unsigned majors[] = {8, 9, 0xC};
    static const unsigned budgets[] = {1, 2, 3, 7, 24, 64};
    unsigned cases = 0;
    for (unsigned form = 0; form < 3; form++)
    for (unsigned mode = 0; mode < 6; mode++)
    for (unsigned timer = 0; timer < 2; timer++)
    for (unsigned k = 0; k < 6; k++) {
        Mem mem[2];
        Merced *cpu[2];
        for (unsigned e = 0; e < 2; e++) {
            mem[e].ram = calloc(1, RAM_SIZE);
            for (unsigned a = 0; a < RAM_SIZE; a += 16) put_deadloop(mem[e].ram + a);
            MercedBus bus = { .ud = &mem[e], .ram_size = RAM_SIZE,
                              .read = mem_read, .write = mem_write };
            Merced *m = cpu[e] = merced_create(&bus);
            if (e) {
                merced_set_accel(m, MERCED_ACCEL_JIT);
                merced_set_direct_ram(m, mem_page);
            }
            m->ip = CODE_BASE;
            m->psr = (UINT64_C(1) << 13) | (UINT64_C(1) << 14);
            m->pr = mode == 3 ? 1 : 3;
            m->ar[44] = 100;
            m->cr[1] = timer ? 106 : 0;
            m->cr[2] = 0x40000;
            m->cr[72] = 0x40;
            for (unsigned f = 2; f <= 5; f++)
                m->fr[f] = (MercedFpReg){UINT64_C(1) << 63, 0xFFFF, 0, 0};
            if (mode == 1) m->fr[3].nat = 1;
            if (mode == 2) m->psr |= UINT64_C(1) << 18;
            if (mode == 4) {
                m->fr[4].exp = 0x1FFFF; /* infinity times zero: invalid */
                m->fr[5] = (MercedFpReg){0};
                m->ar[40] &= ~UINT64_C(1);
            }
            if (mode == 5) {
                m->fr[3].sig++;
                m->ar[40] &= ~(UINT64_C(1) << 5); /* unmasked inexact trap */
            }
            uint64_t raw = F(majors[form],37,4) | F(5,27,7) | F(4,20,7) |
                           F(3,13,7) | F(2,6,7) | 1;
            uint8_t *c = mem[e].ram + CODE_BASE;
            put_bundle(c, 0x01, a4_adds(9, 1, 9), NOP_MI, NOP_MI);
            put_bundle(c + 16, 0x0D, a4_adds(9, 1, 9), raw, a4_adds(9, 1, 9));
            put_bundle(c + 32, 0x0D, NOP_MI, raw,
                       F(0x32,27,6) | F(44,20,7) | F(11,6,7));
        }
        int bad = compare_run_boundaries(mem, cpu, budgets[k]);
        for (unsigned e = 0; e < 2; e++) { merced_destroy(cpu[e]); free(mem[e].ram); }
        if (bad) {
            fprintf(stderr, "FMA sync: form=%u mode=%u timer=%u\n", form, mode, timer);
            return 1;
        }
        cases++;
    }
    printf("merced_jit: %u FMA sync cases identical at every run boundary\n", cases);
    return 0;
}

/* Replacing or erasing pending entries must keep the summary count exact.
 * Differential tests alone cannot catch the same bookkeeping bug in both
 * engines, so also count the actual flags after each instruction bundle. */
static int purge_count_cases(void) {
    static const unsigned op[] = {0x2E, 0x2F, 0x0E, 0x0F, 0x34};
    unsigned cases = 0;
    for (unsigned form = 0; form < 5; form++)
    for (unsigned mask = 0; mask < 16; mask++)
    for (unsigned engine = 0; engine < 2; engine++) {
        Mem mem = { .ram = calloc(1, RAM_SIZE) };
        MercedBus bus = { .ud = &mem, .ram_size = RAM_SIZE,
                          .read = mem_read, .write = mem_write };
        Merced *m = merced_create(&bus);
        if (engine) {
            merced_set_accel(m, MERCED_ACCEL_JIT);
            merced_set_direct_ram(m, mem_page);
        }
        MercedTlbEntry *arrays[] = {m->dtc, m->itc, m->dtr, m->itr};
        const unsigned sizes[] = {MERCED_N_TC, MERCED_N_TC,
                                  MERCED_N_DTR, MERCED_N_ITR};
        for (unsigned a = 0; a < 4; a++) {
            arrays[a][0].valid = 1;
            arrays[a][0].pending_purge = (mask >> a) & 1;
            arrays[a][0].va_start = DATA_BASE + a * 0x1000;
            arrays[a][0].va_end = arrays[a][0].va_start + 0xFFF;
            m->tlb_purge_pending += arrays[a][0].pending_purge;
        }
        merced_tlb_changed(m);
        m->ip = CODE_BASE;
        m->cr[20] = DATA_BASE + 0x8000; /* IFA: new, nonoverlapping mapping */
        m->cr[21] = 12 << 2;           /* ITIR */
        m->gr_static[2] = DATA_BASE | 1;
        m->gr_static[3] = 0;           /* TR slot / ptc.e address */
        uint64_t instruction = F(1,37,4) | F(op[form],27,6) |
                               F(2,13,7) | F(3,20,7);
        put_bundle(mem.ram + CODE_BASE, 0x01, instruction, NOP_MI, NOP_MI);
        put_bundle(mem.ram + CODE_BASE + 16, 0x01, F(0x30,27,6), NOP_MI, NOP_MI);
        put_bundle(mem.ram + CODE_BASE + 32, 0x01, F(0x31,27,6), NOP_MI, NOP_MI);
        int bad = 0;
        for (unsigned step = 0; step < 3; step++) {
            unsigned ran = 0;
            MercedStatus status = MERCED_OK;
            if (engine) status = merced_run_fast(m, 3, &ran, 0, 0);
            else while (ran < 3 && status == MERCED_OK) {
                status = merced_step(m);
                ran++;
            }
            unsigned actual = 0;
            for (unsigned a = 0; a < 4; a++)
                for (unsigned i = 0; i < sizes[a]; i++)
                    actual += arrays[a][i].pending_purge != 0;
            bad = status != MERCED_OK || ran != 3 || m->nfaults ||
                  actual != m->tlb_purge_pending || (step == 2 && actual);
            if (step == 0 && form < 4) {
                MercedTlbEntry *inserted = arrays[form];
                bad |= !inserted[0].valid || inserted[0].pending_purge;
            }
            if (bad) {
                fprintf(stderr, "purge count: form=%u mask=%u engine=%u step=%u "
                        "summary=%u actual=%u faults=%" PRIu64 "\n", form, mask,
                        engine, step, m->tlb_purge_pending, actual, m->nfaults);
                break;
            }
        }
        merced_destroy(m);
        free(mem.ram);
        if (bad) return 1;
        cases++;
    }
    printf("merced_jit: %u TLB purge replacement/erase cases preserve pending counts\n", cases);
    return 0;
}

static uint64_t total_slots, total_faulted, total_blocks_end;

static int run_one(uint64_t seed, bool verbose, uint64_t instruction, bool m_unit) {
    Mem mem[2];
    Merced *cpu[2];
    MercedStatus st[2];
    uint64_t slots[2];
    for (int e = 0; e < 2; e++) {
        mem[e].ram = fresh_ram(seed);
        if (instruction) {
            /* One unpredicated static-register operation: every edge case
             * executes, with randomized input values and NaT state. */
            if (prime_raw && m_unit)
                put_bundle(mem[e].ram + CODE_BASE, 0x09, prime_raw, instruction,
                           NOP_MI);
            else
                put_bundle(mem[e].ram + CODE_BASE, 0x01,
                           m_unit ? instruction : NOP_MI,
                           m_unit ? NOP_MI : instruction, NOP_MI);
            put_deadloop(mem[e].ram + CODE_BASE + 16);
        }
        MercedBus bus = { .ud = &mem[e], .ram_size = RAM_SIZE,
                          .read = mem_read, .write = mem_write };
        cpu[e] = merced_create(&bus);
        if (e == 1) {
            if (merced_set_accel(cpu[e], MERCED_ACCEL_JIT) != MERCED_ACCEL_JIT) {
                fprintf(stderr, "merced_jit: JIT unavailable on this host\n");
                exit(77);
            }
            merced_set_direct_ram(cpu[e], mem_page);
        }
        init_state(cpu[e], seed);
        slots[e] = 0;
        do {
            unsigned n = 0;
            unsigned budget = !instruction && seed % 4 == 0
                            ? 1 + (unsigned)(seed % 24)
                            : 64 + (unsigned)(seed % 200);
            if (e == 0) {               /* the reference: merced_step() itself */
                st[e] = MERCED_OK;
                while (n < budget && st[e] == MERCED_OK) {
                    st[e] = merced_step(cpu[e]);
                    n++;
                }
            } else {
                st[e] = merced_run_fast(cpu[e], budget, &n, 0, 0);
            }
            slots[e] += n;
        } while (st[e] == MERCED_OK && slots[e] < 200000);
    }

    int bad = 0;
    if (st[0] != st[1] || slots[0] != slots[1]) {
        fprintf(stderr, "seed %" PRIu64 ": status %d/%d after %" PRIu64
                "/%" PRIu64 " slots\n", seed, st[0], st[1], slots[0], slots[1]);
        bad = 1;
    }
    if (memcmp(mem[0].ram, mem[1].ram, RAM_SIZE)) {
        for (unsigned a = 0; a < RAM_SIZE; a++)
            if (mem[0].ram[a] != mem[1].ram[a]) {
                fprintf(stderr, "seed %" PRIu64 ": memory differs at 0x%x "
                        "(%02x vs %02x)\n", seed, a, mem[0].ram[a],
                        mem[1].ram[a]);
                break;
            }
        bad = 1;
    }
    Merced *a = malloc(sizeof(Merced)), *b = malloc(sizeof(Merced));
    memcpy(a, cpu[0], sizeof(Merced));
    memcpy(b, cpu[1], sizeof(Merced));
    normalize(a);
    normalize(b);
    if (memcmp(a, b, sizeof(Merced))) {
        const uint8_t *pa = (const uint8_t *)a, *pb = (const uint8_t *)b;
        unsigned shown = 0;
        static const struct { const char *name; size_t off, size; } fields[] = {
#define FLD(f) { #f, offsetof(Merced, f), sizeof(((Merced *)0)->f) }
            FLD(ip), FLD(psr), FLD(cfm), FLD(pr), FLD(gr_static),
            FLD(gr_bank0), FLD(nat_static), FLD(nat_bank0), FLD(gr_stack),
            FLD(nat_stack), FLD(bof), FLD(bof_total), FLD(rse_flushed_regs),
            FLD(fr), FLD(br), FLD(ar), FLD(cr), FLD(timer_pending),
            FLD(taken), FLD(group_start), FLD(slot_stop_after), FLD(ninsts),
            FLD(nfaults), FLD(last_successful_bundle), FLD(halt_msg),
            FLD(halt_ip),
#undef FLD
        };
        for (size_t i = 0; i < sizeof(Merced) && shown < 6; i++) {
            if (pa[i] == pb[i]) continue;
            const char *name = "?";
            size_t base = i;
            for (size_t f = 0; f < sizeof fields / sizeof *fields; f++)
                if (i >= fields[f].off && i < fields[f].off + fields[f].size) {
                    name = fields[f].name;
                    base = fields[f].off;
                }
            fprintf(stderr, "seed %" PRIu64 ": state differs: %s +%zu "
                    "(%02x vs %02x)\n", seed, name, i - base, pa[i], pb[i]);
            shown++;
            i |= 7;                           /* one report per qword */
        }
        bad = 1;
    }
    total_slots += slots[0];
    total_faulted += cpu[0]->nfaults != 0;
    total_blocks_end += cpu[0]->ip == CODE_BASE + 16 * (N_BUNDLES + 1);
    if (bad || verbose)
        fprintf(stderr, "seed %" PRIu64 ": %s, %" PRIu64 " slots, ip=%016"
                PRIX64 " ninsts=%" PRIu64 " faults=%" PRIu64 "\n", seed,
                bad ? "MISMATCH" : "ok", slots[0], cpu[0]->ip, cpu[0]->ninsts,
                cpu[0]->nfaults);
    free(a);
    free(b);
    for (int e = 0; e < 2; e++) {
        merced_destroy(cpu[e]);
        free(mem[e].ram);
    }
    return bad;
}

int main(int argc, char **argv) {
    if (block_fact_cases()) return 1;
    if (fma_sync_cases()) return 1;
    if (purge_count_cases()) return 1;
    if (memory_sync_cases()) return 1;
    if (system_sync_cases()) return 1;
    unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 3000;
    uint64_t first = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    unsigned failures = 0;
    for (unsigned i = 0; i < n; i++) {
        failures += (unsigned)run_one(first + i, false, 0, false);
        if (failures >= 10) break;
    }
    if (failures) {
        fprintf(stderr, "merced_jit: %u of %u programs differ\n", failures, n);
        return 1;
    }
    /* stf.spill / ldf.fill in each addressing form, one at a time from
     * random state (FR values and NaTVals, disabled banks, alignment),
     * little- and big-endian */
    for (be_mode = false;; be_mode = true) {
        static const char *names[6] = { "stf.spill", "stf.spill reg-inc",
            "stf.spill imm-inc", "ldf.fill", "ldf.fill reg-inc", "ldf.fill imm-inc" };
        for (unsigned form = 0; form < 6; form++) {
            for (unsigned k = 0; k < 300; k++) {
                bool st = form < 3;
                unsigned fr = 2 + k % 126, x6 = st ? 0x3B : 0x1B, v = form % 3;
                uint64_t raw;
                if (v == 0)
                    raw = F(6,37,4) | F(x6,30,6) | F(2,20,7) |
                          (st ? F(fr,13,7) : F(fr,6,7));
                else if (v == 1)
                    raw = F(6,37,4) | F(1,36,1) | F(x6,30,6) | F(2,20,7) |
                          (st ? F(fr,13,7) | F(9,6,7) : F(9,13,7) | F(fr,6,7));
                else
                    raw = F(7,37,4) | F(x6,30,6) | F(2,20,7) | F(1,27,1) |
                          (st ? F(fr,13,7) | F(0x10,6,7) : F(0x10,13,7) | F(fr,6,7));
                /* every other case primes the page with st8 [r2] = r0 or
                 * ld8 r10 = [r2], so the access runs inline */
                prime_raw = k & 1 ? 0 : st ? F(4,37,4) | F(0x33,30,6) | F(2,20,7)
                                           : F(4,37,4) | F(0x03,30,6) | F(2,20,7) |
                                             F(10,6,7);
                int bad1 = run_one(first + 300000 + 1000 * form + k, false, raw, true);
                prime_raw = 0;
                if (bad1) {
                    fprintf(stderr, "merced_jit: %s%s differs\n", names[form],
                            be_mode ? " (big-endian)" : "");
                    return 1;
                }
            }
        }
        printf("merced_jit: 1800 stf.spill / ldf.fill cases identical%s\n",
               be_mode ? " (big-endian)" : "");
        if (be_mode) break;
    }
    be_mode = false;
    /* PSR.be: inline loads and stores byte-swap (HP-UX runs this way) */
    be_mode = true;
    for (unsigned i = 0; i < 1000; i++)
        if (run_one(first + 500000 + i, false, 0, false)) return 1;
    alat_mode = true;
    for (unsigned i = 0; i < 300; i++)
        if (run_one(first + 510000 + i, false, 0, false)) return 1;
    alat_mode = false;
    be_mode = false;
    printf("merced_jit: 1300 big-endian programs identical\n");
    alat_mode = true;
    for (unsigned i = 0; i < 1000; i++)
        if (run_one(first + 200000 + i, false, 0, false)) return 1;
    alat_mode = false;
    printf("merced_jit: 1000 ALAT-heavy programs identical\n");
    call_mode = true;
    uint64_t calls_before = total_slots;
    for (unsigned i = 0; i < 400; i++)
        if (run_one(first + 400000 + i, false, 0, false)) return 1;
    call_mode = false;
    printf("merced_jit: 400 call/alloc/return programs identical (%" PRIu64 " slots)\n",
           total_slots - calls_before);
    chain_mode = true;
    uint64_t before = total_slots;
    for (unsigned i = 0; i < 300; i++)
        if (run_one(first + 100000 + i, false, 0, false)) return 1;
    chain_mode = false;
    printf("merced_jit: 300 block-chaining loops identical (%" PRIu64 " slots)\n",
           total_slots - before);
    printf("merced_jit: %u random programs identical under jit and "
           "interpreter (%" PRIu64 " slots; %" PRIu64 " ran to the end, %"
           PRIu64 " took a fault)\n", n, total_slots, total_blocks_end,
           total_faulted);
    /* All extract positions and widths, including fields extending beyond
     * bit 63 and the 64-bit no-shift case. Signed extraction must extend
     * the last bit actually present in the source. */
    unsigned edge_cases = 0;
    for (unsigned pos = 0; pos < 64; pos++) {
        for (unsigned len = 0; len < 64; len++) {
            for (unsigned sign = 0; sign < 2; sign++) {
                uint64_t raw = F(5,37,4) | F(1,34,2) | F(len,27,6) |
                               F(9,20,7) | F(pos,14,6) | F(sign,13,1) | F(8,6,7);
                if (run_one(first + edge_cases++, false, raw, false)) return 1;
            }
        }
    }
    printf("merced_jit: %u extract edge cases identical\n", edge_cases);
    /* Every immediate value and every source/destination GR, including
     * r0, rotated stacked registers, NaT sources and out-of-frame writes. */
    static const unsigned ars[] = {32, 36, 40, 64, 65, 66};
    unsigned ar_cases = 0;
    for (unsigned a = 0; a < sizeof ars / sizeof ars[0]; a++) {
        bool m_unit = ars[a] < 64;
        for (unsigned kind = 0; kind < 3; kind++) {
            for (unsigned v = 0; v < (kind == 2 ? 256u : 128u); v++) {
                unsigned x6 = kind == 0 ? (m_unit ? 0x22 : 0x32)
                            : kind == 1 ? 0x2A : (m_unit ? 0x28 : 0x0A);
                uint64_t raw = F(m_unit && kind != 2,37,4) | F(x6,27,6) |
                               F(ars[a],20,7) | F(kind == 2 ? v >> 7 : 0,36,1) |
                               F(kind == 0 ? 0 : v,13,7) | F(kind == 0 ? v : 0,6,7);
                if (run_one(first + ar_cases++, false, raw, m_unit)) return 1;
            }
        }
    }
    printf("merced_jit: %u application-register cases identical\n", ar_cases);
    return 0;
}
