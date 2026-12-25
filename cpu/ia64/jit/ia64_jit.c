/*
 * Merced dynamic binary translator (-accel jit): IA-64 guest code to host
 * code through the host-neutral interface in jit/jit_backend.h.  Nothing in
 * this file knows the host; jit/jit_backend_<host>.c does.
 *
 * This file is #included by merced.c (it needs the interpreter's static
 * internals) and is not compiled on its own.
 *
 * ── Model ────────────────────────────────────────────────────────────────
 * A translated block (MercedJitBlock) starts at any slot IP and covers up
 * to MJ_MAX_BUNDLES consecutive bundles of one 4 KiB page.  Each slot is
 * translated one of three ways:
 *
 *   - nop:     nothing at all;
 *   - native:  inline host code for the common integer ops (A-unit ALU and
 *              compares, zxt/sxt, movl), plain loads and stores through a
 *              host TLB, and IP-relative br.cond/br.cloop;
 *   - helper:  a call to mj_slot(), which runs the slot through fast_slot(),
 *              the interpreter's own per-slot code.
 *
 * Everything the native subset doesn't cover goes through a helper, so any
 * guest code runs translated from the start, and native coverage can grow
 * one instruction at a time.
 *
 * ── Exactness ────────────────────────────────────────────────────────────
 * Translated code must leave the machine exactly as merced_step() would,
 * slot for slot (GEMU_CPI runs compare bit-for-bit against the interpreter).
 * The pieces that make that hold:
 *
 *   - Blocks are specialized on PSR.bn and CFM's rotation fields (sor and
 *     the rrb's), which fixes the physical location of every GR and
 *     predicate the block names.  The key is part of the lookup.
 *   - A block is entered only if it fits the caller's remaining slot
 *     budget, cannot cross the ITM deadline (ITC follows the instruction
 *     count unless the machine drives it), stays out of the caller's stop
 *     range, and no interrupt could be delivered at any group boundary in
 *     it - otherwise the slot goes to fast_step().
 *   - While the cache-array model observes (merced_cache.h) every fetch and
 *     data access must reach it, which translated code's direct RAM access
 *     and fetch-free dispatch bypass: no block is entered, and a helper
 *     slot that starts the model's observation ends the block.
 *   - Native fast paths preserve those conditions or guard the changes:
 *     enabling PSR.i with a deliverable interrupt takes the helper path.
 *     After helper slots mj_slot() re-checks the conditions (plus the
 *     block's own validity: key, code page, translation generation) and
 *     leaves the block if anything changed or the slot redirected IP.
 *   - ninsts/ITC accounting for runs of native slots is batched and flushed
 *     before each helper call and at every exit.
 *
 * ── Validity ─────────────────────────────────────────────────────────────
 * Blocks remember the physical address and the bytes they were translated
 * from.  The interpreter's per-page store generation (bumped by every store
 * to a page hashing to that slot) and its instruction-translation
 * generation (bumped by srlz.i and every interruption) are checked on
 * entry; on a mismatch the translation or the bytes are re-verified rather
 * than recompiling, since both bump far more often than code changes.
 */

#ifndef MERCED_JIT_INCLUDED
#error "merced_jit.c is included by merced.c"
#endif

#include "jit_backend.h"
#ifdef __linux__
#include <unistd.h>
#endif

/* Blocks are short and end at every branch: each entry point (branch
 * target, return address, resume after an interruption) gets its own block,
 * so a long block duplicates the code after it once per entry.  At 16
 * bundles through conditional branches NT's boot filled a 1 GiB code buffer
 * every ~20 s; 8 bundles ending at branches ran ~45% more guest code than
 * that (64 MiB) in the same time. */
#define MJ_MAX_BUNDLES 8
#define MJ_MAX_SLOTS   (MJ_MAX_BUNDLES * 3)
#define MJ_CODE_SIZE   (512u << 20)    /* address space; pages fill as used */
#define MJ_HASH_BITS   20
#define MJ_JMP_CACHE   65536        /* direct-mapped front of the hash */
#define MJ_HASH_SIZE   (1u << MJ_HASH_BITS)
#define MJ_TAIL_SIZE   65536        /* buckets of budget-shortened blocks */

typedef struct MercedJitBlock MercedJitBlock;

typedef struct {
    uint64_t ip;            /* slot IP (bundle | slot) */
    uint8_t  bundle;        /* index into tbs[] */
    uint8_t  slot;          /* 0..2 */
} MercedJitSlot;

struct MercedJitBlock {
    MercedJitBlock *hash_next, *all_next;
    uint64_t va, pa, key;
    uint32_t code_gen;      /* page_generation[] the bytes were checked at */
    uint32_t tgen;          /* translation_generation the pa was checked at */
    uint32_t n_slots;       /* 0: not translatable, always interpret */
    uint32_t n_bundles;
    JitFn code;             /* returns the number of slots executed */
    MercedTbEntry *tbs;     /* decoded bundles (also the bytes to re-verify) */
    MercedJitSlot *slots;
    bool stores;            /* has a memory-writing slot (idle detection) */
    bool code_ed;           /* ITLB.ed of this block's instruction page */
    bool fw_ip;             /* at a firmware IP: mj_gen_htlb() filters (xlate_cacheable()) */
    bool tail;              /* a prefix of the block at va, in tail_hash (mj_tail()) */
    bool dead;              /* unlinked (mj_unlink()); freed at the next flush */
    /* NULL, or MJ_MAX_SLOTS prefixes of this block by slot count, as
     * mj_tail() last found them: a shortcut past tail_hash */
    MercedJitBlock **tails;
    uint32_t pgidx;         /* tb_page_index(pa): the code_gen to check */
};

/* Host TLB entry for direct RAM access (see mj_gen_mem()). */
/* Per direction; Windows touches far more than 256 pages between context
 * switches, and a direct-mapped table that small thrashed. */
#define MJ_HTLB_SIZE 4096
/* Tag bit: the page is one firmware_identity_pa() may claim at a firmware
 * IP (the SAL window, region 4's low 4 GiB), so the entry - made at any IP
 * - doesn't apply to code at a firmware IP (xlate_cacheable()).  Blocks
 * there compare tags whole; others ignore this bit. */
#define MJ_TAG_NOT_FW 4u

typedef struct {
    uint64_t tag;           /* va page | 1 (read) or 2 (write) [| MJ_TAG_NOT_FW]; 0 = empty */
    uint64_t addend;        /* host address = va + addend */
    uint64_t pa_page;
    uint32_t ctx;           /* j->ctx at fill: the translation context */
    uint32_t slow_off;      /* always 0xFFFF: no bus-only offset (mj_htlb_fill()) */
    uint32_t pgidx;         /* tb_page_index(pa_page) */
    uint32_t sem;           /* exec_mem() lets a semaphore use the page */
    uint32_t pad[6];
} MjTlbEntry;

/* What a host TLB entry's translation depends on besides its page: the
 * PSR bits translation reads, the region registers, IVA (firmware identity
 * mappings) and the soft TLB's generation.  Each distinct context seen
 * recently has a number (mj_ctx_sync()); entries record the number current
 * when they were filled, so one compare checks them all.  Numbers are
 * never reused: equal numbers mean equal contexts. */
#define MJ_CTX_RECENT 32
typedef struct {
    uint64_t psr_key, iva, rr[8];
    uint32_t gen, id;
} MjCtx;
_Static_assert(sizeof(MjTlbEntry) == 64, "mj_gen_htlb() indexes by << 6");

typedef struct MercedJit {
    bool enabled;
    MercedTranslationCache *tc;
    MercedDirectPageFn direct_page;
    MjTlbEntry htlb[2 * MJ_HTLB_SIZE];   /* reads, then writes */
    uint32_t ctx;           /* the current translation context's number */
    uint32_t ctx_next;      /* the next number to give out */
    unsigned ctx_victim;    /* round robin over ctx_recent[] */
    MjCtx ctx_cur;          /* the context ctx stands for */
    MjCtx ctx_recent[MJ_CTX_RECENT];
    uint64_t alat_pa;       /* an inline access's physical address, for the ALAT helpers */
    uint64_t mem_host;      /* an inline load's host address across a helper call */
    /* ITC ticks per slot natively executed (mj_account()): slot_cycles, or 0
     * when the host drives the ITC.  Set by mj_run(): only the run loops
     * change either, between runs. */
    uint64_t itc_step;
    /* Block chaining (mj_gen_chain()): set by mj_run() before each entry.
     * chain_left is how many more slots may run before the caller's budget
     * or the ITM deadline.  Its decrease counts slots from completed blocks
     * in the chain; the final block's return value accounts for the rest. */
    uint32_t chain_left;
    /* How much a helper lowered chain_left to a new ITM deadline (it wrote
     * cr.itm or ar.itc): not slots run. */
    uint32_t chain_bias;
    JitBackend *be;         /* host code buffer (jit/jit_backend.h) */
    MercedJitBlock *hash[MJ_HASH_SIZE];
    /* The last block entered at each (hashed) IP: most entries hit here
     * without walking a hash chain.  Cleared with the hash. */
    MercedJitBlock *jmp_cache[MJ_JMP_CACHE];
    /* Blocks cut short to the slots left in a run (mj_tail()), by IP, key
     * and length; never in hash[] or jmp_cache[], so nothing chains in. */
    MercedJitBlock *tail_hash[MJ_TAIL_SIZE];
    MercedJitBlock *all;
    MercedStatus status;    /* set by mj_slot() when a slot halts */
    /* A flush requested while a block runs (a helper slot can reach
     * tb_flush()) frees the blocks once it has returned. */
    bool in_block, flush_pending;
    struct {
        uint64_t compiled, flushes, blocks_run, slots_jit, slots_interp;
        uint64_t helper_calls, native_slots, helper_slots, nop_slots;
        uint64_t why_is, why_irq, why_extras, why_budget, why_empty;
        uint64_t direct_slots, mem_slow, mem_fill, mem_nofill_xlate,
                 mem_nofill_page;
        uint64_t reverify_ok, reverify_fail, retranslate;
        uint64_t flush_full, code_bytes, mid_entry;
        uint64_t why_x[9];      /* is db one-shot lp tb ss pmu observe fetch */
        uint64_t comp_new, comp_pa, comp_bytes;
        /* slow-path memory slots by why the host TLB missed:
         * empty, other page, context (PSR key, rr, IVA, generation), -, -,
         * -, misaligned/NaT, ALAT (stores), page-crossing/bus offset */
        uint64_t miss[9];
        uint64_t chained;           /* block-to-block transitions in code */
        uint64_t nofill_mb[4096];   /* refused pages by pa >> 20 (low 4 GiB) */
    } stats;
    /* MERCED_JIT_STATS: compiles by block entry (hashed), to tell key
     * churn from flushes */
    struct MjCompProf { uint64_t ip, key; uint32_t n, keychanges; } *comp_prof;
    /* MERCED_JIT_STATS: helper calls by unit/major/x6, to show what to
     * translate natively next. */
    uint64_t *helper_profile;
    uint64_t *helper_sample;    /* one raw encoding (and its IP) per bucket */
    /* Idle detection (merced_idle_dirty()): counts executed blocks that may
     * write memory, interpreted slots and fetch faults. */
    uint64_t dirty;
} MercedJit;

/* A block is specialized on PSR.bn and CFM.sor (which stacked registers
 * rotate).  sof isn't part of it - at a function's entry it is the caller's
 * frame, so keying on it compiled one copy per caller; translated code
 * checks it before writing a stacked register instead (mj_gen_oof_guard()).  The rotation bases rrb.gr and
 * rrb.pr are read at run time, so a software-pipelined loop - which rotates
 * them every iteration - keeps one translation; keying on them compiled one
 * copy per rotation state (100+ for some of NT's loops).  Bases outside the
 * range rotation keeps them in (rrb.gr < sor * 8, rrb.pr < 48), which only
 * software writing CFM can produce, are keyed and compiled statically.
 * (rrb.fr only matters to FP handlers, which read CFM themselves.) */
#define MJ_CFM_FRAME_MASK  (UINT64_C(0xF) << 14)
#define MJ_CFM_RRB_MASK    ((UINT64_C(0x7F) << 18) | (UINT64_C(0x3F) << 32))
#define MJ_KEY_STATIC_RRB  (UINT64_C(1) << 62)
/* PSR.be: translated loads and stores swap bytes (mj_gen_mem()) */
#define MJ_KEY_BE          (UINT64_C(1) << 61)
#define MJ_KEY_BN          (UINT64_C(1) << 63)
#define MJ_CFM_KEY_MASK    (MJ_CFM_FRAME_MASK | MJ_CFM_RRB_MASK)

static inline uint64_t mj_key(const Merced *m) {
    uint64_t cfm = m->cfm;
    unsigned sor8 = CFM_SOR(cfm) * 8;
    bool normal = (sor8 == 0 || CFM_RRB_GR(cfm) < sor8) &&
                  CFM_RRB_PR(cfm) < 48;
    uint64_t key = (cfm & MJ_CFM_FRAME_MASK) |
                   ((m->psr & PSR_BN) ? MJ_KEY_BN : 0) |
                   ((m->psr & PSR_BE) ? MJ_KEY_BE : 0);
    if (!normal)
        key |= (cfm & MJ_CFM_RRB_MASK) | MJ_KEY_STATIC_RRB;
    return key;
}

static inline unsigned mj_hash(uint64_t ip, uint64_t key) {
    uint64_t h = (ip ^ (key * UINT64_C(0x9E3779B97F4A7C15))) *
                 UINT64_C(0xFF51AFD7ED558CCD);
    return (unsigned)(h >> (64 - MJ_HASH_BITS));
}

/* Slot IPs differ in the low four bits (slot) and the bundle address. */
static inline unsigned mj_tail_index(uint64_t ip, uint64_t key, unsigned n) {
    return mj_hash(ip ^ ((uint64_t)n << 52), key) & (MJ_TAIL_SIZE - 1);
}

static inline unsigned mj_jmp_index(uint64_t ip) {
    /* multiplicative: an XOR of shifted IPs maps many pairs of addresses
     * within one image to the same entry */
    return (unsigned)((ip * UINT64_C(0x9E3779B97F4A7C15)) >> 40) & (MJ_JMP_CACHE - 1);
}

static inline MercedJit *mj_of(Merced *m) {
    MercedTranslationCache *tc = m->translation_cache;
    return tc ? tc->jit : NULL;
}

static bool mj_stats_on;

static void mj_free_blocks(MercedJit *j) {
    MercedJitBlock *b = j->all;
    while (b) {
        MercedJitBlock *next = b->all_next;
        free(b->tails);
        free(b);
        b = next;
    }
    j->all = NULL;
    memset(j->hash, 0, sizeof(j->hash));
    memset(j->jmp_cache, 0, sizeof(j->jmp_cache));
    memset(j->tail_hash, 0, sizeof(j->tail_hash));
}

/* Drop every translation (code buffer full, or tb_flush()). */
static void mj_flush(MercedJit *j) {
    if (!j) return;
    memset(j->htlb, 0, sizeof(j->htlb));
    if (j->in_block) {
        /* tb_flush() reset the generations the running block checks after
         * each helper, so it leaves at the next one */
        j->flush_pending = true;
        return;
    }
    j->flush_pending = false;
    mj_free_blocks(j);
    if (j->be)
        jit_backend_reset(j->be);
    j->stats.flushes++;
}

static MercedJit *mj_stats_jit;
static void mj_print_stats(void);

static void mj_destroy(MercedJit *j) {
    if (!j) return;
    if (j == mj_stats_jit) {
        mj_print_stats();
        mj_stats_jit = NULL;
    }
    free(j->helper_profile);
    free(j->helper_sample);
    mj_free_blocks(j);
    jit_backend_free(j->be);
    free(j);
}

/* ── interrupt / timer conditions ─────────────────────────────────────── */

/* Are any maskable sources deliverable if PSR.i is enabled? */
static bool mj_maskable_irq(Merced *m) {
    if (!(m->psr & PSR_IC))
        return false;
    if (ext_highest_unmasked(m) >= 0)
        return true;
    return m->timer_pending && !(m->cr[CR_ITV] & (1ull << 16)) &&
           interrupt_unmasked(m, (uint8_t)m->cr[CR_ITV]);
}

/* Could merced_step() deliver an interruption at a group boundary in the
 * current state?  (fast_step()'s conditions without the group_start test.)
 * While IVA is 0, ami_ivt_handoff_pending() depends on the IP, which moves
 * through a block - leave any pending interrupt to the interpreter then. */
static bool mj_irq_blocks(Merced *m) {
    if (!(m->ext_pending_count || m->timer_pending ||
          (m->msr[MSR_PMI_LATCH] & PMI_VECTORS)))
        return false;
    if (m->cr[CR_IVA] == 0)
        return true;
    if (pmi_deliverable(m))
        return true;
    if (!(m->psr & PSR_I))
        return false;
    return mj_maskable_irq(m);
}

/* Pure query for ssm PSR.i: its pending sources may all be masked. */
static uintptr_t mj_irq_on_enable(Merced *m, uintptr_t unused1, uintptr_t unused2) {
    (void)unused1;
    (void)unused2;
    return mj_maskable_irq(m);
}

/* Would charging `slots` more slots to the ITC cross cr.itm (latching the
 * timer, which itc_advance() checks per slot and batched accounting
 * doesn't)? */
static bool mj_timer_in_window(const Merced *m, uint64_t slots) {
    if (m->external_itc)
        return false;
    uint64_t deadline = m->cr[CR_ITM];
    uint64_t itc = m->ar[AR_ITC];
    if (deadline == 0 || (int64_t)(itc - deadline) >= 0)
        return false;
    return (int64_t)(itc + slots * m->slot_cycles - deadline) >= 0;
}

static void mj_htlb_fill(Merced *m, MercedJit *j, uint64_t va, bool write);
static void mj_htlb_fill_kind(Merced *m, MercedJit *j, uint64_t va, uint64_t isr);
static void mj_htlb_flush(MercedJit *j);

static void mj_ctx_switch(Merced *m, MercedJit *j) {
    MjCtx c;
    c.psr_key = m->psr & XLATE_PSR_KEY;
    c.iva = m->cr[CR_IVA];
    memcpy(c.rr, m->rr, sizeof(c.rr));
    c.gen = j->tc->xlate_generation;
    for (unsigned k = 0; k < MJ_CTX_RECENT; k++) {
        MjCtx *r = &j->ctx_recent[k];
        if (r->id && r->psr_key == c.psr_key && r->iva == c.iva &&
            r->gen == c.gen && !memcmp(r->rr, c.rr, sizeof(c.rr))) {
            j->ctx_cur = *r;
            j->ctx = r->id;
            return;
        }
    }
    if (j->ctx_next == 0 || j->ctx_next == UINT32_MAX) {
        /* first use, or the numbers ran out: no entry may keep an old one */
        mj_htlb_flush(j);
        memset(j->ctx_recent, 0, sizeof(j->ctx_recent));
        j->ctx_next = 1;
    }
    c.id = j->ctx_next++;
    j->ctx_recent[j->ctx_victim++ % MJ_CTX_RECENT] = c;
    j->ctx_cur = c;
    j->ctx = c.id;
}

/* Bring j->ctx up to date with the CPU.  Translated code compares entries
 * against j->ctx, so this runs before a block is entered, after a helper
 * that continues in translated code (a slot run through fast_slot() may
 * write PSR, a region register, IVA or the TLB) and before a fill.  Native
 * code changes none of these (its only PSR write is PSR.i). */
static inline void mj_ctx_sync(Merced *m, MercedJit *j) {
    const MjCtx *c = &j->ctx_cur;
    if (j->ctx && c->psr_key == (m->psr & XLATE_PSR_KEY) &&
        c->iva == m->cr[CR_IVA] && c->gen == j->tc->xlate_generation &&
        !memcmp(c->rr, m->rr, sizeof(c->rr)))
        return;
    mj_ctx_switch(m, j);
}

/* ── interpreted slots inside a translated block ──────────────────────── */

/* While any of these holds, fast_slot() does per-slot work translated code
 * doesn't reproduce (one-shot PSR bits, single-step / taken-branch /
 * lower-privilege traps, performance counting, the cache-array model), or
 * fast_step() would hand the slot to merced_step() (IA-32, debug
 * registers, uncached fetch).  No block is entered then, and a slot that
 * brings one about ends its block. */
static inline bool mj_extras(const Merced *m) {
    /* (PSR.be is in the block key instead: HP-UX runs big-endian) */
    return (m->psr & (PSR_IS | PSR_ONE_SHOT | PSR_LP | PSR_TB | PSR_SS)) ||
           debug_active(m) ||
           pmu_count_on || m->cache.observe || fetch_uncached(m);
}

/* What mj_gen_mem() does with a memory slot.  FOP_LD / FOP_ST come
 * decoded; exec_mem()'s speculative, advanced and check loads (ld.s,
 * ld.a, ld.sa, ld.c.clr, ld.c.nc, ld.c.clr.acq) are decoded here from the
 * raw slot the same way exec_mem() reads them. */
enum { MJM_PLAIN, MJM_SPEC, MJM_ADV, MJM_SPEC_ADV, MJM_CHECK,
       MJM_SEM,                         /* cmpxchg, xchg, fetchadd (M16) */
       MJM_FP_SPILL, MJM_FP_FILL };    /* stf.spill / ldf.fill: FR, 16 bytes */
typedef struct {
    bool store;
    unsigned x;             /* size | LDST_INC_* as tb->x */
    int64_t imm;
    unsigned kind;          /* MJM_* */
    bool clear, set;        /* MJM_CHECK: alat_check() clear, alat_set() on miss */
} MjMem;

static bool mj_mem_desc(const MercedTbEntry *tb, unsigned s, MjMem *d) {
    memset(d, 0, sizeof(*d));
    if (tb->op[s] == FOP_LD || tb->op[s] == FOP_ST) {
        d->store = tb->op[s] == FOP_ST;
        d->x = tb->x[s];
        d->imm = tb->imm[s];
        return true;
    }
    if (tb->kind[s] != SLOT_EXEC || bundle_units[tb->tmpl][s] != 'M')
        return false;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4);
    unsigned x6 = (unsigned)bits(raw, 30, 6);
    unsigned mbit = (unsigned)bits(raw, 36, 1);
    if (major == 6 || major == 7) {             /* stf.spill / ldf.fill */
        if (major == 6 && bits(raw, 27, 1)) return false;  /* setf, ldfp */
        if (x6 != 0x3B && x6 != 0x1B) return false;
        d->kind = x6 == 0x3B ? MJM_FP_SPILL : MJM_FP_FILL;
        d->store = x6 == 0x3B;
        d->x = 0;          /* always 16 bytes; LDST_SIZE can't hold 16 (0x10 is LDST_INC_IMM) */
        if (major == 7) {
            d->x |= LDST_INC_IMM;
            d->imm = sext((bits(raw, 36, 1) << 8) | (bits(raw, 27, 1) << 7) |
                          (d->store ? bits(raw, 6, 7) : bits(raw, 13, 7)), 9);
        } else if (mbit) {
            d->x |= LDST_INC_REG;
        }
        return true;
    }
    if (major != 4 && major != 5) return false;
    if (major == 4 && bits(raw, 27, 1)) {
        /* exec_mem()'s M16 semaphores; it decodes x = 3 with x6 <= 3 as
         * the M21 check loads first */
        if (mbit || (bits(raw, 27, 2) == 3 && x6 <= 3) ||
            !(x6 <= 0x0B || x6 == 0x12 || x6 == 0x13 || x6 == 0x16 || x6 == 0x17))
            return false;                       /* getf, M21 */
        d->kind = MJM_SEM;
        d->store = true;
        d->x = 1u << (x6 & 3);
        return true;
    }
    if (x6 >= 0x04 && x6 <= 0x0F) {
        static const uint8_t kinds[3] = { MJM_SPEC, MJM_ADV, MJM_SPEC_ADV };
        d->kind = kinds[(x6 >> 2) - 1];
    } else if (x6 >= 0x20 && x6 <= 0x2B) {
        d->kind = MJM_CHECK;
        d->clear = x6 <= 0x23;
        d->set = x6 >= 0x28;
    } else {
        return false;
    }
    d->x = 1u << (x6 & 3);
    if (major == 5) {
        d->x |= LDST_INC_IMM;
        d->imm = sext((bits(raw, 36, 1) << 8) | (bits(raw, 27, 1) << 7) |
                      bits(raw, 13, 7), 9);
    } else if (mbit) {
        d->x |= LDST_INC_REG;
    }
    return true;
}

static MercedJitBlock *mj_chain_dynamic(Merced *m, MercedJit *j,
                                        MercedTranslationCache *tc,
                                        unsigned k, bool native);
static uint32_t mj_chain_left(const Merced *m, unsigned budget);

/* A helper slot i that ran ends its block: continue in the block at the new
 * IP when mj_chain_dynamic() admits it (its host code), else 1 - leave. */
static uintptr_t mj_slot_leave(Merced *m, MercedJit *j,
                               MercedTranslationCache *tc, unsigned i) {
    MercedJitBlock *next = mj_chain_dynamic(m, j, tc, i + 1, false);
    return next ? (uintptr_t)next->code : 1;
}

/* Block slot `i` through fast_slot(), the interpreter's own per-slot code.
 * Returns 0 to continue with the next slot, 1 to leave the block (the slot
 * halted, or it redirected IP or changed something the rest of the block
 * was translated or admitted under and no block at the new IP may run now)
 * or the host code of the block to continue in (mj_slot_leave()).  With
 * `fill`, a plain load or store that completed refills the host TLB for
 * its page. */
