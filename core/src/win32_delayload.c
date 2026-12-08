/*
 * win32_delayload.c - Windows builds load SDL2.dll and SDL2_ttf.dll on first
 * use (configure's delay_load(), GEMU_DELAY_SDL), so gemu.exe starts
 * without them.  gemu_sdl_dll_missing() (gemu/sdl_dll.h) finds out whether
 * they load; if not, gemu opens its native window (-display win32) and
 * plays audio with waveOut, and the SDL calls code still makes on the way
 * (SDL_Init, SDL_GetTicks, ...) get the stand-ins below, as PiXP's
 * compat/SDL2 gives them, through the delay-load helper's failure hook.
 *
 * Otherwise a call into a DLL that can't be loaded, or a function it lacks
 * (an older SDL2.dll), or one with no stand-in, would make the helper raise
 * an exception and gemu just vanish: the hook says which DLL it was, then
 * ends the program.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <delayimp.h>
#include <stdio.h>
#include <string.h>
#include "gemu/sdl_dll.h"

static void report(const char *msg, const char *detail, UINT icon) {
    fprintf(stderr, "gemu: %s%s\n", msg, detail);
    fflush(stderr);
    MessageBoxA(NULL, msg, "GEMU", MB_OK | icon);
}

#ifdef GEMU_DELAY_SDL
#include <SDL2/SDL.h>
#include "gemu/video_win32.h"

static volatile LONG probe_state;   /* 0 not yet, 1 probing, 2 done */
static const char *missing_dll;     /* the first that wouldn't load, or NULL */
static DWORD missing_error;
static volatile LONG told;

/* Once, whichever thread asks first (InitOnce* would need Vista) */
static void probe(void) {
    if (probe_state == 2) return;
    if (InterlockedCompareExchange(&probe_state, 1, 0) != 0) {
        while (probe_state != 2) Sleep(0);
        return;
    }
    static const char *const dlls[] = { "SDL2.dll", "SDL2_ttf.dll" };
    for (size_t i = 0; i < sizeof(dlls) / sizeof(dlls[0]); i++) {
        /* kept loaded: the delay-load helper finds it there */
        if (!LoadLibraryA(dlls[i])) {
            missing_dll = dlls[i];
            missing_error = GetLastError();
            break;
        }
    }
    InterlockedExchange(&probe_state, 2);
}

bool gemu_sdl_dll_missing(bool tell) {
    probe();
    if (missing_dll && tell && !InterlockedExchange(&told, 1)) {
        char detail[200];   /* which, for stderr only */
        snprintf(detail, sizeof(detail), " (%s, error %lu)",
                 missing_dll, (unsigned long)missing_error);
        report("SDL could not be loaded!", detail, MB_ICONWARNING);
    }
    return missing_dll != NULL;
}

/* ── Stand-ins: SDL without SDL2.dll ─────────────────────────────────────── */

/* Subsystems "start" and do nothing: what they'd be for (windows, audio,
 * events) the native window and waveOut do. */
static int         sdl_init(Uint32 flags) { (void)flags; return 0; }
static void        sdl_quit_subsystem(Uint32 flags) { (void)flags; }
static void        sdl_quit(void) {}
static Uint32      sdl_was_init(Uint32 flags) { (void)flags; return 0; }
static const char *sdl_get_error(void) { return "SDL2.dll is missing"; }
static void        sdl_set_main_ready(void) {}
static SDL_bool    sdl_set_hint(const char *name, const char *value) {
    (void)name; (void)value; return SDL_FALSE;
}

static void   sdl_delay(Uint32 ms) { Sleep(ms); }
static Uint64 sdl_get_ticks64(void) {   /* ms since the first call (GetTickCount64 needs Vista) */
    static LARGE_INTEGER start, freq;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); start = now; }
    return (Uint64)((now.QuadPart - start.QuadPart) * 1000 / freq.QuadPart);
}
static Uint32 sdl_get_ticks(void) { return (Uint32)sdl_get_ticks64(); }
static Uint64 sdl_get_performance_counter(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (Uint64)c.QuadPart;
}
static Uint64 sdl_get_performance_frequency(void) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (Uint64)f.QuadPart;
}

static int  sdl_poll_event(SDL_Event *e) { (void)e; return 0; }
static int  sdl_push_event(SDL_Event *e) { (void)e; return -1; }
static void sdl_pump_events(void) {}

static SDL_Keycode sdl_get_key_from_name(const char *name) { return gemu_win32_key_from_name(name); }
static const char *sdl_get_key_name(SDL_Keycode key) { return gemu_win32_key_name(key); }

