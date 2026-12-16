/*
 * win32_compat.c - gemu/win32_compat.h and gemu/win32_net.h: the calls
 * newer Windows has, made so the 32-bit gemu.exe also runs on Windows 2000,
 * NT 4 and 95/98/ME.  Each wrapper asks the Windows version: where the
 * call is there, it is made (looked up at run time when the oldest Windows
 * lacks it); before that, the older Windows' way.
 */
#ifdef _WIN32
#define FD_SETSIZE 1024          /* as net.c: must precede winsock2.h */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gemu/win32_compat.h"
#include "gemu/win32_net.h"
#include "gemu/win32_file.h"
#include <io.h>
#include <limits.h>
/* below, the names are Windows' own again */
#undef getaddrinfo
#undef freeaddrinfo
#undef getnameinfo
#undef SetWindowSubclass
#undef DefSubclassProc
#undef InitCommonControlsEx
#undef GetAncestor
#undef AddFontMemResourceEx
#undef RemoveFontMemResourceEx
#undef TrackMouseEvent
#ifndef _WIN64
#undef CreateWindowExW
#undef RegisterClassW
#undef RegisterClassExW
#undef DefWindowProcW
#undef SendMessageW
#undef GetMessageW
#undef PeekMessageW
#undef DispatchMessageW
#undef IsDialogMessageW
#undef GetWindowLongW
#undef SetWindowLongW
#undef SetWindowTextW
#undef GetWindowTextW
#undef GetWindowTextLengthW
#undef AppendMenuW
#undef InsertMenuItemW
#undef LoadIconW
#undef LoadCursorW
#undef SystemParametersInfoW
#undef GetModuleHandleW
#undef GetModuleFileNameW
#undef CreateEventW
#undef CreateFontW
#undef GetTextMetricsW
#undef _wfopen
#undef joyGetDevCapsW
#undef joyGetPosEx
#undef SetScrollInfo
#undef GetScrollInfo
#undef GetSystemMetrics
#undef MessageBoxW
#undef GetTextExtentPoint32W
#undef TextOutW
#endif

#ifndef AI_NUMERICSERV
#  define AI_NUMERICSERV 0x0008
#endif

/* major << 8 | minor, and 0x10000 on 9x; asked once, the answer never
 * changes (two threads asking first both work it out, alike).
 * GetVersionExA: 9x's GetVersionExW may be one of its stubs.  GetVersionEx
 * tells an 8.1-or-later Windows as 6.2 without a manifest saying otherwise:
 * still "later than XP".  It came in NT 3.5, so it's looked up: NT 3.1 has
 * only GetVersion() - major in the low byte, minor in the next, the top
 * bit set on everything that isn't NT (9x, Win32s). */
typedef BOOL (WINAPI *GetVersionExAFn)(LPOSVERSIONINFOA);

static LONG win_version(void) {
    static volatile LONG ver;    /* 0 until asked */
    if (!ver) {
        OSVERSIONINFOA vi = { .dwOSVersionInfoSize = sizeof vi };
        GetVersionExAFn ex = (GetVersionExAFn)(void (*)(void))
            GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetVersionExA");
        LONG v;
        BOOL got = ex && ex(&vi);
        if (got && vi.dwPlatformId == VER_PLATFORM_WIN32s) {
            /* Win32s gives its own version (1.30) here: Windows' is
             * GetVersion()'s, 3.10.  Not NT, so the 9x (ANSI) ways. */
            DWORD g = GetVersion();
            v = (LONG)((g & 0xFF) << 8 | (g >> 8 & 0xFF)) | 0x10000 | 0x20000;
        } else if (got) {
            v = (LONG)(vi.dwMajorVersion << 8 | (vi.dwMinorVersion & 0xFF));
            if (vi.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS) v |= 0x10000;
        } else {
            DWORD g = GetVersion();
            v = (LONG)((g & 0xFF) << 8 | (g >> 8 & 0xFF));
            if (g & 0x80000000) v |= 0x10000;
        }
        InterlockedExchange(&ver, v);
    }
    return ver;
}

bool gemu_win_at_least(unsigned major, unsigned minor) {
    return (unsigned)(win_version() & 0xFFFF) >= (major << 8 | minor);
}

bool gemu_win_9x(void) {
    return (win_version() & 0x10000) != 0;
}

bool gemu_win_32s(void) {
    return (win_version() & 0x20000) != 0;
}

void gemu_win32s_init(void) {
    if (!gemu_win_32s()) return;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    /* No console there for a console program: what gemu says (stderr, and
     * stdout with it) goes to GEMU.LOG beside gemu.exe instead of nowhere */
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(path, '\\') : NULL;
    if (!slash || (size_t)(slash - path) + sizeof "GEMU.LOG" >= MAX_PATH) return;
    strcpy(slash + 1, "GEMU.LOG");
    /* freopen won't do: crtdll's closes the stream's handle first, and
     * fails (EBADF) on one Win32s never gave; nor does _dup2 onto fds 1
     * and 2 (writes there still fail).  The opened stream is copied over
     * stderr and stdout instead, all three unbuffered on the one fd. */
    FILE *log = fopen(path, "w");
    if (!log) return;
    setvbuf(log, NULL, _IONBF, 0);
    *stderr = *log;
    *stdout = *log;
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
}

#ifndef _WIN64
#undef QueryPerformanceCounter
#undef QueryPerformanceFrequency

/* timeGetTime: 1 ms steps there, and wraps after 49.7 days - carried into
 * the high part here (asked often enough: every frame). */
static LONGLONG win32s_ms(void) {
    static DWORD last;
    static LONGLONG high;
    DWORD now = timeGetTime();
    if (now < last) high += 0x100000000LL;
    last = now;
    return high + now;
}

BOOL WINAPI gemu_QueryPerformanceCounter(LARGE_INTEGER *c) {
    if (!gemu_win_32s()) return QueryPerformanceCounter(c);
    c->QuadPart = win32s_ms();
    return TRUE;
}

BOOL WINAPI gemu_QueryPerformanceFrequency(LARGE_INTEGER *f) {
    if (!gemu_win_32s()) return QueryPerformanceFrequency(f);
    f->QuadPart = 1000;
    return TRUE;
}

/* PeekMessage without PM_NOYIELD lets the other programs have their turn
 * (Windows 3.1 multitasks only when a program asks for a message); the
 * messages stay for the window's own loop. */
void gemu_win32s_wait_ms(DWORD ms) {
    DWORD start = timeGetTime();
    MSG m;
    do PeekMessageA(&m, NULL, 0, 0, PM_NOREMOVE);
    while (timeGetTime() - start < ms);
}
#endif

