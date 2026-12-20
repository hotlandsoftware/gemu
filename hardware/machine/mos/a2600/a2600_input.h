#pragma once
/*
 * Atari 2600 input: the controllers in the two jacks, the console's
 * switches, and the host's keys, mouse and the monitor's sendkey that
 * drive them.
 *
 * Each kind of controller is one row of a table (a2600_input.c): its
 * -device name, the four port A lines it pulls low, and the TIA inputs it
 * drives (INPT4/5 fire, INPT0-3 pots).  A new controller is a new row (and
 * its A2600Controller value); the RIOT, the TIA and the jacks' plugging
 * just ask the table.
 */
#include "atari2600.h"

/* The window's actions for what's plugged in: one page of five per
 * controller, then the console's five, all in [atari2600]. */
void    a26_input_cfg(const MosConfig *cfg, GemuDisplayConfig *in);
/* The jacks "left" and "right" (device_add / device_del, Input menu). */
void    a26_jacks_register(Atari2600State *s);
/* The RIOT's ports: the controllers' lines (A), the console's switches (B). */
uint8_t a26_read_pa(void *ud);
uint8_t a26_read_pb(void *ud);
/* Once a host frame: sendkey's buttons, the switches' toggles, the paddles
 * turned, then the TIA's inputs as the controllers drive them. */
void    a26_input_frame(Atari2600State *s);
