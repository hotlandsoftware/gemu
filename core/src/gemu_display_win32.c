/*
 * gemu_display_win32.c - -display win32: GEMU's window in plain Win32 and
 * GDI, with a native menu bar: no SDL, no DirectX.  What gemu_display_sdl.c
 * is with SDL, and built the same way: the window is video_win32.c
 * (gemu/video_win32.h), the menu bar gemu_menubar_win32.c, and keys are SDL
 * key codes bound by SDL key names (win32_keys.c) from the machine's action
 * table and gemu.ini.  SDL's header gives the key codes; no SDL function is
 * called, so the window works without SDL2.dll.
 *
 * Elsewhere on Windows it is drawn as the SDL and GTK windows are: every
 * frame goes through gemu_display.c's frame skip and GEMU_STATS readout
 * (shared_frames).
 *
 * In PiXP (GEMU_PIXP: Windows XP on ARM, built without SDL, where it is the
 * -display sdl window) it does both itself, finer: when the machine runs
 * behind - it hasn't waited (Sleep, counted by PiXP's xp_sleep_stats.c)
 * since the last frame, and that frame took longer than SKIP_LATE_MS - the
 * next frame is not drawn (nor even compared with the last), never two in a
 * row: on the Pi, drawing a big window costs as much as a frame's
 * emulation.  A frame not drawn is drawn after SKIP_FLUSH_MS if no other
 * comes (machines that draw only when the picture changes).
 * --no-frame-skips (gemu_display_set_frame_skip()) or GEMU_FRAMESKIP=0
 * turns it off.  GEMU_STATS=1 prints the speed every two seconds, with the
 * CPU and Sleep time, drawing and sound; GEMU_STATS=2 adds where the time
 * went (pixp_profile.c; gemu.sym next to gemu.exe).
 *
 * Alt or F10 puts focus on the menu bar, as in any Windows program, and so
 * does Ctrl+Shift+Tab, the SDL window's menu key.  Keys a machine binds,
 * Alt included, go to the machine.  Ctrl+Alt+1..9 switch monitors.
 *
 * View > Detach gives a monitor its own window (another video_win32.c
 * window); keys typed into it go to the machine too.
 *
 * Input > (device) sets its keys in a dialog (input_dialog_win32.c), as
 * input_menu.c's screens do in SDL's window.  Not yet: game controllers.
 */
#include "gemu_display_priv.h"
#include "gemu/video_win32.h"
#include "gemu_menubar_win32.h"
#include "monitor_vc_win32.h"
#include "gemu/monitor_vc.h"
#ifdef GEMU_PIXP
#include "pixp_profile.h"
#endif
#include <SDL2/SDL.h>        /* SDL_Keycode and SDLK_* only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <commdlg.h>
#include <mmsystem.h>
#include "gemu/win32_compat.h"   /* Win32s: its performance counter */

#define W32_MAX_BINDINGS GEMU_DISPLAY_MAX_ACTIONS
#define W32_MAX_HELD     32
#define W32_MIN_WIDTH    320     /* without -scale: smallest picture width */
#define W32_MENU_REFRESH 1000    /* ms between checks of the menu titles */
#define SKIP_LATE_MS     18.0    /* a frame later than this: skip drawing the next */
#define SKIP_FLUSH_MS    40.0    /* a frame not drawn is drawn by then anyway */

struct W32Backend;
typedef struct {                 /* a monitor in a window of its own */
    struct W32Backend *b;
    GemuVideoWin32    *video;
    int                head;
    bool               close_requested;
} W32Head;

