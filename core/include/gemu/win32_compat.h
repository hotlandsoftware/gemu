#pragma once
/*
 * Windows 2000 (NT 5.0) and NT 4 support for the 32-bit builds.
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
 *
 * The call sites keep the usual names: the macros below redirect them.
 * Include this after <windows.h> and <commctrl.h> (and, for the socket
 * calls, gemu/win32_net.h after <ws2tcpip.h>).
 */
#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#include <stdbool.h>

/* True when Windows is major.minor or later (5.0 2000, 5.1 XP, 6.0 Vista). */
bool gemu_win_at_least(unsigned major, unsigned minor);

/* Edit-control subclassing: comctl32 exports these by name from XP on;
 * Windows 2000's comctl32 5.81 has them by ordinal only (410, 413). */
BOOL gemu_SetWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR data);
LRESULT gemu_DefSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
#define SetWindowSubclass gemu_SetWindowSubclass
#define DefSubclassProc   gemu_DefSubclassProc

/* comctl32's controls: InitCommonControlsEx where comctl32 has it (4.70,
 * IE 3 on), else InitCommonControls - all of them, the old way. */
BOOL gemu_InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc);
#define InitCommonControlsEx gemu_InitCommonControlsEx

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
#endif
