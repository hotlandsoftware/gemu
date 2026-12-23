#define _POSIX_C_SOURCE 200809L
#include "gemu_display_priv.h"
#include "gemu/util.h"
#include "gemu/vnc.h"
#include "gemu/sdl_dll.h"
#include "gemu/audio_out.h"
#include "gemu/dev/scheduler.h"
#include "gemu/monitor_vc.h"
#include "gemu/module.h"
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

bool gemu_ini_write(const char *section, const char *key, const char *value) {
    char path[512];
    gemu_config_path(path, sizeof(path), "gemu.ini");
    gemu_ensure_parent_dir(path);

    /* the file as lines (none yet: empty) */
    size_t len = 0;
    char *text = (char *)gemu_read_file(path, &len);
    if (!text && !(text = calloc(1, 1))) return false;

    /* where the key's line is, or where it goes: after the section's last
     * setting (blank lines and comments after it stay with what follows) */
    size_t replace_from = 0, replace_to = 0, insert_at = len;
    bool in_section = false, found_section = false, found_key = false;
    for (size_t pos = 0; pos < len && !found_key;) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        size_t next = end < len ? end + 1 : end;
        char line[512];
        size_t ll = end - pos < sizeof(line) - 1 ? end - pos : sizeof(line) - 1;
        memcpy(line, text + pos, ll);
        line[ll] = '\0';
        char *s = trim(line);
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) {
                *e = '\0';
                in_section = strcasecmp(s + 1, section) == 0;
                if (in_section) { found_section = true; insert_at = next; }
            }
        } else if (in_section && *s && *s != '#' && *s != ';') {
            insert_at = next;
            char *eq = strchr(s, '=');
            if (eq) {
                *eq = '\0';
                if (strcasecmp(trim(s), key) == 0) {
                    found_key = true;
                    replace_from = pos;
                    replace_to = next;
                }
            }
        }
        pos = next;
    }

    FILE *f = fopen(path, "wb");
    if (!f) { free(text); return false; }
    size_t at = found_key ? replace_from : insert_at;
    fwrite(text, 1, at, f);
    if (at > 0 && text[at - 1] != '\n') fputc('\n', f);
    if (!found_section) fprintf(f, "%s[%s]\n", at > 0 ? "\n" : "", section);
    fprintf(f, "%s = %s\n", key, value ? value : "");
    size_t rest = found_key ? replace_to : insert_at;
    fwrite(text + rest, 1, len - rest, f);
    bool ok = fclose(f) == 0;
    free(text);
    return ok;
}

/* ── Input bindings (gemu_display_priv.h) ────────────────────────────────── */

void gemu_input_set_init(GemuInputSet *s, const GemuDisplayConfig *cfg) {
    *s = (GemuInputSet){ 0 };
    if (!cfg->ini_section || cfg->no_rebind || !cfg->actions || cfg->n_actions <= 0)
        return;
    s->actions = cfg->actions;
    s->n_actions = cfg->n_actions;
    s->ini_section = cfg->ini_section;
    if (cfg->n_pages > 0 && cfg->pages) {
        s->pages = malloc((size_t)cfg->n_pages * sizeof(*s->pages));
        if (s->pages) {
            memcpy(s->pages, cfg->pages, (size_t)cfg->n_pages * sizeof(*s->pages));
            s->n_pages = cfg->n_pages;
        }
    }
}

static int input_pages(GemuDisplay *d) { return gemu_input_page_count(&d->inputs); }
static void input_page_label(GemuDisplay *d, int page, char *buf, size_t len) {
    gemu_input_page_label(&d->inputs, page, buf, len);
}

void gemu_display_input_ui(GemuDisplay *d, const GemuDisplayConfig *cfg,
                           void (*config)(GemuDisplay *, int page),
                           void (*reset)(GemuDisplay *)) {
    gemu_input_set_free(&d->inputs);
    gemu_input_set_init(&d->inputs, cfg);
    bool any = gemu_input_page_count(&d->inputs) > 0;
    d->ui_input_pages      = any ? input_pages : NULL;
    d->ui_input_page_label = any ? input_page_label : NULL;
    d->ui_input_config     = any ? config : NULL;
    d->do_reset_input_bindings = any ? reset : NULL;
}

