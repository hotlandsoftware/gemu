#include "gemu/menu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

GemuMenu *gemu_menu_new(const char *title) {
    GemuMenu *m = calloc(1, sizeof(*m));
    if (m) snprintf(m->title, sizeof(m->title), "%s", title ? title : "");
    return m;
}

void gemu_menu_free(GemuMenu *m) {
    if (!m) return;
    for (int i = 0; i < m->n; i++) gemu_menu_free(m->items[i].submenu);
    free(m->items);
    free(m);
}

GemuMenuItem *gemu_menu_add(GemuMenu *m, GemuMenuItemType type, const char *label,
                            void (*activate)(void *ud, int arg), void *ud, int arg) {
    if (!m) return NULL;
    if (m->n == m->cap) {
        int cap = m->cap ? m->cap * 2 : 8;
        GemuMenuItem *items = realloc(m->items, (size_t)cap * sizeof(*items));
        if (!items) return NULL;
        m->items = items;
        m->cap = cap;
    }
    GemuMenuItem *it = &m->items[m->n++];
    memset(it, 0, sizeof(*it));
    it->type = type;
    snprintf(it->label, sizeof(it->label), "%s", label ? label : "");
    it->activate = activate;
    it->ud = ud;
    it->arg = arg;
    return it;
}

void gemu_menu_add_separator(GemuMenu *m) {
    gemu_menu_add(m, GEMU_MENU_SEPARATOR, "", NULL, NULL, 0);
}

GemuMenu *gemu_menu_add_submenu(GemuMenu *m, const char *label) {
    GemuMenuItem *it = gemu_menu_add(m, GEMU_MENU_SUBMENU, label, NULL, NULL, 0);
    if (!it) return NULL;
    it->submenu = gemu_menu_new(label);
    return it->submenu;
}

/* Byte offset of UTF-8 character number `n` in s (or its end). */
static size_t utf8_offset(const char *s, size_t len, size_t n) {
    size_t i = 0;
    while (i < len && n) {
        i++;
        while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
        n--;
    }
    return i;
}

static size_t utf8_count(const char *s, size_t len) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

/* The first `head` and last `tail` characters of s with "..." between. */
static void ellipsize_to(const char *s, size_t len, size_t chars, size_t keep,
                         char *out, size_t out_size) {
    size_t head = (keep * 2 + 2) / 3, tail = keep - head;   /* more of the start */
    size_t hb = utf8_offset(s, len, head), tb = utf8_offset(s, len, chars - tail);
    snprintf(out, out_size, "%.*s...%s", (int)hb, s, s + tb);
}

void gemu_menu_ellipsize(const char *label, char *out, size_t out_size,
                         bool (*fits)(const char *text, void *ud), void *ud) {
    if (!out || !out_size) return;
    snprintf(out, out_size, "%s", label ? label : "");
    if (!label || !fits || fits(label, ud)) return;
    size_t len = strlen(label), chars = utf8_count(label, len);
    if (chars <= 4) return;
    /* the most characters kept (beside the "...") that still fit */
    size_t lo = 1, hi = chars - 1, best = 1;
    while (lo <= hi) {
        size_t mid = (lo + hi) / 2;
        ellipsize_to(label, len, chars, mid, out, out_size);
        if (fits(out, ud)) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    ellipsize_to(label, len, chars, best, out, out_size);
}

bool gemu_menu_item_enabled(const GemuMenuItem *it) {
    if (!it || it->type == GEMU_MENU_SEPARATOR) return false;
    if (it->type == GEMU_MENU_SUBMENU) return it->submenu && it->submenu->n > 0;
    return !it->enabled || it->enabled(it->ud, it->arg);
}

bool gemu_menu_item_checked(const GemuMenuItem *it) {
    return it && it->checked && it->checked(it->ud, it->arg);
}

void gemu_menu_item_activate(const GemuMenuItem *it) {
    if (it && it->activate && gemu_menu_item_enabled(it)) it->activate(it->ud, it->arg);
}
