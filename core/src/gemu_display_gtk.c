#ifdef GEMU_GTK
#include "gemu_display_priv.h"
#include "gemu/video.h"
#include "gemu/gtk_menu.h"
#include "gemu/sdl_dll.h"
#include "gtk_pointer_lock.h"
#include <gtk/gtk.h>
#include <gdk/gdk.h>
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define GTK_MAX_BINDINGS GEMU_DISPLAY_MAX_ACTIONS

/* SDL key name strings ↔ GDK keyvals, for names that differ between the
 * two (SDL2's names first: gemu_gtk_key_name() gives the first one there
 * is; the others are older spellings still read).  Single characters
 * ("Z", ",") go by their character, and everything else - "Return",
 * "Escape", "Tab", "Delete", arrow keys, F-keys, ... - by
 * gdk_keyval_from_name() / gdk_keyval_name(). */
static const struct { const char *sdl; guint gdk; } sdl_gdk_map[] = {
    { "Space",        GDK_KEY_space      },
    { "Left Shift",   GDK_KEY_Shift_L    },
    { "Right Shift",  GDK_KEY_Shift_R    },
    { "Left Ctrl",    GDK_KEY_Control_L  },
    { "Right Ctrl",   GDK_KEY_Control_R  },
    { "Left Alt",     GDK_KEY_Alt_L      },
    { "Right Alt",    GDK_KEY_Alt_R      },
    { "Right Alt",    GDK_KEY_ISO_Level3_Shift },   /* AltGr */
    { "Left GUI",     GDK_KEY_Super_L    },
    { "Right GUI",    GDK_KEY_Super_R    },
    { "CapsLock",     GDK_KEY_Caps_Lock  },
    { "Backspace",    GDK_KEY_BackSpace  },
    { "PageUp",       GDK_KEY_Page_Up    },
    { "PageDown",     GDK_KEY_Page_Down  },
    { "Numlock",      GDK_KEY_Num_Lock   },
    { "ScrollLock",   GDK_KEY_Scroll_Lock},
    { "PrintScreen",  GDK_KEY_Print      },
    { "Application",  GDK_KEY_Menu       },
    { "Keypad 0",     GDK_KEY_KP_0       },
    { "Keypad 1",     GDK_KEY_KP_1       },
    { "Keypad 2",     GDK_KEY_KP_2       },
    { "Keypad 3",     GDK_KEY_KP_3       },
    { "Keypad 4",     GDK_KEY_KP_4       },
    { "Keypad 5",     GDK_KEY_KP_5       },
    { "Keypad 6",     GDK_KEY_KP_6       },
    { "Keypad 7",     GDK_KEY_KP_7       },
    { "Keypad 8",     GDK_KEY_KP_8       },
    { "Keypad 9",     GDK_KEY_KP_9       },
    { "Keypad .",     GDK_KEY_KP_Decimal },
    { "Keypad /",     GDK_KEY_KP_Divide  },
    { "Keypad *",     GDK_KEY_KP_Multiply},
    { "Keypad -",     GDK_KEY_KP_Subtract},
    { "Keypad +",     GDK_KEY_KP_Add     },
    { "Keypad Enter", GDK_KEY_KP_Enter   },
    { "Caps Lock",    GDK_KEY_Caps_Lock  },
    { "Page Up",      GDK_KEY_Page_Up    },
    { "Page Down",    GDK_KEY_Page_Down  },
    { "Num Lock",     GDK_KEY_Num_Lock   },
    { "Scroll Lock",  GDK_KEY_Scroll_Lock},
    { "Print Screen", GDK_KEY_Print      },
};

static guint sdl_name_to_gdk(const char *name) {
    if (!name || !*name) return GDK_KEY_VoidSymbol;
    for (size_t i = 0; i < sizeof(sdl_gdk_map)/sizeof(sdl_gdk_map[0]); i++)
        if (strcasecmp(name, sdl_gdk_map[i].sdl) == 0)
            return sdl_gdk_map[i].gdk;
    if (!name[1] && (unsigned char)name[0] > 0x20 && (unsigned char)name[0] < 0x7f)
        return gdk_unicode_to_keyval((guint32)g_ascii_tolower(name[0]));
    return gdk_keyval_from_name(name);
}

void gemu_gtk_key_name(unsigned keyval, char *buf, size_t len) {
    for (size_t i = 0; i < sizeof(sdl_gdk_map)/sizeof(sdl_gdk_map[0]); i++)
        if (sdl_gdk_map[i].gdk == keyval) { snprintf(buf, len, "%s", sdl_gdk_map[i].sdl); return; }
    if (keyval == GDK_KEY_ISO_Left_Tab) keyval = GDK_KEY_Tab;          /* Shift+Tab */
    if (keyval < GDK_KEY_KP_Space || keyval > GDK_KEY_KP_9) {         /* not the keypad's */
        guint32 c = gdk_keyval_to_unicode(keyval);
        if (c > 0x20 && c < 0x7f) { snprintf(buf, len, "%c", g_ascii_toupper((char)c)); return; }
    }
    const char *name = gdk_keyval_name(gdk_keyval_to_lower(keyval));
    snprintf(buf, len, "%s", name ? name : "");
}

