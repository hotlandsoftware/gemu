/*
 * gamepad.c - the first game controller, polled (gemu/gamepad.h): SDL's
 * GameController API when SDL is there, else (Windows without SDL2.dll,
 * PiXP) winmm's joystick API.
 */
#include "gemu/gamepad.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef GEMU_NO_SDL
#define PAD_SDL 1
#include <SDL2/SDL.h>
#endif
#ifdef _WIN32
#define PAD_WINMM 1
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include "gemu/win32_compat.h"   /* joyGetDevCapsW on 95/98/ME */
#include "gemu/sdl_dll.h"
#endif

#define DEAD_ZONE 16000   /* as SDL's window (SDL_CONTROLLER_DEADZONE) */

static const char *const button_names[GEMU_PAD_BUTTONS] = {
    "a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick",
    "leftshoulder", "rightshoulder", "dpup", "dpdown", "dpleft", "dpright",
    "misc1", "paddle1", "paddle2", "paddle3", "paddle4", "touchpad",
};
static const char *const axis_names[GEMU_PAD_AXES] = {
    "leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger",
};

enum { VIA_NONE, VIA_SDL, VIA_WINMM };

struct GemuGamepad {
    int  refs;
    int  via;
    bool connected;
    char name[128];
    bool buttons[GEMU_PAD_BUTTONS];
    int  axes[GEMU_PAD_AXES];                 /* -32768..32767 (triggers 0..32767) */
    /* gemu_gamepad_pressed(): the state it last saw */
    bool        primed;
    bool        prev_buttons[GEMU_PAD_BUTTONS];
    signed char prev_axes[GEMU_PAD_AXES];
#ifdef PAD_SDL
    SDL_GameController *gc;
#endif
#ifdef PAD_WINMM
    UINT      joy_id;
    JOYCAPSW  caps;
    DWORD     next_scan;
#endif
};

static GemuGamepad *shared;

static void clear_state(GemuGamepad *p) {
    memset(p->buttons, 0, sizeof p->buttons);
    memset(p->axes, 0, sizeof p->axes);
}

/* ── SDL ─────────────────────────────────────────────────────────────────── */

#ifdef PAD_SDL
static void sdl_update(GemuGamepad *p) {
    SDL_GameControllerUpdate();               /* also finds pads plugged in */
    if (p->gc && !SDL_GameControllerGetAttached(p->gc)) {
        SDL_GameControllerClose(p->gc);
        p->gc = NULL;
    }
    if (!p->gc) {
        for (int i = 0; i < SDL_NumJoysticks() && !p->gc; i++)
            if (SDL_IsGameController(i)) p->gc = SDL_GameControllerOpen(i);
        if (p->gc) {
            const char *n = SDL_GameControllerName(p->gc);
            snprintf(p->name, sizeof p->name, "%s", n ? n : "Game controller");
            fprintf(stderr, "gemu: game controller: %s\n", p->name);
        }
    }
    clear_state(p);
    p->connected = p->gc != NULL;
    if (!p->gc) return;
    for (int b = 0; b < GEMU_PAD_BUTTONS && b < SDL_CONTROLLER_BUTTON_MAX; b++)
        p->buttons[b] = SDL_GameControllerGetButton(p->gc, (SDL_GameControllerButton)b) != 0;
    for (int a = 0; a < GEMU_PAD_AXES && a < SDL_CONTROLLER_AXIS_MAX; a++)
        p->axes[a] = SDL_GameControllerGetAxis(p->gc, (SDL_GameControllerAxis)a);
}
#endif

/* ── winmm ───────────────────────────────────────────────────────────────── */

#ifdef PAD_WINMM
#define WINMM_RESCAN_MS 2000   /* how often to look for a pad while there's none */

static int norm_axis(DWORD v, UINT lo, UINT hi) {
    if (hi <= lo) return 0;
    int64_t n = ((int64_t)v - lo) * 65535 / ((int64_t)hi - lo) - 32768;
    return n < -32768 ? -32768 : n > 32767 ? 32767 : (int)n;
}

