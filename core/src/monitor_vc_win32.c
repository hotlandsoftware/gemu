/*
 * The monitor window: -monitor vc in the Windows window (-display win32).
 *
 * SDL's window draws the monitor's console in the window itself; here it
 * is a window of its own, as GEMU16's on Windows 3.1: the transcript (what
 * was typed after the "(gemu)" prompt, and what the monitor printed) and a
 * line to type in.  Enter hands the line to the monitor, which runs it
 * between frames; Up and Down go through the lines typed before.
 * Ctrl+Alt+2 (after the machine's monitors) or View > Monitor opens it;
 * closing it loses nothing.  What the monitor says between commands (a
 * breakpoint hit) brings it up.
 */
#include "monitor_vc_win32.h"
#include "gemu/monitor_vc.h"
#include "gemu/gemu_display.h"
#include "gemu/video_win32.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define MON_CLASS   L"GemuMonitor"
#define TEXT_MAX    30000          /* the transcript, at most (Windows 9x's edits hold 64K) */
#define LINE_MAX_IN 255
#define ID_OUTPUT   1
#define ID_INPUT    2

static HWND     win, output, input, prompt;
static WNDPROC  input_proc, output_proc;   /* the edit controls' own */
static wchar_t *text;                      /* the transcript, with \r\n */
static size_t   text_len;
static uint64_t pos;                       /* how far into the monitor's output */
static uint64_t unasked_seen;
static int      browse = -1;               /* the history line Up/Down is at; -1: a new one */
static int      line_h;
static bool     password_shown;

/* ── The transcript ──────────────────────────────────────────────────────── */

static void scroll_to_end(void) {
    LRESULT n = SendMessageW(output, WM_GETTEXTLENGTH, 0, 0);
    SendMessageW(output, EM_SETSEL, (WPARAM)n, (LPARAM)n);
    SendMessageW(output, EM_SCROLLCARET, 0, 0);
}

static void show_text(void) {
    if (!output) return;
    SetWindowTextW(output, text ? text : L"");
    scroll_to_end();
}

/* s (n bytes, \n line ends) onto the transcript, and the window's */
static void append(const char *s, size_t n) {
    static wchar_t conv[2 * 4096 + 1];
    size_t m = 0;
    for (size_t i = 0; i < n && m + 2 < sizeof(conv) / sizeof(conv[0]); i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\n') conv[m++] = L'\r';
        if (ch == '\r' || (ch < 0x20 && ch != '\n' && ch != '\t')) continue;
        conv[m++] = ch < 0x80 ? (wchar_t)ch : L'?';
    }
    conv[m] = 0;
    if (!m) return;
    if (!text && !(text = malloc((TEXT_MAX + 1) * sizeof(*text)))) return;
    bool trimmed = false;
    if (text_len + m > TEXT_MAX) {
        /* the oldest lines go, half the transcript */
        size_t cut = text_len / 2;
        while (cut < text_len && text[cut] != L'\n') cut++;
        if (cut < text_len) cut++;
        if (text_len + m - cut > TEXT_MAX) cut = text_len;
        memmove(text, text + cut, (text_len - cut) * sizeof(*text));
        text_len -= cut;
        trimmed = true;
    }
    if (m > TEXT_MAX) m = TEXT_MAX;
    memcpy(text + text_len, conv, m * sizeof(*text));
    text_len += m;
    text[text_len] = 0;
    if (!output) return;
    if (trimmed) {
        show_text();
    } else {
        LRESULT end = SendMessageW(output, WM_GETTEXTLENGTH, 0, 0);
        SendMessageW(output, EM_SETSEL, (WPARAM)end, (LPARAM)end);
        SendMessageW(output, EM_REPLACESEL, FALSE, (LPARAM)conv);
        SendMessageW(output, EM_SCROLLCARET, 0, 0);
    }
}

static void take_output(void) {
    char buf[4096];
    size_t n;
    while ((n = gemu_monitor_vc_read(&pos, buf, sizeof(buf))) > 0)
        append(buf, n);
}

/* ── The line typed ──────────────────────────────────────────────────────── */

/* "change vnc password" asks for it next: typed as dots, the prompt says so */
static void show_password_mode(void) {
    bool pw = gemu_monitor_vc_reading_password();
    if (!input || pw == password_shown) return;
    password_shown = pw;
    SendMessageW(input, EM_SETPASSWORDCHAR, pw ? (WPARAM)L'*' : 0, 0);
    SetWindowTextW(prompt, pw ? L"Password:" : L"(gemu)");
    InvalidateRect(input, NULL, TRUE);
}