static inline uintptr_t mj_slot_common(Merced *m, MercedJitBlock *b,
                                      unsigned i, bool fill) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc->jit;
    const MercedJitSlot *js = &b->slots[i];
    const MercedTbEntry *tb = &b->tbs[js->bundle];
    unsigned slot = js->slot;
    uint64_t bundle_va = js->ip & ~UINT64_C(0xF);

    j->stats.helper_calls++;
    if (j->helper_profile) {
        bool x = tb->kind[slot] == SLOT_X;
        uint64_t raw = x ? tb->slots[2] : tb->slots[slot];
        unsigned u = x ? 4 :
                     (unsigned)(bundle_units[tb->tmpl][slot] == 'M' ? 0 :
                                bundle_units[tb->tmpl][slot] == 'I' ? 1 :
                                bundle_units[tb->tmpl][slot] == 'B' ? 2 : 3);
        unsigned x6 = (unsigned)(u == 0 ? bits(raw, 30, 6) : bits(raw, 27, 6));
        unsigned bucket = (u << 10) | ((unsigned)bits(raw, 37, 4) << 6) | x6;
        if (!j->helper_profile[bucket]++) {
            j->helper_sample[2 * bucket] = raw;
            j->helper_sample[2 * bucket + 1] = js->ip;
        }
    }
    uint64_t va = fill ? gr_read(m, tb->a3[slot], NULL) : 0;
    if (fill) {
        j->stats.mem_slow++;
        if (mj_stats_on) {
            bool w = tb->op[slot] == FOP_ST;
            unsigned size = tb->x[slot] & LDST_SIZE;
            const MjTlbEntry *e = &j->htlb[((va >> 12) & (MJ_HTLB_SIZE - 1)) +
                                           (w ? MJ_HTLB_SIZE : 0)];
            uint8_t nat = 0;
            gr_read(m, tb->a3[slot], &nat);
            unsigned why;
            if (nat || (size > 1 && (va & (size - 1)))) why = 6;
            else if (w && m->alat_valid_mask) why = 7;
            else if (!e->tag) why = 0;
            else if (e->tag != ((va & ~UINT64_C(0xFFF)) | (w ? 2 : 1))) why = 1;
            else if (e->ctx != j->ctx) why = 2;
            else why = 8;
            j->stats.miss[why]++;
        }
    }
    uint64_t faults = m->nfaults;
    m->ip = js->ip;
    bool redirected = false;
    MercedStatus st = fast_slot(m, tb, slot, bundle_va, &redirected);
    if (st != MERCED_OK) {
        j->status = st;
        return 1;
    }
    /* The chain may not cross an ITM deadline the slot moved closer: its
     * budget counts from this block's first slot. */
    uint64_t lim = (uint64_t)mj_chain_left(m, UINT32_MAX) + i + 1;
    if (lim < j->chain_left) {
        j->chain_bias += j->chain_left - (uint32_t)lim;
        j->chain_left = (uint32_t)lim;
    }
    if (redirected)
        return mj_slot_leave(m, j, tc, i);
    if (fill && m->nfaults == faults) {
        MjMem d = {0};                          /* lfetch.fault: a read */
        mj_mem_desc(tb, slot, &d);
        if (d.kind == MJM_SEM) mj_htlb_fill_kind(m, j, va, ISR_R | ISR_W);
        else mj_htlb_fill(m, j, va, d.store);
    }
    if (i + 1 == b->n_slots)
        return mj_slot_leave(m, j, tc, i);

    /* Is the rest of the block still admissible? */
    tgen_update(m, tc);
    if (tc->exit_request || j->flush_pending || mj_extras(m) ||
        mj_key(m) != b->key ||
        tc->tgen_r[b->va >> 61] != b->tgen ||
        tc->page_generation[tb_page_index(b->pa)] != b->code_gen ||
        mj_irq_blocks(m) ||
        mj_timer_in_window(m, b->n_slots - (i + 1)))
        return mj_slot_leave(m, j, tc, i);
    mj_ctx_sync(m, j);
    return 0;
}

static uintptr_t mj_slot(Merced *m, MercedJitBlock *b, unsigned i) {
    return mj_slot_common(m, b, i, false);
}

/* An F-unit slot.  Floating-point instructions touch only FRs, predicates
 * (fcmp, fclass) and FPSR status - nothing a block is admitted under - and
 * leave the block only by faulting or branching (fchkf), which redirect.
 * So none of mj_slot_common()'s re-checks can fire after one. */
static uintptr_t mj_slot_fp(Merced *m, MercedJitBlock *b, unsigned i) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc->jit;
    const MercedJitSlot *js = &b->slots[i];
    const MercedTbEntry *tb = &b->tbs[js->bundle];
    j->stats.helper_calls++;
    if (j->helper_profile) {
        uint64_t raw = tb->slots[js->slot];
        j->helper_profile[(3u << 10) | ((unsigned)bits(raw, 37, 4) << 6) |
                          (unsigned)bits(raw, 27, 6)]++;
    }
    m->ip = js->ip;
    bool redirected = false;
    MercedStatus st = fast_slot(m, tb, js->slot, js->ip & ~UINT64_C(0xF),
                                &redirected);
    if (st != MERCED_OK) {
        j->status = st;
        return 1;
    }
    return redirected || i + 1 == b->n_slots ? mj_slot_leave(m, j, tc, i) : 0;
}

static bool mj_sal_shim_bundle(uint64_t bva);

/* After a taken branch run by a helper: the block translated at the new IP,
 * if it may run now, with the commit mj_gen_chain() makes (k: the slots the
 * leaving block ran).  The leaving block's other entry conditions still
 * hold (its slots change none of them); a branch can change only the IP,
 * CFM (so the key) and, for br.ret, PSR.cpl, which no condition reads.
 * The native call/resident-return helpers cannot fault or change interrupt
 * admission; the chain budget prevents a timer crossing.  fast_slot() can
 * also redirect on a fault, so its path must re-check those conditions. */
static MercedJitBlock *mj_chain_dynamic(Merced *m, MercedJit *j,
                                        MercedTranslationCache *tc,
                                        unsigned k, bool native) {
    uint64_t ip = m->ip;
    mj_ctx_sync(m, j);
    if (tc->exit_request || j->flush_pending || (ip & 0xF) > 2 ||
        (!native && (mj_extras(m) || mj_irq_blocks(m))) ||
        mj_sal_shim_bundle(ip & ~UINT64_C(0xF)))
        return NULL;
    uint64_t key = mj_key(m);
    MercedJitBlock **jc = &j->jmp_cache[mj_jmp_index(ip)];
    MercedJitBlock *blk = *jc;
    if (!blk || blk->va != ip || blk->key != key) {
        blk = j->hash[mj_hash(ip, key)];
        while (blk && !(blk->va == ip && blk->key == key))
            blk = blk->hash_next;
        if (!blk) return NULL;
        *jc = blk;
    }
    tgen_update(m, tc);                 /* a br.ret may have lowered the privilege */
    /* A helper may have moved the timer deadline (cr.itm, ar.itc) since
     * chain_left was set. */
    if (!native && blk->n_slots && mj_timer_in_window(m, blk->n_slots))
        return NULL;
    if (!blk->n_slots || (uint64_t)blk->n_slots + k > j->chain_left ||
        blk->tgen != tc->tgen_r[ip >> 61] ||
        blk->code_gen != tc->page_generation[blk->pgidx])
        return NULL;
    j->chain_left -= k;
    j->dirty += blk->stores;
    tc->fetch_ed = blk->code_ed;
    j->stats.chained++;
    return blk;
}

/* br.ret, an indirect br.call or br through fast_slot(), as mj_slot() runs
 * it.  Returns 0 to go on in the block, 1 to leave it, or the host code of
 * the target's block to continue in, so returns and indirect calls don't
 * each go back through mj_run()'s lookup. */
static uintptr_t mj_slot_branch(Merced *m, MercedJitBlock *b, unsigned i) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc->jit;
    const MercedJitSlot *js = &b->slots[i];
    const MercedTbEntry *tb = &b->tbs[js->bundle];
    j->stats.helper_calls++;
    if (j->helper_profile) {
        uint64_t raw = tb->slots[js->slot];
        unsigned bucket = (2u << 10) | ((unsigned)bits(raw, 37, 4) << 6) |
                          (unsigned)bits(raw, 27, 6);
        if (!j->helper_profile[bucket]++) {
            j->helper_sample[2 * bucket] = raw;
            j->helper_sample[2 * bucket + 1] = js->ip;
        }
    }
    m->ip = js->ip;
    bool redirected = false;
    MercedStatus st = fast_slot(m, tb, js->slot, js->ip & ~UINT64_C(0xF), &redirected);
    if (st != MERCED_OK) {
        j->status = st;
        return 1;
    }
    if (redirected) {
        MercedJitBlock *next = mj_chain_dynamic(m, j, tc, i + 1, false);
        return next ? (uintptr_t)next->code : 1;
    }
    return 1;           /* not taken: a branch ends its block anyway */
}

/* fast_slot()'s end of a taken branch slot that didn't fault (the PSR
 * conditions that would trap are excluded from translated code), then the
 * dynamic chain. */
static uintptr_t mj_branch_done(Merced *m, MercedJit *j, MercedTranslationCache *tc,
                                const MercedJitSlot *js, unsigned i) {
    m->taken = 0;
    m->ninsts++;
    if (!m->external_itc)
        itc_advance(m, m->slot_cycles);
    m->last_successful_bundle = js->ip & ~UINT64_C(0xF);
    m->group_start = 1;
    MercedJitBlock *next = mj_chain_dynamic(m, j, tc, i + 1, true);
    return next ? (uintptr_t)next->code : 1;
}

/* br.ret as exec_b() runs it, when its predicate is true and the frame
 * it returns to is resident and needs no spill (rse_fill_current_frame()
 * and rse_spill_excess() would do nothing); mj_slot_branch() otherwise. */
static uintptr_t mj_ret_fast(Merced *m, MercedJitBlock *b, unsigned i) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc->jit;
    const MercedJitSlot *js = &b->slots[i];
    const MercedTbEntry *tb = &b->tbs[js->bundle];
    uint64_t raw = tb->slots[js->slot];
    uint64_t new_cfm = m->ar[AR_PFS] & CFM_MASK;
    int64_t base = (int64_t)m->bof_total - (int64_t)CFM_SOL(new_cfm);
    if (!pr_read(m, tb->qpr[js->slot]) || base < m->rse_flushed_regs ||
        base + (int64_t)CFM_SOF(new_cfm) - m->rse_flushed_regs > MERCED_N_STACKED)
        return mj_slot_branch(m, b, i);
    j->stats.helper_calls++;
    m->ip = js->ip;
    m->slot_stop_after = tb->stop[js->slot];
    do_ret(m, m->br[bits(raw, 13, 3)] & ~UINT64_C(0xF));
    return mj_branch_done(m, j, tc, js, i);
}

/* br.call b1 = b2 (B4: nothing to fault). */
static uintptr_t mj_icall_fast(Merced *m, MercedJitBlock *b, unsigned i) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc->jit;
    const MercedJitSlot *js = &b->slots[i];
    const MercedTbEntry *tb = &b->tbs[js->bundle];
    uint64_t raw = tb->slots[js->slot];
    if (!pr_read(m, tb->qpr[js->slot]))
        return mj_slot_branch(m, b, i);
    j->stats.helper_calls++;
    m->ip = js->ip;
    m->slot_stop_after = tb->stop[js->slot];
    do_call(m, (unsigned)bits(raw, 6, 3), m->br[bits(raw, 13, 3)] & ~UINT64_C(0xF));
    return mj_branch_done(m, j, tc, js, i);
}

/* br b2 (B4, btype 0: nothing to fault): exec_b()'s IP change. */
static uintptr_t mj_ibr_fast(Merced *m, MercedJitBlock *b, unsigned i) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc->jit;
    const MercedJitSlot *js = &b->slots[i];
    const MercedTbEntry *tb = &b->tbs[js->bundle];
    uint64_t raw = tb->slots[js->slot];
    if (!pr_read(m, tb->qpr[js->slot]))
        return mj_slot_branch(m, b, i);
    j->stats.helper_calls++;
    m->slot_stop_after = tb->stop[js->slot];
    m->ip = m->br[bits(raw, 13, 3)] & ~UINT64_C(0xF);
    return mj_branch_done(m, j, tc, js, i);
}

static uintptr_t mj_slot_fill(Merced *m, MercedJitBlock *b, unsigned i) {
    return mj_slot_common(m, b, i, true);
}

/* ── code generation ──────────────────────────────────────────────────── */

/* All host code is emitted through jit/jit_backend.h; nothing below knows
 * the host.  Virtual registers by role:
 *   T0/T1  a GR value and its NaT        T2/T3  a second value and NaT
 *   T4/T5  scratch for GR and predicate access (mj_gr_write() clobbers both,
 *          mj_gr_read() clobbers T5)
 *   S0/S1  values that live across a host TLB probe or a call */

#define MOFF(field) ((int32_t)offsetof(Merced, field))

typedef struct {
    unsigned sof_checked;       /* lower bound proved on every continuing path */
    uint64_t nat_clear[2];      /* logical GRs proved non-NaT, local to this block */
    uint64_t dirty_gr[2];       /* stacked writes already marked dirty */
    unsigned dirty_min;        /* proved rse_flushed_regs <= bof_total + this */
} MJFacts;

typedef struct {
    JitBackend *b;
    MercedJit *j;
    uint64_t key;               /* the block's key: a chained-to block's too */
    bool bn;
    unsigned sor8, rrb_gr, rrb_pr, sof;
    bool dyn_rrb;               /* rotation bases read from CFM at run time */
    bool fw_ip;                 /* the block's MercedJitBlock.fw_ip */
    MJFacts facts;
    unsigned qp;               /* current slot's qualifying predicate */
    unsigned pending;           /* native slots not yet charged to ninsts */
    uint8_t last_stop;          /* stop bit of the slot being translated */
} MJGen;

static void mj_forget_facts(MJGen *g) {
    g->facts = (MJFacts){ .nat_clear = {1, 0}, .dirty_min = MERCED_RSE_CAPACITY };
}

static bool mj_nat_clear(const MJGen *g, unsigned r) {
    return (g->facts.nat_clear[r / 64] >> (r % 64)) & 1;
}

static void mj_forget_nat(MJGen *g, unsigned r) {
    if (r) g->facts.nat_clear[r / 64] &= ~(UINT64_C(1) << (r % 64));
}

static unsigned mj_stacked_index(const MJGen *g, unsigned r) {
    unsigned idx = r - 32;
    if (g->sor8 && idx < g->sor8)
        idx = (idx + g->rrb_gr) % g->sor8;
    return idx;
}

/* Does stacked register r rotate under run-time rrb.gr? */
static bool mj_gr_dyn(const MJGen *g, unsigned r) {
    return g->dyn_rrb && g->sor8 && r - 32 < g->sor8;
}

/* d = the logical (rotated) stacked index of r, stacked_phys() before the
 * bof: idx + rrb.gr, wrapped once (both are below sor * 8 here). */
static void mj_stacked_logical(MJGen *g, unsigned r, JitReg d) {
    JitBackend *b = g->b;
    if (!mj_gr_dyn(g, r)) {
        jit_movi(b, d, mj_stacked_index(g, r));
        return;
    }
    JitLabel inrange = jit_label(b);
    jit_ld_env(b, d, MOFF(cfm), 8);
    jit_shri(b, d, d, 18);
    jit_opi(b, JIT_AND, d, d, 0x7F);
    jit_opi(b, JIT_ADD, d, d, r - 32);
    jit_bri(b, JIT_LTU, d, g->sor8, 64, inrange);
    jit_opi(b, JIT_SUB, d, d, g->sor8);
    jit_bind(b, inrange);
}

/* T5 = physical gr_stack index of stacked register r. */
static void mj_stacked_phys(MJGen *g, unsigned r) {
    JitBackend *b = g->b;
    if (mj_gr_dyn(g, r)) {
        mj_stacked_logical(g, r, JIT_T5);
        jit_ld_env(b, JIT_T4, MOFF(bof), 4);  /* NB: callers allow T4 too */
        jit_op(b, JIT_ADD, JIT_T5, JIT_T5, JIT_T4);
    } else {
        jit_ld_env(b, JIT_T5, MOFF(bof), 4);
        jit_opi(b, JIT_ADD, JIT_T5, JIT_T5, (int64_t)mj_stacked_index(g, r));
    }
    jit_opi(b, JIT_AND, JIT_T5, JIT_T5, MERCED_RSE_CAPACITY - 1);
}

/* val = GR[r]; nat (unless JIT_NREGS) = its NaT bit.  Clobbers T5, and T4
 * for a rotating register. */
static void mj_gr_read(MJGen *g, unsigned r, JitReg val, JitReg nat) {
    JitBackend *b = g->b;
    bool zero_nat = nat != JIT_NREGS && mj_nat_clear(g, r);
    bool want_nat = nat != JIT_NREGS && !zero_nat;
    if (r == 0) {
        jit_movi(b, val, 0);
        if (want_nat) jit_movi(b, nat, 0);
    } else if (r < 16 || (r < 32 && g->bn)) {
        jit_ld_env(b, val, MOFF(gr_static) + 8 * (int32_t)r, 8);
        if (want_nat) jit_ld_env(b, nat, MOFF(nat_static) + (int32_t)r, 1);
    } else if (r < 32) {
        jit_ld_env(b, val, MOFF(gr_bank0) + 8 * (int32_t)(r - 16), 8);
        if (want_nat) jit_ld_env(b, nat, MOFF(nat_bank0) + (int32_t)(r - 16), 1);
    } else {
        mj_stacked_phys(g, r);
        jit_ld_envx(b, val, MOFF(gr_stack), JIT_T5, 8, 8);
        if (want_nat) jit_ld_envx(b, nat, MOFF(nat_stack), JIT_T5, 1, 1);
    }
    if (zero_nat) jit_movi(b, nat, 0);
}

/* Native arithmetic can omit even the zero materialization and NaT OR. */
static JitReg mj_gr_read_nat(MJGen *g, unsigned r, JitReg val, JitReg nat) {
    if (mj_nat_clear(g, r)) nat = JIT_NREGS;
    mj_gr_read(g, r, val, nat);
    return nat;
}

static JitReg mj_nat_or(MJGen *g, JitReg a, JitReg b) {
    if (a == JIT_NREGS) return b;
    if (b == JIT_NREGS) return a;
    jit_op(g->b, JIT_OR, a, a, b);
    return a;
}

/* GR[r] = val, NaT = nat (JIT_NREGS for 0).  gr_write_inl()'s sequence,
 * including the RSE dirty-boundary update.  Clobbers T4, T5. */
static void mj_gr_write(MJGen *g, unsigned r, JitReg val, JitReg nat) {
    JitBackend *b = g->b;
    if (r == 0)
        return;
    bool write_nat = nat != JIT_NREGS || !mj_nat_clear(g, r);
    /* A conditional clear establishes no new fact at its merge. Unknown
     * writes invalidate the fact even when the predicate could be false. */
    if (nat != JIT_NREGS) mj_forget_nat(g, r);
    else if (!g->qp) g->facts.nat_clear[r / 64] |= UINT64_C(1) << (r % 64);
    if (r < 32) {
        bool st = r < 16 || g->bn;
        int32_t voff = st ? MOFF(gr_static) + 8 * (int32_t)r
                          : MOFF(gr_bank0) + 8 * (int32_t)(r - 16);
        int32_t noff = st ? MOFF(nat_static) + (int32_t)r
                          : MOFF(nat_bank0) + (int32_t)(r - 16);
        jit_st_env(b, voff, val, 8);
        if (nat != JIT_NREGS) jit_st_env(b, noff, nat, 1);
        else if (write_nat)   jit_st_envi(b, noff, 0, 1);
        return;
    }
    /* T4 = logical index, T5 = physical */
    mj_stacked_logical(g, r, JIT_T4);
    jit_ld_env(b, JIT_T5, MOFF(bof), 4);
    jit_op(b, JIT_ADD, JIT_T5, JIT_T5, JIT_T4);
    jit_opi(b, JIT_AND, JIT_T5, JIT_T5, MERCED_RSE_CAPACITY - 1);
    jit_st_envx(b, MOFF(gr_stack), JIT_T5, 8, val, 8);
    if (nat != JIT_NREGS) jit_st_envx(b, MOFF(nat_stack), JIT_T5, 1, nat, 1);
    else if (write_nat)   jit_st_envxi(b, MOFF(nat_stack), JIT_T5, 1, 0, 1);
    /* Stacked writes only lower the dirty boundary. An earlier guaranteed
     * write covers this register, and every higher fixed logical index,
     * until a helper or allocation invalidates the frame facts. */
    uint64_t bit = UINT64_C(1) << (r % 64);
    bool fixed = !mj_gr_dyn(g, r);
    unsigned idx = mj_stacked_index(g, r);
    if ((g->facts.dirty_gr[r / 64] & bit) || (fixed && idx >= g->facts.dirty_min))
        return;
    if (!g->qp) {
        g->facts.dirty_gr[r / 64] |= bit;
        if (fixed && idx < g->facts.dirty_min) g->facts.dirty_min = idx;
    }
    /* if (bof_total + logical < rse_flushed_regs) rse_flushed_regs = ...; */
    JitLabel skip = jit_label(b);
    jit_ld_env(b, JIT_T5, MOFF(bof_total), 8);
    jit_op(b, JIT_ADD, JIT_T4, JIT_T4, JIT_T5);
    jit_ld_env(b, JIT_T5, MOFF(rse_flushed_regs), 8);
    jit_br(b, JIT_GE, JIT_T4, JIT_T5, 64, skip);
    jit_st_env(b, MOFF(rse_flushed_regs), JIT_T4, 8);
    jit_bind(b, skip);
}

/* d = the PR bit holding predicate p: 16 + (p - 16 + rrb.pr) mod 48 for a
 * rotating predicate, read from CFM at run time unless the block is static
 * (both terms are below 48, so one wrap suffices). */
static unsigned mj_pr_bit(const MJGen *g, unsigned p) {
    if (p < 16) return p;
    return 16 + ((p - 16 + g->rrb_pr) % 48);
}

static void mj_pr_bitreg(MJGen *g, unsigned p, JitReg d) {
    JitBackend *b = g->b;
    if (p < 16 || !g->dyn_rrb) {
        jit_movi(b, d, mj_pr_bit(g, p));
        return;
    }
    JitLabel inrange = jit_label(b);
    jit_ld_env(b, d, MOFF(cfm), 8);
    jit_shri(b, d, d, 32);
    jit_opi(b, JIT_AND, d, d, 0x3F);
    jit_opi(b, JIT_ADD, d, d, p - 16);
    jit_bri(b, JIT_LTU, d, 48, 64, inrange);
    jit_opi(b, JIT_SUB, d, d, 48);
    jit_bind(b, inrange);
    jit_opi(b, JIT_ADD, d, d, 16);
}

/* Go to `l` when predicate p is false.  Clobbers T4, T5. */
static void mj_br_pred_false(MJGen *g, unsigned p, JitLabel l) {
    jit_ld_env(g->b, JIT_T4, MOFF(pr), 8);
    if (p < 16 || !g->dyn_rrb) {
        jit_brbit(g->b, JIT_T4, mj_pr_bit(g, p), false, l);
    } else {
        mj_pr_bitreg(g, p, JIT_T5);
        jit_brbitr(g->b, JIT_T4, JIT_T5, false, l);
    }
}

/* A label the slot jumps to when its qualifying predicate is false, or -1
 * for p0.  Clobbers T4, T5. */
static JitLabel mj_skip_unless_qp(MJGen *g, unsigned qp) {
    if (qp == 0) return -1;
    JitLabel skip = jit_label(g->b);
    mj_br_pred_false(g, qp, skip);
    return skip;
}

static void mj_end_skip(MJGen *g, JitLabel skip) {
    if (skip >= 0) jit_bind(g->b, skip);
}

/* PR[p] = register src (0/1), optionally inverted.  Clobbers T4, T5. */
static void mj_pr_write_reg(MJGen *g, unsigned p, JitReg src, bool invert) {
    if (p == 0) return;
    JitBackend *b = g->b;
    JitLabel done = jit_label(b);
    jit_ld_env(b, JIT_T4, MOFF(pr), 8);
    mj_pr_bitreg(g, p, JIT_T5);
    jit_bitclr(b, JIT_T4, JIT_T5);
    jit_bri(b, invert ? JIT_NE : JIT_EQ, src, 0, 64, done);
    jit_bitset(b, JIT_T4, JIT_T5);
    jit_bind(b, done);
    jit_st_env(b, MOFF(pr), JIT_T4, 8);
}

/* PR[p1] = src, PR[p2] = !src (both inverted with invert), for a src of 0
 * or 1, in one read-modify-write of PR when both bits are known now.
 * Clobbers T4, T5. */
static void mj_pr_write_pair(MJGen *g, unsigned p1, unsigned p2, JitReg src,
                             bool invert) {
    bool fixed1 = p1 < 16 || !g->dyn_rrb, fixed2 = p2 < 16 || !g->dyn_rrb;
    if (!fixed1 || !fixed2 || (p1 == p2 && p1)) {
        mj_pr_write_reg(g, p1, src, invert);
        mj_pr_write_reg(g, p2, src, !invert);
        return;
    }
    if (!p1 && !p2) return;
    JitBackend *b = g->b;
    unsigned bit1 = mj_pr_bit(g, p1), bit2 = mj_pr_bit(g, p2);
    uint64_t mask = (p1 ? UINT64_C(1) << bit1 : 0) | (p2 ? UINT64_C(1) << bit2 : 0);
    jit_ld_env(b, JIT_T4, MOFF(pr), 8);
    jit_opi(b, JIT_ANDN, JIT_T4, JIT_T4, (int64_t)mask);
    for (unsigned k = 0; k < 2; k++) {
        unsigned p = k ? p2 : p1, bit = k ? bit2 : bit1;
        if (!p) continue;
        if (invert != (k == 1)) {
            jit_opi(b, JIT_XOR, JIT_T5, src, 1);
            jit_shli(b, JIT_T5, JIT_T5, bit);
        } else {
            jit_shli(b, JIT_T5, src, bit);
        }
        jit_op(b, JIT_OR, JIT_T4, JIT_T4, JIT_T5);
    }
    jit_st_env(b, MOFF(pr), JIT_T4, 8);
}

