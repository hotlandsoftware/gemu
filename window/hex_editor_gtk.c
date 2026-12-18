#ifdef GEMU_GTK
#include "hex_editor_core.h"
#include "gemu/gemu_display.h"
#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>

/* ── Per-tab state ──────────────────────────────────────────────────────── */

typedef struct {
    HexRegion      mem;          /* the memory shown */
    GtkWidget     *scrolled;
    GtkWidget     *text_view;
    GtkTextBuffer *buf;
    GtkTextTag    *hl_tag;       /* highlight for selected byte */
    GtkTextTag    *cursor_tag;   /* block cursor for active hex/ASCII cells */
    int            hl_line;      /* currently highlighted line, or -1 */
    int            hl_byte;      /* currently highlighted byte index */
} HexEditorTab;

struct HexEditorGtk {
    GtkWidget     *window;
    GtkWidget     *notebook;
    GtkWidget     *addr_entry;
    GtkWidget     *value_entry;
    GtkWidget     *write_btn;
    GtkWidget     *status_label;
    GtkWidget     *goto_entry;
    bool           visible;
    int            refresh_skip;
    int            n_tabs;
    HexEditorTab   tabs[HEX_MAX_TABS];
    HexEditorTab  *cur_tab;
    uint32_t       selected_addr;   /* offset into current tab's data */
    bool           has_selection;
    int            edit_nibble;     /* 0 = high hex digit, 1 = low */
};

/* ── Helpers ─────────────────────────────────────────────────────────────── */

/* Given a text offset into the buffer, return the line number and column. */
static void text_offset_to_line_col(GtkTextBuffer *buf, int offset,
                                     int *line, int *col) {
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_offset(buf, &iter, offset);
    *line = gtk_text_iter_get_line(&iter);
    *col  = gtk_text_iter_get_line_offset(&iter);
}


/* Rebuild the entire text buffer for a tab from its live data. */
static void hex_tab_rebuild(HexEditorTab *tab) {
    tab->hl_line = -1;  /* set_text wipes all tags; cache must follow */

    if (!tab->buf || !tab->mem.data || tab->mem.size == 0) {
        gtk_text_buffer_set_text(tab->buf, "(no data)\n", -1);
        return;
    }

    gtk_text_buffer_set_text(tab->buf, "", 0);

    size_t remain = tab->mem.size;
    uint32_t addr = tab->mem.base_addr;
    for (size_t off = 0; off < tab->mem.size; off += HEX_LINE_BYTES, addr += HEX_LINE_BYTES) {
        int n = (int)(remain < HEX_LINE_BYTES ? remain : HEX_LINE_BYTES);
        char line[HEX_FMT_BUF];
        int len = hex_format_line(line, sizeof(line), addr, tab->mem.data + off, n);
        line[len] = '\n';
        line[len + 1] = '\0';
        gtk_text_buffer_insert_at_cursor(tab->buf, line, -1);
        remain -= (size_t)n;
    }
}

/* Determine the buffer line range currently visible in the tab's text view
 * (plus a small margin). Returns false if the widget has no allocation yet,
 * in which case the caller should fall back to the full line range. */
static bool hex_tab_visible_line_range(HexEditorTab *tab, int *first, int *last) {
    if (!tab->text_view) return false;
    GdkRectangle visible;
    gtk_text_view_get_visible_rect(GTK_TEXT_VIEW(tab->text_view), &visible);
    if (visible.height <= 0) return false;

    GtkTextIter top_iter, bot_iter;
    gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(tab->text_view), &top_iter,
                                 visible.y, NULL);
    gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(tab->text_view), &bot_iter,
                                 visible.y + visible.height, NULL);

    *first = gtk_text_iter_get_line(&top_iter);
    *last  = gtk_text_iter_get_line(&bot_iter);
    return true;
}

/* Replace the text of one line (excluding the newline) with new_text,
 * handling the edge case where deleting the last line's terminator leaves
 * the iterator out of range. */
