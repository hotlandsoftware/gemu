/*
 * The standard window menu bar, the same for every machine:
 *
 *   Machine  Pause, Reset, Screenshot, Quit
 *   Blocks   one submenu per monitor media device: Change..., Eject, Flip
 *            (an archive holding several ROMs: which one, from a list)
 *   Input    Add device... (from a list), one submenu per input port (what's
 *            in it; change it, its bindings, unplug it), one entry per input
 *            device not in a port (its bindings), reset bindings
 *   Debug    Hex Editor (machines that have one)
 *   View     which monitor to show (machines with several)
 *   Netplay  Connect..., Lobby..., Disconnect (machines that can play online)
 *   Help     About GEMU
 *
 * Actions go through the machine's monitor where possible, so the menus do
 * exactly what the equivalent monitor command does.
 */
#include "gemu_display_priv.h"
#include "gemu/menu.h"
#include "gemu/gemu.h"
#include "gemu/util.h"
#include "gemu/args.h"
#include "gemu/archive.h"
#include "gemu/monitor_vc.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* ── Machine ─────────────────────────────────────────────────────────────── */

static bool is_paused(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    return gemu_monitor_is_paused(d->monitor);
}

static void toggle_pause(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    gemu_monitor_enqueue_command(d->monitor, gemu_monitor_is_paused(d->monitor) ? "cont" : "stop");
}

static void do_reset(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    if (d->monitor) gemu_monitor_enqueue_command(d->monitor, "system_reset");
    else            d->reset = true;
}

static void do_screenshot(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    char cmd[96];
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    strftime(cmd, sizeof(cmd), "screendump gemu-%Y%m%d-%H%M%S.png", tm);
    gemu_monitor_enqueue_command(d->monitor, cmd);
}

static void do_quit(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    d->quit = true;
}

static bool never(void *ud, int arg);

/* ── Input ports ─────────────────────────────────────────────────────────
 * The devices go by their names in the device catalog; plugging in and out
 * is device_add / device_del, as typed at the monitor (the port titles show
 * the monitor's names for the devices).  Lists rather than submenus of
 * every device, so a machine with many stays usable. */

static const GemuDevDesc3 catalog[] = {
#include "generated/devices.inc"
    { NULL, NULL, NULL }
};

/* The catalog's description of a device, without its " [status]". */
static void device_title(const char *driver, char *out, size_t len) {
    snprintf(out, len, "%s", driver);
    for (const GemuDevDesc3 *c = catalog; c->name; c++) {
        if (strcmp(c->name, driver) != 0) continue;
        size_t n = strlen(c->desc);
        const char *b = strrchr(c->desc, '[');
        if (b && b > c->desc && b[-1] == ' ' && c->desc[n - 1] == ']')
            n = (size_t)(b - 1 - c->desc);
        snprintf(out, len, "%.*s", (int)n, c->desc);
        return;
    }
}

#define MAX_INPUT_DEVICES 32

/* Every device some port of the kind takes (input ports, or drive bays:
 * storage), in the ports' order, once each. */
static int machine_devices(GemuMonitor *mon, bool storage, const char *out[MAX_INPUT_DEVICES]) {
    int n = 0;
    for (int i = 0; i < gemu_monitor_input_port_count(mon); i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(mon, i);
        if (p->storage != storage) continue;
        for (int j = 0; p->drivers[j]; j++) {
            bool seen = false;
            for (int k = 0; k < n && !seen; k++) seen = strcasecmp(out[k], p->drivers[j]) == 0;
            if (!seen && n < MAX_INPUT_DEVICES) out[n++] = p->drivers[j];
        }
    }
    return n;
}

static bool port_takes(const GemuInputPort *p, const char *driver) {
    for (int j = 0; p->drivers[j]; j++)
        if (strcasecmp(p->drivers[j], driver) == 0) return true;
    return false;
}

/* ── Plugging in, from lists ──
 * Input > Add device... lists every device the machine's ports take; one
 * that fits several ports then asks which (what's in it comes out first).
 * Input > Port N > Plug in... lists only what that port takes.  Blocks >
 * Add drive... is the same for the drive bays (storage ports).  The
 * machine is paused while a list is up (SDL draws it in the window), as for
 * an archive's ROMs. */
