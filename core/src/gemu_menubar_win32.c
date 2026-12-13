/*
 * gemu_menubar_win32.c - the window menu model (gemu/menu.h) as a native Win32 menu
 * bar.  See gemu_menubar_win32.h; gtk_menu.c and gemu_menubar_sdl.c are the GTK and SDL ones.
 */
#include "gemu_menubar_win32.h"
#include "gemu/video_win32.h"   /* gemu_win32_utf16 */
#include "gemu/win32_compat.h"   /* GetMenuItemRect, GetSystemMetrics on NT 3.1 */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#define CMD_FIRST  0x1000          /* menu command ids start here */
#define MAX_TOPS   16

/* Copied out of the model so the model can be freed right after building. */
typedef struct {
    void (*activate)(void *ud, int arg);
    void  *ud;
    int    arg;
} ItemCb;

struct GemuMenubarWin32 {
    HWND       hwnd;
    GemuMenu *(*build)(void *ud);
    void      *ud;
    HMENU      bar;
    HMENU      tops[MAX_TOPS];     /* the drop-down of each top-level title */
    char       top_labels[MAX_TOPS][96];
    int        n_tops;
    char       titles[512];        /* top-level titles currently shown, '\n'-separated */
    ItemCb    *cmds;               /* command id - CMD_FIRST -> its item */
    int        n_cmds, cap_cmds;
};

static UINT add_cmd(GemuMenubarWin32 *mb, const GemuMenuItem *it) {
    if (mb->n_cmds == mb->cap_cmds) {
        int cap = mb->cap_cmds ? mb->cap_cmds * 2 : 64;
        ItemCb *c = realloc(mb->cmds, (size_t)cap * sizeof(*c));
        if (!c) return 0;
        mb->cmds = c;
        mb->cap_cmds = cap;
    }
    mb->cmds[mb->n_cmds] = (ItemCb){ it->activate, it->ud, it->arg };
    return CMD_FIRST + (UINT)mb->n_cmds++;
}

/* ── Long labels ─────────────────────────────────────────────────────────
 * A drop-down and the submenus it opens (a long file name's "Change..." and
 * "Eject") fit in the window: a label longer than the room left loses its
 * middle to "..." (gemu_menu_ellipsize), as in the SDL and GTK menus.
 * Measured in the menu font; SystemParametersInfoA and GetTextExtentPoint32W
 * are both on Windows 95 and NT 4.  Before 4.0 there is no menu font to ask
 * for (SPI_GETNONCLIENTMETRICS came in 4.0): the DC's own font stands in. */

typedef struct {
    HDC   dc;
    HFONT font, old;
    int   chrome;      /* an item's width beside its text: check, arrow, margins */
    int   win_w;       /* the window's width right of the drop-down's left edge */
    int   room;        /* this level's room for a label (0: no limit) */
} Measure;

/* For the drop-down of the bar's title number `top` (-1: not known yet). */
static void measure_begin(const GemuMenubarWin32 *mb, Measure *ms, int top) {
    memset(ms, 0, sizeof(*ms));
    RECT rc, title;
    if (!GetWindowRect(mb->hwnd, &rc)) return;
    ms->win_w = rc.right - rc.left;
    /* it opens under its title, not at the window's left edge */
    if (top >= 0 && mb->bar && GetMenuItemRect(mb->hwnd, mb->bar, (UINT)top, &title) &&
        title.left > rc.left)
        ms->win_w -= title.left - rc.left;
    ms->dc = GetDC(NULL);
    if (!ms->dc) return;
    /* the size before Vista's iPaddedBorderWidth: what every Windows takes */
    NONCLIENTMETRICSA ncm = { .cbSize = offsetof(NONCLIENTMETRICSA, lfMessageFont) +
                                        sizeof(LOGFONTA) };
    if (gemu_win_at_least(4, 0) &&
        SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, ncm.cbSize, &ncm, 0))
        ms->font = CreateFontIndirectA(&ncm.lfMenuFont);
    if (ms->font) ms->old = SelectObject(ms->dc, ms->font);
    ms->chrome = 2 * GetSystemMetrics(SM_CXMENUCHECK) + 16;
}

static void measure_end(Measure *ms) {
    if (ms->old) SelectObject(ms->dc, ms->old);
    if (ms->font) DeleteObject(ms->font);
    if (ms->dc) ReleaseDC(NULL, ms->dc);
}

static int text_px(const Measure *ms, const char *s) {
    wchar_t w[256];
    gemu_win32_utf16(s, w, 256);
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32W(ms->dc, w, lstrlenW(w), &sz);
    return sz.cx;
}