static void hex_buffer_replace_line(GtkTextBuffer *buf, int line, const char *new_text) {
    GtkTextIter ds, de;
    gtk_text_buffer_get_iter_at_line(buf, &ds, line);
    de = ds;
    gtk_text_iter_forward_to_line_end(&de);
    gtk_text_iter_forward_char(&de);  /* skip past \n, or stays at end */
    bool is_last = gtk_text_iter_is_end(&de);
    gtk_text_buffer_delete(buf, &ds, &de);

    if (is_last)
        gtk_text_buffer_get_end_iter(buf, &ds);
    else
        gtk_text_buffer_get_iter_at_line(buf, &ds, line);

    char with_nl[HEX_FMT_BUF + 2];
    snprintf(with_nl, sizeof(with_nl), "%s\n", new_text);
    gtk_text_buffer_insert(buf, &ds, with_nl, -1);
}

static void hex_tab_invalidate_line_tags(HexEditorTab *tab, int line) {
    if (tab->hl_line == line)
        tab->hl_line = -1;
}

/* gtk_text_buffer_get_line_count() includes the final empty line when the
 * buffer ends with '\n'. hex_tab_rebuild() writes one newline per data row,
 * so compare/update against data rows rather than GTK's raw line count. */
static int hex_buffer_data_line_count(GtkTextBuffer *buf) {
    int n_lines = gtk_text_buffer_get_line_count(buf);
    if (n_lines <= 0) return 0;

    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buf, &start, n_lines - 1);
    end = start;
    gtk_text_iter_forward_to_line_end(&end);

    if (gtk_text_iter_equal(&start, &end))
        n_lines--;
    return n_lines;
}

/* In-place update: compare each line against live data and only replace
 * lines that changed.  Leaves scroll position completely undisturbed.
 *
 * Only lines currently visible (+ a small margin) are touched. RAM in a
 * running game can change on practically every line every frame, so diffing
 * and rewriting the *entire* buffer each refresh was heavy enough to starve
 * the GTK main loop and made the scrollbar/mouse wheel unusable. Restricting
 * the work to the visible viewport keeps the cost constant regardless of
 * buffer size. */
static void hex_tab_update(HexEditorTab *tab) {
    if (!tab->buf || !tab->mem.data || tab->mem.size == 0) return;

    int n_lines = hex_buffer_data_line_count(tab->buf);
    size_t expected = (tab->mem.size + HEX_LINE_BYTES - 1) / HEX_LINE_BYTES;
    if ((size_t)n_lines != expected) {
        hex_tab_rebuild(tab);
        return;
    }

    int first_line = 0, last_line = n_lines - 1;
    if (hex_tab_visible_line_range(tab, &first_line, &last_line)) {
        first_line -= 4;
        last_line  += 4;
        if (first_line < 0) first_line = 0;
        if (last_line >= n_lines) last_line = n_lines - 1;
    }

    for (int line = first_line; line <= last_line; line++) {
        size_t off = (size_t)line * HEX_LINE_BYTES;
        if (off >= tab->mem.size) break;
        uint32_t addr = tab->mem.base_addr + (uint32_t)off;
        int n = (int)((tab->mem.size - off) < (size_t)HEX_LINE_BYTES
                      ? (tab->mem.size - off) : HEX_LINE_BYTES);

        GtkTextIter ls, le;
        gtk_text_buffer_get_iter_at_line(tab->buf, &ls, line);
        le = ls;
        gtk_text_iter_forward_to_line_end(&le);

        char *old_text = gtk_text_buffer_get_text(tab->buf, &ls, &le, FALSE);
        if (!old_text) continue;

        char new_line[HEX_FMT_BUF];
        hex_format_line(new_line, sizeof(new_line), addr, tab->mem.data + off, n);

        if (strcmp(old_text, new_line) != 0) {
            hex_buffer_replace_line(tab->buf, line, new_line);
            hex_tab_invalidate_line_tags(tab, line);
        }
        g_free(old_text);
    }
}

/* Remove highlight from all bytes in a tab. */
static void hex_tab_clear_highlight(HexEditorTab *tab) {
    if (!tab->buf || !tab->hl_tag) return;
    GtkTextIter s, e;
    gtk_text_buffer_get_start_iter(tab->buf, &s);
    gtk_text_buffer_get_end_iter(tab->buf, &e);
    gtk_text_buffer_remove_tag(tab->buf, tab->hl_tag, &s, &e);
    tab->hl_line = -1;
}

