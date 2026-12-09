#pragma once
/*
 * The Win32 video window (core/src/video_win32.c): what video_sdl.c and
 * video_gtk.c are to their backends (declared in gemu/video.h), for
 * gemu_display_win32.c.  A top-level window showing ARGB frames, scaled to
 * fit and keeping their shape, with GDI (scaled here, drawn with
 * SetDIBitsToDevice): no SDL, no DirectX.
 *
 * gemu/video.h itself needs SDL's types, so the Win32 window has this header.
 */
#include <stdbool.h>
#include <stdint.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "gemu/win32_compat.h"   /* 95/98/ME, NT 4, 2000 */

typedef struct GemuVideoWin32 GemuVideoWin32;

typedef struct {
    const char *title;
    int         width, height;               /* framebuffer */
    int         window_width, window_height; /* picture area (client size) */
    int         aspect_w, aspect_h;          /* display shape; 0 = width:height */
    /* Window messages the window doesn't handle itself (input, menus, close)
     * go here; return true if handled, with the result in *result. */
    bool      (*on_message)(void *ud, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                            LRESULT *result);
    void       *ud;
    bool        hidden;                      /* made hidden (ShowWindow later) */
} GemuVideoWin32Spec;

GemuVideoWin32 *gemu_video_win32_create(const GemuVideoWin32Spec *spec);
void            gemu_video_win32_destroy(GemuVideoWin32 *v);

void gemu_video_win32_present_argb(GemuVideoWin32 *v, const uint32_t *pixels, int w, int h);
/* present_argb in two halves: take the frame in (what changed is noted),
 * and draw what's been taken in since the last draw.  Skipping draws when
 * running late keeps the frames' cost to taking them in. */
void gemu_video_win32_take_argb(GemuVideoWin32 *v, const uint32_t *pixels, int w, int h);
void gemu_video_win32_draw(GemuVideoWin32 *v);
/* take_argb for a frame of palette indices: pixel i is pal[px[i] & mask]
 * (mask < 256), scaled straight from the indices. */
void gemu_video_win32_take_indexed(GemuVideoWin32 *v, const uint8_t *px, const uint32_t *pal,
                                   unsigned mask, int w, int h);
bool gemu_video_win32_pending(const GemuVideoWin32 *v);   /* taken in, not drawn */
/* GEMU_STATS: ms taking frames in, scaling and in GDI, and GDI calls, since the last call */
void gemu_video_win32_stats(double *take_ms, double *scale_ms, double *gdi_ms, long *calls);
/* Handle pending window messages (every window of the thread). */
void gemu_video_win32_poll(void);
/* Tool windows made of controls (Game Genie, netplay): poll gives their
 * messages to IsDialogMessage first, so Tab moves between the controls and
 * Enter presses the default button. */
void gemu_win32_dialog_add(HWND hwnd);
void gemu_win32_dialog_remove(HWND hwnd);

HWND gemu_video_win32_window(const GemuVideoWin32 *v);
void gemu_video_win32_set_title(GemuVideoWin32 *v, const char *title);
/* Where the picture is drawn in the client area: the window resizes freely
 * and the picture is fitted with its aspect ratio. */
void gemu_video_win32_picture_rect(const GemuVideoWin32 *v, int *x, int *y, int *w, int *h);
/* The menu bar was attached or changed (it can wrap onto more lines): give
 * the picture back the size it had. */
void gemu_video_win32_menu_changed(GemuVideoWin32 *v);
/* Window scale: picture width / framebuffer width (0 if not a whole
 * multiple); setting it resizes the window. */
int  gemu_video_win32_get_scale(const GemuVideoWin32 *v);
void gemu_video_win32_set_scale(GemuVideoWin32 *v, int scale);
/* Change the framebuffer size and shape (aspect 0 = square pixels). */
void gemu_video_win32_set_geometry(GemuVideoWin32 *v, int w, int h, int aspect_w, int aspect_h);
int  gemu_video_win32_width(const GemuVideoWin32 *v);
int  gemu_video_win32_height(const GemuVideoWin32 *v);

/* UTF-8 (or, if it isn't valid UTF-8, the ANSI code page) to UTF-16, into
 * out[n], always terminated. */
void gemu_win32_utf16(const char *s, wchar_t *out, int n);

/* SDL2's key names (SDL_GetKeyFromName / SDL_GetKeyName, core/src/win32_keys.c)
 * for the keys the Win32 window reports, with SDL's key codes (SDLK_*), so a
 * key name in a machine's action table or in gemu.ini means the same key in
 * every window, without SDL.  An unknown name gives 0 (SDLK_UNKNOWN); a key
 * without a name gives "". */
int32_t     gemu_win32_key_from_name(const char *name);
const char *gemu_win32_key_name(int32_t key);
/* The key a WM_KEYDOWN / WM_KEYUP (wParam, lParam) is for, as an SDL key code;
 * 0 for keys with none. */
int32_t     gemu_win32_key_from_vk(WPARAM vk, LPARAM lp);
