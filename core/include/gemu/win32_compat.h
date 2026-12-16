#pragma once
/*
 * Windows 2000 (NT 5.0), NT 4 and Windows 95/98/ME support for the 32-bit
 * builds.
 *
 * gemu.exe may import nothing the oldest Windows it runs on lacks: the
 * loader refuses an .exe with a missing import before main() runs.  So the
 * few calls newer than that are made through the wrappers here, which ask
 * the Windows version once: where Windows has the call they make it (looked
 * up at run time), and on older Windows they do the same thing the old way
 * (win32_compat.c says what that is for each).
 *
 *   XP (5.1):   getaddrinfo & co. (gemu/win32_net.h), SetWindowSubclass
 *   2000 (5.0): GetAncestor, SetDCBrushColor, AddFontMemResourceEx
 *   comctl32 4.70 (IE 3; NT 4 has 4.00): InitCommonControlsEx
 *   98 / NT 4:  TrackMouseEvent (95: comctl32's _TrackMouseEvent, if any)
 *   95 / NT 4:  InsertMenuItem (NT 3.51: InsertMenu - 32-bit builds)
 *   NT 3.51:    comctl32.dll with the list view and tab control (NT 3.5
 *               has no comctl32, NT 3.1 an older one: the windows that
 *               need it say so); GetScrollInfo, SetScrollInfo,
 *               RegisterClassEx, joyGetPosEx (NT 3.5 and 3.1: the older
 *               calls)
 *   NT 3.5:     GetVersionEx (NT 3.1: GetVersion)
 *   4.0:        GetSystemMetrics' newer metrics (before: 0)
 *   after 3.1:  GetMenuItemRect (NT 3.1: FALSE, as if it failed)
 *
 * Windows 95, 98 and ME (4.0, 4.10, 4.90 - "9x") take the NT 4 ways, and
 * have one more gap: their Unicode ("...W") calls are mostly stubs that
 * fail.  So in the 32-bit builds the W calls gemu makes go through the
 * wrappers further down: on NT they are the W calls themselves; on 9x they
 * turn the text into the ANSI code page and make the "...A" call instead
 * (windows there are ANSI windows; the common controls' own W messages,
 * LVM_INSERTITEMW and the rest, work on 9x as they are).
 *
 * Win32s (1.30c, on Windows 3.1 and 3.11) runs the 32-bit builds too.  It
 * counts as Windows 3.10 - the version GetVersion() gives there - and as
 * "9x": not NT, so the ANSI calls.  It has more gaps, filled only there
 * (gemu_win_32s()): no threads, events or semaphores (CreateThread and
 * CreateEvent fail: winpthreads' locks with them, so win32s_pthread.c
 * makes them single-threaded); Sleep() returns at once and the performance
 * counter can step backwards (gemu_win32s_wait_ms, and timeGetTime for the
 * counter); only 8-bit bottom-up DIBs draw (video_win32.c); waveOut has
 * no CALLBACK_EVENT and is fed from the emulator's own thread
 * (audio_out_win32.c); LoadLibrary of a missing DLL shows a box unless
 * told not to (gemu_win32s_init).
 *
 * The call sites keep the usual names: the macros below redirect them.
 * Include this after <windows.h> and <commctrl.h> (and, for the socket
 * calls, gemu/win32_net.h after <ws2tcpip.h>).
 */
#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#include <stdbool.h>
#include <stdio.h>

/* True when Windows is major.minor or later (4.0 95 and NT 4, 4.10 98,
 * 5.0 2000, 5.1 XP, 6.0 Vista; 3.10 on Win32s). */
bool gemu_win_at_least(unsigned major, unsigned minor);

/* True on Windows 95, 98 and ME (not NT) - and on Win32s. */
bool gemu_win_9x(void);

/* True on Win32s (Windows 3.1 with Win32s 1.30). */
bool gemu_win_32s(void);

/* At start-up, before anything loads a DLL: on Win32s, missing DLLs (SDL2,
 * ws2_32) fail quietly instead of each showing a "Cannot find" box, and -
 * a console program has no console there - stderr and stdout go to
 * GEMU.LOG beside gemu.exe.  Does nothing elsewhere. */
void gemu_win32s_init(void);

#ifndef _WIN64
/* Win32s: wait ms milliseconds by timeGetTime - Sleep() returns at once
 * there - letting the other Windows 3.1 programs run meanwhile. */
void gemu_win32s_wait_ms(DWORD ms);

/* The performance counter: on Win32s timeGetTime's milliseconds (its own
 * counter can step backwards there); elsewhere Windows' own. */