static void hex_tab_clear_cursor(HexEditorTab *tab) {
    if (!tab->buf || !tab->cursor_tag) return;
    GtkTextIter s, e;
    gtk_text_buffer_get_start_iter(tab->buf, &s);
    gtk_text_buffer_get_end_iter(tab->buf, &e);
    gtk_text_buffer_remove_tag(tab->buf, tab->cursor_tag, &s, &e);
}

/* Highlight a single byte at the given line & byte index.
 *
 * This used to unconditionally do a remove_tag over the *entire* buffer
 * every call, and was being called every single frame (60Hz) regardless of
 * the refresh throttle. For a large tab (e.g. a multi-megabit PRG ROM, tens
 * of thousands of lines) that whole-buffer scan every frame was enough on
 * its own to starve the GTK main loop and make scrolling unusable. Skip the
 * work entirely when the highlighted location hasn't actually moved. */
static void hex_tab_highlight_byte(HexEditorTab *tab, int line, int byte_idx) {
    if (!tab->buf || !tab->hl_tag) return;
    if (tab->hl_line == line && tab->hl_byte == byte_idx) return;
    hex_tab_clear_highlight(tab);

    GtkTextIter s;
    gtk_text_buffer_get_iter_at_line_offset(tab->buf, &s, line,
                                            hex_byte_col(byte_idx));
    GtkTextIter e = s;
    gtk_text_iter_forward_chars(&e, 2);  /* two hex digits */

    gtk_text_buffer_apply_tag(tab->buf, tab->hl_tag, &s, &e);
    tab->hl_line = line;
    tab->hl_byte = byte_idx;
}

static void hex_tab_place_cursor(HexEditorTab *tab, int line, int byte_idx,
                                  int nibble) {
    if (!tab->buf || !tab->text_view || !tab->cursor_tag) return;
    hex_tab_clear_cursor(tab);

    GtkTextIter s, e;
    gtk_text_buffer_get_iter_at_line_offset(tab->buf, &s, line,
                                            hex_byte_col(byte_idx) + nibble);
    e = s;
    gtk_text_iter_forward_char(&e);
    gtk_text_buffer_apply_tag(tab->buf, tab->cursor_tag, &s, &e);
    gtk_text_buffer_place_cursor(tab->buf, &s);

    gtk_text_buffer_get_iter_at_line_offset(tab->buf, &s, line,
                                            HEX_ASCII_START + byte_idx);
    e = s;
    gtk_text_iter_forward_char(&e);
    gtk_text_buffer_apply_tag(tab->buf, tab->cursor_tag, &s, &e);
}

/* The byte under text offset `offset`, as hex_byte_at(). */
static bool hex_tab_byte_at_pos(HexEditorTab *tab, int offset,
                                 int *byte_idx, int *nibble, uint32_t *addr) {
    int line, col;
    text_offset_to_line_col(tab->buf, offset, &line, &col);
    return hex_byte_at(&tab->mem, line, col, byte_idx, nibble, addr);
}

static HexEditorTab *hex_tab_for_text_view(HexEditorGtk *he, GtkWidget *text_view) {
    for (int i = 0; i < he->n_tabs; i++) {
        if (he->tabs[i].text_view == text_view)
            return &he->tabs[i];
    }
    return NULL;
}

static void hex_sync_cur_tab(HexEditorGtk *he) {
    int page = gtk_notebook_get_current_page(GTK_NOTEBOOK(he->notebook));
    if (page >= 0 && page < he->n_tabs)
        he->cur_tab = &he->tabs[page];
}

/* Update the address/value entries to reflect the selected byte. */
static void hex_update_entries(HexEditorGtk *he, uint32_t addr, uint8_t val) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%04X", addr);
    gtk_entry_set_text(GTK_ENTRY(he->addr_entry), buf);
    snprintf(buf, sizeof(buf), "%02X", val);
    gtk_entry_set_text(GTK_ENTRY(he->value_entry), buf);
}