/* A function of a DLL the process has loaded (user32, gdi32, comctl32) */
static FARPROC dll_proc(const char *dll, const char *name) {
    HMODULE m = GetModuleHandleA(dll);
    if (!m) m = LoadLibraryA(dll);
    return m ? GetProcAddress(m, name) : NULL;
}

/* ── comctl32: subclassing ───────────────────────────────────────────────── */

typedef BOOL (WINAPI *SetSubclassFn)(HWND, SUBCLASSPROC, UINT_PTR, DWORD_PTR);
typedef LRESULT (WINAPI *DefSubclassFn)(HWND, UINT, WPARAM, LPARAM);

static SetSubclassFn cc_set_subclass;
static DefSubclassFn cc_def_subclass;

/* comctl32's, where it has them: by name from XP on; before, comctl32 5.80
 * on (Internet Explorer 5, and every 2000) exports them by ordinal only -
 * the same ordinals XP's still has.  An older comctl32 (95, 98 and NT 4
 * before IE 5) has other functions at those numbers: asked its version
 * first, and without them the old subclassing below is used. */
static bool cc_subclassing(void) {
    static volatile LONG state;   /* 0 not yet, 1 comctl32's, 2 ours */
    if (!state) {
        LONG s = 2;
        HMODULE cc = GetModuleHandleA("comctl32.dll");
        if (!cc) cc = LoadLibraryA("comctl32.dll");
        bool by_name = gemu_win_at_least(5, 1);
        bool by_ordinal = false;
        if (cc && !by_name) {
            DLLGETVERSIONPROC ver = (DLLGETVERSIONPROC)(void (*)(void))
                GetProcAddress(cc, "DllGetVersion");
            DLLVERSIONINFO dv = { .cbSize = sizeof dv };
            by_ordinal = ver && SUCCEEDED(ver(&dv)) &&
                         (dv.dwMajorVersion > 5 || (dv.dwMajorVersion == 5 && dv.dwMinorVersion >= 80));
        }
        if (cc && (by_name || by_ordinal)) {
            cc_set_subclass = (SetSubclassFn)(void (*)(void))
                GetProcAddress(cc, by_name ? "SetWindowSubclass" : (LPCSTR)(ULONG_PTR)410);
            cc_def_subclass = (DefSubclassFn)(void (*)(void))
                GetProcAddress(cc, by_name ? "DefSubclassProc" : (LPCSTR)(ULONG_PTR)413);
            if (cc_set_subclass && cc_def_subclass) s = 1;
        }
        InterlockedExchange(&state, s);
    }
    return state == 1;
}

/* Without comctl32's: the window procedure swapped for one that calls the
 * subclass procedure, the window's own kept beside it in a window property.
 * One subclass a window (all gemu asks for). */
typedef struct {
    SUBCLASSPROC proc;
    UINT_PTR     id;
    DWORD_PTR    data;
    WNDPROC      old;
} OldSubclass;

static const char SUBCLASS_PROP[] = "gemu.subclass";

static LRESULT CALLBACK old_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OldSubclass *sc = GetPropA(hwnd, SUBCLASS_PROP);
    if (!sc) return DefWindowProcA(hwnd, msg, wp, lp);   /* not reached */
    if (msg == WM_NCDESTROY) {    /* the last message: put the window back */
        WNDPROC old = sc->old;
        LRESULT r = sc->proc(hwnd, msg, wp, lp, sc->id, sc->data);
        if (IsWindowUnicode(hwnd)) SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)old);
        else SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)old);
        RemovePropA(hwnd, SUBCLASS_PROP);
        free(sc);
        return r;
    }
    return sc->proc(hwnd, msg, wp, lp, sc->id, sc->data);
}

BOOL gemu_SetWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR data) {
    if (cc_subclassing()) return cc_set_subclass(hwnd, proc, id, data);
    OldSubclass *sc = GetPropA(hwnd, SUBCLASS_PROP);
    if (sc) {                     /* as comctl32's: the same one again, new data */
        if (sc->proc != proc || sc->id != id) return FALSE;
        sc->data = data;
        return TRUE;
    }
    if (!(sc = calloc(1, sizeof *sc))) return FALSE;
    sc->proc = proc;
    sc->id = id;
    sc->data = data;
    if (!SetPropA(hwnd, SUBCLASS_PROP, sc)) { free(sc); return FALSE; }
    bool wide = IsWindowUnicode(hwnd);
    sc->old = (WNDPROC)(wide ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)old_subclass_proc)
                             : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)old_subclass_proc));
    if (!sc->old) {
        RemovePropA(hwnd, SUBCLASS_PROP);
        free(sc);
        return FALSE;
    }
    return TRUE;
}

LRESULT gemu_DefSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (cc_subclassing()) return cc_def_subclass(hwnd, msg, wp, lp);
    OldSubclass *sc = GetPropA(hwnd, SUBCLASS_PROP);
    if (!sc) return DefWindowProcA(hwnd, msg, wp, lp);
    return IsWindowUnicode(hwnd) ? CallWindowProcW(sc->old, hwnd, msg, wp, lp)
                                 : CallWindowProcA(sc->old, hwnd, msg, wp, lp);
}

/* ── comctl32: InitCommonControlsEx ──────────────────────────────────────── */

typedef BOOL (WINAPI *InitCCExFn)(const INITCOMMONCONTROLSEX *);
typedef void (WINAPI *InitCCFn)(void);

/* Not a version of Windows but of comctl32: NT 4's own is 4.00, without
 * InitCommonControlsEx; Internet Explorer 3 and later bring 4.70+.  Every
 * 2000 has it.  NT 3.5 has no comctl32.dll at all - looked up, not
 * imported, so gemu.exe starts there all the same. */
BOOL gemu_InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc) {
    static InitCCExFn ex;
    static InitCCFn all;
    static bool looked;
    if (!looked) {
        ex = (InitCCExFn)(void (*)(void))dll_proc("comctl32.dll", "InitCommonControlsEx");
        all = (InitCCFn)(void (*)(void))dll_proc("comctl32.dll", "InitCommonControls");
        looked = true;
    }
    if (ex) return ex(icc);
    if (!all) return FALSE;
    all();                        /* registers every class comctl32 has */
    /* NT 3.1's comctl32 is the old one - toolbar, status bar, header,
     * trackbar, up-down - without the list view and tab control: those
     * came with 3.51's.  Whatever has them registered now. */
    if (!gemu_win_at_least(3, 51)) {
        HINSTANCE cc = GetModuleHandleA("comctl32.dll");
        WNDCLASSA wc;
        if ((icc->dwICC & ICC_LISTVIEW_CLASSES) && !GetClassInfoA(cc, WC_LISTVIEWA, &wc)) return FALSE;
        if ((icc->dwICC & ICC_TAB_CLASSES) && !GetClassInfoA(cc, WC_TABCONTROLA, &wc)) return FALSE;
    }
    return TRUE;
}

