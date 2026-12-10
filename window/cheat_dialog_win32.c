/*
 * Debug > Game Genie for the native Win32 window, -display win32 (see
 * cheat_dialog.h): a list view of the codes with on/off checkboxes, and
 * Name / Code / Address / Value / Compare boxes that encode and decode as
 * you type, with Add / Update / Delete - the window cheat_dialog_gtk.c
 * makes for GTK, in Win32 controls.  Enter adds a code, or updates the one
 * picked; Esc closes the window.
 */
#ifdef _WIN32
#include "cheat_dialog.h"
#include "gemu/gemu_display.h"
#include "gemu/win32_ui.h"
#include <stdio.h>
#include <string.h>

enum { ID_LIST = 100, ID_ADD, ID_UPDATE, ID_DELETE, ID_CLOSE, ID_STATUS, ID_FIELD };
enum { F_NAME, F_CODE, F_ADDR, F_VAL, F_CMP, N_FIELDS };

#define CLASS_NAME L"GemuCheatWindow"

typedef struct {
    CheatDialog base;
    NesCheats  *cheats;
    unsigned    seen_version;
    HWND        hwnd, list, status, label[N_FIELDS], field[N_FIELDS];
    HWND        b_add, b_update, b_delete, b_close;
    bool        syncing;        /* filling controls ourselves: no reactions */
} W32CheatDialog;

static void set_status(W32CheatDialog *d, const char *msg) {
    gemu_win32_set_text(d->status, msg);
}

static int selected(W32CheatDialog *d) { return gemu_win32_lv_selected(d->list); }

static void field_text(W32CheatDialog *d, int f, char *out, int n) {
    gemu_win32_get_text(d->field[f], out, n);
}

static void set_field(W32CheatDialog *d, int f, const char *text) {
    bool was = d->syncing;
    d->syncing = true;
    gemu_win32_set_text(d->field[f], text);
    d->syncing = was;
}