/* The selected byte's value. */
static uint8_t hex_read_byte(const HexEditorGtk *he) {
    return he->cur_tab ? hex_read(&he->cur_tab->mem, he->selected_addr) : 0;
}

/* Select a byte: highlight it, update entries. */
static void hex_select_byte(HexEditorGtk *he, int line, int byte_idx, uint32_t addr) {
    he->selected_addr = addr;
    he->has_selection = true;
    if (he->cur_tab) {
        hex_tab_highlight_byte(he->cur_tab, line, byte_idx);
        hex_tab_place_cursor(he->cur_tab, line, byte_idx, he->edit_nibble);
    }
    hex_update_entries(he, addr, hex_read_byte(he));

    gtk_widget_set_sensitive(he->write_btn,
                             he->cur_tab && !he->cur_tab->mem.read_only);

    char status[64];
    snprintf(status, sizeof(status), "Selected $%04X", addr);
    gtk_label_set_text(GTK_LABEL(he->status_label), status);
}

/* ── Tab switching ───────────────────────────────────────────────────────── */

static void hex_update_cur_tab(HexEditorGtk *he) {
    int page = gtk_notebook_get_current_page(GTK_NOTEBOOK(he->notebook));
    if (page < 0 || page >= he->n_tabs) {
        he->cur_tab = NULL;
        return;
    }
    he->cur_tab  = &he->tabs[page];
    he->has_selection = false;
    he->edit_nibble = 0;
    gtk_widget_set_sensitive(he->write_btn,
                             he->cur_tab && !he->cur_tab->mem.read_only);
    gtk_label_set_text(GTK_LABEL(he->status_label), "");
}

void hex_editor_gtk_set_region(HexEditorGtk *he, int index, uint8_t *data, size_t size,
                                bool read_only) {
    if (!he || index < 0 || index >= he->n_tabs) return;
    HexEditorTab *tab = &he->tabs[index];
    tab->mem.data = data;
    tab->mem.size = size;
    tab->mem.read_only = read_only;
    if (he->cur_tab == tab) hex_update_cur_tab(he);   /* selection, Write button */
    if (he->visible) hex_tab_rebuild(tab);            /* else show() rebuilds every tab */
}

/* ── Callbacks ───────────────────────────────────────────────────────────── */

static gboolean on_text_click(GtkWidget *w, GdkEventButton *ev, gpointer ud) {
    HexEditorGtk *he = ud;
    HexEditorTab *tab = hex_tab_for_text_view(he, w);
    if (!tab || !tab->buf) return FALSE;
    he->cur_tab = tab;

    /* Convert window coords to buffer position */
    gint bx, by;
    gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(w),
        GTK_TEXT_WINDOW_WIDGET, (gint)ev->x, (gint)ev->y, &bx, &by);

    GtkTextIter iter;
    gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(w), &iter, bx, by);

    int byte_idx, nibble;
    uint32_t addr;
    int line = gtk_text_iter_get_line(&iter);

    if (hex_tab_byte_at_pos(tab, gtk_text_iter_get_offset(&iter),
                            &byte_idx, &nibble, &addr)) {
        he->edit_nibble = nibble;
        hex_select_byte(he, line, byte_idx, addr);
        gtk_widget_grab_focus(tab->text_view);
        return TRUE;
    }

    return FALSE;
}

static void on_page_switched(GtkNotebook *nb, GtkWidget *page, guint page_num,
                              gpointer ud) {
    (void)nb; (void)page; (void)page_num;
    HexEditorGtk *he = ud;
    hex_update_cur_tab(he);
}

static void on_write_clicked(GtkButton *btn, gpointer ud) {
    (void)btn;
    HexEditorGtk *he = ud;
    hex_sync_cur_tab(he);
    if (!he->has_selection || !he->cur_tab || he->cur_tab->mem.read_only) return;

    uint8_t val;
    if (!hex_parse_value(gtk_entry_get_text(GTK_ENTRY(he->value_entry)), &val)) {
        gtk_label_set_text(GTK_LABEL(he->status_label), "Invalid hex value");
        return;
    }

    if (hex_write(&he->cur_tab->mem, he->selected_addr, val)) {
        char status[64];
        snprintf(status, sizeof(status), "Wrote $%02X to $%04X", val, he->selected_addr);
        gtk_label_set_text(GTK_LABEL(he->status_label), status);

        /* In-place update so scroll is preserved */
        hex_tab_update(he->cur_tab);

        /* Re-select the byte */
        int line = hex_line_of(&he->cur_tab->mem, he->selected_addr);
        int bi   = hex_byte_of(&he->cur_tab->mem, he->selected_addr);
        hex_tab_highlight_byte(he->cur_tab, line, bi);
        hex_tab_place_cursor(he->cur_tab, line, bi, he->edit_nibble);
    }
}