typedef struct GtkBackendS {
    GemuVideoGtk *video;
    GemuDisplay  *parent; /* back-pointer so signal handlers can update state */
    GtkWidget    *menubar;
    gint64        menubar_refreshed;

    /* Monitors detached into windows of their own (View > Detach) */
    struct GtkHeadWin {
        struct GtkBackendS *b;
        int        head;
        GtkWidget *window, *area;
        uint32_t  *fb;
        int        w, h, aspect_w, aspect_h;
    } heads[GEMU_DISPLAY_MAX_HEADS];

    struct { guint keyval; uint32_t bit; } bindings[GTK_MAX_BINDINGS];
    int n_bindings;
    int fb_width;
    int fb_height;

    const GemuActionDef *action_defs;
    int                  n_actions;
    const char          *ini_section;
    GemuPadBindings      pad;        /* the game controller's bindings */
    bool                 mouse_seen;       /* mouse_x/y hold a position */
    double               mouse_x, mouse_y; /* where rel_x/rel_y were last counted from */

    /* VM-style mouse capture (cfg capture_pointer), as the SDL display's:
     * a click locks the pointer in the window and Ctrl+Alt+G frees it.
     * On Wayland the compositor locks it (wl_lock); elsewhere a seat grab
     * holds it and it's warped back to the middle as it nears an edge. */
    bool                 capture_pointer;
    bool                 captured;
    bool                 wl_lock_tried;
    GtkPointerLock      *wl_lock;
    double               last_root_x, last_root_y; /* grab: last pointer position */
    bool                 warping;          /* grab: warped, not seen landing yet */
    int                  warp_x, warp_y;   /* grab: where it was warped to */
    double               frac_x, frac_y;   /* sub-pixel motion carried over */
    char                 base_title[200];  /* without the "release" hint */
} GtkBackend;

static void build_bindings(GtkBackend *b) {
    b->n_bindings = 0;
    for (int i = 0; i < b->n_actions && b->n_bindings < GTK_MAX_BINDINGS; i++) {
        const GemuActionDef *def = &b->action_defs[i];
        char key_name[64];
        gemu_action_key(b->ini_section, def, key_name, sizeof key_name);
        guint kv = sdl_name_to_gdk(key_name);
        if (kv == GDK_KEY_VoidSymbol) continue;
        b->bindings[b->n_bindings].keyval = gdk_keyval_to_lower(kv);
        b->bindings[b->n_bindings].bit    = def->bit;
        b->n_bindings++;
    }
    gemu_pad_bindings_build(&b->pad, b->action_defs, b->n_actions, b->ini_section);
}

static uint32_t keyval_to_bits(const GtkBackend *b, guint kv) {
    guint lo = gdk_keyval_to_lower(kv);  /* bindings are pre-lowercased */
    for (int i = 0; i < b->n_bindings; i++) {
        if (b->bindings[i].keyval == lo) return b->bindings[i].bit;
    }
    return 0;
}

/* ── Mouse capture ───────────────────────────────────────────────────────── */

static void gtk_show_title(GtkBackend *b) {
    GtkWidget *win = b->video ? gemu_video_gtk_window(b->video) : NULL;
    if (!win) return;
    const char *base = b->base_title[0] ? b->base_title : "GEMU";
    if (b->captured) {
        /* capturing hides the cursor: say how to get it back */
        char title[sizeof b->base_title + 48];
        snprintf(title, sizeof title, "%s - Press Ctrl+Alt+G To Release Input", base);
        gtk_window_set_title(GTK_WINDOW(win), title);
    } else {
        gtk_window_set_title(GTK_WINDOW(win), base);
    }
}

/* Captured motion, in pixels; whole pixels go to the guest, the rest waits */
static void gtk_add_motion(GtkBackend *b, double dx, double dy) {
    b->frac_x += dx;
    b->frac_y += dy;
    int ix = (int)b->frac_x, iy = (int)b->frac_y;
    b->parent->pointer.rel_x += ix;
    b->parent->pointer.rel_y += iy;
    b->frac_x -= ix;
    b->frac_y -= iy;
}

/* The middle of the picture area on the screen, and a quarter of its size */
static bool gtk_area_centre(GtkBackend *b, int *x, int *y, int *qw, int *qh) {
    GtkWidget *area = gemu_video_gtk_drawing_area(b->video);
    GdkWindow *w = area ? gtk_widget_get_window(area) : NULL;
    if (!w) return false;
    GtkAllocation a;
    gtk_widget_get_allocation(area, &a);
    int cx = a.width / 2, cy = a.height / 2;
    if (!gtk_widget_get_has_window(area)) {   /* drawn in its parent's window */
        cx += a.x;
        cy += a.y;
    }
    gdk_window_get_root_coords(w, cx, cy, x, y);
    *qw = a.width / 4 > 8 ? a.width / 4 : 8;
    *qh = a.height / 4 > 8 ? a.height / 4 : 8;
    return true;
}

