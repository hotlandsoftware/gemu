#include "i8087.h"
#include "i8086.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The numbers are kept in integers (after cpu/ia64/ia64_ia32.c's x87): an
 * operation's exact result as a 128-bit integer times a power of two,
 * rounded once to the precision and rounding the control word asks for. */

enum { K_ZERO, K_FINITE, K_INF, K_NAN };
enum { IE = 1, DE = 2, ZE = 4, OE = 8, UE = 16, PE = 32,
       SW_IR = 0x80, C0 = 0x100, C1 = 0x200, C2 = 0x400, C3 = 0x4000,
       SW_CC = C0 | C1 | C2 | C3 };
enum { CW_IEM = 0x80, CW_IC = 0x1000 };
enum { TAG_VALID, TAG_ZERO, TAG_SPECIAL, TAG_EMPTY };

typedef struct {
    uint64_t sig;          /* normalized: the integer bit set (finite) */
    int      exp;          /* unbiased exponent of the integer bit */
    unsigned sign, kind;
    bool     denormal;     /* a denormal operand (DE) */
    bool     unnormal;     /* an unnormal one: a DE for compares */
} Num;

static Num indefinite(void) {
    return (Num){ .sig = UINT64_C(0xC000000000000000), .sign = 1, .kind = K_NAN };
}
static Num infinity(unsigned sign) {
    return (Num){ .sig = UINT64_C(1) << 63, .sign = sign, .kind = K_INF };
}
static Num zero(unsigned sign) { return (Num){ .sign = sign, .kind = K_ZERO }; }
static Num normalize(uint64_t sig, int exp, unsigned sign) {
    Num n = { .sig = sig, .exp = exp, .sign = sign, .kind = sig ? K_FINITE : K_ZERO };
    if (sig) {
        unsigned shift = (unsigned)__builtin_clzll(sig);
        n.sig <<= shift;
        n.exp -= (int)shift;
    }
    return n;
}

/* ── Register format ────────────────────────────────────────────────────── */

static Num from_raw(uint64_t sig, uint16_t se) {
    unsigned e = se & 0x7FFF, sign = se >> 15;
    if (e == 0x7FFF)
        return (Num){ .sig = sig | UINT64_C(1) << 63, .sign = sign,
                      .kind = (sig << 1) ? K_NAN : K_INF };
    if (!sig) return zero(sign);
    Num n = normalize(sig, e ? (int)e - 16383 : -16382, sign);
    n.denormal = e == 0;
    n.unnormal = e && !(sig >> 63);
    return n;
}
static void to_raw(Num n, uint64_t *sig, uint16_t *se) {
    unsigned e = 0;
    uint64_t s = 0;
    switch (n.kind) {
    case K_ZERO: break;
    case K_INF:  e = 0x7FFF; s = UINT64_C(1) << 63; break;
    case K_NAN:  e = 0x7FFF; s = n.sig; break;
    default:
        if (n.exp < -16382) {
            unsigned shift = (unsigned)(-16382 - n.exp);
            s = shift < 64 ? n.sig >> shift : 0;
        } else {
            e = (unsigned)(n.exp + 16383);
            s = n.sig;
        }
    }
    *sig = s;
    *se = (uint16_t)(e | n.sign << 15);
}
static unsigned raw_tag(uint64_t sig, uint16_t se) {
    unsigned e = se & 0x7FFF;
    if (e == 0x7FFF || (e == 0 && sig)) return TAG_SPECIAL;
    return e == 0 ? TAG_ZERO : TAG_VALID;
}

/* ── 128-bit integers (two halves: i686 hosts have no __int128) ───────── */

typedef struct { uint64_t lo, hi; } U128;

static U128 u128(uint64_t v) { return (U128){ v, 0 }; }
static bool u128_zero(U128 v) { return !(v.lo | v.hi); }
static int u128_cmp(U128 a, U128 b) {
    if (a.hi != b.hi) return a.hi > b.hi ? 1 : -1;
    if (a.lo != b.lo) return a.lo > b.lo ? 1 : -1;
    return 0;
}
static U128 u128_bit(unsigned n) {
    return n < 64 ? (U128){ UINT64_C(1) << n, 0 } : (U128){ 0, UINT64_C(1) << (n - 64) };
}
static U128 u128_shl(U128 v, unsigned n) {
    if (n >= 128) return (U128){ 0, 0 };
    if (n >= 64) return (U128){ 0, v.lo << (n - 64) };
    if (!n) return v;
    return (U128){ v.lo << n, (v.hi << n) | (v.lo >> (64 - n)) };
}
static U128 u128_shr(U128 v, unsigned n) {
    if (n >= 128) return (U128){ 0, 0 };
    if (n >= 64) return (U128){ v.hi >> (n - 64), 0 };
    if (!n) return v;
    return (U128){ (v.lo >> n) | (v.hi << (64 - n)), v.hi >> n };
}
static U128 u128_low(U128 v, unsigned n) {         /* v mod 2^n */
    if (n >= 128) return v;
    if (n >= 64) return (U128){ v.lo, n == 64 ? 0 : v.hi & ((UINT64_C(1) << (n - 64)) - 1) };
    return (U128){ n ? v.lo & ((UINT64_C(1) << n) - 1) : 0, 0 };
}
static U128 u128_inc(U128 v) { v.lo++; if (!v.lo) v.hi++; return v; }
static U128 u128_add(U128 a, U128 b) {
    U128 r = { a.lo + b.lo, a.hi + b.hi };
    if (r.lo < a.lo) r.hi++;
    return r;
}
static U128 u128_sub(U128 a, U128 b) {             /* a >= b */
    U128 r = { a.lo - b.lo, a.hi - b.hi };
    if (a.lo < b.lo) r.hi--;
    return r;
}
static U128 u128_mul(uint64_t a, uint64_t b) {
#ifdef __SIZEOF_INT128__
    unsigned __int128 p = (unsigned __int128)a * b;
    return (U128){ (uint64_t)p, (uint64_t)(p >> 64) };
#else
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return (U128){ (mid << 32) | (uint32_t)p00, p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32) };
#endif
}
static unsigned bit_length(U128 v) {
    return v.hi ? 128 - (unsigned)__builtin_clzll(v.hi) : v.lo ? 64 - (unsigned)__builtin_clzll(v.lo) : 0;
}

/* ── Rounding ───────────────────────────────────────────────────────────── */

