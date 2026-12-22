#include "family_setup.h"
#include "chip8.h"
#include "octo.h"
#include "gemu/gemu.h"
#include "gemu/args.h"
#include "gemu/monitor.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Device registry ─────────────────────────────────────────────────────── */

static const GemuDevDesc machines[] = {
#include "generated/machines_chip8.inc"
};
static const GemuDevDesc cpus[] = {
    {"chip8", "CHIP-8 bytecode interpreter (TCG-accelerated)"},
};
static const GemuArgsDef def = {
    .prog       = "gemu",
    .machines   = machines,  .n_machines = (int)(sizeof machines / sizeof *machines),
    .cpus       = cpus,      .n_cpus     = 1,
    .vgas       = NULL,      .n_vgas     = 0,
    .display_mask = GEMU_DISP_F(GEMU_DISPLAY_SDL)
#ifndef GEMU_NO_CURSES
                  | GEMU_DISP_F(GEMU_DISPLAY_CURSES)
#endif
                  | GEMU_DISP_F(GEMU_DISPLAY_NONE)
#ifdef GEMU_GTK
                  | GEMU_DISP_F(GEMU_DISPLAY_GTK)
#endif
#ifdef GEMU_QT6
                  | GEMU_DISP_F(GEMU_DISPLAY_QT6)
#endif
    ,
    .extra_help =
        "\nCHIP-8 options:\n"
        "  -rom FILE         The program (.ch8, or Octo source .8o); a bare FILE\n"
        "                    works too\n"
        "  -hz N, -speed N   Instructions per frame (default 10; 30 for .8o)\n"
        "  -fg RRGGBB, -bg RRGGBB  Pixel colours\n"
        "  -quirk-shift      8XY6/8XYE shift VX in place, as on SCHIP (default:\n"
        "                    VX = VY shifted, as on the COSMAC VIP)\n"
        "  -quirk-jump       BXNN jumps to XNN + VX, as on SCHIP (default: BNNN\n"
        "                    jumps to NNN + V0)\n"
        "Memory is the VIP's 4 KB; programs load at 200h.\n"
        "\nExample:\n"
        "  ./bin/gemu -M chip8 -rom pong.ch8\n",
};

/* ── Chip8-specific extra flags ──────────────────────────────────────────── */

int chip8_setup(int argc, char *argv[]) {
    if (argc < 2) {
        char *fake[] = {argv[0], "-h"};
        int rem = 0;
        gemu_args_parse(2, fake, &def, &(GemuArgs){}, &rem, NULL);
        return 1;
    }

    Chip8Config cfg = {
        .cpu_hz        = 0,
        .display_type  = GEMU_DISPLAY_SDL,
        .display_scale = 0,          /* 0 = 1x unless -scale */
        .quirk_shift   = false,
        .quirk_jump    = false,
        .fg_argb       = 0,
        .bg_argb       = 0xFF000000u,
    };

    GemuArgs args = {
        .display_type  = cfg.display_type,
        .display_scale = cfg.display_scale,
    };

    char *rem[32]; int nrem = 0;
    if (!gemu_args_parse(argc, argv, &def, &args, &nrem, rem))
        return 1;
    if (args.machine_opts) {
        fprintf(stderr, "gemu: -M machine feature options are not supported for CHIP-8 machines\n");
        return 1;
    }
    gemu_monitor_set_default(args.monitor_spec);

    cfg.rom_path     = args.rom_path;
    cfg.display_type = args.display_type;
    cfg.display_scale = args.display_scale;
    cfg.no_shutdown  = args.no_shutdown;

    for (int i = 0; i < nrem; i++) {
        if (strcmp(rem[i], "-rom") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -rom requires an argument\n"); return 1; }
            if (cfg.rom_path && strcmp(cfg.rom_path, rem[i + 1]) != 0) {
                fprintf(stderr, "gemu: two programs given ('%s' and -rom '%s'); give one\n",
                        cfg.rom_path, rem[i + 1]);
                return 1;
            }
            cfg.rom_path = rem[++i];
        } else if ((strcmp(rem[i], "-hz") == 0 || strcmp(rem[i], "-speed") == 0) && i + 1 < nrem) {
            int cpf = atoi(rem[++i]);
            cfg.cpu_hz = (cpf > 0) ? cpf : -1;
        } else if (strcmp(rem[i], "-m") == 0) {
            fprintf(stderr, "gemu: -m: CHIP-8 memory is fixed at 4 KB (12-bit addresses)\n");
            return 1;
        } else if (strcmp(rem[i], "-quirk-shift") == 0) {
            cfg.quirk_shift = true;
        } else if (strcmp(rem[i], "-quirk-jump") == 0) {
            cfg.quirk_jump = true;
        } else if (strcmp(rem[i], "-fg") == 0 && i + 1 < nrem) {
            cfg.fg_argb = 0xFF000000u | (uint32_t)strtoul(rem[++i], NULL, 16);
        } else if (strcmp(rem[i], "-bg") == 0 && i + 1 < nrem) {
            cfg.bg_argb = 0xFF000000u | (uint32_t)strtoul(rem[++i], NULL, 16);
        } else {
            fprintf(stderr, "gemu: unknown option '%s' (try -h)\n", rem[i]);
            return 1;
        }
    }

    {
        size_t rlen = cfg.rom_path ? strlen(cfg.rom_path) : 0;
        bool is_8o  = rlen >= 3 && cfg.rom_path[rlen - 3] == '.' && cfg.rom_path[rlen - 2] == '8' &&
                      (cfg.rom_path[rlen - 1] == 'o' || cfg.rom_path[rlen - 1] == 'O');   /* DEMO.8O on FAT */
        if (cfg.cpu_hz <= 0)
            cfg.cpu_hz = is_8o ? OCTO_DEFAULT_CPF : CHIP8_DEFAULT_CPF;
        if (!cfg.fg_argb)
            cfg.fg_argb = is_8o ? OCTO_DEFAULT_FG_ARGB : 0xFFFFFFFFu;
    }

    if (!cfg.rom_path) {
        fprintf(stderr, "gemu: no ROM specified (-rom FILE)\n");
        return 1;
    }

    bool sdl_up = (gemu_display_is_sdl(cfg.display_type));
    if (sdl_up && SDL_Init(0) < 0) {
        fprintf(stderr, "gemu: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    Chip8Machine *s = chip8_machine_create(&cfg);
    if (!s) { if (sdl_up) SDL_Quit(); return 1; }

    chip8_machine_run(s, &cfg);
    chip8_machine_destroy(s);

    if (sdl_up) SDL_Quit();
    return 0;
}
