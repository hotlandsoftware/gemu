#pragma once
/*
 * The Apple I without a monitor ROM at $FF00: a built-in stand-in for the
 * Woz monitor that reads lines from the keyboard (ADDR, ADDR.ADDR, ADDR:
 * bytes, ADDR R / R), and the ECHO routine ($FFEF) trapped so programs that
 * print through it still work.  With the ROM present none of this runs.
 */
#include "machine_apple1.h"

#define APPLE1_WOZ_ECHO    0xFFEFu
#define APPLE1_ECHO_CYCLES (1000000u / 30u) /* 300 baud, 10 bits/char, at 1 MHz */

/* The CPU at ECHO without the ROM: the character printed, an RTS done. */
bool apple1_romless_woz_trap(Apple1State *s);
/* "\" and a new line, as the Woz monitor prompts. */
void apple1_monitor_prompt(Apple1State *s);
/* The keys typed since, through the built-in monitor. */
void apple1_monitor_poll(Apple1State *s);

/* The machine's (machine_apple1.c), for the built-in monitor: a character
 * to the terminal (or the serial line / stdout), the keyboard and serial
 * line polled, the bus as the CPU reads it. */
void    apple1_write_display(Apple1State *s, uint8_t val);
void    apple1_poll_input_devices(Apple1State *s);
uint8_t apple1_read(uint16_t addr, void *ud);
