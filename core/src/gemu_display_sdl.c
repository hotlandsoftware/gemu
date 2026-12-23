#include "gemu_display_priv.h"
#include "gemu/video.h"
#include "gemu/sdl_dll.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* InputMenu lives in gemu-mos/src/vga/ but is included via the build's
 * include path (same hack that lets rca share it). */
#include "input_menu.h"
#include "gemu_menubar_sdl.h"
#include "gemu/monitor_vc.h"
#include "vc_console.h"
#ifdef __APPLE__
#include "gemu_menubar_mac.h"
#endif

#define SDL_MAX_BINDINGS GEMU_DISPLAY_MAX_ACTIONS
#define SDL_CONTROLLER_DEADZONE 16000

typedef struct {
    SDL_GameControllerButton button;
    SDL_GameControllerAxis   axis;
    int                      axis_dir;
    uint32_t                 bit;
} SdlControllerBinding;

typedef struct {
    GemuVideoSdl *video;
    InputMenu    *menu;      /* key/controller binding screen (Input > Configure) */
    GemuMenubar  *menubar;   /* the window's menu bar */
    bool          native_bar; /* -display mac: the system's instead, none in the window */
#ifdef __APPLE__
    GemuMenubarMac *mac_bar;
#endif

    /* key → action bit mapping, built from action table + INI overrides */
    struct { SDL_Keycode key; uint32_t bit; } bindings[SDL_MAX_BINDINGS];
    int n_bindings;
    SdlControllerBinding controller_bindings[SDL_MAX_BINDINGS];
    int n_controller_bindings;
    SDL_GameController *controller;

    /* SDL_SCANCODE_TAB is intercepted for the rebind menu when Tab is not
     * bound to any game action. */
    bool tab_is_action;
    bool menu_plain_key;   /* the menu key (Tab) focuses the menu bar; false on
                              keyboard machines, which use Ctrl+Shift+Tab */

    /* Key-hold tracking: SDL gives us down/up events, not state queries.
     * We keep a compact list of currently-held SDL_Keycodes and their bits. */
    struct { SDL_Keycode key; uint32_t bits; } held[SDL_MAX_BINDINGS * 2];
    int n_held;

    /* An Alt the guest saw go down for a host shortcut (Alt+Tab away,
     * Ctrl+Alt+G, the menu bar) must not reach it as a lone Alt tap: a
     * Windows guest toggles its keyboard menu mode on Alt down/up with no
     * other key down in between, and an application in menu mode stops
     * pumping its own message loop until Esc or a click (Windows Setup
     * froze at "Installing Devices" that way).  Such an Alt is "tainted";
     * its release is preceded by a Ctrl (or Shift) tap, which Windows
     * counts as a key pressed with Alt. */
    bool        alt_tainted;
    int         alt_fix;           /* 2: add the dummy key, 1: then release */
    SDL_Keycode alt_fix_key;
    uint32_t    alt_fix_bits;
    Uint32      focus_gained_at;
    /* The character a Ctrl+key press pushed itself (0: none), so a
     * TEXTINPUT for the same press, where a platform sends one, isn't
     * pushed again. */
    uint32_t    ctrl_raw;

    bool menu_was_open;   /* detect menu close to reload INI */
    const GemuActionDef *action_defs;
    int                  n_actions;
    const char          *ini_section;

    /* Resize snap: record last RESIZED dimensions + time; snap 150ms after
     * the last event so we never call SDL_SetWindowSize mid-drag (which
     * conflicts with the WM's pointer grab on X11 and causes the window to
     * move instead of resize). */
    bool   mouse_captured;
    bool   capture_pointer;
    bool   saw_mouse_motion;

    /* Window size asked for at creation.  Some setups (sdl2-compat on
     * Wayland with fractional scaling) apply the create-time size in device
     * pixels, so it's re-applied once the window is shown - by then
     * SDL_SetWindowSize uses the same units as -scale. */
    int    want_w, want_h;
    int    size_fixups;

    /* Monitors detached into windows of their own (View > Detach) */
    GemuVideoSdl *head_video[GEMU_DISPLAY_MAX_HEADS];

    /* When the machine last sent a frame: while it isn't (paused, halted)
     * poll redraws the last one so menus and resizing keep working. */
    Uint32 last_frame, last_redraw;

    /* -monitor vc: the console shown in the window instead (Ctrl+Alt+2) */
    VcConsole *vc;
    bool       vc_shown;
    uint32_t  *vc_px;
    int        vc_cols, vc_rows, vc_k;
} SdlBackend;

/* ── Binding table ───────────────────────────────────────────────────────── */

static void build_bindings(SdlBackend *b) {
    b->n_bindings   = 0;
    b->n_controller_bindings = 0;
    b->tab_is_action = false;

    for (int i = 0; i < b->n_actions && b->n_bindings < SDL_MAX_BINDINGS; i++) {
        const GemuActionDef *def = &b->action_defs[i];
        char key_name[64];
        gemu_action_key(b->ini_section, def, key_name, sizeof key_name);

        SDL_Keycode kc = SDL_GetKeyFromName(key_name);
        if (kc != SDLK_UNKNOWN) {
            b->bindings[b->n_bindings].key = kc;
            b->bindings[b->n_bindings].bit = def->bit;
            b->n_bindings++;

            if (kc == SDLK_TAB) b->tab_is_action = true;
        }

        char controller_name[64];
        gemu_action_controller(b->ini_section, def, controller_name, sizeof controller_name);

        if (strncmp(controller_name, "Controller ", 11) == 0 &&
            b->n_controller_bindings < SDL_MAX_BINDINGS) {
            const char *name = controller_name + 11;
            size_t len = strlen(name);
            int axis_dir = 0;
            char axis_name[64];
            snprintf(axis_name, sizeof(axis_name), "%s", name);
            if (len > 1 && (axis_name[len - 1] == '+' || axis_name[len - 1] == '-')) {
                axis_dir = axis_name[len - 1] == '-' ? -1 : 1;
                axis_name[len - 1] = '\0';
            }

            if (axis_dir) {
                SDL_GameControllerAxis axis = SDL_GameControllerGetAxisFromString(axis_name);
                if (axis != SDL_CONTROLLER_AXIS_INVALID) {
                    b->controller_bindings[b->n_controller_bindings++] = (SdlControllerBinding){
                        .button = SDL_CONTROLLER_BUTTON_INVALID,
                        .axis = axis,
                        .axis_dir = axis_dir,
                        .bit = def->bit,
                    };
                }
            } else {
                SDL_GameControllerButton button = SDL_GameControllerGetButtonFromString(name);
                if (button != SDL_CONTROLLER_BUTTON_INVALID) {
                    b->controller_bindings[b->n_controller_bindings++] = (SdlControllerBinding){
                        .button = button,
                        .axis = SDL_CONTROLLER_AXIS_INVALID,
                        .axis_dir = 0,
                        .bit = def->bit,
                    };
                }
            }
        }
    }
}

