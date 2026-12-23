/* GEMU EFI's generated code on the real CPU core.
 *
 * Speculation vector: a failing chk.a or chk.s with translation off (as
 * under the firmware) raises vector 27, and the firmware's handler must take
 * the branch to the recovery code, as an OS's does.  Debian's ELILO stopped
 * on one before the handler existed.
 *
 * PAL_PROC: a static procedure returns with br b0 to a caller that set b0
 * and branched, a stacked one with br.ret to a caller that came by br.call,
 * each with the caller's register frame as it was.  Linux 2.6 uses both. */
#include "merced.h"
#include "gemu_efi.h"
#include "efi_priv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_SIZE  (1u << 20)
#define CODE      0x20000u
#define IVA       0x40000u

static int checks, failures;
#define CHECK(expr) do { checks++; if (!(expr)) { failures++; \
    fprintf(stderr, "gemu_efi_cpu:%d: CHECK(%s) failed\n", __LINE__, #expr); } } while (0)

#define F(v, pos, w) (((uint64_t)(v) & ((UINT64_C(1) << (w)) - 1)) << (pos))

static uint8_t *ram;

static uint64_t mem_read(void *ud, uint64_t addr, unsigned size) {
    (void)ud;
    uint64_t v = 0;
    if (addr + size <= RAM_SIZE) memcpy(&v, ram + addr, size);
    return v;
}

static void mem_write(void *ud, uint64_t addr, uint64_t v, unsigned size) {
    (void)ud;
    if (addr + size <= RAM_SIZE) memcpy(ram + addr, &v, size);
}

static void put(uint32_t at, unsigned tmpl, uint64_t s0, uint64_t s1, uint64_t s2) {
    uint64_t lo = tmpl | s0 << 5 | s1 << 46, hi = s1 >> 18 | s2 << 23;
    memcpy(ram + at, &lo, 8);
    memcpy(ram + at + 8, &hi, 8);
}

static const uint64_t NOP = F(1, 27, 6);          /* nop.m / nop.i 0 */

static uint64_t adds(unsigned r1, int imm) {      /* A4: adds r1 = imm, r0 */
    uint64_t i = (uint64_t)(int64_t)imm;
    return F(8, 37, 4) | F(i >> 13, 36, 1) | F(2, 34, 2) | F(i >> 7, 27, 6) |
           F(i, 13, 7) | F(r1, 6, 7);
}

static uint64_t chk_a_clr(unsigned r1, int bundles) {   /* M22 */
    uint64_t i = (uint64_t)(int64_t)bundles;
    return F(0, 37, 4) | F(i >> 20, 36, 1) | F(5, 33, 3) | F(i, 13, 20) | F(r1, 6, 7);
}

static uint64_t chk_s_m(unsigned r2, int bundles) {     /* M20 */
    uint64_t i = (uint64_t)(int64_t)bundles;
    return F(1, 37, 4) | F(i >> 20, 36, 1) | F(1, 33, 3) | F(i >> 7, 20, 13) |
           F(r2, 13, 7) | F(i, 6, 7);
}

static uint64_t alloc_frame(unsigned r1, unsigned sol, unsigned sof) {   /* M34 */
    return F(1, 37, 4) | F(6, 33, 3) | F(sol, 20, 7) | F(sof, 13, 7) | F(r1, 6, 7);
}

static uint64_t mov_to_br(unsigned b1, unsigned r2) {          /* I21 */
    return F(7, 33, 3) | F(r2, 13, 7) | F(b1, 6, 3);
}

static uint64_t adds_r(unsigned r1, int imm, unsigned r3) {    /* A4 */
    return adds(r1, imm) | F(r3, 20, 7);
}

static const uint64_t BR_B7 = F(0x20, 27, 6) | F(7, 13, 3);       /* br.cond b7 */
static const uint64_t CALL_B7 = F(1, 37, 4) | F(1, 32, 3) | F(7, 13, 3);  /* br.call b0=b7 */
static const uint64_t CALL_B6 = F(1, 37, 4) | F(1, 32, 3) | F(6, 13, 3);  /* br.call b0=b6 */

static void spin(uint32_t at) { put(at, 0x11, NOP, NOP, F(4, 37, 4)); }  /* br 0 */

int main(void) {
    ram = calloc(1, RAM_SIZE);
    if (!ram) return 1;
    efi_ia64_ivt(ram + IVA, RAM_SIZE);

    /* 0x00: chk.a.clr in slot 1 fails (the ALAT is empty): on to 0x50;
     * 0x60: chk.s.m on a NaT fails: back to 0x20, which falls into 0x30 */
    put(CODE + 0x00, 0x09, adds(10, 1), chk_a_clr(8, 5), adds(11, 1));   /* MMI ;; */
    spin(CODE + 0x10);                                   /* not reached */
    put(CODE + 0x20, 0x01, adds(15, 1), NOP, NOP);
    spin(CODE + 0x30);                                   /* the end */
    spin(CODE + 0x40);                                   /* not reached */
    put(CODE + 0x50, 0x01, adds(13, 1), NOP, NOP);
    put(CODE + 0x60, 0x01, chk_s_m(14, -4), NOP, NOP);
    spin(CODE + 0x70);                                   /* not reached */

    MercedBus bus = { .ud = NULL, .ram_size = RAM_SIZE, .read = mem_read, .write = mem_write };
    Merced *m = merced_create(&bus);
    m->ip = CODE;
    m->psr = (UINT64_C(1) << 13) | (UINT64_C(1) << 44);   /* ic, bn; translation off */
    m->cr[2] = IVA;
    m->nat_static[14] = 1;
    for (unsigned i = 0; i < 200 && m->ip != CODE + 0x30; i++)
        merced_step(m);
    CHECK(m->ip == CODE + 0x30);
    CHECK(m->gr_static[10] == 1);          /* before the chk.a, in its bundle */
    CHECK(m->gr_static[11] == 0);          /* after it: skipped by the branch */
    CHECK(m->gr_static[13] == 1 && m->gr_static[15] == 1);
    CHECK(m->cr[24] == 0x1FFFFC);          /* IIM: it went through vector 27 */
    CHECK((m->psr & (UINT64_C(3) << 41)) == 0);   /* ei: recovery from slot 0 */
    CHECK((m->psr & (UINT64_C(1) << 13)) && (m->psr & (UINT64_C(1) << 44)));  /* rfi */

    merced_destroy(m);

    /* PAL: a caller per convention with a local (r36) to keep, reached
     * by br.call from an outer function with a frame (and an r36) of its
     * own, so ar.pfs holds a frame a wrong return would land in */
    const uint32_t PAL = 0x30000, OUTER = 0x27000, CALLER = 0x28000;
    efi_ia64_pal_stub(ram + PAL, UINT64_C(0x100000));
    put(OUTER + 0x00, 0x01, alloc_frame(33, 5, 8), NOP, NOP);
    put(OUTER + 0x10, 0x01, adds(36, 0x99), NOP, NOP);
    put(OUTER + 0x20, 0x11, NOP, NOP, CALL_B6);
    spin(OUTER + 0x30);
    for (int stacked = 0; stacked < 2; stacked++) {
        put(CALLER + 0x00, 0x01, alloc_frame(37, 9, 9), adds(28, stacked ? 0x112 : 6), NOP);
        put(CALLER + 0x10, 0x01, adds(36, 0x55 + stacked), NOP, mov_to_br(0, 9));
        put(CALLER + 0x20, 0x11, NOP, NOP, stacked ? CALL_B7 : BR_B7);
        put(CALLER + 0x30, 0x01, adds_r(15, 0, 36), NOP, NOP);
        spin(CALLER + 0x40);
        m = merced_create(&bus);
        m->ip = OUTER;
        m->psr = (UINT64_C(1) << 13) | (UINT64_C(1) << 44);
        m->cr[2] = IVA;
        m->br[6] = CALLER;
        m->br[7] = PAL;
        m->gr_static[9] = CALLER + 0x30;   /* a static caller's return address */
        for (unsigned i = 0; i < 100 && m->ip != CALLER + 0x40; i++)
            merced_step(m);
        CHECK(m->ip == CALLER + 0x40);
        CHECK(m->gr_static[15] == (uint64_t)(0x55 + stacked));   /* its own frame */
        merced_destroy(m);
    }

    free(ram);
    printf("gemu_efi_cpu: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
