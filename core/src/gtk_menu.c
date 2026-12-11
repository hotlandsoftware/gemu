#ifdef GEMU_GTK
#include "gemu/gtk_menu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The GTK front end for the window menu model: the same menus the SDL
 * backend draws itself (gemu_menubar_sdl.c), as native GTK widgets. */

typedef struct {
    GemuMenu *(*build)(void *ud);
    void      *ud;
    GtkWidget *bar;
    char       titles[512];   /* top-level titles currently shown */
    char      *filled;        /* the drop-downs' labels and the window width
                                 they were last filled for (g_free) */
} BarCtx;

/* Copied out of the model so the model can be freed right after building. */
typedef struct {
    void (*activate)(void *ud, int arg);
    void  *ud;
    int    arg;
} ItemCb;

static void on_item_activate(GtkMenuItem *w, gpointer p) {
    (void)w;
    ItemCb *cb = p;
    if (cb->activate) cb->activate(cb->ud, cb->arg);
}

/* ── Long labels ─────────────────────────────────────────────────────────
 * A drop-down and the submenus it opens (a long file name's "Change..." and
 * "Eject") fit in the window: a label longer than the room left loses its
 * middle to "..." (gemu_menu_ellipsize), as in the SDL menus. */

#define ITEM_CHROME 56      /* a menu item's padding and check column */
#define ARROW_W     40      /* and a submenu arrow's, if any item has one */

static bool has_submenus(const GemuMenu *m) {
    for (int i = 0; i < m->n; i++)
        if (m->items[i].type == GEMU_MENU_SUBMENU) return true;
    return false;
}

static int text_px(GtkWidget *ref, const char *s) {
    PangoLayout *layout = gtk_widget_create_pango_layout(ref, s);
    int w = 0;
    pango_layout_get_pixel_size(layout, &w, NULL);
    g_object_unref(layout);
    return w;
}

typedef struct { GtkWidget *ref; int room; } Fit;

static bool label_fits(const char *s, void *ud) {
    const Fit *f = ud;
    return text_px(f->ref, s) <= f->room;
}

/* How wide a drop-down of m wants to be. */
static int menu_px(GtkWidget *ref, const GemuMenu *m) {
    int widest = 0;
    for (int i = 0; i < m->n; i++) {
        char text[160];
        snprintf(text, sizeof(text), "%s%s%s", m->items[i].label,
                 m->items[i].shortcut[0] ? "\t" : "", m->items[i].shortcut);
        int w = text_px(ref, text);
        if (w > widest) widest = w;
    }
    return widest + ITEM_CHROME + (has_submenus(m) ? ARROW_W : 0);
}

/* The room for m's labels: the window right of the drop-down's left edge
 * (`left`: its title's place in the bar), less the widest submenu it opens. */
static int label_room(GtkWidget *ref, const GemuMenu *m, int left) {
    GtkWidget *top = ref ? gtk_widget_get_toplevel(ref) : NULL;
    int win_w = top ? gtk_widget_get_allocated_width(top) : 0;
    if (win_w <= 1) return 0;                       /* not shown yet: no limit */
    if (left > 0 && left < win_w) win_w -= left;
    int child = 0;
    for (int i = 0; i < m->n; i++)
        if (m->items[i].type == GEMU_MENU_SUBMENU && m->items[i].submenu) {
            int w = menu_px(ref, m->items[i].submenu);
            if (w > child) child = w;
        }
    int room = win_w - child - ITEM_CHROME - (has_submenus(m) ? ARROW_W : 0);
    /* a narrow window: labels of up to 28 characters stay whole */
    int least = text_px(ref, "nnnnnnnnnnnnnnnnnnnnnnnnnnnn");
    return room > least ? room : least;
}

static void populate(GtkWidget *shell, const GemuMenu *m, GtkWidget *ref, int left) {
    Fit fit = { ref, label_room(ref, m, left) };
    for (int i = 0; i < m->n; i++) {
        const GemuMenuItem *it = &m->items[i];
        GtkWidget *w;
        char shown[sizeof(it->label)];
        if (fit.room > 0) gemu_menu_ellipsize(it->label, shown, sizeof(shown), label_fits, &fit);
        else snprintf(shown, sizeof(shown), "%s", it->label);
        switch (it->type) {
        case GEMU_MENU_SEPARATOR:
            w = gtk_separator_menu_item_new();
            break;
        case GEMU_MENU_CHECK:
        case GEMU_MENU_RADIO:
            w = gtk_check_menu_item_new_with_label(shown);
            gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(w),
                                                  it->type == GEMU_MENU_RADIO);
            /* Before connecting: set_active emits "activate". */
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w),
                                           gemu_menu_item_checked(it));
            break;
        default:
            w = gtk_menu_item_new_with_label(shown);
            break;
        }
        if (it->type == GEMU_MENU_SUBMENU) {
            GtkWidget *sub = gtk_menu_new();
            populate(sub, it->submenu, ref, left);
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(w), sub);
        } else if (it->type != GEMU_MENU_SEPARATOR && it->activate) {
            ItemCb *cb = malloc(sizeof(*cb));
            if (cb) {
                *cb = (ItemCb){ it->activate, it->ud, it->arg };
                g_signal_connect_data(w, "activate", G_CALLBACK(on_item_activate),
                                      cb, (GClosureNotify)(void (*)(void))free, 0);
            }
        }
        if (it->shortcut[0]) {
            GtkWidget *label = gtk_bin_get_child(GTK_BIN(w));
            char text[160];
            snprintf(text, sizeof(text), "%s\t%s", shown, it->shortcut);
            if (GTK_IS_LABEL(label)) gtk_label_set_text(GTK_LABEL(label), text);
        }
        if (it->type != GEMU_MENU_SEPARATOR)
            gtk_widget_set_sensitive(w, gemu_menu_item_enabled(it));
        gtk_menu_shell_append(GTK_MENU_SHELL(shell), w);
    }
    gtk_widget_show_all(shell);
}