static uint32_t key_to_bits(const SdlBackend *b, SDL_Keycode kc) {
    for (int i = 0; i < b->n_bindings; i++)
        if (b->bindings[i].key == kc) return b->bindings[i].bit;
    return 0;
}

/* ── Held-key tracking ───────────────────────────────────────────────────── */

static void held_set(SdlBackend *b, SDL_Keycode kc, uint32_t bits, bool down) {
    for (int i = 0; i < b->n_held; i++) {
        if (b->held[i].key != kc) continue;
        if (down) b->held[i].bits = bits;
        else      b->held[i].bits = 0;
        return;
    }
    if (down && b->n_held < (int)(sizeof(b->held)/sizeof(b->held[0]))) {
        b->held[b->n_held].key  = kc;
        b->held[b->n_held].bits = bits;
        b->n_held++;
    }
}

static uint32_t held_mask(const SdlBackend *b) {
    uint32_t m = 0;
    for (int i = 0; i < b->n_held; i++) m |= b->held[i].bits;
    return m;
}

static bool is_alt(SDL_Keycode kc) {
    return kc == SDLK_LALT || kc == SDLK_RALT;
}

/* The guest currently sees an Alt key down. */
static bool alt_held(const SdlBackend *b) {
    for (int i = 0; i < b->n_held; i++)
        if (is_alt(b->held[i].key) && b->held[i].bits) return true;
    return false;
}

/* The window is losing (or has lost) keyboard focus: SDL queues the key
 * releases it synthesizes for held keys ahead of the FOCUS_LOST event, and
 * updates the window flags while pumping. */
static bool losing_focus(SDL_Window *win) {
    if (!win || !(SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS))
        return true;
    SDL_Event pending[32];
    int n = SDL_PeepEvents(pending, 32, SDL_PEEKEVENT, SDL_WINDOWEVENT, SDL_WINDOWEVENT);
    for (int i = 0; i < n; i++)
        if (pending[i].window.event == SDL_WINDOWEVENT_FOCUS_LOST)
            return true;
    return false;
}

/* A host shortcut used the keys held right now: any Alt among them must not
 * end as a lone tap in the guest. */
static void taint_alt(SdlBackend *b) {
    if (alt_held(b)) b->alt_tainted = true;
}

static void open_first_controller(SdlBackend *b) {
    if (b->controller) return;
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        if (!SDL_IsGameController(i)) continue;
        b->controller = SDL_GameControllerOpen(i);
        if (b->controller) {
            SDL_Log("game controller: %s", SDL_GameControllerName(b->controller));
            break;
        }
    }
}

static uint32_t controller_mask(const SdlBackend *b) {
    if (!b->controller) return 0;
    uint32_t mask = 0;
    for (int i = 0; i < b->n_controller_bindings; i++) {
        if (b->controller_bindings[i].button != SDL_CONTROLLER_BUTTON_INVALID) {
            if (SDL_GameControllerGetButton(b->controller, b->controller_bindings[i].button))
                mask |= b->controller_bindings[i].bit;
        } else if (b->controller_bindings[i].axis != SDL_CONTROLLER_AXIS_INVALID) {
            Sint16 v = SDL_GameControllerGetAxis(b->controller, b->controller_bindings[i].axis);
            if ((b->controller_bindings[i].axis_dir < 0 && v < -SDL_CONTROLLER_DEADZONE) ||
                (b->controller_bindings[i].axis_dir > 0 && v >  SDL_CONTROLLER_DEADZONE))
                mask |= b->controller_bindings[i].bit;
        }
    }
    return mask;
}

/* ── Raw key encoding: SDL keycode → UTF-32 codepoint (0 = ignore) ──────── */

static uint32_t sdl_to_raw(SDL_Keycode kc) {
    /* Printable ASCII: SDL keycodes for a-z, 0-9, symbols are their codepoints */
    if (kc >= 0x20 && kc <= 0x7e) return (uint32_t)kc;
    switch (kc) {
    case SDLK_RETURN:    return '\r';
    case SDLK_BACKSPACE: return '\b';
    case SDLK_TAB:       return '\t';
    case SDLK_ESCAPE:    return 0x1b;
    case SDLK_DELETE:    return 0x7f;
    default:             return 0;
    }
}

/* ── Backend callbacks ───────────────────────────────────────────────────── */

static void sdl_do_set_title(GemuDisplay *d, const char *title);

static void sdl_do_set_geometry(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h) {
    SdlBackend *b = d->backend;
    gemu_video_sdl_set_geometry(b->video, w, h, aspect_w, aspect_h);
}

/* ── Detached monitor windows ────────────────────────────────────────────── */

static int ui_get_scale(GemuDisplay *d);

static bool sdl_do_detach_head(GemuDisplay *d, int head) {
    SdlBackend *b = d->backend;
    const GemuDisplayHead *h = &d->heads[head];
    int scale = ui_get_scale(d);
    if (scale < 1) scale = 1;
    int ww = h->width * scale;
    int wh = h->aspect_w > 0 && h->aspect_h > 0 ? ww * h->aspect_h / h->aspect_w
                                                : h->height * scale;
    char title[200];
    gemu_window_title(title, sizeof(title), h->name, false);
    b->head_video[head] = gemu_video_sdl_create(&(GemuVideoSdlSpec){
        .title = title, .width = h->width, .height = h->height,
        .window_width = ww, .window_height = wh,
        .aspect_w = h->aspect_w, .aspect_h = h->aspect_h,
        .log_prefix = "gemu",
    });
    return b->head_video[head] != NULL;
}

static void sdl_do_present_head(GemuDisplay *d, int head, const uint32_t *argb, int w, int h) {
    SdlBackend *b = d->backend;
    gemu_video_sdl_present_argb(b->head_video[head], argb, w, h);
}

static void sdl_do_raise_head(GemuDisplay *d, int head) {
    SdlBackend *b = d->backend;
    SDL_Window *win = gemu_video_sdl_get_window(b->head_video[head]);
    if (win) SDL_RaiseWindow(win);
}