static bool label_fits(const char *s, void *ud) {
    const Measure *ms = ud;
    return text_px(ms, s) <= ms->room;
}

/* How wide a drop-down of m wants to be. */
static int menu_px(const Measure *ms, const GemuMenu *m) {
    int label = 0, shortcut = 0;
    for (int i = 0; i < m->n; i++) {
        int lw = text_px(ms, m->items[i].label), sw = text_px(ms, m->items[i].shortcut);
        if (lw > label) label = lw;
        if (sw > shortcut) shortcut = sw;
    }
    return label + (shortcut ? shortcut + 16 : 0) + ms->chrome;
}

/* The room for m's labels: the window, less the widest submenu it opens. */
static int label_room(const Measure *ms, const GemuMenu *m) {
    if (!ms || !ms->dc || ms->win_w <= 0) return 0;
    int child = 0, shortcut = 0;
    for (int i = 0; i < m->n; i++) {
        int sw = text_px(ms, m->items[i].shortcut);
        if (sw > shortcut) shortcut = sw;
        if (m->items[i].type == GEMU_MENU_SUBMENU && m->items[i].submenu) {
            int w = menu_px(ms, m->items[i].submenu);
            if (w > child) child = w;
        }
    }
    int own = ms->chrome + (shortcut ? shortcut + 16 : 0);
    int room = ms->win_w - child - own;
    /* a narrow window: labels of up to 28 characters stay whole */
    int least = text_px(ms, "nnnnnnnnnnnnnnnnnnnnnnnnnnnn");
    return room > least ? room : least;
}

/* "label<TAB>shortcut", with '&' doubled so Windows shows it rather than
 * taking it for a mnemonic (file names in the Blocks menu can have one);
 * the label shortened to the level's room (ms: none for the bar's titles). */
static void item_text(const GemuMenuItem *it, const Measure *ms, wchar_t *out, int n) {
    char text[256], shown[sizeof(it->label)];
    if (ms && ms->room > 0)
        gemu_menu_ellipsize(it->label, shown, sizeof(shown), label_fits, (void *)ms);
    else
        snprintf(shown, sizeof(shown), "%s", it->label);
    size_t o = 0;
    for (const char *p = shown; *p && o + 2 < sizeof(text); p++) {
        if (*p == '&') text[o++] = '&';
        text[o++] = *p;
    }
    text[o] = 0;
    if (it->shortcut[0])
        snprintf(text + o, sizeof(text) - o, "\t%s", it->shortcut);
    gemu_win32_utf16(text, out, n);
}

static void populate(GemuMenubarWin32 *mb, HMENU menu, const GemuMenu *m, Measure *ms) {
    int room = ms ? label_room(ms, m) : 0;
    for (int i = 0; i < m->n; i++) {
        if (ms) ms->room = room;     /* a submenu's populate set its own */
        const GemuMenuItem *it = &m->items[i];
        wchar_t text[256];
        if (it->type == GEMU_MENU_SEPARATOR) {
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            continue;
        }
        item_text(it, ms, text, 256);
        if (it->type == GEMU_MENU_SUBMENU) {
            HMENU sub = CreatePopupMenu();
            if (it->submenu) populate(mb, sub, it->submenu, ms);
            AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)sub, text);
            continue;
        }
        /* NT 4's MENUITEMINFO (no hbmpItem) and its MIIM_TYPE: every
         * Windows takes them.  The 2000 flags (MIIM_FTYPE | MIIM_STRING)
         * are ignored for an .exe that says it's for NT 4 (gemu-nosse.exe),
         * which left its menus' items with no text. */
        MENUITEMINFOW mi = { .cbSize = offsetof(MENUITEMINFOW, hbmpItem) };
        mi.fMask      = MIIM_ID | MIIM_STATE | MIIM_TYPE;
        mi.fType      = MFT_STRING | (it->type == GEMU_MENU_RADIO ? MFT_RADIOCHECK : 0);
        mi.fState     = (gemu_menu_item_enabled(it) ? MFS_ENABLED : MFS_GRAYED) |
                        ((it->type == GEMU_MENU_CHECK || it->type == GEMU_MENU_RADIO) &&
                         gemu_menu_item_checked(it) ? MFS_CHECKED : 0);
        mi.wID        = it->activate ? add_cmd(mb, it) : 0;
        mi.dwTypeData = text;
        InsertMenuItemW(menu, (UINT)GetMenuItemCount(menu), TRUE, &mi);
    }
}