static void on_value_activate(GtkEntry *entry, gpointer ud) {
    (void)entry;
    on_write_clicked(NULL, ud);
}

static void on_goto_activate(GtkEntry *entry, gpointer ud) {
    HexEditorGtk *he = ud;
    hex_sync_cur_tab(he);
    uint32_t addr;
    char msg[64];
    if (!he->cur_tab) {
        gtk_label_set_text(GTK_LABEL(he->status_label), "No data to navigate");
        return;
    }
    if (!hex_parse_goto(&he->cur_tab->mem, gtk_entry_get_text(entry), &addr, msg, sizeof msg)) {
        gtk_label_set_text(GTK_LABEL(he->status_label), msg);
        return;
    }

    int line = hex_line_of(&he->cur_tab->mem, addr);
    int bi   = hex_byte_of(&he->cur_tab->mem, addr);

    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_line_offset(he->cur_tab->buf, &iter, line,
                                            hex_byte_col(bi));
    gtk_text_buffer_place_cursor(he->cur_tab->buf, &iter);
    gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(he->cur_tab->text_view),
                                  &iter, 0.0, FALSE, 0.0, 0.0);

    he->edit_nibble = 0;
    hex_select_byte(he, line, bi, addr);
}

/* Move the selection by `delta` bytes if the result stays in range. */
static void hex_move_selection(HexEditorGtk *he, int32_t delta, bool scroll) {
    uint32_t new_addr;
    if (!hex_step(&he->cur_tab->mem, he->selected_addr, delta, &new_addr)) return;

    int line = hex_line_of(&he->cur_tab->mem, new_addr);
    hex_select_byte(he, line, hex_byte_of(&he->cur_tab->mem, new_addr), new_addr);

    if (scroll) {
        GtkTextIter iter;
        gtk_text_buffer_get_iter_at_line(he->cur_tab->buf, &iter, line);
        gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(he->cur_tab->text_view),
                                      &iter, 0.0, FALSE, 0.0, 0.0);
    }
}

static void hex_move_cursor_digit(HexEditorGtk *he, int32_t delta) {
    uint32_t new_addr;
    int nibble;
    if (!hex_step_digit(&he->cur_tab->mem, he->selected_addr, he->edit_nibble, delta,
                        &new_addr, &nibble)) return;
    he->edit_nibble = nibble;
    hex_move_selection(he, (int32_t)(new_addr - he->selected_addr), false);
}

static void hex_edit_selected_nibble(HexEditorGtk *he, int nibble_val) {
    if (!he->cur_tab || !he->cur_tab->mem.data)
        return;
    if (he->cur_tab->mem.read_only) {
        gtk_label_set_text(GTK_LABEL(he->status_label), "Read-only memory");
        return;
    }

    uint8_t new_val = hex_set_nibble(hex_read_byte(he), he->edit_nibble, nibble_val);
    if (!hex_write(&he->cur_tab->mem, he->selected_addr, new_val))
        return;

    uint32_t written_addr = he->selected_addr;
    uint32_t off = he->selected_addr - he->cur_tab->mem.base_addr;
    int line = (int)(off / HEX_LINE_BYTES);
    int bi   = (int)(off % HEX_LINE_BYTES);
    hex_tab_update(he->cur_tab);

    if (he->edit_nibble == 0) {
        he->edit_nibble = 1;
        hex_select_byte(he, line, bi, he->selected_addr);
    } else if (off + 1 < he->cur_tab->mem.size) {
        he->edit_nibble = 0;
        hex_move_selection(he, 1, true);
    } else {
        he->edit_nibble = 0;
        hex_select_byte(he, line, bi, he->selected_addr);
    }

    char status[64];
    snprintf(status, sizeof(status), "Wrote $%02X to $%04X", new_val, written_addr);
    gtk_label_set_text(GTK_LABEL(he->status_label), status);
}

