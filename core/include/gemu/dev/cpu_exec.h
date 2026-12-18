#pragma once
/*
 * A CPU device as the machine's executor (the 6502's, Z80's and CDP1802's):
 * a run steps the CPU until its budget is spent, or a hook (the machine's)
 * ends it.  The hooks, any of them NULL:
 *   stop_before  before each instruction (a breakpoint at the PC): true
 *                stops the machine without running it
 *   step         one step with the machine's extras (traps, chips clocked
 *                alongside); NULL = the CPU's own step
 *   stop_after   after each instruction (the monitor paused): true stops
 *                the machine
 *   done         after each step (a frame finished): true ends the run and
 *                stops the machine, so a frame loop can come back
 */
#include "gemu/dev/device.h"
#include "gemu/dev/scheduler.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct GemuCpuHooks {
    bool (*stop_before)(void *ud);
    void (*step)(void *ud);
    bool (*stop_after)(void *ud);
    bool (*done)(void *ud);
    void *ud;
} GemuCpuHooks;

/* Why the last run ended. */
typedef enum {
    GEMU_CPU_BUDGET,    /* ran (or idled) its budget */
    GEMU_CPU_STOPPED,   /* stop_before or stop_after */
    GEMU_CPU_DONE,      /* done */
} GemuCpuEnd;

/* The CPU's side of a run. */
typedef struct GemuCpuRun {
    GemuExecutor   *exec;
    const uint64_t *clock;                 /* the CPU's cycle count: the budget's measure */
    void          (*step)(void *cpu);      /* one step, without hooks */
    void           *cpu;
    bool          (*at_insn)(const void *cpu);  /* stop hooks only where true (a
                                                * CPU stepping by machine cycles);
                                                * NULL: every step */
    uint64_t       *insns;                 /* counted per step, if not NULL */
    const bool     *end_req;               /* set during a step: the run ends (NULL: never) */
} GemuCpuRun;

/* One run, as the executor's run op does it: the end in *ended, the
 * machine stopped unless it ran its budget; the cycles run returned.  The
 * budget is read each step: a timer a step arms can bring the end closer.
 * (Inline: called with constant step functions, the plain step is a
 * direct call.) */
static inline uint64_t gemu_cpu_run(GemuDevice *d, const GemuCpuRun *r, const GemuCpuHooks *h,
                                    GemuCpuEnd *ended) {
    uint64_t start = *r->clock;
    GemuCpuEnd end = GEMU_CPU_BUDGET;
    if (!h->stop_before && !h->step && !h->stop_after && !h->done) {
        /* no hooks: the plain loop, as fast as a machine's own */
        while (*r->clock - start < gemu_executor_budget(r->exec) && !(r->end_req && *r->end_req)) {
            r->step(r->cpu);
            if (r->insns) ++*r->insns;
        }
        *ended = end;
        return *r->clock - start;
    }
    while (*r->clock - start < gemu_executor_budget(r->exec) && !(r->end_req && *r->end_req)) {
        bool at = !r->at_insn || r->at_insn(r->cpu);
        if (at && h->stop_before && h->stop_before(h->ud)) { end = GEMU_CPU_STOPPED; break; }
        if (h->step) h->step(h->ud);
        else r->step(r->cpu);
        if (r->insns) ++*r->insns;
        at = !r->at_insn || r->at_insn(r->cpu);
        if (at && h->stop_after && h->stop_after(h->ud)) { end = GEMU_CPU_STOPPED; break; }
        if (h->done && h->done(h->ud)) { end = GEMU_CPU_DONE; break; }
    }
    *ended = end;
    if (end != GEMU_CPU_BUDGET)
        gemu_machine_stop(d->machine);
    return *r->clock - start;
}