typedef struct {
    GemuDisplay *d;
    int    port;                       /* the port asked for; -1: any */
    bool   storage;                    /* a drive bay's (Add drive...) */
    char   driver[48];                 /* step 2: the device picked */
    const char *devs[MAX_INPUT_DEVICES];
    int    ports[128];                 /* step 2: the ports offered */
    char  *items[MAX_INPUT_DEVICES > 128 ? MAX_INPUT_DEVICES : 128];
    int    n;
    bool   resume;                     /* paused for the list: "cont" after */
} DevicePick;

static void pick_items_free(DevicePick *p) {
    for (int i = 0; i < p->n; i++) free(p->items[i]);
    p->n = 0;
}

static void pick_finish(DevicePick *p) {
    pick_items_free(p);
    if (p->resume) gemu_monitor_enqueue_command(p->d->monitor, "cont");
    free(p);
}

static void plug_into(GemuDisplay *d, int port, const char *driver) {
    const GemuInputPort *p = gemu_monitor_input_port_get(d->monitor, port);
    if (!p || strcasecmp(p->driver, driver) == 0) return;   /* already in */
    char cmd[128];
    if (p->driver[0]) {         /* something else is in it: out first */
        snprintf(cmd, sizeof(cmd), "device_del %s", p->id[0] ? p->id : p->name);
        gemu_monitor_enqueue_command(d->monitor, cmd);
    }
    snprintf(cmd, sizeof(cmd), "device_add %s,bus=%s", driver, p->name);
    gemu_monitor_enqueue_command(d->monitor, cmd);
}

static const char *port_label(const GemuInputPort *p) { return p->label ? p->label : p->name; }

static void port_picked(void *ud, int index) {
    DevicePick *p = ud;
    if (index >= 0 && index < p->n) plug_into(p->d, p->ports[index], p->driver);
    pick_finish(p);
}

static void device_picked(void *ud, int index) {
    DevicePick *p = ud;
    GemuDisplay *d = p->d;
    if (index < 0 || index >= p->n) { pick_finish(p); return; }
    snprintf(p->driver, sizeof(p->driver), "%s", p->devs[index]);
    pick_items_free(p);
    if (p->port >= 0) { plug_into(d, p->port, p->driver); pick_finish(p); return; }
    /* the ports it fits; one alone: straight in */
    int sel = -1;
    for (int i = 0; i < gemu_monitor_input_port_count(d->monitor) && p->n < 128; i++) {
        const GemuInputPort *port = gemu_monitor_input_port_get(d->monitor, i);
        if (port->storage != p->storage || !port_takes(port, p->driver)) continue;
        char item[200];
        snprintf(item, sizeof(item), "%s: %s", port_label(port),
                 port->driver[0] ? port->driver : "(empty)");
        if (!port->driver[0] && sel < 0) sel = p->n;
        p->ports[p->n] = i;
        p->items[p->n++] = strdup(item);
    }
    if (p->n == 1) {
        plug_into(d, p->ports[0], p->driver);
        pick_finish(p);
        return;
    }
    if (p->n == 0) { pick_finish(p); return; }
    char prompt[120];
    snprintf(prompt, sizeof(prompt), p->storage ? "Put the %s in which bay?"
                                                : "Plug %s into which port?", p->driver);
    d->ui_choose_item(d, p->storage ? "Add drive" : "Add device", prompt, "Plug in",
                      p->items, p->n, sel < 0 ? 0 : sel, port_picked, p);
}

