#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Control register indices a machine needs (cr.lid: id 31:24, eid 23:16). */
#define IA64_CR_LID 64

typedef struct Ia64Cpu Ia64Cpu;
#include "ia64_model.h"
#include "merced_cache.h"

/*
 * Intel Itanium (Merced) - IA-64 interpreter core.
 *
 * Instruction encodings follow the Itanium SDM (cross-checked against HP
 * Ski's machine-generated encoding tables, reference/ski/src/encodings/).
 * The subset implemented is driven by what the HP i2000 firmware actually
 * executes; anything undecoded halts with IA64_HALT_UNIMPL and a precise
 * diagnostic so the gap can be filled.
 *
 * Simplifications vs. real hardware (deliberate, revisit as needed):
 *  - Instructions execute sequentially; instruction-group parallelism is
 *    not modeled (a RAW hazard inside one group reads the NEW value here,
 *    old value on silicon - compilers never emit that, handcode rarely).
 *  - The RSE uses a larger software register ring while enforcing mandatory
 *    spills for the 96-register physical file. Returns and loadrs refill
 *    clean frames from the backing store, including RNAT collection words;
 *    asynchronous background spill/fill timing is not modeled.
 *  - Memory attributes (UC/WB) are ignored beyond stripping bit 63 in
 *    physical addressing mode.
 */

#define IA64_N_GR       128
#define IA64_N_STACKED  96
#define IA64_RSE_CAPACITY 4096
#define IA64_N_FR       128
#define IA64_N_BR       8
#define IA64_N_AR       128
#define IA64_N_CR       128
#define IA64_N_RR       8
/* Merced's translation-register files are asymmetric: 8 instruction TRs and
 * 48 data TRs (SDM 245318; the reference model's merced entry uses the same
 * counts).  PAL_VM_SUMMARY reports these, and an OS installs pinned
 * translations at the slot numbers it reads back from there - so a symmetric
 * guess here makes a guest's DTR 20 land on some other slot entirely. */
#define IA64_N_ITR      64
#define IA64_N_DTR      64
#define IA64_N_TC       512  /* per side; amortize software VHPT refills */
#define IA64_TC_HASH_BITS 10 /* Ia64TcIndex buckets */
#define IA64_TRACE_HISTORY 512
/* Instruction history is opt-in because recording it in ia64_step() costs
 * throughput on every guest slot.  MERCED_TRACE_HISTORY=1 enables the cheap
 * ip/raw/unit/qp/b0/pr ring; MERCED_TRACE_REGS=1 also enables the smaller
 * register-value ring below (and implies instruction history). */
#define IA64_TRACE_EXT_HISTORY 32
#define IA64_CALL_HISTORY 65536

#define IA64_PHYS_MASK  0x000FFFFFFFFFFFFFull  /* strip UC bit + unimpl */

typedef struct {
    void *ud;
    /* Backed low RAM, used to bound the firmware/early-kernel region-7
     * physical alias. Zero disables that platform fallback. */
    uint64_t ram_size;
    /* size in {1,2,4,8}; addr is a physical address (attribute bit already
     * stripped). Unmapped reads should return all-ones and log. */
    uint64_t (*read)(void *ud, uint64_t addr, unsigned size);
    /* Optional instruction-fetch path for machines whose chipset gives code
     * fetches a different physical decode from ordinary data accesses. */
    uint64_t (*fetch)(void *ud, uint64_t addr, unsigned size);
    void     (*write)(void *ud, uint64_t addr, uint64_t val, unsigned size);
    /* Optional acceleration for architecturally ordinary repeated byte
     * stores. Return false if the range is not directly fillable. */
    bool     (*fill)(void *ud, uint64_t addr, uint8_t val, uint64_t len);
    /* Optional: the address the chipset decodes `addr` as, for platform
     * aliases of one memory (a processor cache is indexed by the decoded
     * address, so every name of a line must reach it as the same one). */
    uint64_t (*canonical)(void *ud, uint64_t addr);
    /* Optional: a firmware-private break.m 0x1000xx that the platform's
     * firmware hands to the emulator (QEMU's ia64-firmware.bin enters its
     * SAL_PROC this way).  Return true once handled - results in r8-r11 -
     * and execution goes on after the break; false delivers the
     * architectural Break Instruction fault. */
    bool     (*firmware_call)(void *ud, struct Ia64Cpu *m, uint64_t imm);
} Ia64Bus;

