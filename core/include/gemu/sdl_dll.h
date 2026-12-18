#pragma once
/*
 * Windows builds load SDL2.dll and SDL2_ttf.dll on first use (configure
 * defines GEMU_DELAY_SDL), so gemu.exe starts without them.
 * gemu_sdl_dll_missing() is true when one can't be loaded: gemu then opens
 * the native window (-display win32) and plays audio with waveOut.  With
 * `tell`, the first call that finds it missing also says so, in a message
 * box; the display choice asks that way, audio quietly.
 *
 * GTK builds for Windows load GTK's DLLs on first use too (GEMU_DELAY_GTK):
 * gemu_gtk_dll_missing() is true when one won't load, and gemu then opens
 * the native window in place of -display gtk.  Both: core/src/win32_delayload.c.
 *
 * --enable-modules builds on Linux and the BSDs (GEMU_SDL_MODULE) load
 * libSDL2 on first use the same way (core/src/sdl_shim.c):
 * gemu_sdl_dll_missing() is true when it isn't installed.
 */
#include <stdbool.h>

#if defined(GEMU_DELAY_SDL) || defined(GEMU_SDL_MODULE)
bool gemu_sdl_dll_missing(bool tell);
#else
static inline bool gemu_sdl_dll_missing(bool tell) { (void)tell; return false; }
#endif

#ifdef GEMU_DELAY_GTK
bool gemu_gtk_dll_missing(bool tell);
#else
static inline bool gemu_gtk_dll_missing(bool tell) { (void)tell; return false; }
#endif
