#ifdef GEMU_GTK
#include "gemu_display_priv.h"
#include "gemu/video.h"
#include "gemu/gtk_menu.h"
#include "gemu/sdl_dll.h"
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

/* ── Signal callbacks ────────────────────────────────────────────────────── */

static gboolean on_key(GtkWidget *w, GdkEventKey *ev, gpointer ud) {
    (void)w;
    GtkBackend  *b    = ud;
    GemuDisplay *d    = b->parent;
    bool         down = (ev->type == GDK_KEY_PRESS);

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
    bool button = (ev->state & GDK_BUTTON1_MASK) != 0;
    bool right_button = (ev->state & GDK_BUTTON3_MASK) != 0;
    gtk_pointer_update(b, ev->x, ev->y, button, false, right_button, false);
    (void)w;
    return FALSE;
}

static gboolean on_button(GtkWidget *w, GdkEventButton *ev, gpointer ud) {
    GtkBackend *b = ud;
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
    GtkWidget *win = b && b->video ? gemu_video_gtk_window(b->video) : NULL;
    if (win) gtk_window_set_title(GTK_WINDOW(win), title ? title : "GEMU");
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
    gtk_widget_add_events(win, GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK);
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

    return d;
}

#endif /* GEMU_GTK */