static bool winmm_find(GemuGamepad *p) {
    UINT n = joyGetNumDevs();
    for (UINT id = 0; id < n && id < 16; id++) {
        JOYINFOEX ji = { .dwSize = sizeof ji, .dwFlags = JOY_RETURNALL };
        if (joyGetPosEx(id, &ji) != JOYERR_NOERROR) continue;
        if (joyGetDevCapsW(id, &p->caps, sizeof p->caps) != JOYERR_NOERROR) continue;
        p->joy_id = id;
        if (!WideCharToMultiByte(CP_UTF8, 0, p->caps.szPname, -1, p->name, sizeof p->name, NULL, NULL) ||
            !p->name[0])
            snprintf(p->name, sizeof p->name, "Joystick %u", id + 1);
        fprintf(stderr, "gemu: game controller: %s\n", p->name);
        return true;
    }
    return false;
}

static void winmm_update(GemuGamepad *p) {
    DWORD now = GetTickCount();
    if (!p->connected) {
        clear_state(p);
        if ((LONG)(now - p->next_scan) < 0) return;
        p->next_scan = now + WINMM_RESCAN_MS;
        if (!winmm_find(p)) return;
        p->connected = true;
    }
    JOYINFOEX ji = { .dwSize = sizeof ji, .dwFlags = JOY_RETURNALL };
    if (joyGetPosEx(p->joy_id, &ji) != JOYERR_NOERROR) {   /* unplugged */
        p->connected = false;
        p->next_scan = now + WINMM_RESCAN_MS;
        clear_state(p);
        return;
    }
    clear_state(p);
    /* an XInput pad's buttons, as winmm numbers them */
    static const signed char order[10] = {
        GEMU_PAD_BUTTON_A, GEMU_PAD_BUTTON_B, GEMU_PAD_BUTTON_X, GEMU_PAD_BUTTON_Y,
        GEMU_PAD_BUTTON_LEFTSHOULDER, GEMU_PAD_BUTTON_RIGHTSHOULDER,
        GEMU_PAD_BUTTON_BACK, GEMU_PAD_BUTTON_START,
        GEMU_PAD_BUTTON_LEFTSTICK, GEMU_PAD_BUTTON_RIGHTSTICK,
    };
    for (int i = 0; i < 10; i++)
        if (ji.dwButtons & (1u << i)) p->buttons[order[i]] = true;

    const JOYCAPSW *c = &p->caps;
    p->axes[GEMU_PAD_AXIS_LEFTX] = norm_axis(ji.dwXpos, c->wXmin, c->wXmax);
    p->axes[GEMU_PAD_AXIS_LEFTY] = norm_axis(ji.dwYpos, c->wYmin, c->wYmax);
    if (c->wCaps & JOYCAPS_HASU) p->axes[GEMU_PAD_AXIS_RIGHTX] = norm_axis(ji.dwUpos, c->wUmin, c->wUmax);
    if (c->wCaps & JOYCAPS_HASR) p->axes[GEMU_PAD_AXIS_RIGHTY] = norm_axis(ji.dwRpos, c->wRmin, c->wRmax);
    if (c->wCaps & JOYCAPS_HASZ) {           /* both triggers on one axis: left up, right down */
        int z = norm_axis(ji.dwZpos, c->wZmin, c->wZmax);
        p->axes[GEMU_PAD_AXIS_TRIGGERLEFT]  = z > 0 ? z : 0;
        p->axes[GEMU_PAD_AXIS_TRIGGERRIGHT] = z < 0 ? (z == -32768 ? 32767 : -z) : 0;
    }

    if (c->wCaps & JOYCAPS_HASPOV) {
        DWORD pov = ji.dwPOV;                 /* hundredths of a degree, clockwise from up */
        if (pov != JOY_POVCENTERED && pov < 36000) {
            p->buttons[GEMU_PAD_BUTTON_DPUP]    = pov >= 31500 || pov <= 4500;
            p->buttons[GEMU_PAD_BUTTON_DPRIGHT] = pov >= 4500  && pov <= 13500;
            p->buttons[GEMU_PAD_BUTTON_DPDOWN]  = pov >= 13500 && pov <= 22500;
            p->buttons[GEMU_PAD_BUTTON_DPLEFT]  = pov >= 22500 && pov <= 31500;
        }
    } else {                                  /* no hat: the stick is the d-pad */
        int x = p->axes[GEMU_PAD_AXIS_LEFTX], y = p->axes[GEMU_PAD_AXIS_LEFTY];
        p->buttons[GEMU_PAD_BUTTON_DPLEFT]  = x < -DEAD_ZONE;
        p->buttons[GEMU_PAD_BUTTON_DPRIGHT] = x >  DEAD_ZONE;
        p->buttons[GEMU_PAD_BUTTON_DPUP]    = y < -DEAD_ZONE;
        p->buttons[GEMU_PAD_BUTTON_DPDOWN]  = y >  DEAD_ZONE;
    }
}
#endif