/* value * 2^scale, shift bits dropped and rounded by rc. */
static Num round_integer(U128 value, int scale, int shift, unsigned sign, unsigned rc,
                         bool *inexact, bool *up) {
    U128 q, rem = { 0, 0 };
    int half = -1;
    if (shift <= 0) q = u128_shl(value, (unsigned)-shift);
    else if (shift < 128) {
        q = u128_shr(value, (unsigned)shift);
        rem = u128_low(value, (unsigned)shift);
        half = u128_cmp(rem, u128_bit((unsigned)shift - 1));
    } else {
        q = (U128){ 0, 0 };
        rem = value;
        if (shift == 128) half = u128_cmp(value, u128_bit(127));
    }
    *inexact = !u128_zero(rem);
    *up = *inexact && (rc == 0 ? half > 0 || (half == 0 && (q.lo & 1)) :
                       rc == 1 ? sign != 0 : rc == 2 ? sign == 0 : false);
    if (*up) q = u128_inc(q);
    if (u128_zero(q)) return zero(sign);
    unsigned bits = bit_length(q);
    uint64_t sig = bits > 64 ? u128_shr(q, bits - 64).lo : q.lo << (64 - bits);
    return (Num){ .sig = sig, .exp = scale + shift + (int)bits - 1, .sign = sign, .kind = K_FINITE };
}
/* Round to precision bits and the exponent range emin..emax.  memory: the
 * destination is memory (unmasked O/U store nothing); a register takes the
 * result with its exponent wrapped by 24576. */
static Num round_num(U128 value, int scale, unsigned sign, unsigned precision, int emin,
                     int emax, uint16_t cw, bool memory, unsigned *exc) {
    if (u128_zero(value)) return zero(sign);
    unsigned rc = (cw >> 10) & 3;
    int bits = (int)bit_length(value), shift = bits - (int)precision;
    bool inexact, up;
    Num n = round_integer(value, scale, shift, sign, rc, &inexact, &up);
    if (n.exp > emax) {
        *exc |= OE;
        if (!(cw & OE)) {
            if (memory) return n;
            n.exp -= 24576;
        } else {
            inexact = true;
            bool inf = rc == 0 || (rc == 1 && sign) || (rc == 2 && !sign);
            n = inf ? infinity(sign)
                    : (Num){ .sig = UINT64_MAX << (64 - precision), .exp = emax,
                             .sign = sign, .kind = K_FINITE };
        }
    } else if (n.kind != K_ZERO && n.exp < emin) {
        if (!(cw & UE)) {
            *exc |= UE;
            if (memory) return n;
            n.exp += 24576;
        } else {
            shift = emin - ((int)precision - 1) - scale;
            n = round_integer(value, scale, shift, sign, rc, &inexact, &up);
            if (inexact) *exc |= UE;
        }
    }
    if (inexact) *exc |= PE;
    return n;
}
static unsigned precision(uint16_t cw) {
    unsigned pc = (cw >> 8) & 3;
    return pc == 0 ? 24 : pc == 2 ? 53 : 64;
}
static Num round_ext(U128 value, int scale, unsigned sign, uint16_t cw, unsigned *exc) {
    return round_num(value, scale, sign, precision(cw), -16382, 16383, cw, false, exc);
}

/* ── Operations ─────────────────────────────────────────────────────────── */

/* A NaN operand: invalid (the 8087 has no quiet NaNs); the masked result is
 * the NaN, or the one with the larger significand. */
static Num nan_result(Num a, Num b, unsigned *exc) {
    *exc |= IE;
    if (a.kind != K_NAN) return b;
    if (b.kind != K_NAN) return a;
    return (b.sig << 1) > (a.sig << 1) ? b : a;
}
static bool blocked(unsigned exc, uint16_t cw) { return (exc & ~cw & (IE | DE | ZE)) != 0; }
static bool affine(uint16_t cw) { return (cw & CW_IC) != 0; }

static Num op_add(Num a, Num b, uint16_t cw, unsigned *exc) {
    if (a.kind == K_NAN || b.kind == K_NAN) return nan_result(a, b, exc);
    if (a.kind == K_INF && b.kind == K_INF) {
        /* projective: inf + inf is meaningless; affine: unless the signs differ */
        if (!affine(cw) || a.sign != b.sign) { *exc |= IE; return indefinite(); }
        return a;
    }
    if (a.denormal || b.denormal) *exc |= DE;
    if (blocked(*exc, cw)) return a;
    if (a.kind == K_INF) return a;
    if (b.kind == K_INF) return b;
    unsigned rc = (cw >> 10) & 3;
    if (a.kind == K_ZERO && b.kind == K_ZERO)
        return zero(a.sign == b.sign ? a.sign : rc == 1);
    if (b.kind != K_ZERO && (a.kind == K_ZERO || a.exp < b.exp ||
                             (a.exp == b.exp && a.sig < b.sig))) {
        Num t = a; a = b; b = t;
    }
    /* 63 guard bits below each significand, and a sticky bit for what of
     * b shifts out: enough for one correct rounding at 64 bits */
    U128 sum = u128_shl(u128(a.sig), 63);
    if (b.kind != K_ZERO) {
        U128 addend = u128_shl(u128(b.sig), 63);
        unsigned d = (unsigned)(a.exp - b.exp);
        if (d >= 127) addend = u128(1);
        else if (d) {
            bool lost = !u128_zero(u128_low(addend, d));
            addend = u128_shr(addend, d);
            if (lost) addend.lo |= 1;
        }
        sum = a.sign == b.sign ? u128_add(sum, addend) : u128_sub(sum, addend);
    }
    if (u128_zero(sum)) return zero(rc == 1);
    return round_ext(sum, a.exp - 126, a.sign, cw, exc);
}
static Num negate(Num n) { if (n.kind != K_NAN) n.sign ^= 1; return n; }

static Num op_mul(Num a, Num b, uint16_t cw, unsigned *exc) {
    unsigned sign = a.sign ^ b.sign;
    if (a.kind == K_NAN || b.kind == K_NAN) return nan_result(a, b, exc);
    if ((a.kind == K_ZERO && b.kind == K_INF) || (a.kind == K_INF && b.kind == K_ZERO)) {
        *exc |= IE;
        return indefinite();
    }
    if (a.denormal || b.denormal) *exc |= DE;
    if (blocked(*exc, cw)) return a;
    if (a.kind == K_INF || b.kind == K_INF) return infinity(sign);
    if (a.kind == K_ZERO || b.kind == K_ZERO) return zero(sign);
    return round_ext(u128_mul(a.sig, b.sig), a.exp + b.exp - 126, sign, cw, exc);
}
static Num op_div(Num a, Num b, uint16_t cw, unsigned *exc) {
    unsigned sign = a.sign ^ b.sign;
    if (a.kind == K_NAN || b.kind == K_NAN) return nan_result(a, b, exc);
    if ((a.kind == K_INF && b.kind == K_INF) || (a.kind == K_ZERO && b.kind == K_ZERO)) {
        *exc |= IE;
        return indefinite();
    }
    if (b.kind == K_ZERO && a.kind != K_INF) { *exc |= ZE; return infinity(sign); }
    if (a.denormal || b.denormal) *exc |= DE;
    if (blocked(*exc, cw)) return a;
    if (a.kind == K_INF) return infinity(sign);
    if (a.kind == K_ZERO || b.kind == K_INF) return zero(sign);
    U128 rem = u128(a.sig), d = u128(b.sig), q = { 0, 0 };
    for (unsigned i = 0; i < 66; i++) {
        q = u128_shl(q, 1);
        if (u128_cmp(rem, d) >= 0) { rem = u128_sub(rem, d); q.lo |= 1; }
        rem = u128_shl(rem, 1);
    }
    q = u128_shl(q, 1);
    if (!u128_zero(rem)) q.lo |= 1;
    return round_ext(q, a.exp - b.exp - 66, sign, cw, exc);
}
static Num op_sqrt(Num a, uint16_t cw, unsigned *exc) {
    if (a.kind == K_NAN) return nan_result(a, a, exc);
    if (a.kind == K_ZERO) return a;
    if (a.sign || (a.kind == K_INF && !affine(cw))) { *exc |= IE; return indefinite(); }
    if (a.denormal) { *exc |= DE; if (blocked(*exc, cw)) return a; }
    if (a.kind == K_INF) return a;
    /* value = sig * 2^(exp-63): an even power, sig at bit 126 or 127, so the
     * integer root has 64 bits */
    int e = a.exp - 63;
    unsigned shift = (e & 1) ? 63 : 64;
    e -= (int)shift;
    U128 n = u128_shl(u128(a.sig), shift), root = { 0, 0 }, bit = u128_bit(126);
    while (u128_cmp(bit, n) > 0) bit = u128_shr(bit, 2);
    while (!u128_zero(bit)) {
        U128 trial = u128_add(root, bit);
        root = u128_shr(root, 1);
        if (u128_cmp(n, trial) >= 0) { n = u128_sub(n, trial); root = u128_add(root, bit); }
        bit = u128_shr(bit, 2);
    }
    bool half = u128_cmp(n, root) > 0;
    U128 v = u128_shl(root, 2);
    if (half) v.lo |= 2;
    if (half || !u128_zero(n)) v.lo |= 1;
    return round_ext(v, e / 2 - 2, 0, cw, exc);
}