/* port: the port, or -1 for any of the kind */
static void pick(GemuDisplay *d, int port, bool storage) {
    if (!d->ui_choose_item) return;
    DevicePick *p = calloc(1, sizeof(*p));
    if (!p) return;
    p->d = d;
    p->port = port;
    p->storage = storage;
    const char *all[MAX_INPUT_DEVICES];
    int n_all = machine_devices(d->monitor, storage, all);
    const GemuInputPort *only = port >= 0 ? gemu_monitor_input_port_get(d->monitor, port) : NULL;
    int sel = 0;
    for (int k = 0; k < n_all; k++) {
        if (only && !port_takes(only, all[k])) continue;
        char title[96];
        device_title(all[k], title, sizeof(title));
        if (only && strcasecmp(only->driver, all[k]) == 0) sel = p->n;
        p->devs[p->n] = all[k];
        p->items[p->n++] = strdup(title);
    }
    if (p->n == 0) { free(p); return; }
    char prompt[160];
    if (only)         snprintf(prompt, sizeof(prompt), "Plug which device into %s?", port_label(only));
    else if (storage) snprintf(prompt, sizeof(prompt), "Add which drive?");
    else              snprintf(prompt, sizeof(prompt), "Plug in which device?");
    p->resume = !gemu_monitor_is_paused(d->monitor);
    if (p->resume) gemu_monitor_enqueue_command(d->monitor, "stop");
    d->ui_choose_item(d, storage ? "Add drive" : "Add device", prompt,
                      only ? "Plug in" : "Add", p->items, p->n, sel, device_picked, p);
}

/* Input > Add device... (arg -1) and a port's Plug in... (arg: the port) */
static void pick_device(void *ud, int arg) { pick(ud, arg, false); }
/* Blocks > Add drive... */
static void pick_drive(void *ud, int arg) { (void)arg; pick(ud, -1, true); }

static bool can_pick(void *ud, int arg) {
    (void)arg;
    return ((GemuDisplay *)ud)->ui_choose_item != NULL;
}

/* Input > Port N: arg = the port */
static void port_unplug(void *ud, int arg) {
    GemuDisplay *d = ud;
    const GemuInputPort *p = gemu_monitor_input_port_get(d->monitor, arg);
    if (!p || !p->driver[0]) return;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "device_del %s", p->id[0] ? p->id : p->name);
    gemu_monitor_enqueue_command(d->monitor, cmd);
}

/* The drive bay whose drive is the media slot `name`, or -1. */
static int media_bay(GemuDisplay *d, const char *name) {
    for (int i = 0; i < gemu_monitor_input_port_count(d->monitor); i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(d->monitor, i);
        if (p->storage && p->media && strcmp(p->media, name) == 0) return i;
    }
    return -1;
}

static bool port_not_empty(void *ud, int arg) {
    const GemuInputPort *p = gemu_monitor_input_port_get(((GemuDisplay *)ud)->monitor, arg);
    return p && p->driver[0];
}

/* The bindings page of what's in port i: the page named as its driver, the
 * same count in (a second nes-controller's is "nes-controller (2)", as the
 * page labels number them); -1 when it has none (the Zapper). */
static int port_page(GemuDisplay *d, int port) {
    const GemuInputPort *p = gemu_monitor_input_port_get(d->monitor, port);
    if (!p || !p->driver[0] || !d->ui_input_pages || !d->ui_input_page_label) return -1;
    int nth = 1;
    for (int j = 0; j < port; j++) {
        const GemuInputPort *q = gemu_monitor_input_port_get(d->monitor, j);
        if (q && strcasecmp(q->driver, p->driver) == 0) nth++;
    }
    char want[96], label[96];
    if (nth > 1) snprintf(want, sizeof(want), "%s (%d)", p->driver, nth);
    else         snprintf(want, sizeof(want), "%s", p->driver);
    int n = d->ui_input_pages(d);
    for (int i = 0; i < n; i++) {
        d->ui_input_page_label(d, i, label, sizeof(label));
        if (strcmp(label, want) == 0) return i;
    }
    return -1;
}

static void input_config(void *ud, int page);

/* Input: Add device..., then one submenu per port (its title says what's
 * in it): Plug in... (or Change device...), Controls... (its bindings, when
 * it has some) and Unplug.  page_of_port[i]: the page Controls... opens. */