void gemu_input_set_free(GemuInputSet *s) {
    free(s->pages);
    *s = (GemuInputSet){ 0 };
}

int gemu_input_page_count(const GemuInputSet *s) {
    if (!s->n_actions) return 0;
    return s->n_pages > 0 ? s->n_pages : 1;
}

static const char *input_page_name(const GemuInputSet *s, int page) {
    return s->n_pages > 0 && page < s->n_pages ? s->pages[page].name : s->ini_section;
}

void gemu_input_page_label(const GemuInputSet *s, int page, char *buf, size_t len) {
    const char *name = input_page_name(s, page);
    int nth = 1;
    for (int p = 0; p < page; p++)
        if (strcmp(input_page_name(s, p), name) == 0) nth++;
    if (nth > 1) snprintf(buf, len, "%s (%d)", name, nth);
    else         snprintf(buf, len, "%s", name);
}

/* As input_menu.c: actions past the pages' counts belong to the last page. */
void gemu_input_page_range(const GemuInputSet *s, int page, int *first, int *count) {
    if (s->n_pages <= 0) { *first = 0; *count = s->n_actions; return; }
    int start = 0;
    for (int p = 0; p < page && p < s->n_pages; p++) start += s->pages[p].n_actions;
    if (start > s->n_actions) start = s->n_actions;
    int n = page == s->n_pages - 1 ? s->n_actions - start : s->pages[page].n_actions;
    if (start + n > s->n_actions) n = s->n_actions - start;
    *first = start;
    *count = n > 0 ? n : 0;
}

const char *gemu_input_action_label(const char *name) {
    if (!name) return "";
    if (name[0] == 'P' && name[1] >= '2' && name[1] <= '9' && name[2] == ' ')
        return name + 3;
    return name;
}

void gemu_action_key(const char *ini_section, const GemuActionDef *def,
                     char *buf, size_t len) {
    char val[64];
    if (ini_section && gemu_ini_read(ini_section, def->name, val, sizeof(val)))
        snprintf(buf, len, "%s", val);
    else
        snprintf(buf, len, "%s", def->default_key ? def->default_key : "");
}

void gemu_input_key(const GemuInputSet *s, int i, char *buf, size_t len) {
    if (i < 0 || i >= s->n_actions) { snprintf(buf, len, "%s", ""); return; }
    gemu_action_key(s->ini_section, &s->actions[i], buf, len);
}

bool gemu_input_set_key(const GemuInputSet *s, int i, const char *name) {
    if (i < 0 || i >= s->n_actions) return false;
    return gemu_ini_write(s->ini_section, s->actions[i].name, name ? name : "");
}

void gemu_action_controller(const char *ini_section, const GemuActionDef *def,
                            char *buf, size_t len) {
    char key[96], val[64];
    snprintf(key, sizeof(key), "%s.controller", def->name);
    if (ini_section && gemu_ini_read(ini_section, key, val, sizeof(val))) {
        snprintf(buf, len, "%s", val);
        return;
    }
    const char *d = gemu_input_default_controller(def);
    snprintf(buf, len, "%s", d ? d : "");
}

void gemu_input_controller(const GemuInputSet *s, int i, char *buf, size_t len) {
    if (i < 0 || i >= s->n_actions) { snprintf(buf, len, "%s", ""); return; }
    gemu_action_controller(s->ini_section, &s->actions[i], buf, len);
}

bool gemu_input_set_controller(const GemuInputSet *s, int i, const char *name) {
    if (i < 0 || i >= s->n_actions) return false;
    char key[96];
    snprintf(key, sizeof(key), "%s.controller", s->actions[i].name);
    return gemu_ini_write(s->ini_section, key, name ? name : "");
}

/* ── Game controller bindings (the native window, GTK) ─────────────────── */

void gemu_pad_bindings_build(GemuPadBindings *pb, const GemuActionDef *actions,
                             int n_actions, const char *ini_section) {
    if (!pb->pad) pb->pad = gemu_gamepad_open();
    pb->n = 0;
    for (int i = 0; i < n_actions && pb->n < GEMU_PAD_MAX_BINDINGS; i++) {
        char name[64];
        gemu_action_controller(ini_section, &actions[i], name, sizeof(name));
        GemuPadInput in;
        if (gemu_gamepad_parse(name, &in)) {
            pb->bindings[pb->n].in  = in;
            pb->bindings[pb->n].bit = actions[i].bit;
            pb->n++;
        }
    }
}

