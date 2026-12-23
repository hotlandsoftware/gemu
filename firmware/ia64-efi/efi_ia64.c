/* GEMU EFI's guest code: the few IA-64 bundles the firmware puts in guest
 * memory, hand-encoded (formats from the Itanium SDM, volume 3).
 *
 * A service's function pointer is a descriptor {entry, gp} whose entry is
 * a thunk:
 *
 *   1: { .mmi  adds r2 = SERVICE, r0 ;;  break.m GEMU_EFI_BREAK ;  nop.i ;; }
 *      { .mbb  cmp.eq p6, p7 = r0, r9 ;  (p7) br.cond.sptk 1b ;  br.ret.sptk b0 ;; }
 *
 * The break hands the call to gemu_efi_call (arguments in in0-in7, the
 * result in r8); a service that has to wait (Stall, WaitForEvent) sets r9
 * to EFI_RETRY and is called again, so the processor - and time - go on
 * while it waits.  Two routines call guest code from the firmware: the
 * start routine (StartImage) and the launch routine the boot manager
 * starts the processor in. */
#include "efi_priv.h"
#include <string.h>

#define F(v, lo, w) ((((uint64_t)(v)) & ((UINT64_C(1) << (w)) - 1)) << (lo))

/* Templates */
enum {
    T_MII_S = 0x01,             /* MII ;; */
    T_M_MI_S = 0x0B,            /* M ; MI ;; */
    T_MIB_S = 0x11,             /* MIB ;; */
    T_MBB_S = 0x13,             /* MBB ;; */
};

static const uint64_t NOP_M = UINT64_C(1) << 27;       /* M48: x4 = 1 */
static const uint64_t NOP_I = UINT64_C(1) << 27;       /* I18 */

static uint64_t i_break_m(uint64_t imm) {              /* M37 */
    return F(imm, 6, 20) | F(imm >> 20, 36, 1);
}
static uint64_t i_adds(unsigned r1, int64_t imm, unsigned r3) {    /* A4 */
    uint64_t v = (uint64_t)imm;
    return F(8, 37, 4) | F(v >> 13, 36, 1) | F(2, 34, 2) | F(v >> 7, 27, 6) |
           F(r3, 20, 7) | F(v, 13, 7) | F(r1, 6, 7);
}
static uint64_t i_mov(unsigned r1, unsigned r3) { return i_adds(r1, 0, r3); }
static uint64_t i_alloc(unsigned r1, unsigned in, unsigned loc, unsigned out) {  /* M34 */
    return F(1, 37, 4) | F(6, 33, 3) | F(in + loc, 20, 7) | F(in + loc + out, 13, 7) |
           F(r1, 6, 7);
}
static uint64_t i_mov_to_br(unsigned b1, unsigned r2) {             /* I21 */
    return F(7, 33, 3) | F(r2, 13, 7) | F(b1, 6, 3);
}
static uint64_t i_mov_from_br(unsigned r1, unsigned b2) {           /* I22 */
    return F(0x31, 27, 6) | F(b2, 13, 3) | F(r1, 6, 7);
}
static uint64_t i_mov_to_ar_i(unsigned ar3, unsigned r2) {          /* I26 */
    return F(0x2A, 27, 6) | F(ar3, 20, 7) | F(r2, 13, 7);
}
static uint64_t i_cmp_eq(unsigned p1, unsigned p2, unsigned r2, unsigned r3) {  /* A6 */
    return F(0xE, 37, 4) | F(p2, 27, 6) | F(r3, 20, 7) | F(r2, 13, 7) | F(p1, 6, 6);
}
static uint64_t i_br_ret(unsigned b2) {                             /* B4 */
    return F(0x21, 27, 6) | F(b2, 13, 3) | F(4, 6, 3);
}
static uint64_t i_br_call(unsigned b1, unsigned b2) {               /* B5 */
    return F(1, 37, 4) | F(1, 32, 3) | F(b2, 13, 3) | F(b1, 6, 3);
}
/* B1 br.cond.sptk, `bundles` bundles from this one. */
static uint64_t i_br_cond(unsigned qp, int64_t bundles) {
    uint64_t d = (uint64_t)bundles;
    return F(4, 37, 4) | F(d >> 20, 36, 1) | F(d, 13, 20) | F(qp, 0, 6);
}

#define AR_PFS 64

static void put(uint8_t *at, unsigned tmpl, uint64_t s0, uint64_t s1, uint64_t s2) {
    uint64_t lo = tmpl | s0 << 5 | s1 << 46;
    uint64_t hi = s1 >> 18 | s2 << 23;
    memcpy(at, &lo, 8);
    memcpy(at + 8, &hi, 8);
}

/* A spin on itself that Merced doesn't take for a firmware dead loop (its
 * nop.m has an immediate): where the processor waits to be stopped. */
static void put_spin(uint8_t *at) {
    put(at, T_MIB_S, NOP_M | F(1, 6, 20), NOP_I, i_br_cond(0, 0));
}

void efi_ia64_thunk(uint8_t *at, unsigned service) {
    put(at, T_M_MI_S, i_adds(2, service, 0), i_break_m(GEMU_EFI_BREAK), NOP_I);
    put(at + 16, T_MBB_S, i_cmp_eq(6, 7, 0, 9), i_br_cond(7, -1), i_br_ret(0));
}

/* StartImage(ImageHandle, ExitDataSize, ExitData): the firmware (START)
 * puts the image's entry in r14, its gp in r15 and its two arguments in r2
 * and r3 - or the return stub, with the status in r8; after the call,
 * START_DONE sees the image's status. */
