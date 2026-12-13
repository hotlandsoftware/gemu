#pragma once
/*
 * -display mac's menu bar: the menu model (gemu/menu.h) that the SDL
 * backend draws inside its window (gemu_menubar_sdl.h) as the native menu
 * bar at the top of the screen, and the dialogs the menus open.
 *
 * The window itself is SDL's, a Cocoa one; SDL makes the application
 * ("gemu") and Window menus, and GEMU's go between them, Help last.  Like
 * the Win32 and GTK bars, each menu is filled from a fresh model just
 * before it opens, so checkmarks, greyed items and drive names are current.
 */
#include <stdbool.h>

typedef struct GemuMenubarMac GemuMenubarMac;
typedef struct GemuDisplay GemuDisplay;

/* SDL's video is up and it's Cocoa (not the dummy driver, or X11's):
 * otherwise there's no native bar to have. */
bool            gemu_menubar_mac_available(void);

/* GEMU's icon (gemu.png, linked into the program: configure) for the Dock,
 * the About box and the dialogs. */
void            gemu_mac_set_icon(void);

GemuMenubarMac *gemu_menubar_mac_create(GemuDisplay *d);
void            gemu_menubar_mac_destroy(GemuMenubarMac *mb);

/* Once per poll, after SDL's events: runs the item that was picked (it may
 * open a dialog or close a window, so not from inside SDL's event pump),
 * and rebuilds the bar when its titles change (the monitor and the drives
 * come after the window). */
void            gemu_menubar_mac_poll(GemuMenubarMac *mb);

/* Dialogs.  The list and the file panel are modal: the machine waits. */
void            gemu_mac_about(void);
void            gemu_mac_choose_file(const char *title,
                                     void (*done)(void *ud, const char *path), void *ud);
/* the picked item's index, or -1 when cancelled */
int             gemu_mac_choose_item(const char *title, const char *prompt, const char *accept,
                                     char *const *items, int n, int sel);
