/*
 * Input > (device) for the native Win32 window, -display win32: the keys
 * and game controller inputs of one input device's buttons, as
 * input_menu.c's binding screen gives SDL's window - a list of the buttons
 * with both; Set (Enter, or a double-click) and then the key or controller
 * button to use, Clear, Default.  Every change goes to gemu.ini at once
 * (gemu_input_set_key(), gemu_input_set_controller()).
 *
 * Modal, with its own message loop: the machine waits while it's open, and
 * the key being set is taken before the dialog keys (Tab, Enter, Esc, Alt)
 * do anything - any key can be bound, so the Set key button turns into
 * Cancel meanwhile.
 */
#ifdef _WIN32
#include "gemu_display_priv.h"
#include "gemu/win32_ui.h"
#include <stdio.h>
#include <string.h>

enum { ID_LIST = 100, ID_CLEAR, ID_DEFAULT, ID_CLOSE, ID_STATUS };   /* Set key is IDOK */

#define CLASS_NAME L"GemuInputWindow"
#define HINT "Pick a button and press Enter (or double-click it), then the key or controller button to use."
#define PAD_TIMER    1
#define PAD_TIMER_MS 30

typedef struct {
    const GemuInputSet *set;
    int   first, count;          /* the page's actions */
    HWND  hwnd, list, status, b_set, b_clear, b_default, b_close;
    int   capturing;             /* the row whose key comes next, or -1 */
    bool  done;
    GemuGamepad *pad;            /* read while capturing; NULL: none to read */
} InputDialog;

static void set_status(InputDialog *d, const char *msg) { gemu_win32_set_text(d->status, msg); }

/* "Controller a" is "a" in the Controller column */
static const char *pad_label(const char *binding) {
    if (!binding[0]) return "(none)";
    return strncmp(binding, "Controller ", 11) == 0 ? binding + 11 : binding;
}

static void reload(InputDialog *d) {
    for (int r = 0; r < d->count; r++) {
        char key[64], pad[64];
        gemu_input_key(d->set, d->first + r, key, sizeof(key));
        gemu_input_controller(d->set, d->first + r, pad, sizeof(pad));
        gemu_win32_lv_set(d->list, r, 1, key[0] ? key : "(none)", 0);
        gemu_win32_lv_set(d->list, r, 2, pad_label(pad), 0);
    }
}

static void end_capture(InputDialog *d, const char *msg) {
    if (d->capturing >= 0 && d->pad) KillTimer(d->hwnd, PAD_TIMER);
    d->capturing = -1;
    gemu_win32_set_text(d->b_set, "&Set key...");
    set_status(d, msg);
}

