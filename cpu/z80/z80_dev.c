/* The Z80 as a core device: see z80_dev.h. */
#include "z80_dev.h"
#include "z80_state.h"
#include "gemu/dev/state.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    Z80           cpu;
    uint64_t      insns;
    GemuExecutor *exec;
    GemuCpuHooks  h;
    uint64_t      run_start;
    GemuCpuEnd    ended;
    bool          end_req;     /* gemu_z80_end_run: end the run after this instruction */
    GemuCpuEnd    end_why;
} Cpu;

Z80 *gemu_z80(GemuDevice *d) { return &((Cpu *)d->priv)->cpu; }
GemuCpuEnd gemu_z80_ended(GemuDevice *d) { return ((Cpu *)d->priv)->ended; }
uint64_t gemu_z80_insns(GemuDevice *d) { return ((Cpu *)d->priv)->insns; }

void gemu_z80_set_hooks(GemuDevice *d, const GemuCpuHooks *h) {
    Cpu *c = d->priv;
    if (h) c->h = *h;
    else memset(&c->h, 0, sizeof c->h);
}

void gemu_z80_end_run(GemuDevice *d, GemuCpuEnd why) {
    Cpu *c = d->priv;
    c->end_req = true;
    c->end_why = why;
}

static bool cpu_init(GemuDevice *d) {
    Cpu *c = d->priv;
    z80_init(&c->cpu);
    return z80_state_add(d, "", &c->cpu) && GEMU_STATE_MEMBER(d, "", c, insns);
}

static void cpu_describe(GemuDevice *d, char *buf, size_t len) {
    const Cpu *c = d->priv;
    z80_format_state(&c->cpu, buf, len);
    size_t n = strlen(buf);
    if (n < len)
        snprintf(buf + n, len - n, "%sinstruction %" PRIu64, n && buf[n - 1] != '\n' ? "\n" : "", c->insns);
}

const GemuDeviceType gemu_z80_type = {
    .name = "z80", .desc = "Zilog Z80 CPU", .size = sizeof(Cpu),
    .init = cpu_init, .describe = cpu_describe,
};

static void plain_step(void *cpu) { z80_step(cpu); }

static uint64_t exec_run(void *ud, uint64_t budget) {
    GemuDevice *d = ud;
    Cpu *c = d->priv;
    (void)budget;
    c->run_start = c->cpu.cycles;
    c->end_req = false;
    uint64_t ran = gemu_cpu_run(d, &(GemuCpuRun){ .exec = c->exec, .clock = &c->cpu.cycles,
                                                  .step = plain_step, .cpu = &c->cpu,
                                                  .insns = &c->insns, .end_req = &c->end_req },
                                &c->h, &c->ended);
    if (c->end_req) {   /* gemu_z80_end_run(): its reason */
        if (c->ended == GEMU_CPU_BUDGET && c->end_why != GEMU_CPU_BUDGET)
            gemu_machine_stop(d->machine);
        c->ended = c->end_why;
    }
    return ran;
}

static uint64_t exec_elapsed(void *ud) {
    Cpu *c = ((GemuDevice *)ud)->priv;
    return c->cpu.cycles - c->run_start;
}

GemuExecutor *gemu_z80_exec(GemuDevice *d, uint64_t hz, const GemuCpuHooks *h) {
    Cpu *c = d->priv;
    static const GemuExecutorOps ops = { .run = exec_run, .elapsed = exec_elapsed };
    gemu_z80_set_hooks(d, h);
    if (!c->exec) c->exec = gemu_executor_new(d, hz, &ops, d);
    return c->exec;
}
