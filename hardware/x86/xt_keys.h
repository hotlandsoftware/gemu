#pragma once
/*
 * The host's side of a keyboard that sends IBM PC/XT scan codes (set 1),
 * for the machines whose keyboards do - the 5150 and the PCjr - whatever
 * carries the codes to the board:
 *
 *   xt_keys_scan()      the display's held keys as make and break codes
 *   xt_sendkey()        the monitor's sendkey: QEMU's key names, combos
 *                       ("ctrl-alt-delete"), literal text (US layout)
 *   xt_ascii_to_scan()  a character's scan code, and whether it is shifted
 *
 * Each hands its codes to the caller's queue function, in order.
 */
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*XtKeyQueue)(void *ud, uint8_t code);

/* A sendkey name for a key a keyboard has beyond the 83 (the PCjr's Fn). */
typedef struct { const char *name; uint8_t code; } XtKeyName;

/* US layout: the scan code for an ASCII character, and whether it needs
 * shift.  False for a character no key types. */
bool xt_ascii_to_scan(char ch, uint8_t *code, bool *shift);

/* Compares the keys the display holds with key_down[] (indexed by scan
 * code, kept by the caller) and queues what changed.  Keys that changed
 * together go in a typist's order: releases first, modifiers inside. */
void xt_keys_scan(GemuDisplay *display, bool key_down[128], XtKeyQueue queue, void *ud);

/* The monitor's sendkey with its arguments; extra (n_extra entries, may be
 * NULL) adds key names. */
GemuMonCmd xt_sendkey(GemuMonitor *mon, const char *args, const XtKeyName *extra, size_t n_extra,
                      XtKeyQueue queue, void *ud);