/* Compare: C3 C2 C0 = 000 a > b, 001 a < b, 100 equal, 111 unordered. */
static unsigned op_compare(Num a, Num b, uint16_t cw, unsigned *exc) {
    if (a.kind == K_NAN || b.kind == K_NAN) { *exc |= IE; return C0 | C2 | C3; }
    if (!affine(cw) && (a.kind == K_INF || b.kind == K_INF)) {
        /* projective: infinity equals only itself, and is no larger than
         * a finite number nor smaller */
        if (a.kind == K_INF && b.kind == K_INF) return C3;
        *exc |= IE;
        return C0 | C2 | C3;
    }
    if (a.denormal || b.denormal || a.unnormal || b.unnormal) *exc |= DE;
    if (a.kind == K_ZERO && b.kind == K_ZERO) return C3;
    int cmp;
    if (a.sign != b.sign) cmp = a.sign ? -1 : 1;
    else {
        if (a.kind != b.kind) cmp = a.kind > b.kind ? 1 : -1;   /* ZERO < FINITE < INF */
        else if (a.kind == K_INF) cmp = 0;
        else if (a.exp != b.exp) cmp = a.exp > b.exp ? 1 : -1;
        else cmp = a.sig == b.sig ? 0 : a.sig > b.sig ? 1 : -1;
        if (a.sign) cmp = -cmp;
    }
    return cmp == 0 ? C3 : cmp < 0 ? C0 : 0;
}

/* The integer part's magnitude per rc; false when it needs more than 64 bits. */
static bool to_integer(Num n, unsigned rc, uint64_t *mag, bool *inexact, bool *up) {
    *inexact = *up = false;
    if (n.kind == K_ZERO) { *mag = 0; return true; }
    if (n.exp > 63) return false;
    if (n.exp == 63) { *mag = n.sig; return true; }
    unsigned shift = (unsigned)(63 - n.exp);
    uint64_t q = shift < 64 ? n.sig >> shift : 0;
    uint64_t rem = shift < 64 ? n.sig & ((UINT64_C(1) << shift) - 1) : n.sig;
    uint64_t h = shift < 64 ? UINT64_C(1) << (shift - 1) : shift == 64 ? UINT64_C(1) << 63 : 0;
    int half = shift > 64 ? -1 : rem > h ? 1 : rem == h ? 0 : -1;
    *inexact = rem != 0;
    *up = *inexact && (rc == 0 ? half > 0 || (half == 0 && (q & 1)) :
                       rc == 1 ? n.sign != 0 : rc == 2 ? n.sign == 0 : false);
    if (*up) q++;
    *mag = q;
    return true;
}
static Num op_rndint(Num a, uint16_t cw, unsigned *exc) {
    if (a.kind == K_NAN) return nan_result(a, a, exc);
    if (a.denormal) { *exc |= DE; if (blocked(*exc, cw)) return a; }
    if (a.kind != K_FINITE || a.exp >= 63) return a;
    uint64_t mag;
    bool inexact, up;
    to_integer(a, (cw >> 10) & 3, &mag, &inexact, &up);
    if (inexact) *exc |= PE;
    return mag ? normalize(mag, 63, a.sign) : zero(a.sign);
}

/* FPREM: the remainder of a / b with the quotient chopped.  The 8087
 * reduces the exponents' difference by at most 63 at a time: past that it
 * leaves a partial remainder and C2 set, for the program to go round
 * again.  C0 C3 C1 get the quotient's low three bits. */
static Num op_prem(Num a, Num b, uint16_t cw, unsigned *exc, unsigned *cc) {
    *cc = 0;
    if (a.kind == K_NAN || b.kind == K_NAN) return nan_result(a, b, exc);
    if (a.kind == K_INF || b.kind == K_ZERO) { *exc |= IE; return indefinite(); }
    if (a.denormal || b.denormal) { *exc |= DE; if (blocked(*exc, cw)) return a; }
    if (a.kind == K_ZERO || b.kind == K_INF) return a;
    int d = a.exp - b.exp;
    if (d < 0) return a;
    bool partial = d > 63;
    int steps = partial ? 63 : d;
    U128 r = u128(a.sig), dv = u128(b.sig);
    uint64_t q = 0;
    for (int k = 0; k <= steps; k++) {
        q <<= 1;
        if (u128_cmp(r, dv) >= 0) { r = u128_sub(r, dv); q |= 1; }
        if (k < steps) r = u128_shl(r, 1);
    }
    /* r * 2^(b.exp - 63 + (d - steps)): exact, so no rounding */
    int scale = b.exp - 63 + (d - steps);
    if (partial) *cc = C2;
    else *cc = ((q & 4) ? C0 : 0) | ((q & 2) ? C3 : 0) | ((q & 1) ? C1 : 0);
    if (u128_zero(r)) return zero(a.sign);
    unsigned ignore = 0;
    return round_num(r, scale, a.sign, 64, -16382, 16383, cw, false, &ignore);
}
static Num op_scale(Num a, Num b, uint16_t cw, unsigned *exc) {
    if (a.kind == K_NAN || b.kind == K_NAN) return nan_result(a, b, exc);
    if (a.denormal || b.denormal) { *exc |= DE; if (blocked(*exc, cw)) return a; }
    if (b.kind == K_INF) {
        if ((!b.sign && a.kind == K_ZERO) || (b.sign && a.kind == K_INF)) {
            *exc |= IE;
            return indefinite();
        }
        if (a.kind != K_FINITE) return a;
        return b.sign ? zero(a.sign) : infinity(a.sign);
    }
    if (a.kind != K_FINITE) return a;
    int k = 0;                       /* ST(1) chopped to an integer */
    if (b.kind == K_FINITE && b.exp >= 0)
        k = b.exp > 20 ? 1 << 21 : (int)(b.sig >> (63 - b.exp));
    if (b.sign) k = -k;
    return round_num(u128(a.sig), a.exp - 63 + k, a.sign, 64, -16382, 16383, cw, false, exc);
}