typedef enum {
    IA64_OK = 0,
    IA64_HALT_UNIMPL,   /* undecoded/unimplemented instruction */
    IA64_HALT_BREAK,    /* break instruction executed */
    IA64_HALT_FAULT,    /* fault that could not be delivered */
    IA64_HALT_BAD_IP,   /* branch to obviously bad address */
    IA64_HALT_DEADLOOP, /* firmware entered an empty unconditional loop */
} Ia64Status;

/* 82-bit FP register: significand, 17-bit exponent, sign. */
typedef struct {
    uint64_t sig;
    uint32_t exp;      /* 17 bits */
    uint8_t  sign;
    uint8_t  nat;      /* NaTVal marker (simplified) */
} Ia64FpReg;

typedef struct {
    uint64_t va_start, va_end;  /* rid-qualified range */
    uint64_t pfn_base;          /* phys base of mapping */
    uint32_t rid;
    uint8_t  ps;                /* page size (log2) */
    uint8_t  valid;
    uint8_t  pending_purge;     /* visible until the matching srlz completes */
    uint64_t itir, pte;         /* raw insert values, for debugging */
} Ia64TlbEntry;

/* An exact index over one 512-entry TC table: valid entries chained by
 * (region ID, page number, page size), plus the page sizes in use, so a
 * lookup or an insert's overlap check probes a few buckets instead of
 * scanning the table.  The CPU keeps it in step with every TC change it
 * makes; code that writes m->itc / m->dtc directly must call
 * ia64_tlb_changed() before running the CPU again. */
typedef struct {
    uint16_t head[1u << IA64_TC_HASH_BITS];  /* first slot + 1, 0 = none */
    uint16_t next[IA64_N_TC];                /* next slot + 1 in the chain */
    uint16_t ps_count[64];
    uint64_t ps_mask;                          /* page sizes in use */
    uint8_t  ok;        /* 0: rebuild before use */
    uint8_t  linear;    /* entries the index can't represent: scan instead */
} Ia64TcIndex;

struct Ia64Cpu {
    Ia64Bus bus;

    /* --- architectural state --- */
    uint64_t ip;                        /* bundle address | slot (0-2) */
    uint64_t psr;
    /* An IC transition is not visible to nested-TLB classification until
     * the following data serialization operation completes. */
    uint8_t psr_ic_inflight;
    uint64_t cfm;
    uint64_t pr;                        /* 64 predicate bits, pr0 forced 1 */

    uint64_t gr_static[32];             /* r0-r31, bank 1 view of 16-31 */
    uint64_t gr_bank0[16];              /* r16-r31 bank 0 */
    uint8_t  nat_static[32];
    uint8_t  nat_bank0[16];

    uint64_t gr_stack[IA64_RSE_CAPACITY];
    uint8_t  nat_stack[IA64_RSE_CAPACITY];
    uint32_t bof;                       /* bottom-of-frame index into gr_stack */