static bool warnings = true;

void gemu_win_warnings(bool on) {
    warnings = on;
}

/* Once a run: the first window that finds no comctl32 says it, for all */
void gemu_needs_comctl32(HWND owner) {
    static volatile LONG said;
    if (!warnings || InterlockedExchange(&said, 1)) return;
    static const char msg[] =
        "comctl32.dll not found (Windows version too old?)\n"
        "Some features may be unavailable.\n"
        "Use --disable-warnings to suppress this error";
    fprintf(stderr, "gemu: %s\n", msg);
    MessageBoxA(owner, msg, "GEMU", MB_OK | MB_ICONINFORMATION);
}
/* ── user32: GetAncestor ─────────────────────────────────────────────────── */

typedef HWND (WINAPI *GetAncestorFn)(HWND, UINT);

static HWND ancestor_nt4(HWND hwnd, UINT flags) {
    if (!IsWindow(hwnd)) return NULL;
    HWND parent;
    switch (flags) {
    case GA_PARENT:      /* the parent proper - not an owner */
        return (GetWindowLongA(hwnd, GWL_STYLE) & WS_CHILD) ? GetParent(hwnd) : GetDesktopWindow();
    case GA_ROOT:        /* up the parents while it's a child window */
        while ((GetWindowLongA(hwnd, GWL_STYLE) & WS_CHILD) && (parent = GetParent(hwnd)))
            hwnd = parent;
        return hwnd;
    case GA_ROOTOWNER:   /* up parents and owners alike */
        while ((parent = GetParent(hwnd)))
            hwnd = parent;
        return hwnd;
    default:
        return NULL;
    }
}

HWND gemu_GetAncestor(HWND hwnd, UINT flags) {
    static GetAncestorFn fn;
    if (!fn && gemu_win_at_least(5, 0))
        fn = (GetAncestorFn)(void (*)(void))dll_proc("user32.dll", "GetAncestor");
    return fn ? fn(hwnd, flags) : ancestor_nt4(hwnd, flags);
}

/* ── gdi32: one-colour fills, fonts from memory ──────────────────────────── */

typedef COLORREF (WINAPI *SetDCBrushColorFn)(HDC, COLORREF);

void gemu_fill_rect_color(HDC dc, const RECT *r, COLORREF color) {
    static SetDCBrushColorFn fn;
    if (!fn && gemu_win_at_least(5, 0))
        fn = (SetDCBrushColorFn)(void (*)(void))dll_proc("gdi32.dll", "SetDCBrushColor");
    if (fn) {
        fn(dc, color);
        FillRect(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
        return;
    }
    HBRUSH b = CreateSolidBrush(color);
    if (!b) return;
    FillRect(dc, r, b);
    DeleteObject(b);
}

typedef HANDLE (WINAPI *AddFontMemFn)(PVOID, DWORD, PVOID, DWORD *);
typedef BOOL (WINAPI *RemoveFontMemFn)(HANDLE);

/* NT 4: the file the font was added from */
typedef struct { char path[MAX_PATH]; } FontFile;

static bool fonts_from_memory(AddFontMemFn *add, RemoveFontMemFn *rem) {
    static AddFontMemFn a;
    static RemoveFontMemFn r;
    static bool looked;
    if (!looked) {
        if (gemu_win_at_least(5, 0)) {
            a = (AddFontMemFn)(void (*)(void))dll_proc("gdi32.dll", "AddFontMemResourceEx");
            r = (RemoveFontMemFn)(void (*)(void))dll_proc("gdi32.dll", "RemoveFontMemResourceEx");
            if (!a || !r) a = NULL, r = NULL;
        }
        looked = true;
    }
    *add = a;
    *rem = r;
    return a != NULL;
}

HANDLE gemu_AddFontMemResourceEx(PVOID data, DWORD len, PVOID reserved, DWORD *n_fonts) {
    AddFontMemFn add;
    RemoveFontMemFn rem;
    if (fonts_from_memory(&add, &rem)) return add(data, len, reserved, n_fonts);
    if (n_fonts) *n_fonts = 0;
    /* a .ttf of its own in the temporary directory (one per process) */
    FontFile *f = calloc(1, sizeof *f);
    char dir[MAX_PATH];
    DWORD dl = GetTempPathA(sizeof dir, dir);
    if (!f || !dl || dl >= sizeof dir) { free(f); return NULL; }
    snprintf(f->path, sizeof f->path, "%sgemu-font-%lu-%p.ttf", dir,
             (unsigned long)GetCurrentProcessId(), (void *)data);
    HANDLE h = CreateFileA(f->path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (h == INVALID_HANDLE_VALUE) { free(f); return NULL; }
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, data, len, &wrote, NULL) && wrote == len;
    CloseHandle(h);
    int n = ok ? AddFontResourceA(f->path) : 0;
    if (!n) {
        DeleteFileA(f->path);
        free(f);
        return NULL;
    }
    if (n_fonts) *n_fonts = (DWORD)n;
    return (HANDLE)f;
}

BOOL gemu_RemoveFontMemResourceEx(HANDLE h) {
    AddFontMemFn add;
    RemoveFontMemFn rem;
    if (!h) return FALSE;
    if (fonts_from_memory(&add, &rem)) return rem(h);
    FontFile *f = (FontFile *)h;
    BOOL ok = RemoveFontResourceA(f->path);
    DeleteFileA(f->path);
    free(f);
    return ok;
}

/* ── user32: TrackMouseEvent; comdlg32: the OPENFILENAME size ───────────── */

typedef BOOL (WINAPI *TrackMouseFn)(TRACKMOUSEEVENT *);

BOOL WINAPI gemu_TrackMouseEvent(TRACKMOUSEEVENT *t) {
    static TrackMouseFn fn;
    static bool looked;
    if (!looked) {
        fn = (TrackMouseFn)(void (*)(void))dll_proc("user32.dll", "TrackMouseEvent");
        if (!fn) fn = (TrackMouseFn)(void (*)(void))dll_proc("comctl32.dll", "_TrackMouseEvent");
        looked = true;
    }
    return fn ? fn(t) : FALSE;
}

DWORD gemu_ofn_size(void) {
    return gemu_win_at_least(5, 0) ? sizeof(OPENFILENAMEA) : OPENFILENAME_SIZE_VERSION_400A;
}

#ifndef _WIN64
/* ── The Unicode calls: ANSI on 95, 98 and ME ────────────────────────────── */

/* A string in the ANSI code page, malloc'd (NULL for NULL, or no memory);
 * a resource or class number (MAKEINTRESOURCE, an atom) stays itself. */
static char *ansi(LPCWSTR w) {
    if (!w) return NULL;
    if (IS_INTRESOURCE(w)) return (char *)w;
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = n > 0 ? malloc((size_t)n) : NULL;
    if (a && !WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL)) a[0] = 0;
    return a;
}