/* ── Memory formats ─────────────────────────────────────────────────────── */

static Num from_single(uint32_t bits) {
    unsigned e = (bits >> 23) & 0xFF, sign = bits >> 31;
    uint64_t frac = bits & 0x7FFFFF;
    if (e == 0xFF)
        return (Num){ .sig = UINT64_C(1) << 63 | frac << 40, .sign = sign,
                      .kind = frac ? K_NAN : K_INF };
    Num n = normalize((frac | (e ? UINT64_C(1) << 23 : 0)) << 40, e ? (int)e - 127 : -126, sign);
    n.denormal = e == 0 && frac;
    return n;
}
static Num from_double(uint64_t bits) {
    unsigned e = (bits >> 52) & 0x7FF, sign = (unsigned)(bits >> 63);
    uint64_t frac = bits & UINT64_C(0xFFFFFFFFFFFFF);
    if (e == 0x7FF)
        return (Num){ .sig = UINT64_C(1) << 63 | frac << 11, .sign = sign,
                      .kind = frac ? K_NAN : K_INF };
    Num n = normalize((frac | (e ? UINT64_C(1) << 52 : 0)) << 11, e ? (int)e - 1023 : -1022, sign);
    n.denormal = e == 0 && frac;
    return n;
}
static Num from_int(int64_t v) {
    uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    return normalize(mag, 63, v < 0);
}
/* Short (24/8) or long (53/11) real. */
static uint64_t store_real(Num n, bool dbl, uint16_t cw, unsigned *exc) {
    unsigned p = dbl ? 53 : 24, fbits = p - 1, ebits = dbl ? 11 : 8;
    int emax = dbl ? 1023 : 127, emin = 1 - emax;
    uint64_t sign = (uint64_t)n.sign << (fbits + ebits), emask = (UINT64_C(1) << ebits) - 1;
    uint64_t fmask = (UINT64_C(1) << fbits) - 1;
    if (n.kind == K_FINITE) {
        n = round_num(u128(n.sig), n.exp - 63, n.sign, p, emin, emax, cw, true, exc);
        if (n.kind == K_INF) return sign | emask << fbits;
        if (n.kind == K_ZERO) return sign;
        if (n.exp > emax || n.exp < emin - (int)fbits - 1) return 0;   /* unmasked O/U: not stored */
        if (n.exp < emin) {
            unsigned shift = (unsigned)(emin - n.exp) + (63 - fbits);
            return sign | (shift < 64 ? n.sig >> shift : 0);
        }
        return sign | (uint64_t)(n.exp + emax) << fbits | ((n.sig >> (63 - fbits)) & fmask);
    }
    if (n.kind == K_INF) return sign | emask << fbits;
    if (n.kind == K_NAN) {
        uint64_t f = (n.sig >> (63 - fbits)) & fmask;
        return sign | emask << fbits | (f ? f : UINT64_C(1) << (fbits - 1));
    }
    return sign;
}
/* FIST: the two's complement image, or the integer indefinite. */
static uint64_t store_int(Num n, unsigned bits, uint16_t cw, unsigned *exc) {
    uint64_t indef = UINT64_C(1) << (bits - 1), mag;
    bool inexact, up;
    if (n.kind >= K_INF || !to_integer(n, (cw >> 10) & 3, &mag, &inexact, &up) ||
        mag > (n.sign ? indef : indef - 1)) {
        *exc |= IE;
        return indef;
    }
    if (inexact) *exc |= PE;
    uint64_t v = n.sign ? (uint64_t)0 - mag : mag;
    return bits == 64 ? v : v & ((UINT64_C(1) << bits) - 1);
}

/* ── Transcendentals, through the host's long double ───────────────────── */

static long double to_host(Num n) {
    if (n.kind == K_ZERO) return n.sign ? -0.0L : 0.0L;
    if (n.kind == K_INF) return n.sign ? -HUGE_VALL : HUGE_VALL;
    long double v = ldexpl((long double)n.sig, n.exp - 63);
    return n.sign ? -v : v;
}
static Num from_host(long double v, uint16_t cw, unsigned *exc) {
    if (isnan(v)) { *exc |= IE; return indefinite(); }
    unsigned sign = signbit(v) != 0;
    if (isinf(v)) return infinity(sign);
    if (v == 0) return zero(sign);
    int e;
    long double frac = frexpl(fabsl(v), &e);          /* [0.5, 1) */
    long double scaled = ldexpl(frac, 64);
    uint64_t sig = scaled >= 18446744073709551615.0L ? UINT64_MAX : (uint64_t)scaled;
    *exc |= PE;
    return round_num(u128(sig), e - 64, sign, 64, -16382, 16383, cw, false, exc);
}
#define LN2L 0.693147180559945309417232121458176568L

/* ── The register stack ─────────────────────────────────────────────────── */

static unsigned top_of(const I8087 *f) { return (f->sw >> 11) & 7; }
static void set_top(I8087 *f, unsigned t) { f->sw = (uint16_t)((f->sw & ~0x3800) | (t & 7) << 11); }
static unsigned phys(const I8087 *f, unsigned i) { return (top_of(f) + i) & 7; }
static unsigned tag(const I8087 *f, unsigned p) { return (f->tw >> (2 * p)) & 3; }
static void set_tag(I8087 *f, unsigned p, unsigned t) {
    f->tw = (uint16_t)((f->tw & ~(3u << (2 * p))) | t << (2 * p));
}
static bool empty(const I8087 *f, unsigned i) { return tag(f, phys(f, i)) == TAG_EMPTY; }

static void put_raw(I8087 *f, unsigned p, uint64_t sig, uint16_t se) {
    f->sig[p] = sig;
    f->se[p] = se;
    set_tag(f, p, raw_tag(sig, se));
}
static void put(I8087 *f, unsigned i, Num n) {
    uint64_t sig;
    uint16_t se;
    to_raw(n, &sig, &se);
    put_raw(f, phys(f, i), sig, se);
}
/* ST(i), or (stack underflow) an invalid operation and the indefinite. */
static Num get(const I8087 *f, unsigned i, unsigned *exc) {
    unsigned p = phys(f, i);
    if (tag(f, p) == TAG_EMPTY) { *exc |= IE; return indefinite(); }
    return from_raw(f->sig[p], f->se[p]);
}
static void pop(I8087 *f) {
    set_tag(f, top_of(f), TAG_EMPTY);
    set_top(f, top_of(f) + 1);
}
/* Room to push: ST(7) empty, else (overflow) invalid. */
static bool push_ok(const I8087 *f, unsigned *exc) {
    if (empty(f, 7)) return true;
    *exc |= IE;
    return false;
}
static void push(I8087 *f, Num n) {
    set_top(f, top_of(f) + 7);
    put(f, 0, n);
}
static void push_raw(I8087 *f, uint64_t sig, uint16_t se) {
    set_top(f, top_of(f) + 7);
    put_raw(f, top_of(f), sig, se);
}