static bool hex_key_should_edit(HexEditorGtk *he) {
    if (!he || !he->window || !he->cur_tab || !he->cur_tab->text_view)
        return false;

    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(he->window));
    if (focus && GTK_IS_ENTRY(focus))
        return false;
    return !focus || focus == he->cur_tab->text_view
           || gtk_widget_is_ancestor(focus, he->cur_tab->text_view);
}

static gboolean on_key_press(GtkWidget *w, GdkEventKey *ev, gpointer ud) {
    HexEditorGtk *he = ud;
    (void)w;

    if (!hex_key_should_edit(he))
        return FALSE;

    hex_sync_cur_tab(he);

    if (!he->has_selection || !he->cur_tab || !he->cur_tab->mem.data)
        return FALSE;

    int digit = hex_digit_value(gdk_keyval_to_unicode(ev->keyval));
    if (digit >= 0) {
        hex_edit_selected_nibble(he, digit);
        return TRUE;
    }

    switch (ev->keyval) {
    case GDK_KEY_Up:    hex_move_selection(he, -HEX_LINE_BYTES, true);  return TRUE;
    case GDK_KEY_Down:  hex_move_selection(he,  HEX_LINE_BYTES, true);  return TRUE;
    case GDK_KEY_Left:  hex_move_cursor_digit(he, -1);                  return TRUE;
    case GDK_KEY_Right: hex_move_cursor_digit(he,  1);                  return TRUE;
    case GDK_KEY_BackSpace: hex_move_cursor_digit(he, -1);              return TRUE;
    default:            return FALSE;
    }
}

static gboolean on_value_key_press(GtkWidget *w, GdkEventKey *ev, gpointer ud) {
    (void)w;

    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
        on_write_clicked(NULL, ud);
        return TRUE;
    }

    /* Filter: only allow hex digits and control keys */
    if ((ev->keyval >= '0' && ev->keyval <= '9') ||
        (ev->keyval >= 'a' && ev->keyval <= 'f') ||
        (ev->keyval >= 'A' && ev->keyval <= 'F') ||
        ev->keyval == GDK_KEY_BackSpace || ev->keyval == GDK_KEY_Delete ||
        ev->keyval == GDK_KEY_Left || ev->keyval == GDK_KEY_Right ||
        ev->keyval == GDK_KEY_Home || ev->keyval == GDK_KEY_End ||
        ev->keyval == GDK_KEY_Tab ||
        (ev->state & GDK_CONTROL_MASK)) {
        return FALSE;  /* let GTK handle it */
    }
    return TRUE;  /* block non-hex keys */
}

static gboolean on_window_delete(GtkWidget *w, GdkEvent *ev, gpointer ud) {
    (void)w; (void)ev;
    HexEditorGtk *he = ud;
    hex_editor_gtk_hide(he);
    return TRUE;
}

/* ── Tab setup ───────────────────────────────────────────────────────────── */

static GtkWidget *hex_create_tab_view(HexEditorGtk *he, HexEditorTab *tab) {
    tab->scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tab->scrolled),
        GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);

    tab->text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(tab->text_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tab->text_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tab->text_view), GTK_WRAP_NONE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(tab->text_view), TRUE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tab->text_view), 4);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tab->text_view), 4);
    gtk_widget_set_can_focus(tab->text_view, TRUE);

    tab->buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab->text_view));
    tab->hl_tag = gtk_text_buffer_create_tag(tab->buf, "highlight",
        "background", "#FFFF00", "foreground", "#000000", NULL);
    tab->cursor_tag = gtk_text_buffer_create_tag(tab->buf, "cursor",
        "background", "#000000", "foreground", "#FFFFFF", NULL);

    gtk_container_add(GTK_CONTAINER(tab->scrolled), tab->text_view);

    g_signal_connect(tab->text_view, "button-press-event",
                     G_CALLBACK(on_text_click), he);
    g_signal_connect(tab->text_view, "key-press-event",
                     G_CALLBACK(on_key_press), he);

    gtk_widget_add_events(tab->text_view,
        GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK);

    return tab->scrolled;
}