static void ansi_free(LPCWSTR w, char *a) {
    if (w && !IS_INTRESOURCE(w)) free(a);
}

/* ANSI text into a wide buffer of n characters (n > 0), always ended: cut
 * short if it's too long, as GetWindowTextW does */
static void widen(const char *a, LPWSTR w, int n) {
    int need = MultiByteToWideChar(CP_ACP, 0, a, -1, NULL, 0);
    if (need > 0 && need <= n) {
        if (!MultiByteToWideChar(CP_ACP, 0, a, -1, w, n)) w[0] = 0;
        return;
    }
    wchar_t *all = need > 0 ? malloc((size_t)need * sizeof *all) : NULL;
    if (all && MultiByteToWideChar(CP_ACP, 0, a, -1, all, need)) {
        memcpy(w, all, (size_t)(n - 1) * sizeof *w);
        w[n - 1] = 0;
    } else {
        w[0] = 0;
    }
    free(all);
}

HWND WINAPI gemu_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y,
                          int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    if (!gemu_win_9x())
        return CreateWindowExW(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
    char *c = ansi(cls), *t = ansi(title);
    HWND r = CreateWindowExA(ex, c, t, style, x, y, w, h, parent, menu, inst, param);
    ansi_free(cls, c);
    ansi_free(title, t);
    return r;
}

ATOM WINAPI gemu_RegisterClassW(const WNDCLASSW *wc) {
    if (!gemu_win_9x()) return RegisterClassW(wc);
    WNDCLASSA a;
    memcpy(&a, wc, sizeof a);     /* the same but for the two names */
    a.lpszMenuName = ansi(wc->lpszMenuName);
    a.lpszClassName = ansi(wc->lpszClassName);
    ATOM r = RegisterClassA(&a);
    ansi_free(wc->lpszMenuName, (char *)a.lpszMenuName);
    ansi_free(wc->lpszClassName, (char *)a.lpszClassName);
    return r;
}

typedef ATOM (WINAPI *RegisterClassExWFn)(const WNDCLASSEXW *);
typedef ATOM (WINAPI *RegisterClassExAFn)(const WNDCLASSEXA *);

/* Looked up, not imported: NT 3.5 hasn't it (RegisterClass then: the
 * same but for the small icon) */
ATOM WINAPI gemu_RegisterClassExW(const WNDCLASSEXW *wc) {
    if (!gemu_win_at_least(3, 51)) {
        WNDCLASSW w = {
            .style = wc->style, .lpfnWndProc = wc->lpfnWndProc, .cbClsExtra = wc->cbClsExtra,
            .cbWndExtra = wc->cbWndExtra, .hInstance = wc->hInstance, .hIcon = wc->hIcon,
            .hCursor = wc->hCursor, .hbrBackground = wc->hbrBackground,
            .lpszMenuName = wc->lpszMenuName, .lpszClassName = wc->lpszClassName,
        };
        return gemu_RegisterClassW(&w);
    }
    if (!gemu_win_9x()) {
        static RegisterClassExWFn w;
        if (!w) w = (RegisterClassExWFn)(void (*)(void))dll_proc("user32.dll", "RegisterClassExW");
        return w ? w(wc) : 0;
    }
    static RegisterClassExAFn fa;
    if (!fa) fa = (RegisterClassExAFn)(void (*)(void))dll_proc("user32.dll", "RegisterClassExA");
    if (!fa) return 0;
    WNDCLASSEXA a;
    memcpy(&a, wc, sizeof a);
    a.cbSize = sizeof a;
    a.lpszMenuName = ansi(wc->lpszMenuName);
    a.lpszClassName = ansi(wc->lpszClassName);
    ATOM r = fa(&a);
    ansi_free(wc->lpszMenuName, (char *)a.lpszMenuName);
    ansi_free(wc->lpszClassName, (char *)a.lpszClassName);
    return r;
}

typedef int (WINAPI *SetScrollInfoFn)(HWND, int, LPCSCROLLINFO, BOOL);
typedef BOOL (WINAPI *GetScrollInfoFn)(HWND, int, LPSCROLLINFO);

int WINAPI gemu_SetScrollInfo(HWND hwnd, int bar, LPCSCROLLINFO si, BOOL redraw) {
    if (gemu_win_at_least(3, 51)) {
        static SetScrollInfoFn fn;
        if (!fn) fn = (SetScrollInfoFn)(void (*)(void))dll_proc("user32.dll", "SetScrollInfo");
        if (fn) return fn(hwnd, bar, si, redraw);
    }
    /* NT 3.5: no page size, so the range ends where the last page starts */
    if (si->fMask & SIF_RANGE) {
        int max = si->nMax;
        if (si->fMask & SIF_PAGE) max = si->nMax - (int)si->nPage + 1;
        if (max < si->nMin) max = si->nMin;
        SetScrollRange(hwnd, bar, si->nMin, max, redraw && !(si->fMask & SIF_POS));
    }
    if (si->fMask & SIF_POS) SetScrollPos(hwnd, bar, si->nPos, redraw);
    return GetScrollPos(hwnd, bar);
}

BOOL WINAPI gemu_GetScrollInfo(HWND hwnd, int bar, LPSCROLLINFO si) {
    if (gemu_win_at_least(3, 51)) {
        static GetScrollInfoFn fn;
        if (!fn) fn = (GetScrollInfoFn)(void (*)(void))dll_proc("user32.dll", "GetScrollInfo");
        if (fn) return fn(hwnd, bar, si);
    }
    if (si->fMask & SIF_TRACKPOS) return FALSE;    /* in the message's HIWORD there */
    if (si->fMask & SIF_RANGE) GetScrollRange(hwnd, bar, &si->nMin, &si->nMax);
    if (si->fMask & SIF_PAGE) si->nPage = 0;
    if (si->fMask & SIF_POS) si->nPos = GetScrollPos(hwnd, bar);
    return TRUE;
}

/* The metrics up to SM_CMOUSEBUTTONS (43) are Windows 3.1's; 4.0 added the
 * rest.  Before 4.0, 0 for those, as later Windows give for a metric they
 * don't know - NT 3.1 doesn't check and reads past its table. */
