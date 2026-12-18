/* A machine's run loop: see gemu/run.h. */
#include "gemu/run.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include "gemu/dev/scheduler.h"
#include "gemu/util.h"

bool gemu_run_display(const GemuRunLoop *l, uint32_t *held) {
    *held = 0;
    if (!l->display) return true;
    *held = gemu_display_poll(l->display);
    if (gemu_display_should_quit(l->display)) {
        if (!(l->no_shutdown && l->close_ignored_with_no_shutdown)) return false;
        gemu_display_clear_flags(l->display);
        *held = 0;
    }
    if (gemu_display_reset_requested(l->display)) {
        gemu_display_clear_flags(l->display);
        if (l->reset) l->reset(l->ud);
    }
    return true;
}

bool gemu_run_monitor(const GemuRunLoop *l) {
    GemuMonCmd cmd;
    while ((cmd = gemu_monitor_poll(l->monitor)) != GEMU_MON_NONE) {
        if (cmd == GEMU_MON_QUIT) {
            if (!l->no_shutdown) return false;
            gemu_monitor_shutdown_or_pause(l->monitor, true);
        } else if (cmd == GEMU_MON_RESET) {
            if (l->reset) l->reset(l->ud);
        } else if (cmd == GEMU_MON_STEP) {
            if (l->step) l->step(l->ud, gemu_monitor_step_count(l->monitor));
        }
    }
    return true;
}

void gemu_run_pace(const GemuRunLoop *l, bool paused) {
    if (!paused) {
        gemu_machine_pace(l->machine, 0);
    } else {
        gemu_machine_pace_reset(l->machine);
        gemu_sleep_ms(l->idle_ms);
    }
}

void gemu_run(const GemuRunLoop *l) {
    gemu_monitor_start(l->monitor);
    for (;;) {
        uint32_t held;
        if (!gemu_run_display(l, &held) || !gemu_run_monitor(l)) break;
        bool paused = gemu_monitor_is_paused(l->monitor);
        gemu_display_set_paused(l->display, paused);
        if (l->input) l->input(l->ud, held, paused);
        if (!paused && l->frame) l->frame(l->ud);
        if (l->present) l->present(l->ud, paused);
        gemu_run_pace(l, paused);
    }
    gemu_monitor_stop(l->monitor);
}
