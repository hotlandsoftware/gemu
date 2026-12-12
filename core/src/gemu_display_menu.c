/*
 * The standard window menu bar, the same for every machine:
 *
 *   Machine  Pause, Reset, Screenshot, Quit
 *   Blocks   one submenu per monitor media device: Change..., Eject, Flip
 *            (an archive holding several ROMs: which one, from a list)
 *   Input    Add device, one submenu per input port (plug in or out), one
 *            entry per input device (its bindings), reset bindings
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
#include "gemu/args.h"
#include "gemu/archive.h"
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
 * Input > Add device: every device the machine's ports take, by its name in
 * the device catalog, into the first free port it fits (device_add).
 * Input > Port N: the same list, the ones that don't fit that port greyed
 * out with where they go, the one plugged in marked; and Unplug
 * (device_del).  As typed at the monitor (the port titles show the
 * monitor's names for the devices). */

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

/* Every device some port takes, in the ports' order, once each. */
static int machine_devices(GemuMonitor *mon, const char *out[MAX_INPUT_DEVICES]) {
    int n = 0;
    for (int i = 0; i < gemu_monitor_input_port_count(mon); i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(mon, i);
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

/* the device numbered `dev` in machine_devices(), or NULL */
static const char *device_at(GemuDisplay *d, int dev) {
    const char *devs[MAX_INPUT_DEVICES];
    int n = machine_devices(d->monitor, devs);
    return dev >= 0 && dev < n ? devs[dev] : NULL;
}

/* A free port that takes driver, or -1. */
static int free_port_for(GemuMonitor *mon, const char *driver) {
    for (int i = 0; i < gemu_monitor_input_port_count(mon); i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(mon, i);
        if (!p->driver[0] && port_takes(p, driver)) return i;
    }
    return -1;
}

/* Input > Add device: arg = the device's number */
static void add_device(void *ud, int arg) {
    GemuDisplay *d = ud;
    const char *drv = device_at(d, arg);
    if (!drv) return;
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "device_add %s", drv);
    gemu_monitor_enqueue_command(d->monitor, cmd);
}

static bool can_add_device(void *ud, int arg) {
    GemuDisplay *d = ud;
    const char *drv = device_at(d, arg);
    return drv && free_port_for(d->monitor, drv) >= 0;
}

/* Input > Port N: arg = port << 8 | device number + 1 (0: unplug) */
static const GemuInputPort *port_of(GemuDisplay *d, int arg) {
    return gemu_monitor_input_port_get(d->monitor, arg >> 8);
}

static void port_plug(void *ud, int arg) {
    GemuDisplay *d = ud;
    const GemuInputPort *p = port_of(d, arg);
    const char *drv = (arg & 0xFF) ? device_at(d, (arg & 0xFF) - 1) : NULL;
    if (!p || ((arg & 0xFF) && !drv)) return;
    if (drv && strcasecmp(p->driver, drv) == 0) return;   /* already in */
    char cmd[128];
    if (p->driver[0]) {         /* something else is in it: out first */
        snprintf(cmd, sizeof(cmd), "device_del %s", p->id[0] ? p->id : p->name);
        gemu_monitor_enqueue_command(d->monitor, cmd);
    }
    if (drv) {
        snprintf(cmd, sizeof(cmd), "device_add %s,bus=%s", drv, p->name);
        gemu_monitor_enqueue_command(d->monitor, cmd);
    }
}

static bool port_has(void *ud, int arg) {
    const GemuInputPort *p = port_of(ud, arg);
    const char *drv = device_at(ud, (arg & 0xFF) - 1);
    return p && drv && strcasecmp(p->driver, drv) == 0;
}

static bool port_not_empty(void *ud, int arg) {
    const GemuInputPort *p = port_of(ud, arg);
    return p && p->driver[0];
}

/* Where a device that doesn't fit port `self` goes: "Port 2 only". */
static void where_it_goes(GemuMonitor *mon, int self, const char *driver, char *out, size_t len) {
    int fits = -1, n_fits = 0;
    for (int i = 0; i < gemu_monitor_input_port_count(mon); i++)
        if (i != self && port_takes(gemu_monitor_input_port_get(mon, i), driver)) {
            fits = i;
            n_fits++;
        }
    if (n_fits == 1) {
        const GemuInputPort *p = gemu_monitor_input_port_get(mon, fits);
        snprintf(out, len, "%s only", p->label ? p->label : p->name);
    } else {
        snprintf(out, len, "other ports");
    }
}

static void add_port_menus(GemuDisplay *d, GemuMenu *input) {
    const char *devs[MAX_INPUT_DEVICES];
    int n_devs = machine_devices(d->monitor, devs);
    char title[96];

    GemuMenu *add = gemu_menu_add_submenu(input, "Add device");
    for (int k = 0; k < n_devs; k++) {
        device_title(devs[k], title, sizeof(title));
        GemuMenuItem *it = gemu_menu_add(add, GEMU_MENU_ACTION, title, add_device, d, k);
        it->enabled = can_add_device;
        if (free_port_for(d->monitor, devs[k]) < 0)
            snprintf(it->shortcut, sizeof(it->shortcut), "no free port");
    }
    gemu_menu_add_separator(input);

    int n = gemu_monitor_input_port_count(d->monitor);
    for (int i = 0; i < n && i < 128; i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(d->monitor, i);
        char label[96];
        snprintf(label, sizeof(label), "%s: %s", p->label ? p->label : p->name,
                 p->driver[0] ? p->driver : "(empty)");
        GemuMenu *sub = gemu_menu_add_submenu(input, label);
        for (int k = 0; k < n_devs && k < 254; k++) {
            device_title(devs[k], title, sizeof(title));
            GemuMenuItem *it = gemu_menu_add(sub, GEMU_MENU_RADIO, title,
                                             port_plug, d, i << 8 | (k + 1));
            it->checked = port_has;
            if (!port_takes(p, devs[k])) {
                it->enabled = never;
                where_it_goes(d->monitor, i, devs[k], it->shortcut, sizeof(it->shortcut));
            }
        }
        gemu_menu_add_separator(sub);
        GemuMenuItem *it = gemu_menu_add(sub, GEMU_MENU_ACTION, "Unplug", port_plug, d, i << 8);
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
    const char *base = archive;
    for (const char *c = archive; *c; c++)
        if (*c == '/' || *c == '\\') base = c + 1;
    char prompt[300];
    snprintf(prompt, sizeof(prompt), "%s holds %d files. Load which one?", base, n);
    p->resume = !gemu_monitor_is_paused(d->monitor);
    if (p->resume) gemu_monitor_enqueue_command(d->monitor, "stop");
    d->ui_choose_item(d, "Choose a ROM", prompt, names, n, sel < 0 ? 0 : sel, archive_picked, p);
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

static const char *base_name(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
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
    return gemu_display_head(ud) == head;
}

static void select_head(void *ud, int head) {
    gemu_display_select_head(ud, head);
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
    if (n_media > 0) {
        GemuMenu *drives = gemu_menu_add_submenu(bar, "Blocks");
        for (int i = 0; i < n_media; i++) {
            const GemuMediaDevice *dev = media(d, i);
            char label[160];
            snprintf(label, sizeof(label), "%s: %s", dev->name,
                     dev->file[0] ? base_name(dev->file) : "(empty)");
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
            if (sub->n == 0) {   /* fixed drive: listed, nothing to do */
                it = gemu_menu_add(sub, GEMU_MENU_ACTION, "(not removable)", NULL, d, i);
                it->enabled = never;
            }
        }
    }

    /* Input: one entry per input device (its key/controller bindings);
     * no tab at all when the machine has no remappable input. */
    int n_inputs = d->ui_input_pages ? d->ui_input_pages(d) : 0;
    int n_ports = gemu_monitor_input_port_count(d->monitor);
    if (n_inputs > 0 || n_ports > 0) {
        GemuMenu *input = gemu_menu_add_submenu(bar, "Input");
        if (n_ports > 0) {
            add_port_menus(d, input);
            if (n_inputs > 0) gemu_menu_add_separator(input);
        }
        for (int i = 0; i < n_inputs; i++) {
            char label[96];
            d->ui_input_page_label(d, i, label, sizeof(label));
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

    /* View: which monitor the window shows, on machines with several */
    if (d->n_heads > 1) {
        GemuMenu *view = gemu_menu_add_submenu(bar, "View");
        char label[96];
        for (int i = 0; i < d->n_heads; i++) {
            snprintf(label, sizeof(label), "%s%s", d->heads[i].name,
                     d->head_detached[i] ? " (own window)" : "");
            it = gemu_menu_add(view, GEMU_MENU_RADIO, label, select_head, d, i);
            it->checked = head_is;
            if (i < 9) snprintf(it->shortcut, sizeof(it->shortcut), "Ctrl+Alt+%d", i + 1);
        }
        if (d->do_detach_head) {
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