static void submit(void) {
    wchar_t w[LINE_MAX_IN + 1];
    char line[LINE_MAX_IN + 1];
    int n = GetWindowTextW(input, w, LINE_MAX_IN + 1);
    for (int i = 0; i <= n; i++) line[i] = w[i] < 0x80 ? (char)w[i] : '?';
    line[n < 0 ? 0 : n] = 0;
    SetWindowTextW(input, L"");
    browse = -1;
    gemu_monitor_vc_submit(line);        /* (it shows "(gemu) line" itself) */
    take_output();
    show_password_mode();
}

static void set_input(const char *s) {
    wchar_t w[LINE_MAX_IN + 1];
    size_t i = 0;
    for (; s[i] && i < LINE_MAX_IN; i++) w[i] = (unsigned char)s[i];
    w[i] = 0;
    SetWindowTextW(input, w);
    SendMessageW(input, EM_SETSEL, (WPARAM)i, (LPARAM)i);
}

static void recall(int dir) {
    if (gemu_monitor_vc_reading_password()) return;
    int n = gemu_monitor_vc_history_count();
    int b = (browse < 0 ? n : browse) + dir;
    if (b < 0 || b > n) return;
    browse = b == n ? -1 : b;
    set_input(b < n ? gemu_monitor_vc_history(b) : "");
}

static LRESULT CALLBACK input_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    /* Ctrl+Alt+1: back to the machine, as from QEMU's console */
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == '1' &&
        GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0) {
        HWND owner = GetWindow(win, GW_OWNER);
        if (owner) SetForegroundWindow(owner);
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (wp == VK_RETURN) { submit(); return 0; }
        if (wp == VK_UP && !ctrl)   { recall(-1); return 0; }
        if (wp == VK_DOWN && !ctrl) { recall(1); return 0; }
        /* the transcript's scrolling, from the line: Ctrl+Up/Down a line,
         * PgUp/PgDn a page */
        if ((wp == VK_UP || wp == VK_DOWN) && ctrl) {
            SendMessageW(output, WM_VSCROLL, wp == VK_UP ? SB_LINEUP : SB_LINEDOWN, 0);
            return 0;
        }
        if (wp == VK_PRIOR || wp == VK_NEXT) {
            SendMessageW(output, WM_VSCROLL, wp == VK_PRIOR ? SB_PAGEUP : SB_PAGEDOWN, 0);
            return 0;
        }
    }
    if (msg == WM_CHAR && (wp == '\r' || wp == '\n')) return 0;     /* (no beep) */
    if (msg == WM_CHAR && wp == 0x15) {           /* Ctrl+U: the line typed so far goes */
        SetWindowTextW(hwnd, L"");
        return 0;
    }
    return CallWindowProcW(input_proc, hwnd, msg, wp, lp);
}

/* Typing in the transcript (clicked to select from it) is for the line. */
static LRESULT CALLBACK output_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CHAR && (wp >= ' ' || wp == '\r' || wp == '\b') && input) {
        SetFocus(input);
        if (wp == '\r') submit();
        else             SendMessageW(input, WM_CHAR, wp, lp);
        return 0;
    }
    return CallWindowProcW(output_proc, hwnd, msg, wp, lp);
}

/* ── The window ──────────────────────────────────────────────────────────── */

static void layout(int w, int h) {
    int prompt_w = 9 * 8 + 4;
    HDC dc = GetDC(prompt);
    if (dc) {
        TEXTMETRICW tm;
        HGDIOBJ old = SelectObject(dc, GetStockObject(ANSI_FIXED_FONT));
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(prompt, dc);
        prompt_w = 9 * tm.tmAveCharWidth + 4;    /* "Password:" */
    }
    MoveWindow(output, 0, 0, w, h - line_h, TRUE);
    MoveWindow(prompt, 2, h - line_h + 4, prompt_w, line_h - 6, TRUE);
    MoveWindow(input, prompt_w + 2, h - line_h + 1, w - prompt_w - 3, line_h - 2, TRUE);
}

