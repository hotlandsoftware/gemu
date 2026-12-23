#pragma once
#include <stdbool.h>

typedef enum {
    GEMU_DISPLAY_SDL,
    GEMU_DISPLAY_GTK,
    GEMU_DISPLAY_CURSES,
    GEMU_DISPLAY_NONE,
    GEMU_DISPLAY_WIN32,     /* Windows: the native window (gemu_display_win32.c) */
    GEMU_DISPLAY_MAC,       /* macOS: SDL's window with the native menu bar (gemu_menubar_mac.m) */
    GEMU_DISPLAY_QT6,       /* Qt 6's window (gemu_display_qt6.cpp; configure --enable-qt6) */
} GemuDisplayType;

/* An SDL window: the tool windows that go with it are SDL's too. */
static inline bool gemu_display_is_sdl(GemuDisplayType t) {
    return t == GEMU_DISPLAY_SDL || t == GEMU_DISPLAY_MAC;
}

/* The largest aw:ah rectangle that fits an ow x oh output, centered
 * (letterboxed or pillarboxed); never smaller than 1 x 1. */
static inline void gemu_fit_rect(int ow, int oh, int aw, int ah,
                                 int *x, int *y, int *w, int *h) {
    if (aw < 1) aw = 1;
    if (ah < 1) ah = 1;
    if ((long long)ow * ah <= (long long)oh * aw) {
        *w = ow;
        *h = (int)((long long)ow * ah / aw);
    } else {
        *h = oh;
        *w = (int)((long long)oh * aw / ah);
    }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
    *x = (ow - *w) / 2;
    *y = (oh - *h) / 2;
}

/* View > Zoom To Fit off: the picture want_w output pixels wide (its height
 * from the aw:ah shape), centered with a border.  want_w <= 0 (Zoom To Fit
 * on), or an output too small for it: gemu_fit_rect. */
static inline void gemu_zoom_rect(int ow, int oh, int aw, int ah, int want_w,
                                  int *x, int *y, int *w, int *h) {
    if (want_w > 0 && aw > 0 && ah > 0) {
        int zh = (int)((long long)want_w * ah / aw);
        if (want_w <= ow && zh >= 1 && zh <= oh) {
            *w = want_w;
            *h = zh;
            *x = (ow - *w) / 2;
            *y = (oh - *h) / 2;
            return;
        }
    }
    gemu_fit_rect(ow, oh, aw, ah, x, y, w, h);
}

typedef enum {
    GEMU_RENDERER_AUTO,
    GEMU_RENDERER_ACCELERATED,
    GEMU_RENDERER_SOFTWARE,
} GemuRendererType;
