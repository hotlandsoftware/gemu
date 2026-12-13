#include "mos6502cfg.h"
#include "machine_mos.h"
#include "machine_apple1.h"
#include "nes.h"
#include "kim1.h"
#include "5clown.h"
#include "magicfly.h"
#include "um6578.h"
#include "atari400.h"
#include "atari2600.h"
#include "terminal/vt100.h"
#include "romdb.h"
#include "gemu/gemu.h"
#include "gemu/args.h"
#include "gemu/monitor.h"
#include "gemu/drive.h"
#include <SDL2/SDL.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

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

/* ── Device registry ─────────────────────────────────────────────────────── */

static const GemuDevDesc machines[] = {
#include "generated/machines_mos.inc"
};
static const GemuDevDesc cpus[] = {
    {"6501", "MOS Technology 6501"},
    {"6502", "MOS Technology 6502"},
    {"6507", "MOS Technology 6507 (6502 with 13 address pins, no IRQ/NMI)"},
    {"2a03", "Ricoh 2A03 (6502-like, no decimal mode)"},
    {"2a07", "Ricoh 2A07 (PAL NES CPU/APU, no decimal mode)"},
};
static const GemuDevDesc vgas[] = {
#include "generated/vgas_mos.inc"
};
static const GemuDevDesc chargens[] = {
#include "generated/chargens_mos.inc"
};

static const GemuArgsDef def = {
    .prog       = "gemu",
    .machines   = machines, .n_machines = (int)GEMU_ARRAY_LEN(machines),
    .cpus       = cpus,     .n_cpus     = (int)GEMU_ARRAY_LEN(cpus),
    .vgas       = vgas,     .n_vgas     = (int)GEMU_ARRAY_LEN(vgas),
    .display_mask = GEMU_DISP_F(GEMU_DISPLAY_SDL)
#ifdef GEMU_GTK
                  | GEMU_DISP_F(GEMU_DISPLAY_GTK)
#endif
#ifdef HAVE_CACA
                  | GEMU_DISP_F(GEMU_DISPLAY_CURSES)
#endif
                  | GEMU_DISP_F(GEMU_DISPLAY_NONE),
    /* -drive/-fda/-floppy: the NES's Famicom Disk System and the Atari
     * 810 load their own .fds/.atr images from the drive's file. */
    .block_devices    = true,
    .block_default_if = GEMU_DRIVE_IF_FLOPPY,
    .block_own_images = true,
    .extra_help =
        "\nArguments:\n"
        "  -m SIZE            Amount of memory i.e. 4K, 32K, 64K, 1M, etc.\n"
        "                     Bare number (64) is treated as kilobytes. Default: 64K.\n"
        "  -rom ADDR:FILE     Load a ROM image at CPU address ADDR\n"
        "  -rom FILE          Load a ROM image (or optional FDS BIOS with -device fds)\n"
        "  -rom DIR           Directory containing ROM files (identified by SHA256)\n"
#ifdef HAVE_LIBZIP
        "  -rom FILE.zip      Zip file containing ROM files (identified by SHA256)\n"
#endif
        "  -start ADDR        Override reset vector and start execution at ADDR\n"
        "  -cartridge FILE    Insert a cartridge.  NES: a .nes file, or an archive\n"
#ifdef HAVE_LIBZIP
        "                     of them (.7z, .zip): FILE.7z#NAME loads that one;\n"
#else
        "                     of them (.7z): FILE.7z#NAME loads that one;\n"
#endif
        "                     otherwise the best guess loads and the window\n"
        "                     asks which\n"
        "  -symbols FILE      Load assembler labels for the monitor (DASM -s, VICE)\n"
        "  -fda FILE          Insert a floppy disk image (-floppy is an alias;\n"
        "                     also -drive file=FILE[,if=floppy]): NES -device fds,\n"
        "                     Atari 400/800 -device atari810\n"
        "  -tape [ADDR:]FILE  Insert a cassette tape\n"
#ifdef HAVE_LUA
        "  -lua FILE          Run an FCEUX-Lua-subset script (NES only)\n"
#endif
        "  -cg NAME           Character generator\n"
        "  -vga NAME          Graphics card\n"
        "  -renderer MODE     Set SDL renderer: auto | software | accelerated (default: auto)\n"
        "  -soundhw CHIP      Insert a sound card (tia: Atari 2600)"
        " | 2a03,output=midi\n"
        "                     | 2a03,output=midi-mariones  (default: 2a03 for NES)\n"
        "  -soundfont FILE    The SoundFont (.sf2) MIDI output plays with when no\n"
        "                     MIDI synth is connected (default: sf2/default.sf2 in\n"
        "                     GEMU's settings folder, else the system's GM one);\n"
        "                     \"nes\": the NES's own pulse, triangle and noise waves\n"
        "  -M nes,-FEATURE    Disable NES feature: sweep_registers, dmc_channel,\n"
        "                     frame_irq, odd_frame_skip\n"
        "  -device NAME       Attach a device (use -device ? to list)\n"
        "\nExample commands:\n"
        "  ./bin/gemu -M mos -rom 0xE000:rom.bin\n"
        "  ./bin/gemu -M mos -rom 0x0000:6502_functional_test.bin -start 0x0400\n"
        "  ./bin/gemu -M nes -cartridge game.nes -vnc :1\n"
        "  ./bin/gemu -M nes -device fds -fda game.fds -device nes-controller\n"
        "  ./bin/gemu -M atari2600 -cartridge game.bin -device cx40 -device cx30\n"
#ifdef HAVE_LUA
        "  ./bin/gemu -M nes -cartridge game.nes -lua script.lua\n"
#endif
        ,
};