typedef struct W32Backend {
    GemuVideoWin32   *video;
    GemuDisplay      *parent;
    W32Head           heads[GEMU_DISPLAY_MAX_HEADS];
    GemuMenubarWin32 *menubar;
    DWORD             menubar_refreshed;

    /* key → action bit mapping, built from action table + INI overrides */
    struct { SDL_Keycode key; uint32_t bit; } bindings[W32_MAX_BINDINGS];
    int n_bindings;
    /* keys held down, for the action bits and gemu_display_is_key_held() */
    SDL_Keycode held[W32_MAX_HELD];
    int n_held;
    /* Keys that went down since the last poll, and those of them already up
     * again: those stay held until the next poll, so that the machine sees
     * a press shorter than the time between its polls (they come unevenly
     * while it keeps time by the sound) */
    SDL_Keycode fresh[W32_MAX_HELD], late_up[W32_MAX_HELD];
    int n_fresh, n_late_up;

    int  mouse_x, mouse_y;       /* client pixels of the last motion; -1 none */
    bool tracking_leave;

    const GemuActionDef *action_defs;
    int                  n_actions;
    const char          *ini_section;
    GemuInputSet         inputs;     /* the Input menu's pages */
    GemuPadBindings      pad;        /* the game controller's bindings */

#ifdef GEMU_PIXP
    /* set GEMU_STATS=1: frames per second and where the time goes, on the
     * console every STATS_PERIOD ms */
    bool          stats;
    LARGE_INTEGER stats_freq, stats_start, draw_time, poll_time;
    uint64_t      stats_cpu;          /* the thread's CPU time at stats_start (100 ns) */
    uint64_t      stats_proc_cpu;     /* the whole process's */
    uint64_t      stats_sys_idle, stats_sys_total;   /* the system's */
    int           stats_frames, stats_drawn;
    bool          profile;            /* GEMU_STATS=2 */
    int           profile_periods;

    /* frame skip */
    bool          skip;               /* allowed (GEMU_FRAMESKIP) */
    bool          skipped;            /* the last frame wasn't drawn */
    LONG          sleeps_seen;        /* gemu_sleep_count at the last frame */
    const uint32_t *skip_frame;       /* ...and where it is: taken in only if drawn */
    const uint8_t  *skip_px;          /* or that, a frame of palette indices */
    const uint32_t *skip_pal;
    unsigned      skip_mask;
    int           skip_w, skip_h;
    LARGE_INTEGER qpc_freq, last_frame;
#endif
} W32Backend;

#ifdef GEMU_PIXP
/* compat/xp/xp_sleep_stats.c: Sleep() on the thread named, counted */
extern volatile DWORD    gemu_sleep_stats_thread;
extern volatile LONGLONG gemu_sleep_stats_asked_ms, gemu_sleep_stats_slept_qpc;
extern volatile LONG     gemu_sleep_stats_calls, gemu_sleep_count;
/* audio_out_win32.c */
void pixp_audio_stats(bool *open, double *queued_ms, long *dry, double *max_gap_ms, long *empty,
                      double *took_hz, int *bufs);

#define STATS_PERIOD 2000
#endif

/* ── Binding table ───────────────────────────────────────────────────────── */

static void build_bindings(W32Backend *b) {
    b->n_bindings = 0;
    for (int i = 0; i < b->n_actions && b->n_bindings < W32_MAX_BINDINGS; i++) {
        const GemuActionDef *def = &b->action_defs[i];
        char val[64] = "";
        bool has_binding = false;
        if (b->ini_section)
            has_binding = gemu_ini_read(b->ini_section, def->name, val, sizeof(val));
        SDL_Keycode kc = gemu_win32_key_from_name(has_binding ? val : def->default_key);
        if (kc == SDLK_UNKNOWN) continue;
        b->bindings[b->n_bindings].key = kc;
        b->bindings[b->n_bindings].bit = def->bit;
        b->n_bindings++;
    }
    gemu_pad_bindings_build(&b->pad, b->action_defs, b->n_actions, b->ini_section);
}

static uint32_t key_bits(const W32Backend *b, SDL_Keycode key) {
    uint32_t bits = 0;
    for (int i = 0; i < b->n_bindings; i++)
        if (b->bindings[i].key == key) bits |= b->bindings[i].bit;
    return bits;
}

static bool is_held(const W32Backend *b, SDL_Keycode key) {
    for (int i = 0; i < b->n_held; i++)
        if (b->held[i] == key) return true;
    return false;
}

static bool in_list(const SDL_Keycode *l, int n, SDL_Keycode key) {
    for (int i = 0; i < n; i++)
        if (l[i] == key) return true;
    return false;
}
static void drop_from(SDL_Keycode *l, int *n, SDL_Keycode key) {
    for (int i = 0; i < *n; i++)
        if (l[i] == key) { l[i] = l[--*n]; return; }
}

static void set_held(W32Backend *b, SDL_Keycode key, bool down) {
    if (down) {
        drop_from(b->late_up, &b->n_late_up, key);
        if (!in_list(b->fresh, b->n_fresh, key) && b->n_fresh < W32_MAX_HELD) b->fresh[b->n_fresh++] = key;
    } else if (in_list(b->fresh, b->n_fresh, key)) {   /* down and up since the last poll */
        if (!in_list(b->late_up, b->n_late_up, key) && b->n_late_up < W32_MAX_HELD)
            b->late_up[b->n_late_up++] = key;
        return;
    }
    for (int i = 0; i < b->n_held; i++)
        if (b->held[i] == key) {
            if (!down) b->held[i] = b->held[--b->n_held];
            return;
        }
    if (down && b->n_held < W32_MAX_HELD) b->held[b->n_held++] = key;
}

/* The held actions, from the keys down (a key bound to two actions, or two
 * keys to one, both work). */
static void update_actions(W32Backend *b) {
    uint32_t bits = 0;
    for (int i = 0; i < b->n_held; i++) bits |= key_bits(b, b->held[i]);
    b->parent->held = bits;
}