    /* RSE backing-store bookkeeping. bof_total mirrors bof (updated at the
     * same four sites: call, return, cover, rfi-restore) but never wraps, so
     * it's a stable register-units axis for translating to/from real
     * addresses. rse_anchor_{addr,regs} record the backing-store address and
     * register position
     * pair captured the last time firmware executed `mov ar.bspstore=r`
     * (architecturally the only way an address<->register-count
     * correspondence gets established); rse_flushed_regs is that same axis's
     * mirror of ar.bspstore, advanced by flushrs and rewound by loadrs. */
    uint64_t bof_total;
    uint64_t rse_anchor_addr;
    int64_t  rse_anchor_regs;
    int64_t  rse_flushed_regs;
    Ia64FpReg fr[IA64_N_FR];
    uint64_t br[IA64_N_BR];
    uint64_t ar[IA64_N_AR];
    uint64_t cr[IA64_N_CR];           /* cr[IA64_CR_LID]: the processor's id/eid */
    uint64_t rr[IA64_N_RR];
    uint64_t pkr[16];
    uint64_t dbr[16], ibr[16];
    uint64_t pmc[32], pmd[32];
    uint64_t cpuid[8];
    /* Merced model-specific registers (opaque, no public documentation).
     * Written MSRs read back their stored value and never-written ones read
     * 0, except the PMI latch and the clock-ratio strap below, and the
     * registers merced_msr.c models once merced_set_msr_model() enables it. */
    uint64_t msr[4096];
    uint8_t  msr_written[4096];
    uint16_t msr_polls[4096];   /* reads since last write (poll report) */

    Ia64TlbEntry itr[IA64_N_ITR], dtr[IA64_N_DTR];
    Ia64TlbEntry itc[IA64_N_TC], dtc[IA64_N_TC];
    uint32_t itc_next, dtc_next;
    /* Last-hit index per TR/TC array, checked by tlb_search() before its
     * linear scan. Self-validating: the hint is only ever used after
     * re-checking that entry's live valid/rid/va_start/va_end fields, so a
     * purged or overwritten slot just falls through to the full scan
     * instead of returning stale data - no invalidation bookkeeping needed
     * anywhere a TR/TC entry gets inserted or purged. */
    uint32_t itr_hint, dtr_hint, itc_hint, dtc_hint;
    Ia64TcIndex itc_ix, dtc_ix;   /* exact TC lookup index: derived, not state */
    /* Count of TLB entries (across itr/dtr/itc/dtc combined) currently
     * carrying pending_purge=1. ptc.* marks entries pending; srlz.d/srlz.i/
     * rfi complete them. Purges are architecturally rare, but completion
     * runs on every srlz - mirrors alat_valid_mask below: skip the 4x
     * up-to-512-entry scan entirely when nothing is pending, which is the
     * overwhelming common case. */
    uint32_t tlb_purge_pending;

    /* ia64_step() is called once per instruction SLOT, so straight-line
     * code re-fetches and re-decodes the same 16-byte bundle up to 3 times
     * (once per slot). This caches the last fetched bundle's raw lo/hi
     * words keyed by (bundle_va, pa). bundle_cache_translation_valid permits
     * reusing that PA between instruction-serialization points; after one,
     * fetch translation is repeated but matching cached physical bytes can
     * still be reused. Invalidated explicitly on any store that
     * overlaps the cached physical bundle (see phys_write()) and on the
     * SAL RAM-clear fast path's bulk fill, so self-modifying code can't
     * observe stale cached bytes either. */
    bool     bundle_cache_valid;
    bool     bundle_cache_translation_valid;
    uint64_t bundle_cache_va, bundle_cache_pa;
    uint64_t bundle_cache_lo, bundle_cache_hi;
    /* Template and per-slot 41-bit fields are pure functions of lo/hi, so
     * they're exactly as valid as the raw bytes above whenever the cache
     * hits - caching them too skips re-deriving all three slots' worth of
     * shifts/masks on the 2 of 3 ia64_step() calls per bundle that
     * previously redid this from scratch. */
    uint8_t  bundle_cache_tmpl;
    uint64_t bundle_cache_slots[3];