/* ── Memory size parsing ─────────────────────────────────────────────────── */

static uint32_t parse_size(const char *s) {
    char *end;
    uint32_t v = (uint32_t)strtoul(s, &end, 0);
    if      (*end == 'K' || *end == 'k') v *= 1024u;
    else if (*end == 'M' || *end == 'm') v *= 1024u * 1024u;
    else if (*end == '\0')               v *= 1024u;
    if (v == 0 || v > 0x10000u) {
        fprintf(stderr, "gemu: -m: invalid size '%s' (must be 1–64, with optional K/M suffix)\n", s);
        return 0;
    }
    return v;
}

static bool parse_soundhw(const char *hw, MosSoundType *out, uint32_t *mask) {
    if (strcmp(hw, "none") == 0) {
        *out = MOS_SOUND_NONE;
        *mask = 0;
        return true;
    }
    if (strcmp(hw, "2a03") == 0) {
        *out = MOS_SOUND_2A03;
        return true;
    }
    if (strcmp(hw, "pcspk") == 0) {
        *out = MOS_SOUND_PCSPK;
        return true;
    }
    if (strcmp(hw, "tia") == 0) {
        *out = MOS_SOUND_TIA;
        return true;
    }
    if (strcmp(hw, "2a03,output=midi") == 0) {
        *out = MOS_SOUND_2A03_MIDI;
        return true;
    }
    if (strcmp(hw, "2a03,output=midi-mariones") == 0) {
        *out = MOS_SOUND_2A03_MIDI_MARIONES;
        return true;
    }
    /* Composable arcade sound cards (QEMU -soundhw-style: comma-separated,
     * independently present chips that OR together, e.g. "ay8910,msm6295"
     * for 5clown's onboard PSG + ADPCM). Unlike the exact-string cases
     * above, these don't replace *out - they only ever set *mask.
     * "msm6295" is the official chip name; the source/internal symbols
     * still say OKI6295/okim6295.c (OKI is just the manufacturer). */
    char buf[128];
    if (snprintf(buf, sizeof(buf), "%s", hw) >= (int)sizeof(buf)) return false;
    uint32_t new_mask = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if      (strcmp(tok, "ay8910")  == 0) new_mask |= MOS_SOUNDHW_AY8910;
        else if (strcmp(tok, "msm6295") == 0) new_mask |= MOS_SOUNDHW_OKI6295;
        else return false;
    }
    if (new_mask == 0) return false;
    *mask = new_mask;
    return true;
}

static bool parse_cpu(const char *name, MosCpuType *out) {
    if (strcmp(name, "6501") == 0) {
        *out = MOS_CPU_6501;
        return true;
    }
    if (strcmp(name, "6502") == 0) {
        *out = MOS_CPU_6502;
        return true;
    }
    if (strcmp(name, "6507") == 0) {
        *out = MOS_CPU_6507;
        return true;
    }
    if (strcmp(name, "2a03") == 0) {
        *out = MOS_CPU_2A03;
        return true;
    }
    if (strcmp(name, "2a07") == 0) {
        *out = MOS_CPU_2A07;
        return true;
    }
    return false;
}

static bool parse_cg(const char *name, MosCharGenType *out) {
    if (strcmp(name, "auto") == 0) {
        *out = MOS_CG_AUTO;
        return true;
    }
    if (strcmp(name, "cm2140") == 0 || strcmp(name, "s2513") == 0 ||
        strcmp(name, "signetics2513") == 0) {
        *out = MOS_CG_CM2140;
        return true;
    }
    if (strcmp(name, "cm2140-compat") == 0) {
        *out = MOS_CG_CM2140_COMPAT;
        return true;
    }
    return false;
}