static void release_all_keys(W32Backend *b) {
    b->n_held = b->n_fresh = b->n_late_up = 0;
    b->parent->held = 0;
}

/* ── Pointer ─────────────────────────────────────────────────────────────── */

static void pointer_update(W32Backend *b, int x, int y, bool button, bool pressed,
                           bool right_button, bool right_pressed) {
    GemuDisplay *d = b->parent;
    if (b->mouse_x >= 0) {
        d->pointer.rel_x += x - b->mouse_x;
        d->pointer.rel_y += y - b->mouse_y;
    }
    b->mouse_x = x;
    b->mouse_y = y;
    d->pointer.button = button;
    d->pointer.pressed = d->pointer.pressed || pressed;
    d->pointer.right_button = right_button;
    d->pointer.right_pressed = d->pointer.right_pressed || right_pressed;
    int px, py, aw, ah;
    gemu_video_win32_picture_rect(b->video, &px, &py, &aw, &ah);
    x -= px;
    y -= py;
    if (aw <= 0 || ah <= 0 || x < 0 || y < 0 || x >= aw || y >= ah) {
        d->pointer.x = d->pointer.y = -1;
        return;
    }
    d->pointer.x = (int)((long long)x * gemu_video_win32_width(b->video) / aw);
    d->pointer.y = (int)((long long)y * gemu_video_win32_height(b->video) / ah);
}

/* ── Window messages ─────────────────────────────────────────────────────── */

static bool ctrl_down(void)  { return GetKeyState(VK_CONTROL) < 0; }
static bool shift_down(void) { return GetKeyState(VK_SHIFT) < 0; }
static bool alt_down(void)   { return GetKeyState(VK_MENU) < 0; }

static bool on_message(void *ud, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *result) {
    W32Backend  *b = ud;
    GemuDisplay *d = b->parent;
    *result = 0;

    switch (msg) {
    case WM_CLOSE:
        d->quit = true;              /* the machine's loop ends; destroy follows */
        return true;

    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_KEYUP:   case WM_SYSKEYUP: {
        bool down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
        if (down && wp == VK_TAB && ctrl_down() && shift_down()) {
            /* the menu key, as in the SDL window */
            release_all_keys(b);
            SendMessageW(hwnd, WM_SYSCOMMAND, SC_KEYMENU, 0);
            return true;
        }
        /* the machine's monitors, then the monitor's window (-monitor vc) */
        if (down && ctrl_down() && alt_down() && wp >= '1' && wp <= '9' &&
            gemu_display_console_key(d, (int)(wp - '1'))) {
            release_all_keys(b);
            return true;
        }
        SDL_Keycode kc = gemu_win32_key_from_vk(wp, lp);
        if (kc == SDLK_UNKNOWN) return false;
        set_held(b, kc, down);
        if (down && kc == SDLK_DELETE) gemu_display_push_raw(d, 0x7f);
        if (key_bits(b, kc)) {
            update_actions(b);
            return true;             /* the machine's key, not Windows' (so Alt stays the guest's) */
        }
        return false;                /* Alt, F10, Alt+F4... do what they do in Windows */
    }

    case WM_CHAR: {
        uint32_t cp = (uint32_t)wp;
        if (cp >= 0x20 && cp != 0x7f && (cp < 0xD800 || cp > 0xDFFF))
            gemu_display_push_raw(d, cp);
        else if (cp == '\r' || cp == '\b' || cp == '\t' || cp == 0x1b)
            gemu_display_push_raw(d, cp);
        return true;
    }

    case WM_KILLFOCUS:
    case WM_ENTERMENULOOP:
        release_all_keys(b);         /* no key stuck down while we can't see it go up */
        return false;

    case WM_MOUSEMOVE:
        if (!b->tracking_leave) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
            b->tracking_leave = TrackMouseEvent(&t) != 0;
        }
        pointer_update(b, (short)LOWORD(lp), (short)HIWORD(lp),
                       (wp & MK_LBUTTON) != 0, false, (wp & MK_RBUTTON) != 0, false);
        return true;

    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN:
    case WM_LBUTTONUP:   case WM_RBUTTONUP:
        if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) SetCapture(hwnd);
        else if (!(wp & (MK_LBUTTON | MK_RBUTTON))) ReleaseCapture();
        pointer_update(b, (short)LOWORD(lp), (short)HIWORD(lp),
                       (wp & MK_LBUTTON) != 0, msg == WM_LBUTTONDOWN,
                       (wp & MK_RBUTTON) != 0, msg == WM_RBUTTONDOWN);
        return true;

    case WM_MOUSELEAVE:
        b->tracking_leave = false;
        b->mouse_x = b->mouse_y = -1;
        d->pointer = (GemuPointerState){ .x = -1, .y = -1 };
        return true;

    case WM_INITMENUPOPUP:
        return gemu_menubar_win32_init_popup(b->menubar, (HMENU)wp);

    case WM_COMMAND:
        return HIWORD(wp) == 0 && gemu_menubar_win32_command(b->menubar, LOWORD(wp));
    }
    return false;
}