uint32_t gemu_pad_bindings_poll(GemuPadBindings *pb) {
    if (!pb->pad || !pb->n) return 0;
    gemu_gamepad_update(pb->pad);
    uint32_t bits = 0;
    for (int i = 0; i < pb->n; i++)
        if (gemu_gamepad_held(pb->pad, pb->bindings[i].in)) bits |= pb->bindings[i].bit;
    return bits;
}

void gemu_pad_bindings_free(GemuPadBindings *pb) {
    gemu_gamepad_close(pb->pad);
    pb->pad = NULL;
    pb->n = 0;
}

void gemu_input_reset(const GemuInputSet *s) {
    for (int i = 0; i < s->n_actions; i++) {
        const GemuActionDef *def = &s->actions[i];
        char key[96];
        snprintf(key, sizeof(key), "%s.controller", def->name);
        const char *controller = gemu_input_default_controller(def);
        gemu_ini_write(s->ini_section, def->name, def->default_key ? def->default_key : "");
        gemu_ini_write(s->ini_section, key, controller ? controller : "");
    }
}

const char *gemu_input_default_controller(const GemuActionDef *def) {
    if (!def || !def->name) return NULL;
    if (strcasecmp(def->name, "A") == 0)      return "Controller A";
    if (strcasecmp(def->name, "B") == 0)      return "Controller B";
    if (strcasecmp(def->name, "Select") == 0) return "Controller Back";
    if (strcasecmp(def->name, "Start") == 0)  return "Controller Start";
    if (strcasecmp(def->name, "Up") == 0)     return "Controller dpup";
    if (strcasecmp(def->name, "Down") == 0)   return "Controller dpdown";
    if (strcasecmp(def->name, "Left") == 0)   return "Controller dpleft";
    if (strcasecmp(def->name, "Right") == 0)  return "Controller dpright";
    return NULL;
}

/* ── Window titles ───────────────────────────────────────────────────────── */

static bool show_menubar = true;

void gemu_display_set_show_menubar(bool show) { show_menubar = show; }
bool gemu_display_show_menubar(void) { return show_menubar; }

static bool frame_skip = true;

void gemu_display_set_frame_skip(bool on) { frame_skip = on; }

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

static void stats_init(GemuDisplay *d);

static GemuDisplay *create_backend(GemuDisplayType type,
                                   const GemuDisplayConfig *cfg) {
    switch (type) {
    case GEMU_DISPLAY_SDL: {
        GemuDisplay *(*create)(const GemuDisplayConfig *) =
            GEMU_SDL_FN("sdl", gemu_display_sdl_create);
        return create ? create(cfg) : NULL;
    }
#ifdef __APPLE__
    case GEMU_DISPLAY_MAC:
        return gemu_display_mac_create(cfg);
#endif
#ifdef _WIN32
    case GEMU_DISPLAY_WIN32:
        return gemu_display_win32_create(cfg);
#endif
#ifdef GEMU_GTK
    case GEMU_DISPLAY_GTK: {
        GemuDisplay *(*create)(const GemuDisplayConfig *) =
            GEMU_MODULE_FN("gtk", gemu_display_gtk_create);
        return create ? create(cfg) : NULL;
    }
#endif
#ifdef GEMU_QT6
    case GEMU_DISPLAY_QT6: {
        GemuDisplay *(*create)(const GemuDisplayConfig *) =
            GEMU_MODULE_FN("qt6", gemu_display_qt6_create);
        return create ? create(cfg) : NULL;
    }
#endif
    case GEMU_DISPLAY_CURSES: {
#ifndef _WIN32
        /* Default: built-in ANSI truecolor half-block renderer (pixterm
         * style).  GEMU_CURSES=caca selects the legacy libcaca dither, and
         * text-terminal machines keep their plain selectable-text path
         * (libcaca's: the "curses" module with --enable-modules). */
        const char *env = getenv("GEMU_CURSES");
        bool want_caca = env && strcmp(env, "caca") == 0;
        if (!cfg->terminal_text && !want_caca)
            return gemu_display_term_create(cfg);
#endif
#ifdef HAVE_CACA
        GemuDisplay *(*caca)(const GemuDisplayConfig *) =
            GEMU_MODULE_FN("curses", gemu_display_caca_create);
        if (caca) return caca(cfg);
#endif
#ifndef _WIN32
        if (!cfg->terminal_text)   /* GEMU_CURSES=caca without libcaca */
            return gemu_display_term_create(cfg);
#endif
        return NULL;
    }
    default:
        return NULL;
    }
}