static bool attach_device(MosConfig *cfg, bool *want_vt100, const char *name,
                          bool quiet) {
    if (strcmp(name, "none") == 0) {
        cfg->devices_none = true;
        cfg->generic_keyboard = false;
        cfg->kim_keyboard = false;
        cfg->fds_enabled = false;
        cfg->atari810 = false;
        cfg->axlon1056 = false;
        *want_vt100 = false;
        cfg->want_wozmon = false;
        cfg->a1ci = false;
        cfg->n_ports = 0;
        cfg->n_a2600_ports = 0;
        cfg->a2600_ports[0] = cfg->a2600_ports[1] = A2600_CTRL_NONE;
        return true;
    }
    /* Atari 2600 controllers: one per jack, left first. */
    static const struct { const char *name; A2600Controller type; } a2600_devs[] = {
        {"cx40", A2600_CTRL_CX40}, {"cx10", A2600_CTRL_CX10}, {"cx30", A2600_CTRL_CX30},
    };
    for (int d = 0; d < (int)(sizeof(a2600_devs) / sizeof(a2600_devs[0])); d++) {
        if (strcmp(name, a2600_devs[d].name) != 0) continue;
        if (cfg->machine != MOS_MACHINE_ATARI2600) {
            if (!quiet) fprintf(stderr, "gemu: -device %s is supported by atari2600 only\n", name);
            return false;
        }
        if (cfg->n_a2600_ports >= A2600_PORTS) {
            if (!quiet) fprintf(stderr, "gemu: both controller jacks are already occupied\n");
            return false;
        }
        cfg->devices_none = false;
        cfg->a2600_ports[cfg->n_a2600_ports++] = a2600_devs[d].type;
        return true;
    }
    if (strcmp(name, "fds") == 0) {
        cfg->devices_none = false;
        cfg->fds_enabled = true;
        return true;
    }
    if (strcmp(name, "atari810") == 0) {
        if (cfg->machine != MOS_MACHINE_ATARI400) {
            if (!quiet) fprintf(stderr, "gemu: -device atari810 is supported by atari400 only\n");
            return false;
        }
        cfg->devices_none = false;
        cfg->atari810 = true;
        return true;
    }
    if (strcmp(name, "axlon1056") == 0) {
        if (cfg->machine != MOS_MACHINE_ATARI400) {
            if (!quiet) fprintf(stderr, "gemu: -device axlon1056 is supported by atari400 only\n");
            return false;
        }
        cfg->devices_none = false;
        cfg->axlon1056 = true;
        return true;
    }
    if (strcmp(name, "vt100") == 0) {
        cfg->devices_none = false;
        *want_vt100 = true;
        return true;
    }
    if (strcmp(name, "wozmon") == 0) {
        cfg->devices_none = false;
        cfg->want_wozmon = true;
        return true;
    }
    if (strcmp(name, "a1ci") == 0) {
        cfg->devices_none = false;
        cfg->a1ci = true;
        return true;
    }
    if (strcmp(name, "keyboard") == 0) {
        if (cfg->machine != MOS_MACHINE_ATARI400) {
            if (!quiet) fprintf(stderr, "gemu: -device keyboard is supported by atari400 only\n");
            return false;
        }
        cfg->devices_none = false;
        cfg->generic_keyboard = true;
        return true;
    }
    if (strcmp(name, "kim-keypad") == 0 || strcmp(name, "keypad") == 0) {
        cfg->devices_none = false;
        cfg->kim_keyboard = true;
        return true;
    }
    if (strcmp(name, "crt") == 0 || strcmp(name, "cheap-crt") == 0) {
        if (cfg->machine != MOS_MACHINE_NES) {
            if (!quiet) fprintf(stderr, "gemu: -device %s is not supported on this machine\n", name);
            return false;
        }
        if (cfg->is_pal) {
            // TODO: PAL support
            if (!quiet) fprintf(stderr,
                "gemu: -device %s is not supported on this machine\n", name);
            return false;
        }
        cfg->devices_none = false;
        /* "crt" always names the best available quality; "cheap-crt" is
         * permanently pinned to the cheap decode -- see MosCrtType in
         * mos6502cfg.h. */
        cfg->crt_type = strcmp(name, "cheap-crt") == 0 ? MOS_CRT_CHEAP : MOS_CRT_COMB;
        return true;
    }

    static const struct { const char *name; NesDeviceType type; } nes_devs[] = {
        {"nes-controller",   NES_DEVICE_CONTROLLER},
        {"zapper",           NES_DEVICE_ZAPPER},
        {"rob",              NES_DEVICE_ROB},
        {"rob-famicom",      NES_DEVICE_ROB_FAMICOM},
        {"famicom-mic",      NES_DEVICE_FC2_MIC},
        {"mouse",            NES_DEVICE_MOUSE},
        {"subor-mouse",      NES_DEVICE_MOUSE},
        {"snes-controller",  NES_DEVICE_SNES_CONTROLLER},
    };
    /* The Famicom keyboard plugs into the expansion port: the controllers
     * stay as they are */
    if (strcmp(name, "famicom-keyboard") == 0) {
        cfg->devices_none = false;
        cfg->famicom_keyboard = true;
        return true;
    }
    NesDeviceType type = NES_DEVICE_NONE;
    for (int d = 0; d < (int)(sizeof(nes_devs)/sizeof(nes_devs[0])); d++)
        if (strcmp(name, nes_devs[d].name) == 0) { type = nes_devs[d].type; break; }
    if (type == NES_DEVICE_NONE) {
        if (!quiet) fprintf(stderr, "gemu: unknown device '%s' (try -device ?)\n", name);
        return false;
    }
    if (cfg->n_ports >= NES_PORTS) {
        if (!quiet) fprintf(stderr, "gemu: all %d controller ports are already occupied\n", NES_PORTS);
        return false;
    }
    cfg->devices_none = false;
    cfg->ports[cfg->n_ports++] = type;
    return true;
}

