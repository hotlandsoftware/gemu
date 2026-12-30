#pragma once
/* The IBM PCjr (4860, 1984): machine_ibmpcjr.c. */
#include "x86.h"

#define PCJR_RAM_BASE_SIZE 0x10000u   /* 64K on the system board */
#define PCJR_RAM_MAX       0x20000u   /* with the 64K memory and display expansion */

typedef struct PcjrState PcjrState;

PcjrState *pcjr_create(const X86Config *cfg);
void       pcjr_destroy(PcjrState *s);
void       pcjr_run(PcjrState *s, const X86Config *cfg);
