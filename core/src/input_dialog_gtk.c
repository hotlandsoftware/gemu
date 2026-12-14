/*
 * Input > (device) for GTK builds: the keys and game controller inputs of
 * one input device's buttons, as input_menu.c's binding screen gives SDL's
 * window - a list of the buttons with both; Set (Enter, or a double-click)
 * and then the key or controller button to use, Clear, Default.  Every
 * change goes to gemu.ini at once (gemu_input_set_key(),
 * gemu_input_set_controller()).
 *
 * Modal (gtk_dialog_run): the machine waits while it's open.  The key
 * being set is taken before the dialog's own keys (Enter, Esc, Tab) do
 * anything - any key can be bound, so the Set key button turns into
 * Cancel meanwhile.
 */
#ifdef GEMU_GTK
#include "gemu_display_priv.h"
#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

enum { R_SET = 1, R_CLEAR, R_DEFAULT };
enum { C_BUTTON, C_KEY, C_PAD, C_COLS };

#define HINT "Pick a button and press Enter (or double-click it), then the key or controller button to use."
#define PAD_POLL_MS 30

typedef struct {
    const GemuInputSet *set;
    int           first, count;
    GtkWidget    *dialog, *view, *status, *b_set;
    GtkListStore *store;
    int           capturing;          /* the row whose key comes next, or -1 */
    guint         down;               /* the last key pressed, until it's released (its keycode) */
    GemuGamepad  *pad;                /* read while capturing; NULL: none to read */
    guint         pad_timer;
} InputDialog;

static int selected(InputDialog *d) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(d->view));
    GtkTreeModel *m;
    GtkTreeIter it;
    if (!gtk_tree_selection_get_selected(sel, &m, &it)) return -1;
    GtkTreePath *p = gtk_tree_model_get_path(m, &it);
    int row = gtk_tree_path_get_indices(p)[0];
    gtk_tree_path_free(p);
    return row;
}

/* "Controller a" is "a" in the Controller column */
static const char *pad_label(const char *binding) {
    if (!binding[0]) return "(none)";
    return strncmp(binding, "Controller ", 11) == 0 ? binding + 11 : binding;
}

static void reload(InputDialog *d) {
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(d->store), &it);
    for (int r = 0; r < d->count && ok; r++) {
        char key[64], pad[64];
        gemu_input_key(d->set, d->first + r, key, sizeof(key));
        gemu_input_controller(d->set, d->first + r, pad, sizeof(pad));
        gtk_list_store_set(d->store, &it, C_KEY, key[0] ? key : "(none)", C_PAD, pad_label(pad), -1);
        ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(d->store), &it);
    }
}

static void end_capture(InputDialog *d, const char *msg) {
    if (d->pad_timer) { g_source_remove(d->pad_timer); d->pad_timer = 0; }
    d->capturing = -1;
    gtk_button_set_label(GTK_BUTTON(d->b_set), "_Set key...");
    gtk_label_set_text(GTK_LABEL(d->status), msg);
}

static void bind_pad(InputDialog *d, int row, const char *name);

