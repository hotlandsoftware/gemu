#pragma once
/*
 * An 8088 board's CPU on the scheduler, with its chips caught up lazily:
 * the run loop the 5150 (and the generic-8086 on its board) and the PCjr
 * share.
 *
 * Clocking the chips after every instruction costs more than most
 * instructions.  But what they do between the CPU's port accesses only
 * shows when one changes an output - an IRQ, the speaker, a keyboard byte,
 * a frame - so the CPU runs on ahead, counting the clocks the chips are
 * behind, until the first instruction after which one of them might act
 * (the board's quiet function), and they're given them all at once (its
 * advance function).  A port access catches them up first, and has them
 * looked at again after its instruction (x86_run_touched(): it may have
 * changed what they'll do).  Each chip comes out exactly where advancing
 * after every instruction leaves it, at the same instruction.
 *
 * The CPU is the machine's executor: the scheduler gives it a budget of
 * CPU clocks.  A run also ends at the instruction where the board starts a
 * frame (advance returns true; the front end then shows it), at an exec
 * breakpoint, or when a monitor "step N" has run its N instructions - each
 * by stopping the machine, which leaves its time exactly where the CPU got.
 *
 * The loop and the catch-up are inline, for the board to instantiate with
 * its own advance and quiet functions (static, so the compiler can inline
 * them: a port-polling loop catches up after nearly every instruction):
 *
 *   static bool catch_up(Board *s) { return x86_run_catch_up(&s->run, advance, quiet); }
 *   static uint64_t cpu_run(void *ud, uint64_t budget) {
 *       (void)budget;
 *       return x86_run_cpu(ud, advance, quiet);
 *   }
 *   static const GemuExecutorOps cpu_ops = { cpu_run, x86_run_elapsed };
 *   ... x86_run_init(&s->run, cpu_device, HZ, &cpu_ops) in the CPU's init
 */
#include "x86.h"
#include "gemu/dev/scheduler.h"
#include "gemu/monitor.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    /* the board's, set before the machine starts */
    X86Cpu       *cpu;
    GemuMachine  *machine;
    GemuMonitor  *monitor;
    void         *ud;          /* the board: what advance and quiet get */
    GemuExecutor *exec;        /* x86_run_init()'s; its ud is this X86Run */

    uint32_t behind;       /* CPU clocks the chips haven't been given yet */
    uint32_t quiet_left;   /* how far behind they can fall before one might act */
    uint64_t run_done;     /* CPU clocks in the executor's current run */
    uint64_t steps_left;   /* monitor "step N": instructions still to run */
    bool     check_bp;     /* this run checks exec breakpoints */
} X86Run;

/* The chips by these CPU clocks; true when a frame began. */
typedef bool (*X86RunAdvance)(void *board, unsigned clocks);
/* The CPU clocks after which a chip might act (0: at once). */
typedef uint32_t (*X86RunQuiet)(void *board);

/* The CPU's device (its init): the executor at hz running ops (ud = r),
 * and the registers as its state.  cpu, machine, ud set first. */
bool x86_run_init(X86Run *r, GemuDevice *d, uint64_t hz, const GemuExecutorOps *ops);
uint64_t x86_run_elapsed(void *ud);

/* Give the chips the clocks they're behind; true when a frame began. */
static inline bool x86_run_catch_up(X86Run *r, X86RunAdvance advance, X86RunQuiet quiet) {
    uint32_t c = r->behind;
    r->behind = 0;
    bool frame = c && advance(r->ud, c);
    r->quiet_left = quiet(r->ud);
    return frame;
}

/* After a port access: the chips are looked at again after this instruction. */
static inline void x86_run_touched(X86Run *r) { r->quiet_left = 0; }

/* The executor's run (ud = the X86Run). */
static inline uint64_t x86_run_cpu(void *ud, X86RunAdvance advance, X86RunQuiet quiet) {
    X86Run *r = ud;
    X86Cpu *cpu = r->cpu;
    r->run_done = 0;
    r->quiet_left = quiet(r->ud);      /* (behind is 0 between runs) */
    while (r->run_done < gemu_executor_budget(r->exec)) {   /* (the budget can shrink mid-run) */
        if (r->steps_left) {           /* stepping: no breakpoints, frames don't stop it */
            unsigned c = x86_step(cpu);
            r->run_done += c;
            advance(r->ud, c);
            if (--r->steps_left == 0) gemu_machine_stop(r->machine);
            continue;
        }
        if (r->check_bp && !cpu->halted &&
            gemu_monitor_check_exec(r->monitor, x86_linear(cpu->cs, cpu->ip))) {
            gemu_machine_stop(r->machine);
            break;
        }
        unsigned c = x86_step(cpu);
        r->run_done += c;
        r->behind += c;
        if (r->behind >= r->quiet_left && x86_run_catch_up(r, advance, quiet))
            gemu_machine_stop(r->machine);   /* a new frame */
    }
    if (r->behind) x86_run_catch_up(r, advance, quiet);   /* (nothing falls due: quiet wasn't reached) */
    return r->run_done;
}

/* Run to the next frame (or breakpoint), then mix the audio. */
void x86_run_frame(X86Run *r);
/* Exactly n instructions, mixing as it goes (as frames would: wavcapture). */
void x86_run_steps(X86Run *r, uint64_t n);