static LRESULT CALLBACK mon_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        if (output) layout(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_SETFOCUS:
        if (input) SetFocus(input);
        return 0;
    case WM_ACTIVATE:
        if (input && LOWORD(wp) != WA_INACTIVE) SetFocus(input);
        return 0;
    case WM_DESTROY:
        win = output = input = prompt = NULL;
        password_shown = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool register_class(void) {
    static bool done;
    if (done) return true;
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = mon_wndproc;
    wc.hInstance     = inst;
    wc.hIcon         = LoadIconW(inst, MAKEINTRESOURCEW(1));   /* packaging/windows/gemu.rc */
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = MON_CLASS;
    done = RegisterClassW(&wc) != 0;
    return done;
}

void gemu_monitor_vc_win32_show(HWND owner) {
    if (!gemu_monitor_vc_active()) return;
    if (win) {
        if (IsIconic(win)) ShowWindow(win, SW_RESTORE);
        SetForegroundWindow(win);
        SetFocus(input);
        return;
    }
    if (!register_class()) return;

    char title8[200];
    wchar_t title[200];
    gemu_window_title(title8, sizeof(title8), "Monitor", false);
    gemu_win32_utf16(title8, title, 200);
    HINSTANCE inst = GetModuleHandleW(NULL);
    HFONT font = (HFONT)GetStockObject(ANSI_FIXED_FONT);
    TEXTMETRICW tm;
    HDC sdc = GetDC(NULL);
    HGDIOBJ old = SelectObject(sdc, font);
    GetTextMetricsW(sdc, &tm);
    SelectObject(sdc, old);
    ReleaseDC(NULL, sdc);
    line_h = tm.tmHeight + tm.tmExternalLeading + 10;

    /* 80 columns by 25 lines, below and right of the machine's window */
    RECT r = { 0, 0, 80 * tm.tmAveCharWidth + GetSystemMetrics(SM_CXVSCROLL) + 8,
               25 * tm.tmHeight + line_h + 8 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT o;
    if (owner && GetWindowRect(owner, &o)) {
        x = o.left + 40;
        y = o.top + 40;
    }
    /* owned by the machine's window: above it, minimized and closed with it */
    win = CreateWindowExW(0, MON_CLASS, title, WS_OVERLAPPEDWINDOW, x, y,
                          r.right - r.left, r.bottom - r.top, owner, NULL, inst, NULL);
    if (!win) return;
    output = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL |
                             ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                             0, 0, 0, 0, win, (HMENU)(INT_PTR)ID_OUTPUT, inst, NULL);
    prompt = CreateWindowExW(0, L"STATIC", L"(gemu)", WS_CHILD | WS_VISIBLE | SS_LEFT,
                             0, 0, 0, 0, win, NULL, inst, NULL);
    input = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                            0, 0, 0, 0, win, (HMENU)(INT_PTR)ID_INPUT, inst, NULL);
    if (!output || !prompt || !input) {
        DestroyWindow(win);
        return;
    }
    SendMessageW(output, WM_SETFONT, (WPARAM)font, 0);
    SendMessageW(prompt, WM_SETFONT, (WPARAM)font, 0);
    SendMessageW(input, WM_SETFONT, (WPARAM)font, 0);
    SendMessageW(output, EM_LIMITTEXT, 0xF000, 0);
    SendMessageW(input, EM_LIMITTEXT, LINE_MAX_IN, 0);
    input_proc = (WNDPROC)SetWindowLongPtrW(input, GWLP_WNDPROC, (LONG_PTR)input_wndproc);
    output_proc = (WNDPROC)SetWindowLongPtrW(output, GWLP_WNDPROC, (LONG_PTR)output_wndproc);

    RECT c;
    GetClientRect(win, &c);
    layout(c.right, c.bottom);
    take_output();
    show_text();
    show_password_mode();
    browse = -1;
    ShowWindow(win, SW_SHOWNORMAL);
    UpdateWindow(win);
    SetForegroundWindow(win);
    SetFocus(input);
}

void gemu_monitor_vc_win32_poll(HWND owner) {
    if (!gemu_monitor_vc_active() && !text_len) return;
    uint64_t u = gemu_monitor_vc_unasked();
    bool news = u != unasked_seen;
    unasked_seen = u;
    if (pos != gemu_monitor_vc_end()) take_output();
    show_password_mode();
    if (news && !win) gemu_monitor_vc_win32_show(owner);
}

void gemu_monitor_vc_win32_close(void) {
    if (win) DestroyWindow(win);
}