static void gtk_warp_centre(GtkBackend *b, GdkWindow *gw) {
    GdkSeat *seat = gdk_display_get_default_seat(gdk_window_get_display(gw));
    int x, y, qw, qh;
    if (!seat || !gtk_area_centre(b, &x, &y, &qw, &qh)) return;
    gdk_device_warp(gdk_seat_get_pointer(seat), gdk_window_get_screen(gw), x, y);
    b->warp_x = x;
    b->warp_y = y;
    b->warping = true;   /* until motion shows the pointer has arrived */
}

static void gtk_set_captured(GtkBackend *b, bool on);

static void wl_lock_motion(void *ud, double dx, double dy) { gtk_add_motion(ud, dx, dy); }
static void wl_lock_lost(void *ud) { gtk_set_captured(ud, false); }

static void gtk_set_captured(GtkBackend *b, bool on) {
    GemuDisplay *d = b->parent;
    if (on == b->captured) return;
    GtkWidget *win = gemu_video_gtk_window(b->video);
    GtkWidget *area = gemu_video_gtk_drawing_area(b->video);
    GdkWindow *gw = win ? gtk_widget_get_window(win) : NULL;
    GdkWindow *aw = area ? gtk_widget_get_window(area) : NULL;
    if (!gw || !aw) return;
    GdkDisplay *disp = gdk_window_get_display(gw);
    GdkSeat *seat = gdk_display_get_default_seat(disp);
    if (on) {
        if (!b->wl_lock_tried) {
            b->wl_lock_tried = true;
            b->wl_lock = gtk_pointer_lock_new(win, wl_lock_motion, wl_lock_lost, b);
        }
        GdkCursor *blank = gdk_cursor_new_for_display(disp, GDK_BLANK_CURSOR);
        bool ok;
        b->mouse_seen = false;
        b->warping = false;
        if (b->wl_lock) {
            ok = gtk_pointer_lock_start(b->wl_lock);
        } else {
            /* owner_events: motion over our own widgets comes as usual (and
             * the window's handler sees it as it bubbles up) */
            ok = seat && gdk_seat_grab(seat, gw, GDK_SEAT_CAPABILITY_ALL_POINTING, TRUE,
                                       blank, NULL, NULL, NULL) == GDK_GRAB_SUCCESS;
            if (ok) gtk_warp_centre(b, gw);
        }
        if (ok) gdk_window_set_cursor(aw, blank);
        if (blank) g_object_unref(blank);
        if (!ok) return;
    } else {
        if (b->wl_lock) gtk_pointer_lock_stop(b->wl_lock);
        else if (seat) gdk_seat_ungrab(seat);
        gdk_window_set_cursor(aw, NULL);
        d->pointer = (GemuPointerState){ .x = -1, .y = -1 };
    }
    b->captured = on;
    b->frac_x = b->frac_y = 0;
    gtk_show_title(b);
}

/* Captured motion without the compositor's help: the change in the
 * pointer's screen position, warped back to the middle as it nears an edge.
 * Motion read before a warp lands is still counted from where the pointer
 * was; the first to land near the middle is counted from there. */
static gboolean on_window_motion(GtkWidget *w, GdkEventMotion *ev, gpointer ud) {
    GtkBackend *b = ud;
    (void)w;
    if (!b->captured || b->wl_lock) return FALSE;
    double x = ev->x_root, y = ev->y_root;
    if (!b->mouse_seen) {
        b->mouse_seen = true;
        b->last_root_x = x;
        b->last_root_y = y;
        if (!b->warping) return TRUE;
    }
    double fx = x - b->last_root_x, fy = y - b->last_root_y;
    if (b->warping) {
        double wx = x - b->warp_x, wy = y - b->warp_y;
        if (wx * wx + wy * wy <= fx * fx + fy * fy) {   /* landed */
            b->warping = false;
            fx = wx;
            fy = wy;
        }
    }
    gtk_add_motion(b, fx, fy);
    b->last_root_x = x;
    b->last_root_y = y;
    int cx, cy, qw, qh;
    if (!b->warping && gtk_area_centre(b, &cx, &cy, &qw, &qh) &&
        (x < cx - qw || x > cx + qw || y < cy - qh || y > cy + qh))
        gtk_warp_centre(b, gtk_widget_get_window(gemu_video_gtk_window(b->video)));
    return TRUE;
}

static gboolean on_focus_out(GtkWidget *w, GdkEventFocus *ev, gpointer ud) {
    (void)w; (void)ev;
    gtk_set_captured(ud, false);   /* the mouse goes back with the focus */
    return FALSE;
}

