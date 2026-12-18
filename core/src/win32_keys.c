/*
 * win32_keys.c - SDL2's key names for SDL's key codes, the keys the Win32
 * window (gemu_display_win32.c) reports: gemu_win32_key_from_name() and
 * gemu_win32_key_name() (gemu/key_names.h) do what SDL_GetKeyFromName()
 * and SDL_GetKeyName() do, so key names in machines' action tables and in
 * gemu.ini mean the same as with SDL, and the window needs no SDL2.dll.
 * Plain C: --enable-modules builds use it too, for when libSDL2 is missing
 * (sdl_shim.c).
 */
#include "gemu/key_names.h"
#include <SDL2/SDL.h>        /* SDLK_* only */
#include <string.h>
#ifdef _WIN32
#  include "gemu/video_win32.h"
#else
#  include <strings.h>       /* strcasecmp */
#endif

static const struct { SDL_Keycode key; const char *name; } key_names[] = {
    { SDLK_RETURN, "Return" },        { SDLK_ESCAPE, "Escape" },
    { SDLK_BACKSPACE, "Backspace" },  { SDLK_TAB, "Tab" },
    { SDLK_SPACE, "Space" },          { SDLK_DELETE, "Delete" },
    { SDLK_CAPSLOCK, "CapsLock" },
    { SDLK_F1, "F1" },   { SDLK_F2, "F2" },   { SDLK_F3, "F3" },   { SDLK_F4, "F4" },
    { SDLK_F5, "F5" },   { SDLK_F6, "F6" },   { SDLK_F7, "F7" },   { SDLK_F8, "F8" },
    { SDLK_F9, "F9" },   { SDLK_F10, "F10" }, { SDLK_F11, "F11" }, { SDLK_F12, "F12" },
    { SDLK_F13, "F13" }, { SDLK_F14, "F14" }, { SDLK_F15, "F15" }, { SDLK_F16, "F16" },
    { SDLK_F17, "F17" }, { SDLK_F18, "F18" }, { SDLK_F19, "F19" }, { SDLK_F20, "F20" },
    { SDLK_F21, "F21" }, { SDLK_F22, "F22" }, { SDLK_F23, "F23" }, { SDLK_F24, "F24" },
    { SDLK_PRINTSCREEN, "PrintScreen" }, { SDLK_SCROLLLOCK, "ScrollLock" },
    { SDLK_PAUSE, "Pause" },          { SDLK_INSERT, "Insert" },
    { SDLK_HOME, "Home" },            { SDLK_PAGEUP, "PageUp" },
    { SDLK_END, "End" },              { SDLK_PAGEDOWN, "PageDown" },
    { SDLK_RIGHT, "Right" },          { SDLK_LEFT, "Left" },
    { SDLK_DOWN, "Down" },            { SDLK_UP, "Up" },
    { SDLK_NUMLOCKCLEAR, "Numlock" },
    { SDLK_KP_DIVIDE, "Keypad /" },   { SDLK_KP_MULTIPLY, "Keypad *" },
    { SDLK_KP_MINUS, "Keypad -" },    { SDLK_KP_PLUS, "Keypad +" },
    { SDLK_KP_ENTER, "Keypad Enter" },
    { SDLK_KP_1, "Keypad 1" }, { SDLK_KP_2, "Keypad 2" }, { SDLK_KP_3, "Keypad 3" },
    { SDLK_KP_4, "Keypad 4" }, { SDLK_KP_5, "Keypad 5" }, { SDLK_KP_6, "Keypad 6" },
    { SDLK_KP_7, "Keypad 7" }, { SDLK_KP_8, "Keypad 8" }, { SDLK_KP_9, "Keypad 9" },
    { SDLK_KP_0, "Keypad 0" },        { SDLK_KP_PERIOD, "Keypad ." },
    { SDLK_APPLICATION, "Application" },
    { SDLK_LCTRL, "Left Ctrl" },      { SDLK_LSHIFT, "Left Shift" },
    { SDLK_LALT, "Left Alt" },        { SDLK_LGUI, "Left GUI" },
    { SDLK_RCTRL, "Right Ctrl" },     { SDLK_RSHIFT, "Right Shift" },
    { SDLK_RALT, "Right Alt" },       { SDLK_RGUI, "Right GUI" },
};

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

int32_t gemu_win32_key_from_name(const char *name) {
    if (!name || !*name) return SDLK_UNKNOWN;
    for (size_t i = 0; i < sizeof key_names / sizeof *key_names; i++)
        if (!strcasecmp(name, key_names[i].name)) return key_names[i].key;
    /* one printable character: the key that types it (letters lower case) */
    if (!name[1] && (unsigned char)name[0] >= 0x20 && (unsigned char)name[0] < 0x7F)
        return (SDL_Keycode)lower((unsigned char)name[0]);
    return SDLK_UNKNOWN;
}

