#pragma once
/*
 * SDL2's key names (SDL_GetKeyFromName / SDL_GetKeyName, core/src/win32_keys.c)
 * with SDL's key codes (SDLK_*), without SDL: so a key name in a machine's
 * action table or in gemu.ini means the same key in every window.  The Win32
 * window reports its keys this way, and where SDL can't be had (no SDL2.dll,
 * no libSDL2 under --enable-modules) these are SDL's own two calls.  An
 * unknown name gives 0 (SDLK_UNKNOWN); a key without a name gives "".
 */
#include <stdint.h>

int32_t     gemu_win32_key_from_name(const char *name);
const char *gemu_win32_key_name(int32_t key);