static void add_port_menus(GemuDisplay *d, GemuMenu *input, const int *page_of_port) {
    GemuMenuItem *it = gemu_menu_add(input, GEMU_MENU_ACTION, "Add device...", pick_device, d, -1);
    it->enabled = can_pick;
    gemu_menu_add_separator(input);
    int n = gemu_monitor_input_port_count(d->monitor);
    for (int i = 0; i < n && i < 128; i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(d->monitor, i);
        if (p->storage) continue;                  /* (Blocks: Add drive...) */
        char label[96];
        snprintf(label, sizeof(label), "%s: %s", port_label(p),
                 p->driver[0] ? p->driver : "(empty)");
        GemuMenu *sub = gemu_menu_add_submenu(input, label);
        it = gemu_menu_add(sub, GEMU_MENU_ACTION, p->driver[0] ? "Change device..." : "Plug in...",
                           pick_device, d, i);
        it->enabled = can_pick;
        if (page_of_port[i] >= 0)
            gemu_menu_add(sub, GEMU_MENU_ACTION, "Controls...", input_config, d, page_of_port[i]);
        it = gemu_menu_add(sub, GEMU_MENU_ACTION, "Unplug", port_unplug, d, i);
        it->enabled = port_not_empty;
    }
}

/* ── Blocks ──────────────────────────────────────────────────────────────── */

static const GemuMediaDevice *media(GemuDisplay *d, int i) {
    return gemu_monitor_media_get(d->monitor, i);
}

static const GemuMediaDevice *media_named(GemuDisplay *d, const char *name) {
    const GemuMediaDevice *dev;
    for (int i = 0; (dev = media(d, i)); i++)
        if (strcmp(dev->name, name) == 0) return dev;
    return NULL;
}

/* ── Which ROM of an archive ──
 * An archive holding several files (a GoodTools set: 1942.7z has 17
 * versions of the game) gives a list to pick from; the pick runs "change
 * NAME archive#member".  The machine is paused meanwhile (unless it was
 * already), as SDL's list is drawn in the window while it runs. */
typedef struct {
    GemuDisplay *d;
    char   media[48];
    char   archive[1024];
    char   current[512];      /* the member in the slot now; "" none */
    char **names;
    int    n;
    bool   resume;            /* paused for the list: "cont" after */
} ArchivePick;

static void archive_picked(void *ud, int index) {
    ArchivePick *p = ud;
    if (index >= 0 && index < p->n && strcmp(p->names[index], p->current) != 0) {
        char cmd[1700];
        snprintf(cmd, sizeof(cmd), "change %s \"%s#%s\"", p->media, p->archive, p->names[index]);
        gemu_monitor_enqueue_command(p->d->monitor, cmd);
    }
    if (p->resume) gemu_monitor_enqueue_command(p->d->monitor, "cont");
    gemu_archive_names_free(p->names, p->n);
    free(p);
}

/* The list for archive, if it holds several files and this window can
 * show one: true once offered. */
static bool archive_pick(GemuDisplay *d, const char *media_name, const char *archive,
                         const char *current) {
    if (!d->ui_choose_item || !d->monitor || !gemu_archive_is_archive(archive)) return false;
    char **names;
    int n = gemu_archive_list(archive, &names);
    if (n < 2) { gemu_archive_names_free(names, n > 0 ? n : 0); return false; }
    ArchivePick *p = calloc(1, sizeof(*p));
    if (!p) { gemu_archive_names_free(names, n); return false; }
    *p = (ArchivePick){ .d = d, .names = names, .n = n };
    snprintf(p->media, sizeof(p->media), "%s", media_name);
    snprintf(p->archive, sizeof(p->archive), "%s", archive);
    snprintf(p->current, sizeof(p->current), "%s", current ? current : "");
    int sel = -1;
    for (int i = 0; i < n && sel < 0 && p->current[0]; i++)
        if (strcmp(names[i], p->current) == 0) sel = i;
    if (sel < 0) {
        const GemuMediaDevice *dev = media_named(d, media_name);
        sel = gemu_archive_best(names, n, dev ? dev->rom_ext : NULL);
    }
    const char *base = gemu_path_base(archive);
    char prompt[300];
    snprintf(prompt, sizeof(prompt), "%s holds %d files. Load which one?", base, n);
    p->resume = !gemu_monitor_is_paused(d->monitor);
    if (p->resume) gemu_monitor_enqueue_command(d->monitor, "stop");
    d->ui_choose_item(d, "Choose a ROM", prompt, "Load", names, n, sel < 0 ? 0 : sel, archive_picked, p);
    return true;
}

