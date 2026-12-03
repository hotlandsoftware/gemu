/* Host keys without ASCII for a PS/2 keyboard: see ps2_host.h. */
#include "input/ps2_host.h"

const GemuActionDef ps2_host_actions[PS2_HOST_KEY_COUNT] = {
    { "key_up",        GEMU_ACTION(PS2_HOST_KEY_UP),        "Up" },
    { "key_down",      GEMU_ACTION(PS2_HOST_KEY_DOWN),      "Down" },
    { "key_left",      GEMU_ACTION(PS2_HOST_KEY_LEFT),      "Left" },
    { "key_right",     GEMU_ACTION(PS2_HOST_KEY_RIGHT),     "Right" },
    { "key_home",      GEMU_ACTION(PS2_HOST_KEY_HOME),      "Home" },
    { "key_end",       GEMU_ACTION(PS2_HOST_KEY_END),       "End" },
    { "key_page_up",   GEMU_ACTION(PS2_HOST_KEY_PAGEUP),    "PageUp" },
    { "key_page_down", GEMU_ACTION(PS2_HOST_KEY_PAGEDOWN),  "PageDown" },
    { "key_insert",    GEMU_ACTION(PS2_HOST_KEY_INSERT),    "Insert" },
    { "key_delete",    GEMU_ACTION(PS2_HOST_KEY_DELETE),    "Delete" },
    { "key_f1",        GEMU_ACTION(PS2_HOST_KEY_F1 + 0),    "F1" },
    { "key_f2",        GEMU_ACTION(PS2_HOST_KEY_F1 + 1),    "F2" },
    { "key_f3",        GEMU_ACTION(PS2_HOST_KEY_F1 + 2),    "F3" },
    { "key_f4",        GEMU_ACTION(PS2_HOST_KEY_F1 + 3),    "F4" },
    { "key_f5",        GEMU_ACTION(PS2_HOST_KEY_F1 + 4),    "F5" },
    { "key_f6",        GEMU_ACTION(PS2_HOST_KEY_F1 + 5),    "F6" },
    { "key_f7",        GEMU_ACTION(PS2_HOST_KEY_F1 + 6),    "F7" },
    { "key_f8",        GEMU_ACTION(PS2_HOST_KEY_F1 + 7),    "F8" },
    { "key_f9",        GEMU_ACTION(PS2_HOST_KEY_F1 + 8),    "F9" },
    { "key_f10",       GEMU_ACTION(PS2_HOST_KEY_F1 + 9),    "F10" },
    { "key_f11",       GEMU_ACTION(PS2_HOST_KEY_F1 + 10),   "F11" },
    { "key_f12",       GEMU_ACTION(PS2_HOST_KEY_F1 + 11),   "F12" },
    { "key_lshift",    GEMU_ACTION(PS2_HOST_KEY_LSHIFT),    "Left Shift" },
    { "key_rshift",    GEMU_ACTION(PS2_HOST_KEY_RSHIFT),    "Right Shift" },
    { "key_lctrl",     GEMU_ACTION(PS2_HOST_KEY_LCTRL),     "Left Ctrl" },
    { "key_rctrl",     GEMU_ACTION(PS2_HOST_KEY_RCTRL),     "Right Ctrl" },
    { "key_lalt",      GEMU_ACTION(PS2_HOST_KEY_LALT),      "Left Alt" },
    { "key_ralt",      GEMU_ACTION(PS2_HOST_KEY_RALT),      "Right Alt" },
};

const uint32_t ps2_host_keysyms[PS2_HOST_KEY_COUNT] = {
    0xff52, 0xff54, 0xff51, 0xff53, 0xff50,
    0xff57, 0xff55, 0xff56, 0xff63, 0xffff,
    0xffbe, 0xffbf, 0xffc0, 0xffc1, 0xffc2, 0xffc3,     /* F1-F6 */
    0xffc4, 0xffc5, 0xffc6, 0xffc7, 0xffc8, 0xffc9,     /* F7-F12 */
    0xffe1, 0xffe2, 0xffe3, 0xffe4, 0xffe9, 0xffea,     /* Shift/Ctrl/Alt L,R */
};

void ps2_host_keys_update(Ps2Keyboard *kbd, uint32_t old, uint32_t held) {
    uint32_t changed = old ^ held;
    for (unsigned i = 0; i < PS2_HOST_KEY_COUNT; i++)
        if (changed & GEMU_ACTION(i))
            ps2_keyboard_key(kbd, ps2_host_keysyms[i], (held & GEMU_ACTION(i)) != 0);
}