static bool attach_default_devices(MosConfig *cfg, bool *want_vt100,
                                   const char *devices) {
    if (cfg->devices_none) return true;
    if (!devices || !devices[0]) return true;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", devices);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        while (*tok == ' ' || *tok == '\t') tok++;
        if (*tok && !attach_device(cfg, want_vt100, tok, false))
            return false;
    }
    return true;
}

static bool wants_no_default_devices(char **rem, int nrem) {
    for (int i = 0; i + 1 < nrem; i++)
        if (strcmp(rem[i], "-device") == 0 && strcmp(rem[i + 1], "none") == 0)
            return true;
    return false;
}

/* ── ROM argument parsing ────────────────────────────────────────────────── */

static bool add_rom(MosConfig *cfg, uint32_t addr, const char *path) {
    if (cfg->n_roms >= MOS_MAX_ROM_LOADS) {
        fprintf(stderr, "gemu: too many -rom loads (max %d)\n", MOS_MAX_ROM_LOADS);
        return false;
    }
    cfg->roms[cfg->n_roms].addr = addr;
    cfg->roms[cfg->n_roms].path = path;
    cfg->roms[cfg->n_roms].region = NULL;
    cfg->n_roms++;
    return true;
}

static bool romdb_add_mos(const char *path, const char *region, uint32_t addr, void *ud) {
    MosConfig *cfg = ud;
    if (cfg->n_roms >= MOS_MAX_ROM_LOADS) {
        fprintf(stderr, "gemu: too many ROMs (max %d)\n", MOS_MAX_ROM_LOADS);
        return false;
    }
    char *p = strdup(path);
    if (!p) return false;
    cfg->roms[cfg->n_roms].path = p;
    cfg->roms[cfg->n_roms].addr = addr;
    cfg->roms[cfg->n_roms].region = region;
    cfg->n_roms++;
    return true;
}

static bool parse_rom_arg(MosConfig *cfg, const char *arg) {
    uint32_t addr = 0;
    const char *path;
    if (gemu_parse_addr_arg("gemu", arg, &addr, &path) < 0) return false;
    return add_rom(cfg, addr, path);
}

static bool load_rom_arg(MosConfig *cfg, const char *arg, const char *romdb_machine) {
    struct stat st;
    if ((stat(arg, &st) == 0 && S_ISDIR(st.st_mode)) || romdb_is_zip(arg)) {
        int n = romdb_load_dir(arg, romdb_machine, romdb_add_mos, cfg);
        if (n < 0) return false;
        if (n == 0) {
            fprintf(stderr, "gemu: no known ROMs in '%s' for machine '%s'\n",
                    arg, romdb_machine);
            return false;
        }
        return true;
    }
    return parse_rom_arg(cfg, arg);
}

/* ── mos_setup ───────────────────────────────────────────────────────────── */

