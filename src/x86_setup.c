#include "family_setup.h"
#include "gemu/dev/option.h"
#include "ibm5150.h"
#include "ibmpcjr.h"
#include "romdb.h"
#include "gemu/args.h"
#include "gemu/monitor.h"
#include "gemu/drive.h"
#include "gemu/net.h"
#include "gemu/dev/device.h"
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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
#include "generated/machines_x86.inc"
};

static const GemuDevDesc cpus[] = {
    { "8086", "Intel 8086 (16-bit external bus)" },
    { "8088", "Intel 8088 (8-bit external bus, IBM 5150/5160)" },
};

static const GemuDevDesc vgas[] = {
#include "generated/vgas_x86.inc"
};

static const GemuArgsDef def = {
    .prog         = "gemu",
    .machines     = machines,
    .n_machines   = (int)(sizeof machines / sizeof *machines),
    .cpus         = cpus,
    .n_cpus       = (int)(sizeof cpus / sizeof *cpus),
    .vgas         = vgas,
    .n_vgas       = (int)(sizeof vgas / sizeof *vgas),
    .vga_options      = true,
    .block_devices    = true,
    .net_devices      = true,                /* -nic/-netdev for an ISA network card */
    .block_default_if = GEMU_DRIVE_IF_IDE,   /* QEMU's PC default */
    .display_mask = GEMU_DISP_F(GEMU_DISPLAY_SDL) | GEMU_DISP_F(GEMU_DISPLAY_NONE),
    .extra_help =
        "\nx86 options:\n"
        "  -rom FILE|DIR   Load a BIOS/BASIC image, or scan a directory for\n"
        "                  known ROMs by SHA-256 (e.g. -rom roms/ibm5150)\n"
        "  -m SIZE         RAM size, K/M suffix (default 64K; the 19OCT81 BIOS\n"
        "                  uses up to 544K, and POST takes ~50 s to test that)\n"
        "\nGeneric PC: -M generic-8086 runs on GEMU's own BIOS (no ROM; 640K by\n"
        "                  default, and an 8087) and takes the 5150's cards and\n"
        "                  drives.  -nodefaults leaves its 8087 out.\n"
        "  -boot [order=]DRIVES[,once=DRIVES][,menu=on|off][,strict=on|off]\n"
        "        [,reboot-timeout=MS][,splash-time=MS]\n"
        "                  generic-8086's boot order: a, b the diskettes, c the\n"
        "                  first hard disk (default ac).  Without -boot (or with\n"
        "                  menu=on), ESC at \"Press ESC for boot menu.\" picks one.\n"
        "                  Monitor: boot_set DRIVES for the next reset.  -hda..-hdd\n"
        "                  are its hard disks (the BIOS serves them: no adapter).\n"
        "\nIBM PCjr: -M ibmpcjr -rom roms/ibmpcjr (its 64K ROM, BIOS and Cassette\n"
        "                  BASIC; the character ROM, cga.chr, if there).  -m 64K or\n"
        "                  128K (default: with the memory and display expansion,\n"
        "                  which 80-column text and the 32K graphics modes need).\n"
        "                  One diskette drive (-fda); its own video, keyboard and\n"
        "                  SN76496 sound: no -vga, no cards, no 8087 socket.\n"
        "\nDiskettes: -fda/-fdb FILE or -drive file=FILE,if=floppy[,index=N]\n"
        "                  (160K/180K/320K/360K images; up to 4 drives).\n"
        "                  Without one, A: is an empty drive (insert a diskette\n"
        "                  with change floppy0 FILE or Blocks > Change..., then\n"
        "                  reset); -nodefaults leaves the adapter out.  With no\n"
        "                  diskette POST goes into Cassette BASIC.\n"
        "\nHard disks: -device ibm-fixed-disk -hda FILE [-hdb FILE]\n"
        "                  The IBM Fixed Disk Adapter (needs the 10/27/82 BIOS and\n"
        "                  the adapter ROM, found by -rom roms/ibm5150).  Each\n"
        "                  image's size picks its drive type from the ROM's table\n"
        "                  (5000059: 5, 10, 15 or 26 MB); type0=/type1=N choose\n"
        "                  one, romfile=FILE another ROM, interleave=N (default 6)\n"
        "                  how unformatted images are laid out; irq=5|2 and\n"
        "                  rom=off are the card's other jumpers.\n"
        "\nMath coprocessor: -device 8087  Intel 8087 in the socket beside the\n"
        "                  8088 (SW1-2 follows); its exceptions raise NMI.\n"
        "\nDIP switches: -M ibm5150,floppy=on|off,floppies=1-4,fpu=on|off,\n"
        "                  display=none|cga40|cga80|mono,ram-switch=SIZE\n"
        "                  override the ones set from -m, -vga and the drives.\n"
        "\nBIOS version: -M ibm5150,bios=24apr81|19oct81|16aug82|27oct82 picks one\n"
        "                  when the -rom folder has several (default 27oct82,\n"
        "                  else the newest there; bios=help lists them).\n"
        "\nVideo: -vga cga (default), -vga mda[,phosphor=green|amber|white]\n"
        "                  (the monochrome monitor: IBM 5151 green, amber or white)\n"
        "                  or -vga hercules[,phosphor=...] (Hercules Graphics Card)\n"
        "                  or -vga ega[,monitor=ecd|cd|mono][,memory=256K|128K|64K]\n"
        "                  (IBM Enhanced Graphics Adapter: its BIOS from the ROM set,\n"
        "                  which the 10/27/82 5150 BIOS starts)\n"
        "                  or -vga std (a VGA, as an 8-bit ISA card: 640x480 in 16\n"
        "                  colours, 320x200 in 256; its BIOS GEMU's own, at C0000h\n"
        "                  on the 5150, which its 10/27/82 BIOS starts too).\n"
        "                  Add a monochrome card beside the CGA, or the CGA beside\n"
        "                  one, with -device mda|hercules[,phosphor=...] or\n"
        "                  -device cga for a second monitor; the View menu (or\n"
        "                  Ctrl+Alt+1/2) switches between them.\n"
        "\nNetwork: -device ne1000[,base=0x300|0x320|0x340|0x360][,irq=3|2|4|5]\n"
        "                  [,netdev=ID][,mac=ADDR]  Novell NE1000 (8-bit ISA) on a\n"
        "                  -netdev (user, tap, wss), or -nic user,model=ne1000.\n"
        "                  No adapter unless asked for; no ROM needed.\n"
        "\nMouse: -device msmouse[,port=com2]  Microsoft serial mouse on COM1\n"
        "                  (or COM2), with its serial adapter.  Click the window\n"
        "                  to capture the mouse, Ctrl+Alt+G to release it.\n"
        "\nSound (cards from 86Box): -device adlib (OPL2 at 388h),\n"
        "                  -device sb2.0|sb1.5|sb[,base=0x220,irq=2|3|5|7,...]\n"
        "                  (Sound Blaster: DSP on DMA 1, OPL2; IRQ 5 on the 2.0,\n"
        "                  7 on the others), -device cms (Game Blaster, 220h).\n"
        "                  -soundhw sb[,adlib,...] adds cards with their defaults\n"
        "                  (-M ibm5150 -soundhw ? lists them).\n"
        "                  'wavcapture FILE' records the speaker and the cards.\n"
        "\nOption ROMs: -device isarom,bios_fn=FILE,bios_addr=0xD0000[,bios_size=8192]\n"
        "                  (isarom_dual/isarom_quad: bios_fn2=..., 3, 4): a board\n"
        "                  with ROM sockets C0000h-EE000h; the 10/27/82 BIOS runs\n"
        "                  what it finds at POST.  rom_writes_enabled=on: a flash\n"
        "                  part, kept in ~/.gemu/86box/ between runs.\n"
        "Not yet emulated: cassette, printer.  Monitor:\n"
        "'sendkey' types into the keyboard (sendkey PRINT spc 2+2 ret,\n"
        "sendkey ctrl-alt-delete); 'change floppy0 FILE' swaps diskettes.\n"
        "\nExample:\n"
        "  ./bin/gemu -M ibm5150 -rom roms/ibm5150 -display sdl\n",
};

