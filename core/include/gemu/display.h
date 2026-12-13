#pragma once
#include <stdbool.h>

typedef enum {
    GEMU_DISPLAY_SDL,
    GEMU_DISPLAY_GTK,
    GEMU_DISPLAY_CURSES,
    GEMU_DISPLAY_NONE,
    GEMU_DISPLAY_WIN32,     /* Windows: the native window (gemu_display_win32.c) */
    GEMU_DISPLAY_MAC,       /* macOS: SDL's window with the native menu bar (gemu_menubar_mac.m) */
} GemuDisplayType;

/* An SDL window: the tool windows that go with it are SDL's too. */
static inline bool gemu_display_is_sdl(GemuDisplayType t) {
    return t == GEMU_DISPLAY_SDL || t == GEMU_DISPLAY_MAC;
}

typedef enum {
    GEMU_RENDERER_AUTO,
    GEMU_RENDERER_ACCELERATED,
    GEMU_RENDERER_SOFTWARE,
} GemuRendererType;
