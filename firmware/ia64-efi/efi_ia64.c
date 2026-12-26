/* GEMU EFI's guest code: the few IA-64 bundles the firmware puts in guest
 * memory, hand-encoded (formats from the Itanium SDM, volume 3).
 *
 * A service's function pointer is a descriptor {entry, gp} whose entry is
 * a thunk, `adds r2 = SERVICE ; br service_routine`, and the service
 * routine, with a frame of its own (in0-in7 the caller's arguments):
 *
 *   again: break.m GEMU_EFI_BREAK (r2 = the service)
 *          r9 == 0: return r8
 *          r10 == 0: goto again            (r9 = EFI_RETRY: it waits)
 *          r14(r16, r17) with gp r15; r9 = EFI_RETRY; goto again
 *
 * The break hands the call to gemu_efi_call (arguments in in0-in7, the
 * result in r8); a service that has to wait (Stall, WaitForEvent) sets r9
 * to EFI_RETRY and is called again, so the processor - and time - go on
 * while it waits; one that calls guest code (an event's notify function)
 * also sets r10 and the function, and is called again after it.  Two more
 * routines call guest code from the firmware: the start routine
 * (StartImage) and the launch routine the boot manager starts the
 * processor in. */
#include "efi_priv.h"
#include <string.h>

#define F(v, lo, w) ((((uint64_t)(v)) & ((UINT64_C(1) << (w)) - 1)) << (lo))

/* Templates */
enum {
    T_MII_S = 0x01,             /* MII ;; */
    T_M_MI_S = 0x0B,            /* M ; MI ;; */
    T_MIB_S = 0x11,             /* MIB ;; */
    T_MBB_S = 0x13,             /* MBB ;; */
    T_MLX_S = 0x05,             /* MLX ;; */
};

static const uint64_t NOP_M = UINT64_C(1) << 27;       /* M48: x4 = 1 */
static const uint64_t NOP_I = UINT64_C(1) << 27;       /* I18 */
static const uint64_t NOP_B = UINT64_C(2) << 37;       /* B9: opcode 2, x6 0 */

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

/* For the TLB-miss handler: */
static uint64_t i_mov_from_cr(unsigned r1, unsigned cr) {           /* M33 */
    return F(1, 37, 4) | F(0x24, 27, 6) | F(cr, 20, 7) | F(r1, 6, 7);
}
static uint64_t i_mov_to_cr(unsigned cr, unsigned r2) {             /* M32 */
    return F(1, 37, 4) | F(0x2C, 27, 6) | F(cr, 20, 7) | F(r2, 13, 7);
}
static uint64_t i_itc(bool data, unsigned r2) {                     /* M41 */
    return F(1, 37, 4) | F(data ? 0x2E : 0x2F, 27, 6) | F(r2, 13, 7);
}
static uint64_t i_extr_u(unsigned r1, unsigned r3, unsigned pos, unsigned len) {  /* I11 */
    return F(5, 37, 4) | F(1, 34, 2) | F(len - 1, 27, 6) | F(r3, 20, 7) | F(pos, 14, 6) |
           F(r1, 6, 7);
}
static uint64_t i_logic(unsigned x2b, unsigned r1, unsigned r2, unsigned r3) {  /* A1 */
    return F(8, 37, 4) | F(3, 29, 4) | F(x2b, 27, 2) | F(r3, 20, 7) | F(r2, 13, 7) |
           F(r1, 6, 7);
}
static uint64_t i_cmp_ltu(unsigned p1, unsigned p2, unsigned r2, unsigned r3) {  /* A6 */
    return F(0xD, 37, 4) | F(p2, 27, 6) | F(r3, 20, 7) | F(r2, 13, 7) | F(p1, 6, 6);
}
static uint64_t i_rfi(void) { return F(0x08, 27, 6); }               /* B8 */
static uint64_t i_ld1(unsigned r1, unsigned r3) {                   /* M1 */
    return F(4, 37, 4) | F(r3, 20, 7) | F(r1, 6, 7);
}
static uint64_t i_extr(unsigned r1, unsigned r3, unsigned pos, unsigned len) {  /* I11, signed */
    return i_extr_u(r1, r3, pos, len) | F(1, 13, 1);
}
/* r1 = (r2 << count) + r3, count 1-4 */
static uint64_t i_shladd(unsigned r1, unsigned r2, unsigned count, unsigned r3) {  /* A2 */
    return F(8, 37, 4) | F(4, 29, 4) | F(count - 1, 27, 2) | F(r3, 20, 7) | F(r2, 13, 7) |
           F(r1, 6, 7);
}
static uint64_t qp(unsigned p, uint64_t insn) { return insn | F(p, 0, 6); }
#define CR_IPSR 16
#define CR_IIP  19
#define CR_ITIR 21
#define CR_IFA  20
#define CR_IIM  24

