#pragma once
/*
 * Small helpers for GEMU's native Win32 tool windows made of controls (the
 * Game Genie and netplay windows): making controls in the GUI font, and
 * their text as UTF-8.  The windows go through gemu_video_win32_poll()'s
 * message loop, which gives them Tab and Enter (gemu_win32_dialog_add()).
 */
#ifdef _WIN32
#include "gemu/video_win32.h"
#include <commctrl.h>
#include "gemu/win32_compat.h"   /* InitCommonControlsEx on NT 4 too */
#include <stdlib.h>

/* A child control in the GUI font. */
static inline HWND gemu_win32_control(HWND parent, DWORD ex, const wchar_t *cls, const char *text,
                                      DWORD style, int id) {
    wchar_t w[256];
    gemu_win32_utf16(text ? text : "", w, 256);
    HWND h = CreateWindowExW(ex, cls, w, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                             parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (h) SendMessageW(h, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return h;
}

static inline void gemu_win32_set_text(HWND h, const char *text) {
    wchar_t w[1024];
    gemu_win32_utf16(text ? text : "", w, 1024);
    SetWindowTextW(h, w);
}

/* A control's text as UTF-8, into out[n]. */
static inline void gemu_win32_get_text(HWND h, char *out, int n) {
    wchar_t w[1024];
    GetWindowTextW(h, w, 1024);
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) && n > 0) out[0] = 0;
}

/* A list view column. */
static inline void gemu_win32_lv_column(HWND lv, int i, const char *title, int width) {
    wchar_t w[64];
    gemu_win32_utf16(title, w, 64);
    LVCOLUMNW c = { .mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM, .cx = width, .pszText = w, .iSubItem = i };
    SendMessageW(lv, LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&c);
}

/* Set row `row`, column `col` (adding the row when col is 0 and row is the
 * next one); lparam goes with a new row. */
static inline void gemu_win32_lv_set(HWND lv, int row, int col, const char *text, LPARAM lparam) {
    wchar_t w[256];
    gemu_win32_utf16(text ? text : "", w, 256);
    LVITEMW it = { .mask = LVIF_TEXT, .iItem = row, .iSubItem = col, .pszText = w };
    if (col == 0 && row >= (int)SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0)) {
        it.mask |= LVIF_PARAM;
        it.lParam = lparam;
        SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
    } else {
        SendMessageW(lv, LVM_SETITEMTEXTW, (WPARAM)row, (LPARAM)&it);
    }
}

static inline int gemu_win32_lv_selected(HWND lv) {
    return (int)SendMessageW(lv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
}

static inline void gemu_win32_lv_select(HWND lv, int row) {
    LVITEMW it = { .stateMask = LVIS_SELECTED | LVIS_FOCUSED,
                   .state = row >= 0 ? LVIS_SELECTED | LVIS_FOCUSED : 0 };
    SendMessageW(lv, LVM_SETITEMSTATE, (WPARAM)row, (LPARAM)&it);   /* row -1: all */
    if (row >= 0) SendMessageW(lv, LVM_ENSUREVISIBLE, (WPARAM)row, FALSE);
}

/* Show a hidden tool window in front, the first time near the middle of
 * the screen. */
static inline void gemu_win32_present(HWND hwnd) {
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
#endif
