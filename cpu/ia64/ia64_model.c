/* ia64_model.c -- the Itanium processor models (see ia64_model.h).
 *
 * Sources: the Intel Itanium 2 Processor Reference Manual for Software
 * Development and Optimization (251110-003; reference/ia64), whose chapter 2
 * sets each Itanium 2 structure against the Itanium (Merced) one, chapter 6
 * (Itanium 2 virtual memory, TLBs, caches), chapter 10 (PAL_PERF_MON_INFO)
 * and chapter 12 (CPUID); the Itanium 2 datasheet (250945-005) for clocks;
 * the Itanium Processor Reference Manual for Software Development
 * (245320-003) for Merced's PMU.  Values neither source gives are marked. */

#include <string.h>

#include "ia64_model.h"
#include "ia64.h"

#define PS(n) (UINT64_C(1) << (n))

/* 4K 8K 16K 64K 256K 1M 4M 16M 64M 256M 1G.  Merced's ptc/ptr also take
 * 4G (unverified: what the emulator has always reported); Itanium 2 inserts
 * and purges all of these and 4G (251110 §12.2, Table 6-1). */
#define BASE_PS                                                            \
    (PS(12) | PS(13) | PS(14) | PS(16) | PS(18) | PS(20) | PS(22) |        \
     PS(24) | PS(26) | PS(28) | PS(30))

/* PAL_CACHE_INFO: tag_lsb is log2(size / associativity), the first bit
 * above the index; load latencies are the minimum integer load-use ones
 * (251110 Table 2-1 note 2, Tables 2-2..2-5). */

/* Merced: 32-byte L1 lines, a 96 KiB 6-way L2 with 64-byte lines, a 4 MiB
 * 4-way off-chip L3 with 64-byte lines (the 2 MiB part is the same but 2
 * ways' worth smaller).  merced_cache.h's real-PAL model has the same
 * geometry. */
static const Ia64CacheDesc merced_caches[] = {
    /* level type unified attr assoc line st_lat ld_lat tag_lsb size */
    { 0, 1, false, 0, 4, 5, 0xFF,  1, 12, 16u << 10 },     /* L1I */
    { 0, 2, false, 0, 4, 5,    1,  2, 12, 16u << 10 },     /* L1D, write-through */
    { 1, 2, true,  1, 6, 6,    1,  6, 14, 96u << 10 },     /* L2 */
    { 2, 2, true,  1, 4, 6,    1, 21, 20, 4u << 20 },      /* L3 */
};

/* Merced has one instruction TLB (64 entries, fully associative) and two
 * data levels: a 32-entry direct-mapped L1 DTLB and a 96-entry fully
 * associative L2 (251110 Tables 2-6, 2-7).  The page sizes of the L1 DTLB
 * are not given there; 4K, as on Itanium 2. */
static const Ia64TlbDesc merced_tlbs[] = {
    /* level type sets ways flags ps */
    { 0, 1,  1, 64, IA64_TLB_PF | IA64_TLB_TR, 0 },
    { 0, 2, 32,  1, 0, PS(12) },
    { 1, 2,  1, 96, IA64_TLB_PF | IA64_TLB_TR, 0 },
};

/* McKinley (up to 3 MB L3): 64-byte L1 lines, a 256 KiB 8-way L2 and a
 * 3 MiB 12-way (4 ways per MiB) on-chip L3 with 128-byte lines. */
static const Ia64CacheDesc mckinley_caches[] = {
    { 0, 1, false, 0,  4, 6, 0xFF,  1, 12, 16u << 10 },    /* L1I */
    { 0, 2, false, 0,  4, 6,    1,  1, 12, 16u << 10 },    /* L1D, write-through */
    { 1, 2, true,  1,  8, 7,    1,  5, 15, 256u << 10 },   /* L2 */
    { 2, 2, true,  1, 12, 7,    1, 12, 18, 3u << 20 },     /* L3 */
};

/* Itanium 2: 32-entry L1 ITLB and DTLB holding 4K pages only, 128-entry L2
 * ITLB and DTLB holding every page size and up to 64 TRs (251110 §6.1). */
static const Ia64TlbDesc mckinley_tlbs[] = {
    { 0, 1, 1,  32, 0, PS(12) },
    { 0, 2, 1,  32, 0, PS(12) },
    { 1, 1, 1, 128, IA64_TLB_PF | IA64_TLB_TR, 0 },
    { 1, 2, 1, 128, IA64_TLB_PF | IA64_TLB_TR, 0 },
};

/* Merced's PMC layout (245320-003, ch. 6): PMC4-7 are the generic counter
 * controls, PMC8/9 the opcode matchers, PMC10-13 the event address
 * registers and the branch trace buffer.  Itanium 2's differs (251110
 * §10.3); until the PMU is modelled per model it uses this one too. */
