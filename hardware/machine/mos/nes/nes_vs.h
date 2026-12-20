#pragma once
/* The VS. System's board (nes_vs.c): the parts of machine_nes.c's console
 * that differ on the arcade board (cfg->is_arcade). */
#include "nes.h"
#include "gemu/dev/space.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* The cabinet's START is wired to the pad's bit 2 (the NES's Select). */
#define VS_BTN_START NES_BTN_SELECT

/* A trace of the board's I/O on stderr with GEMU_VS_DEBUG=1. */
bool nes_vs_debug_enabled(void);
#define VS_DEBUG(s, ...) do { \
    if ((s)->cfg->is_arcade && nes_vs_debug_enabled()) { \
        fprintf(stderr, "vs: " __VA_ARGS__); \
    } \
} while (0)

/* The board's program and character ROMs and its 2C04 palette, from the
 * chips cfg->roms names (regions "prg", "gfx1", "ppu1:palette"). */
bool    nes_vs_assemble(NesState *s, const MosConfig *cfg);

/* $4016/$4017 reads: a stick's serial bit with the coins, service and DIPs. */
uint8_t nes_vs_input_read(NesState *s, uint16_t addr);
/* The $4016 write's OUT0: latches the sticks while high. */
void    nes_vs_strobe(NesState *s, bool strobe);
/* $4020-$5FFF: the coin counter. */
extern const GemuHandlers nes_vs_bus;

/* The monitor's dipswitch, coin and service commands. */
void    nes_vs_monitor_setup(NesState *s);
