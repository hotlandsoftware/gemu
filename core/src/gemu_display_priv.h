#pragma once
#include "gemu/gemu_display.h"
#include "gemu/gamepad.h"
#include <string.h>

#define GEMU_DISPLAY_MAX_ACTIONS 32
#define GEMU_DISPLAY_RAW_QUEUE   16

/* ── Input bindings, for the Input menu of windows without input_menu.c ────
 * (the native Win32 window and GTK; SDL's is input_menu.c, whose screens
 * these match): the machine's actions in their pages, each action's key in
 * gemu.ini's [ini_section] ("A = Z"), as the backends' build_bindings()
 * read it, and its game controller binding ("A.controller = Controller a",
 * SDL GameController names) as gemu_pad_bindings_build() reads it. */
typedef struct {
    const GemuActionDef *actions;
    int                  n_actions;
    const char          *ini_section;
    GemuInputPage       *pages;       /* malloc'd copy; NULL: one page */
    int                  n_pages;
} GemuInputSet;

struct GemuDisplay {
    /* Per-frame input state (written by do_poll, read by public API) */
    uint32_t held;          /* currently-held action bits                    */
    uint32_t held_prev;     /* held bits at start of last poll()             */
    uint32_t last_pressed;  /* bits that went up→down this frame             */

    /* Raw key FIFO (VP-601 / full-keyboard mode) */
    uint32_t raw_queue[GEMU_DISPLAY_RAW_QUEUE];
    int      raw_head, raw_tail;

    /* Pointer (light gun / mouse) */
    GemuPointerState pointer;

    GemuDisplayType type;   /* the backend (gemu_display_type()) */

    /* Lifecycle flags */
    bool quit;
    bool reset;
    bool paused_title;

    /* Monitors (gemu_display_set_heads); n_heads 0 = just the one */
    GemuDisplayHead heads[GEMU_DISPLAY_MAX_HEADS];
    char            head_names[GEMU_DISPLAY_MAX_HEADS][48];
    bool            head_detached[GEMU_DISPLAY_MAX_HEADS];  /* in a window of its own */
    int             n_heads, head;
    /* gemu_display_set_size(): the current picture size (0 = as created) */
    int             size_w, size_h, size_aspect_w, size_aspect_h;
    char title[128];

    /* Window menus (gemu_display_menu.c) */
    GemuMonitor *monitor;                   /* for Pause, Reset, Blocks... */
    void       (*hex_toggle_cb)(void *ud);  /* Debug > Hex Editor, if any */
    void        *hex_toggle_ud;
    struct { char label[48]; void (*activate)(void *ud); void *ud; }
                 debug_items[GEMU_DISPLAY_MAX_DEBUG_ITEMS];
    int          n_debug_items;
    struct { char label[48]; void (*activate)(void *ud); bool (*enabled)(void *ud); void *ud; }
                 netplay_items[GEMU_DISPLAY_MAX_NETPLAY_ITEMS];
    int          n_netplay_items;
    /* UI a backend can offer the menus (NULL = not available there) */
    int  (*ui_get_scale)(struct GemuDisplay *);
    void (*ui_set_scale)(struct GemuDisplay *, int scale);
    /* View > Zoom To Fit (gemu_display_zoom_*): off (zoom_fixed, the
     * default) the picture is drawn at `zoom` times its size, centred, and
     * the window follows the picture's size; on it stretches to fill the
     * window, keeping its shape.  `zoom` is also what Zoom In/Out step
     * from.  do_set_zoom: draw at that zoom from now on (0 = fit); NULL =
     * the backend can only fit. */
    bool zoom_fixed;
    int  zoom;
    void (*do_set_zoom)(struct GemuDisplay *, int zoom);
    void (*ui_choose_file)(struct GemuDisplay *, const char *title,
                           void (*done)(void *ud, const char *path), void *ud);
    /* pick one of items[n] (sel highlighted), the button that takes it
     * saying accept ("Load", "Add"...): done(ud, its index, or -1 when
     * cancelled), exactly once - now, or later from the window */
    void (*ui_choose_item)(struct GemuDisplay *, const char *title, const char *prompt,
                           const char *accept, char *const *items, int n, int sel,
                           void (*done)(void *ud, int index), void *ud);
    void (*ui_about)(struct GemuDisplay *);
    /* Input devices (binding pages): count, menu label, open one */
    int  (*ui_input_pages)(struct GemuDisplay *);
    void (*ui_input_page_label)(struct GemuDisplay *, int page, char *buf, size_t len);
    void (*ui_input_config)(struct GemuDisplay *, int page);
    GemuInputSet inputs;    /* their pages, for gemu_display_input_ui() */