/* ── Status and the INT pin ─────────────────────────────────────────────── */

static void update_int(I8087 *f) {
    if (f->sw & ~f->cw & 0x3F) f->sw |= SW_IR;
    else f->sw &= (uint16_t)~SW_IR;
    bool line = (f->sw & SW_IR) && !(f->cw & CW_IEM);
    if (line != f->int_out) {
        f->int_out = line;
        if (f->int_changed) f->int_changed(f->int_ud, line);
    }
}
static void set_cc(I8087 *f, unsigned cc) {
    f->sw = (uint16_t)((f->sw & ~SW_CC) | cc);
}

void i8087_reset(I8087 *f) {
    f->cw = 0x03FF;          /* all masked, interrupts off, 64 bits, nearest, projective */
    f->sw = 0;
    f->tw = 0xFFFF;
    f->ip = f->dp = 0;
    f->opcode = 0;
    f->busy = 0;
    update_int(f);
}

/* ── Memory ─────────────────────────────────────────────────────────────── */

/* The 8087 counts its operand's addresses on 20 bits: an operand runs on
 * past a segment's end. */
static void mem_read(struct X86Cpu *c, uint32_t a, unsigned n, uint8_t *buf) {
    for (unsigned i = 0; i < n; i++) buf[i] = x86_bus_read8(c, (a + i) & 0xFFFFFu);
}
static void mem_write(struct X86Cpu *c, uint32_t a, unsigned n, const uint8_t *buf) {
    for (unsigned i = 0; i < n; i++) x86_bus_write8(c, (a + i) & 0xFFFFFu, buf[i]);
}
static uint64_t le(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = n; i--; ) v = v << 8 | p[i];
    return v;
}
static void put_le(uint8_t *p, unsigned n, uint64_t v) {
    for (unsigned i = 0; i < n; i++, v >>= 8) p[i] = (uint8_t)v;
}

/* The environment: 7 words, with 20-bit pointers. */
static void store_env(const I8087 *f, uint8_t *b) {
    put_le(b + 0, 2, f->cw);
    put_le(b + 2, 2, f->sw);
    put_le(b + 4, 2, f->tw);
    put_le(b + 6, 2, f->ip & 0xFFFF);
    put_le(b + 8, 2, (f->ip >> 16 & 0xF) << 12 | (f->opcode & 0x7FF));
    put_le(b + 10, 2, f->dp & 0xFFFF);
    put_le(b + 12, 2, (f->dp >> 16 & 0xF) << 12);
}
static void load_env(I8087 *f, const uint8_t *b) {
    f->cw = (uint16_t)le(b, 2);
    f->sw = (uint16_t)le(b + 2, 2);
    f->tw = (uint16_t)le(b + 4, 2);
    uint16_t w4 = (uint16_t)le(b + 8, 2);
    f->ip = (uint32_t)le(b + 6, 2) | (uint32_t)(w4 >> 12) << 16;
    f->opcode = w4 & 0x7FF;
    f->dp = (uint32_t)le(b + 10, 2) | (uint32_t)(le(b + 12, 2) >> 12) << 16;
}

/* ── Execution times ────────────────────────────────────────────────────── */

/* Typical clocks from the 8087 data sheet, plus 4 per word the 8088 moves
 * for it. */
static unsigned xfer(unsigned bytes) { return 4 * ((bytes + 1) / 2); }

/* D8/DC register forms and the memory arithmetic, by reg field. */
static unsigned arith_clocks(unsigned sub, unsigned kind) {
    /* kind: 0 register, 1 m32 real, 2 m64 real, 3 m32 int, 4 m16 int */
    static const unsigned t[5][8] = {
        /* add  mul  com  comp sub  subr div  divr */
        {  85, 137,  45,  47,  85,  87, 198, 199 },
        { 105, 118,  65,  68, 105, 105, 220, 221 },
        { 110, 161,  70,  72, 110, 110, 225, 226 },
        { 125, 137,  85,  87, 125, 125, 236, 237 },
        { 120, 130,  80,  82, 120, 120, 230, 231 },
    };
    return t[kind][sub & 7];
}

/* ── Execution ──────────────────────────────────────────────────────────── */

static void finish(I8087 *f, unsigned exc, unsigned clocks) {
    f->sw |= (uint16_t)(exc & 0x3F);
    update_int(f);
    f->busy += clocks;
}

/* The arithmetic proper: ST(dest) = a op b by the reg field (FCOM is the
 * caller's). */
static Num arith(unsigned code, Num a, Num b, uint16_t cw, unsigned *exc) {
    switch (code) {
    case 0: return op_add(a, b, cw, exc);
    case 1: return op_mul(a, b, cw, exc);
    case 4: return op_add(a, negate(b), cw, exc);
    case 5: return op_add(b, negate(a), cw, exc);
    case 6: return op_div(a, b, cw, exc);
    default: return op_div(b, a, cw, exc);
    }
}

/* FXAM's codes, C3 C2 C0 (C1 the sign): unnormal 000, NaN 001, normal 010,
 * infinity 011, zero 100, empty 101, denormal 110. */
static unsigned examine(const I8087 *f) {
    unsigned p = top_of(f);
    uint64_t sig = f->sig[p];
    unsigned e = f->se[p] & 0x7FFF, cc = f->se[p] >> 15 ? C1 : 0;
    if (tag(f, p) == TAG_EMPTY) return cc | C3 | C0;
    if (e == 0x7FFF) return cc | ((sig << 1) ? C0 : C2 | C0);
    if (e == 0) return cc | (sig ? C3 | C2 : C3);
    return cc | (sig >> 63 ? C2 : 0);
}

