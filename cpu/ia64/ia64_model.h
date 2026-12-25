#pragma once

/*
 * The processor models the IA-64 core can be: everything that differs
 * between Itanium generations and that software can see, gathered in one
 * table so a model is data rather than `if (mckinley)` scattered through
 * the core.  The core reads it through Ia64Cpu.model (ia64_set_model()).
 *
 * What lives here: the CPUID identity defaults, the implemented address
 * bits and page sizes, the cache and TLB geometry the PAL procedures
 * report, the rest of the PAL information procedures' answers, the PMU's
 * implemented PMC bits and which VHPT hash/tag formula the walker and
 * thash/ttag use.
 *
 * What does not: the emulator's own sizing (IA64_N_TC, IA64_N_ITR/DTR are
 * array bounds; a model reports at most that many), the platform's clocks
 * (bus and ITC ratios follow the machine's timing) and the real-PAL MSR and
 * cache model in merced_msr.c / merced_cache.c, which only a machine with
 * Merced's own PAL (i2000) switches on.
 */

#include <stdbool.h>
#include <stdint.h>

/* One cache PAL_CACHE_INFO describes, at (level, type): type 1 is the
 * instruction cache, 2 the data or unified one. */
typedef struct {
    uint8_t  level, type;
    bool     unified;
    uint8_t  attribute;         /* 0 write-through, 1 write-back */
    uint8_t  associativity;
    uint8_t  line_shift;        /* log2 line size; the stride is the same */
    uint8_t  store_latency;     /* 0xFF: stores not allowed (I-cache) */
    uint8_t  load_latency;
    uint8_t  tag_lsb;           /* tag_msb is impl_pa_bits - 1 */
    uint32_t size;              /* bytes */
} Ia64CacheDesc;

/* The long-format VHPT hash and tag functions (implementation-specific:
 * the SDM leaves them to the processor). */
typedef enum {
    IA64_VHPT_MERCED,           /* hash (vpn ^ rid), tag vpn ^ rid << 39 */
} Ia64VhptFormula;

typedef struct Ia64Model {
    const char *name;           /* -cpu name */
    const char *processor;      /* what SMBIOS / firmware call it */

    /* cpuid[3] family and model the model starts with (revision is the
     * machine's: see ia64_set_cpu_revision()), and cpuid[4]'s features. */
    uint8_t  family, model;
    uint64_t cpuid4;

    /* Implemented address bits: the VHPT hash/tag and the PMU's address
     * registers see impl_va_bits; PAL_VM_SUMMARY reports both. */
    unsigned impl_va_bits, impl_pa_bits;
    uint64_t insertable_ps;     /* page sizes itr/itc/rr accept (bit n = 2^n) */
    uint64_t purgeable_ps;      /* ...and ptc/ptr accept */

    /* PAL_CACHE_SUMMARY / PAL_CACHE_INFO / PAL_CACHE_PROT_INFO. */
    uint8_t  cache_levels, unique_caches;
    const Ia64CacheDesc *caches;
    unsigned ncaches;

    /* PAL_VM_INFO: entries of each TLB level (0 = L1, 1 = L2; fully
     * associative, so ways = entries), its pf/ut/tr flags (tc_info bits
     * 32-34, here bits 0-2) and the page sizes level 0 holds (level 1 holds
     * insertable_ps). */
    uint16_t tlb_itlb[2], tlb_dtlb[2];
    uint8_t  tlb_flags[2];
    uint64_t tlb0_ps;
    /* PAL_VM_SUMMARY: the other fields.  The TR counts are capped by
     * IA64_N_ITR / IA64_N_DTR, the files the core has. */
    uint8_t  key_size, max_pkr, hash_tag_id, unique_tcs, tc_levels, rid_size;
    uint8_t  itrs, dtrs;

    uint8_t  debug_ibr_pairs, debug_dbr_pairs;     /* PAL_DEBUG_INFO */
    uint16_t rse_phys_stacked, rse_hints;          /* PAL_RSE_INFO */
    uint32_t proc_ratio_num, proc_ratio_den;       /* PAL_FREQ_RATIOS, vs 100 MHz */
    uint64_t pal_version;                          /* PAL_VERSION */

    /* PAL_PERF_MON_INFO: GR9 and the masks the buffer holds (implemented
     * PMCs, PMDs, and the counters that count cycles and retired
     * instructions), and the bits a write to PMC0..13 keeps. */
    uint64_t perf_mon_info;
    uint64_t pmc_impl, pmd_impl, pmc_cycles, pmc_retired;
    uint64_t pmc_write_mask[14];

    /* PAL_REGISTER_INFO: implemented ARs, CRs, and CRs with read side
     * effects (GR9 / GR10 of requests 0, 2 and 3). */
    uint64_t ar_impl[2], cr_impl[2], cr_read_effects[2];

    Ia64VhptFormula vhpt;
} Ia64Model;

extern const Ia64Model ia64_model_merced;
extern const Ia64Model ia64_model_mckinley;

/* The model -cpu NAME names, or NULL. */
const Ia64Model *ia64_model_find(const char *name);