void gemu_display_offer_archive(GemuDisplay *d, const char *media_name, const char *archive,
                                const char *current) {
    if (!d || !media_name || !archive || !d->ui_choose_item) return;
    snprintf(d->offer_media, sizeof(d->offer_media), "%s", media_name);
    snprintf(d->offer_archive, sizeof(d->offer_archive), "%s", archive);
    snprintf(d->offer_current, sizeof(d->offer_current), "%s", current ? current : "");
    d->offer_wait = 10;            /* polls: the window shown and drawn first */
}

void gemu_display_menu_poll(GemuDisplay *d) {
    if (d->offer_wait <= 0 || --d->offer_wait > 0) return;
    archive_pick(d, d->offer_media, d->offer_archive, d->offer_current);
}

/* Change... picks a file, then runs "change NAME FILE" - or for an
 * archive of several, the list first. */
typedef struct { GemuDisplay *d; int index; } ChangeCtx;
static ChangeCtx change_ctx;

static void change_chosen(void *ud, const char *path) {
    ChangeCtx *c = ud;
    const GemuMediaDevice *dev = media(c->d, c->index);
    if (!dev || !path || !*path) return;
    if (archive_pick(c->d, dev->name, path, NULL)) return;
    char cmd[700];
    snprintf(cmd, sizeof(cmd), "change %s \"%s\"", dev->name, path);
    gemu_monitor_enqueue_command(c->d->monitor, cmd);
}

static void drive_change(void *ud, int i) {
    GemuDisplay *d = ud;
    const GemuMediaDevice *dev = media(d, i);
    if (!dev || !d->ui_choose_file) return;
    change_ctx = (ChangeCtx){ d, i };
    char title[96];
    snprintf(title, sizeof(title), "Insert media into %s", dev->name);
    d->ui_choose_file(d, title, change_chosen, &change_ctx);
}

static void drive_eject(void *ud, int i) {
    GemuDisplay *d = ud;
    const GemuMediaDevice *dev = media(d, i);
    char cmd[96];
    if (!dev) return;
    snprintf(cmd, sizeof(cmd), "eject %s", dev->name);
    gemu_monitor_enqueue_command(d->monitor, cmd);
}

static void drive_flip(void *ud, int i) {
    GemuDisplay *d = ud;
    const GemuMediaDevice *dev = media(d, i);
    char cmd[96];
    if (!dev) return;
    snprintf(cmd, sizeof(cmd), "flip %s", dev->name);
    gemu_monitor_enqueue_command(d->monitor, cmd);
}

static bool drive_has_media(void *ud, int i) {
    const GemuMediaDevice *dev = media(ud, i);
    return dev && dev->file[0];
}

static bool can_choose_file(void *ud, int i) {
    (void)i;
    GemuDisplay *d = ud;
    return d->ui_choose_file != NULL;
}

static bool never(void *ud, int arg) {
    (void)ud; (void)arg;
    return false;
}

/* ── View > Zoom ─────────────────────────────────────────────────── */

static bool zoom_fit_is(void *ud, int arg) {
    (void)arg;
    return !((const GemuDisplay *)ud)->zoom_fixed;
}

static void zoom_fit_toggle(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    gemu_display_zoom_to_fit(d, d->zoom_fixed);
}

static bool zoom_fit_possible(void *ud, int arg) {
    (void)arg;
    return ((const GemuDisplay *)ud)->do_set_zoom != NULL;
}

static void zoom_step(void *ud, int step) {
    gemu_display_zoom(ud, step);
}

static bool zoom_can_step(void *ud, int step) {
    const GemuDisplay *d = ud;
    return step > 0 ? d->zoom < GEMU_DISPLAY_MAX_ZOOM : step < 0 ? d->zoom > 1 : true;
}