static gboolean on_grab_broken(GtkWidget *w, GdkEventGrabBroken *ev, gpointer ud) {
    (void)w; (void)ev;
    gtk_set_captured(ud, false);   /* a menu or dialog took the pointer */
    return FALSE;
}

/* ── Signal callbacks ────────────────────────────────────────────────────── */

static gboolean on_key(GtkWidget *w, GdkEventKey *ev, gpointer ud) {
    (void)w;
    GtkBackend  *b    = ud;
    GemuDisplay *d    = b->parent;
    bool         down = (ev->type == GDK_KEY_PRESS);

    /* Ctrl+Alt+G releases a captured mouse, as in QEMU */
    if (down && b->captured && (ev->state & GDK_CONTROL_MASK) &&
        (ev->state & GDK_MOD1_MASK) && (ev->keyval == GDK_KEY_g || ev->keyval == GDK_KEY_G)) {
        gtk_set_captured(b, false);
        return TRUE;
    }

    /* Ctrl+Alt+1..9 switches monitors, as in QEMU */
    if (down && d->n_heads > 1 &&
        (ev->state & GDK_CONTROL_MASK) && (ev->state & GDK_MOD1_MASK) &&
        ev->keyval >= GDK_KEY_1 && ev->keyval <= GDK_KEY_9) {
        gemu_display_select_head(d, (int)(ev->keyval - GDK_KEY_1));
        return TRUE;
    }

    /* Ctrl+Alt with +, - or 0: View's Zoom In, Zoom Out, Best Fit */
    if (down && (ev->state & GDK_CONTROL_MASK) && (ev->state & GDK_MOD1_MASK)) {
        guint k = ev->keyval;
        int ch = k == GDK_KEY_plus || k == GDK_KEY_equal || k == GDK_KEY_KP_Add ? '+'
               : k == GDK_KEY_minus || k == GDK_KEY_underscore || k == GDK_KEY_KP_Subtract ? '-'
               : k == GDK_KEY_0 || k == GDK_KEY_parenright || k == GDK_KEY_KP_0 ? '0' : 0;
        if (ch && gemu_display_zoom_key(d, ch)) return TRUE;
    }

    /* The raw queue (VP-601 mode, terminals) gets every typed character,
     * bound to an action or not. */
    if (down) {
        guint32 ucp = gdk_keyval_to_unicode(ev->keyval);
        if (ucp >= 0x20 && ucp != 0x7f)
            gemu_display_push_raw(d, ucp);
        else if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter)
            gemu_display_push_raw(d, '\r');
        else if (ev->keyval == GDK_KEY_BackSpace)
            gemu_display_push_raw(d, '\b');
        else if (ev->keyval == GDK_KEY_Tab)
            gemu_display_push_raw(d, '\t');
        else if (ev->keyval == GDK_KEY_Delete)
            gemu_display_push_raw(d, 0x7f);
        else if (ev->keyval == GDK_KEY_Escape)        /* the guest's, as in SDL */
            gemu_display_push_raw(d, 0x1b);
    }

    uint32_t bits = keyval_to_bits(b, ev->keyval);
    if (bits) {
        if (down) d->held |=  bits;
        else      d->held &= ~bits;
        return TRUE;
    }
    return FALSE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *ev, gpointer ud) {
    (void)w; (void)ev;
    ((GtkBackend *)ud)->parent->quit = true;
    return TRUE;
}

static void gtk_pointer_update(GtkBackend *b, double x, double y,
                               bool button, bool pressed,
                               bool right_button, bool right_pressed) {
    GemuDisplay *d = b->parent;
    /* Relative motion for mouse-driven machines, in window pixels, as the
     * SDL and Win32 displays report it; it builds up until the next poll. */
    if (b->mouse_seen) {
        /* whole pixels only; the fraction carries over (HiDPI gives halves) */
        int dx = (int)(x - b->mouse_x), dy = (int)(y - b->mouse_y);
        d->pointer.rel_x += dx;
        d->pointer.rel_y += dy;
        b->mouse_x += dx;
        b->mouse_y += dy;
    } else {
        b->mouse_seen = true;
        b->mouse_x = x;
        b->mouse_y = y;
    }
    d->pointer.button = button;
    d->pointer.pressed = d->pointer.pressed || pressed;
    d->pointer.right_button = right_button;
    d->pointer.right_pressed = d->pointer.right_pressed || right_pressed;

    int px, py, aw, ah;
    gemu_video_gtk_picture_rect(b->video, &px, &py, &aw, &ah);
    x -= px;
    y -= py;
    if (aw <= 0 || ah <= 0 || x < 0.0 || y < 0.0 || x >= aw || y >= ah) {
        d->pointer.x = d->pointer.y = -1;
        return;
    }
    d->pointer.x = (int)(x * (double)b->fb_width / (double)aw);
    d->pointer.y = (int)(y * (double)b->fb_height / (double)ah);
}