/* ── API ─────────────────────────────────────────────────────────────────── */

GemuGamepad *gemu_gamepad_open(void) {
    if (shared) { shared->refs++; return shared; }
    GemuGamepad *p = calloc(1, sizeof *p);
    if (!p) return NULL;
#ifdef PAD_SDL
    bool sdl = true;
#ifdef PAD_WINMM
    sdl = !gemu_sdl_dll_missing(false);
#endif
    if (sdl && SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
        /* polled: no events for a queue nobody reads */
        SDL_JoystickEventState(SDL_IGNORE);
        SDL_GameControllerEventState(SDL_IGNORE);
        p->via = VIA_SDL;
    }
#endif
#ifdef PAD_WINMM
    if (p->via == VIA_NONE) p->via = VIA_WINMM;
#endif
    if (p->via == VIA_NONE) { free(p); return NULL; }
    p->refs = 1;
    shared = p;
    return p;
}

void gemu_gamepad_close(GemuGamepad *p) {
    if (!p || --p->refs > 0) return;
#ifdef PAD_SDL
    if (p->via == VIA_SDL) {
        if (p->gc) SDL_GameControllerClose(p->gc);
        SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    }
#endif
    if (shared == p) shared = NULL;
    free(p);
}

void gemu_gamepad_update(GemuGamepad *p) {
    if (!p) return;
#ifdef PAD_SDL
    if (p->via == VIA_SDL) sdl_update(p);
#endif
#ifdef PAD_WINMM
    if (p->via == VIA_WINMM) winmm_update(p);
#endif
}

bool gemu_gamepad_parse(const char *binding, GemuPadInput *out) {
    *out = (GemuPadInput){ -1, -1, 0 };
    if (!binding) return false;
    if (strncasecmp(binding, "Controller ", 11) == 0) binding += 11;
    char name[32];
    snprintf(name, sizeof name, "%s", binding);
    size_t len = strlen(name);
    if (len > 1 && (name[len - 1] == '+' || name[len - 1] == '-')) {
        signed char dir = name[len - 1] == '-' ? -1 : 1;
        name[len - 1] = '\0';
        for (int a = 0; a < GEMU_PAD_AXES; a++)
            if (strcasecmp(name, axis_names[a]) == 0) {
                *out = (GemuPadInput){ -1, (signed char)a, dir };
                return true;
            }
        return false;
    }
    for (int b = 0; b < GEMU_PAD_BUTTONS; b++)
        if (strcasecmp(name, button_names[b]) == 0) {
            *out = (GemuPadInput){ (signed char)b, -1, 0 };
            return true;
        }
    return false;
}

bool gemu_gamepad_held(const GemuGamepad *p, GemuPadInput in) {
    if (!p || !p->connected) return false;
    if (in.button >= 0 && in.button < GEMU_PAD_BUTTONS) return p->buttons[(int)in.button];
    if (in.axis >= 0 && in.axis < GEMU_PAD_AXES) {
        int v = p->axes[(int)in.axis];
        return in.dir < 0 ? v < -DEAD_ZONE : v > DEAD_ZONE;
    }
    return false;
}

bool gemu_gamepad_pressed(GemuGamepad *p, char *buf, size_t len) {
    if (!p) return false;
    bool found = false;
    for (int b = 0; b < GEMU_PAD_BUTTONS; b++) {
        bool now = p->connected && p->buttons[b];
        if (p->primed && now && !p->prev_buttons[b] && !found) {
            snprintf(buf, len, "Controller %s", button_names[b]);
            found = true;
        }
        p->prev_buttons[b] = now;
    }
    for (int a = 0; a < GEMU_PAD_AXES; a++) {
        int v = p->connected ? p->axes[a] : 0;
        signed char dir = v < -DEAD_ZONE ? -1 : v > DEAD_ZONE ? 1 : 0;
        if (p->primed && dir && dir != p->prev_axes[a] && !found) {
            snprintf(buf, len, "Controller %s%c", axis_names[a], dir < 0 ? '-' : '+');
            found = true;
        }
        p->prev_axes[a] = dir;
    }
    p->primed = true;
    return found;
}

const char *gemu_gamepad_name(const GemuGamepad *p) {
    return p && p->connected ? p->name : NULL;
}