/* ── Input / Help ────────────────────────────────────────────────── */

static void input_config(void *ud, int page) {
    GemuDisplay *d = ud;
    if (d->ui_input_config) d->ui_input_config(d, page);
}

static void reset_bindings(void *ud, int arg) {
    (void)arg;
    gemu_display_reset_input_bindings(ud);
}

static bool head_is(void *ud, int head) {
    const GemuDisplay *d = ud;
    return !d->console_shown && gemu_display_head(ud) == head;
}

static void select_head(void *ud, int head) {
    GemuDisplay *d = ud;
    if (d->console_shown) d->do_show_console(d, false);
    gemu_display_select_head(ud, head);
}

/* -monitor vc's console (QEMU's compatmonitor0) */
static bool console_is(void *ud, int arg) {
    (void)arg;
    return ((const GemuDisplay *)ud)->console_shown;
}

static bool console_running(void *ud, int arg) {
    (void)ud; (void)arg;
    return gemu_monitor_vc_active();
}

static void show_console(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    if (gemu_monitor_vc_active()) d->do_show_console(d, true);
}

static void detach_head(void *ud, int head) {
    gemu_display_detach_head(ud, head);
}

static bool can_detach(void *ud, int head) {
    GemuDisplay *d = ud;
    if (!d->do_detach_head) return false;
    for (int i = 0; i < d->n_heads; i++)
        if (i != head && !d->head_detached[i]) return true;   /* one left for the main window */
    return false;
}

static void close_head(void *ud, int head) {
    GemuDisplay *d = ud;
    if (d->do_close_head) d->do_close_head(d, head);
}

static void hex_editor(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    if (d->hex_toggle_cb) d->hex_toggle_cb(d->hex_toggle_ud);
}

static void debug_item(void *ud, int i) {
    GemuDisplay *d = ud;
    d->debug_items[i].activate(d->debug_items[i].ud);
}

static void netplay_item(void *ud, int i) {
    GemuDisplay *d = ud;
    d->netplay_items[i].activate(d->netplay_items[i].ud);
}

static bool netplay_item_enabled(void *ud, int i) {
    GemuDisplay *d = ud;
    return !d->netplay_items[i].enabled || d->netplay_items[i].enabled(d->netplay_items[i].ud);
}

static void about(void *ud, int arg) {
    (void)arg;
    GemuDisplay *d = ud;
    if (d->ui_about) d->ui_about(d);
}

const char *gemu_display_about_text(void) {
    return "GEMU " GEMU_VERSION_STR " - Generic EMUlator\n"
           "\n"
           "Emulating everything in existence!\n"
           "\n"
           "Build date: " __DATE__ "\n"
           "Type 'help' in monitor for commands.";
}

/* ── The bar ─────────────────────────────────────────────────────────────── */