    /* gemu_display_offer_archive(): the list to show once the window is
     * up, after offer_wait more polls (0: none) */
    int  offer_wait;
    char offer_media[48], offer_archive[1024], offer_current[512];

    /* VNC mirroring/input (gemu_display_vnc.c); NULL without -vnc */
    struct GemuDisplayVnc *vnc;
    bool headless;          /* no local output: -display none with -vnc */

    /* Frame skip and GEMU_STATS (gemu_display.c), for a backend whose
     * create sets shared_frames: its drawing can hold the machine back. */
    bool            shared_frames;
    bool            skipped;            /* the last frame wasn't drawn */
    uint64_t        last_frame_ns;
    unsigned        sleeps_seen;        /* gemu_sleeps() then */
    const uint8_t  *skip_px;            /* that frame: palette indices... */
    const uint32_t *skip_pal;
    unsigned        skip_mask;
    uint32_t       *skip_argb;          /* ...or a copy of it in ARGB */
    size_t          skip_argb_cap;
    int             skip_w, skip_h;     /* 0: nothing kept */
    bool            stats;              /* GEMU_STATS=1 */
    uint64_t        stats_start_ns, stats_draw_ns;
    int             stats_frames, stats_drawn;
    uint32_t        stats_underruns;

    /* Backend vtable */
    void     (*do_render)     (struct GemuDisplay *, const uint32_t *, int, int);
    /* palette-index frames (gemu_display_render_indexed); NULL = ARGB only */
    void     (*do_render_indexed)(struct GemuDisplay *, const uint8_t *px, const uint32_t *pal,
                                  unsigned mask, int w, int h);
    void     (*do_render_text)(struct GemuDisplay *, const char *, int, int);
    uint32_t (*do_poll)       (struct GemuDisplay *);  /* returns new held mask */
    bool     (*do_is_key_held)(struct GemuDisplay *, const char *);
    void     (*do_reset_input_bindings)(struct GemuDisplay *);
    /* gemu_display_set_input(): rebuild the bindings and Input pages; NULL = can't */
    void     (*do_set_input)  (struct GemuDisplay *, const GemuDisplayConfig *);
    void     (*do_set_title)   (struct GemuDisplay *, const char *);
    /* New framebuffer size/shape (switching monitors); NULL = takes any size */
    void     (*do_set_geometry)(struct GemuDisplay *, int w, int h, int aspect_w, int aspect_h);
    /* Detached monitor windows (NULL = backend can't): open one for a head,
     * draw a frame into it, bring it to the front.  When the user closes it
     * the backend calls gemu_display_head_closed(). */
    bool     (*do_detach_head) (struct GemuDisplay *, int head);
    void     (*do_present_head)(struct GemuDisplay *, int head, const uint32_t *argb, int w, int h);
    void     (*do_raise_head)  (struct GemuDisplay *, int head);
    void     (*do_close_head)  (struct GemuDisplay *, int head);  /* then head_closed */
    /* -monitor vc: show the monitor's console (true) or go back to the
     * picture; NULL = the backend has no console.  console_shown: the
     * window shows it instead of the picture. */
    void     (*do_show_console)(struct GemuDisplay *, bool show);
    bool       console_shown;
    bool       console_in_window;   /* false: a window of its own */
    void     (*do_destroy)    (struct GemuDisplay *);
    void      *backend;
};