/* Where a bar title starts in its window: its drop-down opens there. */
static int title_left(GtkWidget *title) {
    int x = 0, y = 0;
    GtkWidget *win = gtk_widget_get_toplevel(title);
    if (!win || !gtk_widget_translate_coordinates(title, win, 0, 0, &x, &y)) return 0;
    return x;
}

static void clear(GtkWidget *shell) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(shell));
    for (GList *l = children; l; l = l->next) gtk_widget_destroy(l->data);
    g_list_free(children);
}

/* A top-level menu is about to open: fill it from a fresh model. */
static void on_top_select(GtkMenuItem *top, gpointer p) {
    BarCtx *ctx = p;
    int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(top), "gemu-index"));
    GtkWidget *menu = gtk_menu_item_get_submenu(top);
    GemuMenu *model = ctx->build(ctx->ud);
    if (!model) return;
    if (menu && index < model->n && model->items[index].submenu) {
        clear(menu);
        populate(menu, model->items[index].submenu, ctx->bar, title_left(GTK_WIDGET(top)));
    }
    gemu_menu_free(model);
}

/* Every label (and shortcut) under m, for noticing when one changes. */
static void labels_of(const GemuMenu *m, GString *out) {
    for (int i = 0; m && i < m->n; i++) {
        g_string_append_printf(out, "%s\t%s\n", m->items[i].label, m->items[i].shortcut);
        if (m->items[i].submenu) labels_of(m->items[i].submenu, out);
    }
}

/* GTK opens a drop-down before on_top_select refills it, so the first time
 * it opens after a label changes (a new file name) or the window is resized
 * (a different "..." cut) it has its old size.  Refilled here instead, while
 * no menu is open, it's ready sized. */
static void refill_if_changed(BarCtx *ctx, const GemuMenu *model) {
    GtkWidget *top = gtk_widget_get_toplevel(ctx->bar);
    GString *now = g_string_new(NULL);
    g_string_append_printf(now, "%d\n", top ? gtk_widget_get_allocated_width(top) : 0);
    GList *titles = gtk_container_get_children(GTK_CONTAINER(ctx->bar));
    for (GList *l = titles; l; l = l->next)               /* once GTK places them */
        g_string_append_printf(now, "%d,", title_left(l->data));
    g_list_free(titles);
    labels_of(model, now);
    if (ctx->filled && strcmp(now->str, ctx->filled) == 0) {
        g_string_free(now, TRUE);
        return;
    }
    GList *tops = gtk_container_get_children(GTK_CONTAINER(ctx->bar));
    for (GList *l = tops; l; l = l->next) {
        int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(l->data), "gemu-index"));
        if (index < model->n && model->items[index].submenu) {
            /* a new GtkMenu: a popup that was once wider doesn't shrink */
            GtkWidget *menu = gtk_menu_new();
            populate(menu, model->items[index].submenu, ctx->bar, title_left(l->data));
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(l->data), menu);
        }
    }
    g_list_free(tops);
    g_free(ctx->filled);
    ctx->filled = g_string_free(now, FALSE);
}

static void rebuild_titles(BarCtx *ctx, const GemuMenu *model, const char *titles) {
    clear(ctx->bar);
    for (int i = 0; i < model->n; i++) {
        if (model->items[i].type != GEMU_MENU_SUBMENU) continue;
        GtkWidget *top = gtk_menu_item_new_with_label(model->items[i].label);
        GtkWidget *menu = gtk_menu_new();
        populate(menu, model->items[i].submenu, ctx->bar, 0);   /* refilled when placed */
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), menu);
        g_object_set_data(G_OBJECT(top), "gemu-index", GINT_TO_POINTER(i));
        g_signal_connect(top, "select", G_CALLBACK(on_top_select), ctx);
        gtk_menu_shell_append(GTK_MENU_SHELL(ctx->bar), top);
    }
    gtk_widget_show_all(ctx->bar);
    snprintf(ctx->titles, sizeof(ctx->titles), "%s", titles);
}

void gemu_gtk_menubar_refresh(GtkWidget *bar) {
    BarCtx *ctx = bar ? g_object_get_data(G_OBJECT(bar), "gemu-menubar") : NULL;
    if (!ctx || gtk_menu_shell_get_selected_item(GTK_MENU_SHELL(bar))) return;
    GemuMenu *model = ctx->build(ctx->ud);
    if (!model) return;
    char titles[512] = "";
    for (int i = 0; i < model->n; i++) {
        size_t len = strlen(titles);
        snprintf(titles + len, sizeof(titles) - len, "%s\n", model->items[i].label);
    }
    if (strcmp(titles, ctx->titles) != 0) rebuild_titles(ctx, model, titles);
    refill_if_changed(ctx, model);
    gemu_menu_free(model);
}

static void free_ctx(gpointer p) {
    BarCtx *ctx = p;
    g_free(ctx->filled);
    free(ctx);
}

GtkWidget *gemu_gtk_menubar_new(GemuMenu *(*build)(void *ud), void *ud) {
    BarCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->build = build;
    ctx->ud = ud;
    ctx->bar = gtk_menu_bar_new();
    g_object_set_data_full(G_OBJECT(ctx->bar), "gemu-menubar", ctx, free_ctx);
    gemu_gtk_menubar_refresh(ctx->bar);
    return ctx->bar;
}
#endif /* GEMU_GTK */