#define AR_PFS 64

static void put_movl(uint8_t *at, unsigned r1, uint64_t v);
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

void efi_ia64_thunk(uint8_t *at, unsigned service, int64_t to_routine) {
    put(at, T_MIB_S, i_adds(2, service, 0), NOP_I, i_br_cond(0, to_routine / 16));
    put_spin(at + 16);                          /* not reached */
}

unsigned efi_ia64_service_routine(uint8_t *at, uint64_t retry) {
    /* in0-in7 r32-r39, locals r40 (ar.pfs) r41 (b0) r42 (gp) r43 (the
     * service), out0-out1 r44-r45 */
    put(at + 0x00, T_MII_S, i_alloc(40, 8, 4, 2), i_mov_from_br(41, 0), i_mov(42, 1));
    put(at + 0x10, T_MII_S, i_mov(43, 2), NOP_I, NOP_I);
    /* again: */
    put(at + 0x20, T_M_MI_S, i_mov(2, 43), i_break_m(GEMU_EFI_BREAK), NOP_I);
    put(at + 0x30, T_MBB_S, i_cmp_eq(6, 7, 0, 9), i_br_cond(6, 7), NOP_B);      /* -> done */
    put(at + 0x40, T_MBB_S, i_cmp_eq(8, 9, 0, 10), i_br_cond(8, -2), NOP_B);    /* -> again */
    put(at + 0x50, T_MII_S, NOP_M, i_mov_to_br(6, 14), i_mov(44, 16));
    put(at + 0x60, T_MII_S, NOP_M, i_mov(45, 17), i_mov(1, 15));
    put(at + 0x70, T_MIB_S, NOP_M, NOP_I, i_br_call(0, 6));
    put_movl(at + 0x80, 9, retry);
    put(at + 0x90, T_MIB_S, i_mov(1, 42), NOP_I, i_br_cond(0, -7));             /* -> again */
    /* done: */
    put(at + 0xA0, T_MII_S, NOP_M, i_mov_to_br(0, 41), i_mov_to_ar_i(AR_PFS, 40));
    put(at + 0xB0, T_MIB_S, NOP_M, NOP_I, i_br_ret(0));
    return 0xC0;
}

/* The touch routine, which a service routine calls (as it calls a notify
 * function) when a runtime service met a guest address with no translation
 * the firmware can see - not in the TLB or the VHPT, or paged out: it loads
 * a byte from there (out0, its in0), so the OS takes the miss or the page
 * fault as it would on a real firmware's access, and the service runs
 * again. */