int mos_setup(int argc, char *argv[]) {
    if (argc < 2) {
        char *fake[] = {argv[0], "-h"};
        int rem = 0;
        gemu_args_parse(2, fake, &def, &(GemuArgs){}, &rem, NULL);
        return 1;
    }

    bool want_vt100 = false;

    MosConfig cfg = {
        .machine      = MOS_MACHINE_GENERIC,
        .cpu          = MOS_CPU_6502,
        .vga          = MOS_VGA_NONE,
        .display_type = GEMU_DISPLAY_NONE,
        .display_renderer = GEMU_RENDERER_AUTO,
        .display_scale = 0,          /* 0 = 1x unless -scale */
    };

    GemuArgs args = {
        .display_type  = cfg.display_type,
        .display_scale = cfg.display_scale,
    };
    const char *romdb_machine = "mos";

    char *rem[32]; int nrem = 0;
    if (!gemu_args_parse(argc, argv, &def, &args, &nrem, rem))
        return 1;
    gemu_monitor_set_default((args.display_type == GEMU_DISPLAY_CURSES &&
                              !args.monitor_spec) ? "none" : args.monitor_spec);
    /* -M NAME,OPTS: the machine's settings (only the NES has any; its
     * devices check them: machine_nes.c) */
    cfg.machine_opts = args.machine_opts && *args.machine_opts ? args.machine_opts : NULL;
    cfg.devices_none = wants_no_default_devices(rem, nrem);

    if (args.machine) {
        for (int i = 0; machine_defs[i].name; i++) {
            if (strcmp(args.machine, machine_defs[i].name) != 0) continue;
            const MachineDef *md = &machine_defs[i];
            const char *canon = md->canonical;
            /* ROM sets are registered per specific machine name (e.g.
             * "vssmb"), not per canonical dispatch target (e.g. "nes") -
             * aliased machines have their own distinct ROM sets even
             * though they share the same C code path. */
            romdb_machine = md->name;
            if      (strcmp(canon, "apple1") == 0) cfg.machine = MOS_MACHINE_APPLE1;
            else if (strcmp(canon, "mos")  == 0) cfg.machine = MOS_MACHINE_GENERIC;
            else if (strcmp(canon, "kim1") == 0) cfg.machine = MOS_MACHINE_KIM1;
            else if (strcmp(canon, "nes")  == 0) cfg.machine = MOS_MACHINE_NES;
            else if (strcmp(canon, "5clown") == 0) cfg.machine = MOS_MACHINE_5CLOWN;
            else if (strcmp(canon, "magicfly") == 0) cfg.machine = MOS_MACHINE_MAGICFLY;
            else if (strcmp(canon, "um6578") == 0) cfg.machine = MOS_MACHINE_UM6578;
            else if (strcmp(canon, "atari400") == 0) cfg.machine = MOS_MACHINE_ATARI400;
            else if (strcmp(canon, "atari2600") == 0) cfg.machine = MOS_MACHINE_ATARI2600;
            cfg.is_dendy = md->tv && strcmp(md->tv, "dendy") == 0;
            cfg.is_arcade = md->tv && strcmp(md->tv, "vs") == 0;
            cfg.is_pal   = cfg.is_dendy || (md->tv && strcmp(md->tv, "pal") == 0);
            cfg.is_secam = md->tv && strcmp(md->tv, "secam") == 0;
            cfg.is_7mezzo = strcmp(md->name, "7mezzo") == 0;
            cfg.machine_name = md->name;
            if (!args.cpu && md->cpu) {
                if (!parse_cpu(md->cpu, &cfg.cpu)) {
                    fprintf(stderr, "gemu: machine '%s' has unknown default cpu '%s'\n",
                            md->name, md->cpu);
                    return 1;
                }
            }
            if (!args.vga && md->vga) {
                if      (strcmp(md->vga, "rp2c02")      == 0) cfg.vga = MOS_VGA_RP2C02;
                else if (strcmp(md->vga, "rp2c04-0004") == 0) cfg.vga = MOS_VGA_RP2C04_0004;
                else if (strcmp(md->vga, "sh6578")      == 0) cfg.vga = MOS_VGA_SH6578;
            }
            if (md->soundhw && !parse_soundhw(md->soundhw, &cfg.sound, &cfg.sound_hw_mask)) {
                fprintf(stderr, "gemu: machine '%s' has unknown default soundhw '%s'\n",
                        md->name, md->soundhw);
                return 1;
            }
            if (md->chargen && !parse_cg(md->chargen, &cfg.char_gen)) {
                fprintf(stderr, "gemu: machine '%s' has unknown default chargen '%s'\n",
                        md->name, md->chargen);
                return 1;
            }
            if (md->ram && md->ram[0]) {
                uint32_t sz = parse_size(md->ram);
                if (!sz) return 1;
                cfg.mem_size = sz;
            }
            /* A -device for a controller port replaces the default
             * controller(s): the 2600's joystick, the NES/UM6578 pad. */
            static const char *const a2600_ctrls[] = { "cx40", "cx10", "cx30", NULL };
            static const char *const nes_ctrls[] = {
                "nes-controller", "zapper", "rob", "rob-famicom",
                "famicom-mic", "mouse", "subor-mouse", "snes-controller", NULL };
            const char *const *ctrls =
                cfg.machine == MOS_MACHINE_ATARI2600 ? a2600_ctrls :
                cfg.machine == MOS_MACHINE_NES || cfg.machine == MOS_MACHINE_UM6578 ? nes_ctrls : NULL;
            bool user_ctrl = false;
            for (int r = 0; ctrls && r + 1 < nrem; r++)
                for (int c = 0; strcmp(rem[r], "-device") == 0 && ctrls[c]; c++)
                    if (strcmp(rem[r + 1], ctrls[c]) == 0) user_ctrl = true;
            if (!user_ctrl && !attach_default_devices(&cfg, &want_vt100, md->devices))
                return 1;
            break;
        }
    }
    if (cfg.machine_opts && cfg.machine != MOS_MACHINE_NES && cfg.machine != MOS_MACHINE_ATARI2600 &&
        cfg.machine != MOS_MACHINE_ATARI400 && cfg.machine != MOS_MACHINE_GENERIC &&
        cfg.machine != MOS_MACHINE_APPLE1 && cfg.machine != MOS_MACHINE_KIM1 &&
        cfg.machine != MOS_MACHINE_5CLOWN && cfg.machine != MOS_MACHINE_MAGICFLY &&
        cfg.machine != MOS_MACHINE_UM6578) {
        /* the machines on the core route their own */
        fprintf(stderr, "gemu: -M settings (%s) are not supported on this machine\n", cfg.machine_opts);
        return 1;
    }

    if (args.cpu) {
        if (!parse_cpu(args.cpu, &cfg.cpu)) {
            fprintf(stderr, "gemu: unknown -cpu '%s' (use -cpu ? to list)\n", args.cpu);
            return 1;
        }
    }

    if (args.vga) {
        if      (strcmp(args.vga, "rp2c02")      == 0) cfg.vga = MOS_VGA_RP2C02;
        else if (strcmp(args.vga, "rp2c04-0004") == 0) cfg.vga = MOS_VGA_RP2C04_0004;
        else if (strcmp(args.vga, "sh6578")      == 0) cfg.vga = MOS_VGA_SH6578;
    }

    for (int i = 0; i < nrem; i++) {
        if (strcmp(rem[i], "-m") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -m requires an argument\n"); return 1; }
            uint32_t sz = parse_size(rem[++i]);
            if (!sz) return 1;
            cfg.mem_size = sz;
        } else if (strcmp(rem[i], "-rom") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -rom requires an argument\n"); return 1; }
            if (!load_rom_arg(&cfg, rem[++i], romdb_machine)) return 1;
        } else if (strcmp(rem[i], "-start") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -start requires an argument\n"); return 1; }
            cfg.start_addr     = (uint16_t)strtoul(rem[++i], NULL, 0);
            cfg.has_start_addr = true;
        } else if (strcmp(rem[i], "-cartridge") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -cartridge requires an argument\n"); return 1; }
            cfg.cart_path = rem[++i];
        } else if (strcmp(rem[i], "-symbols") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -symbols requires an argument\n"); return 1; }
            cfg.symbols_path = rem[++i];
        } else if (strcmp(rem[i], "-soundfont") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -soundfont requires an argument\n"); return 1; }
            cfg.soundfont = rem[++i];
        } else if (strcmp(rem[i], "-lua") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -lua requires an argument\n"); return 1; }
            cfg.lua_path = rem[++i];
#ifndef HAVE_LUA
            fprintf(stderr, "gemu: -lua: this build was compiled without Lua 5.1 support\n");
            return 1;
#endif
        } else if (strcmp(rem[i], "-tape") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -tape requires an argument\n"); return 1; }
            const char *path = NULL;
            uint32_t addr = 0;
            bool addr_explicit = false;
            const char *arg = rem[++i];
            if (cfg.machine == MOS_MACHINE_APPLE1 && !strchr(arg, ':')) {
                addr = 0x0280u;
                path = arg;
            } else {
                int r = gemu_parse_addr_arg("gemu", arg, &addr, &path);
                if (r < 0) return 1;
                addr_explicit = (r == 1);
            }
            cfg.tape_addr = (uint16_t)addr;
            cfg.tape_path = path;
            cfg.tape_addr_explicit = addr_explicit;
        } else if (strcmp(rem[i], "-cg") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -cg requires an argument\n"); return 1; }
            const char *name = rem[++i];
            if (strcmp(name, "?") == 0) {
                gemu_print_table("Available character generators",
                                 chargens, (int)GEMU_ARRAY_LEN(chargens));
                SDL_Quit(); return 0;
            }
            if (!parse_cg(name, &cfg.char_gen)) {
                fprintf(stderr, "gemu: unknown -cg '%s' (use -cg ? to list)\n", name);
                return 1;
            }
            cfg.char_gen_explicit = true;
        } else if (strcmp(rem[i], "-renderer") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -renderer requires an argument\n"); return 1; }
            const char *mode = rem[++i];
            if (strcmp(mode, "?") == 0) {
                printf("Available SDL renderers:\n");
                printf("  auto         Try accelerated rendering, fall back to software\n");
                printf("  software     Force SDL software renderer\n");
                printf("  accelerated  Require SDL accelerated renderer\n");
                SDL_Quit(); return 0;
            }
            if      (strcmp(mode, "auto") == 0)        cfg.display_renderer = GEMU_RENDERER_AUTO;
            else if (strcmp(mode, "software") == 0)    cfg.display_renderer = GEMU_RENDERER_SOFTWARE;
            else if (strcmp(mode, "accelerated") == 0) cfg.display_renderer = GEMU_RENDERER_ACCELERATED;
            else {
                fprintf(stderr, "gemu: unknown -renderer '%s' (use -renderer ? to list)\n", mode);
                return 1;
            }
        } else if (strcmp(rem[i], "-device") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -device requires an argument\n"); return 1; }
            const char *name = rem[++i];
            if (strcmp(name, "?") == 0) {
                static const GemuDevDesc3 devs[] = {
#include "generated/devices.inc"
                };
                gemu_print_table3("Available devices", devs,
                                  (int)(sizeof devs / sizeof *devs));
                SDL_Quit(); return 0;
            }
            if (!attach_device(&cfg, &want_vt100, name, false)) return 1;
        } else if (strcmp(rem[i], "-soundhw") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -soundhw requires an argument\n"); return 1; }
            const char *hw = rem[++i];
            if (strcmp(hw, "?") == 0) {
                printf("Available sound hardware:\n");
                printf("  2a03               Ricoh 2A03 APU -> SDL audio (default)\n");
                printf("  2a03,output=midi   Ricoh 2A03 APU -> MIDI output (or the built-in synth):\n"
                       "                     an instrument per pulse duty cycle, pitch bends,\n"
                       "                     volume envelopes, DMC drums\n");
                printf("  2a03,output=midi-mariones  BasicNES's MIDI, as it played: square,\n"
                       "                     square, recorder, gunshot\n");
                printf("  none               Disable sound output\n");
                printf("  ay8910             General Instrument AY-3-8910 PSG (5clown; stub, no synthesis yet)\n");
                printf("  msm6295            OKI MSM6295 ADPCM (5clown)\n");
                printf("                     ay8910/msm6295 are composable: -soundhw ay8910,msm6295\n");
                printf("  pcspk              Primitive 1-bit speaker (magicfly, 7mezzo)\n");
                printf("  tia                Atari TIA two-channel sound (atari2600)\n");
                SDL_Quit(); return 0;
            }
            if (!parse_soundhw(hw, &cfg.sound, &cfg.sound_hw_mask)) {
                fprintf(stderr, "gemu: unknown -soundhw '%s' (use -soundhw ? to list)\n", hw);
                return 1;
            }
            cfg.sound_explicit = true;
        } else if (strcmp(rem[i], "-ppu-debug") == 0) {
            cfg.ppu_debug = true;
        } else {
            fprintf(stderr, "gemu: unknown option '%s' (try -h)\n", rem[i]);
            return 1;
        }
    }

    if (args.rom_path) {
        if (!load_rom_arg(&cfg, args.rom_path, romdb_machine)) return 1;
    }

    cfg.display_type  = args.display_type;
    cfg.display_scale = args.display_scale;
    cfg.no_shutdown   = args.no_shutdown;

    if ((cfg.machine == MOS_MACHINE_APPLE1 ||
         cfg.machine == MOS_MACHINE_NES ||
         cfg.machine == MOS_MACHINE_KIM1 ||
         cfg.machine == MOS_MACHINE_5CLOWN ||
         cfg.machine == MOS_MACHINE_MAGICFLY ||
         cfg.machine == MOS_MACHINE_UM6578 ||
         cfg.machine == MOS_MACHINE_ATARI400 ||
         cfg.machine == MOS_MACHINE_ATARI2600)
        && !args.vnc_addr && !args.display_explicit) {
#ifdef GEMU_GTK
        bool um6578_mouse = cfg.machine == MOS_MACHINE_UM6578 &&
                            cfg.n_ports > 0 &&
                            cfg.ports[0] == NES_DEVICE_MOUSE;
        cfg.display_type = um6578_mouse ? gemu_display_default_window() : GEMU_DISPLAY_GTK;
#else
        cfg.display_type = gemu_display_default_window();
#endif
    }

    if (cfg.machine == MOS_MACHINE_NES) {
        if (!cfg.devices_none && cfg.n_ports == 0) {
            cfg.ports[cfg.n_ports++] = NES_DEVICE_CONTROLLER;
        } else if (!cfg.devices_none && cfg.n_ports == 1 &&
                   (cfg.ports[0] == NES_DEVICE_ZAPPER || cfg.ports[0] == NES_DEVICE_ROB ||
                    cfg.ports[0] == NES_DEVICE_ROB_FAMICOM)) {
            /* Zapper and R.O.B. go in port 2, with a controller to play */
            cfg.ports[1] = cfg.ports[0];
            cfg.ports[0] = NES_DEVICE_CONTROLLER;
            cfg.n_ports  = 2;
        }
    } else if (cfg.machine == MOS_MACHINE_UM6578) {
        /* SH6578 only wires up a single $4016 joypad shift register - no
         * second port, no zapper/keyboard latch like real NES - so just
         * default port 0 to a standard controller, same as NES does. */
        if (!cfg.devices_none && cfg.n_ports == 0)
            cfg.ports[cfg.n_ports++] = NES_DEVICE_CONTROLLER;
    }

    if ((cfg.machine == MOS_MACHINE_NES || cfg.machine == MOS_MACHINE_ATARI2600) &&
        !cfg.sound_explicit && cfg.sound != MOS_SOUND_NONE) {
        bool has_output = (gemu_display_is_sdl(cfg.display_type) ||
                           cfg.display_type == GEMU_DISPLAY_GTK ||
                           cfg.display_type == GEMU_DISPLAY_WIN32);
        if (!has_output)
            cfg.sound = MOS_SOUND_NONE;
    }

    /* The floppy drive from -fda / -drive (gemu/drive.h): an empty one
     * (-drive if=floppy) starts without a disk, as without -fda. */
    GemuDrive *floppy0 = gemu_drive_get(GEMU_DRIVE_IF_FLOPPY, 0, 0);
    if (floppy0 && gemu_drive_filename(floppy0)[0])
        cfg.fda_path = gemu_drive_filename(floppy0);
    if (!gemu_drive_check_unclaimed(args.machine ? args.machine : "nes"))
        return 1;
    if (floppy0 && cfg.machine != MOS_MACHINE_NES && cfg.machine != MOS_MACHINE_ATARI400) {
        fprintf(stderr, "gemu: -fda: machine type '%s' has no floppy drive\n",
                args.machine ? args.machine : "?");
        return 1;
    }

    if (cfg.machine == MOS_MACHINE_NES) {
        if (!cfg.cart_path && !cfg.fds_enabled) {
            bool have_chips = cfg.is_arcade && cfg.n_roms > 0;
            if (!have_chips) {
                if (cfg.is_arcade)
                    fprintf(stderr, "gemu: arcade machine requires a ROM set: -rom /path/to/roms/\n");
                else
                    fprintf(stderr, "gemu: NES requires -cartridge FILE.nes or -device fds\n");
                return 1;
            }
        }
        if (floppy0 && !cfg.fds_enabled) {
            fprintf(stderr, "gemu: -fda requires -device fds\n");
            return 1;
        }
    } else if (cfg.machine == MOS_MACHINE_ATARI2600) {
        if (!cfg.cart_path) {
            fprintf(stderr, "gemu: atari2600 requires -cartridge FILE (a .bin/.a26 ROM image)\n");
            return 1;
        }
    } else if (cfg.machine == MOS_MACHINE_ATARI400 && floppy0 && !cfg.atari810) {
        fprintf(stderr, "gemu: -fda requires -device atari810\n");
        return 1;

    } else if (cfg.machine != MOS_MACHINE_APPLE1) {
        if (cfg.n_roms == 0) {
            fprintf(stderr, "gemu: no ROM specified\n"
                            "  Load a single file:  -rom ADDR:FILE\n"
                            "  Load from directory: -rom /path/to/roms/\n");
            return 1;
        }
    }

    if (SDL_Init(0) < 0) {
        fprintf(stderr, "gemu: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    if (cfg.want_wozmon && cfg.machine != MOS_MACHINE_KIM1) {
        fprintf(stderr, "gemu: -device wozmon is currently supported by KIM-1 only\n");
        return 1;
    }
    if (cfg.a1ci && cfg.machine != MOS_MACHINE_APPLE1) {
        fprintf(stderr, "gemu: -device a1ci is supported by Apple I only\n");
        return 1;
    }
    if (cfg.tape_path && cfg.machine == MOS_MACHINE_APPLE1 && !cfg.a1ci) {
        fprintf(stderr, "gemu: Apple I -tape requires -device a1ci\n");
        return 1;
    }

    if (cfg.want_wozmon) {
        if (!cfg.has_start_addr) {
            cfg.start_addr     = 0x1AA0u;
            cfg.has_start_addr = true;
        }
        if (!want_vt100)
            want_vt100 = true; /* WozMon requires a serial terminal for I/O */
    }

    Vt100State *vt100 = NULL;
    GemuSerial  vt100_serial;
    if (want_vt100) {
        /* The Apple I does all its I/O through the terminal, so it's the main
         * window there; elsewhere it's a serial console beside the machine's. */
        const char *vt_role = cfg.machine == MOS_MACHINE_APPLE1 ? NULL
                            : cfg.want_wozmon ? "Wozniak Monitor"
                            : "VT100 Terminal";
        vt100 = vt100_create(cfg.display_type, vt_role);
        if (!vt100) { SDL_Quit(); return 1; }
        vt100_as_serial(vt100, &vt100_serial);
        cfg.serial = &vt100_serial;
    }

    int rc = 0;
    if (cfg.machine == MOS_MACHINE_NES) {
        NesState *s = nes_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        s->ppu.debug = cfg.ppu_debug;
        nes_run(s, &cfg);
        nes_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_APPLE1) {
        Apple1State *s = apple1_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        apple1_run(s, &cfg);
        apple1_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_KIM1) {
        Kim1State *s = kim1_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        kim1_run(s, &cfg);
        kim1_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_5CLOWN) {
        FiveClownState *s = fiveclown_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        fiveclown_run(s, &cfg);
        fiveclown_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_MAGICFLY) {
        MagicflyState *s = magicfly_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        magicfly_run(s, &cfg);
        magicfly_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_UM6578) {
        Um6578State *s = um6578_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        um6578_run(s, &cfg);
        um6578_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_ATARI2600) {
        Atari2600State *s = atari2600_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        atari2600_run(s, &cfg);
        atari2600_destroy(s);
    } else if (cfg.machine == MOS_MACHINE_ATARI400) {
        Atari400State *s = atari400_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        atari400_run(s, &cfg);
        atari400_destroy(s);
    } else {
        MosGenericState *s = mos_generic_create(&cfg);
        if (!s) { vt100_destroy(vt100); SDL_Quit(); return 1; }
        mos_generic_run(s, &cfg);
        mos_generic_destroy(s);
    }

    vt100_destroy(vt100);
    SDL_Quit();
    return rc;
}
