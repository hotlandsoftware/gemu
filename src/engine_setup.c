/*
 * gemu-engine: game engines reimplemented as machines - for now Zelda
 * Classic 2.10 (Link walking a quest, on the way to playing them).
 */
#include "family_setup.h"
#include "engine.h"
#include "gemu/args.h"
#include "gemu/monitor.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *name;
    const char *canonical;
    const char *cpu;
    const char *vga;
    const char *soundhw;
    const char *chargen;
    const char *tv;
    const char *ram;
    const char *devices;
    const char *menu;
} MachineDef;

static const MachineDef machine_defs[] = {
#include "generated/machine_defaults.inc"
    { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL }
};

static const GemuDevDesc machines[] = {
#include "generated/machines_engine.inc"
};

static const GemuArgsDef def = {
    .prog         = "gemu",
    .machines     = machines,
    .n_machines   = (int)(sizeof machines / sizeof *machines),
    .display_mask = GEMU_DISP_F(GEMU_DISPLAY_SDL) | GEMU_DISP_F(GEMU_DISPLAY_NONE)
#ifdef GEMU_GTK
                  | GEMU_DISP_F(GEMU_DISPLAY_GTK)
#endif
#ifdef GEMU_QT6
                  | GEMU_DISP_F(GEMU_DISPLAY_QT6)
#endif
    ,
    .extra_help =
        "\nGame engines:\n"
        "  -M zclassic-2.10  Zelda Classic 2.10\n"
        "\nZelda Classic options:\n"
        "  FILE, -rom FILE   The quest (.qst) to play; quests saved by later\n"
        "                    versions (2.11, 2.50) are refused\n"
        "  -L DIR            Where Zelda Classic's fonts.dat, zelda.dat and\n"
        "                    sfx.dat are (font, colours, tunes, sounds), and\n"
        "                    sf2/default.sf2; else beside the quest, or in\n"
        "                    the current directory\n"
        "  -soundfont FILE   The SoundFont (.sf2) the MIDI music plays with\n"
        "\nZelda Classic keys:\n"
        "  Arrow keys        Walk\n"
        "  X, Z              A, B (the sword, the B item)\n"
        "  A, S              Choose the B item (L, R)\n"
        "  Enter             Start: the subscreen (choose the B item, Enter again\n"
        "                    to go back)\n"
        "  Space, M          Select, Map (not yet)\n"
        "  Page Up / Down    Jump to the previous / next DMap\n"
        "  Home              Back to the select screen (the save files)\n"
        "\nOn the select screen, type the name to register (Backspace, Delete,\n"
        "Left/Right edit it, Enter keeps it, Escape cancels); A on a file shows\n"
        "its details.  Saves go in ~/.gemu/zclassic-2.10/QUEST.sav (on Windows\n"
        "%LOCALAPPDATA%\\gemu\\zclassic-2.10\\)\n"
        "\nMonitor: 'quest' shows the quest and where Link is, 'warp <dmap> [screen]'\n"
        "takes him there\n"
        "\nNetplay (Netplay > Connect..., or the monitor's 'netplay'): up to 8\n"
        "players over Kaillera, each with their own Link, starting the quest\n"
        "afresh.  Players on the same screen share it: the same enemies, doors\n"
        "and each other's swords, boomerangs and other weapons.  Items, rupees,\n"
        "keys, magic, heart containers, dungeons and secrets are everyone's;\n"
        "bombs and hearts are each player's own, but what heals one heals all.\n"
        "Someone who's down watches the others (Left/Right) and comes back\n"
        "beside the one watched (A); when everyone's down it's CONTINUE or\n"
        "QUIT.  Everyone needs the same quest file.\n",
};

int engine_setup(int argc, char *argv[]) {
    EngineConfig cfg = {
        .machine       = ENGINE_MACHINE_ZC210,
        .display_type  = GEMU_DISPLAY_SDL,
        .display_scale = 0,
    };
    GemuArgs args = {
        .display_type  = cfg.display_type,
        .display_scale = cfg.display_scale,
    };

    char *rem[32];
    int nrem = 0;
    if (!gemu_args_parse(argc, argv, &def, &args, &nrem, rem))
        return 1;
    gemu_monitor_set_default(args.monitor_spec);
    if (args.machine_opts) {
        fprintf(stderr, "gemu: -M machine feature options are not supported by engines\n");
        return 1;
    }
    cfg.rom = args.rom_path;
    for (int i = 0; i < nrem; i++) {
        if (strcmp(rem[i], "-L") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -L requires an argument\n"); return 1; }
            cfg.sysdir = rem[++i];
            continue;
        }
        if (strcmp(rem[i], "-soundfont") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -soundfont requires an argument\n"); return 1; }
            cfg.soundfont = rem[++i];
            continue;
        }
        if (strcmp(rem[i], "-rom") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -rom requires an argument\n"); return 1; }
            cfg.rom = rem[++i];
            continue;
        }
        if (rem[i][0] != '-' && !cfg.rom) {
            cfg.rom = rem[i];
            continue;
        }
        fprintf(stderr, "gemu: unknown option '%s' (try -h)\n", rem[i]);
        return 1;
    }

    if (args.machine) {
        bool found = false;
        for (int i = 0; machine_defs[i].name; i++) {
            if (strcmp(args.machine, machine_defs[i].name) != 0)
                continue;
            if (strcmp(machine_defs[i].canonical, "zclassic-2.10") == 0)
                cfg.machine = ENGINE_MACHINE_ZC210;
            found = true;
            break;
        }
        if (!found) {
            fprintf(stderr, "gemu: unknown engine '%s'\n", args.machine);
            return 1;
        }
    }

    cfg.display_type  = args.display_type;
    cfg.display_scale = args.display_scale;
    cfg.no_shutdown   = args.no_shutdown;

    bool sdl_up = (gemu_display_is_sdl(cfg.display_type) ||
                   cfg.display_type == GEMU_DISPLAY_NONE);
    if (sdl_up && SDL_Init(0) < 0) {
        fprintf(stderr, "gemu: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    int rc = 1;
    if (cfg.machine == ENGINE_MACHINE_ZC210) {
        Zc210State *s = engine_zc210_create(&cfg);
        if (s) {
            engine_zc210_run(s, &cfg);
            engine_zc210_destroy(s);
            rc = 0;
        }
    }

    if (sdl_up)
        SDL_Quit();
    return rc;
}