/* ── Backend callbacks ───────────────────────────────────────────────────── */

#ifdef GEMU_PIXP
/* ── Speed readout (GEMU_STATS=1) ────────────────────────────────────────── */

static uint64_t ft64(FILETIME f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }

static uint64_t thread_cpu_100ns(void) {
    FILETIME c, e, k, u;
    return GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u) ? ft64(k) + ft64(u) : 0;
}

static uint64_t process_cpu_100ns(void) {
    FILETIME c, e, k, u;
    return GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u) ? ft64(k) + ft64(u) : 0;
}

static void system_times(uint64_t *idle, uint64_t *total) {
    FILETIME i, k, u;
    if (!GetSystemTimes(&i, &k, &u)) { *idle = *total = 0; return; }
    *idle = ft64(i);
    *total = ft64(k) + ft64(u);          /* kernel time includes idle time */
}

static void stats_reset(W32Backend *b) {
    QueryPerformanceCounter(&b->stats_start);
    b->stats_cpu = thread_cpu_100ns();
    b->stats_proc_cpu = process_cpu_100ns();
    system_times(&b->stats_sys_idle, &b->stats_sys_total);
    b->draw_time.QuadPart = b->poll_time.QuadPart = 0;
    b->stats_frames = b->stats_drawn = 0;
    gemu_sleep_stats_asked_ms = gemu_sleep_stats_slept_qpc = 0;
    gemu_sleep_stats_calls = 0;
    gemu_sleep_stats_thread = GetCurrentThreadId();
}

/* Per frame: the time between frames; the CPU time this thread used (the
 * machine, the drawing and the window) and the rest of GEMU's threads;
 * the drawing, the window messages, and Sleep() asked and taken.  And how
 * busy the whole system was. */
static void stats_frame(W32Backend *b, const LARGE_INTEGER *t0, const LARGE_INTEGER *t1) {
    b->draw_time.QuadPart += t1->QuadPart - t0->QuadPart;
    b->stats_frames++;
    double f = (double)b->stats_freq.QuadPart / 1000.0;     /* counts per ms */
    double wall_ms = (double)(t1->QuadPart - b->stats_start.QuadPart) / f;
    if (wall_ms < STATS_PERIOD) return;
    int n = b->stats_frames;
    double cpu_ms   = (double)(thread_cpu_100ns() - b->stats_cpu) / 10000.0;
    double other_ms = (double)(process_cpu_100ns() - b->stats_proc_cpu) / 10000.0 - cpu_ms;
    uint64_t idle, total;
    system_times(&idle, &total);
    double sys_busy = total > b->stats_sys_total
        ? 100.0 * (1.0 - (double)(idle - b->stats_sys_idle) / (double)(total - b->stats_sys_total))
        : 0;
    fprintf(stderr, "gemu: %.1f fps (%.1f drawn), %.1f ms/frame: CPU %.1f (drawing %.1f, messages %.1f), "
                    "Sleep %.1f for %.1f asked in %.1f calls; other threads %.1f; system %.0f%% busy\n",
            n * 1000.0 / wall_ms, b->stats_drawn * 1000.0 / wall_ms, wall_ms / n, cpu_ms / n,
            (double)b->draw_time.QuadPart / f / n, (double)b->poll_time.QuadPart / f / n,
            (double)gemu_sleep_stats_slept_qpc / f / n, (double)gemu_sleep_stats_asked_ms / n,
            (double)gemu_sleep_stats_calls / n, other_ms / n, sys_busy);
    double v_take, v_scale, v_gdi;
    long v_calls;
    gemu_video_win32_stats(&v_take, &v_scale, &v_gdi, &v_calls);
    if (b->stats_drawn)
        fprintf(stderr, "  drawn frame: take %.2f ms, scale %.2f ms, GDI %.2f ms in %.1f calls\n",
                v_take / b->stats_drawn, v_scale / b->stats_drawn, v_gdi / b->stats_drawn,
                (double)v_calls / b->stats_drawn);
    bool a_open;
    double a_queued, a_gap, a_hz;
    long a_dry, a_empty;
    int a_bufs;
    pixp_audio_stats(&a_open, &a_queued, &a_dry, &a_gap, &a_empty, &a_hz, &a_bufs);
    if (a_open)
        fprintf(stderr, "  sound: device took %.0f Hz (%d buffers), %.0f ms queued, ran dry %ld / %ld, "
                        "longest gap %.0f ms\n", a_hz, a_bufs, a_queued, a_dry, a_empty, a_gap);
    if (b->profile && ++b->profile_periods == 5) {   /* every ten seconds */
        FILE *all = fopen("gemu_profile.txt", "w");
        pixp_profile_report(stderr, 12, all);
        if (all) fclose(all);
        b->profile_periods = 0;
    }
    stats_reset(b);
}