static uint32_t parse_size(const char *s) {
    uint64_t v;   /* plain number = KiB */
    if (!gemu_parse_size(s, 10, &v) || v == 0 || v > IBM5150_RAM_MAX) {
        fprintf(stderr, "gemu: -m: invalid size '%s' (up to 640K)\n", s);
        return 0;
    }
    return (uint32_t)v;
}

typedef struct { X86Config *cfg; int loaded; } RomScanCtx;

static bool romdb_add_x86(const char *path, const char *region, uint32_t addr, void *ud) {
    (void)addr;
    RomScanCtx *ctx = ud;
    if (ctx->cfg->n_roms >= X86_MAX_ROM_LOADS) return false;
    X86RomLoad *r = &ctx->cfg->roms[ctx->cfg->n_roms++];
    r->path = strdup(path);
    r->region = region && region[0] ? strdup(region) : NULL;
    ctx->loaded++;
    return true;
}

/* The machine -M picked: its cards are the ones its device XMLs name. */
static const char *g_alias = "ibm5150";

/* A card for the 5150's slots (the generic-8086's are the same): a device
 * whose data/device XML names the machine and that has a core device
 * type (the 86Box ports, ...). */
static bool isa_card(const char *name) {
    static const GemuDevDesc3 devs[] = {
#include "generated/devices.inc"
    };
    for (size_t i = 0; i < sizeof devs / sizeof devs[0]; i++) {
        if (strcmp(devs[i].name, name))
            continue;
        size_t n = strlen(g_alias);
        for (const char *p = devs[i].machines; (p = strstr(p, g_alias)); p += n)
            if ((p == devs[i].machines || p[-1] == ' ') && (p[n] == ',' || p[n] == 0))
                return gemu_device_type_find(name) != NULL;
    }
    return false;
}