static void clear(HMENU menu) {
    /* DeleteMenu also destroys the submenus of the items it removes. */
    while (GetMenuItemCount(menu) > 0)
        DeleteMenu(menu, 0, MF_BYPOSITION);
}

static void titles_of(const GemuMenu *model, char *out, size_t len) {
    out[0] = 0;
    for (int i = 0; i < model->n; i++) {
        size_t l = strlen(out);
        snprintf(out + l, len - l, "%s\n", model->items[i].label);
    }
}

static void rebuild_bar(GemuMenubarWin32 *mb, const GemuMenu *model) {
    HMENU old = mb->bar;
    mb->bar = CreateMenu();
    mb->n_tops = 0;
    mb->n_cmds = 0;
    for (int i = 0; i < model->n && mb->n_tops < MAX_TOPS; i++) {
        const GemuMenuItem *it = &model->items[i];
        if (it->type != GEMU_MENU_SUBMENU) continue;
        HMENU popup = CreatePopupMenu();
        Measure ms;
        measure_begin(mb, &ms, -1);    /* refilled as it opens, title placed */
        populate(mb, popup, it->submenu, &ms);
        measure_end(&ms);
        wchar_t text[256];
        item_text(it, NULL, text, 256);
        AppendMenuW(mb->bar, MF_POPUP | MF_STRING, (UINT_PTR)popup, text);
        mb->tops[mb->n_tops] = popup;
        snprintf(mb->top_labels[mb->n_tops], sizeof(mb->top_labels[0]), "%s", it->label);
        mb->n_tops++;
    }
    titles_of(model, mb->titles, sizeof(mb->titles));
    SetMenu(mb->hwnd, mb->bar);
    if (old) DestroyMenu(old);
    DrawMenuBar(mb->hwnd);
}

GemuMenubarWin32 *gemu_menubar_win32_new(HWND hwnd, GemuMenu *(*build)(void *ud), void *ud) {
    GemuMenubarWin32 *mb = calloc(1, sizeof(*mb));
    if (!mb) return NULL;
    mb->hwnd = hwnd;
    mb->build = build;
    mb->ud = ud;
    GemuMenu *model = build(ud);
    if (!model) { free(mb); return NULL; }
    rebuild_bar(mb, model);
    gemu_menu_free(model);
    return mb;
}

void gemu_menubar_win32_free(GemuMenubarWin32 *mb) {
    if (!mb) return;
    if (mb->bar) {
        if (IsWindow(mb->hwnd)) SetMenu(mb->hwnd, NULL);
        DestroyMenu(mb->bar);
    }
    free(mb->cmds);
    free(mb);
}

bool gemu_menubar_win32_refresh(GemuMenubarWin32 *mb) {
    if (!mb) return false;
    GemuMenu *model = mb->build(mb->ud);
    if (!model) return false;
    char titles[512];
    titles_of(model, titles, sizeof(titles));
    bool changed = strcmp(titles, mb->titles) != 0;
    if (changed) rebuild_bar(mb, model);
    gemu_menu_free(model);
    return changed;
}

bool gemu_menubar_win32_init_popup(GemuMenubarWin32 *mb, HMENU popup) {
    if (!mb) return false;
    int top = -1;
    for (int i = 0; i < mb->n_tops; i++)
        if (mb->tops[i] == popup) { top = i; break; }
    if (top < 0) return false;     /* a submenu: filled with its drop-down */
    GemuMenu *model = mb->build(mb->ud);
    if (!model) return true;
    /* Only one drop-down is open at a time, and each is refilled as it
     * opens, so the command table only needs this one's items. */
    mb->n_cmds = 0;
    clear(popup);
    for (int i = 0; i < model->n; i++) {
        const GemuMenuItem *it = &model->items[i];
        if (it->type == GEMU_MENU_SUBMENU && it->submenu &&
            strcmp(it->label, mb->top_labels[top]) == 0) {
            Measure ms;
            measure_begin(mb, &ms, top);
            populate(mb, popup, it->submenu, &ms);
            measure_end(&ms);
            break;
        }
    }
    gemu_menu_free(model);
    return true;
}

bool gemu_menubar_win32_command(GemuMenubarWin32 *mb, UINT id) {
    if (!mb || id < CMD_FIRST || id >= CMD_FIRST + (UINT)mb->n_cmds) return false;
    ItemCb cb = mb->cmds[id - CMD_FIRST];
    if (cb.activate) cb.activate(cb.ud, cb.arg);
    return true;
}