static void sdl_do_close_head(GemuDisplay *d, int head) {
    SdlBackend *b = d->backend;
    gemu_video_sdl_destroy(b->head_video[head]);
    b->head_video[head] = NULL;
    gemu_display_head_closed(d, head);
}

/* The window an event is for (0 = none, e.g. controller events). */
static Uint32 event_window(const SDL_Event *ev) {
    switch (ev->type) {
    case SDL_WINDOWEVENT:     return ev->window.windowID;
    case SDL_KEYDOWN:
    case SDL_KEYUP:           return ev->key.windowID;
    case SDL_TEXTINPUT:       return ev->text.windowID;
    case SDL_MOUSEMOTION:     return ev->motion.windowID;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:   return ev->button.windowID;
    case SDL_MOUSEWHEEL:      return ev->wheel.windowID;
    default:                  return 0;
    }
}

/* A detached monitor's window (keys typed there go to the guest). */
static bool own_window(const SdlBackend *b, Uint32 id) {
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++) {
        SDL_Window *w = gemu_video_sdl_get_window(b->head_video[i]);
        if (w && SDL_GetWindowID(w) == id) return true;
    }
    return false;
}

/* The detached monitor whose window an event is for, or -1. */
static int event_head(const SdlBackend *b, const SDL_Event *ev) {
    Uint32 id;
    switch (ev->type) {
    case SDL_WINDOWEVENT:     id = ev->window.windowID; break;
    case SDL_MOUSEMOTION:     id = ev->motion.windowID; break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:   id = ev->button.windowID; break;
    case SDL_MOUSEWHEEL:      id = ev->wheel.windowID;  break;
    default:                  return -1;
    }
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++) {
        SDL_Window *w = gemu_video_sdl_get_window(b->head_video[i]);
        if (w && SDL_GetWindowID(w) == id) return i;
    }
    return -1;
}

/* Reflect mouse-capture state in the window title - capturing hides the OS
 * cursor and grabs it, which is confusing without a visible hint for how to
 * get it back. */
static void sdl_update_capture_title(GemuDisplay *d, SdlBackend *b) {
    char title[200];
    if (b->mouse_captured)
        snprintf(title, sizeof(title), "%s - Press Ctrl+Alt+G To Release Input",
                 d->title[0] ? d->title : "GEMU");
    else
        snprintf(title, sizeof(title), "%s", d->title[0] ? d->title : "GEMU");
    sdl_do_set_title(d, title);
}

static void sdl_set_mouse_captured(GemuDisplay *d, SdlBackend *b, bool captured) {
    SDL_SetRelativeMouseMode(captured ? SDL_TRUE : SDL_FALSE);
    SDL_CaptureMouse(captured ? SDL_TRUE : SDL_FALSE);
    b->mouse_captured = captured;
    if (!captured) {
        d->pointer.x = d->pointer.y = -1;
        d->pointer.rel_x = d->pointer.rel_y = 0;
        d->pointer.button = false;
        d->pointer.pressed = false;
        d->pointer.right_button = false;
        d->pointer.right_pressed = false;
        SDL_GetRelativeMouseState(NULL, NULL); /* drop any pending warp/grab delta */
    }
    sdl_update_capture_title(d, b);
}

static void sdl_do_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    SdlBackend *b = d->backend;
    gemu_video_sdl_present_argb(b->video, argb, w, h);
    b->last_frame = SDL_GetTicks();
}

static void sdl_do_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                  unsigned mask, int w, int h) {
    SdlBackend *b = d->backend;
    gemu_video_sdl_present_indexed(b->video, px, pal, mask, w, h);
    b->last_frame = SDL_GetTicks();
}

/* No frame from the machine for a while (it's paused or halted, and most
 * machines skip drawing then): redraw the last one ~30 times a second, so
 * the menu bar, its dialogs and window resizes still show. */
static void redraw_if_idle(SdlBackend *b) {
    Uint32 now = SDL_GetTicks();
    if (now - b->last_frame < 100 || now - b->last_redraw < 33) return;
    b->last_redraw = now;
    gemu_video_sdl_redraw(b->video);
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++)
        if (b->head_video[i]) gemu_video_sdl_redraw(b->head_video[i]);
}

/* Keep the window wide enough for every menu title: a narrow machine (the
 * NES's 256 pixels at 1x) would otherwise cut the bar off.  The bar's
 * titles can change (Blocks appears once drives exist), and a resolution
 * change resets the minimum size, so this is checked every frame.  The
 * picture keeps its shape, centred between bars. */
static void fit_menubar(SdlBackend *b, SDL_Window *win, int win_w, int win_h, int out_w, int out_h) {
    if (!win || !b->menubar || out_w <= 0 || win_w <= 0) return;
    int need = gemu_menubar_width(b->menubar, out_h);
    if (need <= 0) return;
    need = (need * win_w + out_w - 1) / out_w;          /* output pixels -> window units (HiDPI) */
    int min_w = 0, min_h = 0;
    SDL_GetWindowMinimumSize(win, &min_w, &min_h);
    if (min_w < need) SDL_SetWindowMinimumSize(win, need, min_h);
    Uint32 flags = SDL_GetWindowFlags(win);
    if (win_w < need && !(flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)))
        SDL_SetWindowSize(win, need, win_h);
}

/* ── The monitor console (-monitor vc) ───────────────────────────────────── */

static int menubar_height(const SdlBackend *b, int out_h);

/* Draw the console when it changed, or the window did (force). */
static void vc_draw(SdlBackend *b, bool force) {
    SDL_Window *win = gemu_video_sdl_get_window(b->video);
    int win_w = 0, win_h = 0, out_w = 0, out_h = 0;
    if (win) SDL_GetWindowSize(win, &win_w, &win_h);
    SDL_GetRendererOutputSize(gemu_video_sdl_get_renderer(b->video), &out_w, &out_h);
    int k = win_w > 0 && out_w >= 2 * win_w ? out_w / win_w : 1;    /* HiDPI */
    int cols = out_w / (VC_CHAR_W * k), rows = (out_h - menubar_height(b, out_h)) / (VC_CHAR_H * k);
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (cols != b->vc_cols || rows != b->vc_rows || k != b->vc_k || !b->vc_px) {
        uint32_t *px = realloc(b->vc_px, (size_t)cols * rows * VC_CHAR_W * VC_CHAR_H * sizeof(*px));
        if (!px) return;
        b->vc_px = px;
        b->vc_cols = cols;
        b->vc_rows = rows;
        b->vc_k = k;
        force = true;
    }
    if (vc_console_sync(b->vc, SDL_GetTicks()) || force) {
        vc_console_render(b->vc, b->vc_px, cols, rows);
        gemu_video_sdl_show_alt(b->video, b->vc_px, cols * VC_CHAR_W, rows * VC_CHAR_H, k);
    }
}