/* D9 E0-FF: the constants and the operations on the top of the stack. */
static void d9_misc(I8087 *f, uint8_t mr) {
    uint16_t cw = f->cw;
    unsigned exc = 0, p0 = top_of(f);
    switch (mr) {
    case 0xE0: case 0xE1:                           /* FCHS, FABS */
        if (tag(f, p0) == TAG_EMPTY) {
            exc |= IE;
            if (cw & IE) put(f, 0, indefinite());
        } else f->se[p0] = (uint16_t)(mr == 0xE0 ? f->se[p0] ^ 0x8000 : f->se[p0] & 0x7FFF);
        finish(f, exc, mr == 0xE0 ? 13 : 14);
        return;
    case 0xE4: {                                    /* FTST */
        Num a = get(f, 0, &exc);
        unsigned cc = exc ? C0 | C2 | C3 : op_compare(a, zero(0), cw, &exc);
        if (!blocked(exc, cw)) set_cc(f, cc);
        finish(f, exc, 43);
        return;
    }
    case 0xE5:                                      /* FXAM */
        set_cc(f, examine(f));
        finish(f, 0, 17);
        return;
    case 0xE8: case 0xE9: case 0xEA: case 0xEB:
    case 0xEC: case 0xED: case 0xEE: {              /* the constants, rounded to nearest */
        static const struct { uint64_t sig; int exp; } k[] = {
            { UINT64_C(0x8000000000000000), 0 },    /* 1 */
            { UINT64_C(0xD49A784BCD1B8AFE), 1 },    /* log2(10) */
            { UINT64_C(0xB8AA3B295C17F0BC), 0 },    /* log2(e) */
            { UINT64_C(0xC90FDAA22168C235), 1 },    /* pi */
            { UINT64_C(0x9A209A84FBCFF799), -2 },   /* log10(2) */
            { UINT64_C(0xB17217F7D1CF79AC), -1 },   /* ln(2) */
        };
        Num n = mr == 0xEE ? zero(0)
              : (Num){ .sig = k[mr - 0xE8].sig, .exp = k[mr - 0xE8].exp, .kind = K_FINITE };
        if (!push_ok(f, &exc)) n = indefinite();
        if (!blocked(exc, cw)) push(f, n);
        finish(f, exc, mr == 0xEE ? 14 : mr == 0xE8 ? 18 : 19);
        return;
    }
    case 0xF6: case 0xF7:                           /* FDECSTP, FINCSTP */
        set_top(f, p0 + (mr == 0xF6 ? 7 : 1));
        finish(f, 0, 9);
        return;
    case 0xFA: case 0xFC: case 0xF0: {              /* FSQRT, FRNDINT, F2XM1 */
        Num a = get(f, 0, &exc), r;
        if (exc) r = indefinite();
        else if (mr == 0xFA) r = op_sqrt(a, cw, &exc);
        else if (mr == 0xFC) r = op_rndint(a, cw, &exc);
        else if (a.kind == K_NAN) r = nan_result(a, a, &exc);
        else if (a.kind == K_INF) { exc |= IE; r = indefinite(); }  /* 0 <= ST <= 0.5 */
        else {
            if (a.denormal) exc |= DE;
            r = a.kind == K_ZERO ? a : from_host(expm1l(to_host(a) * LN2L), cw, &exc);
        }
        if (!blocked(exc, cw)) put(f, 0, r);
        finish(f, exc, mr == 0xFA ? 183 : mr == 0xFC ? 45 : 500);
        return;
    }
    case 0xF2: {                                    /* FPTAN: y/x = tan ST, 0 <= ST <= pi/4 */
        Num a = get(f, 0, &exc), y, x = { .sig = UINT64_C(1) << 63, .kind = K_FINITE };
        if (exc) y = x = indefinite();
        else if (a.kind == K_NAN) y = x = nan_result(a, a, &exc);
        else if (a.kind == K_INF) { exc |= IE; y = x = indefinite(); }
        else {
            if (a.denormal) exc |= DE;
            y = a.kind == K_ZERO ? a : from_host(tanl(to_host(a)), cw, &exc);
        }
        if (!push_ok(f, &exc)) y = x = indefinite();
        if (!blocked(exc, cw)) { put(f, 0, y); push(f, x); }
        finish(f, exc, 450);
        return;
    }
    case 0xF1: case 0xF3: case 0xF9: case 0xFD: case 0xF8: {
        /* two operands: FYL2X, FPATAN, FYL2XP1 (ST(1) = result, pop),
         * FSCALE, FPREM (ST = result) */
        Num a = get(f, 0, &exc), b = get(f, 1, &exc), r;
        unsigned cc = 0, clocks = mr == 0xF1 ? 950 : mr == 0xF3 ? 650 : mr == 0xF9 ? 850
                                : mr == 0xFD ? 35 : 125;
        if (exc) r = indefinite();
        else if (mr == 0xFD) r = op_scale(a, b, cw, &exc);
        else if (mr == 0xF8) r = op_prem(a, b, cw, &exc, &cc);
        else if (a.kind == K_NAN || b.kind == K_NAN) r = nan_result(a, b, &exc);
        else {
            if (a.denormal || b.denormal) exc |= DE;
            long double x = to_host(a), y = to_host(b);
            if (mr == 0xF3) {                       /* atan(ST(1) / ST) */
                r = from_host(atan2l(y, x), cw, &exc);
                if (r.kind == K_ZERO) r.sign = b.sign;
            } else {
                long double l = mr == 0xF1 ? x : x + 1;
                if (mr == 0xF1 ? a.sign && a.kind != K_ZERO : l < 0 || (a.kind == K_INF)) {
                    exc |= IE;
                    r = indefinite();
                } else if (mr == 0xF1 && a.kind == K_ZERO) {
                    if (b.kind == K_ZERO) { exc |= IE; r = indefinite(); }
                    else { exc |= ZE; r = infinity(!b.sign); }
                } else {
                    long double lg = mr == 0xF1 ? log2l(x) : log1pl(x) / LN2L;
                    if (isinf(y) && lg == 0) { exc |= IE; r = indefinite(); }
                    else r = from_host(y * lg, cw, &exc);
                }
            }
        }
        if (!blocked(exc, cw)) {
            if (mr == 0xFD || mr == 0xF8) {
                put(f, 0, r);
                if (mr == 0xF8) set_cc(f, cc);
            } else {
                put(f, 1, r);
                pop(f);
            }
        }
        finish(f, exc, clocks);
        return;
    }
    case 0xF4: {                                    /* FXTRACT */
        Num a = get(f, 0, &exc), e, m;
        if (exc) e = m = indefinite();
        else if (a.kind == K_NAN) e = m = nan_result(a, a, &exc);
        else if (a.kind == K_ZERO) e = m = a;       /* the 8087: both zero */
        else if (a.kind == K_INF) { e = infinity(0); m = a; }
        else {
            if (a.denormal) exc |= DE;
            e = from_int(a.exp);
            m = a;
            m.exp = 0;
        }
        if (!push_ok(f, &exc)) e = m = indefinite();
        if (!blocked(exc, cw)) { put(f, 0, e); push(f, m); }
        finish(f, exc, 50);
        return;
    }
    default:                                        /* E2 E3 E6 E7 EF F5 FB FE FF: spares */
        f->busy += 10;
        return;
    }
}

void i8087_format_state(const I8087 *f, char *buf, size_t len) {
    size_t n = (size_t)snprintf(buf, len, "CW=%04X SW=%04X TW=%04X TOP=%u IP=%05X DP=%05X OP=%03X%s",
                                f->cw, f->sw, f->tw, top_of(f), (unsigned)f->ip, (unsigned)f->dp,
                                f->opcode, f->int_out ? " INT" : "");
    for (unsigned i = 0; i < 8 && n < len; i++) {
        unsigned p = phys(f, i);
        if (tag(f, p) == TAG_EMPTY) {
            n += (size_t)snprintf(buf + n, len - n, "\nST%u empty", i);
            continue;
        }
        Num v = from_raw(f->sig[p], f->se[p]);
        n += (size_t)snprintf(buf + n, len - n, "\nST%u %04X %016llX  %.18Lg", i, f->se[p],
                              (unsigned long long)f->sig[p],
                              v.kind == K_NAN ? (long double)NAN : to_host(v));
    }
}

