/*
 * win32_delayload.c - Windows builds load SDL2.dll and SDL2_ttf.dll on first
 * use (configure's delay_load(), GEMU_DELAY_SDL), so gemu.exe starts
 * without them.  gemu_sdl_dll_missing() (gemu/sdl_dll.h) finds out whether
 * they load; if not, gemu opens its native window (-display win32) and
 * plays audio with waveOut, and the SDL calls code still makes on the way
 * (SDL_Init, SDL_GetTicks, ...) get the stand-ins below, through the
 * delay-load helper's failure hook.
 *
 * GTK builds load GTK's DLLs on first use the same way (GEMU_DELAY_GTK;
 * configure lists them in build/delayload/gtk_dlls.inc).
 * gemu_gtk_dll_missing() says whether they load; if not, -display gtk
 * becomes the native window (gemu_args_parse()) and the Machine Manager
 * doesn't open.  Nothing calls GTK before asking, so there are no stand-ins.
 *
 * The 32-bit builds load ws2_32.dll (Winsock 2) on first use as well
 * (GEMU_DELAY_WS2): Windows 95 has it only with the Winsock 2 update.
 * Without it, wsock32.dll (Winsock 1.1, in every 95) is used in its place:
 * it has every socket call gemu makes, by the same names.  Without either,
 * WSAStartup and the calls made before it say Winsock isn't there, so
 * netplay, VNC, the monitor's TCP port and the rest fail as they would
 * with no network - and the rest of gemu runs.
 *
 * Otherwise a call into a DLL that can't be loaded, or a function it lacks
 * (an older SDL2.dll), or one with no stand-in, would make the helper raise
 * an exception and gemu just vanish: the hook says which DLL it was, then
 * ends the program.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifdef GEMU_DELAY_WS2
#include <winsock2.h>
#endif
#include <delayimp.h>
#include <stdio.h>
#include <string.h>
#include "gemu/sdl_dll.h"
#include "gemu/win32_compat.h"   /* Win32s: its clock and waits */

static void report(const char *msg, const char *detail, UINT icon) {
    fprintf(stderr, "gemu: %s%s\n", msg, detail);
    fflush(stderr);
    MessageBoxA(NULL, msg, "GEMU", MB_OK | icon);
}

#if defined(GEMU_DELAY_SDL) || defined(GEMU_DELAY_GTK)
/* Whether a toolkit's DLLs load: tried once, whichever thread asks first
 * (InitOnce* would need Vista), and kept loaded - the delay-load helper
 * finds them there. */
typedef struct {
    const char *const *dlls;
    size_t             n;
    const char        *what;      /* "SDL", "GTK": for the message */
    volatile LONG      state;     /* 0 not yet, 1 probing, 2 done */
    const char        *missing;   /* the first that wouldn't load, or NULL */
    DWORD              error;
    volatile LONG      told;
} DllProbe;

static bool dlls_missing(DllProbe *p, bool tell) {
    if (p->state != 2) {
        if (InterlockedCompareExchange(&p->state, 1, 0) != 0) {
            while (p->state != 2) Sleep(0);
        } else {
            for (size_t i = 0; i < p->n && !p->missing; i++)
                if (!LoadLibraryA(p->dlls[i])) {
                    p->missing = p->dlls[i];
                    p->error = GetLastError();
                }
            InterlockedExchange(&p->state, 2);
        }
    }
    if (p->missing && tell && !InterlockedExchange(&p->told, 1)) {
        char msg[64], detail[200];   /* which: for stderr only */
        snprintf(msg, sizeof(msg), "%s could not be loaded!", p->what);
        snprintf(detail, sizeof(detail), " (%s, error %lu)", p->missing, (unsigned long)p->error);
        report(msg, detail, MB_ICONWARNING);
    }
    return p->missing != NULL;
}
#endif

#ifdef GEMU_DELAY_GTK
static const char *const gtk_dlls[] = {
#include "delayload/gtk_dlls.inc"
};
static DllProbe gtk_probe = { gtk_dlls, sizeof(gtk_dlls) / sizeof(gtk_dlls[0]), "GTK" };

bool gemu_gtk_dll_missing(bool tell) { return dlls_missing(&gtk_probe, tell); }
#endif

#ifdef GEMU_DELAY_SDL
#include <SDL2/SDL.h>
#include "gemu/video_win32.h"

static const char *const sdl_dlls[] = { "SDL2.dll", "SDL2_ttf.dll" };
static DllProbe sdl_probe = { sdl_dlls, sizeof(sdl_dlls) / sizeof(sdl_dlls[0]), "SDL" };

bool gemu_sdl_dll_missing(bool tell) { return dlls_missing(&sdl_probe, tell); }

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

static void sdl_delay(Uint32 ms) {
#ifndef _WIN64
    if (gemu_win_32s()) { gemu_win32s_wait_ms(ms); return; }   /* Sleep() returns at once there */
#endif
    Sleep(ms);
}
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