static void sdl_set_mouse_captured(GemuDisplay *d, SdlBackend *b, bool captured);

static void sdl_do_show_console(GemuDisplay *d, bool show) {
    SdlBackend *b = d->backend;
    if (show == b->vc_shown) return;
    if (show) {
        if (!b->vc && !(b->vc = vc_console_new())) return;
        if (b->mouse_captured) sdl_set_mouse_captured(d, b, false);
        b->n_held = 0;                /* the machine's keys go up */
        b->vc_shown = d->console_shown = true;
        vc_draw(b, true);
    } else {
        b->vc_shown = d->console_shown = false;
        gemu_video_sdl_show_alt(b->video, NULL, 0, 0, 0);
    }
}

/* An event while the console shows: true if it was the console's. */
static bool vc_event(SdlBackend *b, const SDL_Event *ev) {
    switch (ev->type) {
    case SDL_TEXTINPUT:
        vc_console_text(b->vc, ev->text.text);
        return true;
    case SDL_KEYDOWN: {
        SDL_Keycode kc = ev->key.keysym.sym;
        bool ctrl = (ev->key.keysym.mod & KMOD_CTRL) != 0;
        switch (kc) {
        case SDLK_RETURN: case SDLK_KP_ENTER: vc_console_key(b->vc, VC_KEY_ENTER); break;
        case SDLK_BACKSPACE: vc_console_key(b->vc, VC_KEY_BACKSPACE); break;
        case SDLK_DELETE:    vc_console_key(b->vc, VC_KEY_DELETE); break;
        case SDLK_LEFT:      vc_console_key(b->vc, VC_KEY_LEFT); break;
        case SDLK_RIGHT:     vc_console_key(b->vc, VC_KEY_RIGHT); break;
        case SDLK_HOME:      vc_console_key(b->vc, VC_KEY_HOME); break;
        case SDLK_END:       vc_console_key(b->vc, VC_KEY_END); break;
        case SDLK_UP:        vc_console_key(b->vc, ctrl ? VC_KEY_SCROLL_UP : VC_KEY_UP); break;
        case SDLK_DOWN:      vc_console_key(b->vc, ctrl ? VC_KEY_SCROLL_DOWN : VC_KEY_DOWN); break;
        case SDLK_PAGEUP:    vc_console_key(b->vc, VC_KEY_PAGE_UP); break;
        case SDLK_PAGEDOWN:  vc_console_key(b->vc, VC_KEY_PAGE_DOWN); break;
        case SDLK_u:         if (ctrl) vc_console_key(b->vc, VC_KEY_KILL); break;
        default: break;
        }
        return true;
    }
    case SDL_KEYUP:
        return false;    /* (the machine's held keys were let go already) */
    case SDL_MOUSEMOTION: case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEWHEEL:
        if (ev->type == SDL_MOUSEWHEEL)
            vc_console_key(b->vc, ev->wheel.y > 0 ? VC_KEY_SCROLL_UP : VC_KEY_SCROLL_DOWN);
        return true;
    default:
        return false;
    }
}