static void mj_pr_clear(MJGen *g, unsigned p) {
    if (p == 0) return;
    jit_ld_env(g->b, JIT_T4, MOFF(pr), 8);
    mj_pr_bitreg(g, p, JIT_T5);
    jit_bitclr(g->b, JIT_T4, JIT_T5);
    jit_st_env(g->b, MOFF(pr), JIT_T4, 8);
}

/* Charge `k` slots executed natively since the last sync point.  Clobbers
 * T4. */
static void mj_account(MJGen *g, unsigned k) {
    JitBackend *b = g->b;
    if (!k) return;
    jit_addi_env(b, MOFF(ninsts), (int32_t)k);
    /* += 0 under an external ITC */
    jit_ld_abs(b, JIT_T4, &g->j->itc_step, 8);
    if (k != 1) jit_muli(b, JIT_T4, JIT_T4, (int32_t)k);
    jit_add_env(b, MOFF(ar) + 8 * AR_ITC, JIT_T4);
    jit_add_env(b, MOFF(time_base), JIT_T4);
}

/* Leave the block after slot index `idx`, which executed natively (or after
 * an interpreted slot when native_last is false): charge pending slots, set
 * the successor state merced_step() would, return idx + 1 slots executed. */
#define BOFF(field) ((int32_t)offsetof(MercedJitBlock, field))

/* Leaving a block for a statically known IP: continue straight in the
 * block translated there, if mj_enter() would admit it now.  Nothing it
 * checks besides these can have changed since this block was entered:
 * native fast paths preserve the admission conditions (PSR.i changes are
 * guarded by mj_gen_sys()); helpers re-check them through mj_slot(). So:
 * the jump-cache entry for next_ip (its index is a constant) must be the
 * block for this IP and key, fit in chain_left with this block's `k`
 * slots, and still match the translation and code generations.  ITC
 * advances by exactly the slots run here, so chain_left's deadline holds. */
static void mj_gen_chain(MJGen *g, unsigned k, uint64_t next_ip) {
    JitBackend *b = g->b;
    MercedJit *j = g->j;
    MercedTranslationCache *tc = j->tc;
    JitLabel no = jit_label(b);
    jit_ld_abs(b, JIT_T0, &j->jmp_cache[mj_jmp_index(next_ip)], 8);
    jit_bri(b, JIT_EQ, JIT_T0, 0, 64, no);
    jit_ld(b, JIT_T1, JIT_T0, BOFF(va), 8);
    jit_movi(b, JIT_T2, next_ip);
    jit_br(b, JIT_NE, JIT_T1, JIT_T2, 64, no);
    jit_ld(b, JIT_T1, JIT_T0, BOFF(key), 8);
    jit_movi(b, JIT_T2, g->key);
    jit_br(b, JIT_NE, JIT_T1, JIT_T2, 64, no);
    /* n_slots in 1..chain_left - k */
    jit_ld(b, JIT_T1, JIT_T0, BOFF(n_slots), 4);
    jit_bri(b, JIT_EQ, JIT_T1, 0, 32, no);
    jit_opi(b, JIT_ADD, JIT_T1, JIT_T1, k);
    jit_ld_abs(b, JIT_T2, &j->chain_left, 4);
    jit_br(b, JIT_GTU, JIT_T1, JIT_T2, 64, no);
    /* translation and code generations */
    jit_ld(b, JIT_T1, JIT_T0, BOFF(tgen), 4);
    jit_ld_abs(b, JIT_T3, &tc->tgen_r[next_ip >> 61], 4);
    jit_br(b, JIT_NE, JIT_T1, JIT_T3, 32, no);
    jit_ld(b, JIT_T1, JIT_T0, BOFF(pgidx), 4);
    jit_lea_abs(b, JIT_T3, tc->page_generation);
    jit_ldx(b, JIT_T1, JIT_T3, JIT_T1, 4, 4);
    jit_ld(b, JIT_T3, JIT_T0, BOFF(code_gen), 4);
    jit_br(b, JIT_NE, JIT_T1, JIT_T3, 32, no);
    /* commit: chain_left -= k, what mj_run() does per
     * entry (idle-detection store count, the fetch's ITLB.ed), then go */
    jit_opi(b, JIT_SUB, JIT_T2, JIT_T2, k);
    jit_st_abs(b, &j->chain_left, JIT_T2, 4);
    jit_ld(b, JIT_T1, JIT_T0, BOFF(stores), 1);
    jit_add_abs(b, &j->dirty, JIT_T1);
    jit_ld(b, JIT_T1, JIT_T0, BOFF(code_ed), 1);
    jit_st_abs(b, &tc->fetch_ed, JIT_T1, 1);
    if (mj_stats_on)
        jit_addi_abs(b, &j->stats.chained, 1);
    jit_ld(b, JIT_T0, JIT_T0, BOFF(code), 8);
    jit_jmp_body(b, JIT_T0);
    jit_bind(b, no);
}

static void mj_exit(MJGen *g, unsigned idx, unsigned pending,
                    uint64_t last_bundle, bool native_last,
                    uint8_t group_start, uint64_t next_ip) {
    JitBackend *b = g->b;
    mj_account(g, pending);
    if (native_last) {
        /* merced_step() leaves the last slot's stop bit here */
        jit_st_envi(b, MOFF(slot_stop_after), g->last_stop, 1);
        jit_st_envi(b, MOFF(last_successful_bundle), (int64_t)last_bundle, 8);
        jit_st_envi(b, MOFF(group_start), group_start, 1);
        jit_st_envi(b, MOFF(ip), (int64_t)next_ip, 8);
        /* mid-bundle too: mj_enter() runs a block that starts there as
         * it is, with the state stored just above */
        mj_gen_chain(g, idx + 1, next_ip);
    }
    jit_reti(b, idx + 1);
}

/* Native forms */

static void mj_gen_alu(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    JitBackend *b = g->b;
    unsigned op = tb->op[s];
    int64_t imm = tb->imm[s];
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    JitReg nat = mj_gr_read_nat(g, tb->a3[s], JIT_T0, JIT_T1); /* b = r3 */
    JitReg nat2;
    switch (op) {
    case FOP_ADD: case FOP_SUB: case FOP_AND: case FOP_ANDCM:
    case FOP_OR: case FOP_XOR: case FOP_SHLADD:
        nat2 = mj_gr_read_nat(g, tb->a2[s], JIT_T2, JIT_T3);
        switch (op) {
        case FOP_ADD:
            jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_T2);
            if (imm) jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, imm);
            break;
        case FOP_SUB:
            jit_op(b, JIT_SUB, JIT_T0, JIT_T2, JIT_T0);
            if (imm) jit_opi(b, JIT_SUB, JIT_T0, JIT_T0, imm);
            break;
        case FOP_AND:   jit_op(b, JIT_AND, JIT_T0, JIT_T0, JIT_T2); break;
        case FOP_ANDCM: jit_op(b, JIT_ANDN, JIT_T0, JIT_T2, JIT_T0); break;
        case FOP_OR:    jit_op(b, JIT_OR, JIT_T0, JIT_T0, JIT_T2); break;
        case FOP_XOR:   jit_op(b, JIT_XOR, JIT_T0, JIT_T0, JIT_T2); break;
        default:        /* SHLADD */
            jit_shli(b, JIT_T2, JIT_T2, (unsigned)imm);
            jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_T2);
            break;
        }
        nat = mj_nat_or(g, nat, nat2);
        break;
    default:
        switch (op) {
        case FOP_ADDI:   jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, imm); break;
        case FOP_SUBI:   jit_neg(b, JIT_T0, JIT_T0);
                         jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, imm); break;
        case FOP_ANDI:   jit_opi(b, JIT_AND, JIT_T0, JIT_T0, imm); break;
        case FOP_ANDCMI: jit_not(b, JIT_T0, JIT_T0);
                         jit_opi(b, JIT_AND, JIT_T0, JIT_T0, imm); break;
        case FOP_ORI:    jit_opi(b, JIT_OR, JIT_T0, JIT_T0, imm); break;
        default:         jit_opi(b, JIT_XOR, JIT_T0, JIT_T0, imm); break;
        }
        break;
    }
    mj_gr_write(g, tb->a1[s], JIT_T0, nat);
    mj_end_skip(g, skip);
}

static void mj_gen_ext(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    static const JitExt ext[8] = {
        [0] = JIT_ZX8, [1] = JIT_ZX16, [2] = JIT_ZX32,
        [4] = JIT_SX8, [5] = JIT_SX16, [6] = JIT_SX32,
    };
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    JitReg nat = mj_gr_read_nat(g, tb->a3[s], JIT_T0, JIT_T1);
    jit_ext(g->b, ext[tb->x[s] & 7], JIT_T0, JIT_T0);
    mj_gr_write(g, tb->a1[s], JIT_T0, nat);
    mj_end_skip(g, skip);
}

/* fast_op()'s FOP_CMP: a false predicate does nothing to a normal compare
 * and clears both targets of .unc; a NaT source (true predicate) clears
 * both. */
/* PR[p1] = v1, then PR[p2] = v2.  Clobbers T4, T5. */
static void mj_pr_put2(MJGen *g, unsigned p1, bool v1, unsigned p2, bool v2) {
    JitBackend *b = g->b;
    if ((p1 >= 16 && g->dyn_rrb) || (p2 >= 16 && g->dyn_rrb)) {
        for (unsigned k = 0; k < 2; k++) {
            unsigned p = k ? p2 : p1;
            if (!p) continue;
            jit_ld_env(b, JIT_T4, MOFF(pr), 8);
            mj_pr_bitreg(g, p, JIT_T5);
            if (k ? v2 : v1) jit_bitset(b, JIT_T4, JIT_T5);
            else jit_bitclr(b, JIT_T4, JIT_T5);
            jit_st_env(b, MOFF(pr), JIT_T4, 8);
        }
        return;
    }
    uint64_t clr = 0, set = 0;
    for (unsigned k = 0; k < 2; k++) {
        unsigned p = k ? p2 : p1;
        if (!p) continue;
        uint64_t m = UINT64_C(1) << mj_pr_bit(g, p);
        if (k ? v2 : v1) { set |= m; clr &= ~m; }
        else { clr |= m; set &= ~m; }
    }
    if (!clr && !set) return;
    jit_ld_env(b, JIT_T4, MOFF(pr), 8);
    if (clr) jit_opi(b, JIT_ANDN, JIT_T4, JIT_T4, (int64_t)clr);
    if (set) jit_opi(b, JIT_OR, JIT_T4, JIT_T4, (int64_t)set);
    jit_st_env(b, MOFF(pr), JIT_T4, 8);
}

/* The parallel compares (exec_alu()'s A6 ta, A7 and A8 ta forms): .and
 * clears both targets when the relation is false or an operand is a NaT,
 * .or sets both and .or.andcm sets p1 and clears p2 when it is true. */
static void mj_gen_pcmp(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    JitBackend *b = g->b;
    uint64_t raw = tb->slots[s];
    unsigned ctype = (unsigned)bits(raw, 37, 4) - 0xC;   /* and, or, or.andcm */
    unsigned x2 = (unsigned)bits(raw, 34, 2);
    bool ta = bits(raw, 33, 1) != 0, c = bits(raw, 12, 1) != 0;
    bool imm_form = x2 >= 2, a7 = !imm_form && bits(raw, 36, 1);
    unsigned p1 = (unsigned)bits(raw, 6, 6), p2 = (unsigned)bits(raw, 27, 6);
    unsigned width = (x2 == 1 || x2 == 3) ? 32 : 64;
    JitLabel done = jit_label(b), clear = ctype == 0 ? jit_label(b) : done;

    if (tb->qpr[s]) mj_br_pred_false(g, tb->qpr[s], done);
    JitReg nreg = mj_gr_read_nat(g, tb->a3[s], JIT_T0, JIT_T1);     /* b */
    if (imm_form)
        jit_movi(b, JIT_T2, (uint64_t)sext((bits(raw, 36, 1) << 7) |
                                           bits(raw, 13, 7), 8));
    else if (a7)
        jit_movi(b, JIT_T2, 0);
    else
        nreg = mj_nat_or(g, nreg, mj_gr_read_nat(g, tb->a2[s], JIT_T2, JIT_T3));
    if (nreg != JIT_NREGS) jit_bri(b, JIT_NE, nreg, 0, 64, clear);
    JitCond cc = !a7 ? (c ? JIT_NE : JIT_EQ)
               : !ta ? (c ? JIT_LE : JIT_GT) : (c ? JIT_LT : JIT_GE);
    jit_setcond(b, cc, JIT_T3, JIT_T2, JIT_T0, width);           /* 0|a rel b */
    if (ctype == 0) {
        jit_bri(b, JIT_NE, JIT_T3, 0, 64, done);
        jit_bind(b, clear);
        mj_pr_put2(g, p1, false, p2, false);
    } else {
        jit_bri(b, JIT_EQ, JIT_T3, 0, 64, done);
        mj_pr_put2(g, p1, true, p2, ctype == 1);
    }
    jit_bind(b, done);
}

static void mj_gen_cmp(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    JitBackend *b = g->b;
    unsigned x = tb->x[s], p1 = tb->a1[s], p2 = tb->a2[s];
    unsigned qpr = tb->qpr[s];
    bool unc = (x & CMPF_UNC) != 0;
    unsigned bits = (x & CMPF_CMP4) ? 32 : 64;
    JitLabel qp_false = jit_label(b), nat = jit_label(b), done = jit_label(b);

    if (qpr)
        mj_br_pred_false(g, qpr, qp_false);
    JitReg nreg = mj_gr_read_nat(g, tb->a3[s], JIT_T0, JIT_T1); /* b */
    if (x & CMPF_IMM) {
        jit_movi(b, JIT_T2, (uint64_t)(int64_t)tb->imm[s]);   /* a */
    } else {
        nreg = mj_nat_or(g, nreg,
                        mj_gr_read_nat(g, (unsigned)tb->imm[s], JIT_T2, JIT_T3));
    }
    JitCond cc = (x & CMPF_REL) == CMPF_LT ? JIT_LT :
                 (x & CMPF_REL) == CMPF_LTU ? JIT_LTU : JIT_EQ;
    if (nreg != JIT_NREGS) jit_bri(b, JIT_NE, nreg, 0, 64, nat);
    jit_setcond(b, cc, JIT_T3, JIT_T2, JIT_T0, bits);         /* a rel b */
    mj_pr_write_pair(g, p1, p2, JIT_T3, false);
    jit_jmp(b, done);
    jit_bind(b, nat);
    if (unc) jit_bind(b, qp_false);
    mj_pr_clear(g, p1);
    mj_pr_clear(g, p2);
    jit_bind(b, done);
    if (!unc) jit_bind(b, qp_false);
}

static void mj_gen_movl(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    uint64_t raw = tb->slots[2], lraw = tb->slots[1];
    uint64_t imm = (bits(raw, 36, 1) << 63) | (lraw << 22) |
                   (bits(raw, 21, 1) << 21) | (bits(raw, 22, 5) << 16) |
                   (bits(raw, 27, 9) << 7) | bits(raw, 13, 7);
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    jit_movi(g->b, JIT_T0, imm);
    mj_gr_write(g, (unsigned)bits(raw, 6, 7), JIT_T0, JIT_NREGS);
    mj_end_skip(g, skip);
}

/* Pure I-unit operations that need no interpreter services. Keep their
 * decoding here so exec_i() remains an independent differential oracle. */
static bool mj_native_i(const MercedTbEntry *tb, unsigned s) {
    if (tb->kind[s] != SLOT_EXEC || bundle_units[tb->tmpl][s] != 'I')
        return false;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4);
    if (major == 4) return true;                    /* dep */
    if (major == 7)                                 /* shl, shr.u, shr */
        return bits(raw, 36, 1) && bits(raw, 33, 1) && !bits(raw, 32, 1) &&
               bits(raw, 34, 2) == 0 &&
               ((bits(raw, 28, 2) == 0 && bits(raw, 30, 2) == 1) ||
                (bits(raw, 30, 2) == 0 && (bits(raw, 28, 2) & 1) == 0));
    if (major == 5) {
        unsigned x2 = (unsigned)bits(raw, 34, 2);
        return x2 == 1 || x2 == 3 ||
               (x2 == 0 && bits(raw, 33, 4) == 0); /* tbit/tnat normal/unc */
    }
    if (major != 0) return false;
    unsigned x3 = (unsigned)bits(raw, 33, 3);
    unsigned x6 = (unsigned)bits(raw, 27, 6);
    return x3 == 7 ||                              /* mov b = r */
           x3 == 3 || x3 == 2 ||                   /* mov pr = r, mask; pr.rot */
           (x3 == 0 && (x6 == 0x30 || x6 == 0x31 || x6 == 0x33));
}

static void mj_gen_i(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    JitBackend *b = g->b;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4);
    unsigned r1 = tb->a1[s], r2 = tb->a2[s], r3 = tb->a3[s];
    unsigned x2 = (unsigned)bits(raw, 34, 2);
    unsigned x = (unsigned)bits(raw, 33, 1);
    if (major == 5 && x2 == 0) {                    /* tbit.z / tnat.z */
        unsigned p1 = (unsigned)bits(raw, 6, 6);
        unsigned p2 = (unsigned)bits(raw, 27, 6);
        bool unc = bits(raw, 12, 1) != 0;
        bool tnat = bits(raw, 13, 1) != 0;
        JitLabel clear = jit_label(b), done = jit_label(b);
        if (tb->qpr[s]) mj_br_pred_false(g, tb->qpr[s], unc ? clear : done);
        mj_gr_read(g, r3, JIT_T0, JIT_T1);
        if (tnat) {
            jit_mov(b, JIT_T3, JIT_T1);
        } else {
            jit_bri(b, JIT_NE, JIT_T1, 0, 64, clear);
            jit_shri(b, JIT_T3, JIT_T0, (unsigned)bits(raw, 14, 6));
            jit_opi(b, JIT_AND, JIT_T3, JIT_T3, 1);
        }
        if (tnat) {                 /* the NaT register: any non-zero */
            mj_pr_write_reg(g, p1, JIT_T3, true);
            mj_pr_write_reg(g, p2, JIT_T3, false);
        } else {
            mj_pr_write_pair(g, p1, p2, JIT_T3, true);
        }
        jit_jmp(b, done);
        jit_bind(b, clear);
        mj_pr_clear(g, p1);
        mj_pr_clear(g, p2);
        jit_bind(b, done);
        return;
    }

    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    if (major == 7) {
        /* shl r1 = r2, r3; shr(.u) r1 = r3, r2: a count above 63 empties
         * (or sign-fills) the result */
        bool shl = bits(raw, 30, 2) == 1, sar = bits(raw, 28, 2) == 2;
        JitReg nat = mj_gr_read_nat(g, shl ? r2 : r3, JIT_T0, JIT_T2);
        nat = mj_nat_or(g, nat, mj_gr_read_nat(g, shl ? r3 : r2, JIT_T1, JIT_T3));
        JitLabel ok = jit_label(b), done = jit_label(b);
        jit_bri(b, JIT_LTU, JIT_T1, 64, 64, ok);
        if (sar) jit_movi(b, JIT_T1, 63);
        else { jit_movi(b, JIT_T0, 0); jit_jmp(b, done); }
        jit_bind(b, ok);
        if (shl) jit_shlv(b, JIT_T0, JIT_T0);
        else if (sar) jit_sarv(b, JIT_T0, JIT_T0);
        else jit_shrv(b, JIT_T0, JIT_T0);
        jit_bind(b, done);
        mj_gr_write(g, r1, JIT_T0, nat);
        mj_end_skip(g, skip);
        return;
    }
    if (major == 0 && bits(raw, 33, 3) == 2) {      /* mov pr.rot = imm44 */
        uint64_t imm = (uint64_t)sext((bits(raw, 36, 1) << 27) |
                                      bits(raw, 6, 27), 28) << 16;
        jit_ld_env(b, JIT_T4, MOFF(pr), 8);
        jit_opi(b, JIT_AND, JIT_T4, JIT_T4, 0xFFFF);
        jit_opi(b, JIT_OR, JIT_T4, JIT_T4, (int64_t)imm);
        jit_st_env(b, MOFF(pr), JIT_T4, 8);
        mj_end_skip(g, skip);
        return;
    }
    if (major == 0) {
        if (bits(raw, 33, 3) == 7) {                /* mov b = r */
            mj_gr_read(g, r2, JIT_T0, JIT_NREGS);
            jit_st_env(b, MOFF(br) + 8 * (int32_t)bits(raw, 6, 3), JIT_T0, 8);
        } else {
            switch (bits(raw, 27, 6)) {
            case 0x30: jit_movi(b, JIT_T0, tb->va); break; /* mov r = ip */
            case 0x31:                            /* mov r = b */
                jit_ld_env(b, JIT_T0, MOFF(br) + 8 * (int32_t)bits(raw, 13, 3), 8);
                break;
            default:                              /* mov r = pr (physical bits) */
                jit_ld_env(b, JIT_T0, MOFF(pr), 8);
                jit_opi(b, JIT_OR, JIT_T0, JIT_T0, 1);
                break;
            }
            mj_gr_write(g, r1, JIT_T0, JIT_NREGS);
        }
    } else if (major == 5 && x2 == 1 && !x) {       /* extr / extr.u */
        unsigned pos = (unsigned)bits(raw, 14, 6);
        unsigned len = (unsigned)bits(raw, 27, 6) + 1;
        if (len > 64 - pos) len = 64 - pos;
        JitReg nat = mj_gr_read_nat(g, r3, JIT_T0, JIT_T1);
        jit_shli(b, JIT_T0, JIT_T0, 64 - pos - len);
        if (bits(raw, 13, 1)) jit_sari(b, JIT_T0, JIT_T0, 64 - len);
        else                     jit_shri(b, JIT_T0, JIT_T0, 64 - len);
        mj_gr_write(g, r1, JIT_T0, nat);
    } else if (major == 5 && x2 == 3 && !x) {       /* shrp */
        unsigned count = (unsigned)bits(raw, 27, 6);
        JitReg nat = mj_gr_read_nat(g, r3, JIT_T0, JIT_T1);
        JitReg nat2 = mj_gr_read_nat(g, r2, JIT_T2, JIT_T3);
        if (count) {
            jit_shri(b, JIT_T0, JIT_T0, count);
            jit_shli(b, JIT_T2, JIT_T2, 64 - count);
            jit_op(b, JIT_OR, JIT_T0, JIT_T0, JIT_T2);
        }
        nat = mj_nat_or(g, nat, nat2);
        mj_gr_write(g, r1, JIT_T0, nat);
    } else {                                      /* dep / dep.z */
        JitReg nat = JIT_NREGS;
        unsigned pos, len = (unsigned)bits(raw, 27, major == 4 ? 4 : 6) + 1;
        bool zero = major == 5 && x2 == 1;
        if (major == 4) {
            unsigned cpos = (unsigned)(bits(raw, 31, 2) |
                (bits(raw, 33, 1) << 2) | (bits(raw, 34, 2) << 3) |
                (bits(raw, 36, 1) << 5));
            pos = 63 - cpos;
        } else {
            pos = 63 - (unsigned)bits(raw, zero ? 20 : 14, 6);
        }
        if (major == 5 && (!zero || bits(raw, 26, 1))) {
            uint64_t imm = zero ? (uint64_t)sext((bits(raw, 36, 1) << 7) |
                                                 bits(raw, 13, 7), 8)
                                : bits(raw, 36, 1) ? UINT64_MAX : 0;
            jit_movi(b, JIT_T0, imm);
        } else {
            nat = mj_gr_read_nat(g, r2, JIT_T0, JIT_T1);
        }
        uint64_t mask = UINT64_MAX >> (64 - len);
        jit_opi(b, JIT_AND, JIT_T0, JIT_T0, (int64_t)mask);
        jit_shli(b, JIT_T0, JIT_T0, pos);
        if (!zero) {
            JitReg nat2 = mj_gr_read_nat(g, r3, JIT_T2, JIT_T3);
            jit_opi(b, JIT_AND, JIT_T2, JIT_T2, (int64_t)~(mask << pos));
            jit_op(b, JIT_OR, JIT_T0, JIT_T0, JIT_T2);
            nat = mj_nat_or(g, nat, nat2);
        }
        mj_gr_write(g, r1, JIT_T0, nat);
    }
    mj_end_skip(g, skip);
}

/* A-unit and M-unit operations HP-UX's ILP32 code runs constantly, with
 * exec_alu()/exec_mem()'s semantics: addp4 (A1 register, A4 imm14) and
 * shladdp4 (A2) - the 32-bit pointer swizzles - and the non-faulting
 * lfetch forms with a base update (M14/M15; only the update is visible). */
enum { MJ_A_NONE, MJ_A_P4, MJ_A_LFETCH, MJ_A_LFETCH_HINT, MJ_A_LFETCH_FAULT,
       MJ_A_PCMP };