void i8087_execute(I8087 *f, struct X86Cpu *c, uint8_t op, uint8_t mr,
                   bool mem, uint32_t addr, uint32_t insn_addr) {
    unsigned sub = (mr >> 3) & 7, i = mr & 7, exc = 0;
    uint16_t cw = f->cw;
    uint8_t buf[94];
    memset(buf, 0, sizeof buf);

    /* Control instructions: no pointers kept, no numeric exceptions. */
    if (!mem && op == 0xDB && mr >= 0xE0 && mr <= 0xE7) {
        switch (mr) {
        case 0xE0: f->cw &= (uint16_t)~CW_IEM; break;           /* FENI */
        case 0xE1: f->cw |= CW_IEM; break;                      /* FDISI */
        case 0xE2: f->sw &= (uint16_t)~0x80FF; break;           /* FCLEX */
        case 0xE3: i8087_reset(f); break;                       /* FINIT */
        default: break;               /* E4-E7: the 80287's FSETPM and spares */
        }
        update_int(f);
        f->busy += 5;
        return;
    }
    if (mem && (op == 0xD9 || op == 0xDD) && sub >= 4) {
        bool save = op == 0xDD;
        switch (sub) {
        case 7:                                     /* FSTCW / FSTSW m16 */
            put_le(buf, 2, save ? f->sw : f->cw);
            mem_write(c, addr, 2, buf);
            f->busy += 15 + xfer(2);
            return;
        case 5:
            if (save) break;                        /* DD /5: none */
            mem_read(c, addr, 2, buf);              /* FLDCW */
            f->cw = (uint16_t)le(buf, 2);
            update_int(f);
            f->busy += 10 + xfer(2);
            return;
        case 6:                                     /* FSTENV / FSAVE */
            store_env(f, buf);
            if (save)
                for (unsigned j = 0; j < 8; j++) {
                    unsigned p = phys(f, j);
                    put_le(buf + 14 + 10 * j, 8, f->sig[p]);
                    put_le(buf + 22 + 10 * j, 2, f->se[p]);
                }
            mem_write(c, addr, save ? 94 : 14, buf);
            if (save) i8087_reset(f);
            else f->cw |= 0x3F;                     /* masks everything after */
            update_int(f);
            f->busy += (save ? 202 : 45) + xfer(save ? 94 : 14);
            return;
        case 4:                                     /* FLDENV / FRSTOR */
            mem_read(c, addr, save ? 94 : 14, buf);
            load_env(f, buf);
            if (save)
                for (unsigned j = 0; j < 8; j++) {
                    unsigned p = phys(f, j);
                    f->sig[p] = le(buf + 14 + 10 * j, 8);
                    f->se[p] = (uint16_t)le(buf + 22 + 10 * j, 2);
                }
            update_int(f);
            f->busy += (save ? 202 : 40) + xfer(save ? 94 : 14);
            return;
        }
        f->busy += 10;
        return;
    }

    /* A numeric instruction: the pointers are its. */
    f->ip = insn_addr & 0xFFFFF;
    f->opcode = (uint16_t)((op & 7) << 8 | mr);
    if (mem) f->dp = addr & 0xFFFFF;

    unsigned cc;
    if (mem && (op == 0xD8 || op == 0xDA || op == 0xDC || op == 0xDE)) {
        unsigned n = op == 0xD8 || op == 0xDA ? 4 : op == 0xDC ? 8 : 2;
        mem_read(c, addr, n, buf);
        uint64_t v = le(buf, n);
        Num a = get(f, 0, &exc);
        Num b = op == 0xD8 ? from_single((uint32_t)v) : op == 0xDC ? from_double(v)
              : op == 0xDA ? from_int((int32_t)v) : from_int((int16_t)v);
        unsigned clocks = arith_clocks(sub, op == 0xD8 ? 1 : op == 0xDC ? 2 : op == 0xDA ? 3 : 4)
                        + xfer(n);
        if (sub == 2 || sub == 3) {
            cc = exc ? C0 | C2 | C3 : op_compare(a, b, cw, &exc);
            if (!blocked(exc, cw)) {
                set_cc(f, cc);
                if (sub == 3) pop(f);
            }
        } else {
            if (exc) { finish(f, exc, clocks); if (!blocked(exc, cw)) put(f, 0, indefinite()); return; }
            Num r = arith(sub, a, b, cw, &exc);
            if (!blocked(exc, cw)) put(f, 0, r);
        }
        finish(f, exc, clocks);
        return;
    }
    if (!mem && (op == 0xD8 || op == 0xDC || op == 0xDE)) {
        if (sub == 2 || sub == 3) {                 /* FCOM, FCOMP, FCOMPP */
            if (op == 0xDE && sub == 3 && i != 1) { f->busy += 10; return; }
            Num a = get(f, 0, &exc), b = get(f, i, &exc);
            cc = exc ? C0 | C2 | C3 : op_compare(a, b, cw, &exc);
            if (!blocked(exc, cw)) {
                set_cc(f, cc);
                unsigned pops = op == 0xDE ? (sub == 3 ? 2 : 1) : sub == 3;
                while (pops--) pop(f);
            }
            finish(f, exc, op == 0xDE && sub == 3 ? 50 : arith_clocks(sub, 0));
            return;
        }
        unsigned dest = op == 0xD8 ? 0 : i;
        Num a = get(f, dest, &exc), b = get(f, op == 0xD8 ? i : 0, &exc);
        /* DC/DE: ST(i) = ST(i) op ST(0), the reversed ones swapped */
        unsigned code = op == 0xD8 || sub < 4 ? sub : sub ^ 1;
        Num r = exc ? indefinite() : arith(code, a, b, cw, &exc);
        if (!blocked(exc, cw)) {
            put(f, dest, r);
            if (op == 0xDE) pop(f);
        }
        finish(f, exc, arith_clocks(code, 0) + (op == 0xDE ? 5 : 0));
        return;
    }

    if (mem) {
        switch (op) {
        case 0xD9: case 0xDD: case 0xDB: case 0xDF: break;
        default: return;
        }
        bool real = op == 0xD9 || op == 0xDD;
        unsigned n = op == 0xD9 ? 4 : op == 0xDD ? 8 : op == 0xDB ? (sub >= 4 ? 10 : 4)
                   : sub == 4 || sub == 6 ? 10 : sub == 5 || sub == 7 ? 8 : 2;
        bool load = sub == 0 || (op == 0xDB && sub == 5) || (op == 0xDF && (sub == 4 || sub == 5));
        bool store = sub == 2 || sub == 3 || (op == 0xDB && sub == 7) ||
                     (op == 0xDF && (sub == 6 || sub == 7));
        if (load) {
            static const unsigned t_load[4][8] = {
                [0] = { 43 },                       /* D9: FLD m32 */
                [1] = { 56, 0, 0, 0, 0, 57 },       /* DB: FILD m32, FLD m80 */
                [2] = { 46 },                       /* DD: FLD m64 */
                [3] = { 50, 0, 0, 0, 300, 64 },     /* DF: FILD m16, FBLD, FILD m64 */
            };
            mem_read(c, addr, n, buf);
            uint64_t v = le(buf, 8);
            unsigned clocks = t_load[(op - 0xD9) / 2][sub] + xfer(n);
            if (!push_ok(f, &exc)) {
                if (!blocked(exc, cw)) push(f, indefinite());
                finish(f, exc, clocks);
                return;
            }
            if (op == 0xDB && sub == 5) {           /* FLD m80: as it is */
                push_raw(f, v, (uint16_t)le(buf + 8, 2));
                finish(f, exc, clocks);
                return;
            }
            Num r;
            if (op == 0xDF && sub == 4) {           /* FBLD: 18 digits and a sign */
                uint64_t mag = 0;
                for (int j = 8; j >= 0; j--) mag = mag * 100 + (buf[j] >> 4) * 10 + (buf[j] & 15);
                r = normalize(mag, 63, buf[9] >> 7);
            } else if (real) {
                r = op == 0xD9 ? from_single((uint32_t)v) : from_double(v);
                if (r.denormal) exc |= DE;
            } else
                r = from_int(op == 0xDB ? (int32_t)v : sub == 5 ? (int64_t)v : (int16_t)v);
            if (!blocked(exc, cw)) push(f, r);
            finish(f, exc, clocks);
            return;
        }
        if (!store) { f->busy += 10; return; }      /* the reserved ones */
        static const unsigned t_store[4][8] = {
            [0] = { 0, 0, 87, 89 },                         /* D9: FST(P) m32 */
            [1] = { 0, 0, 87, 89, 0, 0, 0, 55 },            /* DB: FIST(P) m32, FSTP m80 */
            [2] = { 0, 0, 100, 102 },                       /* DD: FST(P) m64 */
            [3] = { 0, 0, 85, 87, 0, 0, 530, 100 },         /* DF: FIST(P) m16, FBSTP, FISTP m64 */
        };
        unsigned clocks = t_store[(op - 0xD9) / 2][sub] + xfer(n);
        unsigned p = top_of(f);
        bool was_empty = tag(f, p) == TAG_EMPTY;
        Num a = get(f, 0, &exc);
        if (op == 0xDB && sub == 7) {               /* FSTP m80: as it is */
            uint64_t sig = f->sig[p];
            uint16_t se = f->se[p];
            if (was_empty) to_raw(indefinite(), &sig, &se);
            put_le(buf, 8, sig);
            put_le(buf + 8, 2, se);
        } else if (op == 0xDF && sub == 6) {        /* FBSTP */
            uint64_t mag;
            bool inexact, up;
            if (exc || a.kind >= K_INF || !to_integer(a, (cw >> 10) & 3, &mag, &inexact, &up) ||
                mag > UINT64_C(999999999999999999)) {
                exc |= IE;                          /* the packed decimal indefinite */
                put_le(buf, 8, UINT64_C(0xC000000000000000));
                put_le(buf + 8, 2, 0xFFFF);
            } else {
                if (inexact) exc |= PE;
                for (unsigned j = 0; j < 9; j++, mag /= 100)
                    buf[j] = (uint8_t)((mag % 10) | (mag / 10 % 10) << 4);
                buf[9] = (uint8_t)(a.sign << 7);
            }
        } else if (real) {
            uint64_t bits = exc ? (op == 0xD9 ? 0xFFC00000u : UINT64_C(0xFFF8000000000000))
                                : store_real(a, op == 0xDD, cw, &exc);
            put_le(buf, n, bits);
        } else {
            uint64_t bits = exc ? UINT64_C(1) << (n * 8 - 1) : store_int(a, n * 8, cw, &exc);
            if (exc & IE) bits = UINT64_C(1) << (n * 8 - 1);
            put_le(buf, n, bits);
        }
        if (!(exc & ~cw & (IE | OE | UE))) {
            mem_write(c, addr, n, buf);
            if (sub != 2) pop(f);
        }
        finish(f, exc, clocks);
        return;
    }

    /* The other register forms */
    unsigned p0 = top_of(f);
    switch (op) {
    case 0xD9:
        if (mr < 0xC8) {                            /* FLD ST(i) */
            unsigned src = phys(f, i);
            uint64_t sig = f->sig[src];
            uint16_t se = f->se[src];
            if (tag(f, src) == TAG_EMPTY) { exc |= IE; to_raw(indefinite(), &sig, &se); }
            if (!push_ok(f, &exc)) to_raw(indefinite(), &sig, &se);
            if (!blocked(exc, cw)) push_raw(f, sig, se);
            finish(f, exc, 20);
            return;
        }
        if (mr < 0xD0) goto fxch;
        if (mr < 0xD8) { f->busy += 13; return; }   /* FNOP and its spares */
        if (mr < 0xE0) goto fstp;
        d9_misc(f, mr);
        return;
    case 0xDD:
        if (mr < 0xC0 + 8) {                        /* FFREE */
            set_tag(f, phys(f, i), TAG_EMPTY);
            f->busy += 12;
            return;
        }
        if (mr < 0xD0) goto fxch;
        if (mr < 0xE0) goto fstp;
        f->busy += 10;                              /* the 80387's FUCOM */
        return;
    case 0xDF:
        if (mr < 0xC8) {                            /* FFREE and pop (undocumented) */
            set_tag(f, phys(f, i), TAG_EMPTY);
            pop(f);
            f->busy += 14;
            return;
        }
        if (mr < 0xD0) goto fxch;
        if (mr < 0xE0) goto fstp;
        f->busy += 10;                              /* the 80287's FSTSW AX: not here */
        return;
    default:                                        /* DA, DB: none on the 8087 */
        f->busy += 10;
        return;
    }

fxch: {
        unsigned pi = phys(f, i);
        if (tag(f, p0) == TAG_EMPTY || tag(f, pi) == TAG_EMPTY) {
            exc |= IE;
            if (!(cw & IE)) { finish(f, exc, 12); return; }
            if (tag(f, p0) == TAG_EMPTY) put(f, 0, indefinite());
            if (tag(f, pi) == TAG_EMPTY) put(f, i, indefinite());
        }
        uint64_t s = f->sig[p0]; f->sig[p0] = f->sig[pi]; f->sig[pi] = s;
        uint16_t e = f->se[p0];  f->se[p0] = f->se[pi];   f->se[pi] = e;
        unsigned t = tag(f, p0); set_tag(f, p0, tag(f, pi)); set_tag(f, pi, t);
        finish(f, exc, 12);
        return;
    }
fstp: {
        /* FST ST(i) (DD D0-D7), FSTP ST(i) (DD D8-DF, and D9/DF D8-DF) */
        bool do_pop = !(op == 0xDD && mr < 0xD8);
        if (tag(f, p0) == TAG_EMPTY) exc |= IE;
        if (!blocked(exc, cw)) {
            unsigned t = phys(f, i);
            if (exc) put(f, i, indefinite());
            else put_raw(f, t, f->sig[p0], f->se[p0]);
            if (do_pop) pop(f);
        }
        finish(f, exc, 18);
        return;
    }
}