static uint32_t sdl_do_poll(GemuDisplay *d) {
    SdlBackend *b = d->backend;
    SDL_Window *win = gemu_video_sdl_get_window(b->video);
    bool focused = win && (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) != 0;

    /* Detect menu close → reload INI bindings */
    bool menu_open = b->menu && input_menu_is_open(b->menu);
    if (b->menu_was_open && !menu_open)
        build_bindings(b);
    b->menu_was_open = menu_open;

    int win_w = 0, win_h = 0, out_w = 0, out_h = 0;
    if (win) SDL_GetWindowSize(win, &win_w, &win_h);
    SDL_GetRendererOutputSize(gemu_video_sdl_get_renderer(b->video), &out_w, &out_h);
    fit_menubar(b, win, win_w, win_h, out_w, out_h);

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        /* A detached monitor's window: closing it brings the monitor back;
         * its mouse events aren't the main window's.  (Keys typed into it
         * go to the guest as usual.) */
        int dh = event_head(b, &ev);
        if (dh >= 0) {
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE)
                sdl_do_close_head(d, dh);
            continue;
        }
        /* Some other window of ours (e.g. the hex editor, which reads its
         * own events with an SDL event watch): not for the guest. */
        Uint32 ev_win = event_window(&ev);
        if (ev_win && win && ev_win != SDL_GetWindowID(win) && !own_window(b, ev_win))
            continue;

        /* The binding screen swallows all events while open */
        if (menu_open) {
            input_menu_handle_event(b->menu, &ev);
            menu_open = input_menu_is_open(b->menu);
            continue;
        }

        /* Ctrl+Alt+G releases a captured mouse, as in QEMU */
        if (ev.type == SDL_KEYDOWN && b->mouse_captured && ev.key.keysym.sym == SDLK_g &&
            (ev.key.keysym.mod & KMOD_CTRL) && (ev.key.keysym.mod & KMOD_ALT)) {
            sdl_set_mouse_captured(d, b, false);
            taint_alt(b);
            continue;
        }

        /* Ctrl+Alt+1..9 switches monitors, then the monitor console
         * (-monitor vc), as QEMU's consoles */
        if (ev.type == SDL_KEYDOWN &&
            (ev.key.keysym.mod & KMOD_CTRL) && (ev.key.keysym.mod & KMOD_ALT) &&
            ev.key.keysym.sym >= SDLK_1 && ev.key.keysym.sym <= SDLK_9 &&
            gemu_display_console_key(d, ev.key.keysym.sym - SDLK_1)) {
            taint_alt(b);
            continue;
        }

        /* Ctrl+Alt with +, - or 0: View's Zoom In, Zoom Out, Best Fit */
        if (ev.type == SDL_KEYDOWN &&
            (ev.key.keysym.mod & KMOD_CTRL) && (ev.key.keysym.mod & KMOD_ALT)) {
            SDL_Keycode k = ev.key.keysym.sym;
            int ch = k == SDLK_KP_PLUS || k == SDLK_PLUS ? '+' : k == SDLK_KP_MINUS ? '-'
                   : k == SDLK_KP_0 ? '0' : k == SDLK_EQUALS || k == SDLK_MINUS || k == SDLK_0
                   ? (int)k : 0;
            if (ch && gemu_display_zoom_key(d, ch)) {
                taint_alt(b);
                continue;
            }
        }

        /* A captured mouse belongs to the guest.  (SDL still tracks a hidden
         * cursor in relative mode, pinned to the window's edges, so near the
         * top it would otherwise land on the menu bar and the bar would take
         * the guest's clicks.) */
        bool guest_mouse = b->mouse_captured &&
            (ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN ||
             ev.type == SDL_MOUSEBUTTONUP || ev.type == SDL_MOUSEWHEEL);
        if (b->menubar && !guest_mouse) {
            /* The menu key - Ctrl+Shift+Tab on every machine, the binding
             * screen's "Menu" key (Tab) or controller button where the guest
             * has no keyboard to type it on - puts focus on the menu bar. */
            bool combo = ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_TAB &&
                         (ev.key.keysym.mod & KMOD_CTRL) && (ev.key.keysym.mod & KMOD_SHIFT);
            bool own_key = b->menu && (b->menu_plain_key || ev.type != SDL_KEYDOWN) &&
                           input_menu_event_opens(b->menu, &ev);
            if (!gemu_menubar_active(b->menubar) && (combo || own_key)) {
                gemu_menubar_focus(b->menubar);
                taint_alt(b);
                continue;
            }
            if (gemu_menubar_handle_event(b->menubar, &ev, win_w, win_h, out_w, out_h)) {
                if (ev.type == SDL_KEYDOWN)
                    taint_alt(b);
                menu_open = b->menu && input_menu_is_open(b->menu);   /* Input > Configure */
                continue;
            }
        }

        /* The console takes the keys typed, and the machine has none of
         * the mouse */
        if (b->vc_shown && vc_event(b, &ev))
            continue;

        switch (ev.type) {
        case SDL_CONTROLLERDEVICEADDED:
            open_first_controller(b);
            break;

        case SDL_CONTROLLERDEVICEREMOVED:
            if (b->controller) {
                SDL_GameControllerClose(b->controller);
                b->controller = NULL;
            }
            open_first_controller(b);
            break;

        case SDL_QUIT:
            d->quit = true;
            break;

        case SDL_WINDOWEVENT:
            if ((ev.window.event == SDL_WINDOWEVENT_SHOWN ||
                 ev.window.event == SDL_WINDOWEVENT_EXPOSED) && b->size_fixups < 2) {
                SDL_Window *win = gemu_video_sdl_get_window(b->video);
                int cw = 0, ch = 0;
                b->size_fixups++;
                if (win && ev.window.windowID == SDL_GetWindowID(win)) {
                    SDL_GetWindowSize(win, &cw, &ch);
                    if (cw != b->want_w || ch != b->want_h)
                        SDL_SetWindowSize(win, b->want_w, b->want_h);
                }
            }
            if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                taint_alt(b);
            if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
                b->focus_gained_at = SDL_GetTicks() | 1;
            if (ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                /* Only quit if it's the main (NES) window being closed.
                 * Closing a secondary window (e.g. ROB display) must not
                 * terminate the emulator - that window handles itself. */
                SDL_Window *main_win = gemu_video_sdl_get_window(b->video);
                if (!main_win ||
                    ev.window.windowID == SDL_GetWindowID(main_win))
                    d->quit = true;
            }
            break;

        case SDL_MOUSEMOTION:
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            if (!b->capture_pointer || b->mouse_captured)
                gemu_video_sdl_mouse_logical(b->video,
                                             &d->pointer.x, &d->pointer.y);
            else
                d->pointer.x = d->pointer.y = -1;
            if (ev.type == SDL_MOUSEMOTION && focused &&
                (!b->capture_pointer || b->mouse_captured)) {
                d->pointer.rel_x += ev.motion.xrel;
                d->pointer.rel_y += ev.motion.yrel;
                b->saw_mouse_motion = true;
            }
            if (ev.type == SDL_MOUSEBUTTONDOWN &&
                ev.button.button == SDL_BUTTON_MIDDLE) {
                bool ctrl = (SDL_GetModState() & KMOD_CTRL) != 0;
                if (ctrl && b->mouse_captured) {
                    sdl_set_mouse_captured(d, b, false);
                } else if (!ctrl && !b->mouse_captured) {
                    sdl_set_mouse_captured(d, b, true);
                }
            }
            if (ev.type == SDL_MOUSEBUTTONDOWN &&
                ev.button.button == SDL_BUTTON_LEFT) {
                if (b->capture_pointer && !b->mouse_captured) {
                    sdl_set_mouse_captured(d, b, true);
                } else if (!b->capture_pointer) {
                    SDL_CaptureMouse(SDL_TRUE);
                }
                d->pointer.button = true;
                d->pointer.pressed = true;
            }
            if (ev.type == SDL_MOUSEBUTTONUP &&
                ev.button.button == SDL_BUTTON_LEFT) {
                d->pointer.button = false;
                if (!b->capture_pointer && !b->mouse_captured)
                    SDL_CaptureMouse(SDL_FALSE);
            }
            if (ev.type == SDL_MOUSEBUTTONDOWN &&
                ev.button.button == SDL_BUTTON_RIGHT) {
                if (b->capture_pointer && !b->mouse_captured) {
                    sdl_set_mouse_captured(d, b, true);
                }
                d->pointer.right_button = true;
                d->pointer.right_pressed = true;
            }
            if (ev.type == SDL_MOUSEBUTTONUP &&
                ev.button.button == SDL_BUTTON_RIGHT) {
                d->pointer.right_button = false;
            }
            break;

        case SDL_KEYDOWN: {
            SDL_Keycode kc = ev.key.keysym.sym;

            uint32_t bits = key_to_bits(b, kc);
            held_set(b, kc, bits, true);
            /* Alt still held from an Alt+Tab back into the window (SDL
             * reports held modifiers on focus), or pressed while unfocused. */
            if (is_alt(kc) && (losing_focus(win) ||
                               (b->focus_gained_at && SDL_GetTicks() - b->focus_gained_at < 300)))
                b->alt_tainted = true;

            /* Raw queue: only push special keys here; printable characters
             * come from SDL_TEXTINPUT (which is layout-correct and avoids
             * double-pushing the same key press). */
            uint32_t cp = sdl_to_raw(kc);
            b->ctrl_raw = 0;
            if (cp && (cp < 0x20 || cp == 0x7f))
                gemu_display_push_raw(d, cp);
            /* Ctrl+C and the like: SDL drops the control character a
             * Ctrl+letter types, so no TEXTINPUT comes and the letter
             * would never reach the machine.  Push the key's own character,
             * as the GTK and VNC displays do; the machine sees Ctrl held
             * (an action) and makes the combination of the two.  Not with
             * Alt or GUI: AltGr is Ctrl+Alt on Windows and types text. */
            else if (cp && (ev.key.keysym.mod & KMOD_CTRL) &&
                     !(ev.key.keysym.mod & (KMOD_ALT | KMOD_GUI))) {
                gemu_display_push_raw(d, cp);
                b->ctrl_raw = cp;
            }
            break;
        }

        case SDL_KEYUP: {
            SDL_Keycode kc = ev.key.keysym.sym;
            /* SDL releases every held key when the window loses focus. */
            if (is_alt(kc) && losing_focus(win))
                taint_alt(b);
            if (is_alt(kc) && b->alt_tainted && !b->alt_fix && alt_held(b)) {
                uint32_t held = held_mask(b);
                uint32_t ctrl = key_to_bits(b, SDLK_LCTRL), shift = key_to_bits(b, SDLK_LSHIFT);
                uint32_t dummy = ctrl && !(held & ctrl) ? ctrl : shift && !(held & shift) ? shift : 0;
                if (dummy) {
                    b->alt_fix = 2;
                    b->alt_fix_key = kc;
                    b->alt_fix_bits = dummy;
                    break;   /* Alt stays down until the dummy key went by */
                }
            }
            held_set(b, kc, key_to_bits(b, kc), false);
            if (!alt_held(b))
                b->alt_tainted = false;
            break;
        }

        case SDL_TEXTINPUT:
            /* TEXTINPUT delivers layout-correct UTF-8 for printable keys.
             * Decode the first codepoint and push it as raw input. */
            {
                const unsigned char *u = (const unsigned char *)ev.text.text;
                uint32_t cp = 0;
                if      (u[0] < 0x80)  cp = u[0];
                else if (u[0] < 0xe0)  cp = ((u[0]&0x1f)<<6)|(u[1]&0x3f);
                else if (u[0] < 0xf0)  cp = ((u[0]&0x0f)<<12)|((u[1]&0x3f)<<6)|(u[2]&0x3f);
                else                   cp = ((u[0]&0x07)<<18)|((u[1]&0x3f)<<12)|((u[2]&0x3f)<<6)|(u[3]&0x3f);
                uint32_t pushed = b->ctrl_raw;
                b->ctrl_raw = 0;
                if (cp >= 0x20 && cp != 0x7f &&
                    !(pushed && (cp == pushed || cp == (pushed ^ 0x20))))
                    gemu_display_push_raw(d, cp);
            }
            break;


        default:
            break;
        }
    }

    if (b->capture_pointer) {
        int rx = 0, ry = 0;
        SDL_GetRelativeMouseState(&rx, &ry); /* always drain, even unfocused,
                                              * so focus regaining doesn't
                                              * deliver a stale motion burst */
        if (!b->saw_mouse_motion && focused && b->mouse_captured) {
            d->pointer.rel_x += rx;
            d->pointer.rel_y += ry;
        }
    }
    b->saw_mouse_motion = false;

    /* Check InputMenu for quit / reset requests */
    if (b->menu) {
        if (input_menu_quit_requested(b->menu)) {
            d->quit = true;
            input_menu_clear_actions(b->menu);
        }
        if (input_menu_reset_requested(b->menu)) {
            d->reset = true;
            input_menu_clear_actions(b->menu);
        }
    }