static unsigned mj_native_a(const MercedTbEntry *tb, unsigned s) {
    char u = bundle_units[tb->tmpl][s];
    if (tb->kind[s] != SLOT_EXEC || (u != 'M' && u != 'I'))
        return MJ_A_NONE;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4);
    if (major == 8) {
        unsigned x2a = (unsigned)bits(raw, 34, 2), ve = (unsigned)bits(raw, 33, 1);
        unsigned x4 = (unsigned)bits(raw, 29, 4), x2b = (unsigned)bits(raw, 27, 2);
        if (x2a == 3 || (x2a == 0 && !ve && ((x4 == 2 && x2b == 0) || x4 == 6)))
            return MJ_A_P4;
        return MJ_A_NONE;
    }
    if (major >= 0xC && major <= 0xE) {     /* A6-A8 .and/.or/.or.andcm */
        bool imm_form = bits(raw, 34, 2) >= 2;
        return bits(raw, 33, 1) || (!imm_form && bits(raw, 36, 1)) ?
               MJ_A_PCMP : MJ_A_NONE;
    }
    if (u == 'M' && (major == 6 || major == 7) && !(major == 6 && bits(raw, 27, 1))) {
        unsigned x6 = (unsigned)bits(raw, 30, 6);
        bool update = major == 7 || bits(raw, 36, 1);
        if (x6 == 0x2C || x6 == 0x2D)           /* lfetch, lfetch.excl */
            return update ? MJ_A_LFETCH : MJ_A_LFETCH_HINT;
        if (x6 == 0x2E || x6 == 0x2F)           /* lfetch.fault(.excl) */
            return MJ_A_LFETCH_FAULT;
    }
    return MJ_A_NONE;
}

static void mj_gen_a(MJGen *g, const MercedTbEntry *tb, unsigned s) {
    JitBackend *b = g->b;
    uint64_t raw = tb->slots[s];
    unsigned r2 = tb->a2[s], r3 = tb->a3[s];
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    JitReg nat = mj_gr_read_nat(g, r3, JIT_T0, JIT_T1);   /* b = r3 */
    if (mj_native_a(tb, s) == MJ_A_LFETCH) {
        if (bits(raw, 37, 4) == 7) {                        /* r3 += imm9 */
            int64_t i9 = sext((bits(raw, 36, 1) << 8) | (bits(raw, 27, 1) << 7) |
                              bits(raw, 13, 7), 9);
            jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, i9);
        } else {                                            /* r3 += r2 */
            JitReg nat2 = mj_gr_read_nat(g, r2, JIT_T2, JIT_T3);
            jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_T2);
            nat = mj_nat_or(g, nat, nat2);
        }
        mj_gr_write(g, r3, JIT_T0, nat);
        mj_end_skip(g, skip);
        return;
    }
    if (bits(raw, 34, 2) == 3) {                            /* addp4 imm14 */
        int64_t imm = sext((bits(raw, 36, 1) << 13) | (bits(raw, 27, 6) << 7) |
                           bits(raw, 13, 7), 14);
        jit_opi(b, JIT_ADD, JIT_T2, JIT_T0, imm);
    } else {                                                /* addp4 / shladdp4 */
        JitReg nat2 = mj_gr_read_nat(g, r2, JIT_T2, JIT_T3);
        if (bits(raw, 29, 4) == 6)
            jit_shli(b, JIT_T2, JIT_T2, (unsigned)bits(raw, 27, 2) + 1);
        jit_op(b, JIT_ADD, JIT_T2, JIT_T2, JIT_T0);
        nat = mj_nat_or(g, nat, nat2);
    }
    /* the low 32 bits, in the region b's bits 31:30 select */
    jit_ext(b, JIT_ZX32, JIT_T2, JIT_T2);
    jit_shli(b, JIT_T0, JIT_T0, 32);
    jit_shri(b, JIT_T0, JIT_T0, 62);
    jit_shli(b, JIT_T0, JIT_T0, 61);
    jit_op(b, JIT_OR, JIT_T0, JIT_T0, JIT_T2);
    mj_gr_write(g, tb->a1[s], JIT_T0, nat);
    mj_end_skip(g, skip);
}

/* chk.s.m / chk.s.i on a GR (M20 major 1 x3 1, I20 major 0 x3 1): nothing
 * unless the register's NaT is set, when mj_slot() takes the recovery
 * branch or Speculative Operation fault (chk_recover()). */
static bool mj_chk_s(const MercedTbEntry *tb, unsigned s) {
    char u = bundle_units[tb->tmpl][s];
    if (tb->kind[s] != SLOT_EXEC) return false;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4), x3 = (unsigned)bits(raw, 33, 3);
    return x3 == 1 && ((u == 'M' && major == 1) || (u == 'I' && major == 0));
}

/* mov r1 = cr3 (M43, major 1 x6 24h) other than cr.ivr, whose read
 * acknowledges an interrupt, or cr.irr0-3, built from the pending vectors,
 * and mov r1 = psr (x6 25h): exec_m_sys() copies
 * the register after the privilege check.  1: cr, 2: psr. */
static unsigned mj_movfrom_kind(const MercedTbEntry *tb, unsigned s) {
    if (tb->kind[s] != SLOT_EXEC || bundle_units[tb->tmpl][s] != 'M')
        return 0;
    uint64_t raw = tb->slots[s];
    if (bits(raw, 37, 4) != 1 || bits(raw, 33, 3) != 0)
        return 0;
    unsigned x6 = (unsigned)bits(raw, 27, 6);
    unsigned cr = (unsigned)bits(raw, 20, 7);
    if (x6 == 0x24 && cr != CR_IVR && (cr < CR_IRR0 || cr >= CR_IRR0 + 4))
        return 1;   /* (cr.ivr acknowledges, cr.irr0-3 are built: interpreted) */
    if (x6 == 0x25) return 2;
    return 0;
}

/* How a slot is translated:
 *   MJ_NOP      nothing;
 *   MJ_NATIVE   inline host code;
 *   MJ_MEM      a plain load or store: inline through the host TLB when
 *               it hits, mj_slot_fill() otherwise;
 *   MJ_FPX      setf.sig / getf.sig: inline unless the FP bank they touch
 *               is disabled (PSR.dfl/dfh), when mj_slot() raises the fault;
 *   MJ_AR       simple application-register transfers, with NaT writes
 *               falling back to mj_slot() to raise the fault;
 *   MJ_SYS      guarded PSR.i changes and empty data serialization;
 *   MJ_CHK      chk.s on a GR: mj_slot() only when its NaT is set;
 *   MJ_LFF      lfetch.fault: inline when the host TLB already holds a
 *               readable translation for the address (so it can't fault);
 *   MJ_MOVFROM  mov r = cr[n] (not cr.ivr) / mov r = psr at privilege 0;
 *   MJ_FMA      shared FMA arithmetic with a batched successful epilogue;
 *   MJ_FOP      the other F-unit operations (exec_f()), the same way;
 *   MJ_PBREAK   a predicated break (debug firmware's assertions): nothing
 *               while the predicate is false, mj_slot() when it is true;
 *   MJ_CALL     mj_slot(): fast_slot(), then the block's re-checks.
 * A native slot that writes a stacked register first checks it is inside
 * the current frame (mj_gen_oof_guard()); otherwise the block ends before
 * the slot and the interpreter raises the Illegal Operation fault. */
typedef enum { MJ_NOP, MJ_NATIVE, MJ_MEM, MJ_FPX, MJ_XMA, MJ_AR, MJ_BRCALL, MJ_ALLOC, MJ_SYS, MJ_CHK,
               MJ_LFF, MJ_MOVFROM, MJ_FMA, MJ_FOP, MJ_PBREAK, MJ_CALL } MJHow;

enum { MJ_SYS_NONE, MJ_SYS_SSM_I, MJ_SYS_RSM_I, MJ_SYS_SRLZD };

static unsigned mj_sys_kind(const MercedTbEntry *tb, unsigned s) {
    if (tb->kind[s] != SLOT_EXEC || bundle_units[tb->tmpl][s] != 'M')
        return MJ_SYS_NONE;
    uint64_t raw = tb->slots[s];
    if (bits(raw, 37, 4) != 0 || bits(raw, 33, 3) != 0)
        return MJ_SYS_NONE;
    unsigned x4 = (unsigned)bits(raw, 27, 4);
    uint64_t imm = (bits(raw, 36, 1) << 23) | (bits(raw, 31, 2) << 21) |
                   bits(raw, 6, 21);
    if ((x4 == 6 || x4 == 7) && imm == PSR_I)
        return x4 == 6 ? MJ_SYS_SSM_I : MJ_SYS_RSM_I;
    return bits(raw, 27, 6) == 0x30 ? MJ_SYS_SRLZD : MJ_SYS_NONE;
}

enum { MJ_AR_NONE, MJ_AR_READ, MJ_AR_WRITE, MJ_AR_IMM };

/* Application registers whose accesses need no privilege/mode checks or
 * side effects. NaT on a register-source write still takes the helper path.
 * Keep RSC, BSP/BSPSTORE, RNAT, ITC and reserved encodings in the interpreter. */
static unsigned mj_ar_kind(const MercedTbEntry *tb, unsigned s) {
    if (tb->kind[s] != SLOT_EXEC) return MJ_AR_NONE;
    char unit = bundle_units[tb->tmpl][s];
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4);
    unsigned x6 = (unsigned)bits(raw, 27, 6);
    unsigned ar = (unsigned)bits(raw, 20, 7);
    if (bits(raw, 33, 3) != 0) return MJ_AR_NONE;
    if (unit == 'I' && major == 0 && ar >= AR_PFS && ar <= AR_EC) {
        if (x6 == 0x32) return MJ_AR_READ;
        if (x6 == 0x2A) return MJ_AR_WRITE;
        if (x6 == 0x0A) return MJ_AR_IMM;
    }
    if (unit == 'M' && (ar == AR_CCV || ar == AR_UNAT || ar == AR_FPSR)) {
        if (major == 1 && x6 == 0x22) return MJ_AR_READ;
        if (major == 1 && x6 == 0x2A) return MJ_AR_WRITE;
        if (major == 0 && x6 == 0x28) return MJ_AR_IMM;
    }
    /* mov r = ar.rsc reads the register as it is (exec_m_sys()); writes
     * change the RSE's mode and stay with the interpreter */
    if (unit == 'M' && ar == AR_RSC && major == 1 && x6 == 0x22)
        return MJ_AR_READ;
    /* mov r = ar.itc: firmware delay loops poll it.  mj_gen_ar() leaves
     * the privileged-timer fault (PSR.si) to the interpreter. */
    if (unit == 'M' && ar == AR_ITC && major == 1 && x6 == 0x22)
        return MJ_AR_READ;
    return MJ_AR_NONE;
}

static MJHow mj_classify(const MercedTbEntry *tb, unsigned s) {
    switch (tb->kind[s]) {
    case SLOT_NOP:
        return MJ_NOP;
    case SLOT_X:
        return bits(tb->slots[2], 37, 4) == 6 ? MJ_NATIVE : MJ_CALL;
    default:
        break;
    }
    /* break.m/i/f/b: major 0 with every opcode extension (bits 27-35)
     * zero; with a false predicate it does nothing at all */
    if (tb->qpr[s] && bits(tb->slots[s], 37, 4) == 0 &&
        bits(tb->slots[s], 27, 9) == 0)
        return MJ_PBREAK;
    if (bundle_units[tb->tmpl][s] == 'F') {
        unsigned major = (unsigned)bits(tb->slots[s], 37, 4);
        if (major >= 8 && major <= 0xD &&
            !(bits(tb->slots[s], 36, 1) && (major & 1)))
            return MJ_FMA;
        /* exec_f() changes FRs, FPSR and predicates only, or faults; its
         * break.f is left to mj_slot_fp(), xma to MJ_XMA below */
        if (tb->kind[s] == SLOT_EXEC && tb->op[s] == FOP_GENERIC &&
            tb->fn[s] == exec_f &&
            !(major == 0xE && bits(tb->slots[s], 36, 1)) &&
            !(major == 0 && !bits(tb->slots[s], 33, 1) &&
              bits(tb->slots[s], 27, 6) == 0x00))
            return MJ_FOP;
    }
    if (mj_ar_kind(tb, s)) return MJ_AR;
    /* Memory accesses are synchronous in this single-CPU core. These
     * barriers have no additional work in exec_m_sys(); PMU/cache
     * observation already excludes entry to translated blocks. */
    if (bundle_units[tb->tmpl][s] == 'M' && bits(tb->slots[s], 33, 8) == 0) {
        unsigned x6 = (unsigned)bits(tb->slots[s], 27, 6);
        if (x6 == 0x20 || x6 == 0x22 || x6 == 0x23 || x6 == 0x33)
            return MJ_NOP;                         /* fwb, mf, mf.a, sync.i */
    }
    /* fc / fc.i only reach the cache-array model, which never observes
     * while translated code runs (mj_extras()); NT issues them by the
     * hundred million to keep its instruction cache coherent. */
    if (bundle_units[tb->tmpl][s] == 'M' && bits(tb->slots[s], 37, 4) == 1 &&
        bits(tb->slots[s], 33, 3) == 0 && bits(tb->slots[s], 27, 6) == 0x30)
        return MJ_NOP;
    if (mj_sys_kind(tb, s)) return MJ_SYS;
    /* alloc with operands exec_m_sys() accepts (the rest fault there) */
    if (bundle_units[tb->tmpl][s] == 'M' && bits(tb->slots[s], 37, 4) == 1 &&
        bits(tb->slots[s], 33, 3) == 6) {
        uint64_t raw = tb->slots[s];
        unsigned sof = (unsigned)bits(raw, 13, 7), sol = (unsigned)bits(raw, 20, 7);
        unsigned sor = (unsigned)bits(raw, 27, 4), r1 = (unsigned)bits(raw, 6, 7);
        if (bits(raw, 0, 6) == 0 && sof <= MERCED_N_STACKED && sol <= sof &&
            sor * 8 <= sof && r1 != 0 && (r1 < 32 || r1 - 32 < sof))
            return MJ_ALLOC;
    }
    /* br.call target25: the call's effects in mj_call_native(), then
     * straight into the callee's block */
    if (bundle_units[tb->tmpl][s] == 'B' && bits(tb->slots[s], 37, 4) == 5)
        return MJ_BRCALL;
    /* xma.l (xmpy.l): integer multiply-add on significands, the -O0
     * firmware's every multiply and divide */
    if (bundle_units[tb->tmpl][s] == 'F' && bits(tb->slots[s], 37, 4) == 0xE &&
        bits(tb->slots[s], 36, 1) && bits(tb->slots[s], 34, 2) == 0 && !merced_dbg())
        return MJ_XMA;
    switch (tb->op[s]) {
    case FOP_ADD: case FOP_SUB: case FOP_AND: case FOP_ANDCM:
    case FOP_OR: case FOP_XOR: case FOP_SHLADD:
    case FOP_ADDI: case FOP_SUBI: case FOP_ANDI: case FOP_ANDCMI:
    case FOP_ORI: case FOP_XORI: case FOP_EXT:
    case FOP_CMP: case FOP_BR_COND: case FOP_BR_CLOOP:
        return MJ_NATIVE;
    case FOP_LD: case FOP_ST:
        return MJ_MEM;
    case FOP_GENERIC: {
        MjMem d;
        if (mj_mem_desc(tb, s, &d)) return MJ_MEM;
        if (mj_chk_s(tb, s)) return MJ_CHK;
        switch (mj_native_a(tb, s)) {
        case MJ_A_LFETCH_HINT:  return MJ_NOP;      /* no update: only a hint */
        case MJ_A_LFETCH_FAULT: return MJ_LFF;
        case MJ_A_NONE:         break;
        default:                return MJ_NATIVE;
        }
        if (mj_movfrom_kind(tb, s)) return MJ_MOVFROM;
        return mj_native_i(tb, s) ? MJ_NATIVE : MJ_CALL;
    }
    case FOP_SETF_SIG: case FOP_GETF_SIG:
        return MJ_FPX;
    default:
        return mj_native_i(tb, s) ? MJ_NATIVE : MJ_CALL;
    }
}

/* The highest stacked register a natively translated slot writes, or 0. */
static unsigned mj_stacked_dest(const MercedTbEntry *tb, unsigned s) {
    unsigned hi = 0, r;
    bool postinc = (tb->x[s] & (LDST_INC_IMM | LDST_INC_REG)) != 0;
    if (tb->kind[s] == SLOT_X) {
        r = (unsigned)bits(tb->slots[2], 6, 7);
        return r >= 32 ? r : 0;
    }
    switch (tb->op[s]) {
    case FOP_GENERIC: {
        MjMem d;
        if (mj_mem_desc(tb, s, &d)) {           /* exec_mem() loads: r1, base */
            hi = d.kind >= MJM_FP_SPILL ? 0 : tb->a1[s];
            if ((d.x & (LDST_INC_IMM | LDST_INC_REG)) && tb->a3[s] > hi)
                hi = tb->a3[s];
            return hi >= 32 ? hi : 0;
        }
    }
        if (mj_ar_kind(tb, s) && mj_ar_kind(tb, s) != MJ_AR_READ)
            return 0;
        if (mj_native_a(tb, s) == MJ_A_PCMP)
            return 0;
        if (mj_native_a(tb, s) == MJ_A_LFETCH ||
            mj_native_a(tb, s) == MJ_A_LFETCH_FAULT) {  /* the base update */
            r = tb->a3[s];
            return r >= 32 ? r : 0;
        }
        if (mj_native_i(tb, s)) {
            uint64_t raw = tb->slots[s];
            if ((bits(raw, 37, 4) == 5 && bits(raw, 34, 2) == 0) ||
                (bits(raw, 37, 4) == 0 && bits(raw, 33, 3) != 0))
                return 0;                         /* predicate/branch destination */
        }
        r = tb->a1[s];
        return r >= 32 ? r : 0;
    case FOP_CMP: case FOP_BR_COND: case FOP_BR_CLOOP: case FOP_SETF_SIG:
        return 0;
    case FOP_ST:
        r = postinc ? tb->a3[s] : 0;
        return r >= 32 ? r : 0;
    case FOP_LD:
        hi = tb->a1[s];
        if (postinc && tb->a3[s] > hi) hi = tb->a3[s];
        return hi >= 32 ? hi : 0;
    default:
        r = tb->a1[s];
        return r >= 32 ? r : 0;
    }
}

/* Does the block end after this slot?  At any branch (see MJ_MAX_BUNDLES). */
static bool mj_ends_block(const MercedTbEntry *tb, unsigned s) {
    if (tb->kind[s] == SLOT_X)
        return bits(tb->slots[2], 37, 4) >= 0xC;          /* brl */
    return tb->kind[s] == SLOT_EXEC && bundle_units[tb->tmpl][s] == 'B';
}

static uint64_t mj_next_ip(const MercedJitSlot *js, const MercedTbEntry *tb) {
    uint64_t bva = js->ip & ~UINT64_C(0xF);
    if (tb->kind[js->slot] == SLOT_X || js->slot == 2) return bva + 16;
    return bva | (js->slot + 1u);
}

/* Before native slot i writes stacked register r: if r is beyond the
 * frame, leave the block with slot i not executed (the interpreter raises
 * the Illegal Operation fault).  Clobbers T4. */
static void mj_gen_leave_before(MJGen *g, const MercedJitBlock *blk, unsigned i);

static void mj_gen_oof_guard(MJGen *g, const MercedJitBlock *blk, unsigned i,
                             unsigned r) {
    if (r - 31 <= g->facts.sof_checked)
        return;
    JitBackend *b = g->b;
    JitLabel in_frame = jit_label(b);
    jit_ld_env(b, JIT_T4, MOFF(cfm), 8);
    jit_opi(b, JIT_AND, JIT_T4, JIT_T4, 0x7F);                  /* sof */
    jit_bri(b, JIT_GTU, JIT_T4, (int64_t)(r - 32), 64, in_frame);
    mj_gen_leave_before(g, blk, i);
    jit_bind(b, in_frame);
    /* This guard precedes predication: even a skipped write reaches the
     * following native slot only after the frame check succeeded. */
    g->facts.sof_checked = r - 31;
}

/* Leave the block with slot i not executed, for the interpreter to run it.
 * Clobbers T4. */
static void mj_gen_leave_before(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    if (i == 0) {
        jit_reti(b, 0);             /* mj_run() interprets the slot */
    } else {
        const MercedJitSlot *prev = &blk->slots[i - 1];
        const MercedTbEntry *ptb = &blk->tbs[prev->bundle];
        if (g->pending) {
            mj_account(g, g->pending);
            jit_st_envi(b, MOFF(last_successful_bundle),
                        (int64_t)(prev->ip & ~UINT64_C(0xF)), 8);
        }
        jit_st_envi(b, MOFF(slot_stop_after), ptb->stop[prev->slot], 1);
        jit_st_envi(b, MOFF(group_start), ptb->stop[prev->slot], 1);
        jit_st_envi(b, MOFF(ip), (int64_t)blk->slots[i].ip, 8);
        jit_reti(b, i);
    }
}

/* mov pr = r2, mask17: a NaT source leaves the block with the slot not
 * executed, for the interpreter's NaT Consumption fault. */
static void mj_gen_movpr(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    uint64_t raw = tb->slots[js->slot];
    uint64_t mask = (uint64_t)sext((bits(raw, 36, 1) << 16) |
                                   (bits(raw, 24, 8) << 8) |
                                   (bits(raw, 6, 7) << 1), 17);
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[js->slot]);
    JitReg nat = mj_gr_read_nat(g, tb->a2[js->slot], JIT_T0, JIT_T1);
    if (nat != JIT_NREGS) {
        JitLabel ok = jit_label(b);
        jit_bri(b, JIT_EQ, nat, 0, 64, ok);
        mj_gen_leave_before(g, blk, i);
        jit_bind(b, ok);
    }
    jit_ld_env(b, JIT_T4, MOFF(pr), 8);
    jit_opi(b, JIT_ANDN, JIT_T4, JIT_T4, (int64_t)mask);
    jit_opi(b, JIT_AND, JIT_T0, JIT_T0, (int64_t)mask);
    jit_op(b, JIT_OR, JIT_T4, JIT_T4, JIT_T0);
    jit_opi(b, JIT_OR, JIT_T4, JIT_T4, 1);
    jit_st_env(b, MOFF(pr), JIT_T4, 8);
    mj_end_skip(g, skip);
}

/* Before a slot that calls into the interpreter: bring the CPU up to date
 * with the natively executed slots before it. */
static void mj_gen_sync(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    if (g->pending) {
        const MercedJitSlot *prev = &blk->slots[i - 1];
        mj_account(g, g->pending);
        jit_st_envi(g->b, MOFF(last_successful_bundle),
                    (int64_t)(prev->ip & ~UINT64_C(0xF)), 8);
        g->pending = 0;
    }
    if (i > 0) {
        const MercedJitSlot *prev = &blk->slots[i - 1];
        const MercedTbEntry *ptb = &blk->tbs[prev->bundle];
        jit_st_envi(g->b, MOFF(group_start), ptb->stop[prev->slot], 1);
    }
}

/* br.ret, br.call b2, br b2 (not br.ia): mj_slot_branch(). */
static bool mj_dyn_branch(const MercedTbEntry *tb, unsigned s) {
    if (tb->kind[s] != SLOT_EXEC || bundle_units[tb->tmpl][s] != 'B')
        return false;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4), x6 = (unsigned)bits(raw, 27, 6);
    return major == 1 ||
           (major == 0 && (x6 == 0x21 || (x6 == 0x20 && bits(raw, 6, 3) == 0)));
}

/* Slot i through mj_slot() (or mj_slot_fill()).  Expects mj_gen_sync(). */
static void mj_gen_call(MJGen *g, const MercedJitBlock *blk, unsigned i,
                        bool fill) {
    /* A full interpreter helper can change the frame or register mapping. */
    mj_forget_facts(g);
    JitBackend *b = g->b;
    JitLabel cont = jit_label(b);
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    bool fp = !fill && tb->kind[js->slot] == SLOT_EXEC &&
              bundle_units[tb->tmpl][js->slot] == 'F';
    if (!fill && mj_dyn_branch(tb, js->slot)) {
        JitLabel leave = jit_label(b);
        uint64_t raw = tb->slots[js->slot];
        const void *fn = bits(raw, 37, 4) == 1 ? (const void *)mj_icall_fast
                       : bits(raw, 27, 6) == 0x21 ? (const void *)mj_ret_fast
                       : bits(raw, 27, 6) == 0x20 ? (const void *)mj_ibr_fast
                       : (const void *)mj_slot_branch;
        jit_call(b, fn, (uintptr_t)blk, i);
        jit_bri(b, JIT_EQ, JIT_T0, 0, 64, cont);
        jit_bri(b, JIT_EQ, JIT_T0, 1, 64, leave);
        jit_jmp_body(b, JIT_T0);
        jit_bind(b, leave);
        jit_reti(b, i + 1);
        jit_bind(b, cont);
        return;
    }
    JitLabel leave = jit_label(b);
    jit_call(b, fill ? (const void *)mj_slot_fill
                     : fp ? (const void *)mj_slot_fp : (const void *)mj_slot,
             (uintptr_t)blk, i);
    jit_bri(b, JIT_EQ, JIT_T0, 0, 64, cont);
    jit_bri(b, JIT_EQ, JIT_T0, 1, 64, leave);
    jit_jmp_body(b, JIT_T0);                      /* mj_slot_leave() chained */
    jit_bind(b, leave);
    jit_reti(b, i + 1);
    jit_bind(b, cont);
}