int WINAPI gemu_GetSystemMetrics(int index) {
    if ((unsigned)index > SM_CMOUSEBUTTONS && !gemu_win_at_least(4, 0)) return 0;
    return GetSystemMetrics(index);
}

typedef BOOL (WINAPI *GetMenuItemRectFn)(HWND, HMENU, UINT, LPRECT);

BOOL WINAPI gemu_GetMenuItemRect(HWND hwnd, HMENU menu, UINT item, LPRECT rc) {
    GetMenuItemRectFn fn = (GetMenuItemRectFn)(void (*)(void))dll_proc("user32.dll", "GetMenuItemRect");
    return fn ? fn(hwnd, menu, item, rc) : FALSE;
}

LRESULT WINAPI gemu_DefWindowProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return gemu_win_9x() ? DefWindowProcA(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

/* user32's own messages that carry text; the common controls' (LVM_...W)
 * take W text on 9x too, and the rest carry none */
LRESULT WINAPI gemu_SendMessageW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!gemu_win_9x()) return SendMessageW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SETTEXT: case EM_REPLACESEL:
    case CB_ADDSTRING: case CB_INSERTSTRING: case CB_FINDSTRING: case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING: case CB_DIR:
    case LB_ADDSTRING: case LB_INSERTSTRING: case LB_FINDSTRING: case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING: case LB_DIR: {
        char *a = ansi((LPCWSTR)lp);
        if (lp && !a) return msg == WM_SETTEXT ? FALSE : CB_ERR;   /* CB_ERR == LB_ERR */
        LRESULT r = SendMessageA(hwnd, msg, wp, (LPARAM)a);
        ansi_free((LPCWSTR)lp, a);
        return r;
    }
    case WM_GETTEXT: {
        int n = (int)wp;
        if (n <= 0 || !lp) return 0;
        char *a = malloc((size_t)n * 2);   /* a character may be two bytes */
        if (!a) return 0;
        a[0] = 0;
        SendMessageA(hwnd, WM_GETTEXT, (WPARAM)n * 2, (LPARAM)a);
        widen(a, (LPWSTR)lp, n);
        free(a);
        return (LRESULT)wcslen((LPWSTR)lp);
    }
    default:
        return SendMessageA(hwnd, msg, wp, lp);
    }
}

BOOL WINAPI gemu_GetMessageW(MSG *m, HWND hwnd, UINT first, UINT last) {
    return gemu_win_9x() ? GetMessageA(m, hwnd, first, last) : GetMessageW(m, hwnd, first, last);
}

BOOL WINAPI gemu_PeekMessageW(MSG *m, HWND hwnd, UINT first, UINT last, UINT remove) {
    return gemu_win_9x() ? PeekMessageA(m, hwnd, first, last, remove)
                         : PeekMessageW(m, hwnd, first, last, remove);
}

LRESULT WINAPI gemu_DispatchMessageW(const MSG *m) {
    return gemu_win_9x() ? DispatchMessageA(m) : DispatchMessageW(m);
}

BOOL WINAPI gemu_IsDialogMessageW(HWND dlg, MSG *m) {
    return gemu_win_9x() ? IsDialogMessageA(dlg, m) : IsDialogMessageW(dlg, m);
}

LONG WINAPI gemu_GetWindowLongW(HWND hwnd, int index) {
    return gemu_win_9x() ? GetWindowLongA(hwnd, index) : GetWindowLongW(hwnd, index);
}

LONG WINAPI gemu_SetWindowLongW(HWND hwnd, int index, LONG value) {
    return gemu_win_9x() ? SetWindowLongA(hwnd, index, value) : SetWindowLongW(hwnd, index, value);
}

BOOL WINAPI gemu_SetWindowTextW(HWND hwnd, LPCWSTR text) {
    if (!gemu_win_9x()) return SetWindowTextW(hwnd, text);
    char *a = ansi(text);
    if (text && !a) return FALSE;
    BOOL r = SetWindowTextA(hwnd, a);
    ansi_free(text, a);
    return r;
}

int WINAPI gemu_GetWindowTextW(HWND hwnd, LPWSTR buf, int n) {
    if (!gemu_win_9x()) return GetWindowTextW(hwnd, buf, n);
    return (int)gemu_SendMessageW(hwnd, WM_GETTEXT, (WPARAM)n, (LPARAM)buf);
}

int WINAPI gemu_GetWindowTextLengthW(HWND hwnd) {
    /* in bytes there: the same for ASCII, and never too few for a buffer */
    return gemu_win_9x() ? GetWindowTextLengthA(hwnd) : GetWindowTextLengthW(hwnd);
}

BOOL WINAPI gemu_AppendMenuW(HMENU menu, UINT flags, UINT_PTR id, LPCWSTR text) {
    if (!gemu_win_9x()) return AppendMenuW(menu, flags, id, text);
    /* text is a string only for MF_STRING (0): else a bitmap, or data */
    if (flags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)) return AppendMenuA(menu, flags, id, (LPCSTR)text);
    char *a = ansi(text);
    BOOL r = AppendMenuA(menu, flags, id, a);
    ansi_free(text, a);
    return r;
}

/* NT 3.51 (before 4.0): no InsertMenuItem; the item made with InsertMenuW,
 * which every NT has - text or separator, a submenu, the id, checked and
 * greyed (what gemu's menus use; radio checks show as plain checks). */
static BOOL insert_menu_item_351(HMENU menu, UINT item, BOOL by_pos, LPCMENUITEMINFOW mi) {
    UINT flags = by_pos ? MF_BYPOSITION : MF_BYCOMMAND;
    UINT_PTR id = (mi->fMask & MIIM_ID) ? mi->wID : 0;
    LPCWSTR text = NULL;
    UINT type = (mi->fMask & (MIIM_TYPE | MIIM_FTYPE)) ? mi->fType : MFT_STRING;
    if (type & MFT_SEPARATOR) {
        flags |= MF_SEPARATOR;
    } else if (type & (MFT_BITMAP | MFT_OWNERDRAW)) {
        return FALSE;             /* not asked for by gemu */
    } else {
        flags |= MF_STRING;
        if (mi->fMask & (MIIM_TYPE | MIIM_STRING)) text = mi->dwTypeData;
        if (!text) text = L"";
    }
    if ((mi->fMask & MIIM_SUBMENU) && mi->hSubMenu) {
        flags |= MF_POPUP;
        id = (UINT_PTR)mi->hSubMenu;
    }
    if (mi->fMask & MIIM_STATE) {
        if (mi->fState & MFS_CHECKED) flags |= MF_CHECKED;
        if (mi->fState & MFS_DISABLED) flags |= MF_GRAYED;   /* MFS_GRAYED is the same bits */
    }
    if (!gemu_win_9x()) return InsertMenuW(menu, item, flags, id, text);
    /* Win32s (this path's only 9x - 95 has InsertMenuItem): ANSI */
    char *a = (flags & MF_SEPARATOR) ? NULL : ansi(text);
    BOOL r = InsertMenuA(menu, item, flags, id, a);
    if (!(flags & MF_SEPARATOR)) ansi_free(text, a);
    return r;
}