static gboolean on_pointer_motion(GtkWidget *w, GdkEventMotion *ev, gpointer ud) {
    GtkBackend *b = ud;
    if (b->capture_pointer) {
        /* the guest has the mouse only once captured (the window's handler) */
        if (!b->captured) b->parent->pointer.x = b->parent->pointer.y = -1;
        return FALSE;
    }
    bool button = (ev->state & GDK_BUTTON1_MASK) != 0;
    bool right_button = (ev->state & GDK_BUTTON3_MASK) != 0;
    gtk_pointer_update(b, ev->x, ev->y, button, false, right_button, false);
    (void)w;
    return FALSE;
}

static gboolean on_button(GtkWidget *w, GdkEventButton *ev, gpointer ud) {
    GtkBackend *b = ud;
    GemuDisplay *d = b->parent;
    bool press = ev->type == GDK_BUTTON_PRESS;
    if (!press && ev->type != GDK_BUTTON_RELEASE)
        return FALSE;   /* the double/triple-click extras; the button's still down */
    if (b->capture_pointer) {
        /* As the SDL display: a left or right click captures the mouse (and
         * goes to the guest), a middle click too, Ctrl+middle releases it */
        bool ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
        if (press && ev->button == 2) {
            if (ctrl && b->captured) gtk_set_captured(b, false);
            else if (!ctrl && !b->captured) gtk_set_captured(b, true);
        }
        if (press && (ev->button == 1 || ev->button == 3) && !b->captured)
            gtk_set_captured(b, true);
        if (b->captured || !press) {
            if (ev->button == 1) {
                d->pointer.button = press;
                d->pointer.pressed = d->pointer.pressed || press;
            } else if (ev->button == 3) {
                d->pointer.right_button = press;
                d->pointer.right_pressed = d->pointer.right_pressed || press;
            }
        }
        (void)w;
        return FALSE;
    }
    if (ev->button == 1)
        gtk_pointer_update(b, ev->x, ev->y,
                           ev->type == GDK_BUTTON_PRESS,
                           ev->type == GDK_BUTTON_PRESS,
                           b->parent->pointer.right_button, false);
    else if (ev->button == 3)
        gtk_pointer_update(b, ev->x, ev->y,
                           b->parent->pointer.button, false,
                           ev->type == GDK_BUTTON_PRESS,
                           ev->type == GDK_BUTTON_PRESS);
    (void)w;
    return FALSE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *ev, gpointer ud) {
    GtkBackend *b = ud;
    if (b->captured) return FALSE;   /* the grab's crossings; it hasn't left */
    b->mouse_seen = false;
    b->parent->pointer = (GemuPointerState){ .x = -1, .y = -1, .button = false };
    (void)w; (void)ev;
    return FALSE;
}

/* ── Backend callbacks ───────────────────────────────────────────────────── */

static void gtk_do_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    GtkBackend *b = d->backend;
    gemu_video_gtk_present_argb(b->video, argb, w, h);
}

static void gtk_do_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                  unsigned mask, int w, int h) {
    GtkBackend *b = d->backend;
    gemu_video_gtk_present_indexed(b->video, px, pal, mask, w, h);
}

static uint32_t gtk_do_poll(GemuDisplay *d) {
    GtkBackend *b = d->backend;
    gemu_video_gtk_poll();
    gtk_pointer_lock_dispatch(b->wl_lock);   /* captured motion, on Wayland */
    /* SDL windows opened alongside GTK (the R.O.B. view) handle their events
     * in event watches, which run during the pump; nothing else reads SDL's
     * queue here.  Without pumping, the compositor's pings go unanswered
     * and the window is marked "Not Responding". */
    if (SDL_GetCurrentVideoDriver()) {   /* SDL video is up (implicitly, too) */
        SDL_PumpEvents();
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    }
    /* Pick up new top-level menus (the monitor is attached after creation). */
    gint64 now = g_get_monotonic_time();
    if (now - b->menubar_refreshed > G_USEC_PER_SEC) {
        gemu_gtk_menubar_refresh(b->menubar);
        b->menubar_refreshed = now;
    }
    /* d->held is updated by on_key signal; the pad's actions on top */
    return d->held | gemu_pad_bindings_poll(&b->pad);
}

static void gtk_do_destroy(GemuDisplay *d) {
    GtkBackend *b = d->backend;
    if (!b) return;
    if (b->parent) gtk_set_captured(b, false);
    gtk_pointer_lock_free(b->wl_lock);
    b->wl_lock = NULL;
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++) {
        if (b->heads[i].window) gtk_widget_destroy(b->heads[i].window);
        free(b->heads[i].fb);
    }
    gemu_video_gtk_destroy(b->video);
    gemu_pad_bindings_free(&b->pad);
    free(b);
    d->backend = NULL;
}