/* ── direct RAM access ────────────────────────────────────────────────────
 * mj_gen_mem() is FOP_LD/FOP_ST with the access done inline when the page
 * is in the host TLB, and mj_slot_fill() otherwise, which runs the slot
 * through fast_slot() and then (re)fills the host TLB entry from the
 * translation it just used.  An entry carries what makes the interpreter's
 * soft-TLB entry for that page valid - generation, the PSR bits the
 * permission checks read, the region register, and IVA (which selects the
 * access kind and whether the address is cacheable at all) - so it's valid
 * exactly when that soft-TLB entry is, and only pages the machine calls
 * plain RAM are entered. */

/* Host-TLB entries for va after an access of kind `isr` (ISR_R, ISR_W or a
 * semaphore's both) succeeded: the read half, write half or both. */
static void mj_htlb_fill_kind(Merced *m, MercedJit *j, uint64_t va,
                              uint64_t isr) {
    uint64_t pa;
    if (!(m->psr & PSR_DT)) {
        pa = va & MERCED_PHYS_MASK;
    } else if (!xlate_cacheable(m, va) ||
               !xlate_lookup(m, va, xlate_kind(m, false, isr), &pa)) {
        j->stats.mem_nofill_xlate++;
        return;
    }
    uint16_t slow_off = 0xFFFF;
    uint64_t pa_page = pa & ~UINT64_C(0xFFF);
    uint8_t *host = j->direct_page(m->bus.ud, pa_page, &slow_off);
    if (host && slow_off != 0xFFFF)
        host = NULL;    /* translated code doesn't check for a bus-only offset */
    if (!host) {
        if (mj_stats_on && pa_page < (UINT64_C(1) << 32))
            j->stats.nofill_mb[pa_page >> 20]++;
        if (mj_stats_on && j->stats.mem_nofill_page++ < 20)
            fprintf(stderr, "merced-jit: not direct: va=%016" PRIX64
                    " pa=%016" PRIX64 " ip=%016" PRIX64 "\n", va, pa, m->ip);
        return;
    }
    j->stats.mem_fill++;
    mj_ctx_sync(m, j);
    bool fw_range = (va >= UINT64_C(0x00100000) && va < UINT64_C(0x00200000)) ||
                    ((va >> 61) == 4 && !((va >> 32) & 0x1FFFFFFF));
    /* exec_mem()'s semaphore checks: cacheable memory - a physical address
     * without bit 63, or a present data TLB entry with the WB attribute */
    bool sem = !(va >> 63);
    if (m->psr & PSR_DT) {
        uint32_t rid = (uint32_t)((m->rr[va >> 61] >> 8) & 0xFFFFFFull);
        const MercedTlbEntry *t = tlb_search(m->dtr, MERCED_N_DTR, rid, va, &m->dtr_hint);
        if (!t) t = tc_search(m, m->dtc, rid, va, &m->dtc_hint);
        sem = t && (t->pte & PTE_PRESENT) && ((t->pte >> PTE_MA_SHIFT) & 7) == 0;
    }
    for (unsigned write = 0; write < 2; write++) {
        if (!(isr & (write ? ISR_W : ISR_R))) continue;
        MjTlbEntry *e = &j->htlb[((va >> 12) & (MJ_HTLB_SIZE - 1)) +
                                 (write ? MJ_HTLB_SIZE : 0)];
        e->tag = (va & ~UINT64_C(0xFFF)) | (write ? 2 : 1) |
                 (fw_range ? MJ_TAG_NOT_FW : 0);
        e->ctx = j->ctx;
        e->addend = (uint64_t)(uintptr_t)host - (va & ~UINT64_C(0xFFF));
        e->pa_page = pa_page;
        e->slow_off = slow_off;
        e->pgidx = tb_page_index(pa_page);
        e->sem = sem;
    }
}

static void mj_htlb_fill(Merced *m, MercedJit *j, uint64_t va, bool write) {
    mj_htlb_fill_kind(m, j, va, write ? ISR_W : ISR_R);
}

static uintptr_t mj_alat_store(Merced *m, uintptr_t size, uintptr_t unused) {
    (void)unused;
    MercedTranslationCache *tc = m->translation_cache;
    alat_invalidate_store(m, tc->jit->alat_pa, (unsigned)size);
    return 0;
}

/* IA-32 data references (merced_ia32_read()/_write()): the host TLB entry
 * for an access within one page when it's valid as mj_gen_htlb() checks it,
 * and nothing that needs the bus path (watches, the cache model, debug
 * breakpoints) is on.  Stores still do phys_write_effects(). */
static bool mj_ia32_direct_ok(const Merced *m, const MercedJit *j, uint64_t va,
                              unsigned size) {
    return j && j->enabled && j->direct_page && (va & 0xFFF) + size <= 0x1000 &&
           !m->cache.observe && !(m->psr & PSR_DB) &&
           !mmfault_hi && !watch_va_end && !watch_pa_end &&
           !(va >= UINT64_C(0x00100000) && va < UINT64_C(0x00200000) &&
             firmware_runtime_ip(m, m->ip));    /* as mj_gen_htlb() */
}

static uint8_t *mj_ia32_host(Merced *m, uint64_t va, unsigned size, bool write,
                             uint64_t *pa) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc ? tc->jit : NULL;
    if (!mj_ia32_direct_ok(m, j, va, size)) return NULL;
    mj_ctx_sync(m, j);
    const MjTlbEntry *e = &j->htlb[((va >> 12) & (MJ_HTLB_SIZE - 1)) +
                                   (write ? MJ_HTLB_SIZE : 0)];
    if ((e->tag & ~(uint64_t)MJ_TAG_NOT_FW) != ((va & ~UINT64_C(0xFFF)) | (write ? 2 : 1)) ||
        e->ctx != j->ctx || e->slow_off != 0xFFFF)
        return NULL;
    *pa = e->pa_page | (va & 0xFFF);
    return (uint8_t *)(uintptr_t)(e->addend + va);
}

/* After a translation the slow path made: enter its page. */
static void mj_ia32_fill(Merced *m, uint64_t va, unsigned size, bool write) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc ? tc->jit : NULL;
    if (mj_ia32_direct_ok(m, j, va, size)) mj_htlb_fill(m, j, va, write);
}

static const uint8_t *mj_fetch_host(Merced *m, uint64_t pa) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc ? tc->jit : NULL;
    if (!j || !j->enabled || !j->direct_page) return NULL;
    uint16_t slow_off = 0xFFFF;
    uint8_t *host = j->direct_page(m->bus.ud, pa & ~UINT64_C(0xFFF) & MERCED_PHYS_MASK,
                                   &slow_off);
    return host && slow_off == 0xFFFF ? host : NULL;
}

static void mj_htlb_flush(MercedJit *j) {
    memset(j->htlb, 0, sizeof(j->htlb));
}

/* tc_slot_retire(): drop the host-TLB entries a TC translation of
 * [va_start, va_end] may have made.  The index ignores the region number,
 * as TC matching does; a large page empties the whole table. */
static void mj_htlb_invalidate(Merced *m, uint64_t va_start, uint64_t va_end) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedJit *j = tc ? tc->jit : NULL;
    if (!j) return;
    uint64_t pages = ((va_end - va_start) >> 12) + 1;
    if (pages >= MJ_HTLB_SIZE / 8) {
        mj_htlb_flush(j);
        return;
    }
    for (uint64_t p = 0; p < pages; p++) {
        unsigned i = (unsigned)(((va_start >> 12) + p) & (MJ_HTLB_SIZE - 1));
        j->htlb[i].tag = 0;
        j->htlb[i + MJ_HTLB_SIZE].tag = 0;
    }
}


#define TOFF(field) ((int32_t)offsetof(MjTlbEntry, field))

/* Inline host-TLB probe for va in T0.  On a hit T2 = the entry and T3 = the
 * host address; otherwise goes to `miss`.  Clobbers T1, T4. */
static void mj_gen_htlb(MJGen *g, MercedJit *j, unsigned size, bool write,
                        JitLabel miss) {
    JitBackend *b = g->b;
    /* entry = &htlb[write half][(va >> 12) & (SIZE - 1)] */
    jit_shri(b, JIT_T2, JIT_T0, 12);
    jit_opi(b, JIT_AND, JIT_T2, JIT_T2, MJ_HTLB_SIZE - 1);
    jit_shli(b, JIT_T2, JIT_T2, 6);                     /* sizeof(MjTlbEntry) */
    jit_lea_abs(b, JIT_T1, &j->htlb[write ? MJ_HTLB_SIZE : 0]);
    jit_op(b, JIT_ADD, JIT_T2, JIT_T2, JIT_T1);
    /* tag: page | access.  At a firmware IP, firmware_identity_pa() may
     * claim the SAL window and region 4's low 4 GiB (xlate_cacheable()): an
     * entry for those (MJ_TAG_NOT_FW) doesn't match there. */
    jit_opi(b, JIT_AND, JIT_T1, JIT_T0, -4096);
    jit_opi(b, JIT_OR, JIT_T1, JIT_T1, write ? 2 : 1);
    jit_ld(b, JIT_T4, JIT_T2, TOFF(tag), 8);
    if (!g->fw_ip)
        jit_opi(b, JIT_AND, JIT_T4, JIT_T4, ~(int64_t)MJ_TAG_NOT_FW);
    jit_br(b, JIT_NE, JIT_T1, JIT_T4, 64, miss);
    /* Within the page: every caller has checked the address is aligned to
     * the access size (1 to 16 bytes).  Entries are only made for pages
     * with no bus-only offset (mj_htlb_fill()). */
    (void)size;
    /* translation context: PSR key, region registers, IVA, soft-TLB
     * generation (mj_ctx_sync()) */
    jit_ld_abs(b, JIT_T1, &j->ctx, 4);
    jit_ld(b, JIT_T4, JIT_T2, TOFF(ctx), 4);
    jit_br(b, JIT_NE, JIT_T1, JIT_T4, 32, miss);
    /* host address */
    jit_ld(b, JIT_T3, JIT_T2, TOFF(addend), 8);
    jit_op(b, JIT_ADD, JIT_T3, JIT_T3, JIT_T0);
}

static bool mj_direct_mem_ok(const MercedJit *j, const MercedTbEntry *tb,
                             unsigned s) {
    /* fast_dtranslate()/phys_write() debug watches need the slow path */
    MjMem d;
    return j->direct_page && mj_mem_desc(tb, s, &d) &&
           !mmfault_hi && !watch_va_end && !watch_pa_end;
}

/* ALAT work for inline loads: the physical address is in j->alat_pa;
 * `a` packs r1 | size << 8 | clear << 16 | set << 17. */
static uintptr_t mj_alat_ld_set(Merced *m, uintptr_t a, uintptr_t unused) {
    (void)unused;
    MercedTranslationCache *tc = m->translation_cache;
    alat_set(m, a & 0xFF, tc->jit->alat_pa, (a >> 8) & 0xFF);
    return 0;
}

/* stf.spill / ldf.fill at j->alat_pa, as exec_mem() does them; `raw` is
 * the slot.  Returns 1, having done nothing, if a Disabled FP Register
 * fault is due (fast_slot() raises it) - the caller takes the slow path. */
static uintptr_t mj_fp_spill(Merced *m, uintptr_t raw, uintptr_t unused) {
    (void)unused;
    if ((m->psr & (PSR_DFL | PSR_DFH)) && fp_disabled_code(m, 'M', raw))
        return 1;
    MercedTranslationCache *tc = m->translation_cache;
    uint64_t pa = tc->jit->alat_pa;
    MercedFpReg f = fr_read(m, (unsigned)bits(raw, 13, 7));
    uint64_t sig = f.nat ? 0 : f.sig;           /* NaTVal's spill image */
    uint64_t se = f.nat ? 0x1FFFE : ((uint64_t)f.sign << 17) | f.exp;
    bool be = (m->psr & PSR_BE) != 0;           /* as exec_mem() */
    uint8_t *host = (uint8_t *)(uintptr_t)tc->jit->mem_host;
    if (host) {                                 /* RAM: data_write() minus the bus */
        uint64_t w0 = be ? __builtin_bswap64(se) : sig;
        uint64_t w1 = be ? __builtin_bswap64(sig) : se;
        phys_write_effects(m, pa, w0, 8);
        phys_write_effects(m, pa + 8, w1, 8);
        memcpy(host, &w0, 8);
        memcpy(host + 8, &w1, 8);
        return 0;
    }
    data_write(m, pa + (be ? 8 : 0), sig, 8);
    data_write(m, pa + (be ? 0 : 8), se, 8);
    return 0;
}

static uintptr_t mj_fp_fill(Merced *m, uintptr_t raw, uintptr_t unused) {
    (void)unused;
    if ((m->psr & (PSR_DFL | PSR_DFH)) && fp_disabled_code(m, 'M', raw))
        return 1;
    MercedTranslationCache *tc = m->translation_cache;
    uint64_t pa = tc->jit->alat_pa;
    unsigned f1 = (unsigned)bits(raw, 6, 7);
    alat_invalidate_reg(m, ALAT_FP_KEY + fr_phys(m, f1));
    MercedFpReg f = {0, 0, 0, 0};
    bool be = (m->psr & PSR_BE) != 0;           /* as exec_mem() */
    const uint8_t *host = (const uint8_t *)(uintptr_t)tc->jit->mem_host;
    uint64_t se;
    if (host) {                                 /* RAM: data_read() minus the bus */
        uint64_t w0, w1;
        memcpy(&w0, host, 8);
        memcpy(&w1, host + 8, 8);
        f.sig = be ? __builtin_bswap64(w1) : w0;
        se = be ? __builtin_bswap64(w0) : w1;
    } else {
        f.sig = data_read(m, pa + (be ? 8 : 0), 8);
        se = data_read(m, pa + (be ? 0 : 8), 8);
    }
    f.exp = (uint32_t)(se & 0x1FFFF);
    f.sign = (uint8_t)((se >> 17) & 1);
    if (!f.sign && f.exp == 0x1FFFE && f.sig == 0)
        f.nat = 1;
    fr_write(m, f1, f);
    return 0;
}

/* ld.c: whether the load must happen (exec_mem()'s alat_check() missed),
 * with ld.c.clr.acq's re-arm on a miss. */
static uintptr_t mj_alat_ld_check(Merced *m, uintptr_t a, uintptr_t unused) {
    (void)unused;
    MercedTranslationCache *tc = m->translation_cache;
    uint64_t pa = tc->jit->alat_pa;
    unsigned r1 = a & 0xFF, size = (a >> 8) & 0xFF;
    if (alat_check(m, r1, pa, size, (a >> 16) & 1))
        return 0;
    if ((a >> 17) & 1)
        alat_set(m, r1, pa, size);
    return 1;
}

#define FOFF(field) ((int32_t)offsetof(MercedFpReg, field))
static void mj_fr_offset(MJGen *g, unsigned f);
static void mj_gen_store_effects(MJGen *g, MercedTranslationCache *tc,
                                 unsigned size);

/* fast_op()'s FOP_LD / FOP_ST, inline when the host TLB hits. */
/* stf.spill / ldf.fill: the 16-byte access inline when the host TLB hits,
 * with the register conversion in mj_fp_spill() / mj_fp_fill(). */
static void mj_gen_fpmem(MJGen *g, MercedJit *j, const MercedJitBlock *blk,
                         unsigned i, const MjMem *d) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t bva = js->ip & ~UINT64_C(0xF);
    unsigned r2 = tb->a2[s], r3 = tb->a3[s];
    MercedTranslationCache *tc = j->tc;
    JitLabel miss = jit_label(b), done = jit_label(b), called = jit_label(b);

    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    mj_gr_read(g, r3, JIT_T0, JIT_T1);                  /* va, n3 */
    jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T0, 15);            /* 16-byte aligned */
    jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    mj_gen_htlb(g, j, 16, d->store, miss);
    /* Little-endian with the bank enabled (and, for a fill, no FP entry in
     * the ALAT to invalidate): the conversion inline.  Otherwise the
     * helpers do it and report a disabled bank. */
    JitLabel helper = jit_label(b), joined = jit_label(b);
    {
        unsigned freg = d->store ? (unsigned)bits(tb->slots[s], 13, 7)
                                 : (unsigned)bits(tb->slots[s], 6, 7);
        unsigned banks = fp_banks_used('M', tb->slots[s]);
        uint64_t stop = PSR_BE | ((banks & 1u) ? PSR_DFL : 0) |
                        ((banks & 2u) ? PSR_DFH : 0);
        jit_ld_env(b, JIT_T4, MOFF(psr), 8);
        jit_opi(b, JIT_AND, JIT_T4, JIT_T4, (int64_t)stop);
        jit_bri(b, JIT_NE, JIT_T4, 0, 64, helper);
        if (d->store) {
            /* mj_fp_spill(): T1 = significand word, T4 = sign|exponent */
            if (freg == 0) {
                jit_movi(b, JIT_T1, 0);
                jit_movi(b, JIT_T4, 0);
            } else if (freg == 1) {
                jit_movi(b, JIT_T1, UINT64_C(0x8000000000000000));
                jit_movi(b, JIT_T4, 0xFFFF);
            } else {
                JitLabel nat = jit_label(b), img = jit_label(b);
                mj_fr_offset(g, freg);
                jit_ld_envx(b, JIT_T4, MOFF(fr) + FOFF(nat), JIT_T5, 1, 1);
                jit_bri(b, JIT_NE, JIT_T4, 0, 32, nat);
                jit_ld_envx(b, JIT_T1, MOFF(fr) + FOFF(sig), JIT_T5, 1, 8);
                jit_ld_envx(b, JIT_T4, MOFF(fr) + FOFF(exp), JIT_T5, 1, 4);
                jit_ld_envx(b, JIT_T5, MOFF(fr) + FOFF(sign), JIT_T5, 1, 1);
                jit_shli(b, JIT_T5, JIT_T5, 17);
                jit_op(b, JIT_OR, JIT_T4, JIT_T4, JIT_T5);
                jit_jmp(b, img);
                jit_bind(b, nat);                       /* NaTVal's image */
                jit_movi(b, JIT_T1, 0);
                jit_movi(b, JIT_T4, 0x1FFFE);
                jit_bind(b, img);
            }
            jit_st(b, JIT_T3, 0, JIT_T1, 8);
            jit_st(b, JIT_T3, 8, JIT_T4, 8);
            mj_gen_store_effects(g, tc, 16);
        } else {
            jit_ld_env(b, JIT_T4, MOFF(alat_fp_mask), 4);
            jit_bri(b, JIT_NE, JIT_T4, 0, 32, helper);
            if (freg >= 2) {                            /* fr_write() drops f0/f1 */
                JitLabel no_nat = jit_label(b);
                jit_ld(b, JIT_T1, JIT_T3, 0, 8);        /* significand */
                jit_ld(b, JIT_T4, JIT_T3, 8, 8);        /* sign|exponent */
                mj_fr_offset(g, freg);
                jit_st_envx(b, MOFF(fr) + FOFF(sig), JIT_T5, 1, JIT_T1, 8);
                jit_opi(b, JIT_AND, JIT_T0, JIT_T4, 0x1FFFF);
                jit_st_envx(b, MOFF(fr) + FOFF(exp), JIT_T5, 1, JIT_T0, 4);
                jit_shri(b, JIT_T2, JIT_T4, 17);
                jit_opi(b, JIT_AND, JIT_T2, JIT_T2, 1);     /* sign */
                /* NaTVal: positive, exponent 0x1FFFE, significand 0 */
                jit_bri(b, JIT_NE, JIT_T2, 0, 64, no_nat);
                jit_bri(b, JIT_NE, JIT_T0, 0x1FFFE, 64, no_nat);
                jit_bri(b, JIT_NE, JIT_T1, 0, 64, no_nat);
                jit_movi(b, JIT_T2, 0x100);
                jit_bind(b, no_nat);
                /* sign, nat, padding = 0: the whole last word */
                jit_st_envx(b, MOFF(fr) + FOFF(sign), JIT_T5, 1, JIT_T2, 4);
            }
        }
        if (d->x & LDST_INC_REG) mj_gr_read(g, r2, JIT_S1, JIT_S0);
        jit_jmp(b, joined);
    }
    jit_bind(b, helper);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T0, 0xFFF);         /* pa */
    jit_ld(b, JIT_T4, JIT_T2, TOFF(pa_page), 8);
    jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_T4);
    jit_st_abs(b, &j->alat_pa, JIT_T1, 8);
    /* the host address for the helper (entries are whole direct pages) */
    jit_st_abs(b, &j->mem_host, JIT_T3, 8);
    if (d->x & LDST_INC_REG) mj_gr_read(g, r2, JIT_S1, JIT_S0);
    jit_call(b, d->store ? (const void *)mj_fp_spill : (const void *)mj_fp_fill,
             tb->slots[s], 0);
    jit_bri(b, JIT_NE, JIT_T0, 0, 32, miss);            /* FP bank disabled */
    jit_bind(b, joined);
    if (d->x & (LDST_INC_IMM | LDST_INC_REG)) {
        mj_gr_read(g, r3, JIT_T0, JIT_T1);
        if (d->x & LDST_INC_IMM) {
            jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, d->imm);
        } else {
            jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_S1);
            jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_S0);
        }
        mj_gr_write(g, r3, JIT_T0, JIT_T1);
    }
    if (d->store) {                     /* into this block's own page: leave */
        JitLabel same = jit_label(b);
        jit_ld_abs(b, JIT_T1, &tc->page_generation[tb_page_index(blk->pa)], 4);
        jit_ld_abs(b, JIT_T4, &blk->code_gen, 4);
        jit_br(b, JIT_EQ, JIT_T1, JIT_T4, 32, same);
        mj_exit(g, i, 1, bva, true, tb->stop[s], mj_next_ip(js, tb));
        jit_bind(b, same);
    }
    jit_jmp(b, done);

    jit_bind(b, miss);
    mj_gen_call(g, blk, i, true);
    jit_jmp(b, called);

    jit_bind(b, done);
    mj_end_skip(g, skip);
    mj_account(g, 1);
    jit_st_envi(b, MOFF(last_successful_bundle), (int64_t)bva, 8);
    jit_st_envi(b, MOFF(slot_stop_after), tb->stop[s], 1);
    jit_st_envi(b, MOFF(group_start), tb->stop[s], 1);
    jit_st_envi(b, MOFF(ip), (int64_t)mj_next_ip(js, tb), 8);
    jit_bind(b, called);
}

/* Integer RAM hits join the native slot-accounting batch.  A slow access
 * synchronizes and returns instead; FP spill/fill retains its own sync. */
/* After an inline store of `size` bytes at va T0 through host-TLB entry T2:
 * phys_write()'s ALAT, page generation and fetch-cache effects.  Keeps T0
 * and T2; clobbers T1, T3-T5, S0, S1. */
static void mj_gen_store_effects(MJGen *g, MercedTranslationCache *tc,
                                 unsigned size) {
    JitBackend *b = g->b;
    /* ALAT entries the store overlaps are invalidated (phys_write()).
     * Windows keeps advanced loads live nearly all the time, so this
     * can't be a reason to leave the inline path. */
    JitLabel no_alat = jit_label(b);
    /* an aligned store of up to 16 bytes is within one 64-byte line, and
     * pa's bits 11:6 are va's */
    jit_ld_env(b, JIT_T1, MOFF(alat_lines), 8);
    jit_shri(b, JIT_T4, JIT_T0, 6);
    jit_opi(b, JIT_AND, JIT_T4, JIT_T4, 63);
    jit_brbitr(b, JIT_T1, JIT_T4, false, no_alat);
    jit_mov(b, JIT_S0, JIT_T0);                   /* va, entry survive */
    jit_mov(b, JIT_S1, JIT_T2);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T0, 0xFFF);
    jit_ld(b, JIT_T4, JIT_T2, TOFF(pa_page), 8);
    jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_T4);
    jit_st_abs(b, &tc->jit->alat_pa, JIT_T1, 8);
    jit_call(b, (const void *)mj_alat_store, size, 0);
    jit_mov(b, JIT_T0, JIT_S0);
    jit_mov(b, JIT_T2, JIT_S1);
    jit_bind(b, no_alat);
    /* phys_write(): page generation, then the fetch cache */
    JitLabel no_bc = jit_label(b);
    jit_ld(b, JIT_T1, JIT_T2, TOFF(pgidx), 4);
    jit_shli(b, JIT_T1, JIT_T1, 2);
    jit_lea_abs(b, JIT_T4, tc->page_generation);
    jit_op(b, JIT_ADD, JIT_T1, JIT_T1, JIT_T4);
    jit_ld(b, JIT_T4, JIT_T1, 0, 4);
    /* phys_write_effects() once per 8-byte write */
    jit_opi(b, JIT_ADD, JIT_T4, JIT_T4, size > 8 ? 2 : 1);
    jit_st(b, JIT_T1, 0, JIT_T4, 4);
    jit_ld_env(b, JIT_T1, MOFF(bundle_cache_valid), 1);
    jit_bri(b, JIT_EQ, JIT_T1, 0, 32, no_bc);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T0, 0xFFF);       /* pa */
    jit_ld(b, JIT_T4, JIT_T2, TOFF(pa_page), 8);
    jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_T4);
    jit_ld_env(b, JIT_T4, MOFF(bundle_cache_pa), 8);
    jit_opi(b, JIT_ADD, JIT_T5, JIT_T4, 16);
    jit_br(b, JIT_GEU, JIT_T1, JIT_T5, 64, no_bc);    /* pa >= bc + 16 */
    jit_opi(b, JIT_ADD, JIT_T5, JIT_T1, (int64_t)size);
    jit_br(b, JIT_GEU, JIT_T4, JIT_T5, 64, no_bc);    /* bc >= pa + size */
    jit_st_envi(b, MOFF(bundle_cache_valid), 0, 1);
    jit_bind(b, no_bc);
}

