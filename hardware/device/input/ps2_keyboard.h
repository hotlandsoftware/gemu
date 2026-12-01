#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PS2_KEYBOARD_QUEUE_SIZE 64

typedef struct Ps2Keyboard {
    uint8_t queue[PS2_KEYBOARD_QUEUE_SIZE];
    uint8_t queue_pos, queue_len;
    uint8_t pending_command;
    uint8_t leds;
    uint8_t typematic;
    uint8_t scan_set;
    uint8_t last_sent;
    bool scanning;
    /* Not state: the 8042's translation (command byte bit 6), which
     * i8042_sync_translate() copies here.  Scancode set 2 through the
     * translating 8042 reaches the processor as set 1, so keys are queued
     * as set 1 then; untranslated they come in the keyboard's own set. */
    bool translated;
} Ps2Keyboard;

void ps2_keyboard_init(Ps2Keyboard *kbd);
void ps2_keyboard_command(Ps2Keyboard *kbd, uint8_t command);
bool ps2_keyboard_has_data(const Ps2Keyboard *kbd);
/* Free bytes in the output queue: a host feeding keys can wait for room
 * rather than lose them when the queue is full. */
unsigned ps2_keyboard_room(const Ps2Keyboard *kbd);
uint8_t ps2_keyboard_read(Ps2Keyboard *kbd);

/* Keys are queued in the keyboard's scancode set (F0h; set 2 after a
 * reset), as the processor will read them: set 1 while the 8042
 * translates.  Set 1 selected explicitly is sent as set 1 either way, and
 * so is set 3 through a translating 8042 (garbage on real hardware). */
/* Host key symbols use the X11/RFB values for non-ASCII keys.  ASCII
 * printable characters may be passed directly. */
void ps2_keyboard_key(Ps2Keyboard *kbd, uint32_t keysym, bool down);
void ps2_keyboard_tap(Ps2Keyboard *kbd, uint32_t keysym);