static void gtk_do_set_title(GemuDisplay *d, const char *title) {
    GtkBackend *b = d->backend;
    if (!b) return;
    snprintf(b->base_title, sizeof b->base_title, "%s", title ? title : "GEMU");
    gtk_show_title(b);
}

/* ── Detached monitor windows ────────────────────────────────────────────── */

static gboolean head_draw(GtkWidget *w, cairo_t *cr, gpointer ud) {
    struct GtkHeadWin *hw = ud;
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    if (!hw->fb || hw->w <= 0) return TRUE;
    /* fit the picture at its shape, centred */
    double shape = hw->aspect_w > 0 && hw->aspect_h > 0 ? (double)hw->aspect_w / hw->aspect_h
                                                        : (double)hw->w / hw->h;
    double pw = aw, ph = aw / shape;
    if (ph > ah) { ph = ah; pw = ah * shape; }
    cairo_surface_t *img = cairo_image_surface_create_for_data(
        (unsigned char *)hw->fb, CAIRO_FORMAT_RGB24, hw->w, hw->h, hw->w * 4);
    cairo_translate(cr, (aw - pw) / 2, (ah - ph) / 2);
    cairo_scale(cr, pw / hw->w, ph / hw->h);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
    cairo_paint(cr);
    cairo_surface_destroy(img);
    return TRUE;
}

static void gtk_do_close_head(GemuDisplay *d, int head) {
    GtkBackend *b = d->backend;
    struct GtkHeadWin *hw = &b->heads[head];
    if (hw->window) gtk_widget_destroy(hw->window);
    free(hw->fb);
    *hw = (struct GtkHeadWin){ 0 };
    gemu_display_head_closed(d, head);
}

static gboolean head_delete(GtkWidget *w, GdkEvent *ev, gpointer ud) {
    (void)w; (void)ev;
    struct GtkHeadWin *hw = ud;
    gtk_do_close_head(hw->b->parent, hw->head);
    return TRUE;
}

static bool gtk_do_detach_head(GemuDisplay *d, int head) {
    GtkBackend *b = d->backend;
    const GemuDisplayHead *h = &d->heads[head];
    struct GtkHeadWin *hw = &b->heads[head];
    int scale = gemu_video_gtk_get_scale(b->video);
    if (scale < 1) scale = 1;
    char title[200];
    gemu_window_title(title, sizeof(title), h->name, false);
    *hw = (struct GtkHeadWin){ .b = b, .head = head, .aspect_w = h->aspect_w, .aspect_h = h->aspect_h };
    hw->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(hw->window), title);
    hw->area = gtk_drawing_area_new();
    gtk_container_add(GTK_CONTAINER(hw->window), hw->area);
    int ww = h->width * scale;
    int wh = h->aspect_w > 0 && h->aspect_h > 0 ? ww * h->aspect_h / h->aspect_w : h->height * scale;
    gtk_window_set_default_size(GTK_WINDOW(hw->window), ww, wh);
    g_signal_connect(hw->area, "draw", G_CALLBACK(head_draw), hw);
    g_signal_connect(hw->window, "delete-event", G_CALLBACK(head_delete), hw);
    /* keys typed into it go to the guest, like the main window's */
    gtk_widget_add_events(hw->window, GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK);
    g_signal_connect(hw->window, "key-press-event",   G_CALLBACK(on_key), b);
    g_signal_connect(hw->window, "key-release-event", G_CALLBACK(on_key), b);
    gtk_widget_show_all(hw->window);
    return true;
}

static void gtk_do_present_head(GemuDisplay *d, int head, const uint32_t *argb, int w, int h) {
    GtkBackend *b = d->backend;
    struct GtkHeadWin *hw = &b->heads[head];
    if (!hw->window) return;
    if (w != hw->w || h != hw->h) {
        uint32_t *fb = realloc(hw->fb, (size_t)w * h * sizeof(*fb));
        if (!fb) return;
        hw->fb = fb;
        hw->w = w;
        hw->h = h;
    }
    memcpy(hw->fb, argb, (size_t)w * h * sizeof(*argb));
    gtk_widget_queue_draw(hw->area);
}

static void gtk_do_raise_head(GemuDisplay *d, int head) {
    GtkBackend *b = d->backend;
    if (b->heads[head].window) gtk_window_present(GTK_WINDOW(b->heads[head].window));
}

/* ── Window menu hooks ───────────────────────────────────────────────────── */

static GemuMenu *build_menubar(void *ud) {
    return gemu_display_build_menubar(ud);
}

static GtkWindow *gtk_parent(GemuDisplay *d) {
    GtkBackend *b = d->backend;
    return GTK_WINDOW(gemu_video_gtk_window(b->video));
}

