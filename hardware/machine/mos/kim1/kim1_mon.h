#pragma once
/*
 * The KIM monitor (the 6530-002's ROM), imitated: the keypad's commands
 * (AD, DA, +, GO, PC and the hex digits; ST and RS are the board's) and
 * the address and data they show on the LEDs, and the ROM's routines that
 * the CPU's reads of their first bytes trap - the display and keypad
 * scans, the tape, and a serial terminal's characters.
 */
#include "kim1.h"

/* A key's press (KIM1_ACT_ bits): the first one acted on. */
void     kim1_queue_keypress(Kim1State *s, uint32_t newly_pressed);
/* A typed character's key (0-9, a-f, < AD, > DA, p PC, + , g GO, s ST,
 * r RS), or 0. */
uint32_t kim1_raw_key_to_action(uint32_t cp);
/* One of the monitor's keys (0-F a digit, 10 AD, 11 DA, 12 +, 13 GO,
 * 14 PC): what the monitor does with it. */
void     kim1_panel_command(Kim1State *s, uint8_t key);
/* The panel's address and the byte there, to $FA/$FB/$F9 and the LEDs. */
void     kim1_panel_refresh(Kim1State *s);
/* The LEDs showing $FB $FA $F9 in hex, as SCANDS does. */
void     kim1_update_monitor_display(Kim1State *s);
/* A hex digit's segments. */
uint8_t  kim1_hex_to_segments(uint8_t v);
/* The CPU reading ROM address a: a trapped routine run (PC set) - true -
 * or not one. */
bool     kim1_rom_trap(Kim1State *s, uint16_t a);
