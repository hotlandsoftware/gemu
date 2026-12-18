/*
 * sdl_shim.c - --enable-modules builds on Linux and the BSDs (configure
 * defines GEMU_SDL_MODULE): the program doesn't link libSDL2, so it starts
 * without it, as the Windows build starts without SDL2.dll
 * (win32_delayload.c).  The SDL display is a run-time module, "sdl"
 * (gemu/module.h), which does link it; what's left calling SDL in the
 * program itself - audio, gamepads, the VT100's window, SDL_Init on the
 * way in - calls the functions below.  Each is SDL's own, from
 * libSDL2-2.0.so.0 (SDL2_ttf's from libSDL2_ttf-2.0.so.0), loaded on the
 * first call; without the library, a stand-in that says SDL isn't there:
 * audio then plays through ALSA (audio_out.c), gamepads are off, the VT100
 * keeps to the terminal, key names come from win32_keys.c.
 *
 * gemu_sdl_dll_missing() (gemu/sdl_dll.h) says whether libSDL2 loads.
 *
 * A call to an SDL function not listed here fails to link: add it to the
 * list, with its stand-in.  The SDL modules call the listed ones through
 * here too (the program exports them), the rest straight from libSDL2.
 */
#define _POSIX_C_SOURCE 200809L   /* setenv, clock_gettime */
#include <SDL2/SDL.h>
#ifdef HAVE_TTF
#include <SDL2/SDL_ttf.h>
#endif
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "gemu/key_names.h"
#include "gemu/sdl_dll.h"

#define LIB_SDL "libSDL2-2.0.so.0"
#define LIB_TTF "libSDL2_ttf-2.0.so.0"

/* ── Stand-ins' helpers ──────────────────────────────────────────────────── */

static const char missing_msg[] = "SDL2 isn't installed (" LIB_SDL ")";

static Uint64 ticks64(void) {   /* ms since the first call, as SDL counts from SDL_Init */
    static atomic_llong start = -1;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    long long now = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    long long expect = -1;
    atomic_compare_exchange_strong(&start, &expect, now);
    return (Uint64)(now - atomic_load(&start));
}

/* No message box: the text on stderr, and the call fails, so the caller's
 * default holds (no button pressed). */
static int message_box(const SDL_MessageBoxData *data) {
    if (data)
        fprintf(stderr, "gemu: %s: %s\n", data->title ? data->title : "GEMU",
                data->message ? data->message : "");
    return -1;
}

/* ── The list: SDL's prototype, the arguments, the stand-in ──────────────── */
/* F: returns a value - (type, name, (parameters), (arguments), stand-in
 * expression).  V: returns nothing - the stand-in does nothing. */
