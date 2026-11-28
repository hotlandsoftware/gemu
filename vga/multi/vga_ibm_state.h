#pragma once
/* The IBM-compatible VGA's save state (stage I1): the four planes, the
 * sequencer, CRTC, graphics and attribute controllers, the DAC, the
 * latches, as GEMU_STATE_MEMBER items. */
#include "vga_ibm.h"
#include "gemu/dev/device.h"
#include <stdbool.h>

bool vga_ibm_state_add(GemuDevice *d, const char *prefix, VgaIbm *v);
