/*
 * Debug > Cartridge Pins for the native Win32 window, -display win32 (see
 * nes_pin_window.h): the shared panel (nes_pin_panel.c), drawn once per
 * frame while shown, in a video_win32.c window - the main window's kind,
 * so it scales and keeps its shape the same way; the mouse is mapped back
 * to panel coordinates.
 */
#ifdef _WIN32
#include "nes_pin_window.h"
#include "gemu/gemu_display.h"
#include "gemu/video_win32.h"
#include <stdlib.h>

typedef struct {
    NesPinWindow    base;
    NesPinPanel     panel;
    GemuVideoWin32 *video;
    uint32_t       *fb;
    bool            tracking;        /* asked for WM_MOUSELEAVE */
    int             mx, my;          /* last mouse position, for the wheel */
} W32PinWindow;

/* Window pixels to panel ones; false outside the picture. */
static bool to_panel(W32PinWindow *w, LPARAM lp, int *x, int *y) {
    int px, py, pw, ph;
    gemu_video_win32_picture_rect(w->video, &px, &py, &pw, &ph);
    int cx = (short)LOWORD(lp) - px, cy = (short)HIWORD(lp) - py;
    if (pw <= 0 || ph <= 0) return false;
    *x = (int)((long long)cx * NES_PIN_PANEL_W / pw);
    *y = (int)((long long)cy * NES_PIN_PANEL_H / ph);
    return cx >= 0 && cy >= 0 && cx < pw && cy < ph;
}

static bool on_message(void *ud, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *result) {
    W32PinWindow *w = ud;
    *result = 0;
    int x = -1, y = -1;
    switch (msg) {
    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        return true;
    case WM_MOUSEMOVE:
        if (!w->tracking) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
            w->tracking = TrackMouseEvent(&t) != 0;
        }
        if (to_panel(w, lp, &x, &y)) {
            w->mx = x; w->my = y;
            nes_pin_panel_mouse(&w->panel, x, y, NES_PIN_MOUSE_MOVE);
        } else {
            nes_pin_panel_mouse(&w->panel, -1, -1, NES_PIN_MOUSE_LEAVE);
        }
        return true;
    case WM_MOUSELEAVE:
        w->tracking = false;
        nes_pin_panel_mouse(&w->panel, -1, -1, NES_PIN_MOUSE_LEAVE);
        return true;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN:
        SetCapture(hwnd);
        if (to_panel(w, lp, &x, &y)) {
            w->mx = x; w->my = y;
            nes_pin_panel_mouse(&w->panel, x, y,
                                msg == WM_LBUTTONDOWN ? NES_PIN_MOUSE_LEFT : NES_PIN_MOUSE_RIGHT);
        }
        return true;
    case WM_LBUTTONUP: case WM_RBUTTONUP:
        if (!(wp & (MK_LBUTTON | MK_RBUTTON))) ReleaseCapture();
        to_panel(w, lp, &x, &y);          /* the slider follows outside the picture too */
        nes_pin_panel_mouse(&w->panel, x, y, NES_PIN_MOUSE_UP);
        return true;
    case WM_MOUSEWHEEL:
        nes_pin_panel_wheel(&w->panel, w->mx, w->my, GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return true;
    }
    return false;
}

static void w32_show(NesPinWindow *base) {
    W32PinWindow *w = (W32PinWindow *)base;
    HWND hwnd = gemu_video_win32_window(w->video);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}

static void w32_hide(NesPinWindow *base) {
    ShowWindow(gemu_video_win32_window(((W32PinWindow *)base)->video), SW_HIDE);
}

static bool w32_visible(const NesPinWindow *base) {
    return IsWindowVisible(gemu_video_win32_window(((const W32PinWindow *)base)->video)) != 0;
}

static void w32_refresh(NesPinWindow *base) {
    W32PinWindow *w = (W32PinWindow *)base;
    if (!w32_visible(base) || IsIconic(gemu_video_win32_window(w->video))) return;
    nes_pin_panel_draw(&w->panel, w->fb, GetTickCount());
    gemu_video_win32_present_argb(w->video, w->fb, NES_PIN_PANEL_W, NES_PIN_PANEL_H);
}

static void w32_destroy(NesPinWindow *base) {
    W32PinWindow *w = (W32PinWindow *)base;
    if (!w) return;
    gemu_video_win32_destroy(w->video);
    free(w->fb);
    free(w);
}

NesPinWindow *nes_pin_window_win32_create(NesPins *pins) {
    if (!pins) return NULL;
    W32PinWindow *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->base = (NesPinWindow){ w32_show, w32_hide, w32_visible, w32_refresh, w32_destroy };
    nes_pin_panel_init(&w->panel, pins);
    w->fb = calloc((size_t)NES_PIN_PANEL_W * NES_PIN_PANEL_H, sizeof(uint32_t));
    char title[200];
    gemu_window_title(title, sizeof(title), "Cartridge Pins", false);
    w->video = w->fb ? gemu_video_win32_create(&(GemuVideoWin32Spec){
        .title = title, .width = NES_PIN_PANEL_W, .height = NES_PIN_PANEL_H,
        .on_message = on_message, .ud = w, .hidden = true,
    }) : NULL;
    if (!w->video) {
        free(w->fb);
        free(w);
        return NULL;
    }
    return &w->base;
}
#endif /* _WIN32 */
