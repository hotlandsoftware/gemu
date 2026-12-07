#define _POSIX_C_SOURCE 200809L
#include "gemu_display_priv.h"
#include "gemu/util.h"
#include "gemu/vnc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

/* ── INI reader ──────────────────────────────────────────────────────────── */

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' ||
                     e[-1] == '\r' || e[-1] == '\n'))
        *--e = '\0';
    return s;
}

bool gemu_ini_read(const char *section, const char *key,
                   char *buf, int bufsz) {
    char path[512];
    gemu_config_path(path, sizeof(path), "gemu.ini");
    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[256];
    bool in_section = false, found = false;
    while (fgets(line, (int)sizeof(line), f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') continue;

        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) { *e = '\0'; in_section = (strcasecmp(s + 1, section) == 0); }
            continue;
        }
        if (!in_section) continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(s);
        char *v = trim(eq + 1);
        if (strcasecmp(k, key) == 0) {
            snprintf(buf, (size_t)bufsz, "%s", v);
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

/* ── Window titles ───────────────────────────────────────────────────────── */

static bool show_menubar = true;

void gemu_display_set_show_menubar(bool show) { show_menubar = show; }
bool gemu_display_show_menubar(void) { return show_menubar; }

static char vm_name[128];

void gemu_set_vm_name(const char *name) {
    snprintf(vm_name, sizeof(vm_name), "%s", name ? name : "");
}

const char *gemu_vm_name(void) {
    return vm_name[0] ? vm_name : NULL;
}

void gemu_window_title(char *buf, size_t len, const char *role, bool paused) {
    snprintf(buf, len, "GEMU%s%s%s%s%s%s",
             vm_name[0] ? " (" : "", vm_name, vm_name[0] ? ")" : "",
             role ? " - " : "", role ? role : "",
             paused ? " [Paused]" : "");
}

/* ── Public API ──────────────────────────────────────────────────────────── */

static GemuDisplay *create_backend(GemuDisplayType type,
                                   const GemuDisplayConfig *cfg) {
    switch (type) {
    case GEMU_DISPLAY_SDL:
        return gemu_display_sdl_create(cfg);
#ifdef GEMU_GTK
    case GEMU_DISPLAY_GTK:
        return gemu_display_gtk_create(cfg);
#endif
    case GEMU_DISPLAY_CURSES: {
#ifndef _WIN32
        /* Default: built-in ANSI truecolor half-block renderer (pixterm
         * style).  GEMU_CURSES=caca selects the legacy libcaca dither, and
         * text-terminal machines keep their plain selectable-text path. */
        const char *env = getenv("GEMU_CURSES");
        bool want_caca = env && strcmp(env, "caca") == 0;
        if (!cfg->terminal_text && !want_caca)
            return gemu_display_term_create(cfg);
#endif
#ifdef HAVE_CACA
        return gemu_display_caca_create(cfg);
#else
        return NULL;
#endif
    }
    default:
        return NULL;
    }
}

/* The backend for `type`, plus VNC when -vnc was given (QEMU-style: VNC
 * works with every machine and display, and -display none -vnc gives a
 * VNC-only display).  NULL for -display none without VNC. */
GemuDisplay *gemu_display_create(GemuDisplayType type,
                                 const GemuDisplayConfig *cfg) {
    GemuDisplay *d = type == GEMU_DISPLAY_NONE ? NULL : create_backend(type, cfg);
    if (d) {
        /* What the window menus act on (gemu_display_menu.c). */
        d->monitor = cfg->monitor ? cfg->monitor : cfg->gtk ? cfg->gtk->monitor : NULL;
        if (cfg->gtk) {
            d->hex_toggle_cb = cfg->gtk->hex_toggle_cb;
            d->hex_toggle_ud = cfg->gtk->hex_toggle_ud;
        }
    }
    GemuVncServer *vnc = gemu_vnc_get();
    if (!vnc || (cfg->terminal_text && d)) return d;   /* text-only output can't be mirrored */
    if (!d) d = gemu_display_headless_create(cfg);
    if (d) gemu_display_vnc_attach(d, vnc, cfg);
    return d;
}

bool gemu_display_wanted(GemuDisplayType type) {
    return type != GEMU_DISPLAY_NONE || gemu_vnc_configured();
}

void gemu_display_destroy(GemuDisplay *d) {
    if (!d) return;
    gemu_display_vnc_detach(d);
    d->do_destroy(d);
    free(d);
}

void gemu_display_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    if (!d || !argb) return;
    d->do_render(d, argb, w, h);
    gemu_display_vnc_frame(d, argb, w, h);
}

/* Not with VNC: it takes ARGB frames. */
bool gemu_display_can_render_indexed(const GemuDisplay *d) {
    return d && d->do_render_indexed && !d->vnc;
}

void gemu_display_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                 unsigned mask, int w, int h) {
    if (gemu_display_can_render_indexed(d) && px && pal) d->do_render_indexed(d, px, pal, mask, w, h);
}

