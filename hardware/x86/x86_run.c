/* An 8088 board's CPU on the scheduler: see x86_run.h. */
#include "x86_run.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"   /* gemu_mixer_run() */

uint64_t x86_run_elapsed(void *ud) { return ((X86Run *)ud)->run_done; }

bool x86_run_init(X86Run *r, GemuDevice *d, uint64_t hz, const GemuExecutorOps *ops) {
    X86Cpu *c = r->cpu;
    if (!(r->exec = gemu_executor_new(d, hz, ops, r))) return false;
    GEMU_STATE_VAR(d, "ax", c->ax.x);
    GEMU_STATE_VAR(d, "bx", c->bx.x);
    GEMU_STATE_VAR(d, "cx", c->cx.x);
    GEMU_STATE_VAR(d, "dx", c->dx.x);
    GEMU_STATE_VAR(d, "sp", c->sp);
    GEMU_STATE_VAR(d, "bp", c->bp);
    GEMU_STATE_VAR(d, "si", c->si);
    GEMU_STATE_VAR(d, "di", c->di);
    GEMU_STATE_VAR(d, "cs", c->cs);
    GEMU_STATE_VAR(d, "ds", c->ds);
    GEMU_STATE_VAR(d, "es", c->es);
    GEMU_STATE_VAR(d, "ss", c->ss);
    GEMU_STATE_VAR(d, "ip", c->ip);
    GEMU_STATE_VAR(d, "flags", c->flags);
    GEMU_STATE_VAR(d, "halted", c->halted);
    GEMU_STATE_VAR(d, "irq_pending", c->irq_pending);
    GEMU_STATE_VAR(d, "irq_vector", c->irq_vector);
    GEMU_STATE_VAR(d, "int_inhibit", c->int_inhibit);
    GEMU_STATE_VAR(d, "insn_count", c->insn_count);
    return true;
}

void x86_run_frame(X86Run *r) {
    r->check_bp = gemu_monitor_has_exec_breakpoints(r->monitor);
    gemu_machine_run_until(r->machine, gemu_machine_time(r->machine) + GEMU_SEC(1));
    gemu_mixer_run(r->machine);
}

void x86_run_steps(X86Run *r, uint64_t n) {
    r->steps_left = n;
    while (r->steps_left) {
        gemu_machine_run_until(r->machine, gemu_machine_time(r->machine) + GEMU_MSEC(20));
        gemu_mixer_run(r->machine);
    }
}
