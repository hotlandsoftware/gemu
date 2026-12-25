#pragma once

/*
 * Save-state registration for the Merced core (ia64_state.c): every piece
 * of architectural and emulation state in struct Ia64Cpu, including the
 * cache-array model, as named items of a core device (gemu/dev/state.h).
 */

#include <stdbool.h>
#include "gemu/dev/device.h"

typedef struct Ia64Cpu Ia64Cpu;

/* Registers m's state on d (call from d's init hook).  True only if every
 * item was registered. */
bool ia64_state_add(GemuDevice *d, Ia64Cpu *m);
