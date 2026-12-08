#pragma once
/*
 * Windows builds load SDL2.dll and SDL2_ttf.dll on first use (configure
 * defines GEMU_DELAY_SDL), so gemu.exe starts without them.
 * gemu_sdl_dll_missing() is true when one can't be loaded: gemu then opens
 * the native window (-display win32) and plays audio with waveOut.  With
 * `tell`, the first call that finds it missing also says so, in a message
 * box; the display choice asks that way, audio quietly.
 */
#include <stdbool.h>

#ifdef GEMU_DELAY_SDL
bool gemu_sdl_dll_missing(bool tell);
#else
static inline bool gemu_sdl_dll_missing(bool tell) { (void)tell; return false; }
#endif