typedef BOOL (WINAPI *InsertMenuItemWFn)(HMENU, UINT, BOOL, LPCMENUITEMINFOW);
typedef BOOL (WINAPI *InsertMenuItemAFn)(HMENU, UINT, BOOL, LPCMENUITEMINFOA);

/* Looked up, not imported: NT 3.51's user32 hasn't it, and an import it
 * lacks would keep the .exe from starting at all. */
BOOL WINAPI gemu_InsertMenuItemW(HMENU menu, UINT item, BOOL by_pos, LPCMENUITEMINFOW mi) {
    if (!gemu_win_at_least(4, 0)) return insert_menu_item_351(menu, item, by_pos, mi);
    if (!gemu_win_9x()) {
        static InsertMenuItemWFn w;
        if (!w) w = (InsertMenuItemWFn)(void (*)(void))dll_proc("user32.dll", "InsertMenuItemW");
        return w ? w(menu, item, by_pos, mi) : FALSE;
    }
    static InsertMenuItemAFn fa;
    if (!fa) fa = (InsertMenuItemAFn)(void (*)(void))dll_proc("user32.dll", "InsertMenuItemA");
    if (!fa) return FALSE;
    MENUITEMINFOA a = { 0 };
    UINT size = mi->cbSize < sizeof a ? mi->cbSize : sizeof a;
    memcpy(&a, mi, size);         /* the same but for the text */
    bool text = (mi->fMask & MIIM_STRING) ||
                ((mi->fMask & MIIM_TYPE) && !(mi->fType & (MFT_BITMAP | MFT_SEPARATOR | MFT_OWNERDRAW)));
    if (text) a.dwTypeData = ansi(mi->dwTypeData);
    BOOL r = fa(menu, item, by_pos, &a);
    if (text) ansi_free(mi->dwTypeData, a.dwTypeData);
    return r;
}

HICON WINAPI gemu_LoadIconW(HINSTANCE inst, LPCWSTR name) {
    if (!gemu_win_9x()) return LoadIconW(inst, name);
    char *a = ansi(name);
    HICON r = LoadIconA(inst, a);
    ansi_free(name, a);
    return r;
}

HCURSOR WINAPI gemu_LoadCursorW(HINSTANCE inst, LPCWSTR name) {
    if (!gemu_win_9x()) return LoadCursorW(inst, name);
    char *a = ansi(name);
    HCURSOR r = LoadCursorA(inst, a);
    ansi_free(name, a);
    return r;
}

/* the actions gemu asks carry no text (SPI_GETWORKAREA) */
BOOL WINAPI gemu_SystemParametersInfoW(UINT action, UINT param, PVOID pv, UINT ini) {
    return gemu_win_9x() ? SystemParametersInfoA(action, param, pv, ini)
                         : SystemParametersInfoW(action, param, pv, ini);
}

HMODULE WINAPI gemu_GetModuleHandleW(LPCWSTR name) {
    if (!gemu_win_9x()) return GetModuleHandleW(name);
    char *a = ansi(name);
    if (name && !a) return NULL;
    HMODULE r = GetModuleHandleA(a);
    ansi_free(name, a);
    return r;
}

DWORD WINAPI gemu_GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD n) {
    if (!gemu_win_9x()) return GetModuleFileNameW(m, buf, n);
    char a[MAX_PATH];
    if (!n || !GetModuleFileNameA(m, a, sizeof a)) return 0;
    widen(a, buf, (int)n);
    return (DWORD)wcslen(buf);
}

HANDLE WINAPI gemu_CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name) {
    if (!gemu_win_9x()) return CreateEventW(sa, manual, initial, name);
    char *a = ansi(name);
    if (name && !a) return NULL;
    HANDLE r = CreateEventA(sa, manual, initial, a);
    ansi_free(name, a);
    return r;
}

HFONT WINAPI gemu_CreateFontW(int h, int w, int esc, int orient, int weight, DWORD italic,
                       DWORD underline, DWORD strike, DWORD charset, DWORD out_prec,
                       DWORD clip_prec, DWORD quality, DWORD pitch, LPCWSTR face) {
    if (!gemu_win_9x())
        return CreateFontW(h, w, esc, orient, weight, italic, underline, strike, charset,
                           out_prec, clip_prec, quality, pitch, face);
    char *a = ansi(face);
    HFONT r = CreateFontA(h, w, esc, orient, weight, italic, underline, strike, charset,
                          out_prec, clip_prec, quality, pitch, a);
    ansi_free(face, a);
    return r;
}

BOOL WINAPI gemu_GetTextMetricsW(HDC dc, TEXTMETRICW *tm) {
    if (!gemu_win_9x()) return GetTextMetricsW(dc, tm);
    TEXTMETRICA a;
    if (!GetTextMetricsA(dc, &a)) return FALSE;
    tm->tmHeight = a.tmHeight;
    tm->tmAscent = a.tmAscent;
    tm->tmDescent = a.tmDescent;
    tm->tmInternalLeading = a.tmInternalLeading;
    tm->tmExternalLeading = a.tmExternalLeading;
    tm->tmAveCharWidth = a.tmAveCharWidth;
    tm->tmMaxCharWidth = a.tmMaxCharWidth;
    tm->tmWeight = a.tmWeight;
    tm->tmOverhang = a.tmOverhang;
    tm->tmDigitizedAspectX = a.tmDigitizedAspectX;
    tm->tmDigitizedAspectY = a.tmDigitizedAspectY;
    tm->tmFirstChar = (BYTE)a.tmFirstChar;
    tm->tmLastChar = (BYTE)a.tmLastChar;
    tm->tmDefaultChar = (BYTE)a.tmDefaultChar;
    tm->tmBreakChar = (BYTE)a.tmBreakChar;
    tm->tmItalic = a.tmItalic;
    tm->tmUnderlined = a.tmUnderlined;
    tm->tmStruckOut = a.tmStruckOut;
    tm->tmPitchAndFamily = a.tmPitchAndFamily;
    tm->tmCharSet = a.tmCharSet;
    return TRUE;
}

/* msvcrt's _wfopen opens with CreateFileW, a stub on 9x; crtdll.dll
 * (gemu-nosse-crtdll.exe, GEMU_CRTDLL) has no _wfopen at all */