unsigned efi_ia64_start_routine(uint8_t *at) {
    /* in0-in2 r32-r34, locals r35 (ar.pfs) r36 (b0) r37 (gp) r38 (sp)
     * r39, out0-out1 r40-r41 */
    put(at + 0x00, T_MII_S, i_alloc(35, 3, 5, 2), i_mov_from_br(36, 0), i_mov(37, 1));
    put(at + 0x10, T_M_MI_S, i_adds(2, EFI_ROUTINE_START, 0), i_break_m(GEMU_EFI_BREAK),
        i_mov(38, 12));
    put(at + 0x20, T_MII_S, NOP_M, i_mov(40, 2), i_mov(41, 3));
    put(at + 0x30, T_MII_S, NOP_M, i_mov_to_br(6, 14), i_mov(1, 15));
    put(at + 0x40, T_MIB_S, NOP_M, NOP_I, i_br_call(0, 6));
    put(at + 0x50, T_MII_S, NOP_M, i_mov(1, 37), i_mov(12, 38));
    put(at + 0x60, T_M_MI_S, i_adds(2, EFI_ROUTINE_START_DONE, 0),
        i_break_m(GEMU_EFI_BREAK), i_mov_to_br(0, 36));
    put(at + 0x70, T_MIB_S, NOP_M, i_mov_to_ar_i(AR_PFS, 35), i_br_ret(0));
    return 0x80;
}

/* Where the processor starts: LAUNCH puts the image's handle in r2 and the
 * start routine in r14; the call is StartImage(handle, NULL, NULL), and
 * LAUNCH_DONE sees what it returned. */
unsigned efi_ia64_launch_routine(uint8_t *at, uint64_t addr) {
    (void)addr;
    put(at + 0x00, T_MII_S, i_alloc(32, 0, 1, 3), NOP_I, NOP_I);
    put(at + 0x10, T_M_MI_S, i_adds(2, EFI_ROUTINE_LAUNCH, 0), i_break_m(GEMU_EFI_BREAK),
        NOP_I);
    put(at + 0x20, T_MII_S, NOP_M, i_mov(33, 2), i_mov(34, 0));
    put(at + 0x30, T_MII_S, i_mov(35, 0), i_mov_to_br(6, 14), NOP_I);
    put(at + 0x40, T_MIB_S, NOP_M, NOP_I, i_br_call(0, 6));
    put(at + 0x50, T_M_MI_S, i_adds(2, EFI_ROUTINE_LAUNCH_DONE, 0),
        i_break_m(GEMU_EFI_BREAK), NOP_I);
    put_spin(at + 0x60);
    return 0x70;
}

/* PAL_PROC and SAL_PROC: the machine's breaks, then back to the caller
 * (PAL's static calls come with br.call or a plain branch, so br b0). */
unsigned efi_ia64_pal_stub(uint8_t *at, uint64_t imm) {
    put(at, T_MIB_S, i_break_m(imm), NOP_I, F(0x20, 27, 6));    /* br.cond b0 */
    return 0x10;
}
unsigned efi_ia64_sal_stub(uint8_t *at, uint64_t imm) {
    put(at, T_MIB_S, i_break_m(imm), NOP_I, i_br_ret(0));
    return 0x10;
}

/* br.ret with r8 as it is: StartImage's way out when it can't start. */
unsigned efi_ia64_ret_stub(uint8_t *at) {
    put(at, T_MIB_S, NOP_M, NOP_I, i_br_ret(0));
    return 0x10;
}

/* The interruption vector table (32 KB, 32 KB aligned): 20 vectors of 0x400
 * bytes, then 48 of 0x100; each tells the firmware which one it was. */
void efi_ia64_ivt(uint8_t *at) {
    memset(at, 0, 0x8000);
    for (unsigned v = 0; v < 68; v++) {
        uint8_t *p = at + (v < 20 ? v * 0x400u : 0x5000u + (v - 20) * 0x100u);
        put(p, T_M_MI_S, i_adds(2, EFI_ROUTINE_VECTOR + v, 0), i_break_m(GEMU_EFI_BREAK),
            NOP_I);
        put_spin(p + 16);
    }
}

/* ── movl (X2) immediates, for IA64_IMM64 relocations ───────────────── */

static uint64_t bundle_bits(const uint8_t *b, unsigned pos, unsigned w) {
    uint64_t v = 0;
    for (unsigned i = 0; i < w; i++)
        v |= (uint64_t)((b[(pos + i) >> 3] >> ((pos + i) & 7)) & 1) << i;
    return v;
}

static void bundle_set(uint8_t *b, unsigned pos, unsigned w, uint64_t v) {
    for (unsigned i = 0; i < w; i++) {
        unsigned bit = pos + i;
        b[bit >> 3] = (uint8_t)((b[bit >> 3] & ~(1u << (bit & 7))) |
                                (((v >> i) & 1) << (bit & 7)));
    }
}

/* Slot 1 (bits 46-86) is imm41; slot 2 (from bit 87) holds imm7b (13),
 * imm9d (27), imm5c (22), ic (21) and i (36). */
uint64_t efi_ia64_movl_get(const uint8_t *b) {
    return bundle_bits(b, 87 + 13, 7) | bundle_bits(b, 87 + 27, 9) << 7 |
           bundle_bits(b, 87 + 22, 5) << 16 | bundle_bits(b, 87 + 21, 1) << 21 |
           bundle_bits(b, 46, 41) << 22 | bundle_bits(b, 87 + 36, 1) << 63;
}

void efi_ia64_movl_set(uint8_t *b, uint64_t v) {
    bundle_set(b, 87 + 13, 7, v);
    bundle_set(b, 87 + 27, 9, v >> 7);
    bundle_set(b, 87 + 22, 5, v >> 16);
    bundle_set(b, 87 + 21, 1, v >> 21);
    bundle_set(b, 46, 41, v >> 22);
    bundle_set(b, 87 + 36, 1, v >> 63);
}
