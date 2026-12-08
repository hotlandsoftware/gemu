#pragma once
/*
 * Windows 2000 (NT 5.0) support for the 32-bit build.
 *
 * gemu.exe may import nothing Windows 2000 lacks: its loader refuses an
 * .exe with a missing import before main() runs.  So the few calls that
 * first appeared in XP (5.1) are made through the wrappers here, which ask
 * the Windows version once: on XP and later they call the XP function
 * (looked up at run time), and before XP the Windows 2000 way of doing the
 * same thing (win32_compat.c says what that is for each).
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
#endif