static int sdl_show_message_box(const SDL_MessageBoxData *data, int *buttonid) {
    if (!data) return -1;
    UINT type = data->flags & SDL_MESSAGEBOX_ERROR   ? MB_ICONERROR
              : data->flags & SDL_MESSAGEBOX_WARNING ? MB_ICONWARNING : MB_ICONINFORMATION;
    const SDL_MessageBoxButtonData *yes = NULL, *no = NULL;
    for (int i = 0; i < data->numbuttons; i++) {
        const SDL_MessageBoxButtonData *b = &data->buttons[i];
        if (!yes && (b->flags & SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT)) yes = b;
        else if (!no) no = b;
    }
    if (!yes) { yes = no; no = NULL; }
    if (no) type |= MB_YESNO;
    wchar_t title[256], text[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, data->title ? data->title : "GEMU", -1, title, 256))
        title[0] = 0;
    if (!MultiByteToWideChar(CP_UTF8, 0, data->message ? data->message : "", -1, text, 1024))
        text[0] = 0;
    int r = MessageBoxW(GetActiveWindow(), text, title, type | MB_SETFOREGROUND);
    if (buttonid)
        *buttonid = (r == IDNO && no) ? no->buttonid : yes ? yes->buttonid : -1;
    return 0;
}
static int sdl_show_simple_message_box(Uint32 flags, const char *title, const char *message,
                                       SDL_Window *window) {
    (void)window;
    const SDL_MessageBoxButtonData ok = { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "OK" };
    const SDL_MessageBoxData data = { flags, NULL, title, message, 1, &ok, NULL };
    return sdl_show_message_box(&data, NULL);
}

static const struct { const char *name; void (*fn)(void); } standins[] = {
#define S(name, fn) { #name, (void (*)(void))(fn) }
    S(SDL_Init, sdl_init),                 S(SDL_InitSubSystem, sdl_init),
    S(SDL_QuitSubSystem, sdl_quit_subsystem), S(SDL_Quit, sdl_quit),
    S(SDL_WasInit, sdl_was_init),          S(SDL_GetError, sdl_get_error),
    S(SDL_SetMainReady, sdl_set_main_ready), S(SDL_SetHint, sdl_set_hint),
    S(SDL_Delay, sdl_delay),               S(SDL_GetTicks, sdl_get_ticks),
    S(SDL_GetTicks64, sdl_get_ticks64),
    S(SDL_GetPerformanceCounter, sdl_get_performance_counter),
    S(SDL_GetPerformanceFrequency, sdl_get_performance_frequency),
    S(SDL_PollEvent, sdl_poll_event),      S(SDL_PushEvent, sdl_push_event),
    S(SDL_PumpEvents, sdl_pump_events),
    S(SDL_GetKeyFromName, sdl_get_key_from_name), S(SDL_GetKeyName, sdl_get_key_name),
    S(SDL_ShowMessageBox, sdl_show_message_box),
    S(SDL_ShowSimpleMessageBox, sdl_show_simple_message_box),
#undef S
};

static FARPROC standin(const char *dll, const char *fn) {
    if (!fn || !gemu_sdl_dll_missing(false) ||
        (_stricmp(dll, "SDL2.dll") != 0 && _stricmp(dll, "SDL2_ttf.dll") != 0))
        return NULL;
    for (size_t i = 0; i < sizeof(standins) / sizeof(standins[0]); i++)
        if (strcmp(standins[i].name, fn) == 0) return (FARPROC)standins[i].fn;
    return NULL;
}
#endif /* GEMU_DELAY_SDL */

static FARPROC WINAPI delay_load_failed(unsigned notify, PDelayLoadInfo info) {
    char msg[300], detail[200] = "";
    const char *dll = info && info->szDll ? info->szDll : "a DLL";
    const char *fn = info && info->dlp.fImportByName ? info->dlp.szProcName : NULL;
#ifdef GEMU_DELAY_SDL
    FARPROC s = standin(dll, fn);
    if (s && notify == dliFailLoadLib) {
        /* a module for the helper to keep for the DLL: gemu.exe, which
         * exports nothing, so each function comes here as dliFailGetProc */
        return (FARPROC)GetModuleHandleW(NULL);
    }
    if (s && notify == dliFailGetProc) return s;
    DWORD error = info ? info->dwLastError : 0;
    if (notify == dliFailGetProc && info && info->hmodCur == GetModuleHandleW(NULL)) {
        notify = dliFailLoadLib;              /* missing, and no stand-in for this one */
        error = missing_error;
    }
#else
    DWORD error = info ? info->dwLastError : 0;
#endif
    if (fn) snprintf(detail, sizeof(detail), " (calling %s)", fn);
    if (notify == dliFailLoadLib)
        snprintf(msg, sizeof(msg), "%s could not be loaded (error %lu).",
                 dll, (unsigned long)error);
    else if (notify == dliFailGetProc)
        snprintf(msg, sizeof(msg), "%s is older than this GEMU needs.", dll);
    else
        return NULL;
    report(msg, detail, MB_ICONERROR);
    ExitProcess(1);
    return NULL;
}

/* the delay-load helper's failure hook (defined here, it replaces the C
 * runtime's empty one) */
PfnDliHook __pfnDliFailureHook2 = delay_load_failed;
#endif