    /* Integer Advanced Load Address Table.  Merced exposes 32 ALAT entries;
     * an entry associates an advanced-load destination register with the
     * physical byte range that supplied it. */
    struct {
        uint64_t phys_addr;
        uint8_t  size;
        uint8_t  reg;
        uint8_t  valid;
    } alat[32];
    /* Bit i mirrors alat[i].valid - kept in sync via alat_set_valid() so
     * every store doesn't need to scan the full 32-entry array when the
     * ALAT (populated only by advanced loads, architecturally rare) is
     * empty, which is the common case. */
    uint32_t alat_valid_mask;
    /* Bit (pa >> 6) & 63 of each 64-byte line a valid entry covers, or a
     * superset: a store to a line whose bit is clear can't hit the ALAT.
     * Zero whenever alat_valid_mask is.  Derived, not state. */
    uint64_t alat_lines;
    /* The alat_valid_mask bits of entries for FP registers (reg >=
     * ALAT_FP_KEY): exact.  Derived, not state.  Code that writes alat[]
     * or alat_valid_mask directly calls ia64_alat_changed(). */
    uint32_t alat_fp_mask;
    /* Interval-timer external interrupt: edge-latched when ar.itc crosses
     * cr.itm, delivered at the next instruction boundary if psr.i is set,
     * acknowledged (cleared) by a cr.ivr read. Real firmware relies on this
     * for cooperative timeouts during driver/protocol enumeration; without
     * it, any code that waits on a timer tick spins forever. */
    uint8_t  timer_pending;
    /* External (platform) interrupts: a 256-bit per-vector pending bitmap,
     * mirroring a real I/O SAPIC's independent per-vector latches rather
     * than a single-slot "one interrupt at a time" simplification. That
     * matters because cr.tpr masks delivery by priority *class*: a vector
     * raised while its class is masked must stay latched without blocking
     * a later, higher-class vector from also becoming pending and getting
     * delivered first - confirmed live on the i2000 SDV BIOS, which raises
     * tpr around ATA identify/enumeration and stalls forever once a
     * lower-class periodic tick occupies the old single pending slot. */
    uint8_t  external_pending[32];
    /* Count of set bits in external_pending, maintained incrementally by
     * ext_pending_set()/ext_pending_clear() - same technique as
     * alat_valid_mask/tlb_purge_pending. External interrupts are rare
     * relative to instructions executed, so this lets ext_highest_unmasked()
     * skip its full 240-vector priority scan in the common no-interrupt
     * case instead of running it on every slot. */
    uint16_t ext_pending_count;
    uint8_t  external_itc;

    /* --- bookkeeping --- */
    uint8_t  taken;       /* set when the executed slot redirected IP */
    uint8_t  group_start; /* true if the next slot begins a new instruction
                            * group (stop bit, or a taken branch, precedes
                            * it) - alloc/cover validate against this */
    uint8_t  slot_stop_after; /* scratch: does the slot about to execute have
                                * a stop bit immediately after it (per its
                                * bundle template) - cover validates this */
    uint64_t trace_n;     /* stderr-trace this many slots (debug) */
    struct {
        uint64_t ip, raw;
        uint64_t b0, pr;
        uint8_t unit, qp;
    } trace_history[IA64_TRACE_HISTORY];
    struct {
        uint64_t src2, src3, r8, r25, r32, r33, r34, r35, r36;
    } trace_history_ext[IA64_TRACE_EXT_HISTORY];
    uint32_t trace_history_next;
    struct {
        uint64_t from, to;
        uint8_t is_return;
    } call_history[IA64_CALL_HISTORY];
    uint32_t call_history_next;
    uint64_t ninsts;
    uint64_t nfaults;
    uint64_t last_successful_bundle;
    /* The translation's itir behind the latest Key Miss / Key Permission
     * fault: what cr.itir reports for those (not state - set and used
     * within one reference). */
    uint64_t key_fault_itir;
    char     halt_msg[256];
    uint64_t halt_ip;

    /* one-shot warnings for approximated ops */
    uint32_t warned;

    /* cpuid[3] revision field (see ia64_reset()).  A machine that needs
     * a particular reported stepping calls ia64_set_cpu_revision() instead
     * of poking cpuid[3] directly, so it survives ia64_reset() (e.g. the
     * monitor's "reset" command, or a machine's own reset handling). */
    uint8_t  cpu_revision;