#ifdef __APPLE__
    gemu_menubar_mac_poll(b->mac_bar);
#endif
    if (b->vc_shown) vc_draw(b, false);
    redraw_if_idle(b);
    /* A tainted Alt's release, one poll per step so the machine sees each
     * edge: the dummy key goes down with Alt still held, then both go up. */
    uint32_t extra = 0;
    if (b->alt_fix == 2) {
        extra = b->alt_fix_bits;
        b->alt_fix = 1;
    } else if (b->alt_fix == 1) {
        held_set(b, b->alt_fix_key, 0, false);
        b->alt_fix = 0;
        if (!alt_held(b))
            b->alt_tainted = false;
    }
    return held_mask(b) | controller_mask(b) | extra;
}

static bool sdl_do_is_key_held(GemuDisplay *d, const char *name) {
    /* Keys pressed to drive the menu aren't the guest's. */
    SdlBackend *b = d->backend;
    if ((b->menu && input_menu_is_open(b->menu)) || gemu_menubar_active(b->menubar) ||
        b->vc_shown) return false;
    SDL_Keycode kc = SDL_GetKeyFromName(name);
    if (kc == SDLK_UNKNOWN) return false;
    SDL_Scancode sc = SDL_GetScancodeFromKey(kc);
    if (sc == SDL_SCANCODE_UNKNOWN) return false;
    int numkeys = 0;
    const uint8_t *state = SDL_GetKeyboardState(&numkeys);
    return (int)sc < numkeys && state[sc];
}


static void sdl_do_reset_input_bindings(GemuDisplay *d) {
    SdlBackend *b = d->backend;
    if (!b->menu) return;
    input_menu_reset_keys(b->menu);
    build_bindings(b);
}

static void sdl_do_set_title(GemuDisplay *d, const char *title) {
    SdlBackend *b = d->backend;
    SDL_Window *win = b && b->video ? gemu_video_sdl_get_window(b->video) : NULL;
    if (win) SDL_SetWindowTitle(win, title ? title : "GEMU");
}

static void sdl_do_destroy(GemuDisplay *d) {
    SdlBackend *b = d->backend;
    if (!b) return;
    if (b->menu)  input_menu_destroy(b->menu);
    gemu_menubar_destroy(b->menubar);
#ifdef __APPLE__
    gemu_menubar_mac_destroy(b->mac_bar);
#endif
    if (b->controller) SDL_GameControllerClose(b->controller);
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++)
        if (b->head_video[i]) gemu_video_sdl_destroy(b->head_video[i]);
    if (b->video) gemu_video_sdl_destroy(b->video);
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    vc_console_free(b->vc);
    free(b->vc_px);
    gemu_monitor_vc_set_host(false);
    free(b);
    d->backend = NULL;
}