const char *gemu_win32_key_name(int32_t key) {
    static char one[2];
    for (size_t i = 0; i < sizeof key_names / sizeof *key_names; i++)
        if (key_names[i].key == key) return key_names[i].name;
    if (key > 0x20 && key < 0x7F) {
        one[0] = (char)(key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key);
        one[1] = 0;
        return one;
    }
    return "";
}

#ifdef _WIN32
/* ── Windows virtual keys → SDL key codes ────────────────────────────────── */

int32_t gemu_win32_key_from_vk(WPARAM vk, LPARAM lp) {
    bool ext = (lp >> 24) & 1;   /* extended key: the right-hand Ctrl/Alt, Keypad Enter */
    if (vk >= 'A' && vk <= 'Z') return (SDL_Keycode)(vk - 'A' + 'a');
    if (vk >= '0' && vk <= '9') return (SDL_Keycode)vk;
    if (vk >= VK_F1 && vk <= VK_F12) return SDLK_F1 + (SDL_Keycode)(vk - VK_F1);
    if (vk >= VK_F13 && vk <= VK_F24) return SDLK_F13 + (SDL_Keycode)(vk - VK_F13);
    if (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9) return SDLK_KP_1 + (SDL_Keycode)(vk - VK_NUMPAD1);
    switch (vk) {
    case VK_RETURN:   return ext ? SDLK_KP_ENTER : SDLK_RETURN;
    case VK_ESCAPE:   return SDLK_ESCAPE;
    case VK_BACK:     return SDLK_BACKSPACE;
    case VK_TAB:      return SDLK_TAB;
    case VK_SPACE:    return SDLK_SPACE;
    case VK_DELETE:   return SDLK_DELETE;
    case VK_INSERT:   return SDLK_INSERT;
    case VK_HOME:     return SDLK_HOME;
    case VK_END:      return SDLK_END;
    case VK_PRIOR:    return SDLK_PAGEUP;
    case VK_NEXT:     return SDLK_PAGEDOWN;
    case VK_LEFT:     return SDLK_LEFT;
    case VK_RIGHT:    return SDLK_RIGHT;
    case VK_UP:       return SDLK_UP;
    case VK_DOWN:     return SDLK_DOWN;
    case VK_CAPITAL:  return SDLK_CAPSLOCK;
    case VK_NUMLOCK:  return SDLK_NUMLOCKCLEAR;
    case VK_SCROLL:   return SDLK_SCROLLLOCK;
    case VK_SNAPSHOT: return SDLK_PRINTSCREEN;
    case VK_PAUSE:    return SDLK_PAUSE;
    case VK_APPS:     return SDLK_APPLICATION;
    case VK_SHIFT:    return ((lp >> 16) & 0xFF) == 0x36 ? SDLK_RSHIFT : SDLK_LSHIFT;
    case VK_CONTROL:  return ext ? SDLK_RCTRL : SDLK_LCTRL;
    case VK_MENU:     return ext ? SDLK_RALT : SDLK_LALT;
    case VK_LWIN:     return SDLK_LGUI;
    case VK_RWIN:     return SDLK_RGUI;
    case VK_NUMPAD0:  return SDLK_KP_0;
    case VK_DECIMAL:  return SDLK_KP_PERIOD;
    case VK_ADD:      return SDLK_KP_PLUS;
    case VK_SUBTRACT: return SDLK_KP_MINUS;
    case VK_MULTIPLY: return SDLK_KP_MULTIPLY;
    case VK_DIVIDE:   return SDLK_KP_DIVIDE;
    case VK_OEM_COMMA:  return SDLK_COMMA;
    case VK_OEM_PERIOD: return SDLK_PERIOD;
    case VK_OEM_MINUS:  return SDLK_MINUS;
    case VK_OEM_PLUS:   return SDLK_EQUALS;
    case VK_OEM_1:      return SDLK_SEMICOLON;
    case VK_OEM_2:      return SDLK_SLASH;
    case VK_OEM_3:      return SDLK_BACKQUOTE;
    case VK_OEM_4:      return SDLK_LEFTBRACKET;
    case VK_OEM_5:      return SDLK_BACKSLASH;
    case VK_OEM_6:      return SDLK_RIGHTBRACKET;
    case VK_OEM_7:      return SDLK_QUOTE;
    }
    return SDLK_UNKNOWN;
}
#endif /* _WIN32 */