void gemu_display_set_size(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h) {
    if (!d || w <= 0 || h <= 0) return;
    if (w == d->size_w && h == d->size_h &&
        aspect_w == d->size_aspect_w && aspect_h == d->size_aspect_h)
        return;
    int scale = d->ui_get_scale ? d->ui_get_scale(d) : 0;
    d->size_w = w;
    d->size_h = h;
    d->size_aspect_w = aspect_w;
    d->size_aspect_h = aspect_h;
    if (d->head >= 0 && d->head < d->n_heads) {
        d->heads[d->head].width = w;
        d->heads[d->head].height = h;
        d->heads[d->head].aspect_w = aspect_w;
        d->heads[d->head].aspect_h = aspect_h;
    }
    if (d->do_set_geometry)
        d->do_set_geometry(d, w, h, aspect_w, aspect_h);
    if (scale > 0 && d->ui_set_scale)
        d->ui_set_scale(d, scale);
}

void gemu_display_render_text(GemuDisplay *d, const char *text, int rows, int cols) {
    if (d && text && d->do_render_text) d->do_render_text(d, text, rows, cols);
}

void gemu_display_set_paused(GemuDisplay *d, bool paused) {
    if (!d || !d->do_set_title || d->paused_title == paused) return;
    char title[200];
    gemu_window_title(title, sizeof(title), NULL, paused);
    d->do_set_title(d, title);
    d->paused_title = paused;
}

void gemu_display_add_debug_item(GemuDisplay *d, const char *label,
                                 void (*activate)(void *ud), void *ud) {
    if (!d || !activate || d->n_debug_items >= GEMU_DISPLAY_MAX_DEBUG_ITEMS) return;
    int i = d->n_debug_items++;
    snprintf(d->debug_items[i].label, sizeof(d->debug_items[i].label), "%s", label);
    d->debug_items[i].activate = activate;
    d->debug_items[i].ud = ud;
}

void gemu_display_add_netplay_item(GemuDisplay *d, const char *label,
                                   void (*activate)(void *ud),
                                   bool (*enabled)(void *ud), void *ud) {
    if (!d || !activate || d->n_netplay_items >= GEMU_DISPLAY_MAX_NETPLAY_ITEMS) return;
    int i = d->n_netplay_items++;
    snprintf(d->netplay_items[i].label, sizeof(d->netplay_items[i].label), "%s", label);
    d->netplay_items[i].activate = activate;
    d->netplay_items[i].enabled = enabled;
    d->netplay_items[i].ud = ud;
}

/* ── Monitors ────────────────────────────────────────────────────────────── */

void gemu_display_set_heads(GemuDisplay *d, const GemuDisplayHead *heads, int n) {
    if (!d) return;
    if (n > GEMU_DISPLAY_MAX_HEADS) n = GEMU_DISPLAY_MAX_HEADS;
    for (int i = 0; i < n; i++) {
        d->heads[i] = heads[i];
        snprintf(d->head_names[i], sizeof(d->head_names[i]), "%s",
                 heads[i].name ? heads[i].name : "Monitor");
        d->heads[i].name = d->head_names[i];
    }
    d->n_heads = n;
    d->head = 0;
}

int gemu_display_head(const GemuDisplay *d) {
    return d ? d->head : 0;
}