/* SDL2_image.dll gives only the SDL window's icon: without it, no icon */
static SDL_Surface *img_load(const char *file) { (void)file; return NULL; }

static FARPROC standin(const char *dll, const char *fn) {
    if (fn && _stricmp(dll, "SDL2_image.dll") == 0)
        return strcmp(fn, "IMG_Load") == 0 ? (FARPROC)(void (*)(void))img_load : NULL;
    if (!fn || !gemu_sdl_dll_missing(false) ||
        (_stricmp(dll, "SDL2.dll") != 0 && _stricmp(dll, "SDL2_ttf.dll") != 0))
        return NULL;
    for (size_t i = 0; i < sizeof(standins) / sizeof(standins[0]); i++)
        if (strcmp(standins[i].name, fn) == 0) return (FARPROC)standins[i].fn;
    return NULL;
}
#endif /* GEMU_DELAY_SDL */

#ifdef GEMU_DELAY_WS2
/* ── Winsock: wsock32.dll without ws2_32.dll, stand-ins without either ──── */

static int WSAAPI ws_startup(WORD version, LPWSADATA data) {
    (void)version;
    if (data) memset(data, 0, sizeof *data);
    return WSASYSNOTREADY;
}
static int WSAAPI ws_cleanup(void) { return SOCKET_ERROR; }
static int WSAAPI ws_get_last_error(void) { return WSASYSNOTREADY; }
static SOCKET WSAAPI ws_socket(int af, int type, int protocol) {
    (void)af; (void)type; (void)protocol;
    return INVALID_SOCKET;
}
static int WSAAPI ws_closesocket(SOCKET s) { (void)s; return SOCKET_ERROR; }
static struct hostent *WSAAPI ws_gethostbyname(const char *name) { (void)name; return NULL; }
static u_short WSAAPI ws_htons(u_short v) { return (u_short)(v << 8 | v >> 8); }
static u_long WSAAPI ws_htonl(u_long v) {
    return v << 24 | (v & 0xFF00) << 8 | (v >> 8 & 0xFF00) | v >> 24;
}
static unsigned long WSAAPI ws_inet_addr(const char *cp) { (void)cp; return INADDR_NONE; }

static const struct { const char *name; void (*fn)(void); } ws_standins[] = {
#define S(name, fn) { #name, (void (*)(void))(fn) }
    S(WSAStartup, ws_startup),       S(WSACleanup, ws_cleanup),
    S(WSAGetLastError, ws_get_last_error),
    S(socket, ws_socket),            S(closesocket, ws_closesocket),
    S(gethostbyname, ws_gethostbyname),
    S(htons, ws_htons),              S(ntohs, ws_htons),
    S(htonl, ws_htonl),              S(ntohl, ws_htonl),
    S(inet_addr, ws_inet_addr),
#undef S
};

#ifndef GEMU_WS2_DLL
#define GEMU_WS2_DLL "ws2_32.dll"     /* another name: a test of the fallback */
#endif
static bool is_ws2(const char *dll) { return dll && _stricmp(dll, GEMU_WS2_DLL) == 0; }

/* For the helper's dliFailLoadLib on ws2_32.dll: wsock32.dll, or gemu.exe
 * (which exports nothing: each call then comes back as dliFailGetProc, for
 * a stand-in) */
static HMODULE ws2_instead(void) {
    static volatile LONG told;
    HMODULE ws = LoadLibraryA("wsock32.dll");
    if (ws) return ws;
    if (!InterlockedExchange(&told, 1)) {
        fprintf(stderr, "gemu: no Winsock (neither ws2_32.dll nor wsock32.dll): "
                        "networking is off\n");
        fflush(stderr);
    }
    return GetModuleHandleA(NULL);
}

static FARPROC ws_standin(const char *fn) {
    for (size_t i = 0; fn && i < sizeof(ws_standins) / sizeof(ws_standins[0]); i++)
        if (strcmp(ws_standins[i].name, fn) == 0) return (FARPROC)ws_standins[i].fn;
    return NULL;
}
#endif /* GEMU_DELAY_WS2 */

static FARPROC WINAPI delay_load_failed(unsigned notify, PDelayLoadInfo info) {
    char msg[300], detail[200] = "";
    const char *dll = info && info->szDll ? info->szDll : "a DLL";
    const char *fn = info && info->dlp.fImportByName ? info->dlp.szProcName : NULL;
#ifdef GEMU_DELAY_WS2
    if (is_ws2(dll) && notify == dliFailLoadLib) return (FARPROC)ws2_instead();
    if (is_ws2(dll) && notify == dliFailGetProc && info && info->hmodCur == GetModuleHandleA(NULL)) {
        FARPROC s = ws_standin(fn);
        if (s) return s;
        /* a call needing a socket, which none of the stand-ins ever made */
        snprintf(msg, sizeof(msg), "No Winsock: %s needs ws2_32.dll or wsock32.dll.",
                 fn ? fn : "a network call");
        report(msg, "", MB_ICONERROR);
        ExitProcess(1);
    }
#endif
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
        error = sdl_probe.error;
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