/* ── Menus: overlay drawing and the UI the menu bar can open ──────────────── */

/* The menu bar's height above the picture: none with show-menubar=off or
 * the native bar. */
static int no_menubar_height(int out_h) { (void)out_h; return 0; }

static int menubar_height(const SdlBackend *b, int out_h) {
    return gemu_display_show_menubar() && !b->native_bar ? gemu_menubar_height(out_h) : 0;
}

static void menu_overlay_cb(void *ud, SDL_Renderer *r, int pixel_scale) {
    SdlBackend *b = ud;
    gemu_menubar_render(b->menubar, r);
    if (b->menu) input_menu_render(b->menu, r, pixel_scale);
}

static void ui_about(GemuDisplay *d) {
    SdlBackend *b = d->backend;
    gemu_menubar_about(b->menubar, gemu_display_about_text());
}

static void ui_choose_file(GemuDisplay *d, const char *title,
                           void (*done)(void *ud, const char *path), void *ud) {
    SdlBackend *b = d->backend;
    gemu_menubar_choose_file(b->menubar, title, done, ud);
}

static void ui_choose_item(GemuDisplay *d, const char *title, const char *prompt,
                           const char *accept, char *const *items, int n, int sel,
                           void (*done)(void *ud, int index), void *ud) {
    SdlBackend *b = d->backend;
    gemu_menubar_choose_item(b->menubar, title, prompt, accept, items, n, sel, done, ud);
}

#ifdef __APPLE__
/* -display mac's: native, the machine waiting while one is open */
static void mac_ui_about(GemuDisplay *d) { (void)d; gemu_mac_about(); }

static void mac_ui_choose_file(GemuDisplay *d, const char *title,
                               void (*done)(void *ud, const char *path), void *ud) {
    (void)d;
    gemu_mac_choose_file(title, done, ud);
}

static void mac_ui_choose_item(GemuDisplay *d, const char *title, const char *prompt,
                               const char *accept, char *const *items, int n, int sel,
                               void (*done)(void *ud, int index), void *ud) {
    (void)d;
    done(ud, gemu_mac_choose_item(title, prompt, accept, items, n, sel));
}
#endif

static int ui_input_pages(GemuDisplay *d) {
    SdlBackend *b = d->backend;
    return input_menu_page_count(b->menu);
}

static void ui_input_page_label(GemuDisplay *d, int page, char *buf, size_t len) {
    SdlBackend *b = d->backend;
    input_menu_page_label(b->menu, page, buf, len);
}

static void ui_input_config(GemuDisplay *d, int page) {
    SdlBackend *b = d->backend;
    input_menu_open_page(b->menu, page);
}

/* Window scale = window width / framebuffer width (0 if not a whole
 * multiple, i.e. the user resized freely). */
static int ui_get_scale(GemuDisplay *d) {
    SdlBackend *b = d->backend;
    SDL_Window *win = gemu_video_sdl_get_window(b->video);
    int fw = gemu_video_sdl_width(b->video), w = 0, h = 0;
    if (!win || fw <= 0) return 0;
    SDL_GetWindowSize(win, &w, &h);
    return w % fw == 0 ? w / fw : 0;
}

static void sdl_do_set_zoom(GemuDisplay *d, int zoom) {
    SdlBackend *b = d->backend;
    gemu_video_sdl_set_zoom(b->video, zoom);
}

static void ui_set_scale(GemuDisplay *d, int scale) {
    SdlBackend *b = d->backend;
    SDL_Window *win = gemu_video_sdl_get_window(b->video);
    if (!win || scale < 1) return;
    int w = gemu_video_sdl_width(b->video) * scale;
    int h = gemu_video_sdl_shown_height(b->video, w);
    SDL_SetWindowSize(win, w, h + menubar_height(b, h));
}

/* The InputMenu: every window has one (at minimum: Reset / Close Menu /
 * Quit), opened with Tab, or Ctrl+Shift+Tab on keyboard machines
 * (no_menu) where Tab is the guest's.  Without an ini_section, with
 * no_rebind, or with no rebindable actions, it gets 0 buttons so the Input
 * page is hidden. */
static InputMenu *make_input_menu(const GemuDisplayConfig *cfg) {
    InputMenu *menu = NULL;
    int nb = (!cfg->ini_section || cfg->no_rebind || !cfg->actions || cfg->n_actions <= 0)
             ? 0 : cfg->n_actions;
    SDL_Keycode *defaults = nb ? calloc((size_t)nb, sizeof(SDL_Keycode)) : NULL;
    const char **names    = nb ? calloc((size_t)nb, sizeof(char *))      : NULL;
    const char **controller_defaults = nb ? calloc((size_t)nb, sizeof(char *)) : NULL;
    /* Translate GemuInputPage[] → InputMenuPage[] if provided */
    InputMenuPage *menu_pages = NULL;
    int n_menu_pages = 0;
    if (nb > 0 && cfg->n_pages > 0 && cfg->pages) {
        menu_pages = malloc((size_t)cfg->n_pages * sizeof(*menu_pages));
        if (menu_pages) {
            for (int p = 0; p < cfg->n_pages; p++) {
                menu_pages[p].name      = cfg->pages[p].name;
                menu_pages[p].n_buttons = cfg->pages[p].n_actions;
            }
            n_menu_pages = cfg->n_pages;
        }
    }
    if (nb == 0 || (defaults && names && controller_defaults)) {
        for (int i = 0; i < nb; i++) {
            names[i]               = cfg->actions[i].name;
            defaults[i]            = SDL_GetKeyFromName(cfg->actions[i].default_key);
            controller_defaults[i] = gemu_input_default_controller(&cfg->actions[i]);
        }
        menu = input_menu_create(NULL, nb, names, defaults,
                                 controller_defaults, cfg->ini_section,
                                 n_menu_pages, menu_pages);
    }
    free(menu_pages);
    free(controller_defaults);
    free(names);
    free(defaults);
    return menu;
}

/* gemu_display_set_input(): a device was plugged in or out */
static void sdl_do_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg) {
    SdlBackend *b = d->backend;
    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    b->capture_pointer = cfg->capture_pointer;
    if (!b->capture_pointer && b->mouse_captured)
        sdl_set_mouse_captured(d, b, false);   /* the mouse was unplugged */
    build_bindings(b);
    for (int i = 0; i < b->n_held; i++) b->held[i].bits = 0;   /* the old actions */
    InputMenu *menu = make_input_menu(cfg);
    if (menu) {
        if (b->menu) input_menu_destroy(b->menu);
        b->menu = menu;
        b->menu_was_open = false;
    }
}