/* A store into this block's own page: leave after slot i, re-verify.
 * Clobbers T1, T4. */
static void mj_gen_store_samepage(MJGen *g, MercedTranslationCache *tc,
                                  const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    JitLabel same = jit_label(b);
    jit_ld_abs(b, JIT_T1, &tc->page_generation[tb_page_index(blk->pa)], 4);
    jit_ld_abs(b, JIT_T4, &blk->code_gen, 4);
    jit_br(b, JIT_EQ, JIT_T1, JIT_T4, 32, same);
    mj_exit(g, i, g->pending + 1, js->ip & ~UINT64_C(0xF), true,
            tb->stop[js->slot], mj_next_ip(js, tb));
    jit_bind(b, same);
}

/* exec_mem()'s one-time note for the first semaphore, at its IP. */
static uintptr_t mj_warn_sem(Merced *m, uintptr_t ip, uintptr_t unused) {
    (void)unused;
    uint64_t saved = m->ip;
    m->ip = ip;
    warn_once(m, WARN_SEMAPHORE, "semaphore ops executed non-atomically");
    m->ip = saved;
    return 0;
}

/* exec_mem()'s M16 semaphores on a cacheable RAM page that is readable
 * and writable now; anything else (a NaT or misaligned address, a page
 * without both host-TLB entries or not WB) takes the helper. */
static void mj_gen_sem(MJGen *g, MercedJit *j, const MercedJitBlock *blk,
                       unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s];
    unsigned x6 = (unsigned)bits(raw, 30, 6), size = 1u << (x6 & 3);
    unsigned r1 = tb->a1[s], r2 = tb->a2[s], r3 = tb->a3[s];
    bool be = (g->key & MJ_KEY_BE) && size > 1;
    MercedTranslationCache *tc = j->tc;
    JitLabel miss = jit_label(b), done = jit_label(b);

    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    JitLabel warned = jit_label(b);
    jit_ld_env(b, JIT_T1, MOFF(warned), 4);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T1, WARN_SEMAPHORE);
    jit_bri(b, JIT_NE, JIT_T1, 0, 32, warned);
    jit_call(b, (const void *)mj_warn_sem, (uintptr_t)js->ip, 0);
    jit_bind(b, warned);
    mj_gr_read(g, r3, JIT_T0, JIT_T1);                  /* va, n3 */
    jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    if (size > 1) {
        jit_opi(b, JIT_AND, JIT_T1, JIT_T0, (int64_t)(size - 1));
        jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    }
    mj_gen_htlb(g, j, size, false, miss);               /* readable */
    mj_gen_htlb(g, j, size, true, miss);                /* writable: T2, T3 */
    jit_ld(b, JIT_T1, JIT_T2, TOFF(sem), 4);
    jit_bri(b, JIT_EQ, JIT_T1, 0, 32, miss);
    jit_ld(b, JIT_T1, JIT_T3, 0, size);                 /* old */
    if (be) jit_bswap(b, JIT_T1, JIT_T1, size);
    if (x6 <= 0x07) {                                   /* cmpxchg */
        JitLabel eq = jit_label(b);
        jit_ld_env(b, JIT_S0, MOFF(ar) + 8 * AR_CCV, 8);
        jit_br(b, JIT_EQ, JIT_T1, JIT_S0, 64, eq);
        mj_gr_write(g, r1, JIT_T1, JIT_NREGS);
        jit_jmp(b, done);
        jit_bind(b, eq);
        mj_gr_read(g, r2, JIT_S1, JIT_NREGS);
    } else if (x6 <= 0x0B) {                            /* xchg */
        mj_gr_read(g, r2, JIT_S1, JIT_NREGS);
    } else {                                            /* fetchadd, inc3 */
        unsigned i2b = (unsigned)bits(raw, 13, 2);
        int64_t inc = i2b == 3 ? 1 : (1 << (4 - i2b));
        if (bits(raw, 15, 1)) inc = -inc;
        jit_opi(b, JIT_ADD, JIT_S1, JIT_T1, inc);
    }
    /* r1 before the store: every source is read, and nothing after can
     * fault (exec_mem() writes it last) */
    mj_gr_write(g, r1, JIT_T1, JIT_NREGS);
    if (be) jit_bswap(b, JIT_S1, JIT_S1, size);
    jit_st(b, JIT_T3, 0, JIT_S1, size);
    mj_gen_store_effects(g, tc, size);
    mj_gen_store_samepage(g, tc, blk, i);
    jit_jmp(b, done);

    jit_bind(b, miss);
    unsigned pending = g->pending;
    MJFacts facts = g->facts;
    mj_gen_sync(g, blk, i);
    mj_gen_call(g, blk, i, true);
    jit_reti(b, i + 1);
    g->pending = pending;
    g->facts = facts;

    jit_bind(b, done);
    mj_end_skip(g, skip);
}

static void mj_gen_mem(MJGen *g, MercedJit *j, const MercedJitBlock *blk,
                       unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    MjMem d;
    mj_mem_desc(tb, s, &d);
    if (d.kind >= MJM_FP_SPILL) {
        mj_gen_fpmem(g, j, blk, i, &d);
        return;
    }
    if (d.kind == MJM_SEM) {
        mj_gen_sem(g, j, blk, i);
        return;
    }
    unsigned x = d.x, size = x & LDST_SIZE;
    unsigned r1 = tb->a1[s], r2 = tb->a2[s], r3 = tb->a3[s];
    int64_t imm = d.imm;
    bool store = d.store;
    /* PSR.be (in the key): 2-8 byte values are byte-reversed in memory */
    bool be = (g->key & MJ_KEY_BE) && size > 1;
    MercedTranslationCache *tc = j->tc;
    JitLabel miss = jit_label(b), done = jit_label(b);

    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    if (d.kind == MJM_SPEC || d.kind == MJM_SPEC_ADV) {
        /* PSR.ed defers every speculative load: exec_mem() decides */
        jit_ld_env(b, JIT_T1, MOFF(psr), 8);
        jit_opi(b, JIT_AND, JIT_T1, JIT_T1, (int64_t)PSR_ED);
        jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    }
    mj_gr_read(g, r3, JIT_T0, JIT_T1);                  /* va, n3 */
    jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    if (size > 1) {                     /* misaligned: fast_op() decides */
        jit_opi(b, JIT_AND, JIT_T1, JIT_T0, (int64_t)(size - 1));
        jit_bri(b, JIT_NE, JIT_T1, 0, 64, miss);
    }
    if (store) {                                        /* value, NaT */
        if (mj_gr_read_nat(g, r2, JIT_S1, JIT_S0) != JIT_NREGS)
            jit_bri(b, JIT_NE, JIT_S0, 0, 64, miss);
    }
    mj_gen_htlb(g, j, size, store, miss);

    if (!store && d.kind == MJM_CHECK) {
        /* ld.c: the ALAT decides (mj_alat_ld_check()) whether r1 loads */
        JitLabel no_write = jit_label(b);
        if (x & LDST_INC_REG) mj_gr_read(g, r2, JIT_S1, JIT_S0);
        jit_opi(b, JIT_AND, JIT_T1, JIT_T0, 0xFFF);
        jit_ld(b, JIT_T4, JIT_T2, TOFF(pa_page), 8);
        jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_T4);
        jit_st_abs(b, &j->alat_pa, JIT_T1, 8);
        jit_st_abs(b, &j->mem_host, JIT_T3, 8);
        jit_call(b, (const void *)mj_alat_ld_check,
                 r1 | size << 8 | (unsigned)d.clear << 16 | (unsigned)d.set << 17, 0);
        jit_bri(b, JIT_EQ, JIT_T0, 0, 32, no_write);
        jit_ld_abs(b, JIT_T3, &j->mem_host, 8);
        jit_ld(b, JIT_T1, JIT_T3, 0, size);
        if (be) jit_bswap(b, JIT_T1, JIT_T1, size);
        MJFacts before_write = g->facts;
        mj_gr_write(g, r1, JIT_T1, JIT_NREGS);
        /* An ALAT hit skips the write and its dirty-boundary update.
         * Clearing NaT/lowering the boundary preserves all incoming facts. */
        g->facts = before_write;
        jit_bind(b, no_write);
        if (x & (LDST_INC_IMM | LDST_INC_REG)) {
            mj_gr_read(g, r3, JIT_T0, JIT_T1);
            if (x & LDST_INC_IMM) {
                jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, imm);
            } else {
                jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_S1);
                jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_S0);
            }
            mj_gr_write(g, r3, JIT_T0, JIT_T1);
        }
    } else if (!store) {
        jit_ld(b, JIT_T1, JIT_T3, 0, size);
        if (be) jit_bswap(b, JIT_T1, JIT_T1, size);
        /* reg_inc is read before r1 is written (r2 may be r1) */
        if (x & LDST_INC_REG) mj_gr_read(g, r2, JIT_S1, JIT_S0);
        bool adv = d.kind == MJM_ADV || d.kind == MJM_SPEC_ADV;
        if (adv) {                      /* the entry's physical address */
            jit_opi(b, JIT_AND, JIT_T5, JIT_T0, 0xFFF);
            jit_ld(b, JIT_T4, JIT_T2, TOFF(pa_page), 8);
            jit_op(b, JIT_OR, JIT_T5, JIT_T5, JIT_T4);
            jit_st_abs(b, &j->alat_pa, JIT_T5, 8);
        }
        mj_gr_write(g, r1, JIT_T1, JIT_NREGS);
        if (adv)                        /* ld.a / ld.sa: exec_mem()'s alat_set() */
            jit_call(b, (const void *)mj_alat_ld_set, r1 | size << 8, 0);
        if (x & (LDST_INC_IMM | LDST_INC_REG)) {
            /* base re-read after the load wrote r1 (r1 may be r3) */
            mj_gr_read(g, r3, JIT_T0, JIT_T1);
            if (x & LDST_INC_IMM) {
                jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, imm);
            } else {
                jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_S1);
                jit_op(b, JIT_OR, JIT_T1, JIT_T1, JIT_S0);
            }
            mj_gr_write(g, r3, JIT_T0, JIT_T1);
        }
    } else {
        if (be) jit_bswap(b, JIT_S1, JIT_S1, size);     /* S1 is dead after */
        jit_st(b, JIT_T3, 0, JIT_S1, size);
        mj_gen_store_effects(g, tc, size);
        /* post-increment from the original va (and NaT n3 = 0) */
        if (x & LDST_INC_IMM) {
            jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, imm);
            mj_gr_write(g, r3, JIT_T0, JIT_NREGS);
        } else if (x & LDST_INC_REG) {
            mj_gr_read(g, r1, JIT_S1, JIT_S0);
            jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_S1);
            mj_gr_write(g, r3, JIT_T0, JIT_S0);
        }
        mj_gen_store_samepage(g, tc, blk, i);
    }
    jit_jmp(b, done);

    jit_bind(b, miss);
    /* Only a slow access needs the interpreter's per-slot state.  End the
     * block after it: the helper has charged these slots, whereas the hot
     * path keeps them pending until the next sync or exit. */
    unsigned pending = g->pending;
    MJFacts facts = g->facts;
    mj_gen_sync(g, blk, i);
    mj_gen_call(g, blk, i, true);
    jit_reti(b, i + 1);
    g->pending = pending;
    g->facts = facts;           /* the slow path returns; only RAM hits join */

    /* Inline RAM and the ALAT helpers cannot fault or observe the deferred
     * IP/counters.  Account this slot together with adjacent native slots. */
    jit_bind(b, done);
    mj_end_skip(g, skip);
}

/* T5 = byte offset of FR[f] in m->fr (fr_phys(): f >= 32 rotates by
 * rrb.fr, below 96 except after software writes CFM - hence two wraps). */
static void mj_fr_offset(MJGen *g, unsigned f) {
    JitBackend *b = g->b;
    if (f < 32) {
        jit_movi(b, JIT_T5, (uint64_t)f * sizeof(MercedFpReg));
        return;
    }
    JitLabel w1 = jit_label(b), w2 = jit_label(b);
    jit_ld_env(b, JIT_T5, MOFF(cfm), 8);
    jit_shri(b, JIT_T5, JIT_T5, 25);
    jit_opi(b, JIT_AND, JIT_T5, JIT_T5, 0x7F);
    jit_opi(b, JIT_ADD, JIT_T5, JIT_T5, f - 32);
    jit_bri(b, JIT_LTU, JIT_T5, 96, 64, w1);
    jit_opi(b, JIT_SUB, JIT_T5, JIT_T5, 96);
    jit_bri(b, JIT_LTU, JIT_T5, 96, 64, w2);
    jit_opi(b, JIT_SUB, JIT_T5, JIT_T5, 96);
    jit_bind(b, w2);
    jit_bind(b, w1);
    jit_opi(b, JIT_ADD, JIT_T5, JIT_T5, 32);
    jit_muli(b, JIT_T5, JIT_T5, (int32_t)sizeof(MercedFpReg));
}

/* fast_op()'s FOP_SETF_SIG / FOP_GETF_SIG with fast_slot()'s FP-disabled
 * check in front: inline, or mj_slot() when the bank is disabled. */
static void mj_gen_fpx(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t bva = js->ip & ~UINT64_C(0xF);
    unsigned r1 = tb->a1[s], r2 = tb->a2[s];
    bool setf = tb->op[s] == FOP_SETF_SIG;
    unsigned banks = fp_banks_used(bundle_units[tb->tmpl][s], tb->slots[s]);
    uint64_t disable = ((banks & 1u) ? PSR_DFL : 0) | ((banks & 2u) ? PSR_DFH : 0);
    JitLabel slow = jit_label(b), done = jit_label(b), called = jit_label(b);

    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    if (disable) {
        jit_ld_env(b, JIT_T4, MOFF(psr), 8);
        jit_opi(b, JIT_AND, JIT_T4, JIT_T4, (int64_t)disable);
        jit_bri(b, JIT_NE, JIT_T4, 0, 64, slow);
    }
    if (setf) {
        if (r1 >= 2) {                          /* fr_write() drops f0/f1 */
            mj_gr_read(g, r2, JIT_T0, JIT_T1);
            mj_fr_offset(g, r1);
            jit_st_envx(b, MOFF(fr) + FOFF(sig), JIT_T5, 1, JIT_T0, 8);
            jit_st_envxi(b, MOFF(fr) + FOFF(exp), JIT_T5, 1, 0x1003E, 4);
            /* sign = 0, nat = n2, padding = 0: the whole last word */
            jit_shli(b, JIT_T1, JIT_T1, 8 * (unsigned)(FOFF(nat) - FOFF(sign)));
            jit_st_envx(b, MOFF(fr) + FOFF(sign), JIT_T5, 1, JIT_T1, 4);
        }
    } else {
        if (r2 == 0) {
            jit_movi(b, JIT_T0, 0);
            jit_movi(b, JIT_T1, 0);
        } else if (r2 == 1) {
            jit_movi(b, JIT_T0, UINT64_C(0x8000000000000000));
            jit_movi(b, JIT_T1, 0);
        } else {
            mj_fr_offset(g, r2);
            jit_ld_envx(b, JIT_T0, MOFF(fr) + FOFF(sig), JIT_T5, 1, 8);
            jit_ld_envx(b, JIT_T1, MOFF(fr) + FOFF(nat), JIT_T5, 1, 1);
        }
        mj_gr_write(g, r1, JIT_T0, JIT_T1);
    }
    jit_jmp(b, done);

    jit_bind(b, slow);
    mj_gen_call(g, blk, i, false);
    jit_jmp(b, called);

    /* ran inline (or the predicate was false): finish as fast_slot() would */
    jit_bind(b, done);
    mj_end_skip(g, skip);
    mj_account(g, 1);
    jit_st_envi(b, MOFF(last_successful_bundle), (int64_t)bva, 8);
    jit_st_envi(b, MOFF(slot_stop_after), tb->stop[s], 1);
    jit_st_envi(b, MOFF(group_start), tb->stop[s], 1);
    jit_st_envi(b, MOFF(ip), (int64_t)mj_next_ip(js, tb), 8);
    jit_bind(b, called);
}

/* T(d) = significand of FR f (fr_read(): f0 = +0, f1 = 1.0).  Clobbers T5. */
static void mj_fr_sig(MJGen *g, unsigned f, JitReg d) {
    JitBackend *b = g->b;
    if (f == 0) {
        jit_movi(b, d, 0);
    } else if (f == 1) {
        jit_movi(b, d, UINT64_C(0x8000000000000000));
    } else {
        mj_fr_offset(g, f);
        jit_ld_envx(b, d, MOFF(fr) + FOFF(sig), JIT_T5, 1, 8);
    }
}

/* xma.l f1 = f3, f4, f2 as exec_f() does it: the low 64 bits of
 * f3.sig * f4.sig + f2.sig, an integer (exponent 0x1003E, positive, no
 * NaT), with fast_slot()'s FP-disabled check in front. */
static void mj_gen_xma(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s], bva = js->ip & ~UINT64_C(0xF);
    unsigned f1 = (unsigned)bits(raw, 6, 7), f2 = (unsigned)bits(raw, 13, 7);
    unsigned f3 = (unsigned)bits(raw, 20, 7), f4 = (unsigned)bits(raw, 27, 7);
    unsigned banks = fp_banks_used('F', raw);
    uint64_t disable = ((banks & 1u) ? PSR_DFL : 0) | ((banks & 2u) ? PSR_DFH : 0);
    JitLabel slow = jit_label(b), done = jit_label(b), called = jit_label(b);

    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    if (disable) {
        jit_ld_env(b, JIT_T4, MOFF(psr), 8);
        jit_opi(b, JIT_AND, JIT_T4, JIT_T4, (int64_t)disable);
        jit_bri(b, JIT_NE, JIT_T4, 0, 64, slow);
    }
    if (f1 >= 2) {                              /* fr_write() drops f0/f1 */
        mj_fr_sig(g, f3, JIT_T0);
        mj_fr_sig(g, f4, JIT_T2);
        jit_mul(b, JIT_T0, JIT_T0, JIT_T2);
        mj_fr_sig(g, f2, JIT_T2);
        jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_T2);
        mj_fr_offset(g, f1);
        jit_st_envx(b, MOFF(fr) + FOFF(sig), JIT_T5, 1, JIT_T0, 8);
        jit_st_envxi(b, MOFF(fr) + FOFF(exp), JIT_T5, 1, 0x1003E, 4);
        /* sign = 0, nat = 0, padding = 0: the whole last word */
        jit_st_envxi(b, MOFF(fr) + FOFF(sign), JIT_T5, 1, 0, 4);
    }
    jit_jmp(b, done);

    jit_bind(b, slow);
    mj_gen_call(g, blk, i, false);
    jit_jmp(b, called);

    jit_bind(b, done);
    mj_end_skip(g, skip);
    mj_account(g, 1);
    jit_st_envi(b, MOFF(last_successful_bundle), (int64_t)bva, 8);
    jit_st_envi(b, MOFF(slot_stop_after), tb->stop[s], 1);
    jit_st_envi(b, MOFF(group_start), tb->stop[s], 1);
    jit_st_envi(b, MOFF(ip), (int64_t)mj_next_ip(js, tb), 8);
    jit_bind(b, called);
}

/* exec_b()'s br.call target25 once its predicate is true: do_call() for
 * the slot at `ip`; `tb1` is the target with b1 in its low bits. */
static uintptr_t mj_call_native(Merced *m, uintptr_t ip, uintptr_t tb1) {
    m->ip = ip;
    do_call(m, (unsigned)(tb1 & 7), tb1 & ~UINT64_C(0xF));
    m->taken = 0;                   /* fast_slot() clears it after a branch */
    return 0;
}

/* br.call target25 (B5), as fast_slot() runs it - nothing it does can
 * fault, and the PSR conditions that would make it trap keep translated
 * code from running at all (mj_extras()).  Taken: the call, then the exit
 * to the target, chained to the callee's block - whose key is known: a
 * call leaves CFM with no rotation (sor = rrb = 0), so only PSR.bn. */
static void mj_gen_brcall(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s];
    uint64_t bva = js->ip & ~UINT64_C(0xF);
    int64_t disp = sext((bits(raw, 36, 1) << 20) | bits(raw, 13, 20), 21) << 4;
    uint64_t target = bva + (uint64_t)disp;
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    jit_call(g->b, (const void *)mj_call_native, js->ip, target | bits(raw, 6, 3));
    uint64_t key = g->key;
    g->key = key & (MJ_KEY_BN | MJ_KEY_BE);
    mj_exit(g, i, g->pending + 1, bva, true, 1, target);
    g->key = key;
    mj_end_skip(g, skip);
}

/* alloc r1 = ar.pfs, i, l, o, r inline (exec_m_sys()): the group-start
 * fault and a mandatory spill (rse_spill_for_frame()) go to mj_slot().
 * CFM's frame changes; a new sor changes the block key, so the block ends
 * after it.  r1 is in the new frame (mj_classify()), no out-of-frame guard. */
static void mj_gen_alloc(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    mj_forget_facts(g);
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s], bva = js->ip & ~UINT64_C(0xF);
    unsigned sof = (unsigned)bits(raw, 13, 7), sol = (unsigned)bits(raw, 20, 7);
    unsigned sor = (unsigned)bits(raw, 27, 4), r1 = (unsigned)bits(raw, 6, 7);
    JitLabel slow = jit_label(b), done = jit_label(b), called = jit_label(b);

    jit_ld_env(b, JIT_T4, MOFF(group_start), 1);       /* mj_gen_sync() set it */
    jit_bri(b, JIT_EQ, JIT_T4, 0, 32, slow);
    /* resident = bof_total + sof - rse_flushed_regs must stay <= 96 */
    jit_ld_env(b, JIT_T4, MOFF(bof_total), 8);
    jit_opi(b, JIT_ADD, JIT_T4, JIT_T4, sof);
    jit_ld_env(b, JIT_T5, MOFF(rse_flushed_regs), 8);
    jit_op(b, JIT_SUB, JIT_T4, JIT_T4, JIT_T5);
    jit_bri(b, JIT_GT, JIT_T4, MERCED_N_STACKED, 64, slow);
    jit_ld_env(b, JIT_T4, MOFF(cfm), 8);
    jit_opi(b, JIT_AND, JIT_T4, JIT_T4, ~(int64_t)0x3FFFF);
    jit_opi(b, JIT_OR, JIT_T4, JIT_T4, sof | sol << 7 | sor << 14);
    jit_st_env(b, MOFF(cfm), JIT_T4, 8);
    jit_ld_env(b, JIT_T0, MOFF(ar) + 8 * AR_PFS, 8);
    mj_gr_write(g, r1, JIT_T0, JIT_NREGS);
    MJFacts allocated = g->facts;
    allocated.sof_checked = sof;
    jit_jmp(b, done);

    jit_bind(b, slow);
    mj_gen_call(g, blk, i, false);
    jit_jmp(b, called);

    jit_bind(b, done);
    mj_account(g, 1);
    jit_st_envi(b, MOFF(last_successful_bundle), (int64_t)bva, 8);
    jit_st_envi(b, MOFF(slot_stop_after), tb->stop[s], 1);
    jit_st_envi(b, MOFF(group_start), tb->stop[s], 1);
    jit_st_envi(b, MOFF(ip), (int64_t)mj_next_ip(js, tb), 8);
    if (sor * 8 != g->sor8 && i + 1 < blk->n_slots)
        jit_reti(b, i + 1);                 /* new key: the next block */
    jit_bind(b, called);
    /* Both successful paths establish this frame and write a non-NaT PFS.
     * Faults and key changes leave via the helper or the return above. */
    g->facts = allocated;
}

/* exec_m_sys()'s interrupt-mask operations and empty data serialization.
 * Neither changes the translation key.  Enabling deliverable interrupts,
 * a privilege fault or a pending purge uses the full slot
 * helper and returns, so its effects are observed before another slot. */
static void mj_gen_sys(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned kind = mj_sys_kind(tb, js->slot);
    JitLabel slow = jit_label(b), done = jit_label(b);
    if (kind == MJ_SYS_SRLZD) {
        /* srlz.d is unpredicated in exec_m_sys(). */
        jit_ld_env(b, JIT_T0, MOFF(tlb_purge_pending), 4);
        jit_bri(b, JIT_NE, JIT_T0, 0, 32, slow);
        jit_st_envi(b, MOFF(psr_ic_inflight), 0, 1);
    } else {
        if (tb->qpr[js->slot]) mj_br_pred_false(g, tb->qpr[js->slot], done);
        jit_ld_env(b, JIT_T0, MOFF(psr), 8);
        jit_shri(b, JIT_T1, JIT_T0, PSR_CPL_SHIFT);
        jit_opi(b, JIT_AND, JIT_T1, JIT_T1, 3);
        jit_bri(b, JIT_NE, JIT_T1, 0, 32, slow);
        if (kind == MJ_SYS_SSM_I) {
            JitLabel check = jit_label(b), enable = jit_label(b);
            jit_ld_env(b, JIT_T1, MOFF(ext_pending_count), 2);
            jit_bri(b, JIT_NE, JIT_T1, 0, 32, check);
            jit_ld_env(b, JIT_T1, MOFF(timer_pending), 1);
            jit_bri(b, JIT_EQ, JIT_T1, 0, 32, enable);
            jit_bind(b, check);
            jit_call(b, (const void *)mj_irq_on_enable, 0, 0);
            jit_bri(b, JIT_NE, JIT_T0, 0, 64, slow);
            jit_ld_env(b, JIT_T0, MOFF(psr), 8);
            jit_bind(b, enable);
            /* PMI delivery depends on PSR.ic, not PSR.i, and the block's
             * timer budget prevents a new timer latch before its exit. */
            jit_opi(b, JIT_OR, JIT_T0, JIT_T0, PSR_I);
        } else {
            jit_opi(b, JIT_AND, JIT_T0, JIT_T0, ~(int64_t)PSR_I);
        }
        jit_st_env(b, MOFF(psr), JIT_T0, 8);
    }
    jit_jmp(b, done);
    jit_bind(b, slow);
    unsigned pending = g->pending;
    MJFacts facts = g->facts;
    mj_gen_sync(g, blk, i);
    mj_gen_call(g, blk, i, false);
    jit_reti(b, i + 1);
    g->pending = pending;
    g->facts = facts;           /* the system helper always leaves the block */
    jit_bind(b, done);
}