    /* cpuid[3] model field (bits 23:16): 0 for Merced, and for McKinley
     * within the Itanium 2 family. Set via ia64_set_cpu_model(); survives
     * ia64_reset() the same way cpu_revision does. */
    uint8_t  cpu_model;

    /* The rest of the identity: cpuid[3]'s family (bits 31:24, 7 = Itanium,
     * 0x1F = Itanium 2) and architecture revision (39:32), and the vendor
     * string in cpuid[0..1] (16 bytes, NUL-padded). ia64_create() makes
     * them 7, 0 and "GenuineIntel"; the setters below change them and they
     * survive ia64_reset(). Configuration, not saved: cpuid[] itself is
     * (ia64_state.c), so a state keeps what it was saved with. */
    uint8_t  cpu_family;
    uint8_t  cpu_archrev;
    char     cpu_vendor[16];

    /* The processor model (ia64_model.h): what the PAL procedures report,
     * the implemented address bits and page sizes, the VHPT formula.
     * ia64_create() makes it Merced; ia64_set_model() changes it, and it
     * survives ia64_reset().  Configuration, not saved. */
    const Ia64Model *model;

    /* A machine with no video BIOS ROM sets this to have `int 10h` from
     * IA-32 code serviced by a built-in text-mode shim instead of being
     * dispatched through the real-mode IVT. Survives ia64_reset(). */
    bool     ia32_int10_shim;

    /* Clock-ratio strap latched from the board at RESET# and reported in
     * MSR 0x617 bits 25:22 (ratio (8 + code) / 2 of the bus clock). Set via
     * ia64_set_clock_ratio_code(); survives ia64_reset(). Without a
     * strap the MSR keeps its generic behaviour. */
    uint8_t  clock_ratio_code;
    bool     clock_ratio_strapped;
    /* ITC ticks charged per executed instruction slot while the ITC is not
     * driven by the host (see ia64_set_external_itc()). */
    unsigned slot_cycles;
    /* ITC ticks an IA-32 IN or OUT waits for its I/O-space transaction,
     * on top of its slot - the board's I/O latency at the processor clock,
     * so the machine's to say (ia64_set_ia32_io_cycles(); 0 = none).
     * Survives ia64_reset(); configuration, not saved state. */
    unsigned ia32_io_cycles;

    /* Firmware-visible PAL state.  These outlive a single PAL call because
     * the procedures that set them are "register this with the processor"
     * calls whose effect a later call (or a machine check) reads back. */
    uint64_t pal_mc_save_addr;         /* PAL_MC_REGISTER_MEM */
    uint64_t pal_pmi_entry;            /* PAL_PMI_ENTRYPOINT */
    uint64_t pal_interrupt_block_addr; /* PAL_PLATFORM_ADDR type 0 */
    uint64_t pal_io_block_addr;        /* PAL_PLATFORM_ADDR type 1 */
    bool     pal_mc_expected;          /* PAL_MC_EXPECTED latch */

    /* Retained for snapshot layout compatibility; no implicit OS mapping. */
    uint64_t region7_directmap_limit;

    /* Host-only decoded translation cache.  Kept opaque here so the cache
     * layout can evolve independently of architectural/snapshot state. */
    void *translation_cache;

    /* Local SAPIC in-service vectors (vectors 16-255): set when cr.ivr
     * delivers a vector, cleared by cr.eoi. */
    uint8_t ext_in_service[32];

    /* The platform's time base: ITC ticks charged so far, by the machine's
     * clock or per slot (ia64_advance_itc(), cycles per slot).  It counts
     * with ar.itc but ignores software writes to it - PAL's ITC test stores
     * 0x5555... and 0xAAAA... there - so devices clocked by their own
     * crystals (PIT, RTC, chipset timers) read this, not the ITC.  Survives
     * ia64_reset(): RESET# doesn't stop the board's clocks. */
    uint64_t time_base;