/* ── Create ──────────────────────────────────────────────────────────────── */

static GemuDisplay *sdl_create(const GemuDisplayConfig *cfg, bool native_bar) {
    char initial_title[200];
    gemu_window_title(initial_title, sizeof(initial_title), NULL, false);
    SdlBackend *b = calloc(1, sizeof(*b));
    if (!b) return NULL;

    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    b->capture_pointer = cfg->capture_pointer;
    b->native_bar = native_bar;

    /* Closing the main window quits (the SDL_WINDOWEVENT_CLOSE handling in
     * sdl_do_poll); closing any other window of ours (a detached monitor,
     * the hex editor, the Game Genie) must not, even if it leaves only one
     * window showing. */
#ifdef SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
#endif

    int w = cfg->fb_width,  h = cfg->fb_height;
    /* 1x unless -scale (or the machine) asks for more */
    int ww = cfg->window_width  ? cfg->window_width  : w * (cfg->scale ? cfg->scale : 1);
    int wh = cfg->window_height ? cfg->window_height : h * (cfg->scale ? cfg->scale : 1);
    if (!cfg->window_height && cfg->aspect_w > 0 && cfg->aspect_h > 0)
        wh = ww * cfg->aspect_h / cfg->aspect_w;    /* e.g. 720x350 -> 720x540 at 4:3 */
    wh += menubar_height(b, wh);                      /* the menu bar sits above the picture */
    b->want_w = ww;
    b->want_h = wh;

    b->video = gemu_video_sdl_create(&(GemuVideoSdlSpec){
        .title         = initial_title,
        .width         = w,
        .height        = h,
        .window_width  = ww,
        .window_height = wh,
        .aspect_w      = cfg->aspect_w,
        .aspect_h      = cfg->aspect_h,
        .renderer      = cfg->renderer,
        .log_prefix    = "gemu",
    });
    if (!b->video) { free(b); return NULL; }
#ifdef __APPLE__
    if (gemu_menubar_mac_available()) gemu_mac_set_icon();
#endif

    /* Printable keys are deliberately sourced from SDL_TEXTINPUT rather
     * than KEYDOWN so host layout/Shift handling stays correct.  Linux
     * backends commonly enable text events implicitly; Windows does not do
     * so reliably after focus/capture transitions. */
    SDL_StartTextInput();

    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
        SDL_GameControllerEventState(SDL_ENABLE);
        open_first_controller(b);
    }

    /* Build action→key binding table */
    build_bindings(b);

    /* InputMenu: every window has one (at minimum: Reset / Close Menu /
     * Quit), opened with Tab, or Ctrl+Shift+Tab on keyboard machines
     * (no_menu) where Tab is the guest's.  Without an ini_section, with
     * no_rebind, or with no rebindable actions, pass 0 buttons so the Input
     * page is hidden. */
    b->menu_plain_key = !cfg->no_menu;
    b->menu = make_input_menu(cfg);

    GemuDisplay *d = calloc(1, sizeof(*d));
    if (!d) { sdl_do_destroy(&(GemuDisplay){ .backend = b }); return NULL; }
    d->backend        = b;
    d->do_render      = sdl_do_render;
    d->do_render_indexed = sdl_do_render_indexed;
    d->shared_frames  = true;
    d->do_poll        = sdl_do_poll;
    d->do_is_key_held = sdl_do_is_key_held;
    d->do_reset_input_bindings = sdl_do_reset_input_bindings;
    d->do_set_input   = sdl_do_set_input;
    d->do_set_title   = sdl_do_set_title;
    d->do_set_geometry = sdl_do_set_geometry;
    d->do_detach_head  = sdl_do_detach_head;
    d->do_present_head = sdl_do_present_head;
    d->do_raise_head   = sdl_do_raise_head;
    d->do_close_head   = sdl_do_close_head;
    d->do_show_console = sdl_do_show_console;
    d->console_in_window = true;
    d->do_destroy     = sdl_do_destroy;
    gemu_monitor_vc_set_host(true);
    gemu_window_title(d->title, sizeof(d->title), NULL, false);
    d->pointer.x = d->pointer.y = -1;

    /* Window menu bar, drawn above the picture */
    d->ui_about       = ui_about;
    d->ui_choose_file = ui_choose_file;
    d->ui_get_scale   = ui_get_scale;
    d->ui_set_scale   = ui_set_scale;
    d->do_set_zoom    = sdl_do_set_zoom;
    if (b->menu) {
        d->ui_input_pages      = ui_input_pages;
        d->ui_input_page_label = ui_input_page_label;
        d->ui_input_config     = ui_input_config;
    }
    if (b->native_bar) {
#ifdef __APPLE__
        d->ui_about       = mac_ui_about;
        d->ui_choose_file = mac_ui_choose_file;
        d->ui_choose_item = mac_ui_choose_item;
        if (gemu_display_show_menubar()) b->mac_bar = gemu_menubar_mac_create(d);
#endif
        gemu_video_sdl_set_top_margin(b->video, no_menubar_height);
    } else if (gemu_display_show_menubar()) {
        b->menubar = gemu_menubar_create(d);
        if (b->menubar) d->ui_choose_item = ui_choose_item;   /* drawn by the menu bar */
        gemu_video_sdl_set_top_margin(b->video, gemu_menubar_height);
    } else {
        gemu_video_sdl_set_top_margin(b->video, no_menubar_height);
    }
    gemu_video_sdl_set_overlay(b->video, menu_overlay_cb, b);


    return d;
}

GemuDisplay *gemu_display_sdl_create(const GemuDisplayConfig *cfg) {
    return sdl_create(cfg, false);
}

bool gemu_display_sdl_available(void) {
    if (gemu_sdl_dll_missing(true)) return false;            /* Windows: SDL2.dll */
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0) return false;  /* no display server */
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return true;
}

#ifdef __APPLE__
GemuDisplay *gemu_display_mac_create(const GemuDisplayConfig *cfg) {
    /* SDL picks its video driver first: with one that isn't Cocoa
     * (SDL_VIDEODRIVER=dummy) the bar is drawn in the window as usual */
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0) return NULL;
    GemuDisplay *d = sdl_create(cfg, gemu_menubar_mac_available());
    SDL_QuitSubSystem(SDL_INIT_VIDEO);     /* the window has its own hold on it */
    return d;
}
#endif