static void mj_gen_chk(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    JitLabel slow = jit_label(b), done = jit_label(b);
    if (tb->qpr[js->slot]) mj_br_pred_false(g, tb->qpr[js->slot], done);
    JitReg nat = mj_gr_read_nat(g, tb->a2[js->slot], JIT_T0, JIT_T1);
    if (nat == JIT_NREGS) {            /* known clear: never taken */
        jit_bind(b, slow);
        jit_bind(b, done);
        return;
    }
    jit_bri(b, JIT_NE, nat, 0, 64, slow);
    jit_jmp(b, done);
    jit_bind(b, slow);
    unsigned pending = g->pending;
    MJFacts facts = g->facts;
    mj_gen_sync(g, blk, i);
    mj_gen_call(g, blk, i, false);
    jit_reti(b, i + 1);
    g->pending = pending;
    g->facts = facts;           /* the recovery branch leaves the block */
    jit_bind(b, done);
}

/* The slow path of an inline slot: bring the CPU up to date and run the
 * slot through mj_slot() (mj_slot_fill() with `fill`: then enter the page in
 * the host TLB), then leave the block (it may have faulted). */
static void mj_gen_slow(MJGen *g, const MercedJitBlock *blk, unsigned i, bool fill) {
    unsigned pending = g->pending;
    MJFacts facts = g->facts;
    mj_gen_sync(g, blk, i);
    mj_gen_call(g, blk, i, fill);
    jit_reti(g->b, i + 1);
    g->pending = pending;
    g->facts = facts;
}

/* lfetch.fault (with or without a base update): exec_mem() checks the
 * translation unless PSR.ed defers it.  A host-TLB hit for the page means
 * that translation exists and is readable (a writable one is readable too:
 * every access-rights value with write has read), so no fault can follow;
 * anything else (NaT base, PSR.ed, a miss) goes to mj_slot_fill().  The
 * zeroing loops prefetch pages they only ever write. */
static void mj_gen_lfetch_fault(MJGen *g, MercedJit *j, const MercedJitBlock *blk,
                                unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s];
    unsigned major = (unsigned)bits(raw, 37, 4);
    bool update = major == 7 || bits(raw, 36, 1);
    JitLabel slow = jit_label(b), done = jit_label(b);
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    mj_gr_read(g, tb->a3[s], JIT_T0, JIT_T1);
    jit_bri(b, JIT_NE, JIT_T1, 0, 64, slow);
    jit_ld_env(b, JIT_T1, MOFF(psr), 8);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T1, (int64_t)PSR_ED);
    jit_bri(b, JIT_NE, JIT_T1, 0, 64, slow);
    if (j->direct_page) {
        JitLabel hit = jit_label(b), try_w = jit_label(b);
        mj_gen_htlb(g, j, 1, false, try_w);
        jit_jmp(b, hit);
        jit_bind(b, try_w);
        mj_gen_htlb(g, j, 1, true, slow);
        jit_bind(b, hit);
    } else {
        jit_jmp(b, slow);
    }
    if (update) {                               /* T0 = va survives the probe */
        JitReg nat = JIT_NREGS;
        if (major == 7) {
            int64_t i9 = sext((bits(raw, 36, 1) << 8) | (bits(raw, 27, 1) << 7) |
                              bits(raw, 13, 7), 9);
            jit_opi(b, JIT_ADD, JIT_T0, JIT_T0, i9);
        } else {
            nat = mj_gr_read_nat(g, tb->a2[s], JIT_T2, JIT_T3);
            jit_op(b, JIT_ADD, JIT_T0, JIT_T0, JIT_T2);
        }
        mj_gr_write(g, tb->a3[s], JIT_T0, nat);
    }
    jit_jmp(b, done);
    jit_bind(b, slow);
    mj_gen_slow(g, blk, i, j->direct_page != NULL);
    jit_bind(b, done);
    mj_end_skip(g, skip);
}

/* mov r1 = cr3 / mov r1 = psr (mj_movfrom_kind()); a Privileged Operation
 * fault (CPL above 0) is the interpreter's. */
static void mj_gen_movfrom(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s];
    JitLabel slow = jit_label(b), done = jit_label(b);
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    jit_ld_env(b, JIT_T0, MOFF(psr), 8);
    jit_shri(b, JIT_T1, JIT_T0, PSR_CPL_SHIFT);
    jit_opi(b, JIT_AND, JIT_T1, JIT_T1, 3);
    jit_bri(b, JIT_NE, JIT_T1, 0, 32, slow);
    if (mj_movfrom_kind(tb, s) == 1)
        jit_ld_env(b, JIT_T0, MOFF(cr) + 8 * (int32_t)bits(raw, 20, 7), 8);
    mj_gr_write(g, tb->a1[s], JIT_T0, JIT_NREGS);
    jit_jmp(b, done);
    jit_bind(b, slow);
    mj_gen_slow(g, blk, i, false);
    jit_bind(b, done);
    mj_end_skip(g, skip);
}

/* FMA's arithmetic is the interpreter's. Only a fault/trap needs the
 * per-slot epilogue here; successful execution joins the native accounting
 * batch. The block excludes PMU/cache observation and post-slot PSR traps. */
static uintptr_t mj_fma_native(Merced *m, uintptr_t packed, uintptr_t ip) {
    uint64_t raw = packed & ((UINT64_C(1) << 41) - 1);
    if (mj_stats_on) {
        MercedJit *j = ((MercedTranslationCache *)m->translation_cache)->jit;
        j->stats.helper_calls++;
        if (j->helper_profile)
            j->helper_profile[(3u << 10) | ((unsigned)bits(raw, 37, 4) << 6) |
                               (unsigned)bits(raw, 27, 6)]++;
    }
    m->ip = ip;
    m->slot_stop_after = packed >> 63;
    m->taken = 0;
    MercedStatus st = exec_fma(m, raw, 1);
    if (st != MERCED_OK) {
        MercedJit *j = ((MercedTranslationCache *)m->translation_cache)->jit;
        j->status = st;
        return 1;
    }
    if (!m->taken) return 0;
    m->ninsts++;
    if (!m->external_itc) itc_advance(m, m->slot_cycles);
    m->group_start = 1;
    m->taken = 0;
    return 1;
}

/* exec_fma()'s common case - fma/fms/fnma at the status field's precision
 * when that is 64 bits, wre and round to nearest - straight from a block.
 * Anything else (NaT, a denormal or unnormal operand that faults, results
 * merced_fp_fma_rne64() leaves to the general code, a trap to deliver)
 * returns 1 before changing any state, and mj_fma_native() runs it whole. */
#define MJ_FMA_NEG_PROD (UINT64_C(1) << 41)
#define MJ_FMA_NEG_ADD  (UINT64_C(1) << 42)
/* (flatten: the arithmetic inlined, without a call per FMA) */
static __attribute__((flatten)) uintptr_t mj_fma_rne(Merced *m, uintptr_t packed) {
    unsigned sh = 6u + 13u * (unsigned)((packed >> 34) & 3u);
    uint64_t fpsr = m->ar[AR_FPSR];
    if (((fpsr >> sh) & 0x3E) != 0x0E)
        return 1;
    static const MercedFpReg fixed[2] = {
        {0, 0, 0, 0}, {UINT64_C(0x8000000000000000), 0xFFFF, 0, 0}};
    unsigned rrb = CFM_RRB_FR(m->cfm);
#define MJ_FR(r) ((r) < 2 ? &fixed[r] \
                  : &m->fr[(r) < 32 ? (r) : 32 + ((r) - 32 + rrb) % 96])
    unsigned f1 = (unsigned)(packed >> 6) & 0x7Fu;
    unsigned f2 = (unsigned)(packed >> 13) & 0x7Fu;
    unsigned f3 = (unsigned)(packed >> 20) & 0x7Fu;
    unsigned f4 = (unsigned)(packed >> 27) & 0x7Fu;
    const MercedFpReg *a = MJ_FR(f3), *b = MJ_FR(f4), *c = MJ_FR(f2);
    if (a->nat | b->nat | c->nat)
        return 1;
    /* such an operand faults unless td or the denormal fault's disable
     * is set (fp_fault_enabled()); merced_fp_fma_rne64() takes it */
    bool td = ((fpsr >> sh) & (1u << 6)) != 0;
    if (!td && !(fpsr & 2u) &&
        (frc_denorm_or_unnormal(a) || frc_denorm_or_unnormal(b) ||
         frc_denorm_or_unnormal(c)))
        return 1;
    unsigned status;
    MercedFpReg res = merced_fp_fma_rne64(a, b, c,
                                          (packed & MJ_FMA_NEG_PROD) != 0,
                                          (packed & MJ_FMA_NEG_ADD) != 0, &status);
    if (status == MERCED_FP_RNE64_NONE)
        return 1;
    if (status) {
        /* fp_report() without the trap: I (and FPA) only, so it traps
         * unless td or the inexact trap's disable is set */
        if ((status & ~(unsigned)(MERCED_FP_I | MERCED_FP_FPA)) ||
            ((status & MERCED_FP_I) && !td && !((fpsr >> 5) & 1)))
            return 1;
        if (status & MERCED_FP_I)
            m->ar[AR_FPSR] = fpsr | (UINT64_C(1) << 5) << (sh + 7u);
    }
    if (f1 >= 2)
        m->fr[f1 < 32 ? f1 : 32 + (f1 - 32 + rrb) % 96] = res;
#undef MJ_FR
    return 0;
}

static void mj_gen_fma(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s];
    unsigned banks = fp_banks_used('F', raw);
    uint64_t disable = ((banks & 1u) ? PSR_DFL : 0) | ((banks & 2u) ? PSR_DFH : 0);
    JitLabel done = jit_label(b), slow = jit_label(b);
    if (tb->qpr[s]) mj_br_pred_false(g, tb->qpr[s], done);
    if (disable) {
        jit_ld_env(b, JIT_T0, MOFF(psr), 8);
        jit_opi(b, JIT_AND, JIT_T0, JIT_T0, (int64_t)disable);
        jit_bri(b, JIT_NE, JIT_T0, 0, 64, slow);
    }
    unsigned major = (unsigned)bits(raw, 37, 4);
    if (!(major & 1) && !bits(raw, 36, 1) && major >= 8 && major <= 0xD) {
        jit_call(b, (const void *)mj_fma_rne,
                 raw | (major >= 0xC ? MJ_FMA_NEG_PROD : 0) |
                 (major == 0xA ? MJ_FMA_NEG_ADD : 0), 0);
        jit_bri(b, JIT_EQ, JIT_T0, 0, 64, done);
    }
    jit_call(b, (const void *)mj_fma_native, raw | ((uint64_t)tb->stop[s] << 63), js->ip);
    jit_bri(b, JIT_EQ, JIT_T0, 0, 64, done);
    jit_reti(b, i + 1);
    jit_bind(b, slow);
    MJFacts facts = g->facts;
    mj_gen_call(g, blk, i, false);
    jit_reti(b, i + 1);
    g->facts = facts;           /* successful FMA does not change GRs or CFM */
    jit_bind(b, done);
}

/* An F-unit slot exec_f() runs, as mj_fma_native() runs an FMA; the
 * predicate is read here (fcmp.unc and fclass.unc clear their targets when
 * it is false).  Bits 48-53 of packed hold the qualifying predicate. */
static uintptr_t mj_f_native(Merced *m, uintptr_t packed, uintptr_t ip) {
    uint64_t raw = packed & ((UINT64_C(1) << 41) - 1);
    if (mj_stats_on) {
        MercedJit *j = ((MercedTranslationCache *)m->translation_cache)->jit;
        j->stats.helper_calls++;
        if (j->helper_profile)
            j->helper_profile[(3u << 10) | ((unsigned)bits(raw, 37, 4) << 6) |
                               (unsigned)bits(raw, 27, 6)]++;
    }
    m->ip = ip;
    m->slot_stop_after = packed >> 63;
    m->taken = 0;
    MercedStatus st = exec_f(m, raw, pr_read(m, (unsigned)(packed >> 48) & 0x3Fu));
    if (st != MERCED_OK) {
        MercedJit *j = ((MercedTranslationCache *)m->translation_cache)->jit;
        j->status = st;
        return 1;
    }
    if (!m->taken) return 0;
    m->ninsts++;
    if (!m->external_itc) itc_advance(m, m->slot_cycles);
    m->group_start = 1;
    m->taken = 0;
    return 1;
}

static void mj_gen_fop(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot;
    uint64_t raw = tb->slots[s];
    unsigned banks = fp_banks_used('F', raw);
    uint64_t disable = ((banks & 1u) ? PSR_DFL : 0) | ((banks & 2u) ? PSR_DFH : 0);
    JitLabel done = jit_label(b), slow = jit_label(b);
    if (disable) {
        /* fp_disabled_code() faults only with a true predicate; the
         * interpreter path sorts that out */
        jit_ld_env(b, JIT_T0, MOFF(psr), 8);
        jit_opi(b, JIT_AND, JIT_T0, JIT_T0, (int64_t)disable);
        jit_bri(b, JIT_NE, JIT_T0, 0, 64, slow);
    }
    jit_call(b, (const void *)mj_f_native,
             raw | ((uint64_t)tb->qpr[s] << 48) | ((uint64_t)tb->stop[s] << 63),
             js->ip);
    jit_bri(b, JIT_EQ, JIT_T0, 0, 64, done);
    jit_reti(b, i + 1);
    jit_bind(b, slow);
    MJFacts facts = g->facts;
    mj_gen_call(g, blk, i, false);
    jit_reti(b, i + 1);
    g->facts = facts;           /* F-unit operations change no GR or CFM */
    jit_bind(b, done);
}

static void mj_gen_ar(MJGen *g, const MercedJitBlock *blk, unsigned i) {
    JitBackend *b = g->b;
    const MercedJitSlot *js = &blk->slots[i];
    const MercedTbEntry *tb = &blk->tbs[js->bundle];
    unsigned s = js->slot, kind = mj_ar_kind(tb, s), ar = tb->a3[s];
    uint64_t raw = tb->slots[s];
    JitLabel slow = jit_label(b), done = jit_label(b), called = jit_label(b);
    JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
    if (kind == MJ_AR_READ) {
        if (ar == AR_ITC) {
            /* (the pending slots are charged: mj_gen_sync() ran first) */
            jit_ld_env(b, JIT_T0, MOFF(psr), 8);
            jit_brbit(b, JIT_T0, (unsigned)__builtin_ctzll(PSR_SI), true, slow);
        }
        jit_ld_env(b, JIT_T0, MOFF(ar) + 8 * (int32_t)ar, 8);
        mj_gr_write(g, tb->a1[s], JIT_T0, JIT_NREGS);
    } else {
        if (kind == MJ_AR_IMM) {
            jit_movi(b, JIT_T0, (uint64_t)sext((bits(raw, 36, 1) << 7) |
                                               bits(raw, 13, 7), 8));
        } else {
            mj_gr_read(g, tb->a2[s], JIT_T0, JIT_T1);
            jit_bri(b, JIT_NE, JIT_T1, 0, 64, slow);
        }
        if (ar == AR_EC) jit_opi(b, JIT_AND, JIT_T0, JIT_T0, 0x3F);
        jit_st_env(b, MOFF(ar) + 8 * (int32_t)ar, JIT_T0, 8);
    }
    jit_jmp(b, done);
    jit_bind(b, slow);
    mj_gen_call(g, blk, i, false);
    jit_jmp(b, called);
    jit_bind(b, done);
    mj_end_skip(g, skip);
    mj_account(g, 1);
    jit_st_envi(b, MOFF(last_successful_bundle), (int64_t)(js->ip & ~UINT64_C(0xF)), 8);
    jit_st_envi(b, MOFF(slot_stop_after), tb->stop[s], 1);
    jit_st_envi(b, MOFF(group_start), tb->stop[s], 1);
    jit_st_envi(b, MOFF(ip), (int64_t)mj_next_ip(js, tb), 8);
    jit_bind(b, called);
}

/* Emit the block's host code.  Returns NULL if the code buffer is full. */
static JitFn mj_codegen(MercedJit *j, MercedJitBlock *blk) {
    MJGen gen, *g = &gen;
    memset(g, 0, sizeof(*g));
    mj_forget_facts(g);
    g->b = j->be;
    g->j = j;
    g->key = blk->key;
    g->bn = (blk->key & MJ_KEY_BN) != 0;
    uint64_t cfm = blk->key & MJ_CFM_KEY_MASK;
    g->sor8 = CFM_SOR(cfm) * 8;
    g->rrb_gr = CFM_RRB_GR(cfm);
    g->rrb_pr = CFM_RRB_PR(cfm);
    g->sof = CFM_SOF(cfm);
    g->dyn_rrb = !(blk->key & MJ_KEY_STATIC_RRB);
    g->fw_ip = blk->fw_ip;
    JitBackend *b = g->b;

    jit_begin(b);
    for (unsigned i = 0; i < blk->n_slots; i++) {
        const MercedJitSlot *js = &blk->slots[i];
        const MercedTbEntry *tb = &blk->tbs[js->bundle];
        unsigned s = js->slot;
        uint64_t bva = js->ip & ~UINT64_C(0xF);
        g->last_stop = tb->stop[s];
        g->qp = tb->qpr[s];
        MJHow how = mj_classify(tb, s);
        unsigned oof_r = how == MJ_NOP || how == MJ_CALL || how == MJ_SYS ||
                         how == MJ_CHK || how == MJ_FMA || how == MJ_FOP ||
                         how == MJ_PBREAK ? 0
                       : mj_stacked_dest(tb, s);
        switch (how) {
        case MJ_NOP:
            j->stats.nop_slots++;
            g->pending++;
            break;

        case MJ_SYS:
            j->stats.native_slots++;
            mj_gen_sys(g, blk, i);
            g->pending++;
            break;

        case MJ_CHK:
            j->stats.native_slots++;
            mj_gen_chk(g, blk, i);
            g->pending++;
            break;

        case MJ_LFF:
            j->stats.native_slots++;
            if (oof_r) mj_gen_oof_guard(g, blk, i, oof_r);
            mj_gen_lfetch_fault(g, j, blk, i);
            g->pending++;
            break;

        case MJ_MOVFROM:
            j->stats.native_slots++;
            if (oof_r) mj_gen_oof_guard(g, blk, i, oof_r);
            mj_gen_movfrom(g, blk, i);
            g->pending++;
            break;

        case MJ_FMA:
            mj_gen_sync(g, blk, i);
            j->stats.direct_slots++;
            mj_gen_fma(g, blk, i);
            g->pending = 1;
            break;

        case MJ_PBREAK: {
            j->stats.native_slots++;
            JitLabel skip = jit_label(g->b);
            mj_br_pred_false(g, tb->qpr[s], skip);
            mj_gen_slow(g, blk, i, false);      /* the break: always leaves */
            jit_bind(g->b, skip);
            g->pending++;
            break;
        }

        case MJ_FOP:
            mj_gen_sync(g, blk, i);
            j->stats.direct_slots++;
            mj_gen_fop(g, blk, i);
            g->pending = 1;
            break;

        case MJ_ALLOC:
            mj_gen_sync(g, blk, i);
            j->stats.direct_slots++;
            mj_gen_alloc(g, blk, i);
            g->pending = 0;
            break;

        case MJ_BRCALL:
            j->stats.native_slots++;
            mj_gen_brcall(g, blk, i);
            g->pending++;                       /* not taken: falls through */
            break;

        case MJ_XMA:
            mj_gen_sync(g, blk, i);
            j->stats.direct_slots++;
            mj_gen_xma(g, blk, i);
            g->pending = 0;
            break;

        case MJ_FPX:
        case MJ_AR:
            if (oof_r) mj_gen_oof_guard(g, blk, i, oof_r);
            mj_gen_sync(g, blk, i);
            j->stats.direct_slots++;
            if (how == MJ_AR) mj_gen_ar(g, blk, i);
            else             mj_gen_fpx(g, blk, i);
            g->pending = 0;
            break;

        case MJ_CALL:
        case MJ_MEM:
            if (how == MJ_MEM && mj_direct_mem_ok(j, tb, s)) {
                MjMem d;
                mj_mem_desc(tb, s, &d);
                bool batch = d.kind < MJM_FP_SPILL;
                if (oof_r) mj_gen_oof_guard(g, blk, i, oof_r);
                if (!batch) mj_gen_sync(g, blk, i);
                j->stats.direct_slots++;
                mj_gen_mem(g, j, blk, i);
                g->pending = batch ? g->pending + 1 : 0;
            } else {
                mj_gen_sync(g, blk, i);
                j->stats.helper_slots++;
                mj_gen_call(g, blk, i, false);
                g->pending = 0;
            }
            break;

        case MJ_NATIVE:
            j->stats.native_slots++;
            if (oof_r) mj_gen_oof_guard(g, blk, i, oof_r);
            if (tb->kind[s] == SLOT_X) {
                mj_gen_movl(g, tb, s);
            } else switch (tb->op[s]) {
            case FOP_GENERIC:
                if (mj_native_a(tb, s) == MJ_A_P4 || mj_native_a(tb, s) == MJ_A_LFETCH)
                    mj_gen_a(g, tb, s);
                else if (mj_native_a(tb, s) == MJ_A_PCMP)
                    mj_gen_pcmp(g, tb, s);
                else if (bits(tb->slots[s], 37, 4) == 0 &&
                         bits(tb->slots[s], 33, 3) == 3 && bundle_units[tb->tmpl][s] == 'I')
                    mj_gen_movpr(g, blk, i);
                else
                    mj_gen_i(g, tb, s);
                break;
            case FOP_CMP: mj_gen_cmp(g, tb, s); break;
            case FOP_EXT: mj_gen_ext(g, tb, s); break;
            case FOP_BR_COND: {
                uint64_t target = bva + (uint64_t)(int64_t)tb->imm[s];
                JitLabel skip = mj_skip_unless_qp(g, tb->qpr[s]);
                mj_exit(g, i, g->pending + 1, bva, true, 1, target);
                mj_end_skip(g, skip);
                break;
            }
            case FOP_BR_CLOOP: {
                uint64_t target = bva + (uint64_t)(int64_t)tb->imm[s];
                JitLabel skip = jit_label(b);
                jit_ld_env(b, JIT_T4, MOFF(ar) + 8 * AR_LC, 8);
                jit_bri(b, JIT_EQ, JIT_T4, 0, 64, skip);
                jit_addi_env(b, MOFF(ar) + 8 * AR_LC, -1);
                mj_exit(g, i, g->pending + 1, bva, true, 1, target);
                jit_bind(b, skip);
                break;
            }
            default: mj_gen_alu(g, tb, s); break;
            }
            g->pending++;
            break;
        }
    }

    /* fell off the end of the block */
    {
        unsigned last = blk->n_slots - 1;
        const MercedJitSlot *js = &blk->slots[last];
        const MercedTbEntry *tb = &blk->tbs[js->bundle];
        MJHow how = mj_classify(tb, js->slot);
        bool native_last = how == MJ_NATIVE || how == MJ_NOP || how == MJ_BRCALL;
        if (g->pending || native_last)
            mj_exit(g, last, g->pending, js->ip & ~UINT64_C(0xF), true,
                    tb->stop[js->slot], mj_next_ip(js, tb));
        else
            mj_exit(g, last, 0, 0, false, 0, 0);
    }
    return jit_end(b);
}

/* ── translation ──────────────────────────────────────────────────────── */

static bool mj_sal_shim_bundle(uint64_t bva) {
    return (bva & UINT64_C(0x1FFFFFFFFFFFFFF0)) == UINT64_C(0x00000000FFF05000);
}

/* Fetch and decode the bundle at (va, pa) into tb, as merced_step() would. */
static void mj_fetch_bundle(Merced *m, MercedTbEntry *tb, uint64_t va,
                            uint64_t pa) {
    uint64_t lo = phys_fetch(m, pa, 8);
    uint64_t hi = phys_fetch(m, pa + 8, 8);
    memset(tb, 0, sizeof(*tb));
    tb->va = va;
    tb->pa = pa;
    tb->lo = lo;
    tb->hi = hi;
    tb->tmpl = (uint8_t)(lo & 0x1F);
    tb->slots[0] = (lo >> 5) & 0x1FFFFFFFFFFull;
    tb->slots[1] = ((lo >> 46) | (hi << 18)) & 0x1FFFFFFFFFFull;
    tb->slots[2] = (hi >> 23) & 0x1FFFFFFFFFFull;
    tb_decode(tb);
    tb->valid = true;
}

/* Whether an M-unit slot may write memory: integer and FP stores (x6
 * 30-3B), and the semaphores (CMPXCHG, XCHG, FETCHADD).  Erring towards
 * "yes" only makes idle detection more conservative. */
static bool mj_slot_stores(char unit, uint64_t raw) {
    if (unit != 'M') return false;
    unsigned major = (unsigned)(raw >> 37) & 0xF, x6 = (unsigned)(raw >> 30) & 0x3F;
    bool x = (raw >> 27) & 1, mb = (raw >> 36) & 1;
    if (major < 4) return false;
    if ((major == 4 || major == 6) && x && !mb)      /* semaphores, getf/setf */
        return major == 4 && !(x6 >= 0x1C && x6 <= 0x1F);
    if ((major == 4 || major == 6) && x)              /* ldfp pairs etc.: loads */
        return false;
    return x6 >= 0x30;
}