/* A network card: one of the 5150's ISA cards the net layer resolves. */
static bool nic_card(const char *name) {
    return !strcmp(name, "ne1000") && isa_card(name);
}

/* A sound card -soundhw takes: one of the 5150's ISA cards that the
 * sound hardware list has (<device kind="sound">). */
static bool sound_card(const char *name) {
    static const GemuDevDesc3 hw[] = {
#include "generated/soundhw.inc"
    };
    for (size_t i = 0; i < sizeof hw / sizeof hw[0]; i++)
        if (!strcmp(hw[i].name, name))
            return isa_card(name);
    return false;
}

int x86_setup(int argc, char *argv[]) {
    X86Config cfg = {
        .machine = X86_MACHINE_IBM5150,
        .cpu = X86_CPU_8088,
        .vga = X86_VGA_CGA,
        .ram_size = 64u << 10,   /* Cassette BASIC uses at most 64K, and more
                                    * RAM only lengthens POST's memory test */
        .display_type = GEMU_DISPLAY_SDL,
        .display_scale = 0,          /* 0 = 1x unless -scale */
    };
    GemuArgs args = {
        .display_type = cfg.display_type,
        .display_scale = cfg.display_scale,
    };

    char *rem[32];
    int nrem = 0;
    if (!gemu_args_parse(argc, argv, &def, &args, &nrem, rem))
        return 1;
    gemu_monitor_set_default(args.monitor_spec);
    cfg.machine_opts = args.machine_opts;   /* the machine's switches; it checks them */

    const char *alias = "ibm5150";
    if (args.machine) {
        const MachineDef *md = NULL;
        for (int i = 0; machine_defs[i].name; i++) {
            if (strcmp(args.machine, machine_defs[i].name) == 0) { md = &machine_defs[i]; break; }
        }
        if (!md) {
            fprintf(stderr, "gemu: unknown x86 machine '%s'\n", args.machine);
            return 1;
        }
        alias = md->canonical;
    }
    bool generic = strcmp(alias, "generic-8086") == 0;
    bool pcjr = strcmp(alias, "ibmpcjr") == 0;
    if (strcmp(alias, "ibm5150") != 0 && !generic && !pcjr) {
        fprintf(stderr, "gemu: '%s' is not implemented yet (only ibm5150, ibmpcjr and "
                        "generic-8086 are)\n", alias);
        return 1;
    }
    g_alias = alias;
    if (generic) {
        cfg.machine = X86_MACHINE_GENERIC8086;
        cfg.ram_size = 640u << 10;
        cfg.fpu = gemu_drive_defaults();   /* its 8087: -nodefaults leaves it out */
    }
    if (pcjr) {
        cfg.machine = X86_MACHINE_IBMPCJR;
        cfg.ram_size = PCJR_RAM_MAX;
        if (args.vga) {
            fprintf(stderr, "gemu: the PCjr has its own video (the Video Gate Array): no -vga\n");
            return 1;
        }
    }
    const char *boot_spec = NULL;

    if (args.cpu) {
        if (strcmp(args.cpu, "8086") == 0) cfg.cpu = X86_CPU_8086;
        else if (strcmp(args.cpu, "8088") == 0) cfg.cpu = X86_CPU_8088;
    }
    if (args.vga && strcmp(args.vga, "std") == 0) {
        if (args.vga_opts) {
            fprintf(stderr, "gemu: -vga std takes no options\n");
            return 1;
        }
        cfg.vga = X86_VGA_STD;
    } else if (args.vga && (strcmp(args.vga, "mda") == 0 || strcmp(args.vga, "hercules") == 0 ||
                            strcmp(args.vga, "ega") == 0)) {
        cfg.vga = strcmp(args.vga, "mda") == 0 ? X86_VGA_MDA
                : strcmp(args.vga, "ega") == 0 ? X86_VGA_EGA : X86_VGA_HERCULES;
        cfg.vga_opts = args.vga_opts;
    } else if (args.vga_opts) {
        fprintf(stderr, "gemu: -vga %s takes no options\n", args.vga);
        return 1;
    } else if (args.vga && strcmp(args.vga, "cga") != 0) {
        fprintf(stderr, "gemu: unknown x86 VGA '%s' (use -vga ? to list)\n", args.vga);
        return 1;
    }

    const char *nic_specs[X86_MAX_ISA_CARDS];   /* -device ne1000,...: in order */
    int n_nic_specs = 0;
    RomScanCtx ctx = { .cfg = &cfg, .loaded = 0 };
    const char *rom_arg = args.rom_path;
    for (int i = 0; i < nrem; i++) {
        if (strcmp(rem[i], "-m") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -m requires an argument\n"); return 1; }
            uint32_t sz = parse_size(rem[++i]);
            if (!sz) return 1;
            cfg.ram_size = sz;
        } else if (strcmp(rem[i], "-device") == 0) {
            /* A second display adapter on its own monitor: -device mda[,opts]
             * or -device cga, the one -vga didn't pick. */
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -device requires an argument\n"); return 1; }
            const char *dev = rem[++i];
            const char *comma = strchr(dev, ',');
            size_t len = comma ? (size_t)(comma - dev) : strlen(dev);
            if (len == 14 && strncmp(dev, "ibm-fixed-disk", 14) == 0) {
                if (cfg.hdc != X86_HDC_NONE) {
                    fprintf(stderr, "gemu: -device ibm-fixed-disk: only one hard disk controller fits\n");
                    return 1;
                }
                cfg.hdc = X86_HDC_IBM;
                cfg.hdc_opts = comma ? comma + 1 : NULL;
                continue;
            }
            if (len == 4 && strncmp(dev, "8087", 4) == 0) {
                if (comma) {
                    fprintf(stderr, "gemu: -device 8087 takes no options\n");
                    return 1;
                }
                cfg.fpu = true;   /* the socket beside the CPU: one, given once or twice */
                continue;
            }
            if (len == 7 && strncmp(dev, "msmouse", 7) == 0) {
                cfg.mouse_com = 1;
                if (comma && strcmp(comma + 1, "port=com2") == 0) cfg.mouse_com = 2;
                else if (comma && strcmp(comma + 1, "port=com1") != 0) {
                    fprintf(stderr, "gemu: -device msmouse takes port=com1 (default) or port=com2\n");
                    return 1;
                }
                continue;
            }
            char tname[64];
            snprintf(tname, sizeof tname, "%.*s", (int)(len < 63 ? len : 63), dev);
            if (nic_card(tname)) {
                /* a network card: the net layer takes netdev=, mac=, id=; it
                 * becomes a slot card once the adapters are resolved */
                static const char *const card_keys[] = { "base", "irq", NULL };
                if (!gemu_net_parse_device_card(dev, card_keys)) return 1;
                if (n_nic_specs == X86_MAX_ISA_CARDS) {
                    fprintf(stderr, "gemu: -device %s: the slots are full\n", tname);
                    return 1;
                }
                nic_specs[n_nic_specs++] = dev;
                continue;
            }
            if (isa_card(tname)) {
                if (cfg.n_isa_cards == X86_MAX_ISA_CARDS) {
                    fprintf(stderr, "gemu: -device %s: the slots are full\n", tname);
                    return 1;
                }
                cfg.isa_cards[cfg.n_isa_cards++] = dev;
                continue;
            }
            X86VgaType type;
            if (len == 3 && strncmp(dev, "mda", 3) == 0)      type = X86_VGA_MDA;
            else if (len == 3 && strncmp(dev, "cga", 3) == 0) type = X86_VGA_CGA;
            else if (len == 8 && strncmp(dev, "hercules", 8) == 0) type = X86_VGA_HERCULES;
            else {
                fprintf(stderr, "gemu: unknown x86 device '%.*s' (use -device ? to list)\n",
                        (int)len, dev);
                return 1;
            }
            if (comma && !x86_vga_mono(type)) {
                fprintf(stderr, "gemu: -device cga takes no options\n");
                return 1;
            }
            cfg.has_vga2 = true;
            cfg.vga2 = type;
            cfg.vga2_opts = comma ? comma + 1 : NULL;
        } else if (strcmp(rem[i], "-soundhw") == 0) {
            /* -soundhw NAME[,NAME...]: the cards, as -device NAME each
             * (their defaults; -device NAME,key=val for settings) */
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -soundhw requires an argument\n"); return 1; }
            char *list = strdup(rem[++i]), *save = NULL;   /* kept: isa_cards point into it */
            for (char *name = strtok_r(list, ",", &save); name; name = strtok_r(NULL, ",", &save)) {
                if (!strcmp(name, "none"))
                    continue;
                if (!sound_card(name)) {
                    fprintf(stderr, "gemu: unknown -soundhw '%s' for %s (use -M %s "
                            "-soundhw ? to list)\n", name, alias, alias);
                    return 1;
                }
                if (cfg.n_isa_cards == X86_MAX_ISA_CARDS) {
                    fprintf(stderr, "gemu: -soundhw %s: the slots are full\n", name);
                    return 1;
                }
                cfg.isa_cards[cfg.n_isa_cards++] = name;
            }
        } else if (strcmp(rem[i], "-boot") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -boot requires an argument\n"); return 1; }
            boot_spec = rem[++i];
        } else if (strcmp(rem[i], "-rom") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -rom requires an argument\n"); return 1; }
            rom_arg = rem[++i];
        } else {
            fprintf(stderr, "gemu: unknown option '%s' (try -h)\n", rem[i]);
            return 1;
        }
    }
    if (boot_spec && !generic) {
        fprintf(stderr, "gemu: -boot is for generic-8086; the %s's BIOS boots by its own rules\n", alias);
        return 1;
    }
    cfg.boot = boot_spec;
    if (pcjr && (cfg.hdc != X86_HDC_NONE || cfg.fpu || cfg.mouse_com || cfg.has_vga2 ||
                 cfg.n_isa_cards)) {
        fprintf(stderr, "gemu: the PCjr has no expansion slots for -device %s (and no 8087 "
                        "socket)\n",
                cfg.hdc != X86_HDC_NONE ? "ibm-fixed-disk" : cfg.fpu ? "8087"
                : cfg.mouse_com ? "msmouse" : cfg.has_vga2 ? "(a display card)" : cfg.isa_cards[0]);
        return 1;
    }
    if (generic && rom_arg) {
        fprintf(stderr, "gemu: generic-8086 has its own BIOS and takes no -rom (an option ROM "
                        "goes on a card: -device isarom,bios_fn=FILE,...)\n");
        return 1;
    }
    if (gemu_args_bios() && !generic && !gemu_args_is_help(gemu_args_bios())) {
        struct stat st;
        if (!rom_arg || !((stat(rom_arg, &st) == 0 && S_ISDIR(st.st_mode)) || romdb_is_zip(rom_arg))) {
            fprintf(stderr, "gemu: bios=%s picks a BIOS from a -rom folder or zip\n", gemu_args_bios());
            return 1;
        }
    }
    if (gemu_args_bios() && generic) {
        fprintf(stderr, "gemu: generic-8086 has its own BIOS (no bios= choice)\n");
        return 1;
    }
    if (rom_arg) {
        struct stat st;
        if ((stat(rom_arg, &st) == 0 && S_ISDIR(st.st_mode)) || romdb_is_zip(rom_arg)) {
            int n = romdb_load_dir(rom_arg, alias, romdb_add_x86, &ctx);
            if (n < 0) return 1;   /* romdb said why */
        } else if (cfg.n_roms < X86_MAX_ROM_LOADS) {
            X86RomLoad *r = &cfg.roms[cfg.n_roms++];
            r->path = rom_arg;
            r->region = NULL;
            ctx.loaded++;
        }
    }
    if (ctx.loaded == 0 && !generic) {
        fprintf(stderr, "gemu: %s needs a BIOS ROM (-rom FILE, or -rom DIR to scan)\n", alias);
        romdb_print_needed(alias);
        return 1;
    }

    if (cfg.has_vga2 && x86_vga_mono(cfg.vga2) == x86_vga_mono_opts(cfg.vga, cfg.vga_opts)) {
        static const char *const names[] = { "cga", "mda", "hercules", "ega", "std" };
        fprintf(stderr, "gemu: -device %s: can't go with -vga %s%s (one colour card, cga, and "
                        "one monochrome card, mda or hercules, which share ports; an ega is "
                        "the colour one, or the monochrome one with monitor=mono; std, the "
                        "VGA, the colour one)\n",
                names[cfg.vga2], names[cfg.vga],
                cfg.vga == X86_VGA_EGA && x86_vga_mono_opts(cfg.vga, cfg.vga_opts) ? ",monitor=mono" : "");
        return 1;
    }

    /* Networking, QEMU-style: no adapter unless one is asked for (the
     * 5150 came without); each becomes a card in a slot, named for its
     * backend (id=) so the card finds it. */
    {
        static const GemuDevDesc x86_nics[] = {
            { "ne1000", "Novell NE1000 (8-bit ISA, DP8390)" },
        };
        GemuNic **nics;
        int n_nics, k = 0;
        if (!gemu_net_resolve(x86_nics, 1, NULL, &nics, &n_nics))
            return 1;
        for (int j = 0; j < n_nics; j++) {
            const char *spec = gemu_nic_from_device(nics[j]) && k < n_nic_specs
                             ? nic_specs[k++] : gemu_nic_model(nics[j]);
            char *card;
            if (strstr(spec, ",id=")) {
                card = strdup(spec);
            } else {
                size_t n = strlen(spec) + strlen(gemu_nic_name(nics[j])) + 8;
                if ((card = malloc(n))) snprintf(card, n, "%s,id=%s", spec, gemu_nic_name(nics[j]));
            }
            if (!card) { fprintf(stderr, "gemu: out of memory\n"); return 1; }
            if (cfg.n_isa_cards == X86_MAX_ISA_CARDS) {
                fprintf(stderr, "gemu: %s: the slots are full\n", gemu_nic_name(nics[j]));
                return 1;
            }
            cfg.isa_cards[cfg.n_isa_cards++] = card;   /* kept for the run */
        }
    }

    if (pcjr && cfg.n_isa_cards) {
        fprintf(stderr, "gemu: the PCjr has no slot for a network card\n");
        return 1;
    }
    cfg.display_type = args.display_type;
    cfg.display_scale = args.display_scale;
    cfg.no_shutdown = args.no_shutdown;

    bool sdl_up = (gemu_display_is_sdl(cfg.display_type));
    if (sdl_up && SDL_Init(0) < 0) {
        fprintf(stderr, "gemu: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    if (pcjr) {
        PcjrState *j = pcjr_create(&cfg);
        if (!j || !gemu_drive_check_unclaimed(alias)) {
            pcjr_destroy(j);
            gemu_net_shutdown();
            if (sdl_up) SDL_Quit();
            return 1;
        }
        pcjr_run(j, &cfg);
        pcjr_destroy(j);
        gemu_net_shutdown();
        if (sdl_up) SDL_Quit();
        return 0;
    }
    Ibm5150State *s = ibm5150_create(&cfg);
    if (!s || !gemu_drive_check_unclaimed(alias)) {
        ibm5150_destroy(s);
        gemu_net_shutdown();
        if (sdl_up) SDL_Quit();
        return 1;
    }
    ibm5150_run(s, &cfg);
    ibm5150_destroy(s);
    gemu_net_shutdown();
    if (sdl_up) SDL_Quit();
    return 0;
}
