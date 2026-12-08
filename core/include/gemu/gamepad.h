/*
 * gamepad.h - the first game controller, polled, for the windows that don't
 * get SDL's controller events: -display win32 and gtk.  (SDL's own window
 * keeps its event-driven controller in gemu_display_sdl.c.)
 *
 * Bindings are the ones gemu.ini keeps for SDL's window ("Controller a",
 * "Controller dpup", "Controller leftx-": SDL GameController names, any
 * case), so one gemu.ini serves every window.
 *
 * Two ways in: SDL's GameController API, polled (its mapping database
 * names the buttons of most pads), when SDL is there; on Windows without
 * SDL2.dll, and in PiXP, winmm's joystick API (joyGetPosEx), with an XInput
 * pad's layout: buttons 1-10 = A B X Y, the shoulders, Back, Start, the
 * sticks; X/Y the left stick, U/R the right, Z the triggers; the POV hat the
 * d-pad, or the left stick on a pad without one.
 */
#ifndef GEMU_GAMEPAD_H
#define GEMU_GAMEPAD_H
#include <stdbool.h>
#include <stddef.h>

typedef struct GemuGamepad GemuGamepad;

/* One input: a button, or an axis pushed past the dead zone one way. */
typedef struct {
    signed char button;   /* GEMU_PAD_BUTTON_*, or -1 */
    signed char axis;     /* GEMU_PAD_AXIS_*, or -1 */
    signed char dir;      /* the axis's way: -1 or +1 */
} GemuPadInput;

enum {   /* SDL_GameControllerButton's order */
    GEMU_PAD_BUTTON_A, GEMU_PAD_BUTTON_B, GEMU_PAD_BUTTON_X, GEMU_PAD_BUTTON_Y,
    GEMU_PAD_BUTTON_BACK, GEMU_PAD_BUTTON_GUIDE, GEMU_PAD_BUTTON_START,
    GEMU_PAD_BUTTON_LEFTSTICK, GEMU_PAD_BUTTON_RIGHTSTICK,
    GEMU_PAD_BUTTON_LEFTSHOULDER, GEMU_PAD_BUTTON_RIGHTSHOULDER,
    GEMU_PAD_BUTTON_DPUP, GEMU_PAD_BUTTON_DPDOWN, GEMU_PAD_BUTTON_DPLEFT, GEMU_PAD_BUTTON_DPRIGHT,
    GEMU_PAD_BUTTON_MISC1, GEMU_PAD_BUTTON_PADDLE1, GEMU_PAD_BUTTON_PADDLE2,
    GEMU_PAD_BUTTON_PADDLE3, GEMU_PAD_BUTTON_PADDLE4, GEMU_PAD_BUTTON_TOUCHPAD,
    GEMU_PAD_BUTTONS
};
enum {   /* SDL_GameControllerAxis's order */
    GEMU_PAD_AXIS_LEFTX, GEMU_PAD_AXIS_LEFTY, GEMU_PAD_AXIS_RIGHTX, GEMU_PAD_AXIS_RIGHTY,
    GEMU_PAD_AXIS_TRIGGERLEFT, GEMU_PAD_AXIS_TRIGGERRIGHT,
    GEMU_PAD_AXES
};

/* The gamepad (shared, counted: each open needs a close).  NULL when
 * there's no way to read one; a pad plugged in later is found. */
GemuGamepad *gemu_gamepad_open(void);
void         gemu_gamepad_close(GemuGamepad *p);

/* Read the pad now (call once per poll; cheap without one). */
void gemu_gamepad_update(GemuGamepad *p);

/* "Controller NAME" or "Controller AXIS+/-" (or without "Controller "). */
bool gemu_gamepad_parse(const char *binding, GemuPadInput *out);
bool gemu_gamepad_held(const GemuGamepad *p, GemuPadInput in);

/* An input pressed since the last call ("Controller NAME"), for binding:
 * call gemu_gamepad_update() first.  The first call only takes the state. */
bool gemu_gamepad_pressed(GemuGamepad *p, char *buf, size_t len);

/* The pad's name, or NULL with none plugged in. */
const char *gemu_gamepad_name(const GemuGamepad *p);

#endif