static MercedJitBlock *mj_translate(Merced *m, MercedJit *j, uint64_t ip,
                                   uint64_t pa_bundle, uint64_t key,
                                   unsigned max_slots) {
    MercedTranslationCache *tc = m->translation_cache;
    MercedTbEntry tbs[MJ_MAX_BUNDLES];
    MercedJitSlot slots[MJ_MAX_SLOTS];
    unsigned nb = 0, ns = 0;
    uint64_t bva0 = ip & ~UINT64_C(0xF);
    uint64_t page_end = (bva0 | UINT64_C(0xFFF)) + 1;
    bool done = false;

    for (uint64_t bva = bva0; !done && nb < MJ_MAX_BUNDLES && bva < page_end;
         bva += 16) {
        if (mj_sal_shim_bundle(bva))
            break;
        MercedTbEntry *tb = &tbs[nb];
        mj_fetch_bundle(m, tb, bva, pa_bundle + (bva - bva0));
        if (tb->reserved)
            break;
        unsigned first = nb == 0 ? (unsigned)(ip & 0xF) : 0;
        if (first == 0 && tb->slow_slot0)
            break;
        for (unsigned s = first; s < 3; s++) {
            slots[ns].ip = bva | s;
            slots[ns].bundle = (uint8_t)nb;
            slots[ns].slot = (uint8_t)s;
            ns++;
            if (mj_ends_block(tb, s) || ns == max_slots) { done = true; break; }
            if (tb->kind[s] == SLOT_X) break;
        }
        nb++;
    }

    MercedJitBlock *blk = calloc(1, sizeof(*blk) + nb * sizeof(MercedTbEntry) +
                                    ns * sizeof(MercedJitSlot));
    if (!blk) return NULL;
    blk->tbs = (MercedTbEntry *)(blk + 1);
    blk->slots = (MercedJitSlot *)(blk->tbs + nb);
    memcpy(blk->tbs, tbs, nb * sizeof(MercedTbEntry));
    memcpy(blk->slots, slots, ns * sizeof(MercedJitSlot));
    blk->va = ip;
    blk->pa = pa_bundle;
    blk->key = key;
    blk->code_ed = tc->fetch_ed;
    blk->n_bundles = nb;
    blk->n_slots = ns;
    for (unsigned i = 0; i < ns; i++) {
        const MercedTbEntry *tb = &blk->tbs[slots[i].bundle];
        if (mj_slot_stores(bundle_units[tb->tmpl][slots[i].slot], tb->slots[slots[i].slot]))
            blk->stores = true;
    }
    blk->tgen = tc_tgen(m, tc, blk->va);
    blk->pgidx = tb_page_index(pa_bundle);
    blk->code_gen = tc->page_generation[blk->pgidx];

    blk->fw_ip = firmware_runtime_ip(m, ip) ||
                 firmware_runtime_ip(m, (ip & ~UINT64_C(0xF)) + 16 * blk->n_bundles - 1);
    if (ns) {
        size_t before = jit_backend_used(j->be);
        blk->code = mj_codegen(j, blk);
        j->stats.code_bytes += jit_backend_used(j->be) - before;
#ifdef __linux__
        /* MERCED_JIT_PERFMAP=1: name each block for perf (/tmp/perf-PID.map) */
        {
            static FILE *pm;
            static int pm_state;
            if (!pm_state) {
                pm_state = getenv("MERCED_JIT_PERFMAP") ? 1 : -1;
                if (pm_state > 0) {
                    char name[64];
                    snprintf(name, sizeof(name), "/tmp/perf-%d.map", (int)getpid());
                    pm = fopen(name, "w");
                }
            }
            if (pm && blk->code)
                fprintf(pm, "%" PRIxPTR " %zx ia64_%" PRIX64 "\n",
                        (uintptr_t)blk->code, jit_backend_used(j->be) - before, ip);
        }
#endif
        /* MERCED_JIT_DUMP=VA[,VA...]: write the host code of blocks at guest VA to
         * merced-jit-VA-N.bin (objdump -D -b binary -m i386:x86-64) */
        {
            /* (a comma-separated list of VAs, up to 64) */
            static uint64_t dump_va[64];
            static int dump_n = -1;
            if (dump_n < 0) {
                const char *e = getenv("MERCED_JIT_DUMP");
                dump_n = 0;
                while (e && *e && dump_n < 64) {
                    char *end;
                    dump_va[dump_n++] = strtoull(e, &end, 16);
                    e = *end == ',' ? end + 1 : "";
                }
            }
            bool dump = false;
            for (int k = 0; k < dump_n; k++)
                dump |= ip == dump_va[k];
            if (dump && blk->code) {
                static unsigned n;
                char name[64];
                snprintf(name, sizeof(name), "merced-jit-%" PRIX64 "-%u.bin", ip, n++);
                FILE *f = fopen(name, "wb");
                if (f) {
                    fwrite((const void *)(uintptr_t)blk->code,
                           jit_backend_used(j->be) - before, 1, f);
                    fclose(f);
                }
            }
        }
        if (!blk->code) {
            j->stats.flush_full++;
            /* out of code space: start over with an empty cache */
            free(blk);
            mj_flush(j);
            return NULL;
        }
    }
    j->stats.compiled++;
    if (j->comp_prof) {
        struct MjCompProf *c = &j->comp_prof[((ip >> 4) ^ (ip >> 20)) & 0xFFFF];
        if (c->ip != ip) { c->ip = ip; c->key = key; c->n = 0; c->keychanges = 0; }
        if (c->key != key) { c->keychanges++; c->key = key; }
        c->n++;
    }
    blk->all_next = j->all;
    j->all = blk;
    if (max_slots < MJ_MAX_SLOTS) {
        blk->tail = true;
        unsigned h = mj_tail_index(ip, key, max_slots);
        blk->hash_next = j->tail_hash[h];
        j->tail_hash[h] = blk;
        return blk;
    }
    unsigned h = mj_hash(ip, key);
    blk->hash_next = j->hash[h];
    j->hash[h] = blk;
    return blk;
}

static void mj_unlink(MercedJit *j, MercedJitBlock *blk) {
    blk->dead = true;
    if (j->jmp_cache[mj_jmp_index(blk->va)] == blk)
        j->jmp_cache[mj_jmp_index(blk->va)] = NULL;
    MercedJitBlock **pp = blk->tail
        ? &j->tail_hash[mj_tail_index(blk->va, blk->key, blk->n_slots)]
        : &j->hash[mj_hash(blk->va, blk->key)];
    while (*pp && *pp != blk) pp = &(*pp)->hash_next;
    if (*pp) *pp = blk->hash_next;
    /* stays on j->all (its code stays in the buffer) until the next flush */
}

/* Are the bytes blk was translated from still in memory? */
static bool mj_bytes_match(Merced *m, const MercedJitBlock *blk) {
    for (unsigned i = 0; i < blk->n_bundles; i++) {
        const MercedTbEntry *tb = &blk->tbs[i];
        if (phys_fetch(m, tb->pa, 8) != tb->lo ||
            phys_fetch(m, tb->pa + 8, 8) != tb->hi)
            return false;
    }
    return true;
}

/* ── dispatch ─────────────────────────────────────────────────────────── */

typedef enum {
    MJ_INTERPRET,           /* run this slot through fast_step() */
    MJ_RUN,                 /* run *out */
    MJ_FETCH_FAULT,         /* the fetch translation faulted: *st, 1 slot */
} MJEnter;

/* The first n slots of full, a block mj_enter() has just checked against
 * the current translation and code bytes, as a block of their own: the end
 * of a run then executes translated rather than slot by slot in the
 * interpreter.  Same slots, same order, same accounting - a block simply
 * ends early, as one does at any branch.  NULL to interpret instead. */
static MercedJitBlock *mj_tail(Merced *m, MercedJit *j, MercedJitBlock *full,
                               unsigned n) {
    uint64_t ip = full->va, key = full->key;
    uint32_t tgen = full->tgen, cg = full->code_gen;
    bool ed = full->code_ed;
    MercedJitBlock *t = full->tails ? full->tails[n] : NULL;
    if (!t || t->dead) {
        t = j->tail_hash[mj_tail_index(ip, key, n)];
        while (t && !(t->va == ip && t->key == key && t->n_slots == n))
            t = t->hash_next;
    }
    if (t && (t->pa != full->pa || t->n_bundles > full->n_bundles)) {
        mj_unlink(j, t);
        t = NULL;
    }
    if (t && t->code_gen != full->code_gen) {
        /* full's bytes were just verified; this prefix is still good if it
         * was translated from the same ones */
        for (unsigned i = 0; t && i < t->n_bundles; i++)
            if (t->tbs[i].lo != full->tbs[i].lo || t->tbs[i].hi != full->tbs[i].hi) {
                mj_unlink(j, t);
                t = NULL;
            }
        if (t) t->code_gen = full->code_gen;
    }
    if (!t) {
        uint64_t flushes = j->stats.flushes;
        t = mj_translate(m, j, ip, full->pa, key, n);   /* may flush (free) full */
        if (!t) return NULL;
        if (t->n_slots != n) {      /* can't happen: full had more slots */
            mj_unlink(j, t);
            return NULL;
        }
        t->code_gen = cg;
        if (j->stats.flushes != flushes)
            full = NULL;            /* freed: nothing to note it in */
    }
    if (full && (full->tails ||
                 (full->tails = calloc(MJ_MAX_SLOTS, sizeof(*full->tails)))))
        full->tails[n] = t;
    t->tgen = tgen;
    t->code_ed = ed;
    return t;
}

static MJEnter mj_enter(Merced *m, MercedTranslationCache *tc, MercedJit *j,
                        unsigned budget, unsigned full_budget,
                        uint64_t stop_lo, uint64_t stop_hi,
                        MercedJitBlock **out, MercedStatus *st) {
    uint64_t ip = m->ip;
    uint64_t bva = ip & ~UINT64_C(0xF);
    if (m->psr & PSR_IS) { j->stats.why_is++; return MJ_INTERPRET; }
    if (mj_irq_blocks(m)) { j->stats.why_irq++; return MJ_INTERPRET; }
    if (mj_extras(m)) {
        j->stats.why_extras++;
        if (mj_stats_on) {
            static const uint64_t bit[6] = { PSR_IS, PSR_DB, PSR_ONE_SHOT,
                                             PSR_LP, PSR_TB, PSR_SS };
            for (int k = 0; k < 6; k++)
                if ((m->psr & bit[k]) && (k != 1 || debug_active(m)))
                    j->stats.why_x[k]++;
            if (pmu_count_on) j->stats.why_x[6]++;
            if (m->cache.observe) j->stats.why_x[7]++;
            if (fetch_uncached(m)) j->stats.why_x[8]++;
        }
        return MJ_INTERPRET;
    }
    if ((ip & 0xF) > 2 || mj_sal_shim_bundle(bva))
        return MJ_INTERPRET;
    tgen_update(m, tc);

    uint64_t key = mj_key(m);
    MercedJitBlock **jc = &j->jmp_cache[mj_jmp_index(ip)];
    MercedJitBlock *blk = *jc;
    if (!blk || blk->va != ip || blk->key != key) {
        blk = j->hash[mj_hash(ip, key)];
        while (blk && !(blk->va == ip && blk->key == key))
            blk = blk->hash_next;
        if (blk) *jc = blk;
    }
    /* A short remainder at the platform's interrupt-poll boundary should
     * not populate the cache with overlapping blocks for every interior
     * slot. Existing small blocks are still usable; new translations wait
     * for a full budget. The interpreter finishes this quantum exactly. */
    if (!blk && budget < MJ_MAX_SLOTS && budget != full_budget)
        return MJ_INTERPRET;
    if (blk && blk->n_slots &&
        mj_timer_in_window(m, blk->n_slots < budget ? blk->n_slots : budget))
        return MJ_INTERPRET;

    /* Instruction-fetch translation, as merced_step() would find it. */
    if (!blk || blk->tgen != tc->tgen_r[ip >> 61]) {
        uint64_t pa;
        const MercedTbEntry *tbe = &tc->entry[tb_index(bva)];
        if (m->bundle_cache_valid && m->bundle_cache_translation_valid &&
            m->bundle_cache_va == bva) {
            pa = m->bundle_cache_pa;
            tc->fetch_ed = tc->bundle_ed;
        } else if (tbe->valid && tbe->va == bva &&
                   tbe->translation_generation == tc->tgen_r[bva >> 61] &&
                   tbe->code_generation ==
                       tc->page_generation[tb_page_index(tbe->pa)]) {
            pa = tbe->pa;
            tc->fetch_ed = tbe->code_ed;
        } else if (!(m->psr & PSR_IT)) {
            pa = bva & MERCED_PHYS_MASK;
            tc->fetch_ed = false;
        } else if (!va_translate(m, bva, true, false, ISR_X, &pa, st)) {
            return MJ_FETCH_FAULT;
        }
        if (blk) {
            j->stats.retranslate++;
            if (blk->pa == pa) {
                blk->tgen = tc->tgen_r[ip >> 61];
                blk->code_ed = tc->fetch_ed;
            } else {
                mj_unlink(j, blk);
                blk = NULL;
                j->stats.comp_pa++;
            }
        } else {
            j->stats.comp_new++;
            if (ip & 0xF) j->stats.mid_entry++;
        }
        if (!blk) {
            blk = mj_translate(m, j, ip, pa, key, MJ_MAX_SLOTS);
            if (!blk) return MJ_INTERPRET;
        }
    }

    tc->fetch_ed = blk->code_ed;
    /* Code bytes */
    uint32_t cg = tc->page_generation[tb_page_index(blk->pa)];
    if (blk->code_gen != cg) {
        if (mj_bytes_match(m, blk)) {
            blk->code_gen = cg;
            j->stats.reverify_ok++;
        } else {
            j->stats.reverify_fail++;
            j->stats.comp_bytes++;
            uint64_t pa = blk->pa;
            mj_unlink(j, blk);
            blk = mj_translate(m, j, ip, pa, key, MJ_MAX_SLOTS);
            if (!blk) return MJ_INTERPRET;
        }
    }

    if (!blk->n_slots) { j->stats.why_empty++; return MJ_INTERPRET; }
    if (blk->n_slots > budget) {
        /* The run ends inside this block: its first `budget` slots */
        blk = mj_tail(m, j, blk, budget);
        if (!blk) return MJ_INTERPRET;
    }
    if (mj_timer_in_window(m, blk->n_slots)) {
        j->stats.why_budget++;
        return MJ_INTERPRET;
    }
    if (stop_hi > stop_lo) {
        uint64_t page = bva & ~UINT64_C(0xFFF);
        if (page < stop_hi && page + 0x1000 > stop_lo)
            return MJ_INTERPRET;
    }
    *out = blk;
    return MJ_RUN;
}

/* How many slots may run from here: the budget, and fewer than would
 * reach cr.itm (mj_timer_in_window()). */
static uint32_t mj_chain_left(const Merced *m, unsigned budget) {
    uint64_t left = budget;
    uint64_t deadline = m->cr[CR_ITM], itc = m->ar[AR_ITC];
    if (!m->external_itc && deadline && (int64_t)(itc - deadline) < 0) {
        uint64_t sc = m->slot_cycles ? m->slot_cycles : 1;
        uint64_t t = (deadline - itc - 1) / sc;
        if (t < left) left = t;
    }
    return (uint32_t)left;
}

static MercedStatus mj_run(Merced *m, MercedTranslationCache *tc,
                           unsigned max_slots, unsigned *executed,
                           uint64_t stop_mask, uint64_t stop_value,
                           uint64_t stop_lo, uint64_t stop_hi) {
    MercedJit *j = tc->jit;
    unsigned n = 0;
    MercedStatus st = MERCED_OK;
    tc->exit_request = false;
    j->itc_step = m->external_itc ? 0 : m->slot_cycles;
    while (n < max_slots) {
        MercedJitBlock *blk = NULL;
        MJEnter how = stop_mask ? MJ_INTERPRET
                                : mj_enter(m, tc, j, max_slots - n, max_slots,
                                           stop_lo, stop_hi, &blk, &st);
        if (how == MJ_RUN) {
            j->status = MERCED_OK;
            j->in_block = true;
            mj_ctx_sync(m, j);
            bool stores = blk->stores;
            j->chain_left = stop_hi > stop_lo ? 0 : mj_chain_left(m, max_slots - n);
            j->chain_bias = 0;
            uint32_t chain_start = j->chain_left;
            unsigned k = (unsigned)blk->code(m);
            k += chain_start - j->chain_left - j->chain_bias;
            j->in_block = false;
            if (j->flush_pending)
                mj_flush(j);
            st = j->status;
            if (k == 0) {           /* its first slot is the interpreter's */
                st = fast_step(m, tc);
                k = 1;
            }
            n += k;
            j->dirty += stores;     /* a pending flush may have freed blk */
            j->stats.blocks_run++;
            j->stats.slots_jit += k;
        } else if (how == MJ_FETCH_FAULT) {
            n++;
            j->dirty++;
        } else {
            st = fast_step(m, tc);
            n++;
            j->dirty++;
            j->stats.slots_interp++;
        }
        if (st != MERCED_OK || tc->exit_request ||
            (stop_mask && (m->ip & stop_mask) == stop_value) ||
            (m->ip >= stop_lo && m->ip < stop_hi))
            break;
    }
    if (executed)
        *executed = n;
    return st;
}

/* ── public ───────────────────────────────────────────────────────────── */

static void mj_print_stats(void) {
    MercedJit *j = mj_stats_jit;
    if (!j) return;
    uint64_t slots = j->stats.slots_jit + j->stats.slots_interp;
    uint64_t tr = j->stats.native_slots + j->stats.helper_slots +
                  j->stats.nop_slots + j->stats.direct_slots;
    fprintf(stderr,
            "merced-jit: blocks compiled=%" PRIu64 " run=%" PRIu64
            " flushes=%" PRIu64 "\n"
            "merced-jit: slots run translated=%" PRIu64 " (%.1f%%)"
            " interpreted=%" PRIu64 " helper calls=%" PRIu64 "\n"
            "merced-jit: translated slots native=%" PRIu64 " nop=%" PRIu64
            " direct=%" PRIu64 " helper=%" PRIu64 " (%.1f%% helper)\n"
            "merced-jit: re-checks bytes ok=%" PRIu64 " changed=%" PRIu64
            " fetch translations=%" PRIu64 "\n",
            j->stats.compiled, j->stats.blocks_run, j->stats.flushes,
            j->stats.slots_jit, slots ? 100.0 * j->stats.slots_jit / slots : 0.0,
            j->stats.slots_interp, j->stats.helper_calls,
            j->stats.native_slots, j->stats.nop_slots, j->stats.direct_slots,
            j->stats.helper_slots,
            tr ? 100.0 * j->stats.helper_slots / tr : 0.0,
            j->stats.reverify_ok, j->stats.reverify_fail,
            j->stats.retranslate);
    fprintf(stderr, "merced-jit: chained block transitions=%" PRIu64 "\n",
            j->stats.chained);
    fprintf(stderr, "merced-jit: interpreted because IA-32=%" PRIu64
            " interrupt pending=%" PRIu64 " PSR/PMU/cache model=%" PRIu64
            " budget/timer=%" PRIu64 " untranslatable=%" PRIu64 "\n",
            j->stats.why_is, j->stats.why_irq, j->stats.why_extras,
            j->stats.why_budget, j->stats.why_empty);
    fprintf(stderr, "merced-jit: compiles: no block=%" PRIu64 " (entering mid-bundle %"
            PRIu64 ") physical page moved=%" PRIu64 " bytes changed=%" PRIu64 "\n",
            j->stats.comp_new, j->stats.mid_entry, j->stats.comp_pa,
            j->stats.comp_bytes);
    fprintf(stderr, "merced-jit: flushes for a full code buffer=%" PRIu64
            " code bytes/block=%.0f\n", j->stats.flush_full,
            j->stats.compiled ? (double)j->stats.code_bytes / j->stats.compiled : 0.0);
    fprintf(stderr, "merced-jit: memory slow path=%" PRIu64 " fills=%" PRIu64
            " not cacheable=%" PRIu64 " not RAM=%" PRIu64 "\n",
            j->stats.mem_slow, j->stats.mem_fill, j->stats.mem_nofill_xlate,
            j->stats.mem_nofill_page);
    for (int k = 0; k < 6; k++) {
        unsigned best = 0;
        for (unsigned i = 1; i < 4096; i++)
            if (j->stats.nofill_mb[i] > j->stats.nofill_mb[best]) best = i;
        if (!j->stats.nofill_mb[best]) break;
        fprintf(stderr, "merced-jit: not-RAM accesses at PA %03X00000: %" PRIu64 "\n",
                best, j->stats.nofill_mb[best]);
        j->stats.nofill_mb[best] = 0;
    }
    fprintf(stderr, "merced-jit: host TLB misses: empty=%" PRIu64 " other-page=%" PRIu64
            " context=%" PRIu64 " misaligned/nat=%" PRIu64 " alat=%" PRIu64
            " other=%" PRIu64 "\n",
            j->stats.miss[0], j->stats.miss[1], j->stats.miss[2], j->stats.miss[6],
            j->stats.miss[7], j->stats.miss[8]);
    fprintf(stderr, "merced-jit: extras: IS=%" PRIu64 " DB=%" PRIu64 " one-shot=%" PRIu64
            " LP=%" PRIu64 " TB=%" PRIu64 " SS=%" PRIu64 " PMU=%" PRIu64
            " observe=%" PRIu64 " fetch-uncached=%" PRIu64 "\n",
            j->stats.why_x[0], j->stats.why_x[1], j->stats.why_x[2], j->stats.why_x[3],
            j->stats.why_x[4], j->stats.why_x[5], j->stats.why_x[6], j->stats.why_x[7],
            j->stats.why_x[8]);
    if (j->comp_prof) {
        for (int k = 0; k < 8; k++) {
            int best = -1;
            for (int i = 0; i < 65536; i++)
                if (j->comp_prof[i].n && (best < 0 || j->comp_prof[i].n > j->comp_prof[best].n))
                    best = i;
            if (best < 0) break;
            fprintf(stderr, "merced-jit: compiled %u times (key changed %u): ip=%016" PRIX64
                    " key=%016" PRIX64 "\n", j->comp_prof[best].n,
                    j->comp_prof[best].keychanges, j->comp_prof[best].ip, j->comp_prof[best].key);
            j->comp_prof[best].n = 0;
        }
    }
    if (!j->helper_profile) return;
    fprintf(stderr, "merced-jit: top helper-executed encodings "
            "(unit major x6 [fast_op?]):\n");
    for (int k = 0; k < 25; k++) {
        unsigned best = 0;
        for (unsigned i = 1; i < 5u << 10; i++)
            if (j->helper_profile[i] > j->helper_profile[best]) best = i;
        if (!j->helper_profile[best]) break;
        fprintf(stderr, "merced-jit:   %c maj=%X x6=%02X  %12" PRIu64
                " (%.1f%%)  e.g. raw=%011" PRIX64 " ip=%016" PRIX64 "\n",
                "MIBFX"[best >> 10], (best >> 6) & 0xF,
                best & 0x3F, j->helper_profile[best],
                100.0 * j->helper_profile[best] / j->stats.helper_calls,
                j->helper_sample ? j->helper_sample[2 * best] : 0,
                j->helper_sample ? j->helper_sample[2 * best + 1] : 0);
        j->helper_profile[best] = 0;
    }
}

MercedAccel merced_set_accel(Merced *m, MercedAccel accel) {
    MercedTranslationCache *tc = m->translation_cache;
    if (!tc) return MERCED_ACCEL_INTERPRETER;
    if (accel != MERCED_ACCEL_JIT) {
        if (tc->jit) tc->jit->enabled = false;
        return MERCED_ACCEL_INTERPRETER;
    }
    if (!tc->jit) {
        MercedJit *j = calloc(1, sizeof(*j));
        if (!j) return MERCED_ACCEL_INTERPRETER;
        j->be = jit_backend_new(MJ_CODE_SIZE);
        if (!j->be) {
            free(j);
            fprintf(stderr, "merced: no JIT backend for this host (%s), or no "
                    "executable memory; using the interpreter\n",
                    jit_backend_name());
            return MERCED_ACCEL_INTERPRETER;
        }
        j->tc = tc;
        tc->jit = j;
        /* generated code addresses MercedJit (and the translation cache,
         * when it is near) from a base register */
        jit_backend_set_base(j->be, j);
        if (getenv("MERCED_JIT_STATS") && !mj_stats_jit) {
            mj_stats_on = true;
            static bool registered;
            mj_stats_jit = j;
            j->helper_profile = calloc(5u << 10, sizeof(uint64_t));
            j->helper_sample = calloc(10u << 10, sizeof(uint64_t));
            j->comp_prof = calloc(65536, sizeof(*j->comp_prof));
            if (!registered) atexit(mj_print_stats);
            registered = true;
        }
    }
    tc->jit->enabled = true;
    return MERCED_ACCEL_JIT;
}

void merced_set_direct_ram(Merced *m, MercedDirectPageFn page) {
    MercedJit *j = mj_of(m);
    if (!j) return;
    j->direct_page = page;
    mj_htlb_flush(j);
    /* blocks already translated keep using the bus until flushed */
}

void merced_direct_ram_changed(Merced *m) {
    MercedJit *j = mj_of(m);
    if (j) mj_htlb_flush(j);
}