static double ms_since(const W32Backend *b, const LARGE_INTEGER *t) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - t->QuadPart) * 1000.0 / (double)b->qpc_freq.QuadPart;
}

/* Draw this frame?  Not when the last one came late, unless the last one
 * wasn't drawn either. */
static bool draw_this_frame(W32Backend *b) {
    double since = b->last_frame.QuadPart ? ms_since(b, &b->last_frame) : 0.0;
    QueryPerformanceCounter(&b->last_frame);
    LONG sleeps = gemu_sleep_count;
    bool waited = sleeps != b->sleeps_seen;   /* paced to its speed: not behind */
    b->sleeps_seen = sleeps;
    if (!b->skip || b->skipped || waited || since < SKIP_LATE_MS || since > SKIP_FLUSH_MS) {
        b->skipped = false;
        return true;
    }
    b->skipped = true;
    return false;
}

static void w32_do_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    W32Backend *b = d->backend;
    LARGE_INTEGER t0, t1;
    if (b->stats) QueryPerformanceCounter(&t0);
    if (draw_this_frame(b)) {
        b->skip_frame = NULL;
        b->skip_px = NULL;
        gemu_video_win32_take_argb(b->video, argb, w, h);
        gemu_video_win32_draw(b->video);
        b->stats_drawn++;
    } else {
        b->skip_frame = argb;              /* the machine's frame: still there until its next */
        b->skip_px = NULL;
        b->skip_w = w;
        b->skip_h = h;
    }
    if (b->stats) {
        QueryPerformanceCounter(&t1);
        stats_frame(b, &t0, &t1);
    }
}

static void w32_do_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                  unsigned mask, int w, int h) {
    W32Backend *b = d->backend;
    LARGE_INTEGER t0, t1;
    if (b->stats) QueryPerformanceCounter(&t0);
    if (draw_this_frame(b)) {
        b->skip_frame = NULL;
        b->skip_px = NULL;
        gemu_video_win32_take_indexed(b->video, px, pal, mask, w, h);
        gemu_video_win32_draw(b->video);
        b->stats_drawn++;
    } else {
        b->skip_frame = NULL;
        b->skip_px = px;                   /* still there until the next frame */
        b->skip_pal = pal;
        b->skip_mask = mask;
        b->skip_w = w;
        b->skip_h = h;
    }
    if (b->stats) {
        QueryPerformanceCounter(&t1);
        stats_frame(b, &t0, &t1);
    }
}

/* a frame not drawn, and no other since: draw it now */
static void draw_skipped(W32Backend *b) {
    if (b->skipped && ms_since(b, &b->last_frame) > SKIP_FLUSH_MS) {
        b->skipped = false;
        if (b->skip_frame) {
            gemu_video_win32_take_argb(b->video, b->skip_frame, b->skip_w, b->skip_h);
            b->skip_frame = NULL;
        } else if (b->skip_px) {
            gemu_video_win32_take_indexed(b->video, b->skip_px, b->skip_pal, b->skip_mask,
                                          b->skip_w, b->skip_h);
            b->skip_px = NULL;
        }
        if (gemu_video_win32_pending(b->video)) gemu_video_win32_draw(b->video);
    }
}

static void poll_window(W32Backend *b) {
    if (b->stats) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        gemu_video_win32_poll();
        QueryPerformanceCounter(&t1);
        b->poll_time.QuadPart += t1.QuadPart - t0.QuadPart;
    } else {
        gemu_video_win32_poll();
    }
}

/* The skip and readout above, and Sleep() to the millisecond. */
static void frames_init(GemuDisplay *d, W32Backend *b) {
    (void)d;
    QueryPerformanceFrequency(&b->qpc_freq);
    gemu_sleep_stats_thread = GetCurrentThreadId();   /* the frame skip counts its waits */
    const char *skip = getenv("GEMU_FRAMESKIP");
    b->skip = gemu_display_frame_skip() && !(skip && strcmp(skip, "0") == 0);
    const char *stats = getenv("GEMU_STATS");
    b->stats = stats && *stats && strcmp(stats, "0") != 0;
    if (b->stats) {
        QueryPerformanceFrequency(&b->stats_freq);
        stats_reset(b);
        if (strcmp(stats, "2") == 0) b->profile = pixp_profile_start();
        HDC screen = GetDC(NULL);
        fprintf(stderr, "gemu: display %dx%d, %d bits per pixel%s\n",
                GetDeviceCaps(screen, HORZRES), GetDeviceCaps(screen, VERTRES),
                GetDeviceCaps(screen, BITSPIXEL) * GetDeviceCaps(screen, PLANES),
                GetSystemMetrics(SM_REMOTESESSION) ? ", Remote Desktop" : "");
        ReleaseDC(NULL, screen);
    }
}