/* Initialize one tab's data source, build its view, rebuild its contents,
 * and append it to the notebook. */
static void hex_editor_add_tab(HexEditorGtk *he, const HexRegion *region) {
    if (he->n_tabs >= HEX_MAX_TABS) return;
    HexEditorTab *tab = &he->tabs[he->n_tabs++];
    *tab = (HexEditorTab){ .mem = *region };
    hex_create_tab_view(he, tab);
    /* Don't populate the buffer here - hex_editor_gtk_show() rebuilds all tabs
     * on first display; building large regions now would queue thousands of
     * GTK repaint events that starve the GL renderer before it's ready. */
    gtk_notebook_append_page(GTK_NOTEBOOK(he->notebook), tab->scrolled,
                              gtk_label_new(tab->mem.label));
}

/* ── Public API ──────────────────────────────────────────────────────────── */

HexEditorGtk *hex_editor_gtk_create(const HexRegion *regions, int n_regions) {
    if (!regions || n_regions <= 0 || n_regions > HEX_MAX_TABS) return NULL;

    if (!gtk_init_check(NULL, NULL)) return NULL;

    HexEditorGtk *he = calloc(1, sizeof(*he));
    if (!he) return NULL;

    /* ── Window ── */
    he->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    char title[200];
    gemu_window_title(title, sizeof(title), "Hex Editor", false);
    gtk_window_set_title(GTK_WINDOW(he->window), title);
    gtk_window_set_default_size(GTK_WINDOW(he->window), 660, 520);
    g_signal_connect(he->window, "delete-event",
                     G_CALLBACK(on_window_delete), he);
    g_signal_connect(he->window, "key-press-event",
                     G_CALLBACK(on_key_press), he);

    /* ── Main vertical box ── */
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_add(GTK_CONTAINER(he->window), vbox);

    /* ── Notebook (tabs) ── */
    he->notebook = gtk_notebook_new();
    g_signal_connect(he->notebook, "switch-page",
                     G_CALLBACK(on_page_switched), he);
    gtk_box_pack_start(GTK_BOX(vbox), he->notebook, TRUE, TRUE, 0);

    for (int i = 0; i < n_regions; i++)
        hex_editor_add_tab(he, &regions[i]);

    /* ── Bottom control bar ── */
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(vbox), hbox, FALSE, FALSE, 4);

    /* Goto */
    GtkWidget *goto_label = gtk_label_new("Goto:");
    gtk_box_pack_start(GTK_BOX(hbox), goto_label, FALSE, FALSE, 0);
    he->goto_entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(he->goto_entry), 6);
    gtk_entry_set_placeholder_text(GTK_ENTRY(he->goto_entry), "hex addr");
    g_signal_connect(he->goto_entry, "activate",
                     G_CALLBACK(on_goto_activate), he);
    gtk_box_pack_start(GTK_BOX(hbox), he->goto_entry, FALSE, FALSE, 0);

    /* Separator */
    gtk_box_pack_start(GTK_BOX(hbox),
        gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 4);

    /* Address */
    GtkWidget *addr_label = gtk_label_new("Addr:");
    gtk_box_pack_start(GTK_BOX(hbox), addr_label, FALSE, FALSE, 0);
    he->addr_entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(he->addr_entry), 6);
    gtk_editable_set_editable(GTK_EDITABLE(he->addr_entry), FALSE);
    gtk_box_pack_start(GTK_BOX(hbox), he->addr_entry, FALSE, FALSE, 0);

    /* Value */
    GtkWidget *val_label = gtk_label_new("Value:");
    gtk_box_pack_start(GTK_BOX(hbox), val_label, FALSE, FALSE, 0);
    he->value_entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(he->value_entry), 4);
    gtk_entry_set_placeholder_text(GTK_ENTRY(he->value_entry), "00");
    gtk_entry_set_max_length(GTK_ENTRY(he->value_entry), 2);
    g_signal_connect(he->value_entry, "activate",
                     G_CALLBACK(on_value_activate), he);
    g_signal_connect(he->value_entry, "key-press-event",
                     G_CALLBACK(on_value_key_press), he);
    gtk_box_pack_start(GTK_BOX(hbox), he->value_entry, FALSE, FALSE, 0);

    /* Write button */
    he->write_btn = gtk_button_new_with_label("Write");
    gtk_widget_set_sensitive(he->write_btn, FALSE);
    g_signal_connect(he->write_btn, "clicked",
                     G_CALLBACK(on_write_clicked), he);
    gtk_box_pack_start(GTK_BOX(hbox), he->write_btn, FALSE, FALSE, 0);

    /* Spacer */
    gtk_box_pack_start(GTK_BOX(hbox), gtk_label_new(""), TRUE, TRUE, 0);

    /* Status label */
    he->status_label = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(hbox), he->status_label, FALSE, FALSE, 0);

    hex_update_cur_tab(he);

    return he;
}