#define SDL_FUNCS(F, V)                                                                     \
    /* on the way in and out */                                                             \
    F(int, SDL_Init, (Uint32 flags), (flags), 0)                                            \
    F(int, SDL_InitSubSystem, (Uint32 flags), (flags), -1)                                  \
    V(SDL_QuitSubSystem, (Uint32 flags), (flags))                                           \
    V(SDL_Quit, (void), ())                                                                 \
    F(Uint32, SDL_WasInit, (Uint32 flags), (flags), 0)                                      \
    F(const char *, SDL_GetError, (void), (), missing_msg)                                  \
    F(int, SDL_setenv, (const char *name, const char *value, int overwrite),                \
      (name, value, overwrite), setenv(name, value, overwrite))                             \
    F(Uint32, SDL_GetTicks, (void), (), (Uint32)ticks64())                                  \
    F(const char *, SDL_GetCurrentVideoDriver, (void), (), NULL)                            \
    /* events */                                                                            \
    F(int, SDL_PollEvent, (SDL_Event *event), (event), 0)                                   \
    V(SDL_PumpEvents, (void), ())                                                           \
    F(int, SDL_PeepEvents, (SDL_Event *events, int numevents, SDL_eventaction action,       \
                            Uint32 minType, Uint32 maxType),                                \
      (events, numevents, action, minType, maxType), -1)                                    \
    F(int, SDL_PushEvent, (SDL_Event *event), (event), -1)                                  \
    V(SDL_FlushEvents, (Uint32 minType, Uint32 maxType), (minType, maxType))                \
    F(SDL_Keycode, SDL_GetKeyFromName, (const char *name), (name),                          \
      (SDL_Keycode)gemu_win32_key_from_name(name))                                          \
    F(const char *, SDL_GetKeyName, (SDL_Keycode key), (key), gemu_win32_key_name(key))     \
    F(int, SDL_ShowMessageBox, (const SDL_MessageBoxData *data, int *buttonid),             \
      (data, buttonid), message_box(data))                                                  \
    /* audio (audio_out.c) */                                                               \
    F(SDL_AudioDeviceID, SDL_OpenAudioDevice, (const char *device, int iscapture,           \
          const SDL_AudioSpec *desired, SDL_AudioSpec *obtained, int allowed_changes),      \
      (device, iscapture, desired, obtained, allowed_changes), 0)                           \
    V(SDL_CloseAudioDevice, (SDL_AudioDeviceID dev), (dev))                                 \
    V(SDL_PauseAudioDevice, (SDL_AudioDeviceID dev, int pause_on), (dev, pause_on))         \
    V(SDL_LockAudioDevice, (SDL_AudioDeviceID dev), (dev))                                  \
    V(SDL_UnlockAudioDevice, (SDL_AudioDeviceID dev), (dev))                                \
    /* gamepads (gamepad.c) */                                                              \
    F(int, SDL_NumJoysticks, (void), (), 0)                                                 \
    F(SDL_bool, SDL_IsGameController, (int index), (index), SDL_FALSE)                      \
    F(SDL_GameController *, SDL_GameControllerOpen, (int index), (index), NULL)             \
    V(SDL_GameControllerClose, (SDL_GameController *gc), (gc))                              \
    F(SDL_bool, SDL_GameControllerGetAttached, (SDL_GameController *gc), (gc), SDL_FALSE)   \
    F(const char *, SDL_GameControllerName, (SDL_GameController *gc), (gc), NULL)           \
    F(Sint16, SDL_GameControllerGetAxis, (SDL_GameController *gc,                           \
                                          SDL_GameControllerAxis axis), (gc, axis), 0)      \
    F(Uint8, SDL_GameControllerGetButton, (SDL_GameController *gc,                          \
                                           SDL_GameControllerButton button), (gc, button), 0) \
    V(SDL_GameControllerUpdate, (void), ())                                                 \
    F(int, SDL_GameControllerEventState, (int state), (state), 0)                           \
    F(int, SDL_JoystickEventState, (int state), (state), 0)                                 \
    /* the VT100's window (vt100.c): never opened without SDL_InitSubSystem */              \
    F(SDL_Window *, SDL_CreateWindow, (const char *title, int x, int y, int w, int h,       \
                                       Uint32 flags), (title, x, y, w, h, flags), NULL)     \
    V(SDL_DestroyWindow, (SDL_Window *window), (window))                                    \
    F(Uint32, SDL_GetWindowID, (SDL_Window *window), (window), 0)                           \
    F(SDL_Renderer *, SDL_CreateRenderer, (SDL_Window *window, int index, Uint32 flags),    \
      (window, index, flags), NULL)                                                         \
    V(SDL_DestroyRenderer, (SDL_Renderer *renderer), (renderer))                            \
    F(SDL_Texture *, SDL_CreateTextureFromSurface, (SDL_Renderer *renderer,                 \
                                                    SDL_Surface *surface),                  \
      (renderer, surface), NULL)                                                            \
    V(SDL_DestroyTexture, (SDL_Texture *texture), (texture))                                \
    V(SDL_FreeSurface, (SDL_Surface *surface), (surface))                                   \
    F(SDL_RWops *, SDL_RWFromConstMem, (const void *mem, int size), (mem, size), NULL)      \
    F(int, SDL_SetRenderDrawColor, (SDL_Renderer *renderer, Uint8 r, Uint8 g, Uint8 b,      \
                                    Uint8 a), (renderer, r, g, b, a), -1)                   \
    F(int, SDL_RenderFillRect, (SDL_Renderer *renderer, const SDL_Rect *rect),              \
      (renderer, rect), -1)                                                                 \
    F(int, SDL_RenderCopy, (SDL_Renderer *renderer, SDL_Texture *texture,                   \
                            const SDL_Rect *srcrect, const SDL_Rect *dstrect),              \
      (renderer, texture, srcrect, dstrect), -1)                                            \
    V(SDL_RenderPresent, (SDL_Renderer *renderer), (renderer))