#else /* !GEMU_PIXP: gemu_display.c skips frames and reads out the speed */

static void w32_do_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    W32Backend *b = d->backend;
    gemu_video_win32_take_argb(b->video, argb, w, h);
    gemu_video_win32_draw(b->video);
}

static void w32_do_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                  unsigned mask, int w, int h) {
    W32Backend *b = d->backend;
    gemu_video_win32_take_indexed(b->video, px, pal, mask, w, h);
    gemu_video_win32_draw(b->video);
}

static void draw_skipped(W32Backend *b) { (void)b; }
static void poll_window(W32Backend *b)  { (void)b; gemu_video_win32_poll(); }
static void frames_init(GemuDisplay *d, W32Backend *b) {
    (void)b;
    d->shared_frames = true;
}

#endif /* GEMU_PIXP */

/* ── Detached monitor windows ────────────────────────────────────────────── */

static void w32_do_close_head(GemuDisplay *d, int head) {
    W32Backend *b = d->backend;
    gemu_video_win32_destroy(b->heads[head].video);
    b->heads[head] = (W32Head){ 0 };
    gemu_display_head_closed(d, head);
}

/* Keys typed into a monitor's window go to the machine, as the main
 * window's do; closing it brings the monitor back (at the next poll, not
 * inside its own window procedure). */
static bool on_head_message(void *ud, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *result) {
    W32Head *h = ud;
    *result = 0;
    switch (msg) {
    case WM_CLOSE:
        h->close_requested = true;
        ShowWindow(hwnd, SW_HIDE);
        return true;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP:
    case WM_CHAR: case WM_KILLFOCUS:
        return on_message(h->b, gemu_video_win32_window(h->b->video), msg, wp, lp, result);
    }
    return false;
}

static bool w32_do_detach_head(GemuDisplay *d, int head) {
    W32Backend *b = d->backend;
    const GemuDisplayHead *h = &d->heads[head];
    int scale = gemu_video_win32_get_scale(b->video);
    if (scale < 1) scale = 1;
    int ww = h->width * scale;
    int wh = h->aspect_w > 0 && h->aspect_h > 0 ? ww * h->aspect_h / h->aspect_w : h->height * scale;
    char title[200];
    gemu_window_title(title, sizeof(title), h->name, false);
    W32Head *hw = &b->heads[head];
    *hw = (W32Head){ .b = b, .head = head };
    hw->video = gemu_video_win32_create(&(GemuVideoWin32Spec){
        .title = title, .width = h->width, .height = h->height,
        .window_width = ww, .window_height = wh,
        .aspect_w = h->aspect_w, .aspect_h = h->aspect_h,
        .on_message = on_head_message, .ud = hw,
    });
    return hw->video != NULL;
}

static void w32_do_present_head(GemuDisplay *d, int head, const uint32_t *argb, int w, int h) {
    W32Backend *b = d->backend;
    if (b->heads[head].video && !b->heads[head].close_requested)
        gemu_video_win32_present_argb(b->heads[head].video, argb, w, h);
}

static void w32_do_raise_head(GemuDisplay *d, int head) {
    W32Backend *b = d->backend;
    HWND hwnd = gemu_video_win32_window(b->heads[head].video);
    if (!hwnd) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

static void close_requested_heads(GemuDisplay *d) {
    W32Backend *b = d->backend;
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++)
        if (b->heads[i].close_requested) w32_do_close_head(d, i);
}

static uint32_t w32_do_poll(GemuDisplay *d) {
    W32Backend *b = d->backend;
    /* the presses the last poll saw that were over by then end now */
    int n_late = b->n_late_up;
    b->n_fresh = b->n_late_up = 0;
    if (n_late) {
        SDL_Keycode late[W32_MAX_HELD];
        memcpy(late, b->late_up, (size_t)n_late * sizeof *late);
        for (int i = 0; i < n_late; i++) set_held(b, late[i], false);
        update_actions(b);
    }
    draw_skipped(b);
    poll_window(b);
    close_requested_heads(d);
    gemu_monitor_vc_win32_poll(gemu_video_win32_window(b->video));
    /* Pick up new top-level menus (the monitor is attached after creation). */
    DWORD now = GetTickCount();
    if (b->menubar && now - b->menubar_refreshed >= W32_MENU_REFRESH) {
        if (gemu_menubar_win32_refresh(b->menubar))
            gemu_video_win32_menu_changed(b->video);
        b->menubar_refreshed = now;
    }
    /* d->held is updated by the key messages; the pad's actions on top */
    return d->held | gemu_pad_bindings_poll(&b->pad);
}

