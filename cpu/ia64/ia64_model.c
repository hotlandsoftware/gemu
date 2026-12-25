/* ia64_model.c -- the Itanium processor models (see ia64_model.h). */

#include <string.h>

#include "ia64_model.h"
#include "ia64.h"

#define PS(n) (UINT64_C(1) << (n))

/* 4K 8K 16K 64K 256K 1M 4M 16M 64M 256M 1G, and ptc/ptr also 4G. */
#define MERCED_INSERTABLE_PS                                               \
    (PS(12) | PS(13) | PS(14) | PS(16) | PS(18) | PS(20) | PS(22) |        \
     PS(24) | PS(26) | PS(28) | PS(30))

/* The hierarchy the emulator has always reported for Merced: split 16 KiB
 * L1s, a 256 KiB L2, a 3 MiB L3. */
static const Ia64CacheDesc merced_caches[] = {
    /* level type unified attr assoc line st_lat ld_lat tag_lsb size */
    { 0, 1, false, 0,  4, 6, 0xFF,  1, 12, 16u << 10 },
    { 0, 2, false, 0,  4, 6,    1,  1, 12, 16u << 10 },
    { 1, 2, true,  1,  8, 7,    1,  5, 15, 256u << 10 },
    { 2, 2, true,  1, 12, 7,    1, 12, 18, 3u << 20 },
};

/* The PMU of the Itanium Processor Reference Manual for Software
 * Development (245320-003, ch. 6): PMC4-7 are the generic counter
 * controls, PMC8/9 the opcode matchers, PMC10-13 the event address
 * registers and the branch trace buffer. */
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

/* Everything but the identity, shared while McKinley has no values of its
 * own yet. */
#define MERCED_BODY                                                        \
    .cpuid4 = 0,                                                           \
    .impl_va_bits = 51, .impl_pa_bits = 50,                                \
    .insertable_ps = MERCED_INSERTABLE_PS,                                 \
    .purgeable_ps = MERCED_INSERTABLE_PS | PS(32),                         \
    .cache_levels = 3, .unique_caches = 4,                                 \
    .caches = merced_caches,                                               \
    .ncaches = sizeof merced_caches / sizeof merced_caches[0],             \
    .tlb_itlb = { 32, 128 }, .tlb_dtlb = { 32, 128 },                      \
    .tlb_flags = { 0, 1 | 4 },                 /* L2: pf, tr */            \
    .tlb0_ps = PS(12),                                                     \
    .key_size = 24, .max_pkr = 15, .hash_tag_id = 8,                       \
    .unique_tcs = 4, .tc_levels = 2, .rid_size = 24,                       \
    .itrs = IA64_N_ITR, .dtrs = IA64_N_DTR,                                \
    .debug_ibr_pairs = 4, .debug_dbr_pairs = 4,                            \
    .rse_phys_stacked = 96, .rse_hints = 16,                               \
    .proc_ratio_num = 8, .proc_ratio_den = 1,  /* 800 MHz */               \
    .pal_version = (UINT64_C(2) << 40) | (UINT64_C(0x23) << 32) |          \
                   (UINT64_C(1) << 24) | (UINT64_C(2) << 8) | 0x23,        \
    .perf_mon_info = UINT64_C(0x08123004),                                 \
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
    MERCED_BODY,
};

/* Itanium 2 (McKinley): family 0x1F, model 0.  Otherwise still Merced's
 * values - the McKinley ones come with the next stages. */
const Ia64Model ia64_model_mckinley = {
    .name = "mckinley", .processor = "Itanium 2 (McKinley)",
    .family = 0x1F, .model = 0,
    MERCED_BODY,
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