#ifdef HAVE_TTF
#define TTF_FUNCS(F, V)                                                                     \
    F(int, TTF_Init, (void), (), -1)                                                        \
    V(TTF_Quit, (void), ())                                                                 \
    F(TTF_Font *, TTF_OpenFontRW, (SDL_RWops *src, int freesrc, int ptsize),                \
      (src, freesrc, ptsize), NULL)                                                         \
    V(TTF_CloseFont, (TTF_Font *font), (font))                                              \
    F(int, TTF_FontAscent, (const TTF_Font *font), (font), 0)                               \
    F(SDL_Surface *, TTF_RenderUTF8_Blended, (TTF_Font *font, const char *text,             \
                                              SDL_Color fg), (font, text, fg), NULL)
#else
#define TTF_FUNCS(F, V)
#endif

/* ── Loading ─────────────────────────────────────────────────────────────── */

#define PTR_F(type, name, params, args, standin) __typeof__(&name) name;
#define PTR_V(name, params, args) __typeof__(&name) name;
static struct { SDL_FUNCS(PTR_F, PTR_V) TTF_FUNCS(PTR_F, PTR_V) } real;

static pthread_once_t once = PTHREAD_ONCE_INIT;
static char           why[512];   /* dlerror(), if libSDL2 won't load */

static void load(void) {
    void *sdl = dlopen(LIB_SDL, RTLD_NOW | RTLD_LOCAL);
    if (!sdl) {
        const char *e = dlerror();
        snprintf(why, sizeof why, "%s", e ? e : LIB_SDL);
        return;
    }
    /* dlsym on a library's handle looks there (and in what it needs) first:
     * SDL's own function, not the one below of the same name. */
#define LOAD(name) real.name = (__typeof__(real.name))dlsym(lib, #name);
#define LOAD_F(type, name, params, args, standin) LOAD(name)
#define LOAD_V(name, params, args) LOAD(name)
    void *lib = sdl;
    SDL_FUNCS(LOAD_F, LOAD_V)
#ifdef HAVE_TTF
    lib = dlopen(LIB_TTF, RTLD_NOW | RTLD_LOCAL);
    if (lib) { TTF_FUNCS(LOAD_F, LOAD_V) }
#endif
}

bool gemu_sdl_dll_missing(bool tell) {
    static atomic_bool told;
    pthread_once(&once, load);
    if (why[0] && tell && !atomic_exchange(&told, true))
        fprintf(stderr, "gemu: SDL2 isn't installed (%s)\n", why);
    return why[0] != 0;
}

/* ── The functions ───────────────────────────────────────────────────────── */

#define DEF_F(type, name, params, args, standin)                                            \
    type name params {                                                                      \
        pthread_once(&once, load);                                                          \
        if (real.name) return real.name args;                                               \
        return standin;                                                                     \
    }
#define DEF_V(name, params, args)                                                           \
    void name params {                                                                      \
        pthread_once(&once, load);                                                          \
        if (real.name) real.name args;                                                      \
    }
SDL_FUNCS(DEF_F, DEF_V)
TTF_FUNCS(DEF_F, DEF_V)