/* The backend for `type`, plus VNC when -vnc was given (QEMU-style: VNC
 * works with every machine and display, and -display none -vnc gives a
 * VNC-only display).  NULL for -display none without VNC. */
bool gemu_display_available(GemuDisplayType type) {
    switch (type) {
    case GEMU_DISPLAY_SDL:
#ifdef __APPLE__
    case GEMU_DISPLAY_MAC:       /* SDL's window, with the macOS menu bar */
#endif
    {
        bool (*available)(void) = GEMU_SDL_FN("sdl", gemu_display_sdl_available);
        return available && available();
    }
    case GEMU_DISPLAY_GTK:
#ifdef GEMU_GTK
    {
        bool (*available)(void) = GEMU_MODULE_FN("gtk", gemu_display_gtk_available);
        return available && available();
    }
#else
        return false;
#endif
    case GEMU_DISPLAY_QT6:
#ifdef GEMU_QT6
    {
        bool (*available)(void) = GEMU_MODULE_FN("qt6", gemu_display_qt6_available);
        return available && available();
    }
#else
        return false;
#endif
    default:
        return true;
    }
}

GemuDisplay *gemu_display_create(GemuDisplayType type,
                                 const GemuDisplayConfig *cfg) {
#ifdef _WIN32
    if (type == GEMU_DISPLAY_SDL && gemu_sdl_dll_missing(true))
        type = GEMU_DISPLAY_WIN32;                                 /* SDL2.dll is missing */
#endif
    GemuDisplay *d = type == GEMU_DISPLAY_NONE ? NULL : create_backend(type, cfg);
    if (d) {
        d->type = type;
        stats_init(d);
        /* View > Zoom To Fit starts off, at -scale (or 1x), or at the
         * window size the machine asks for when that's a whole multiple of
         * its picture; a size in between (the KIM-1's panel) starts fitted. */
        d->zoom = cfg->scale > 0 ? cfg->scale : 1;
        bool fixed = true;
        if (cfg->scale <= 0 && cfg->window_width > 0 && cfg->fb_width > 0) {
            fixed = cfg->window_width % cfg->fb_width == 0;
            if (fixed) d->zoom = cfg->window_width / cfg->fb_width;
        }
        if (fixed && d->do_set_zoom && gemu_display_can_zoom(d)) {
            d->zoom_fixed = true;
            d->do_set_zoom(d, d->zoom);
        }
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

GemuDisplayType gemu_display_type(const GemuDisplay *d) {
    return d && !d->headless ? d->type : GEMU_DISPLAY_NONE;
}

static void stats_init(GemuDisplay *d) {
    const char *e = getenv("GEMU_STATS");
    d->stats = d->shared_frames && e && atoi(e) > 0;
}

bool gemu_display_wanted(GemuDisplayType type) {
    return type != GEMU_DISPLAY_NONE || gemu_vnc_configured();
}

void gemu_display_destroy(GemuDisplay *d) {
    if (!d) return;
    gemu_display_vnc_detach(d);
    d->do_destroy(d);
    gemu_input_set_free(&d->inputs);
    free(d->skip_argb);
    free(d);
}

/* ── Frame skip and speed readout (gemu_display_set_frame_skip) ──────────── */

#define SKIP_LATE_NS     18000000u     /* a frame later than this: skip drawing the next */
#define SKIP_FLUSH_NS    40000000u     /* one not drawn is drawn by then anyway */
#define STATS_PERIOD_NS  2000000000u

/* Draw this frame?  Not when the last one came late and the machine
 * hasn't waited since (it's behind), unless the last wasn't drawn either. */
static bool draw_this_frame(GemuDisplay *d, uint64_t now) {
    uint64_t since = d->last_frame_ns ? now - d->last_frame_ns : 0;
    d->last_frame_ns = now;
    unsigned sleeps = gemu_sleeps();
    bool waited = sleeps != d->sleeps_seen;
    d->sleeps_seen = sleeps;
    d->skip_px = NULL;
    d->skip_w = 0;
    if (!frame_skip || d->skipped || waited || since < SKIP_LATE_NS || since > SKIP_FLUSH_NS) {
        d->skipped = false;
        return true;
    }
    d->skipped = true;
    return false;
}

static void stats_frame(GemuDisplay *d, uint64_t t0, uint64_t t1, bool drawn) {
    if (!d->stats_start_ns) {
        d->stats_start_ns = t0;
        d->stats_underruns = gemu_audio_underruns_all();
    }
    d->stats_frames++;
    d->stats_drawn += drawn;
    d->stats_draw_ns += t1 - t0;
    uint64_t wall = t1 - d->stats_start_ns;
    if (wall < STATS_PERIOD_NS) return;
    uint32_t dry = gemu_audio_underruns_all();
    double secs = (double)wall / 1e9;
    fprintf(stderr, "gemu: %.1f fps (%.1f drawn), %.1f ms/frame, drawing %.2f ms a drawn frame, "
                    "sound ran dry %u times\n",
            d->stats_frames / secs, d->stats_drawn / secs, secs * 1000.0 / d->stats_frames,
            d->stats_drawn ? (double)d->stats_draw_ns / 1e6 / d->stats_drawn : 0.0,
            (unsigned)(dry - d->stats_underruns));
    d->stats_start_ns = t1;
    d->stats_frames = d->stats_drawn = 0;
    d->stats_draw_ns = 0;
    d->stats_underruns = dry;
}

/* A frame not drawn, and none since: draw it now (from gemu_display_poll). */
static void draw_skipped(GemuDisplay *d) {
    if (!d->skipped || gemu_host_ns() - d->last_frame_ns <= SKIP_FLUSH_NS) return;
    d->skipped = false;
    uint64_t t0 = d->stats ? gemu_host_ns() : 0;
    if (d->skip_px)
        d->do_render_indexed(d, d->skip_px, d->skip_pal, d->skip_mask, d->skip_w, d->skip_h);
    else if (d->skip_w)
        d->do_render(d, d->skip_argb, d->skip_w, d->skip_h);
    if (d->stats) d->stats_draw_ns += gemu_host_ns() - t0;
    d->skip_px = NULL;
    d->skip_w = 0;
}

void gemu_display_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    if (!d || !argb) return;
    if (!d->shared_frames) {
        d->do_render(d, argb, w, h);
    } else {
        uint64_t t0 = gemu_host_ns();
        bool draw = draw_this_frame(d, t0);
        if (draw) {
            d->do_render(d, argb, w, h);
        } else if (w > 0 && h > 0) {
            /* the machine may change its frame before the poll that draws it */
            size_t n = (size_t)w * (size_t)h;
            if (n > d->skip_argb_cap) {
                uint32_t *p = realloc(d->skip_argb, n * sizeof(*p));
                if (p) { d->skip_argb = p; d->skip_argb_cap = n; }
            }
            if (n <= d->skip_argb_cap) {
                memcpy(d->skip_argb, argb, n * sizeof(*argb));
                d->skip_w = w;
                d->skip_h = h;
            }
        }
        if (d->stats) stats_frame(d, t0, gemu_host_ns(), draw);
    }
    gemu_display_vnc_frame(d, argb, w, h);
}

/* Not with VNC: it takes ARGB frames. */
bool gemu_display_can_render_indexed(const GemuDisplay *d) {
    return d && d->do_render_indexed && !d->vnc;
}

void gemu_display_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                 unsigned mask, int w, int h) {
    if (!gemu_display_can_render_indexed(d) || !px || !pal) return;
    if (!d->shared_frames) {
        d->do_render_indexed(d, px, pal, mask, w, h);
        return;
    }
    uint64_t t0 = gemu_host_ns();
    bool draw = draw_this_frame(d, t0);
    if (draw) {
        d->do_render_indexed(d, px, pal, mask, w, h);
    } else {
        d->skip_px = px;            /* they stay as they are until the next frame */
        d->skip_pal = pal;
        d->skip_mask = mask;
        d->skip_w = w;
        d->skip_h = h;
    }
    if (d->stats) stats_frame(d, t0, gemu_host_ns(), draw);
}