static bool w32_do_is_key_held(GemuDisplay *d, const char *name) {
    W32Backend *b = d->backend;
    SDL_Keycode kc = gemu_win32_key_from_name(name);
    return kc != SDLK_UNKNOWN && is_held(b, kc);
}

static void w32_do_set_title(GemuDisplay *d, const char *title) {
    W32Backend *b = d->backend;
    gemu_video_win32_set_title(b->video, title);
}

static void w32_do_set_geometry(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h) {
    W32Backend *b = d->backend;
    gemu_video_win32_set_geometry(b->video, w, h, aspect_w, aspect_h);
}

/* -monitor vc: the monitor has a window of its own (Ctrl+Alt+2) */
static void w32_do_show_console(GemuDisplay *d, bool show) {
    W32Backend *b = d->backend;
    HWND main = gemu_video_win32_window(b->video);
    if (show) gemu_monitor_vc_win32_show(main);
    else if (main) SetForegroundWindow(main);
}

static void w32_do_destroy(GemuDisplay *d) {
    W32Backend *b = d->backend;
    if (!b) return;
    gemu_monitor_vc_win32_close();
    gemu_monitor_vc_set_host(false);
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++)
        gemu_video_win32_destroy(b->heads[i].video);
    gemu_menubar_win32_free(b->menubar);
    gemu_video_win32_destroy(b->video);
    gemu_input_set_free(&b->inputs);
    gemu_pad_bindings_free(&b->pad);
    free(b);
    d->backend = NULL;
    timeEndPeriod(1);
}

/* ── Window menu hooks ───────────────────────────────────────────────────── */

static GemuMenu *build_menubar(void *ud) {
    return gemu_display_build_menubar(ud);
}

static void w32_ui_about(GemuDisplay *d) {
    W32Backend *b = d->backend;
    wchar_t text[1024];
    gemu_win32_utf16(gemu_display_about_text(), text, 1024);
    MessageBoxW(gemu_video_win32_window(b->video), text, L"About GEMU",
                MB_OK | MB_ICONINFORMATION);
}

static void w32_ui_choose_file(GemuDisplay *d, const char *title,
                               void (*done)(void *ud, const char *path), void *ud) {
    W32Backend *b = d->backend;
    /* ANSI, as the paths the machines open with fopen() are */
    char path[MAX_PATH] = "";
    OPENFILENAMEA ofn = {
        .lStructSize = gemu_ofn_size(),   /* 95/98/ME and NT 4: the smaller one */
        .hwndOwner   = gemu_video_win32_window(b->video),
        .lpstrFilter = "All files (*.*)\0*.*\0",
        .lpstrFile   = path,
        .nMaxFile    = sizeof(path),
        .lpstrTitle  = title,
        .Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR,
    };
    release_all_keys(b);
    if (GetOpenFileNameA(&ofn)) done(ud, path);
}

static void w32_ui_choose_item(GemuDisplay *d, const char *title, const char *prompt,
                               const char *accept, char *const *items, int n, int sel,
                               void (*done)(void *ud, int index), void *ud) {
    W32Backend *b = d->backend;
    release_all_keys(b);
    int picked = gemu_list_dialog_win32(gemu_video_win32_window(b->video), title, prompt,
                                        accept, items, n, sel);
    release_all_keys(b);
    done(ud, picked);
}

/* Input > (device): its keys, in a dialog; the machine waits meanwhile */
static int w32_ui_input_pages(GemuDisplay *d) {
    W32Backend *b = d->backend;
    return gemu_input_page_count(&b->inputs);
}

static void w32_ui_input_page_label(GemuDisplay *d, int page, char *buf, size_t len) {
    W32Backend *b = d->backend;
    gemu_input_page_label(&b->inputs, page, buf, len);
}

static void w32_ui_input_config(GemuDisplay *d, int page) {
    W32Backend *b = d->backend;
    release_all_keys(b);
    gemu_input_dialog_win32(gemu_video_win32_window(b->video), &b->inputs, page);
    build_bindings(b);
    release_all_keys(b);
}

static void w32_do_reset_input_bindings(GemuDisplay *d) {
    W32Backend *b = d->backend;
    gemu_input_reset(&b->inputs);
    build_bindings(b);
}

static int w32_ui_get_scale(GemuDisplay *d) {
    W32Backend *b = d->backend;
    return gemu_video_win32_get_scale(b->video);
}