BOOL WINAPI gemu_QueryPerformanceCounter(LARGE_INTEGER *c);
BOOL WINAPI gemu_QueryPerformanceFrequency(LARGE_INTEGER *f);
#define QueryPerformanceCounter   gemu_QueryPerformanceCounter
#define QueryPerformanceFrequency gemu_QueryPerformanceFrequency
#endif

/* Edit-control subclassing: comctl32 exports these by name from XP on;
 * Windows 2000's comctl32 5.81 has them by ordinal only (410, 413). */
BOOL gemu_SetWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR data);
LRESULT gemu_DefSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
#define SetWindowSubclass gemu_SetWindowSubclass
#define DefSubclassProc   gemu_DefSubclassProc

/* comctl32's controls: InitCommonControlsEx where comctl32 has it (4.70,
 * IE 3 on), else InitCommonControls - all of them, the old way.  FALSE
 * where there's no comctl32.dll (NT 3.5), or one without the list view
 * and tab control asked for (NT 3.1's; checked below 3.51 only): the
 * window wanting the controls then calls gemu_needs_comctl32() - a
 * warning, once a run, that some windows are missing - and
 * doesn't open. */
BOOL gemu_InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc);
#define InitCommonControlsEx gemu_InitCommonControlsEx
void gemu_needs_comctl32(HWND owner);

/* Start-up warnings (gemu_needs_comctl32's) on or off: --disable-warnings */
void gemu_win_warnings(bool on);

/* A window's parent, top-level window or root owner (GA_*): from 2000 on
 * GetAncestor; on NT 4 the walk up GetParent it saves. */
HWND gemu_GetAncestor(HWND hwnd, UINT flags);
#define GetAncestor gemu_GetAncestor

/* Fills r with one colour: from 2000 on with the DC brush (SetDCBrushColor),
 * on NT 4 with a solid brush made for it. */
void gemu_fill_rect_color(HDC dc, const RECT *r, COLORREF color);

/* A font from memory, for this process: from 2000 on AddFontMemResourceEx;
 * on NT 4 the font is written to a temporary .ttf and added from there
 * (for the session, until removed).  Removing takes what adding gave. */
HANDLE gemu_AddFontMemResourceEx(PVOID data, DWORD len, PVOID reserved, DWORD *n_fonts);
BOOL gemu_RemoveFontMemResourceEx(HANDLE h);
#define AddFontMemResourceEx    gemu_AddFontMemResourceEx
#define RemoveFontMemResourceEx gemu_RemoveFontMemResourceEx

/* WM_MOUSELEAVE for a window: user32's from 98 and NT 4 on, comctl32's
 * _TrackMouseEvent on 95 with IE 3 or later; FALSE (no WM_MOUSELEAVE)
 * where neither is. */
BOOL WINAPI gemu_TrackMouseEvent(TRACKMOUSEEVENT *t);
#define TrackMouseEvent gemu_TrackMouseEvent

/* The size of an OPENFILENAMEA for GetOpenFileNameA: 95/98/ME and NT 4
 * refuse the 2000 one, with the fields it added at the end. */
DWORD gemu_ofn_size(void);

#ifndef _WIN64
/* ── The Unicode calls, ANSI on 9x (32-bit builds; 9x is 32-bit only) ──── */
HWND WINAPI gemu_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y,
                          int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param);
ATOM WINAPI gemu_RegisterClassW(const WNDCLASSW *wc);
ATOM WINAPI gemu_RegisterClassExW(const WNDCLASSEXW *wc);
LRESULT WINAPI gemu_DefWindowProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
LRESULT WINAPI gemu_SendMessageW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
BOOL WINAPI gemu_GetMessageW(MSG *m, HWND hwnd, UINT first, UINT last);
BOOL WINAPI gemu_PeekMessageW(MSG *m, HWND hwnd, UINT first, UINT last, UINT remove);
LRESULT WINAPI gemu_DispatchMessageW(const MSG *m);
BOOL WINAPI gemu_IsDialogMessageW(HWND dlg, MSG *m);
LONG WINAPI gemu_GetWindowLongW(HWND hwnd, int index);
LONG WINAPI gemu_SetWindowLongW(HWND hwnd, int index, LONG value);
BOOL WINAPI gemu_SetWindowTextW(HWND hwnd, LPCWSTR text);
int WINAPI gemu_GetWindowTextW(HWND hwnd, LPWSTR buf, int n);
int WINAPI gemu_GetWindowTextLengthW(HWND hwnd);
BOOL WINAPI gemu_AppendMenuW(HMENU menu, UINT flags, UINT_PTR id, LPCWSTR text);
BOOL WINAPI gemu_InsertMenuItemW(HMENU menu, UINT item, BOOL by_pos, LPCMENUITEMINFOW mi);
HICON WINAPI gemu_LoadIconW(HINSTANCE inst, LPCWSTR name);
HCURSOR WINAPI gemu_LoadCursorW(HINSTANCE inst, LPCWSTR name);
BOOL WINAPI gemu_SystemParametersInfoW(UINT action, UINT param, PVOID pv, UINT ini);
HMODULE WINAPI gemu_GetModuleHandleW(LPCWSTR name);
DWORD WINAPI gemu_GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD n);
HANDLE WINAPI gemu_CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name);
HFONT WINAPI gemu_CreateFontW(int h, int w, int esc, int orient, int weight, DWORD italic,
                       DWORD underline, DWORD strike, DWORD charset, DWORD out_prec,
                       DWORD clip_prec, DWORD quality, DWORD pitch, LPCWSTR face);
