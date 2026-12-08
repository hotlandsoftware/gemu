/*
 * gemu_menubar_win32.c - the window menu model (gemu/menu.h) as a native Win32 menu
 * bar.  See gemu_menubar_win32.h; gtk_menu.c and gemu_menubar_sdl.c are the GTK and SDL ones.
 */
#include "gemu_menubar_win32.h"
#include "gemu/video_win32.h"   /* gemu_win32_utf16 */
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

/* "label<TAB>shortcut", with '&' doubled so Windows shows it rather than
 * taking it for a mnemonic (file names in the Blocks menu can have one). */
static void item_text(const GemuMenuItem *it, wchar_t *out, int n) {
    char text[256];
    size_t o = 0;
    for (const char *p = it->label; *p && o + 2 < sizeof(text); p++) {
        if (*p == '&') text[o++] = '&';
        text[o++] = *p;
    }
    text[o] = 0;
    if (it->shortcut[0])
        snprintf(text + o, sizeof(text) - o, "\t%s", it->shortcut);
    gemu_win32_utf16(text, out, n);
}

static void populate(GemuMenubarWin32 *mb, HMENU menu, const GemuMenu *m) {
    for (int i = 0; i < m->n; i++) {
        const GemuMenuItem *it = &m->items[i];
        wchar_t text[256];
        if (it->type == GEMU_MENU_SEPARATOR) {
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            continue;
        }
        item_text(it, text, 256);
        if (it->type == GEMU_MENU_SUBMENU) {
            HMENU sub = CreatePopupMenu();
            if (it->submenu) populate(mb, sub, it->submenu);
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
        populate(mb, popup, it->submenu);
        wchar_t text[256];
        item_text(it, text, 256);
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
            populate(mb, popup, it->submenu);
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