    /* --- Merced MSR file and cache arrays (merced_msr.c, merced_cache.c) ---
     * Everything here is plain data: a raw copy of the struct (a machine
     * snapshot) carries the whole model, and ia64_reset() clears the
     * arrays like RESET# does.  Keep this block last. */
    /* The machine models this processor's MSRs and cache arrays as PAL
     * drives them (merced_set_msr_model()).  Wiring: survives ia64_reset().
     * Without it MSRs are plain storage and no cache array is modelled. */
    bool         merced_msrs;
    /* The L2/L3/L1 arrays behind PAL's array-access MSRs.  While
     * cache.observe or cache.ic_track is set every data access and bundle
     * fetch goes through the model and the JIT does not run. */
    MercedCache  cache;
};

Ia64Cpu *ia64_create(const Ia64Bus *bus);
void    ia64_destroy(Ia64Cpu *m);
void    ia64_reset(Ia64Cpu *m);
/* Drop host-only decoded/translated code after restoring guest state. */
void    ia64_flush_translation_cache(Ia64Cpu *m);
/* After writing m->itc / m->dtc entries directly (tests, state load). */
void    ia64_tlb_changed(Ia64Cpu *m);
void    ia64_alat_changed(Ia64Cpu *m);   /* after writing alat[] directly */
/* Select a machine-supplied ITC clock.  The default remains one tick per
 * interpreted slot for deterministic tests and standalone CPU users. */
void    ia64_set_external_itc(Ia64Cpu *m, bool enabled);
void    ia64_set_ia32_io_cycles(Ia64Cpu *m, unsigned cycles);
void    ia64_advance_itc(Ia64Cpu *m, uint64_t ticks);
/* Idle detection: a counter that moves whenever execution may have written
 * memory (or ran outside translated code), and a hash of the architectural
 * state.  No movement plus a repeated hash means the CPU is in a loop only an
 * interrupt can end. */
uint64_t ia64_idle_dirty(Ia64Cpu *m);
uint64_t ia64_state_hash(Ia64Cpu *m);
uint64_t ia64_get_itc(const Ia64Cpu *m);
/* The platform time base (see Merced.time_base), in ITC ticks. */
uint64_t ia64_get_time_base(const Ia64Cpu *m);

/* Overrides the stepping Windows/firmware sees in cpuid[3]'s revision
 * field (bits 15:8). Takes effect immediately and persists across
 * ia64_reset(). See the comment on cpuid[3] in ia64_reset() for
 * what's known about which values work where. */
void    ia64_set_cpu_revision(Ia64Cpu *m, uint8_t revision);

/* Overrides the model Windows/firmware sees in cpuid[3]'s model field
 * (bits 23:16). Takes effect immediately and persists across
 * ia64_reset(). */
void    ia64_set_cpu_model(Ia64Cpu *m, uint8_t model);

/* The same for cpuid[3]'s family (bits 31:24) and architecture revision
 * (39:32), and for the vendor string in cpuid[0..1]: at most 16 bytes, the
 * rest NUL (a longer one is cut to 16). */
void    ia64_set_cpu_family(Ia64Cpu *m, uint8_t family);
void    ia64_set_cpu_archrev(Ia64Cpu *m, uint8_t archrev);
void    ia64_set_cpu_vendor(Ia64Cpu *m, const char *vendor);

/* Makes the processor `model`: its cpuid[3] family and model and cpuid[4]
 * features, and everything else ia64_model.h lists.  Call it before any
 * ia64_set_cpu_family() / _model() override, which it resets. */
void    ia64_set_model(Ia64Cpu *m, const Ia64Model *model);

/* Sets the board's clock-ratio strap (4 bits). Takes effect immediately and
 * persists across ia64_reset(). */
void    ia64_set_clock_ratio_code(Ia64Cpu *m, uint8_t code);

/* Selects the Merced MSR file and cache-array model (merced_msr.c,
 * merced_cache.c) instead of plain storage for mov msr[]/mov =msr[].  Takes
 * effect immediately and persists across ia64_reset(). */
void    merced_set_msr_model(Ia64Cpu *m, bool enabled);