void gemu_display_set_size(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h) {
    if (!d || w <= 0 || h <= 0) return;
    if (w == d->size_w && h == d->size_h &&
        aspect_w == d->size_aspect_w && aspect_h == d->size_aspect_h)
        return;
    /* The window keeps a whole-number scale (Zoom To Fit off: the zoom). */
    int scale = d->zoom_fixed ? d->zoom : d->ui_get_scale ? d->ui_get_scale(d) : 0;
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

int gemu_display_pictures(const GemuDisplay *d) {
    return d && d->n_heads > 1 ? d->n_heads : 1;
}

bool gemu_display_console_key(GemuDisplay *d, int n) {
    if (!d) return false;
    bool vc = d->do_show_console && gemu_monitor_vc_active();
    int pictures = gemu_display_pictures(d);
    if (d->n_heads <= 1 && !vc) return false;    /* one picture, nothing to switch */
    if (vc && n == pictures) {
        d->do_show_console(d, true);
        return true;
    }
    if (n >= pictures) return false;
    if (d->console_shown) d->do_show_console(d, false);
    if (d->n_heads > 1) gemu_display_select_head(d, n);
    return true;
}

/* ── View > Zoom ─────────────────────────────────────────────────────────── */

bool gemu_display_can_zoom(const GemuDisplay *d) {
    return d && d->ui_set_scale && !d->headless;
}

void gemu_display_zoom_to_fit(GemuDisplay *d, bool fit) {
    if (!gemu_display_can_zoom(d) || !d->do_set_zoom) return;
    d->zoom_fixed = !fit;
    d->do_set_zoom(d, fit ? 0 : d->zoom);
    if (!fit) d->ui_set_scale(d, d->zoom);     /* the window shrinks to the picture */
}

void gemu_display_zoom(GemuDisplay *d, int step) {
    if (!gemu_display_can_zoom(d)) return;
    int z = step == 0 ? 1 : d->zoom + step;
    if (z < 1) z = 1;
    if (z > GEMU_DISPLAY_MAX_ZOOM) z = GEMU_DISPLAY_MAX_ZOOM;
    d->zoom = z;
    if (d->zoom_fixed && d->do_set_zoom) d->do_set_zoom(d, z);
    d->ui_set_scale(d, z);
}

bool gemu_display_zoom_key(GemuDisplay *d, int ch) {
    if (!gemu_display_can_zoom(d)) return false;
    switch (ch) {
    case '+': case '=': gemu_display_zoom(d, +1); return true;
    case '-':           gemu_display_zoom(d, -1); return true;
    case '0':           gemu_display_zoom(d, 0);  return true;
    default:            return false;
    }
}

/* Switch the window to another monitor, keeping its whole-number scale.
 * A monitor already in a window of its own is brought to the front. */
void gemu_display_select_head(GemuDisplay *d, int head) {
    if (!d || head < 0 || head >= d->n_heads || head == d->head) return;
    if (d->head_detached[head]) {
        if (d->do_raise_head) d->do_raise_head(d, head);
        return;
    }
    int scale = d->zoom_fixed ? d->zoom : d->ui_get_scale ? d->ui_get_scale(d) : 0;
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
    if (d->skipped) draw_skipped(d);
    d->held        = d->do_poll(d) | gemu_display_vnc_poll(d);
    d->last_pressed = d->held & ~d->held_prev;
    if (d->offer_wait > 0) gemu_display_menu_poll(d);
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

void gemu_display_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg) {
    if (!d || !cfg) return;
    if (d->do_set_input) d->do_set_input(d, cfg);
    if (d->vnc) gemu_display_vnc_set_input(d, cfg);
    d->held = d->held_prev = d->last_pressed = 0;   /* old actions' bits */
}