static void w32_ui_set_scale(GemuDisplay *d, int scale) {
    W32Backend *b = d->backend;
    gemu_video_win32_set_scale(b->video, scale);
}

/* The Input menu's pages, when the machine has any bindings to change */
static void w32_offer_input_ui(GemuDisplay *d, W32Backend *b) {
    bool any = gemu_input_page_count(&b->inputs) > 0;
    d->ui_input_pages      = any ? w32_ui_input_pages : NULL;
    d->ui_input_page_label = any ? w32_ui_input_page_label : NULL;
    d->ui_input_config     = any ? w32_ui_input_config : NULL;
    d->do_reset_input_bindings = any ? w32_do_reset_input_bindings : NULL;
}

/* gemu_display_set_input(): a device was plugged in or out */
static void w32_do_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg) {
    W32Backend *b = d->backend;
    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    build_bindings(b);
    gemu_input_set_free(&b->inputs);
    gemu_input_set_init(&b->inputs, cfg);
    w32_offer_input_ui(d, b);
}

/* ── Create ──────────────────────────────────────────────────────────────── */

GemuDisplay *gemu_display_win32_create(const GemuDisplayConfig *cfg) {
    char initial_title[200];
    gemu_window_title(initial_title, sizeof(initial_title), NULL, false);
    W32Backend *b = calloc(1, sizeof(*b));
    GemuDisplay *d = calloc(1, sizeof(*d));
    if (!b || !d) { free(b); free(d); return NULL; }

    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    b->parent      = d;
    b->mouse_x = b->mouse_y = -1;

    /* Window size as SDL's: 1x unless -scale (or the machine) asks for
     * more - but at least W32_MIN_WIDTH wide, room for the menu bar (CHIP-8's
     * 64x32 at 1x wouldn't have it). */
    int w = cfg->fb_width, h = cfg->fb_height;
    int scale = cfg->scale;
    if (!scale && !cfg->window_width) {
        scale = 1;
        while (w * scale < W32_MIN_WIDTH) scale++;
    }
    int ww = cfg->window_width  ? cfg->window_width  : w * (scale ? scale : 1);
    int wh = cfg->window_height ? cfg->window_height : h * (scale ? scale : 1);
    if (!cfg->window_height && cfg->aspect_w > 0 && cfg->aspect_h > 0)
        wh = ww * cfg->aspect_h / cfg->aspect_w;    /* e.g. 720x350 -> 720x540 at 4:3 */

    b->video = gemu_video_win32_create(&(GemuVideoWin32Spec){
        .title         = initial_title,
        .width         = w,
        .height        = h,
        .window_width  = ww,
        .window_height = wh,
        .aspect_w      = cfg->aspect_w,
        .aspect_h      = cfg->aspect_h,
        .on_message    = on_message,
        .ud            = b,
    });
    if (!b->video) { free(b); free(d); return NULL; }

    build_bindings(b);
    gemu_input_set_init(&b->inputs, cfg);

    d->backend        = b;
    d->do_render      = w32_do_render;
    d->do_render_indexed = w32_do_render_indexed;
    d->do_poll        = w32_do_poll;
    d->do_is_key_held = w32_do_is_key_held;
    d->do_set_title   = w32_do_set_title;
    d->do_set_geometry = w32_do_set_geometry;
    d->do_destroy     = w32_do_destroy;
    gemu_window_title(d->title, sizeof(d->title), NULL, false);
    d->pointer.x = d->pointer.y = -1;
    d->ui_about       = w32_ui_about;
    d->ui_choose_file = w32_ui_choose_file;
    d->ui_choose_item = w32_ui_choose_item;
    d->ui_get_scale   = w32_ui_get_scale;
    d->ui_set_scale   = w32_ui_set_scale;
    w32_offer_input_ui(d, b);
    d->do_set_input = w32_do_set_input;
    d->do_detach_head  = w32_do_detach_head;
    d->do_present_head = w32_do_present_head;
    d->do_raise_head   = w32_do_raise_head;
    d->do_close_head   = w32_do_close_head;
    d->do_show_console = w32_do_show_console;
    gemu_monitor_vc_set_host(true);       /* (before the menu bar: View > Monitor) */

    if (gemu_display_show_menubar()) {   /* -display sdl,show-menubar=off */
        b->menubar = gemu_menubar_win32_new(gemu_video_win32_window(b->video), build_menubar, d);
        b->menubar_refreshed = GetTickCount();
        gemu_video_win32_menu_changed(b->video);
    }

    /* Sleep() to the millisecond, not the default 10-15 ms tick: the
     * machines pace their frames with it. */
    timeBeginPeriod(1);

    frames_init(d, b);
    return d;
}