bool gemu_display_head_detached(const GemuDisplay *d, int head) {
    return d && head >= 0 && head < d->n_heads && d->head_detached[head];
}

bool gemu_display_head_shown(const GemuDisplay *d, int head) {
    return d && (head == d->head || gemu_display_head_detached(d, head));
}

void gemu_display_render_head(GemuDisplay *d, int head, const uint32_t *argb, int w, int h) {
    if (!d || !argb) return;
    if (head == d->head)
        gemu_display_render(d, argb, w, h);
    else if (gemu_display_head_detached(d, head) && d->do_present_head)
        d->do_present_head(d, head, argb, w, h);
}

/* Give a monitor its own window; the main window moves on to another
 * monitor (there must be one left to show). */
bool gemu_display_detach_head(GemuDisplay *d, int head) {
    if (!d || !d->do_detach_head || head < 0 || head >= d->n_heads || d->head_detached[head])
        return false;
    int other = -1;
    for (int i = 0; i < d->n_heads && other < 0; i++)
        if (i != head && !d->head_detached[i]) other = i;
    if (other < 0 || !d->do_detach_head(d, head)) return false;
    d->head_detached[head] = true;
    if (head == d->head) gemu_display_select_head(d, other);
    return true;
}

void gemu_display_head_closed(GemuDisplay *d, int head) {
    if (d && head >= 0 && head < d->n_heads) d->head_detached[head] = false;
}

/* Switch the window to another monitor, keeping its whole-number scale.
 * A monitor already in a window of its own is brought to the front. */
void gemu_display_select_head(GemuDisplay *d, int head) {
    if (!d || head < 0 || head >= d->n_heads || head == d->head) return;
    if (d->head_detached[head]) {
        if (d->do_raise_head) d->do_raise_head(d, head);
        return;
    }
    int scale = d->ui_get_scale ? d->ui_get_scale(d) : 0;
    const GemuDisplayHead *h = &d->heads[head];
    d->head = head;
    if (d->do_set_geometry)
        d->do_set_geometry(d, h->width, h->height, h->aspect_w, h->aspect_h);
    if (scale > 0 && d->ui_set_scale)
        d->ui_set_scale(d, scale);
}

uint32_t gemu_display_poll(GemuDisplay *d) {
    if (!d) return 0;
    d->held_prev   = d->held;
    d->pointer.rel_x = 0;
    d->pointer.rel_y = 0;
    d->pointer.pressed = false;
    d->pointer.right_pressed = false;
    d->held        = d->do_poll(d) | gemu_display_vnc_poll(d);
    d->last_pressed = d->held & ~d->held_prev;
    return d->held;
}

uint32_t gemu_display_last_pressed(const GemuDisplay *d) {
    return d ? d->last_pressed : 0;
}

GemuPointerState gemu_display_get_pointer(const GemuDisplay *d) {
    if (!d) return (GemuPointerState){ .x = -1, .y = -1 };
    return d->pointer;
}

bool gemu_display_should_quit(const GemuDisplay *d)     { return d && d->quit;  }
bool gemu_display_reset_requested(const GemuDisplay *d) { return d && d->reset; }

void gemu_display_clear_flags(GemuDisplay *d) {
    if (d) { d->quit = false; d->reset = false; }
}

uint32_t gemu_display_pop_raw_key(GemuDisplay *d) {
    if (!d || d->raw_head == d->raw_tail) return 0;
    uint32_t cp = d->raw_queue[d->raw_head];
    d->raw_head = (d->raw_head + 1) % GEMU_DISPLAY_RAW_QUEUE;
    return cp;
}

bool gemu_display_is_key_held(GemuDisplay *d, const char *name) {
    if (!d) return false;
    return (d->do_is_key_held && d->do_is_key_held(d, name)) ||
           gemu_display_vnc_key_held(d, name);
}


void gemu_display_reset_input_bindings(GemuDisplay *d) {
    if (d && d->do_reset_input_bindings) d->do_reset_input_bindings(d);
}

void gemu_display_reset_input_bindings_ud(void *d) {
    gemu_display_reset_input_bindings((GemuDisplay *)d);
}