static void start_capture(InputDialog *d) {
    int row = gemu_win32_lv_selected(d->list);
    if (row < 0) { set_status(d, "Pick a button first."); return; }
    d->capturing = row;
    gemu_win32_set_text(d->b_set, "Cancel");
    char msg[160];
    if (d->pad) {
        char ignored[64];
        gemu_gamepad_update(d->pad);
        gemu_gamepad_pressed(d->pad, ignored, sizeof(ignored));   /* what's held now doesn't count */
        SetTimer(d->hwnd, PAD_TIMER, PAD_TIMER_MS, NULL);
    }
    snprintf(msg, sizeof(msg), d->pad ? "Press the key or controller button for %s..."
                                      : "Press the key for %s...",
             gemu_input_action_label(d->set->actions[d->first + row].name));
    set_status(d, msg);
    SetFocus(d->list);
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

static void layout(InputDialog *d) {
    RECT r;
    GetClientRect(d->hwnd, &r);
    int w = r.right, h = r.bottom, m = 8, bh = 25, bw = 84;
    int bottom = bh + 18 + m * 3;
    MoveWindow(d->list, m, m, w - 2 * m, h - m - bottom, TRUE);
    int y = h - bottom + m;
    HWND left[] = { d->b_set, d->b_clear, d->b_default };
    for (int i = 0; i < 3; i++) MoveWindow(left[i], m + i * (bw + 6), y, bw, bh, TRUE);
    MoveWindow(d->b_close, w - m - bw, y, bw, bh, TRUE);
    MoveWindow(d->status, m, y + bh + 6, w - 2 * m, 18, TRUE);
    SendMessageW(d->list, LVM_SETCOLUMNWIDTH, 2, LVSCW_AUTOSIZE_USEHEADER);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    InputDialog *d = (InputDialog *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!d) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        layout(d);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 420;
        mm->ptMinTrackSize.y = 240;
        return 0;
    }
    case WM_CLOSE:
        d->done = true;
        return 0;
    case WM_TIMER:
        if (wp == PAD_TIMER && d->capturing >= 0 && d->pad) {
            char name[64];
            gemu_gamepad_update(d->pad);
            if (gemu_gamepad_pressed(d->pad, name, sizeof(name))) bind_pad(d, d->capturing, name);
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp), row = gemu_win32_lv_selected(d->list);
        switch (id) {
        case IDOK:                            /* Set key, or Enter */
            if (d->capturing >= 0) end_capture(d, HINT);
            else start_capture(d);
            return 0;
        case ID_CLEAR:                        /* the key and the controller input */
            if (row >= 0) {
                gemu_input_set_controller(d->set, d->first + row, "");
                bind(d, row, "");
            }
            return 0;
        case ID_DEFAULT:
            if (row >= 0) {
                const GemuActionDef *def = &d->set->actions[d->first + row];
                const char *pad = gemu_input_default_controller(def);
                gemu_input_set_controller(d->set, d->first + row, pad ? pad : "");
                bind(d, row, def->default_key ? def->default_key : "");
            }
            return 0;
        case ID_CLOSE: case IDCANCEL:         /* Esc */
            d->done = true;
            return 0;
        }
        break;
    }
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (nm->idFrom != ID_LIST) break;
        if (nm->code == NM_DBLCLK && ((NMITEMACTIVATE *)lp)->iItem >= 0) {
            start_capture(d);
            return 0;
        }
        if (nm->code == LVN_ITEMCHANGED && d->capturing >= 0) {
            NMLISTVIEW *lv = (NMLISTVIEW *)lp;
            if ((lv->uNewState & LVIS_SELECTED) && lv->iItem != d->capturing)
                end_capture(d, HINT);         /* another button picked */
        }
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool gemu_input_dialog_win32(void *owner_hwnd, const GemuInputSet *set, int page) {
    HWND owner = owner_hwnd;
    HINSTANCE inst = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    if (!InitCommonControlsEx(&icc)) {          /* NT 3.5: no list views */
        gemu_needs_comctl32(owner);
        return false;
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
        if (!registered) return false;
    }

    InputDialog d = { .set = set, .capturing = -1, .pad = gemu_gamepad_open() };
    gemu_input_page_range(set, page, &d.first, &d.count);

    char label[96], title[200];
    gemu_input_page_label(set, page, label, sizeof(label));
    char what[128];
    snprintf(what, sizeof(what), "Input: %s", label);
    gemu_window_title(title, sizeof(title), what, false);
    wchar_t wt[200];
    gemu_win32_utf16(title, wt, 200);
    DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    RECT r = { 0, 0, 480, 380 };
    AdjustWindowRect(&r, style, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top, x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT o;
    if (owner && GetWindowRect(owner, &o)) {   /* over the middle of the main window */
        x = o.left + (o.right - o.left - ww) / 2;
        y = o.top + (o.bottom - o.top - wh) / 2;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
    }
    d.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME, CLASS_NAME, wt, style,
                             x, y, ww, wh, owner, NULL, inst, NULL);
    if (!d.hwnd) { gemu_gamepad_close(d.pad); return false; }

    d.list = gemu_win32_control(d.hwnd, WS_EX_CLIENTEDGE, WC_LISTVIEWW, "",
                                WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, ID_LIST);
    SendMessageW(d.list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    gemu_win32_lv_column(d.list, 0, "Button", 150);
    gemu_win32_lv_column(d.list, 1, "Key", 120);
    gemu_win32_lv_column(d.list, 2, "Controller", 120);
    for (int i = 0; i < d.count; i++)
        gemu_win32_lv_set(d.list, i, 0, gemu_input_action_label(set->actions[d.first + i].name), i);
    d.b_set     = gemu_win32_control(d.hwnd, 0, L"BUTTON", "&Set key...", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
    d.b_clear   = gemu_win32_control(d.hwnd, 0, L"BUTTON", "C&lear",      WS_TABSTOP | BS_PUSHBUTTON, ID_CLEAR);
    d.b_default = gemu_win32_control(d.hwnd, 0, L"BUTTON", "&Default",    WS_TABSTOP | BS_PUSHBUTTON, ID_DEFAULT);
    d.b_close   = gemu_win32_control(d.hwnd, 0, L"BUTTON", "&Close",      WS_TABSTOP | BS_PUSHBUTTON, ID_CLOSE);
    d.status    = gemu_win32_control(d.hwnd, 0, L"STATIC",
                                     d.count ? HINT : "This device has no keys to set here.",
                                     SS_LEFTNOWORDWRAP, ID_STATUS);
    if (!d.count) {
        EnableWindow(d.b_set, FALSE);
        EnableWindow(d.b_clear, FALSE);
        EnableWindow(d.b_default, FALSE);
    }
    reload(&d);
    SetWindowLongPtrW(d.hwnd, GWLP_USERDATA, (LONG_PTR)&d);
    layout(&d);
    if (d.count) gemu_win32_lv_select(d.list, 0);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(d.hwnd, SW_SHOW);
    SetForegroundWindow(d.hwnd);
    SetFocus(d.count ? d.list : d.b_close);

    MSG msg;
    bool quit = false;
    while (!d.done) {
        BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got <= 0) { quit = got == 0; break; }
        bool ours = msg.hwnd == d.hwnd || IsChild(d.hwnd, msg.hwnd);
        if (ours && d.capturing >= 0 &&
            (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
            /* (not the Enter that picked the button, still held: it repeats) */
            bool repeat = (HIWORD(msg.lParam) & KF_REPEAT) != 0;
            const char *name = gemu_win32_key_name(gemu_win32_key_from_vk(msg.wParam, msg.lParam));
            if (!repeat && name && *name) bind(&d, d.capturing, name);
            continue;                         /* nothing else sees it */
        }
        if (ours && (msg.message == WM_SYSCHAR || msg.message == WM_CHAR) && d.capturing >= 0)
            continue;
        if (ours && IsDialogMessageW(d.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (d.capturing >= 0 && d.pad) KillTimer(d.hwnd, PAD_TIMER);
    gemu_gamepad_close(d.pad);
    if (owner) EnableWindow(owner, TRUE);
    SetWindowLongPtrW(d.hwnd, GWLP_USERDATA, 0);
    DestroyWindow(d.hwnd);
    if (owner) SetForegroundWindow(owner);
    if (quit) PostQuitMessage((int)msg.wParam);
    return true;
}
#endif /* _WIN32 */