/* Win32s: its GDI and USER have no Unicode calls (95's have these
 * three).  The ANSI ones there - GetTextExtentPoint, Win32s' own, for
 * GetTextExtentPoint32, which fails there. */
BOOL WINAPI gemu_TextOutW(HDC dc, int x, int y, LPCWSTR text, int n) {
    if (!gemu_win_32s()) return TextOutW(dc, x, y, text, n);
    char buf[256];
    int len = n > 0 ? WideCharToMultiByte(CP_ACP, 0, text, n, buf, sizeof buf, NULL, NULL) : 0;
    return TextOutA(dc, x, y, buf, len);
}

BOOL WINAPI gemu_GetTextExtentPoint32W(HDC dc, LPCWSTR text, int n, LPSIZE sz) {
    if (!gemu_win_32s()) return GetTextExtentPoint32W(dc, text, n, sz);
    char buf[256];
    int len = n > 0 ? WideCharToMultiByte(CP_ACP, 0, text, n, buf, sizeof buf, NULL, NULL) : 0;
    return GetTextExtentPointA(dc, buf, len, sz);
}

int WINAPI gemu_MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type) {
    if (!gemu_win_32s()) return MessageBoxW(owner, text, caption, type);
    char *t = ansi(text), *c = ansi(caption);
    int r = MessageBoxA(owner, t, c, type);
    ansi_free(text, t);
    ansi_free(caption, c);
    return r;
}

FILE *gemu__wfopen(const wchar_t *path, const wchar_t *mode) {
#ifndef GEMU_CRTDLL
    if (!gemu_win_9x()) return _wfopen(path, mode);
#endif
    char *p = ansi(path), *m = ansi(mode);
    FILE *f = p && m ? fopen(p, m) : NULL;
    free(p);
    free(m);
    return f;
}

MMRESULT WINAPI gemu_joyGetDevCapsW(UINT_PTR id, JOYCAPSW *caps, UINT size) {
    if (!gemu_win_9x()) return joyGetDevCapsW(id, caps, size);
    JOYCAPSA a;
    if (size < sizeof *caps) return MMSYSERR_INVALPARAM;
    MMRESULT r = joyGetDevCapsA(id, &a, sizeof a);
    if (r != JOYERR_NOERROR) return r;
    memset(caps, 0, sizeof *caps);
    caps->wMid = a.wMid;
    caps->wPid = a.wPid;
    widen(a.szPname, caps->szPname, MAXPNAMELEN);
    caps->wXmin = a.wXmin; caps->wXmax = a.wXmax;
    caps->wYmin = a.wYmin; caps->wYmax = a.wYmax;
    caps->wZmin = a.wZmin; caps->wZmax = a.wZmax;
    caps->wNumButtons = a.wNumButtons;
    caps->wPeriodMin = a.wPeriodMin;
    caps->wPeriodMax = a.wPeriodMax;
    caps->wRmin = a.wRmin; caps->wRmax = a.wRmax;
    caps->wUmin = a.wUmin; caps->wUmax = a.wUmax;
    caps->wVmin = a.wVmin; caps->wVmax = a.wVmax;
    caps->wCaps = a.wCaps;
    caps->wMaxAxes = a.wMaxAxes;
    caps->wNumAxes = a.wNumAxes;
    caps->wMaxButtons = a.wMaxButtons;
    widen(a.szRegKey, caps->szRegKey, MAXPNAMELEN);
    widen(a.szOEMVxD, caps->szOEMVxD, MAX_JOYSTICKOEMVXDNAME);
    return JOYERR_NOERROR;
}

typedef MMRESULT (WINAPI *JoyGetPosExFn)(UINT, JOYINFOEX *);

/* NT 3.5: joyGetPos (x, y, z and four buttons), the rest centred */
MMRESULT WINAPI gemu_joyGetPosEx(UINT id, JOYINFOEX *ji) {
    if (gemu_win_at_least(3, 51)) {
        static JoyGetPosExFn fn;
        if (!fn) fn = (JoyGetPosExFn)(void (*)(void))dll_proc("winmm.dll", "joyGetPosEx");
        return fn ? fn(id, ji) : JOYERR_NOCANDO;
    }
    JOYINFO j;
    MMRESULT r = joyGetPos(id, &j);
    if (r != JOYERR_NOERROR) return r;
    DWORD size = ji->dwSize, flags = ji->dwFlags;
    memset(ji, 0, sizeof *ji);
    ji->dwSize = size;
    ji->dwFlags = flags;
    ji->dwXpos = j.wXpos;
    ji->dwYpos = j.wYpos;
    ji->dwZpos = j.wZpos;
    ji->dwRpos = ji->dwUpos = ji->dwVpos = 0x7FFF;
    ji->dwButtons = j.wButtons & 0xF;
    for (UINT b = ji->dwButtons; b; b &= b - 1) ji->dwButtonNumber++;
    ji->dwPOV = JOY_POVCENTERED;
    return JOYERR_NOERROR;
}
#endif

/* ── ws2_32: name lookups ────────────────────────────────────────────────── */

typedef int (WSAAPI *GetAddrInfoFn)(const char *, const char *, const struct addrinfo *,
                                    struct addrinfo **);
typedef void (WSAAPI *FreeAddrInfoFn)(struct addrinfo *);
typedef int (WSAAPI *GetNameInfoFn)(const struct sockaddr *, socklen_t, char *, DWORD, char *,
                                    DWORD, int);

static GetAddrInfoFn  xp_getaddrinfo;
static FreeAddrInfoFn xp_freeaddrinfo;
static GetNameInfoFn  xp_getnameinfo;

/* True when ws2_32's own lookups are used (XP on): all three or none, so a
 * list is always freed by whoever made it. */
static bool xp_lookups(void) {
    static volatile LONG state;   /* 0 not yet, 1 XP's, 2 ours */
    if (!state) {
        LONG s = 2;
        HMODULE ws = GetModuleHandleA("ws2_32.dll");
        if (!ws) ws = LoadLibraryA("ws2_32.dll");
        if (gemu_win_at_least(5, 1) && ws) {
            GetAddrInfoFn ga = (GetAddrInfoFn)(void (*)(void))GetProcAddress(ws, "getaddrinfo");
            FreeAddrInfoFn fa = (FreeAddrInfoFn)(void (*)(void))GetProcAddress(ws, "freeaddrinfo");
            GetNameInfoFn gn = (GetNameInfoFn)(void (*)(void))GetProcAddress(ws, "getnameinfo");
            if (ga && fa && gn) {
                xp_getaddrinfo = ga;
                xp_freeaddrinfo = fa;
                xp_getnameinfo = gn;
                s = 1;
            }
        }
        InterlockedExchange(&state, s);
    }
    return state == 1;
}

