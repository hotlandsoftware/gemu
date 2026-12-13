/*
 * A list to pick one item from, for the native Win32 window (-display
 * win32): which ROM of an archive to load, which device to plug in.  A
 * plain list box (no common controls, so every Windows has it), the accept
 * button (Load, Add...) and Cancel; Enter or a double-click accepts, Esc
 * cancels.
 *
 * Modal, with its own message loop, as input_dialog_win32.c: the machine
 * waits while it's open.
 */
#ifdef _WIN32
#include "gemu_display_priv.h"
#include "gemu/win32_ui.h"
#include <stdio.h>
#include <string.h>

enum { ID_LIST = 100, ID_PROMPT };   /* Load is IDOK, Cancel IDCANCEL */

#define CLASS_NAME L"GemuListWindow"

typedef struct {
    HWND hwnd, prompt, list, b_load, b_cancel;
    bool done;
    int  picked;
} ListDialog;

static void layout(ListDialog *d) {
    RECT r;
    GetClientRect(d->hwnd, &r);
    int w = r.right, h = r.bottom, m = 8, bh = 25, bw = 84, ph = d->prompt ? 34 : 0;
    if (d->prompt) MoveWindow(d->prompt, m, m, w - 2 * m, ph - 4, TRUE);
    MoveWindow(d->list, m, m + ph, w - 2 * m, h - 2 * m - ph - bh - m, TRUE);
    int y = h - m - bh;
    MoveWindow(d->b_load,   w - m - 2 * bw - 6, y, bw, bh, TRUE);
    MoveWindow(d->b_cancel, w - m - bw,         y, bw, bh, TRUE);
}

static void finish(ListDialog *d, bool load) {
    d->picked = load ? (int)SendMessageW(d->list, LB_GETCURSEL, 0, 0) : -1;
    if (d->picked < 0) d->picked = -1;              /* LB_ERR: none */
    d->done = true;
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ListDialog *d = (ListDialog *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!d) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        layout(d);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 320;
        mm->ptMinTrackSize.y = 200;
        return 0;
    }
    case WM_CLOSE:
        finish(d, false);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDOK:     finish(d, true);  return 0;     /* Load, or Enter */
        case IDCANCEL: finish(d, false); return 0;     /* Cancel, or Esc */
        case ID_LIST:
            if (HIWORD(wp) == LBN_DBLCLK) finish(d, true);
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int gemu_list_dialog_win32(void *owner_hwnd, const char *title, const char *prompt,
                           const char *accept, char *const *items, int n, int sel) {
    HWND owner = owner_hwnd;
    HINSTANCE inst = GetModuleHandleW(NULL);
    static bool registered;
    if (!registered) {
        WNDCLASSW wc = {
            .lpfnWndProc = wndproc, .hInstance = inst, .lpszClassName = CLASS_NAME,
            .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
            .hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)),
            .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
        };
        registered = RegisterClassW(&wc) != 0;
        if (!registered) return -1;
    }

    char full[200];
    gemu_window_title(full, sizeof(full), title, false);
    wchar_t wt[200];
    gemu_win32_utf16(full, wt, 200);
    DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    RECT r = { 0, 0, 520, 380 };
    AdjustWindowRect(&r, style, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top, x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT o;
    if (owner && GetWindowRect(owner, &o)) {   /* over the middle of the main window */
        x = o.left + (o.right - o.left - ww) / 2;
        y = o.top + (o.bottom - o.top - wh) / 2;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
    }
    ListDialog d = { .picked = -1 };
    d.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME, CLASS_NAME, wt, style,
                             x, y, ww, wh, owner, NULL, inst, NULL);
    if (!d.hwnd) return -1;
    if (prompt && *prompt)
        d.prompt = gemu_win32_control(d.hwnd, 0, L"STATIC", prompt, 0, ID_PROMPT);
    d.list = gemu_win32_control(d.hwnd, WS_EX_CLIENTEDGE, L"LISTBOX", "",
                                WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY |
                                LBS_NOINTEGRALHEIGHT, ID_LIST);
    HDC dc = GetDC(d.list);
    HGDIOBJ old_font = SelectObject(dc, (HFONT)SendMessageW(d.list, WM_GETFONT, 0, 0));
    int widest = 0;
    for (int i = 0; i < n; i++) {
        wchar_t w[512];
        gemu_win32_utf16(items[i], w, 512);
        SendMessageW(d.list, LB_ADDSTRING, 0, (LPARAM)w);
        SIZE sz;
        if (GetTextExtentPoint32W(dc, w, (int)wcslen(w), &sz) && sz.cx > widest) widest = sz.cx;
    }
    SelectObject(dc, old_font);
    ReleaseDC(d.list, dc);
    /* Long names scroll sideways; the bar shows only when one doesn't fit. */
    SendMessageW(d.list, LB_SETHORIZONTALEXTENT, (WPARAM)(widest + 8), 0);
    SendMessageW(d.list, LB_SETCURSEL, (WPARAM)(sel >= 0 && sel < n ? sel : 0), 0);
    char accept_label[48];
    snprintf(accept_label, sizeof(accept_label), "&%s", accept && *accept ? accept : "Load");
    d.b_load   = gemu_win32_control(d.hwnd, 0, L"BUTTON", accept_label, WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
    d.b_cancel = gemu_win32_control(d.hwnd, 0, L"BUTTON", "Cancel", WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
    SetWindowLongPtrW(d.hwnd, GWLP_USERDATA, (LONG_PTR)&d);
    layout(&d);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(d.hwnd, SW_SHOW);
    SetForegroundWindow(d.hwnd);
    SetFocus(d.list);

    MSG msg;
    bool quit = false;
    while (!d.done) {
        BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got <= 0) { quit = got == 0; break; }
        bool ours = msg.hwnd == d.hwnd || IsChild(d.hwnd, msg.hwnd);
        if (ours && IsDialogMessageW(d.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (owner) EnableWindow(owner, TRUE);
    SetWindowLongPtrW(d.hwnd, GWLP_USERDATA, 0);
    DestroyWindow(d.hwnd);
    if (owner) SetForegroundWindow(owner);
    if (quit) PostQuitMessage((int)msg.wParam);
    return d.picked;
}
#endif /* _WIN32 */
