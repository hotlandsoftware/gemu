#pragma once
/*
 * The host keyboard's keys that have no ASCII code - the arrows and the
 * other navigation keys, F1-F12, Shift/Ctrl/Alt - as held-key display
 * actions (gemu_display.h), with the X11 keysym ps2_keyboard_key() takes for
 * each.  A machine with a PS/2 keyboard passes ps2_host_actions to its
 * display and feeds changes of the held-action mask with
 * ps2_host_keys_update(); typed text arrives separately as raw keys.
 */
#include <stdint.h>
#include "gemu/gemu_display.h"
#include "input/ps2_keyboard.h"

enum {
    PS2_HOST_KEY_UP, PS2_HOST_KEY_DOWN, PS2_HOST_KEY_LEFT, PS2_HOST_KEY_RIGHT,
    PS2_HOST_KEY_HOME, PS2_HOST_KEY_END, PS2_HOST_KEY_PAGEUP, PS2_HOST_KEY_PAGEDOWN,
    PS2_HOST_KEY_INSERT, PS2_HOST_KEY_DELETE,
    PS2_HOST_KEY_F1,                            /* F1-F12 in order */
    PS2_HOST_KEY_LSHIFT = PS2_HOST_KEY_F1 + 12,
    PS2_HOST_KEY_RSHIFT, PS2_HOST_KEY_LCTRL, PS2_HOST_KEY_RCTRL,
    PS2_HOST_KEY_LALT, PS2_HOST_KEY_RALT,
    PS2_HOST_KEY_COUNT
};

extern const GemuActionDef ps2_host_actions[PS2_HOST_KEY_COUNT];
extern const uint32_t      ps2_host_keysyms[PS2_HOST_KEY_COUNT];

/* Press and release on the keyboard the keys whose bits changed from `old`
 * to `held`. */
void ps2_host_keys_update(Ps2Keyboard *kbd, uint32_t old, uint32_t held);