/* Windows 2000: one IPv4 answer, its address beside it in one allocation */
typedef struct {
    struct addrinfo    ai;
    struct sockaddr_in sin;
} V4Answer;

#define V4_MAX_ADDRS 16

static int v4_error(void) {
    switch (WSAGetLastError()) {
    case WSAHOST_NOT_FOUND: case WSANO_DATA: return EAI_NONAME;
    case WSATRY_AGAIN:                       return EAI_AGAIN;
    case WSA_NOT_ENOUGH_MEMORY:              return EAI_MEMORY;
    default:                                 return EAI_FAIL;
    }
}

static void v4_freeaddrinfo(struct addrinfo *ai) {
    while (ai) {
        struct addrinfo *next = ai->ai_next;
        free(ai->ai_canonname);
        free(ai);                 /* the V4Answer it starts */
        ai = next;
    }
}

static int v4_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                          struct addrinfo **res) {
    int family = hints ? hints->ai_family : AF_UNSPEC;
    int flags = hints ? hints->ai_flags : 0;
    int socktype = hints ? hints->ai_socktype : 0;
    int protocol = hints ? hints->ai_protocol : 0;
    *res = NULL;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    if ((!node || !*node) && (!service || !*service)) return EAI_NONAME;

    /* the port: a number, or a service name unless AI_NUMERICSERV */
    unsigned long port = 0;
    if (service && *service) {
        char *end;
        port = strtoul(service, &end, 10);
        if (*end || port > 65535) {
            if (flags & AI_NUMERICSERV) return EAI_NONAME;
            struct servent *se = getservbyname(service, socktype == SOCK_DGRAM ? "udp" : "tcp");
            if (!se) return EAI_SERVICE;
            port = ntohs(se->s_port);
        }
    }

    /* the addresses: none given is any (to listen) or loopback; a dotted
     * quad is itself; a name goes to the resolver */
    struct in_addr addrs[V4_MAX_ADDRS];
    int n = 0;
    const char *canon = NULL;
    if (!node || !*node) {
        addrs[n++].s_addr = htonl((flags & AI_PASSIVE) ? INADDR_ANY : INADDR_LOOPBACK);
    } else {
        unsigned long a = inet_addr(node);
        if (a != INADDR_NONE || strcmp(node, "255.255.255.255") == 0) {
            addrs[n++].s_addr = a;
            canon = node;
        } else {
            if (flags & AI_NUMERICHOST) return EAI_NONAME;
            struct hostent *he = gethostbyname(node);
            if (!he) return v4_error();
            if (he->h_addrtype != AF_INET || he->h_length != 4) return EAI_FAMILY;
            /* each address once: a resolver can repeat one (Wine's does
             * for localhost), and a listener can't bind it twice */
            for (int i = 0; he->h_addr_list[i] && n < V4_MAX_ADDRS; i++) {
                struct in_addr a4;
                memcpy(&a4, he->h_addr_list[i], 4);
                int j = 0;
                while (j < n && addrs[j].s_addr != a4.s_addr) j++;
                if (j == n) addrs[n++] = a4;
            }
            if (!n) return EAI_NODATA;
            canon = he->h_name;
        }
    }

    struct addrinfo *head = NULL, **tail = &head;
    for (int i = 0; i < n; i++) {
        V4Answer *v = calloc(1, sizeof *v);
        if (!v) { v4_freeaddrinfo(head); return EAI_MEMORY; }
        v->sin.sin_family = AF_INET;
        v->sin.sin_port = htons((u_short)port);
        v->sin.sin_addr = addrs[i];
        v->ai.ai_family = AF_INET;
        v->ai.ai_socktype = socktype;
        v->ai.ai_protocol = protocol;
        v->ai.ai_addrlen = sizeof v->sin;
        v->ai.ai_addr = (struct sockaddr *)&v->sin;
        if (i == 0 && (flags & AI_CANONNAME) && canon) {
            v->ai.ai_canonname = _strdup(canon);
            if (!v->ai.ai_canonname) { free(v); v4_freeaddrinfo(head); return EAI_MEMORY; }
        }
        *tail = &v->ai;
        tail = &v->ai.ai_next;
    }
    *res = head;
    return 0;
}

static int v4_copy(char *out, DWORD len, const char *s) {
    if (strlen(s) >= len) return WSAEFAULT;     /* as ws2_32's: the buffer's too small */
    strcpy(out, s);
    return 0;
}

static int v4_getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, DWORD hostlen,
                          char *serv, DWORD servlen, int flags) {
    if (!sa || salen < (socklen_t)sizeof(struct sockaddr_in) || sa->sa_family != AF_INET)
        return EAI_FAMILY;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
    if (host && hostlen) {
        const char *name = NULL;
        char shortname[NI_MAXHOST];
        if (!(flags & NI_NUMERICHOST)) {
            struct hostent *he = gethostbyaddr((const char *)&sin->sin_addr, 4, AF_INET);
            if (he && he->h_name) {
                name = he->h_name;
                if (flags & NI_NOFQDN) {
                    snprintf(shortname, sizeof shortname, "%s", name);
                    char *dot = strchr(shortname, '.');
                    if (dot) *dot = 0;
                    name = shortname;
                }
            } else if (flags & NI_NAMEREQD) {
                return EAI_NONAME;
            }
        }
        int e = v4_copy(host, hostlen, name ? name : inet_ntoa(sin->sin_addr));
        if (e) return e;
    }
    if (serv && servlen) {
        char num[8];
        const char *name = NULL;
        if (!(flags & NI_NUMERICSERV)) {
            struct servent *se = getservbyport(sin->sin_port, (flags & NI_DGRAM) ? "udp" : "tcp");
            if (se) name = se->s_name;
        }
        if (!name) {
            snprintf(num, sizeof num, "%u", ntohs(sin->sin_port));
            name = num;
        }
        int e = v4_copy(serv, servlen, name);
        if (e) return e;
    }
    return 0;
}

int gemu_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                     struct addrinfo **res) {
    return xp_lookups() ? xp_getaddrinfo(node, service, hints, res)
                        : v4_getaddrinfo(node, service, hints, res);
}

void gemu_freeaddrinfo(struct addrinfo *ai) {
    if (xp_lookups()) xp_freeaddrinfo(ai);
    else v4_freeaddrinfo(ai);
}

int gemu_getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, DWORD hostlen,
                     char *serv, DWORD servlen, int flags) {
    return xp_lookups() ? xp_getnameinfo(sa, salen, host, hostlen, serv, servlen, flags)
                        : v4_getnameinfo(sa, salen, host, hostlen, serv, servlen, flags);
}
#endif