static void gtk_ui_about(GemuDisplay *d) {
    GtkWidget *dlg = gtk_message_dialog_new(gtk_parent(d), GTK_DIALOG_MODAL,
                                            GTK_MESSAGE_INFO, GTK_BUTTONS_OK,
                                            "%s", gemu_display_about_text());
    gtk_window_set_title(GTK_WINDOW(dlg), "About GEMU");
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void gtk_ui_choose_file(GemuDisplay *d, const char *title,
                               void (*done)(void *ud, const char *path), void *ud) {
    GtkWidget *dlg = gtk_file_chooser_dialog_new(title, gtk_parent(d),
                                                 GTK_FILE_CHOOSER_ACTION_OPEN,
                                                 "_Cancel", GTK_RESPONSE_CANCEL,
                                                 "_Open", GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (path) done(ud, path);
        g_free(path);
    }
    gtk_widget_destroy(dlg);
}

/* A list to pick one item from: a modal dialog (the machine waits). */
static void on_row_activated(GtkTreeView *v, GtkTreePath *p, GtkTreeViewColumn *c, gpointer dlg) {
    (void)v; (void)p; (void)c;
    gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
}

static void gtk_ui_choose_item(GemuDisplay *d, const char *title, const char *prompt,
                               const char *accept, char *const *items, int n, int sel,
                               void (*done)(void *ud, int index), void *ud) {
    char accept_label[48];
    snprintf(accept_label, sizeof(accept_label), "_%s", accept && *accept ? accept : "Load");
    GtkWidget *dlg = gtk_dialog_new_with_buttons(title, gtk_parent(d), GTK_DIALOG_MODAL,
                                                 "_Cancel", GTK_RESPONSE_CANCEL,
                                                 accept_label, GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 560, 420);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(box), 8);
    gtk_box_set_spacing(GTK_BOX(box), 6);
    if (prompt && *prompt) {
        GtkWidget *label = gtk_label_new(prompt);
        gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
        gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
        gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    }
    GtkListStore *store = gtk_list_store_new(1, G_TYPE_STRING);
    for (int i = 0; i < n; i++) gtk_list_store_insert_with_values(store, NULL, -1, 0, items[i], -1);
    GtkWidget *view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    g_object_unref(store);
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(view), FALSE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view),
        gtk_tree_view_column_new_with_attributes("", gtk_cell_renderer_text_new(), "text", 0, NULL));
    gtk_tree_view_set_search_column(GTK_TREE_VIEW(view), 0);   /* type to find */
    g_signal_connect(view, "row-activated", G_CALLBACK(on_row_activated), dlg);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_IN);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
    if (sel >= 0 && sel < n) {
        GtkTreePath *path = gtk_tree_path_new_from_indices(sel, -1);
        gtk_tree_view_set_cursor(GTK_TREE_VIEW(view), path, NULL, FALSE);
        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(view), path, NULL, TRUE, 0.5f, 0.0f);
        gtk_tree_path_free(path);
    }
    gtk_widget_show_all(dlg);
    gtk_widget_grab_focus(view);
    int picked = -1;
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        GtkTreeModel *model;
        GtkTreeIter it;
        GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(view));
        if (gtk_tree_selection_get_selected(selection, &model, &it)) {
            GtkTreePath *path = gtk_tree_model_get_path(model, &it);
            picked = gtk_tree_path_get_indices(path)[0];
            gtk_tree_path_free(path);
        }
    }
    gtk_widget_destroy(dlg);
    done(ud, picked);
}

/* Input > (device): its keys, in a dialog; the machine waits meanwhile */
static void gtk_ui_input_config(GemuDisplay *d, int page) {
    GtkBackend *b = d->backend;
    d->held = 0;
    gemu_input_dialog_gtk(gtk_parent(d), &d->inputs, page);
    build_bindings(b);
    d->held = 0;
}

static void gtk_do_reset_input_bindings(GemuDisplay *d) {
    GtkBackend *b = d->backend;
    gemu_input_reset(&d->inputs);
    build_bindings(b);
    d->held = 0;
}

static int gtk_ui_get_scale(GemuDisplay *d) {
    GtkBackend *b = d->backend;
    return gemu_video_gtk_get_scale(b->video);
}

static void gtk_ui_set_scale(GemuDisplay *d, int scale) {
    GtkBackend *b = d->backend;
    gemu_video_gtk_set_scale(b->video, scale);
}

static void gtk_do_set_zoom(GemuDisplay *d, int zoom) {
    GtkBackend *b = d->backend;
    gemu_video_gtk_set_zoom(b->video, zoom);
}

static void gtk_do_set_geometry(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h) {
    GtkBackend *b = d->backend;
    b->fb_width = w;
    b->fb_height = h;
    gemu_video_gtk_set_geometry(b->video, w, h, aspect_w, aspect_h);
}

/* gemu_display_set_input(): a device was plugged in or out */
static void gtk_do_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg) {
    GtkBackend *b = d->backend;
    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    b->capture_pointer = cfg->capture_pointer;
    if (!b->capture_pointer && b->captured)
        gtk_set_captured(b, false);   /* the mouse was unplugged */
    build_bindings(b);
    gemu_display_input_ui(d, cfg, gtk_ui_input_config, gtk_do_reset_input_bindings);
}

