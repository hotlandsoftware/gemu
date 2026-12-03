#pragma once
/*
 * gemu-engine: game engines reimplemented as GEMU machines.  There is no
 * emulated CPU: the engine's own code runs natively, a frame per tick of
 * the machine's 60 Hz timer, and its picture is the machine's screen.
 *
 * For now: Zelda Classic 2.10 (-M zclassic-2.10): Link walking a quest.
 */
#include "gemu/display.h"
#include <stdbool.h>

typedef enum {
    ENGINE_MACHINE_ZC210,
} EngineMachineType;

typedef struct {
    EngineMachineType machine;
    GemuDisplayType   display_type;
    int               display_scale;
    bool              no_shutdown;
    const char       *rom;          /* the game data: a .qst quest */
    const char       *sysdir;       /* -L: where the game's own data files are */
    const char       *soundfont;    /* -soundfont: the .sf2 for MIDI music (NULL: look for one) */
} EngineConfig;

typedef struct Zc210State Zc210State;

Zc210State *engine_zc210_create(const EngineConfig *cfg);
void        engine_zc210_run(Zc210State *s, const EngineConfig *cfg);
void        engine_zc210_destroy(Zc210State *s);
