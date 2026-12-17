/*
 * -monitor vc: what the monitor printed, kept for the display's console,
 * and the lines typed into it (gemu/monitor_vc.h).
 *
 * Output can come from the emulator thread (command answers, breakpoint
 * hits) and the display reads it on its own, so everything here is under
 * one lock.  The text is a ring: the newest VC_KEEP bytes, addressed by
 * how much was ever printed, so each reader keeps its own place.
 */
#include "monitor_priv.h"
#include "gemu/monitor_vc.h"
#include "gemu/vnc.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define VC_KEEP      (256 * 1024)
#define HISTORY_MAX  64

static pthread_mutex_t vc_lock = PTHREAD_MUTEX_INITIALIZER;
static char        ring[VC_KEEP];
static uint64_t    written;        /* bytes ever printed; ring holds the last VC_KEEP */
static uint64_t    unasked;
static GemuMonitor *vc_mon;
static bool        host;
static char        history[HISTORY_MAX][MON_LINE_MAX];
static int         n_history;
static bool        password;       /* the next line is "change vnc password"'s */

bool gemu_monitor_vc_wanted(void) {
    return mon_default_is_vc();
}

void gemu_monitor_vc_set_host(bool can_show) { host = can_show; }
bool gemu_monitor_vc_host(void)              { return host; }
bool gemu_monitor_vc_active(void)            { return vc_mon != NULL; }

void gemu_monitor_vc_attach(GemuMonitor *mon) {
    pthread_mutex_lock(&vc_lock);
    vc_mon = mon;
    pthread_mutex_unlock(&vc_lock);
}

void gemu_monitor_vc_write(const char *s, size_t n, bool is_unasked) {
    if (!n) return;
    pthread_mutex_lock(&vc_lock);
    if (n > VC_KEEP) {
        s += n - VC_KEEP;
        written += n - VC_KEEP;
        n = VC_KEEP;
    }
    size_t at = (size_t)(written % VC_KEEP);
    size_t first = n < VC_KEEP - at ? n : VC_KEEP - at;
    memcpy(ring + at, s, first);
    memcpy(ring, s + first, n - first);
    written += n;
    if (is_unasked) unasked++;
    pthread_mutex_unlock(&vc_lock);
}

size_t gemu_monitor_vc_read(uint64_t *pos, char *buf, size_t len) {
    pthread_mutex_lock(&vc_lock);
    uint64_t oldest = written > VC_KEEP ? written - VC_KEEP : 0;
    if (*pos < oldest) *pos = oldest;
    if (*pos > written) *pos = written;
    size_t n = (size_t)(written - *pos);
    if (n > len) n = len;
    for (size_t i = 0; i < n; ) {
        size_t at = (size_t)((*pos + i) % VC_KEEP);
        size_t run = VC_KEEP - at < n - i ? VC_KEEP - at : n - i;
        memcpy(buf + i, ring + at, run);
        i += run;
    }
    *pos += n;
    pthread_mutex_unlock(&vc_lock);
    return n;
}

uint64_t gemu_monitor_vc_end(void) {
    pthread_mutex_lock(&vc_lock);
    uint64_t w = written;
    pthread_mutex_unlock(&vc_lock);
    return w;
}

static void echo(const char *s) { gemu_monitor_vc_write(s, strlen(s), false); }

uint64_t gemu_monitor_vc_serial(void) { return gemu_monitor_vc_end(); }

uint64_t gemu_monitor_vc_unasked(void) {
    pthread_mutex_lock(&vc_lock);
    uint64_t u = unasked;
    pthread_mutex_unlock(&vc_lock);
    return u;
}

bool gemu_monitor_vc_reading_password(void) { return password; }

/* "change vnc password", as the stdio monitor does it: "Password: ", and
 * the next line (not shown, not kept) is it. */
static void set_vnc_password(const char *pw) {
    GemuVncServer *vnc = gemu_vnc_get();
    char err[160], msg[240];
    if (!vnc) {
        echo("vnc: not active\n");
        return;
    }
    if (strlen(pw) > 8)
        echo("warning: VNC passwords are limited to 8 characters; only the first 8 will be used\n");
    if (gemu_vnc_set_password(vnc, pw, err, sizeof(err)))
        echo("vnc: password changed\n");
    else {
        snprintf(msg, sizeof(msg), "vnc: %s\n", err);
        echo(msg);
    }
}

void gemu_monitor_vc_submit(const char *text) {
    char line[MON_LINE_MAX];
    snprintf(line, sizeof(line), "%s", text ? text : "");
    if (password) {
        password = false;
        echo("\n");
        set_vnc_password(line);
        return;
    }
    size_t len = strlen(line);
    while (len && (line[len - 1] == ' ' || line[len - 1] == '\t' ||
                   line[len - 1] == '\r' || line[len - 1] == '\n'))
        line[--len] = '\0';
    echo("(gemu) ");
    echo(line);
    echo("\n");
    if (!line[0]) return;

    pthread_mutex_lock(&vc_lock);
    if (!n_history || strcmp(history[n_history - 1], line) != 0) {
        if (n_history == HISTORY_MAX) {
            memmove(history[0], history[1], sizeof(history[0]) * (HISTORY_MAX - 1));
            n_history--;
        }
        memcpy(history[n_history++], line, len + 1);
    }
    GemuMonitor *mon = vc_mon;
    pthread_mutex_unlock(&vc_lock);

    if (!mon) {
        echo("monitor: not running\n");
    } else if (mon_line_is_vnc_password(line)) {
        if (!gemu_vnc_get()) {
            echo("vnc: not active\n");
        } else {
            echo("Password: ");
            password = true;
        }
    } else if (!gemu_monitor_enqueue_command(mon, line)) {
        echo("monitor: command queue full, dropped it\n");
    }
}

const char *gemu_monitor_vc_history(int i) {
    return i >= 0 && i < n_history ? history[i] : NULL;
}

int gemu_monitor_vc_history_count(void) { return n_history; }