/* ── Create ──────────────────────────────────────────────────────────────── */

bool gemu_gtk_ask_yes_no(const char *title, const char *question) {
    GtkWidget *dlg = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
                                            GTK_BUTTONS_YES_NO, "%s", question);
    gtk_window_set_title(GTK_WINDOW(dlg), title);
    gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
    return resp == GTK_RESPONSE_YES;
}

bool gemu_display_gtk_available(void) {
    /* (gtk_init_check() is what GTK's window calls first anyway) */
    return !gemu_gtk_dll_missing(true) && gtk_init_check(NULL, NULL);
}

GemuDisplay *gemu_display_gtk_create(const GemuDisplayConfig *cfg) {
    char initial_title[200];
    gemu_window_title(initial_title, sizeof(initial_title), NULL, false);
    GtkBackend *b = calloc(1, sizeof(*b));
    if (!b) return NULL;

    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    b->fb_width    = cfg->fb_width;
    b->fb_height   = cfg->fb_height;
    b->capture_pointer = cfg->capture_pointer;
    snprintf(b->base_title, sizeof b->base_title, "%s", initial_title);

    GemuVideoGtkSpec spec = {
        .title    = initial_title,
        .width    = cfg->fb_width,
        .height   = cfg->fb_height,
        .scale    = cfg->scale ? cfg->scale : 1,
        .window_width  = cfg->window_width,
        .window_height = cfg->window_height,
        .aspect_w = cfg->aspect_w,
        .aspect_h = cfg->aspect_h,
    };
    b->video = gemu_video_gtk_create(&spec);
    if (!b->video) { free(b); return NULL; }

    build_bindings(b);

    GemuDisplay *d = calloc(1, sizeof(*d));
    if (!d) { gtk_do_destroy(&(GemuDisplay){ .backend = b }); return NULL; }
    d->backend   = b;
    d->do_render = gtk_do_render;
    d->do_render_indexed = gtk_do_render_indexed;
    d->shared_frames = true;
    d->do_poll   = gtk_do_poll;
    d->do_set_title = gtk_do_set_title;
    d->do_destroy = gtk_do_destroy;
    gemu_window_title(d->title, sizeof(d->title), NULL, false);
    d->pointer.x = d->pointer.y = -1;
    d->ui_about       = gtk_ui_about;
    d->ui_choose_file = gtk_ui_choose_file;
    d->ui_choose_item = gtk_ui_choose_item;
    d->ui_get_scale   = gtk_ui_get_scale;
    d->ui_set_scale   = gtk_ui_set_scale;
    d->do_set_zoom    = gtk_do_set_zoom;
    gemu_display_input_ui(d, cfg, gtk_ui_input_config, gtk_do_reset_input_bindings);
    d->do_set_input = gtk_do_set_input;
    d->do_set_geometry = gtk_do_set_geometry;
    d->do_detach_head  = gtk_do_detach_head;
    d->do_present_head = gtk_do_present_head;
    d->do_raise_head   = gtk_do_raise_head;
    d->do_close_head   = gtk_do_close_head;
    b->parent = d;

    if (gemu_display_show_menubar()) {   /* -display gtk,show-menubar=off */
        b->menubar = gemu_gtk_menubar_new(build_menubar, d);
        gemu_video_gtk_set_menubar(b->video, b->menubar);
    }

    GtkWidget *win = gemu_video_gtk_window(b->video);
    GtkWidget *area = gemu_video_gtk_drawing_area(b->video);
    gtk_widget_add_events(win, GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK |
                               GDK_POINTER_MOTION_MASK | GDK_FOCUS_CHANGE_MASK);
    gtk_widget_add_events(area, GDK_POINTER_MOTION_MASK |
                                GDK_BUTTON_PRESS_MASK |
                                GDK_BUTTON_RELEASE_MASK |
                                GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(win, "delete-event",      G_CALLBACK(on_delete), b);
    g_signal_connect(win, "key-press-event",   G_CALLBACK(on_key),    b);
    g_signal_connect(win, "key-release-event", G_CALLBACK(on_key),    b);
    g_signal_connect(area, "motion-notify-event", G_CALLBACK(on_pointer_motion), b);
    g_signal_connect(area, "button-press-event",  G_CALLBACK(on_button), b);
    g_signal_connect(area, "button-release-event", G_CALLBACK(on_button), b);
    g_signal_connect(area, "leave-notify-event",  G_CALLBACK(on_leave), b);
    g_signal_connect(win, "motion-notify-event", G_CALLBACK(on_window_motion), b);
    g_signal_connect(win, "focus-out-event",     G_CALLBACK(on_focus_out), b);
    g_signal_connect(win, "grab-broken-event",   G_CALLBACK(on_grab_broken), b);

    return d;
}

#endif /* GEMU_GTK */