static void reload(W32CheatDialog *d) {
    NesCheats *c = d->cheats;
    int keep = selected(d);
    d->syncing = true;
    SendMessageW(d->list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(d->list, LVM_DELETEALLITEMS, 0, 0);
    for (int i = 0; i < c->n; i++) {
        uint16_t a; uint8_t v, k; bool h;
        char patch[48] = "";
        if (nes_gg_decode(c->list[i].code, &a, &v, &k, &h)) {
            if (h) snprintf(patch, sizeof(patch), "$%04X = $%02X if $%02X", a, v, k);
            else   snprintf(patch, sizeof(patch), "$%04X = $%02X", a, v);
        }
        gemu_win32_lv_set(d->list, i, 0, c->list[i].code, i);
        gemu_win32_lv_set(d->list, i, 1, c->list[i].name, 0);
        gemu_win32_lv_set(d->list, i, 2, patch, 0);
        LVITEMW it = { .stateMask = LVIS_STATEIMAGEMASK,
                       .state = INDEXTOSTATEIMAGEMASK(c->list[i].enabled ? 2 : 1) };
        SendMessageW(d->list, LVM_SETITEMSTATE, (WPARAM)i, (LPARAM)&it);
    }
    if (keep >= 0 && keep < c->n) gemu_win32_lv_select(d->list, keep);
    SendMessageW(d->list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(d->list, NULL, TRUE);
    d->syncing = false;
    d->seen_version = c->version;
}

/* Code typed: show what it patches. */
static void on_code_changed(W32CheatDialog *d) {
    char code[16];
    field_text(d, F_CODE, code, sizeof(code));
    uint16_t a; uint8_t v, k; bool h;
    if (!nes_gg_decode(code, &a, &v, &k, &h)) return;
    char buf[8];
    snprintf(buf, sizeof(buf), "%04X", a); set_field(d, F_ADDR, buf);
    snprintf(buf, sizeof(buf), "%02X", v); set_field(d, F_VAL, buf);
    if (h) snprintf(buf, sizeof(buf), "%02X", k); else buf[0] = '\0';
    set_field(d, F_CMP, buf);
}

/* Patch typed: show its code. */
static void on_patch_changed(W32CheatDialog *d) {
    char as[8], vs[8], cs[8];
    field_text(d, F_ADDR, as, sizeof(as));
    field_text(d, F_VAL, vs, sizeof(vs));
    field_text(d, F_CMP, cs, sizeof(cs));
    if (!*as || !*vs) return;
    unsigned long a = strtoul(as, NULL, 16), v = strtoul(vs, NULL, 16);
    if (a < 0x8000 || a > 0xFFFF) { set_status(d, "Game Genie codes patch $8000-$FFFF"); return; }
    char code[9];
    if (nes_gg_encode((uint16_t)a, (uint8_t)v, *cs ? (int)strtoul(cs, NULL, 16) : -1, code))
        set_field(d, F_CODE, code);
}

static void on_selection(W32CheatDialog *d) {
    int i = selected(d);
    if (i < 0 || i >= d->cheats->n) return;
    set_field(d, F_NAME, d->cheats->list[i].name);
    gemu_win32_set_text(d->field[F_CODE], d->cheats->list[i].code);   /* decodes */
}

static void clear_fields(W32CheatDialog *d) {
    for (int f = 0; f < N_FIELDS; f++) set_field(d, f, "");
}

/* The code to add/update: the Code box, or a code typed into Name. */
static bool code_to_use(W32CheatDialog *d) {
    char code[16], name[64];
    field_text(d, F_CODE, code, sizeof(code));
    if (*code) return true;
    field_text(d, F_NAME, name, sizeof(name));
    uint16_t a; uint8_t v, k; bool h;
    if (nes_gg_decode(name, &a, &v, &k, &h)) {
        snprintf(code, sizeof(code), "%s", name);
        for (char *p = code; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
        set_field(d, F_NAME, "");
        gemu_win32_set_text(d->field[F_CODE], code);   /* decodes */
        return true;
    }
    set_status(d, "Type a Game Genie code in the Code box");
    SetFocus(d->field[F_CODE]);
    return false;
}

static void on_add(W32CheatDialog *d) {
    char err[160], code[16], name[64];
    if (!code_to_use(d)) return;
    field_text(d, F_CODE, code, sizeof(code));
    field_text(d, F_NAME, name, sizeof(name));
    if (nes_cheats_add(d->cheats, code, name, true, err, sizeof(err))) {
        gemu_win32_lv_select(d->list, -1);
        reload(d);
        clear_fields(d);
        set_status(d, "Added and turned on");
        SetFocus(d->field[F_CODE]);
    } else {
        set_status(d, err);
    }
}

static void on_update(W32CheatDialog *d) {
    char err[160], code[16], name[64];
    if (!code_to_use(d)) return;
    field_text(d, F_CODE, code, sizeof(code));
    field_text(d, F_NAME, name, sizeof(name));
    if (nes_cheats_update(d->cheats, selected(d), code, name, err, sizeof(err))) {
        reload(d);
        set_status(d, "Updated");
    } else {
        set_status(d, err);
    }
}

static void on_delete(W32CheatDialog *d) {
    int i = selected(d);
    if (i < 0) { set_status(d, "Pick a code to delete"); return; }
    nes_cheats_remove(d->cheats, i);
    reload(d);
    clear_fields(d);
    set_status(d, "Deleted");
}

static void layout(W32CheatDialog *d) {
    RECT r;
    GetClientRect(d->hwnd, &r);
    int w = r.right, h = r.bottom, m = 8, row = 22, bh = 25;
    int bottom = row * 2 + bh + 18 + m * 4;
    MoveWindow(d->list, m, m, w - 2 * m, h - m - bottom, TRUE);
    int y = h - bottom + m;
    MoveWindow(d->label[F_NAME], m, y + 3, 56, row, TRUE);
    MoveWindow(d->field[F_NAME], m + 60, y, w - 2 * m - 60, row, TRUE);
    y += row + 6;
    static const int lw[N_FIELDS] = { 0, 36, 50, 36, 52 }, fw[N_FIELDS] = { 0, 84, 50, 34, 34 };
    int x = m;
    for (int f = F_CODE; f < N_FIELDS; f++) {
        MoveWindow(d->label[f], x, y + 3, lw[f], row, TRUE);
        x += lw[f] + 4;
        MoveWindow(d->field[f], x, y, fw[f], row, TRUE);
        x += fw[f] + 14;
    }
    y += row + 8;
    HWND left[] = { d->b_add, d->b_update, d->b_delete };
    for (int i = 0; i < 3; i++) MoveWindow(left[i], m + i * 84, y, 78, bh, TRUE);
    MoveWindow(d->b_close, w - m - 78, y, 78, bh, TRUE);
    MoveWindow(d->status, m, y + bh + 6, w - 2 * m, 18, TRUE);
}

static void w32_hide(CheatDialog *base) {
    ShowWindow(((W32CheatDialog *)base)->hwnd, SW_HIDE);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    W32CheatDialog *d = (W32CheatDialog *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!d) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        layout(d);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 440;
        mm->ptMinTrackSize.y = 300;
        return 0;
    }
    case WM_CLOSE:
        w32_hide(&d->base);
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (code == EN_CHANGE) {
            if (!d->syncing && id == ID_FIELD + F_CODE) on_code_changed(d);
            else if (!d->syncing && id >= ID_FIELD + F_ADDR && id < ID_FIELD + N_FIELDS) on_patch_changed(d);
            return 0;
        }
        switch (id) {
        case ID_ADD:    on_add(d);    return 0;
        case ID_UPDATE: on_update(d); return 0;
        case ID_DELETE: on_delete(d); return 0;
        case IDOK:                    /* Enter */
            if (selected(d) >= 0) on_update(d);
            else on_add(d);
            return 0;
        case ID_CLOSE: case IDCANCEL: /* Esc */
            w32_hide(&d->base);
            return 0;
        }
        break;
    }
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (nm->idFrom != ID_LIST || nm->code != LVN_ITEMCHANGED || d->syncing) break;
        NMLISTVIEW *lv = (NMLISTVIEW *)lp;
        if (lv->iItem < 0 || !(lv->uChanged & LVIF_STATE)) break;
        if ((lv->uNewState ^ lv->uOldState) & LVIS_STATEIMAGEMASK) {
            bool on = ((lv->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2;
            if (lv->iItem < d->cheats->n && on != d->cheats->list[lv->iItem].enabled)
                nes_cheats_set_enabled(d->cheats, lv->iItem, on);   /* refresh() reloads */
        }
        if ((lv->uNewState & LVIS_SELECTED) && !(lv->uOldState & LVIS_SELECTED))
            on_selection(d);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void w32_show(CheatDialog *base) {
    W32CheatDialog *d = (W32CheatDialog *)base;
    reload(d);
    gemu_win32_present(d->hwnd);
    SetFocus(d->field[F_CODE]);
}

static bool w32_visible(const CheatDialog *base) {
    return IsWindowVisible(((const W32CheatDialog *)base)->hwnd) != 0;
}

static void w32_refresh(CheatDialog *base) {
    W32CheatDialog *d = (W32CheatDialog *)base;
    if (w32_visible(base) && d->seen_version != d->cheats->version) reload(d);  /* monitor edits */
}

static void w32_destroy(CheatDialog *base) {
    W32CheatDialog *d = (W32CheatDialog *)base;
    if (!d) return;
    gemu_win32_dialog_remove(d->hwnd);
    SetWindowLongPtrW(d->hwnd, GWLP_USERDATA, 0);
    DestroyWindow(d->hwnd);
    free(d);
}

CheatDialog *cheat_dialog_win32_create(NesCheats *cheats) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    if (!InitCommonControlsEx(&icc)) {          /* NT 3.5: no Game Genie item */
        gemu_needs_comctl32(NULL, "The Game Genie window", false);
        return NULL;
    }
    static bool registered;
    if (!registered) {
        WNDCLASSW wc = {
            .lpfnWndProc = wndproc, .hInstance = inst, .lpszClassName = CLASS_NAME,
            .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
            .hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)),
            .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
        };
        registered = RegisterClassW(&wc) != 0;
        if (!registered) return NULL;
    }
    W32CheatDialog *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->base = (CheatDialog){ w32_show, w32_hide, w32_visible, w32_refresh, w32_destroy };
    d->cheats = cheats;

    char title[200];
    gemu_window_title(title, sizeof(title), "Game Genie", false);
    wchar_t wt[200];
    gemu_win32_utf16(title, wt, 200);
    RECT r = { 0, 0, 560, 420 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    d->hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, CLASS_NAME, wt, WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                              NULL, NULL, inst, NULL);
    if (!d->hwnd) { free(d); return NULL; }

    d->list = gemu_win32_control(d->hwnd, WS_EX_CLIENTEDGE, WC_LISTVIEWW, "",
                                 WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, ID_LIST);
    SendMessageW(d->list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                 LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    gemu_win32_lv_column(d->list, 0, "On / Code", 110);
    gemu_win32_lv_column(d->list, 1, "Name", 240);
    gemu_win32_lv_column(d->list, 2, "Patch", 160);

    static const char *labels[N_FIELDS] = { "Name:", "Code:", "Address:", "Value:", "Compare:" };
    static const int limit[N_FIELDS] = { 60, 8, 4, 2, 2 };
    for (int f = 0; f < N_FIELDS; f++) {
        d->label[f] = gemu_win32_control(d->hwnd, 0, L"STATIC", labels[f], 0, -1);
        d->field[f] = gemu_win32_control(d->hwnd, WS_EX_CLIENTEDGE, L"EDIT", "",
                                         WS_TABSTOP | ES_AUTOHSCROLL | (f ? ES_UPPERCASE : 0),
                                         ID_FIELD + f);
        SendMessageW(d->field[f], EM_SETLIMITTEXT, (WPARAM)limit[f], 0);
    }
    d->b_add    = gemu_win32_control(d->hwnd, 0, L"BUTTON", "&Add",    WS_TABSTOP | BS_PUSHBUTTON, ID_ADD);
    d->b_update = gemu_win32_control(d->hwnd, 0, L"BUTTON", "&Update", WS_TABSTOP | BS_PUSHBUTTON, ID_UPDATE);
    d->b_delete = gemu_win32_control(d->hwnd, 0, L"BUTTON", "&Delete", WS_TABSTOP | BS_PUSHBUTTON, ID_DELETE);
    d->b_close  = gemu_win32_control(d->hwnd, 0, L"BUTTON", "&Close",  WS_TABSTOP | BS_PUSHBUTTON, ID_CLOSE);
    d->status   = gemu_win32_control(d->hwnd, 0, L"STATIC", "", SS_LEFTNOWORDWRAP, ID_STATUS);

    SetWindowLongPtrW(d->hwnd, GWLP_USERDATA, (LONG_PTR)d);
    layout(d);
    gemu_win32_dialog_add(d->hwnd);
    return &d->base;
}
#endif /* _WIN32 */