void hex_editor_gtk_destroy(HexEditorGtk *he) {
    if (!he) return;
    if (he->window)
        gtk_widget_destroy(he->window);
    free(he);
}

void hex_editor_gtk_show(HexEditorGtk *he) {
    if (!he || he->visible) return;
    he->visible = true;

    /* Rebuild all tabs with fresh data, preserving scroll positions */
    for (int i = 0; i < he->n_tabs; i++) {
        if (!he->tabs[i].mem.data) continue;
        GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(
            GTK_SCROLLED_WINDOW(he->tabs[i].scrolled));
        double saved = vadj ? gtk_adjustment_get_value(vadj) : 0.0;
        hex_tab_rebuild(&he->tabs[i]);
        if (vadj) gtk_adjustment_set_value(vadj, saved);
    }

    gtk_widget_show_all(he->window);
    gtk_window_present(GTK_WINDOW(he->window));
}

void hex_editor_gtk_hide(HexEditorGtk *he) {
    if (!he || !he->visible) return;
    he->visible = false;
    gtk_widget_hide(he->window);
}

bool hex_editor_gtk_is_visible(const HexEditorGtk *he) {
    return he && he->visible;
}

void hex_editor_gtk_refresh(HexEditorGtk *he) {
    if (!he || !he->visible) return;

    /* Throttle: rebuild only every 4th frame (~15 Hz) to keep overhead low
     * while still showing live memory changes. */
    he->refresh_skip = (he->refresh_skip + 1) & 3;
    if (he->refresh_skip != 0) {
        /* On skip frames, just restore the selection highlight if any. */
        if (he->has_selection && he->cur_tab) {
            HexEditorTab *sel_tab = he->cur_tab;
            uint32_t off = he->selected_addr - sel_tab->mem.base_addr;
            if (off < sel_tab->mem.size) {
                int line = (int)(off / HEX_LINE_BYTES);
                int bi   = (int)(off % HEX_LINE_BYTES);
                hex_tab_highlight_byte(sel_tab, line, bi);
                hex_tab_place_cursor(sel_tab, line, bi, he->edit_nibble);
            }
        }
        return;
    }

    /* Rebuild all non-read-only tabs with fresh data via in-place line
     * updates - scroll position is naturally preserved because only
     * changed lines are replaced. */
    for (int i = 0; i < he->n_tabs; i++) {
        HexEditorTab *tab = &he->tabs[i];
        if (!tab->mem.data || tab->mem.read_only) continue;
        hex_tab_update(tab);
    }

    /* Restore selection highlight on the active tab */
    if (he->has_selection && he->cur_tab) {
        HexEditorTab *sel_tab = he->cur_tab;
        uint32_t off = he->selected_addr - sel_tab->mem.base_addr;
        if (off < sel_tab->mem.size) {
            int line = (int)(off / HEX_LINE_BYTES);
            int bi   = (int)(off % HEX_LINE_BYTES);
            hex_tab_highlight_byte(sel_tab, line, bi);
            hex_tab_place_cursor(sel_tab, line, bi, he->edit_nibble);
        }
    }
}

#endif /* GEMU_GTK */