/* ── Backend constructors (implemented in each gemu_display_*.c) ─────────── */
GemuDisplay *gemu_display_sdl_create (const GemuDisplayConfig *cfg);
/* gemu_display_available() for SDL's window and GTK's */
bool gemu_display_sdl_available(void);
bool gemu_display_gtk_available(void);
#ifdef __APPLE__
/* the same window with macOS's menu bar (gemu_menubar_mac.m) */
GemuDisplay *gemu_display_mac_create (const GemuDisplayConfig *cfg);
#endif
#ifdef _WIN32
GemuDisplay *gemu_display_win32_create(const GemuDisplayConfig *cfg);
#endif
#ifdef GEMU_GTK
GemuDisplay *gemu_display_gtk_create (const GemuDisplayConfig *cfg);
#endif
#ifdef GEMU_QT6
/* Qt 6's window (gemu_display_qt6.cpp; the "qt6" module with --enable-modules) */
GemuDisplay *gemu_display_qt6_create (const GemuDisplayConfig *cfg);
bool gemu_display_qt6_available(void);
#endif
#ifdef HAVE_CACA
GemuDisplay *gemu_display_caca_create(const GemuDisplayConfig *cfg);
#endif
#ifndef _WIN32
GemuDisplay *gemu_display_term_create(const GemuDisplayConfig *cfg);
#endif

/* ── VNC (gemu_display_vnc.c) ────────────────────────────────────────────── */
typedef struct GemuVncServer GemuVncServer;
GemuDisplay *gemu_display_headless_create(const GemuDisplayConfig *cfg);
void     gemu_display_vnc_attach(GemuDisplay *d, GemuVncServer *server,
                                 const GemuDisplayConfig *cfg);
void     gemu_display_vnc_detach(GemuDisplay *d);
/* gemu_display_set_input(): the VNC key bindings for new actions */
void     gemu_display_vnc_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg);
void     gemu_display_vnc_frame(GemuDisplay *d, const uint32_t *argb, int w, int h);
uint32_t gemu_display_vnc_poll(GemuDisplay *d);
bool     gemu_display_vnc_key_held(GemuDisplay *d, const char *name);

/* ── Menus (gemu_display_menu.c) ─────────────────────────────────────────── */
typedef struct GemuMenu GemuMenu;
/* The standard menu bar for this window; free with gemu_menu_free(). */
GemuMenu *gemu_display_build_menubar(GemuDisplay *d);
/* Ctrl+Alt+1..9 (n = 0..8), QEMU's consoles: the machine's monitors, then
 * the monitor console (-monitor vc).  true if n was one of them. */
bool      gemu_display_console_key(GemuDisplay *d, int n);
/* How many pictures come before the console in that count (at least 1). */
int       gemu_display_pictures(const GemuDisplay *d);

/* View's zoom (as QEMU's): Zoom To Fit on or off; Zoom In (+1) / Out (-1)
 * a whole step, resizing the window to the picture at it; Best Fit (0)
 * back to 1x.  gemu_display_zoom_key: Ctrl+Alt with '+' (or '='), '-' or
 * '0', true if it was one.  All do nothing where the backend can't resize
 * its window (ui_set_scale NULL). */
bool      gemu_display_can_zoom(const GemuDisplay *d);
void      gemu_display_zoom_to_fit(GemuDisplay *d, bool fit);
void      gemu_display_zoom(GemuDisplay *d, int step);
bool      gemu_display_zoom_key(GemuDisplay *d, int ch);
#define   GEMU_DISPLAY_MAX_ZOOM 8

/* A detached monitor's window was closed: the head is back in View. */
void      gemu_display_head_closed(GemuDisplay *d, int head);
/* Text for the About box (multi-line). */
const char *gemu_display_about_text(void);

/* ── INI helper (implemented in gemu_display.c) ──────────────────────────── */

/* Read a single key from a section of ~/.gemu/gemu.ini.
 * Returns true and writes the trimmed value into buf[bufsz] on success. */
bool gemu_ini_read(const char *section, const char *key,
                   char *buf, int bufsz);
/* Set one key of a section (added, with the section, if missing); the rest
 * of the file stays as it is.  False if it can't be written. */
bool gemu_ini_write(const char *section, const char *key, const char *value);


/* From the display config; empty (no pages) when the machine has nothing
 * to rebind.  gemu_input_set_free() frees the copy. */
void gemu_input_set_init(GemuInputSet *s, const GemuDisplayConfig *cfg);
void gemu_input_set_free(GemuInputSet *s);
/* For a window with its own Input dialog (GTK, Win32): (re)build d->inputs
 * from cfg and offer the Input menu when the machine has bindings to
 * change - config opens the backend's dialog on a page, reset puts the
 * default keys back.  gemu_display_destroy() frees d->inputs. */