#define MERCED_PMC_WRITE_MASK {                                            \
    [0]  = UINT64_C(0x00000000000000F1),                                   \
    [4]  = UINT64_C(0x00000000037F7F7F),                                   \
    [5]  = UINT64_C(0x00000000037F7F7F),                                   \
    [6]  = UINT64_C(0x00000000033F7F7F),                                   \
    [7]  = UINT64_C(0x00000000033F7F7F),                                   \
    [8]  = UINT64_C(0xFFFFFFFE3FFFFFF8),                                   \
    [9]  = UINT64_C(0xFFFFFFFE3FFFFFF8),                                   \
    [10] = UINT64_C(0x00000000030F00CF),                                   \
    [11] = UINT64_C(0x00000000130F00CF),                                   \
    [12] = UINT64_C(0x000000000000FFCF),                                   \
    [13] = UINT64_C(0x0000000000000001),                                   \
}

/* What the two generations share: the architected register files and
 * the values no source here tells apart. */
#define COMMON_FIELDS                                                      \
    .impl_pa_bits = 50,             /* Itanium 2: Table 6-1 */             \
    .cache_levels = 3, .unique_caches = 4,                                 \
    .key_size = 24, .max_pkr = 15,  /* 16 PKRs of 24 bits: Table 6-1 */    \
    .hash_tag_id = 8, .rid_size = 24,                                      \
    .itrs = IA64_N_ITR, .dtrs = IA64_N_DTR,  /* Itanium 2: up to 64 */     \
    .debug_ibr_pairs = 4, .debug_dbr_pairs = 4,                            \
    .rse_phys_stacked = 96, .rse_hints = 16,                               \
    .pal_version = (UINT64_C(2) << 40) | (UINT64_C(0x23) << 32) |          \
                   (UINT64_C(1) << 24) | (UINT64_C(2) << 8) | 0x23,        \
    .pm_pairs = 4, .pm_cycles_event = 0x12, .pm_retired_event = 0x08,      \
    .pmc_impl = 0x3FFF, .pmd_impl = 0x3FFFF,                               \
    .pmc_cycles = 0xF0, .pmc_retired = 0xF0,                               \
    .pmc_write_mask = MERCED_PMC_WRITE_MASK,                               \
    .ar_impl = { UINT64_C(0x000011117F2F00FF), 0x7 },                      \
    .cr_impl = { UINT64_C(0x0000000003FB0107), 0x307FF },                  \
    .cr_read_effects = { 0, 0x2 },                                         \
    .vhpt = IA64_VHPT_MERCED

const Ia64Model ia64_model_merced = {
    .name = "merced", .processor = "Itanium (Merced)",
    .family = 7, .model = 0,
    .cpuid4 = 0,                    /* no brl: the OS emulates it */
    .impl_va_bits = 51,             /* impl_va_msb 50 (unverified) */
    .insertable_ps = BASE_PS,
    .purgeable_ps = BASE_PS | PS(32),
    .caches = merced_caches,
    .ncaches = sizeof merced_caches / sizeof merced_caches[0],
    .tlbs = merced_tlbs,
    .ntlbs = sizeof merced_tlbs / sizeof merced_tlbs[0],
    .unique_tcs = 3, .tc_levels = 2,
    .proc_ratio_num = 8, .proc_ratio_den = 1,      /* 800 MHz */
    .pm_width = 32,                 /* 32-bit counters (245320) */
    COMMON_FIELDS,
};

/* Itanium 2 (McKinley): family 0x1F, model 0 (251110 Table 12-2), at
 * 1.0 GHz (the faster of its two parts, 250945).  CPUID[4]: lb, as brl is
 * implemented (§2.1); which of sd and ao it sets the manual does not say,
 * and 16-byte atomics are not implemented here, so neither. */
const Ia64Model ia64_model_mckinley = {
    .name = "mckinley", .processor = "Itanium 2 (McKinley)",
    .family = 0x1F, .model = 0,
    .cpuid4 = 1,                    /* lb */
    /* Table 6-1: a 64-bit virtual address, i.e. all 61 bits below the
     * region number, impl_va_msb 60.  Windows Server 2008's winload
     * refuses any other value (0xC00000BB), which is what keeps it off
     * Merced. */
    .impl_va_bits = 61,
    .insertable_ps = BASE_PS | PS(32),
    .purgeable_ps = BASE_PS | PS(32),
    .caches = mckinley_caches,
    .ncaches = sizeof mckinley_caches / sizeof mckinley_caches[0],
    .tlbs = mckinley_tlbs,
    .ntlbs = sizeof mckinley_tlbs / sizeof mckinley_tlbs[0],
    .unique_tcs = 4, .tc_levels = 2,
    .proc_ratio_num = 10, .proc_ratio_den = 1,     /* 1.0 GHz */
    .pm_width = 48,                 /* Table 10-28 */
    COMMON_FIELDS,
};

const Ia64Model *ia64_model_find(const char *name) {
    static const Ia64Model *const models[] = {
        &ia64_model_merced, &ia64_model_mckinley,
    };
    if (!name)
        return &ia64_model_merced;
    for (unsigned i = 0; i < sizeof models / sizeof models[0]; i++)
        if (strcmp(models[i]->name, name) == 0)
            return models[i];
    return NULL;
}