GemuMenu *gemu_display_build_menubar(GemuDisplay *d) {
    GemuMenu *bar = gemu_menu_new("");
    GemuMenuItem *it;

    GemuMenu *m = gemu_menu_add_submenu(bar, "Machine");
    if (d->monitor) {
        it = gemu_menu_add(m, GEMU_MENU_CHECK, "Pause", toggle_pause, d, 0);
        it->checked = is_paused;
    }
    gemu_menu_add(m, GEMU_MENU_ACTION, "Reset", do_reset, d, 0);
    if (d->monitor)
        gemu_menu_add(m, GEMU_MENU_ACTION, "Screenshot", do_screenshot, d, 0);
    gemu_menu_add_separator(m);
    gemu_menu_add(m, GEMU_MENU_ACTION, "Quit", do_quit, d, 0);

    int n_media = gemu_monitor_media_count(d->monitor);
    bool bays = false;
    for (int i = 0; i < gemu_monitor_input_port_count(d->monitor); i++)
        bays |= gemu_monitor_input_port_get(d->monitor, i)->storage;
    if (n_media > 0 || bays) {
        GemuMenu *drives = gemu_menu_add_submenu(bar, "Blocks");
        if (bays) {
            it = gemu_menu_add(drives, GEMU_MENU_ACTION, "Add drive...", pick_drive, d, -1);
            it->enabled = can_pick;
            if (n_media > 0) gemu_menu_add_separator(drives);
        }
        for (int i = 0; i < n_media; i++) {
            const GemuMediaDevice *dev = media(d, i);
            int bay = media_bay(d, dev->name);
            const GemuInputPort *b = gemu_monitor_input_port_get(d->monitor, bay);
            if (b && !b->driver[0]) continue;      /* its bay is empty: no drive */
            char label[160];
            snprintf(label, sizeof(label), "%s: %s", dev->name,
                     dev->file[0] ? gemu_path_base(dev->file) : "(empty)");
            GemuMenu *sub = gemu_menu_add_submenu(drives, label);
            if (dev->change) {
                it = gemu_menu_add(sub, GEMU_MENU_ACTION, "Change...", drive_change, d, i);
                it->enabled = can_choose_file;
            }
            if (dev->eject) {
                it = gemu_menu_add(sub, GEMU_MENU_ACTION, "Eject", drive_eject, d, i);
                it->enabled = drive_has_media;
            }
            if (dev->flip) {
                it = gemu_menu_add(sub, GEMU_MENU_ACTION, "Flip disk", drive_flip, d, i);
                it->enabled = drive_has_media;
            }
            if (b) {
                gemu_menu_add_separator(sub);
                gemu_menu_add(sub, GEMU_MENU_ACTION, "Remove drive", port_unplug, d, bay);
            }
            if (sub->n == 0) {   /* fixed drive: listed, nothing to do */
                it = gemu_menu_add(sub, GEMU_MENU_ACTION, "(not removable)", NULL, d, i);
                it->enabled = never;
            }
        }
    }

    /* Input: the ports, then one entry per input device not in one (its
     * key/controller bindings; "Other: NAME" below the ports); no tab at
     * all when the machine has no remappable input. */
    int n_inputs = d->ui_input_pages ? d->ui_input_pages(d) : 0;
    int n_ports = 0;                               /* the input ports */
    for (int i = 0; i < gemu_monitor_input_port_count(d->monitor); i++)
        n_ports += !gemu_monitor_input_port_get(d->monitor, i)->storage;
    if (n_inputs > 0 || n_ports > 0) {
        GemuMenu *input = gemu_menu_add_submenu(bar, "Input");
        /* a port's page goes in its submenu (Controls...); the rest, such
         * as the 2600's console switches, stay here */
        int page_of_port[128];
        bool in_port[128] = { false };
        for (int i = 0; i < n_ports && i < 128; i++) {
            page_of_port[i] = port_page(d, i);
            if (page_of_port[i] >= 0 && page_of_port[i] < 128) in_port[page_of_port[i]] = true;
        }
        if (n_ports > 0)
            add_port_menus(d, input, page_of_port);   /* the "Other: NAME"s follow, no divider */
        for (int i = 0; i < n_inputs; i++) {
            if (i < 128 && in_port[i]) continue;
            char page[96], label[104];
            d->ui_input_page_label(d, i, page, sizeof(page));
            /* beside the ports' "Keyboard: keyboard", these as "Other: atari400" */
            snprintf(label, sizeof(label), "%s%s", n_ports > 0 ? "Other: " : "", page);
            gemu_menu_add(input, GEMU_MENU_ACTION, label, input_config, d, i);
        }
        if (d->do_reset_input_bindings)
            gemu_menu_add_separator(input);
        if (d->do_reset_input_bindings)
            gemu_menu_add(input, GEMU_MENU_ACTION, "Reset bindings to defaults", reset_bindings, d, 0);
    }

    if (d->hex_toggle_cb || d->n_debug_items) {
        GemuMenu *debug = gemu_menu_add_submenu(bar, "Debug");
        if (d->hex_toggle_cb)
            gemu_menu_add(debug, GEMU_MENU_ACTION, "Hex Editor", hex_editor, d, 0);
        for (int i = 0; i < d->n_debug_items; i++)
            gemu_menu_add(debug, GEMU_MENU_ACTION, d->debug_items[i].label, debug_item, d, i);
    }

    /* View: the picture's zoom, as QEMU's; which monitor the window shows,
     * on machines with several, and the monitor console (-monitor vc)
     * after them, as QEMU's consoles */
    bool console = d->do_show_console && gemu_monitor_vc_wanted();
    bool zoom = gemu_display_can_zoom(d);
    if (zoom || d->n_heads > 1 || console) {
        GemuMenu *view = gemu_menu_add_submenu(bar, "View");
        char label[96];
        if (zoom) {
            it = gemu_menu_add(view, GEMU_MENU_CHECK, "Zoom To Fit", zoom_fit_toggle, d, 0);
            it->checked = zoom_fit_is;
            it->enabled = zoom_fit_possible;
            it = gemu_menu_add(view, GEMU_MENU_ACTION, "Zoom In", zoom_step, d, +1);
            it->enabled = zoom_can_step;
            snprintf(it->shortcut, sizeof(it->shortcut), "Ctrl+Alt++");
            it = gemu_menu_add(view, GEMU_MENU_ACTION, "Zoom Out", zoom_step, d, -1);
            it->enabled = zoom_can_step;
            snprintf(it->shortcut, sizeof(it->shortcut), "Ctrl+Alt+-");
            it = gemu_menu_add(view, GEMU_MENU_ACTION, "Best Fit", zoom_step, d, 0);
            snprintf(it->shortcut, sizeof(it->shortcut), "Ctrl+Alt+0");
            if (d->n_heads > 1 || console) gemu_menu_add_separator(view);
        }
        /* the pictures, only when there's more than one view to pick */
        for (int i = 0; (d->n_heads > 1 || console) && i < gemu_display_pictures(d); i++) {
            snprintf(label, sizeof(label), "%s%s", d->n_heads > 1 ? d->heads[i].name : "Picture",
                     d->n_heads > 1 && d->head_detached[i] ? " (own window)" : "");
            it = gemu_menu_add(view, GEMU_MENU_RADIO, label, select_head, d, i);
            it->checked = head_is;
            if (i < 9) snprintf(it->shortcut, sizeof(it->shortcut), "Ctrl+Alt+%d", i + 1);
        }
        if (console) {
            int n = gemu_display_pictures(d);
            /* a console in the window is one of its views; a window of its
             * own (Windows) is just opened */
            it = gemu_menu_add(view, d->console_in_window ? GEMU_MENU_RADIO : GEMU_MENU_ACTION,
                               "Monitor", show_console, d, 0);
            if (d->console_in_window) it->checked = console_is;
            it->enabled = console_running;
            if (n < 9) snprintf(it->shortcut, sizeof(it->shortcut), "Ctrl+Alt+%d", n + 1);
        }
        if (d->do_detach_head && d->n_heads > 1) {
            gemu_menu_add_separator(view);
            snprintf(label, sizeof(label), "Detach %s to new window", d->heads[d->head].name);
            it = gemu_menu_add(view, GEMU_MENU_ACTION, label, detach_head, d, d->head);
            it->enabled = can_detach;
            for (int i = 0; i < d->n_heads; i++)
                if (d->head_detached[i]) {
                    snprintf(label, sizeof(label), "Close %s window", d->heads[i].name);
                    gemu_menu_add(view, GEMU_MENU_ACTION, label, close_head, d, i);
                }
        }
    }

    if (d->n_netplay_items) {
        GemuMenu *np = gemu_menu_add_submenu(bar, "Netplay");
        for (int i = 0; i < d->n_netplay_items; i++) {
            it = gemu_menu_add(np, GEMU_MENU_ACTION, d->netplay_items[i].label, netplay_item, d, i);
            it->enabled = netplay_item_enabled;
        }
    }

    if (d->ui_about) {
        GemuMenu *help = gemu_menu_add_submenu(bar, "Help");
        gemu_menu_add(help, GEMU_MENU_ACTION, "About GEMU", about, d, 0);
    }
    return bar;
}