/* Physical memory access for the processor models: straight to the bus,
 * bypassing the cache-array model, with the interpreter's own bookkeeping
 * for stores (ALAT, decoded-code caches). */
uint64_t ia64_bus_read(Ia64Cpu *m, uint64_t pa, unsigned size);
void     ia64_bus_write(Ia64Cpu *m, uint64_t pa, uint64_t v, unsigned size);

/* Charges `cycles` ITC ticks per executed slot when the ITC follows the
 * instruction count rather than the host clock. Persists across reset. */
void    ia64_set_cycles_per_slot(Ia64Cpu *m, unsigned cycles);

/* Latches a Platform Management Interrupt on `vector` (0-15; 0 is the PMI#
 * pin). It is taken at the next instruction group boundary with PSR.ic set,
 * once PAL has registered its PALE_PMI entry point. */
void    ia64_pmi_raise(Ia64Cpu *m, unsigned vector);

/* Execution engine for ia64_run_fast*(): the interpreter, or the dynamic
 * translator (ia64_jit.c), which turns guest code into x86-64 and runs
 * the guest exactly as the interpreter would, slot for slot.  Returns the
 * engine actually selected - the JIT needs an x86-64 host.  ia64_step()
 * and merced_run() always interpret. */
typedef enum {
    IA64_ACCEL_INTERPRETER = 0,
    IA64_ACCEL_JIT = 1,
} Ia64Accel;
Ia64Accel ia64_set_accel(Ia64Cpu *m, Ia64Accel accel);

/* Plain RAM the JIT may load from and store to directly, bypassing the bus
 * callbacks.  `page` returns the host address of the 4 KiB physical page
 * pa_page (called with bus.ud) when every access within it is an ordinary
 * copy, except possibly those starting at page offset *slow_off (set it to
 * 0xFFFF when there is no such offset); NULL when the page must go through
 * the bus.  Host pages must stay valid until ia64_direct_ram_changed(),
 * which the machine calls whenever the answer for any page may change. */
typedef uint8_t *(*Ia64DirectPageFn)(void *ud, uint64_t pa_page,
                                       uint16_t *slow_off);
void ia64_set_direct_ram(Ia64Cpu *m, Ia64DirectPageFn page);
void ia64_direct_ram_changed(Ia64Cpu *m);

/* Execute one instruction slot. On anything but IA64_OK, halt_msg
 * describes why and the CPU is stopped at the offending IP. */
Ia64Status ia64_step(Ia64Cpu *m);
/* Run up to max_slots slots through a fast path for ordinary execution
 * (see ia64.c).
 * It also stops after the current slot on ia64_request_exit(), or once
 * (ip & stop_mask) == stop_value when stop_mask isn't 0. */
Ia64Status ia64_run_fast(Ia64Cpu *m, unsigned max_slots, unsigned *executed,
                             uint64_t stop_mask, uint64_t stop_value);
/* Also stop when the next IP enters [stop_lo, stop_hi).  Passing 0, 0
 * disables the range, preserving ia64_run_fast() behavior. */
Ia64Status ia64_run_fast_range(Ia64Cpu *m, unsigned max_slots,
                                   unsigned *executed, uint64_t stop_mask,
                                   uint64_t stop_value, uint64_t stop_lo,
                                   uint64_t stop_hi);
void    ia64_request_exit(Ia64Cpu *m);

/* IA-32 compatibility engine.  These hooks deliberately use the IA-64
 * translation machinery: IA-32 code and data references share the Merced
 * TR/TC/RR resources architecturally. */
Ia64Status ia64_ia32_step(Ia64Cpu *m);
/* Print (to stderr) which NT PE image and export a guest VA lies in. */
void ia64_nt_identify(Ia64Cpu *m, uint64_t va);
bool ia64_ia32_fetch_pa(Ia64Cpu *m, uint64_t va, uint64_t *pa);
/* The physical address a data access to va reaches now, without faulting
 * the guest: false if the translation isn't there. */
