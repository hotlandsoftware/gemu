#pragma once
/*
 * A machine's run loop: the window's input, the monitor's commands, a
 * frame of the machine, the picture and the pacing, in that order, until
 * the window is closed or the monitor quits.
 *
 * gemu_run() is the whole loop, for a machine whose frame is one call.
 * A machine that paces itself (to its sound, a netplay peer...) writes
 * its own loop out of the pieces: gemu_run_display(), gemu_run_monitor()
 * and gemu_run_pace().
 */
#include <stdbool.h>
#include <stdint.h>

typedef struct GemuMachine GemuMachine;
typedef struct GemuMonitor GemuMonitor;
typedef struct GemuDisplay GemuDisplay;

typedef struct GemuRunLoop {
    GemuMachine *machine;      /* paced to its time */
    GemuMonitor *monitor;
    GemuDisplay *display;      /* NULL: headless */
    void        *ud;           /* the hooks' argument */
    bool         no_shutdown;  /* -no-shutdown: the monitor's quit pauses */
    bool         close_ignored_with_no_shutdown;  /* and so does closing the window */
    unsigned     idle_ms;      /* paused: how long a pass sleeps (a frame) */

    /* The monitor's system_reset, and the window's reset. */
    void (*reset)(void *ud);
    /* The monitor's step: n instructions (as the monitor counts them). */
    void (*step)(void *ud, uint32_t n);
    /* Every pass, before the frame: the held actions (0 headless). */
    void (*input)(void *ud, uint32_t held, bool paused);
    /* Running: one frame of the machine. */
    void (*frame)(void *ud);
    /* Every pass, after the frame: the picture.  NULL: the machine's
     * screen (gemu_screen_render()) isn't drawn by the loop. */
    void (*present)(void *ud, bool paused);
} GemuRunLoop;

/* The whole loop: starts the monitor, runs until quit, stops it. */
void gemu_run(const GemuRunLoop *l);

/* The window's events: the held actions in *held (0 headless), a reset
 * asked for there done.  False once it has been closed. */
bool gemu_run_display(const GemuRunLoop *l, uint32_t *held);

/* The monitor's queued commands: reset and step done, quit pausing with
 * -no-shutdown.  False on quit. */
bool gemu_run_monitor(const GemuRunLoop *l);

/* Running: paced to the machine's time.  Paused: idle_ms of sleep, and
 * the pacing starts over afterwards. */
void gemu_run_pace(const GemuRunLoop *l, bool paused);
