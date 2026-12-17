#pragma once
/*
 * -monitor vc: the monitor as a console of the machine's window, as QEMU's
 * graphical displays have it (Ctrl+Alt+2, after the machine's picture).
 *
 * monitor.c keeps what the monitor printed here; the display draws it and
 * types into it.  SDL (and -display mac) shows it in the window itself
 * (vc_console.c); Windows has a monitor window (monitor_vc_win32.c).  A
 * display that can show it says so with gemu_monitor_vc_set_host() before
 * the monitor starts; under any other, -monitor vc is -monitor stdio.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GemuMonitor GemuMonitor;

/* -monitor vc was asked for (what the next monitor created will use). */
bool     gemu_monitor_vc_wanted(void);
/* A display that shows the console was created (true) or destroyed. */
void     gemu_monitor_vc_set_host(bool can_show);
bool     gemu_monitor_vc_host(void);
/* The monitor is running on the console: it has something to show. */
bool     gemu_monitor_vc_active(void);

/* What the monitor printed, from *pos on: copies up to len bytes into buf,
 * returns how many, and moves *pos past them.  The oldest output is
 * dropped after a while; a *pos from before that starts at the oldest
 * kept.  Start with *pos = 0. */
size_t   gemu_monitor_vc_read(uint64_t *pos, char *buf, size_t len);
/* How much has been printed so far (the *pos that reads nothing new). */
uint64_t gemu_monitor_vc_end(void);
/* Bumps whenever there is more to read (cheap to poll). */
uint64_t gemu_monitor_vc_serial(void);
/* Output printed while no command was running (a breakpoint hit, the
 * machine stopping): bumps then, so a window can come up for it. */
uint64_t gemu_monitor_vc_unasked(void);

/* A line typed at the "(gemu) " prompt: shown after it, and run between
 * frames.  The history of lines typed is kept here, for every front end. */
void     gemu_monitor_vc_submit(const char *line);
/* After "change vnc password": the next line is the password (Enter it
 * with gemu_monitor_vc_submit; show it masked, if at all). */
bool     gemu_monitor_vc_reading_password(void);
/* Line i of the history, 0 the oldest; NULL past the end. */
const char *gemu_monitor_vc_history(int i);
int      gemu_monitor_vc_history_count(void);

/* monitor.c's side */
void     gemu_monitor_vc_attach(GemuMonitor *mon);   /* NULL: detach */
void     gemu_monitor_vc_write(const char *s, size_t n, bool unasked);