bool ia64_probe_data_pa(Ia64Cpu *m, uint64_t va, uint64_t *pa);
uint64_t ia64_ia32_fetch_phys(Ia64Cpu *m, uint64_t pa, unsigned size);
/* The host bytes of the RAM page holding pa when the machine maps it
 * directly (ia64_set_direct_ram()), else NULL: fetch from them instead. */
const uint8_t *ia64_ia32_fetch_host(Ia64Cpu *m, uint64_t pa);
bool ia64_ia32_read(Ia64Cpu *m, uint64_t va, unsigned size,
                      bool ifetch, uint64_t *value);
bool ia64_ia32_read_for_write(Ia64Cpu *m, uint64_t va, unsigned size,
                                uint64_t *value);
bool ia64_ia32_probe_write(Ia64Cpu *m, uint64_t va, unsigned size);
bool ia64_ia32_write(Ia64Cpu *m, uint64_t va, unsigned size,
                       uint64_t value);
bool ia64_ia32_cmpxchg(Ia64Cpu *m, uint64_t va, unsigned size,
                         uint64_t acc, uint64_t src, uint64_t *dest);
bool ia64_ia32_xadd(Ia64Cpu *m, uint64_t va, unsigned size,
                      uint32_t src, uint32_t *dest);
bool ia64_ia32_read_operand(Ia64Cpu *m, uint64_t va, unsigned size,
                              uint32_t *value);
bool ia64_ia32_write_operand(Ia64Cpu *m, uint64_t va, unsigned size,
                               uint32_t value);
Ia64Status ia64_ia32_disabled_transition(Ia64Cpu *m);
Ia64Status ia64_ia32_disabled_fp(Ia64Cpu *m);
Ia64Status ia64_ia32_fp_exception(Ia64Cpu *m, unsigned vector);
Ia64Status ia64_ia32_exception(Ia64Cpu *m, unsigned vector,
                                   uint16_t error_code);
Ia64Status ia64_ia32_software_interrupt(Ia64Cpu *m, unsigned vector,
                                            bool int_n);
Ia64Status ia64_ia32_sysflag_trap(Ia64Cpu *m, unsigned kind,
                                      uint64_t old_eflag);
Ia64Status ia64_ia32_instruction_intercept(Ia64Cpu *m, uint64_t iim,
                                                uint16_t code);
uint64_t ia64_ia32_gr_read(Ia64Cpu *m, unsigned reg);
void ia64_ia32_gr_write(Ia64Cpu *m, unsigned reg, uint64_t value);

/* Latch a platform interrupt for delivery through cr.ivr. */
void ia64_raise_external(Ia64Cpu *m, uint8_t vector);
/* Whether `vector` is still latched, i.e. not yet taken by the processor. */
bool ia64_external_pending(const Ia64Cpu *m, uint8_t vector);
void ia64_ack_external(Ia64Cpu *m, uint8_t vector);
/* Whether the processor is in an external-interrupt handler: from the
 * delivery of an external interrupt to the next rfi.  A platform uses it to
 * hold off a level interrupt until its handler has returned (the
 * interruption registers aren't stacked: a second delivery would overwrite
 * the first's return frame). */
bool ia64_in_external_interrupt(const Ia64Cpu *m);

/* Full register dump for the monitor. */
void ia64_dump_state(const Ia64Cpu *m, char *buf, size_t len);
void ia64_dump_trace(const Ia64Cpu *m, unsigned count, FILE *out);
void ia64_dump_calls(const Ia64Cpu *m, unsigned count, FILE *out);

/* Read a general register by architectural number (for debugging). */
uint64_t ia64_gr(const Ia64Cpu *m, unsigned r);

/* Temporary VHPT-walker diagnostic counters - see the definition in
 * ia64.c for what each field means. Remove once the walker's hit rate
 * on real workloads is understood. */
void ia64_vhpt_stats(uint64_t *calls, uint64_t *disabled, uint64_t *hit,
                       uint64_t *unmapped, uint64_t *tagfail, uint64_t *np);
void ia64_fault_stats(uint64_t *counts, size_t count);
