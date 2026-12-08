#pragma once
/*
 * The Win32 backend's window menu bar: the menu model (gemu/menu.h) that
 * the SDL backend draws inside its window (gemu_menubar_sdl.h) and the GTK
 * backend turns into a GtkMenuBar (gemu/gtk_menu.h), as a native Windows
 * menu bar on the window.
 *
 * Like the GTK one, each drop-down is filled from a fresh model just before
 * it opens (WM_INITMENUPOPUP), so checkmarks, greyed items and drive names
 * are current; gemu_menubar_win32_refresh() rebuilds the bar when its
 * top-level menus change (the monitor is attached after the window is made).
 *
 * The window forwards two messages:
 *   WM_INITMENUPOPUP -> gemu_menubar_win32_init_popup(mb, (HMENU)wParam)
 *   WM_COMMAND       -> gemu_menubar_win32_command(mb, LOWORD(wParam))
 */
#include "gemu/menu.h"
#include <stdbool.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct GemuMenubarWin32 GemuMenubarWin32;

/* Build the bar from build(ud) and attach it to hwnd (SetMenu). */
GemuMenubarWin32 *gemu_menubar_win32_new(HWND hwnd, GemuMenu *(*build)(void *ud), void *ud);
/* Detach it from the window and free it. */
void gemu_menubar_win32_free(GemuMenubarWin32 *mb);
/* Rebuild the bar if its top-level menus changed; true if it did. */
bool gemu_menubar_win32_refresh(GemuMenubarWin32 *mb);
/* A drop-down is about to open: refill it if it's one of the bar's. */
bool gemu_menubar_win32_init_popup(GemuMenubarWin32 *mb, HMENU popup);
/* A menu command: run its item.  True if the id was one of the bar's. */
bool gemu_menubar_win32_command(GemuMenubarWin32 *mb, UINT id);