unsigned efi_ia64_touch_routine(uint8_t *at) {
    put(at, T_MIB_S, i_ld1(8, 32), NOP_I, i_br_ret(0));
    return 0x10;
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

/* PAL_PROC: the machine's break, then back to the caller as real PAL
 * returns, by the procedure's calling convention (its index, r28):
 * static ones (1-255) with br b0, leaving the register frame alone - the
 * caller set b0 and branched (Linux 2.6's ia64_pal_call_static, Windows);
 * stacked ones (256-511) with br.ret, for a caller that came by br.call
 * gets its frame back from ar.pfs only that way (Linux's
 * ia64_pal_call_stacked; a br b0 left it in the call's empty frame, its
 * locals gone).  Uses r2 and p6/p7, scratch in both conventions. */
unsigned efi_ia64_pal_stub(uint8_t *at, uint64_t imm) {
    put(at + 0x00, T_MII_S, i_break_m(imm), i_extr_u(2, 28, 8, 56), NOP_I);
    put(at + 0x10, T_MII_S, i_cmp_eq(6, 7, 0, 2), NOP_I, NOP_I);       /* p6: static */
    put(at + 0x20, T_MBB_S, NOP_M, qp(6, F(0x20, 27, 6)), qp(7, i_br_ret(0)));
    return 0x30;
}

/* SAL_PROC: the machine's break, then br.ret (an ordinary call) */
unsigned efi_ia64_sal_stub(uint8_t *at, uint64_t imm) {
    put(at, T_MIB_S, i_break_m(imm), NOP_I, i_br_ret(0));
    return 0x10;
}

/* br.ret with r8 as it is: StartImage's way out when it can't start. */
unsigned efi_ia64_ret_stub(uint8_t *at) {
    put(at, T_MIB_S, NOP_M, NOP_I, i_br_ret(0));
    return 0x10;
}

static void put_movl(uint8_t *at, unsigned r1, uint64_t v) {          /* X2 */
    put(at, T_MLX_S, NOP_M, 0, F(6, 37, 4) | F(r1, 6, 7));
    efi_ia64_movl_set(at, v);
}

/* Alternate instruction / data TLB miss in region 0: an identity 4 MB
 * page - write-back below ram_top, uncached above (devices) - as OS
 * loaders expect of the firmware when they turn translation on but still
 * use physical pointers (Windows' ia64ldr does).  Other regions go to the
 * firmware's report.  Uses the bank-0 registers r16-r21 and p6-p9. */
static void put_alt_tlb(uint8_t *at, bool data, uint64_t ram_top, unsigned report_bundle) {
    put(at + 0x00, T_MII_S, i_mov_from_cr(16, CR_IFA), NOP_I, NOP_I);
    put(at + 0x10, T_MII_S, NOP_M, i_extr_u(17, 16, 61, 3), NOP_I);
    put(at + 0x20, T_MII_S, i_cmp_eq(7, 6, 0, 17), NOP_I, NOP_I);  /* p6: not region 0 */
    put_movl(at + 0x30, 18, UINT64_C(0x0003FFFFFFC00000));      /* PPN of a 4 MB page */
    put_movl(at + 0x40, 19, ram_top);
    put(at + 0x50, T_MIB_S, i_logic(0, 18, 16, 18), NOP_I,
        qp(6, i_br_cond(0, (int64_t)report_bundle - 5)));
    put(at + 0x60, T_MII_S, i_cmp_ltu(8, 9, 18, 19), NOP_I, NOP_I);
    put(at + 0x70, T_MII_S, qp(8, i_adds(20, 0x661, 0)),          /* P, WB, A, D, RWX */
        qp(9, i_adds(20, 0x671, 0)), i_adds(21, 22 << 2, 0));     /* UC; itir: 4 MB */
    put(at + 0x80, T_MII_S, i_logic(2, 18, 18, 20), NOP_I, NOP_I);
    put(at + 0x90, T_MII_S, i_mov_to_cr(CR_ITIR, 21), NOP_I, NOP_I);
    put(at + 0xA0, T_MII_S, i_itc(data, 18), NOP_I, NOP_I);
    put(at + 0xB0, T_MIB_S, NOP_M, NOP_I, i_rfi());
}

/* Speculation: a chk.s or chk.a whose recovery code must run.  Itanium
 * doesn't branch there itself but raises this vector (SDM vol. 2, 5.8.5),
 * and the handler takes the branch, as an OS's does: IIM holds the chk's
 * 21-bit bundle offset, from the faulting bundle (IIP), and the target is
 * slot 0.  OS loaders' compiled code uses chk (Debian's ELILO does).
 * Bank-0 r16-r19 only. */
static void put_speculation(uint8_t *at) {
    put(at + 0x00, T_MII_S, i_mov_from_cr(17, CR_IIM), NOP_I, NOP_I);
    put(at + 0x10, T_MII_S, i_mov_from_cr(16, CR_IPSR), i_extr(17, 17, 0, 21), NOP_I);
    put(at + 0x20, T_MII_S, i_mov_from_cr(18, CR_IIP), NOP_I, NOP_I);
    put_movl(at + 0x30, 19, ~(UINT64_C(3) << 41));              /* all but ipsr.ei */
    put(at + 0x40, T_MII_S, i_shladd(18, 17, 4, 18), i_logic(0, 16, 16, 19), NOP_I);
    put(at + 0x50, T_MII_S, i_mov_to_cr(CR_IIP, 18), NOP_I, NOP_I);
    put(at + 0x60, T_MII_S, i_mov_to_cr(CR_IPSR, 16), NOP_I, NOP_I);
    put(at + 0x70, T_MIB_S, NOP_M, NOP_I, i_rfi());
}

/* The interruption vector table (32 KB, 32 KB aligned): 20 vectors of 0x400
 * bytes, then 48 of 0x100; each tells the firmware which one it was - but
 * the alternate TLB misses (3, 4) first map region 0 one-to-one, and
 * Speculation (27) branches to the recovery code. */
void efi_ia64_ivt(uint8_t *at, uint64_t ram_top) {
    memset(at, 0, 0x8000);
    for (unsigned v = 0; v < 68; v++) {
        uint8_t *p = at + (v < 20 ? v * 0x400u : 0x5000u + (v - 20) * 0x100u);
        unsigned report = 0;
        if (v == 3 || v == 4) {
            report = 12;
            put_alt_tlb(p, v == 4, ram_top, report);
        } else if (v == 27) {
            report = 8;   /* not reached */
            put_speculation(p);
        }
        put(p + 16 * report, T_M_MI_S, i_adds(2, EFI_ROUTINE_VECTOR + v, 0),
            i_break_m(GEMU_EFI_BREAK), NOP_I);
        put_spin(p + 16 * report + 16);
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