static gboolean pad_tick(gpointer ud) {
    InputDialog *d = ud;
    char name[64];
    gemu_gamepad_update(d->pad);
    if (d->capturing >= 0 && gemu_gamepad_pressed(d->pad, name, sizeof(name))) {
        d->pad_timer = 0;                     /* (bind_pad() ends the capture) */
        bind_pad(d, d->capturing, name);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void start_capture(InputDialog *d) {
    int row = selected(d);
    if (row < 0) { gtk_label_set_text(GTK_LABEL(d->status), "Pick a button first."); return; }
    d->capturing = row;
    gtk_button_set_label(GTK_BUTTON(d->b_set), "Cancel");
    char msg[160];
    if (d->pad) {
        char ignored[64];
        gemu_gamepad_update(d->pad);
        gemu_gamepad_pressed(d->pad, ignored, sizeof(ignored));   /* what's held now doesn't count */
        d->pad_timer = g_timeout_add(PAD_POLL_MS, pad_tick, d);
    }
    snprintf(msg, sizeof(msg), d->pad ? "Press the key or controller button for %s..."
                                      : "Press the key for %s...",
             gemu_input_action_label(d->set->actions[d->first + row].name));
    gtk_label_set_text(GTK_LABEL(d->status), msg);
    gtk_widget_grab_focus(d->view);
}

static void bind(InputDialog *d, int row, const char *key) {
    const GemuActionDef *def = &d->set->actions[d->first + row];
    char msg[160];
    if (gemu_input_set_key(d->set, d->first + row, key))
        snprintf(msg, sizeof(msg), "%s: %s", gemu_input_action_label(def->name),
                 key[0] ? key : "(none)");
    else
        snprintf(msg, sizeof(msg), "gemu.ini could not be written.");
    reload(d);
    end_capture(d, msg);
}

static void bind_pad(InputDialog *d, int row, const char *name) {
    const GemuActionDef *def = &d->set->actions[d->first + row];
    char msg[160];
    if (gemu_input_set_controller(d->set, d->first + row, name))
        snprintf(msg, sizeof(msg), "%s: %s", gemu_input_action_label(def->name), name);
    else
        snprintf(msg, sizeof(msg), "gemu.ini could not be written.");
    reload(d);
    end_capture(d, msg);
}

/* Ahead of the dialog's own handling: the key being set */
static gboolean on_key(GtkWidget *w, GdkEventKey *ev, gpointer ud) {
    (void)w;
    InputDialog *d = ud;
    /* GTK doesn't say which presses are a held key repeating */
    bool repeat = ev->hardware_keycode == d->down;
    d->down = ev->hardware_keycode;
    if (d->capturing < 0) return FALSE;
    if (repeat) return TRUE;                  /* the Enter that picked the button, still held */
    char name[64];
    gemu_gtk_key_name(ev->keyval, name, sizeof(name));
    if (name[0]) bind(d, d->capturing, name);
    return TRUE;
}

static gboolean on_key_release(GtkWidget *w, GdkEventKey *ev, gpointer ud) {
    (void)w;
    InputDialog *d = ud;
    if (ev->hardware_keycode == d->down) d->down = 0;
    return FALSE;
}

static void on_row_activated(GtkTreeView *v, GtkTreePath *p, GtkTreeViewColumn *c, gpointer ud) {
    (void)v; (void)p; (void)c;
    InputDialog *d = ud;
    if (d->capturing < 0) start_capture(d);
}

static void on_selection(GtkTreeSelection *sel, gpointer ud) {
    (void)sel;
    InputDialog *d = ud;
    if (d->capturing >= 0 && selected(d) != d->capturing)
        end_capture(d, HINT);                 /* another button picked */
}

bool gemu_input_dialog_gtk(void *parent_window, const GemuInputSet *set, int page) {
    InputDialog d = { .set = set, .capturing = -1, .pad = gemu_gamepad_open() };
    gemu_input_page_range(set, page, &d.first, &d.count);

    char label[96], what[128], title[200];
    gemu_input_page_label(set, page, label, sizeof(label));
    snprintf(what, sizeof(what), "Input: %s", label);
    gemu_window_title(title, sizeof(title), what, false);

    d.dialog = gtk_dialog_new();
    gtk_window_set_title(GTK_WINDOW(d.dialog), title);
    if (parent_window) gtk_window_set_transient_for(GTK_WINDOW(d.dialog), GTK_WINDOW(parent_window));
    gtk_window_set_modal(GTK_WINDOW(d.dialog), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(d.dialog), 480, 400);

    d.b_set = gtk_dialog_add_button(GTK_DIALOG(d.dialog), "_Set key...", R_SET);
    GtkWidget *b_clear = gtk_dialog_add_button(GTK_DIALOG(d.dialog), "C_lear", R_CLEAR);
    GtkWidget *b_default = gtk_dialog_add_button(GTK_DIALOG(d.dialog), "_Default", R_DEFAULT);
    gtk_dialog_add_button(GTK_DIALOG(d.dialog), "_Close", GTK_RESPONSE_CLOSE);

    d.store = gtk_list_store_new(C_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    for (int i = 0; i < d.count; i++) {
        GtkTreeIter it;
        gtk_list_store_append(d.store, &it);
        gtk_list_store_set(d.store, &it,
                           C_BUTTON, gemu_input_action_label(set->actions[d.first + i].name),
                           C_KEY, "", C_PAD, "", -1);
    }
    reload(&d);
    d.view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(d.store));
    g_object_unref(d.store);
    GtkCellRenderer *cell = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes("Button", cell, "text", C_BUTTON, NULL);
    gtk_tree_view_column_set_min_width(col, 150);
    gtk_tree_view_append_column(GTK_TREE_VIEW(d.view), col);
    col = gtk_tree_view_column_new_with_attributes("Key", gtk_cell_renderer_text_new(), "text", C_KEY, NULL);
    gtk_tree_view_column_set_min_width(col, 120);
    gtk_tree_view_append_column(GTK_TREE_VIEW(d.view), col);
    gtk_tree_view_append_column(GTK_TREE_VIEW(d.view),
        gtk_tree_view_column_new_with_attributes("Controller", gtk_cell_renderer_text_new(), "text", C_PAD, NULL));
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_IN);
    gtk_container_add(GTK_CONTAINER(scroll), d.view);

    d.status = gtk_label_new(d.count ? HINT : "This device has no keys to set here.");
    gtk_label_set_xalign(GTK_LABEL(d.status), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(d.status), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(d.status), 50);

    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d.dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area), 8);
    gtk_box_set_spacing(GTK_BOX(area), 6);
    gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(area), d.status, FALSE, FALSE, 0);

    if (d.count) {
        GtkTreePath *p = gtk_tree_path_new_first();
        gtk_tree_view_set_cursor(GTK_TREE_VIEW(d.view), p, NULL, FALSE);
        gtk_tree_path_free(p);
    } else {
        gtk_widget_set_sensitive(d.b_set, FALSE);
        gtk_widget_set_sensitive(b_clear, FALSE);
        gtk_widget_set_sensitive(b_default, FALSE);
    }
    g_signal_connect(d.dialog, "key-press-event", G_CALLBACK(on_key), &d);
    g_signal_connect(d.dialog, "key-release-event", G_CALLBACK(on_key_release), &d);
    g_signal_connect(d.view, "row-activated", G_CALLBACK(on_row_activated), &d);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(d.view)), "changed",
                     G_CALLBACK(on_selection), &d);
    gtk_widget_show_all(d.dialog);
    gtk_widget_grab_focus(d.count ? d.view : gtk_dialog_get_widget_for_response(GTK_DIALOG(d.dialog), GTK_RESPONSE_CLOSE));

    for (;;) {
        int r = gtk_dialog_run(GTK_DIALOG(d.dialog));
        int row = selected(&d);
        if (r == R_SET) {
            if (d.capturing >= 0) end_capture(&d, HINT);
            else start_capture(&d);
        } else if (r == R_CLEAR) {                /* the key and the controller input */
            if (row >= 0) {
                gemu_input_set_controller(set, d.first + row, "");
                bind(&d, row, "");
            }
        } else if (r == R_DEFAULT) {
            if (row >= 0) {
                const GemuActionDef *def = &set->actions[d.first + row];
                const char *pad = gemu_input_default_controller(def);
                gemu_input_set_controller(set, d.first + row, pad ? pad : "");
                bind(&d, row, def->default_key ? def->default_key : "");
            }
        } else {
            break;                            /* Close, Esc, the window's X */
        }
    }
    if (d.pad_timer) g_source_remove(d.pad_timer);
    gemu_gamepad_close(d.pad);
    gtk_widget_destroy(d.dialog);
    return true;
}
#endif /* GEMU_GTK */