void gemu_display_input_ui(struct GemuDisplay *d, const GemuDisplayConfig *cfg,
                           void (*config)(struct GemuDisplay *, int page),
                           void (*reset)(struct GemuDisplay *));
int  gemu_input_page_count(const GemuInputSet *s);
/* "nes-controller", repeated names numbered: "nes-controller (2)" */
void gemu_input_page_label(const GemuInputSet *s, int page, char *buf, size_t len);
/* The actions on a page: actions[*first .. *first + *count) */
void gemu_input_page_range(const GemuInputSet *s, int page, int *first, int *count);
/* An action's name as shown: "P2 A" is "A" on its own page */
const char *gemu_input_action_label(const char *name);
/* An action's key name and its controller binding ("Controller a"), as
 * every backend binds them: gemu.ini's [ini_section] value (even empty:
 * unbound), else the default; "" for none.  ini_section may be NULL. */
void gemu_action_key(const char *ini_section, const GemuActionDef *def,
                     char *buf, size_t len);
void gemu_action_controller(const char *ini_section, const GemuActionDef *def,
                            char *buf, size_t len);
/* The same for action i of the Input menu's set */
void gemu_input_key(const GemuInputSet *s, int i, char *buf, size_t len);
/* Bind action i to key `name` ("" for none); false if gemu.ini can't be written */
bool gemu_input_set_key(const GemuInputSet *s, int i, const char *name);
void gemu_input_controller(const GemuInputSet *s, int i, char *buf, size_t len);
/* Bind action i to a controller input ("" for none) */
bool gemu_input_set_controller(const GemuInputSet *s, int i, const char *name);
/* Every action back to its default key and controller binding */
void gemu_input_reset(const GemuInputSet *s);
/* The game controller binding an action has by default ("Controller A"), or NULL */
const char *gemu_input_default_controller(const GemuActionDef *def);

/* ── Game controller, for the windows without SDL's events ─────────────────
 * (the native Win32 window and GTK; gemu/gamepad.h): each action's
 * controller binding from gemu.ini, and the actions held on the pad. */
#define GEMU_PAD_MAX_BINDINGS 64
typedef struct {
    GemuGamepad *pad;                 /* opened by the first build */
    struct { GemuPadInput in; uint32_t bit; } bindings[GEMU_PAD_MAX_BINDINGS];
    int          n;
} GemuPadBindings;

void     gemu_pad_bindings_build(GemuPadBindings *pb, const GemuActionDef *actions,
                                 int n_actions, const char *ini_section);
/* Read the pad: the actions held on it */
uint32_t gemu_pad_bindings_poll(GemuPadBindings *pb);
void     gemu_pad_bindings_free(GemuPadBindings *pb);

#ifdef _WIN32
/* The native window's binding dialog for one page (input_dialog_win32.c):
 * modal over owner (an HWND), every change written to gemu.ini at once. */
bool gemu_input_dialog_win32(void *owner_hwnd, const GemuInputSet *s, int page);
/* list_dialog_win32.c: pick one of items[n] (sel highlighted), with the
 * accept button's label; its index, or -1 when cancelled.  Modal. */
int  gemu_list_dialog_win32(void *owner_hwnd, const char *title, const char *prompt,
                            const char *accept, char *const *items, int n, int sel);
#endif
#ifdef GEMU_GTK
/* GTK's (input_dialog_gtk.c), modal over parent (a GtkWindow) */
bool gemu_input_dialog_gtk(void *parent_window, const GemuInputSet *s, int page);
/* GDK keyval -> SDL key name (gemu_display_gtk.c): the names gemu.ini
 * keeps, "Z", "Return", "Left Shift", "Keypad 4", ... */
void gemu_gtk_key_name(unsigned keyval, char *buf, size_t len);
#endif

/* ── Raw-key FIFO helpers (inline, used by backends) ─────────────────────── */

static inline void gemu_display_push_raw(struct GemuDisplay *d, uint32_t cp) {
    int next = (d->raw_tail + 1) % GEMU_DISPLAY_RAW_QUEUE;
    if (next != d->raw_head) {         /* drop silently when full */
        d->raw_queue[d->raw_tail] = cp;
        d->raw_tail = next;
    }
}

/* gemu_display_menu.c, from gemu_display_poll(): a list offered with
 * gemu_display_offer_archive(), once it's time. */
void gemu_display_menu_poll(GemuDisplay *d);