BOOL WINAPI gemu_GetTextMetricsW(HDC dc, TEXTMETRICW *tm);
FILE *gemu__wfopen(const wchar_t *path, const wchar_t *mode);
/* NT 3.5: SetScrollRange and SetScrollPos (no page size: the range made
 * to end where the last page starts); GetScrollInfo gives the range and
 * position, and FALSE for SIF_TRACKPOS (the scroll message's HIWORD has it) */
int WINAPI gemu_SetScrollInfo(HWND hwnd, int bar, LPCSCROLLINFO si, BOOL redraw);
BOOL WINAPI gemu_GetScrollInfo(HWND hwnd, int bar, LPSCROLLINFO si);
/* Before 4.0: 0 for the metrics 4.0 added (SM_CXEDGE on, SM_REMOTESESSION)
 * - NT 3.1's GetSystemMetrics reads past its table for them and faults */
int WINAPI gemu_GetSystemMetrics(int index);
#define GetSystemMetrics     gemu_GetSystemMetrics
/* Win32s: the ANSI calls (its GDI and USER have no Unicode ones) */
BOOL WINAPI gemu_TextOutW(HDC dc, int x, int y, LPCWSTR text, int n);
BOOL WINAPI gemu_GetTextExtentPoint32W(HDC dc, LPCWSTR text, int n, LPSIZE sz);
int WINAPI gemu_MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type);
#define TextOutW             gemu_TextOutW
#define GetTextExtentPoint32W gemu_GetTextExtentPoint32W
#define MessageBoxW          gemu_MessageBoxW
/* FALSE where user32 doesn't have it (NT 3.1) */
BOOL WINAPI gemu_GetMenuItemRect(HWND hwnd, HMENU menu, UINT item, LPRECT rc);
#define GetMenuItemRect      gemu_GetMenuItemRect
#define SetScrollInfo        gemu_SetScrollInfo
#define GetScrollInfo        gemu_GetScrollInfo
#define CreateWindowExW      gemu_CreateWindowExW
#define RegisterClassW       gemu_RegisterClassW
#define RegisterClassExW     gemu_RegisterClassExW
#define DefWindowProcW       gemu_DefWindowProcW
#define SendMessageW         gemu_SendMessageW
#define GetMessageW          gemu_GetMessageW
#define PeekMessageW         gemu_PeekMessageW
#define DispatchMessageW     gemu_DispatchMessageW
#define IsDialogMessageW     gemu_IsDialogMessageW
#define GetWindowLongW       gemu_GetWindowLongW
#define SetWindowLongW       gemu_SetWindowLongW
#define SetWindowTextW       gemu_SetWindowTextW
#define GetWindowTextW       gemu_GetWindowTextW
#define GetWindowTextLengthW gemu_GetWindowTextLengthW
#define AppendMenuW          gemu_AppendMenuW
#define InsertMenuItemW      gemu_InsertMenuItemW
#define LoadIconW            gemu_LoadIconW
#define LoadCursorW          gemu_LoadCursorW
#define SystemParametersInfoW gemu_SystemParametersInfoW
#define GetModuleHandleW     gemu_GetModuleHandleW
#define GetModuleFileNameW   gemu_GetModuleFileNameW
#define CreateEventW         gemu_CreateEventW
#define CreateFontW          gemu_CreateFontW
#define GetTextMetricsW      gemu_GetTextMetricsW
#define _wfopen              gemu__wfopen
/* joystick names: only where <mmsystem.h> came first */
#ifdef JOYERR_NOERROR
MMRESULT WINAPI gemu_joyGetDevCapsW(UINT_PTR id, JOYCAPSW *caps, UINT size);
#define joyGetDevCapsW gemu_joyGetDevCapsW
/* NT 3.5: joyGetPos - x, y, z and four buttons */
MMRESULT WINAPI gemu_joyGetPosEx(UINT id, JOYINFOEX *ji);
#define joyGetPosEx gemu_joyGetPosEx
#endif
#endif
#endif
