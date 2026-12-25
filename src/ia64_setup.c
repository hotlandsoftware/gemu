#include "family_setup.h"
#include "i2000.h"
#include "generic.h"
#include "romdb.h"
#include "gemu/args.h"
#include "gemu/drive.h"
#include "gemu/monitor.h"
#include "gemu/net.h"
#include "gemu/sha256.h"
#include <SDL2/SDL.h>
#include <inttypes.h>
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
#include "generated/machines_ia64.inc"
};

static const GemuDevDesc cpus[] = {
    { "merced",   "Intel Itanium (Merced) [working]" },
    { "mckinley", "Intel Itanium 2 (McKinley): the Merced core with Itanium 2's CPUID,"
                  " generic-ia64 only [partial]" },
};

static const GemuDevDesc vgas[] = {
#include "generated/vgas_ia64.inc"
};

/* The first entry is the default. */
static const GemuDevDesc accels[] = {
    { "jit",         "Translate IA-64 code to host code (x86-64 hosts) [default]" },
    { "interpreter", "Interpret one instruction slot at a time" },
};

static const GemuArgsDef def = {
    .prog         = "gemu",
    .machines     = machines,
    .n_machines   = (int)(sizeof machines / sizeof *machines),
    .cpus         = cpus,
    .n_cpus       = (int)(sizeof cpus / sizeof *cpus),
    .cpu_props    = true,
    .accels       = accels,
    .n_accels     = (int)(sizeof accels / sizeof *accels),
    .vgas         = vgas,
    .n_vgas       = (int)(sizeof vgas / sizeof *vgas),
    .display_mask = GEMU_DISP_F(GEMU_DISPLAY_SDL) | GEMU_DISP_F(GEMU_DISPLAY_NONE)
#ifdef GEMU_GTK
                  | GEMU_DISP_F(GEMU_DISPLAY_GTK)
#endif
#ifdef GEMU_QT6
                  | GEMU_DISP_F(GEMU_DISPLAY_QT6)
#endif
    ,
    .block_devices    = true,
    .block_default_if = GEMU_DRIVE_IF_IDE,
    .net_devices      = true,
    .extra_help =
        "\nIA64 options:\n"
        "  -rom FILE       Load firmware flash image (top-aligned, max 4 MiB)\n"
        "  -rom DIR|ZIP    Scan for known firmware by SHA-256\n"
        "  -bios FILE      Use FILE as the firmware (as QEMU's -bios); with\n"
        "                  -rom DIR the folder still supplies option ROMs;\n"
        "                  generic-ia64 without one runs its built-in GEMU EFI\n"
        "  -m SIZE         RAM size in MiB, or with K/M/G suffix (default 512)\n"
        "  -nvram FILE     Load and save the firmware's NVRAM in FILE: i2000's\n"
        "                  flash configuration database and RTC battery RAM\n"
        "                  (default: i2000-<firmware hash>.nvram in the config dir),\n"
        "                  generic's EFI variables (default: generic-ia64-efi.nvram\n"
        "                  with GEMU EFI, generic-ia64.nvram with -bios;\n"
        "                  'none' keeps them in memory only)\n"
        "  -boot [order=]DRIVES[,once=DRIVES][,menu=on|off][,strict=on|off]\n"
        "        [,reboot-timeout=MS][,splash-time=MS]\n"
        "                  generic-ia64 only, as QEMU's: boot c (the hard disk),\n"
        "                  d (the CD-ROM) or a (the floppy) first, then the next\n"
        "                  letter when that finds nothing; once= for the first\n"
        "                  boot only; strict=on tries only the letters given;\n"
        "                  reboot-timeout reboots after MS when nothing booted.\n"
        "                  GEMU EFI boots after a 5 s countdown (splash-time=MS\n"
        "                  sets it, menu=off skips it); default order c, d, a.\n"
        "                  QEMU's firmware: menu=on opens its EFI shell; default\n"
        "                  its own boot order (its NVRAM), then the CD-ROM\n"
        "  -rtc base=utc|localtime|DATE\n"
        "                  i2000 only: where the clock starts at power-on: the\n"
        "                  host's local time (default, as Windows expects), UTC,\n"
        "                  or a date such as 2006-06-17T16:01:21 or 2006-06-17;\n"
        "                  it runs on from there. A time set in the guest lasts\n"
        "                  until it powers off, as with QEMU\n"
        "  -cpu NAME[,vendor=STR][,family=N][,model=N][,stepping=N][,archrev=N]\n"
        "                  What the processor reports in its CPUID registers,\n"
        "                  over NAME's own (merced: GenuineIntel, family 7,\n"
        "                  model 0, stepping 6 = C0, archrev 0; mckinley:\n"
        "                  family 0x1F). N is 0-255, decimal or 0x hex; vendor\n"
        "                  is up to 16 characters; revision= is stepping=.\n"
        "                  Only the reported identity changes: the core is a\n"
        "                  Merced either way\n"
        "  -microprogram F Run an architectural microprogram on a bare core\n"
        "                  and print the resulting state (conformance testing;\n"
        "                  see tools/ia64_conformance.py)\n"
        "  -serial tcp:HOST:PORT\n"
        "                  generic machine only: attach COM1 to a listening\n"
        "                  TCP socket (a clean full-duplex byte stream, for\n"
        "                  a real Windows kernel debugger to connect to)\n"
        "\nThe SDL display is a front panel: CPU state, POST code, unhandled\n"
        "MMIO log, and the COM1 serial console (also echoed to stdout).\n"
        "Monitor: 'info cpu', 'step [N]', 'x ADDR [COUNT]' (phys hexdump).\n"
        "\nExample commands:\n"
        "  ./bin/gemu -M i2000 -rom roms/bios130.BIN\n"
        "  ./bin/gemu -M i2000 -rom roms/bios130.BIN -cdrom disc.iso\n"
        "  ./bin/gemu -M i2000 -rom roms/ -m 1G -display sdl\n",
};

/* ── -cpu NAME,PROP=VALUE,... ─────────────────────────────────────────────── */

/* NAME has been checked against cpus[] by the shared parser: copy it to
 * name and the properties to id. */
static bool parse_cpu(const char *spec, char *name, size_t name_len, Ia64CpuId *id) {
    memset(id, 0, sizeof *id);
    const char *p = strchr(spec, ',');
    size_t len = p ? (size_t)(p - spec) : strlen(spec);
    if (len >= name_len) len = name_len - 1;
    memcpy(name, spec, len);
    name[len] = '\0';
    while (p) {
        const char *prop = p + 1;
        p = strchr(prop, ',');
        size_t plen = p ? (size_t)(p - prop) : strlen(prop);
        const char *eq = memchr(prop, '=', plen);
        if (!eq || eq == prop || eq + 1 == prop + plen) {
            fprintf(stderr, "gemu: -cpu: expected PROP=VALUE, got '%.*s'\n", (int)plen, prop);
            return false;
        }
        size_t klen = (size_t)(eq - prop), vlen = plen - klen - 1;
        const char *val = eq + 1;
        if (klen == 6 && !strncmp(prop, "vendor", 6)) {
            if (vlen > 16) {
                fprintf(stderr, "gemu: -cpu: vendor is at most 16 characters\n");
                return false;
            }
            for (size_t i = 0; i < vlen; i++)
                if (val[i] < 0x20 || val[i] > 0x7E) {
                    fprintf(stderr, "gemu: -cpu: vendor must be printable ASCII\n");
                    return false;
                }
            memcpy(id->vendor, val, vlen);
            id->vendor[vlen] = '\0';
            continue;
        }
        char num[16];
        char *end;
        if (vlen >= sizeof num) vlen = sizeof num - 1;
        memcpy(num, val, vlen);
        num[vlen] = '\0';
        unsigned long v = strtoul(num, &end, 0);
        bool bad = *end || num[0] == '-' || v > 255;
#define PROP(key, field, flag) \
        else if (klen == sizeof key - 1 && !strncmp(prop, key, klen)) { \
            if (bad) { \
                fprintf(stderr, "gemu: -cpu: %s must be 0-255, got '%s'\n", key, num); \
                return false; \
            } \
            id->field = (uint8_t)v; \
            id->flag = true; \
        }
        if (0) {}
        PROP("family", family, has_family)
        PROP("model", model, has_model)
        PROP("stepping", stepping, has_stepping)
        PROP("revision", stepping, has_stepping)
        PROP("archrev", archrev, has_archrev)
        else {
            fprintf(stderr, "gemu: -cpu: unknown property '%.*s' (vendor, family, model,"
                    " stepping, archrev)\n", (int)klen, prop);
            return false;
        }
#undef PROP
    }
    return true;
}

/* ── Memory size parsing ─────────────────────────────────────────────────── */

/* QEMU semantics: a plain number is MiB; K/M/G/T suffixes (optionally
 * followed by "B" or "iB", any case) scale it, and "B" alone means bytes. */
/* QEMU's -rtc: "base=utc|localtime|DATE", DATE as 2006-06-17T16:01:21 or
 * 2006-06-17 (midnight). clock= and driftfix= are accepted with QEMU's
 * values and change nothing here: the clock always runs on guest time. */
static bool parse_rtc(const char *spec, Ia64RtcBase *base, int64_t *seconds) {
    char buf[128];
    if (strlen(spec) >= sizeof buf) {
        fprintf(stderr, "gemu: -rtc: option too long\n");
        return false;
    }
    strcpy(buf, spec);
    for (char *save = NULL, *opt = strtok_r(buf, ",", &save); opt;
         opt = strtok_r(NULL, ",", &save)) {
        if (strncmp(opt, "base=", 5) == 0) {
            const char *v = opt + 5;
            int y, mo, d, h = 0, mi = 0, sec = 0, n = 0;
            if (strcmp(v, "localtime") == 0) {
                *base = IA64_RTC_LOCALTIME;
            } else if (strcmp(v, "utc") == 0) {
                *base = IA64_RTC_UTC;
            } else if ((sscanf(v, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &sec, &n) == 6 ||
                        (h = mi = sec = 0, sscanf(v, "%4d-%2d-%2d%n", &y, &mo, &d, &n) == 3)) &&
                       v[n] == '\0') {
                static const unsigned char mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
                bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
                if (y < 1900 || y > 2099 || mo < 1 || mo > 12 || d < 1 ||
                    d > mdays[mo - 1] - (mo == 2 && !leap) || h > 23 || mi > 59 || sec > 59) {
                    fprintf(stderr, "gemu: -rtc: '%s' is not a date from 1900 to 2099\n", v);
                    return false;
                }
                /* Days since 1970-01-01 (Howard Hinnant's days_from_civil). */
                int64_t yy = y - (mo <= 2);
                int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
                int64_t yoe = yy - era * 400;
                int64_t doy = (153 * (mo > 2 ? mo - 3 : mo + 9) + 2) / 5 + d - 1;
                int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
                int64_t days = era * 146097 + doe - 719468;
                *base = IA64_RTC_DATE;
                *seconds = days * 86400 + h * 3600 + mi * 60 + sec;
            } else {
                fprintf(stderr, "gemu: -rtc: base= takes utc, localtime or a date "
                        "(2006-06-17T16:01:21 or 2006-06-17), not '%s'\n", v);
                return false;
            }
        } else if (strcmp(opt, "clock=host") == 0 || strcmp(opt, "clock=rt") == 0 ||
                   strcmp(opt, "clock=vm") == 0 || strcmp(opt, "driftfix=none") == 0 ||
                   strcmp(opt, "driftfix=slew") == 0) {
            /* QEMU's; the clock here always follows the guest. */
        } else {
            fprintf(stderr, "gemu: -rtc: unknown option '%s' (use base=utc|localtime|DATE)\n", opt);
            return false;
        }
    }
    return true;
}

static uint64_t parse_size(const char *s) {
    char *end;
    errno = 0;
    double d = strtod(s, &end);
    unsigned shift = 20;
    if (end == s || errno || d < 0) goto bad;
    switch (*end) {
    case '\0':          break;
    case 'B': case 'b': shift = 0;  end++; break;
    case 'K': case 'k': shift = 10; end++; break;
    case 'M': case 'm': shift = 20; end++; break;
    case 'G': case 'g': shift = 30; end++; break;
    case 'T': case 't': shift = 40; end++; break;
    default: goto bad;
    }
    if (shift && (*end == 'i' || *end == 'I')) end++;
    if (shift && (*end == 'B' || *end == 'b')) end++;
    if (*end) goto bad;
    d *= (double)(1ull << shift);
    if (d < (double)(16ull << 20) || d > (double)I2000_RAM_MAX) goto bad;
    return (uint64_t)d;
bad:
    fprintf(stderr, "gemu: -m: invalid size '%s' (16M-2G; plain number = MiB, "
            "or K/M/G suffix)\n", s);
    return 0;
}

/* ── Setup ───────────────────────────────────────────────────────────────── */

/* What -rom DIR scans found, by region, resolved before the machine is
 * created (the LAN's EEPROM records whether it has a boot ROM). */
#define IA64_MAX_FIRMWARE 8
typedef struct {
    char *firmware[IA64_MAX_FIRMWARE];
    int   n_firmware;
    char *video_rom;
    char *std_vga_rom;      /* SeaVGABIOS, for -vga std */
    char *nic_rom;
} RomScanCtx;

static bool romdb_add_ia64(const char *path, const char *region, uint32_t addr, void *ud) {
    (void)addr;   /* one flash image, always top-aligned */
    RomScanCtx *ctx = ud;
    if (region && strcmp(region, "vga") == 0) {
        free(ctx->video_rom);
        ctx->video_rom = strdup(path);
    } else if (region && strcmp(region, "vga-std") == 0) {
        free(ctx->std_vga_rom);
        ctx->std_vga_rom = strdup(path);
    } else if (region && strcmp(region, "nic") == 0) {
        free(ctx->nic_rom);
        ctx->nic_rom = strdup(path);
    } else if (ctx->n_firmware < IA64_MAX_FIRMWARE) {
        ctx->firmware[ctx->n_firmware++] = strdup(path);
    }
    return true;
}

static int cmp_path(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* -rom DIR (or .zip): scan by SHA-256; -rom FILE: the firmware image. */
static bool ia64_rom_arg(const char *arg, const char *alias, RomScanCtx *ctx,
                         const char **firmware_file) {
    struct stat st;
    if ((stat(arg, &st) == 0 && S_ISDIR(st.st_mode)) || romdb_is_zip(arg)) {
        if (romdb_load_dir(arg, alias, romdb_add_ia64, ctx) < 0) {
            fprintf(stderr, "gemu: cannot scan '%s'\n", arg);
            return false;
        }
        return true;
    }
    *firmware_file = arg;
    return true;
}

int ia64_setup(int argc, char *argv[]) {
    Ia64Config cfg = {
        .ram_size = 512ull << 20,
        .display_type = GEMU_DISPLAY_SDL,
        .display_scale = 0,          /* 0 = 1x unless -scale */
    };
    GemuArgs args = {
        .display_type = cfg.display_type,
        .display_scale = cfg.display_scale,
    };

    char *rem[32];
    int nrem = 0;
    bool rtc_given = false;
    const char *boot_spec = NULL;
    if (!gemu_args_parse(argc, argv, &def, &args, &nrem, rem))
        return 1;
    gemu_monitor_set_default(args.monitor_spec);
    if (args.machine_opts) {
        fprintf(stderr, "gemu: -M machine feature options are not supported by ia64 machines\n");
        return 1;
    }

    const char *alias = "i2000";
    if (args.machine) {
        const MachineDef *md = NULL;
        for (int i = 0; machine_defs[i].name; i++) {
            if (strcmp(args.machine, machine_defs[i].name) == 0) {
                md = &machine_defs[i];
                break;
            }
        }
        if (!md) {
            fprintf(stderr, "gemu: unknown ia64 machine '%s'\n", args.machine);
            return 1;
        }
        alias = md->canonical;
        if (md->ram) {
            uint64_t sz = parse_size(md->ram);
            if (!sz) return 1;
            cfg.ram_size = sz;
        }
    }

    /* Re-resolved by alias (not the -M lookup above) so the legacy
     * gemu-ia64 argv[0] entry point, which never sets args.machine and
     * falls back to the hardcoded "i2000" alias, still picks up i2000's
     * menu="disabled" default. */
    for (int i = 0; machine_defs[i].name; i++) {
        if (strcmp(alias, machine_defs[i].canonical) == 0) {
            cfg.menu_disabled = machine_defs[i].menu &&
                                 strcmp(machine_defs[i].menu, "disabled") == 0;
            break;
        }
    }

    char cpu_name[32] = "merced";
    Ia64CpuId cpu_id = {0};
    if (args.cpu && !parse_cpu(args.cpu, cpu_name, sizeof cpu_name, &cpu_id))
        return 1;
    if (strcmp(cpu_name, "mckinley") == 0 && strcmp(alias, "generic-ia64") != 0) {
        fprintf(stderr, "gemu: the %s is a Merced machine: -cpu mckinley is for generic-ia64"
                " (-cpu merced,family=... changes what its CPU reports)\n", alias);
        return 1;
    }
    cfg.cpu_id = cpu_id;

    /* Both machines have a PS/2 mouse port, so like a real machine they come
     * with a mouse attached; -device none (or -nodefaults) leaves it off,
     * and -device mouse puts it back.  (The keyboard is always there.) */
    cfg.mouse_enabled = gemu_drive_defaults();
    /* Both machines come with the i2000's CS4281 (generic carries it on
     * PCI 0:2.0); -soundhw ac97 / none choose otherwise. */
    cfg.sound = gemu_drive_defaults() ? PCI_AUDIO_CS4281 : PCI_AUDIO_NONE;

    RomScanCtx roms = {0};
    const char *firmware_file = NULL;
    if (args.rom_path && !ia64_rom_arg(args.rom_path, alias, &roms, &firmware_file))
        return 1;
    const char *serial_spec = NULL;
    for (int i = 0; i < nrem; i++) {
        if (strcmp(rem[i], "-rom") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -rom requires an argument\n"); return 1; }
            if (!ia64_rom_arg(rem[++i], alias, &roms, &firmware_file))
                return 1;
        } else if (strcmp(rem[i], "-bios") == 0) {
            /* QEMU's spelling of -rom FILE: always a firmware image, never a
             * folder to scan, and it wins over whatever -rom DIR found. */
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -bios requires an argument\n"); return 1; }
            const char *bios = rem[++i];
            struct stat st;
            if (stat(bios, &st) != 0 || !S_ISREG(st.st_mode)) {
                fprintf(stderr, "gemu: -bios: '%s' is not a firmware file\n", bios);
                return 1;
            }
            firmware_file = bios;
        } else if (strcmp(rem[i], "-m") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -m requires an argument\n"); return 1; }
            uint64_t sz = parse_size(rem[++i]);
            if (!sz) return 1;
            cfg.ram_size = sz;
        } else if (strcmp(rem[i], "-nvram") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -nvram requires an argument\n"); return 1; }
            cfg.nvram = rem[++i];
        } else if (strcmp(rem[i], "-boot") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -boot requires an argument\n"); return 1; }
            boot_spec = rem[++i];
        } else if (strcmp(rem[i], "-rtc") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -rtc requires an argument\n"); return 1; }
            if (!parse_rtc(rem[++i], &cfg.rtc_base, &cfg.rtc_base_seconds))
                return 1;
            rtc_given = true;
        } else if (strcmp(rem[i], "-soundhw") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -soundhw requires an argument\n"); return 1; }
            const char *hw = rem[++i];
            if (strcmp(hw, "none") == 0) cfg.sound = PCI_AUDIO_NONE;
            else if (strcmp(hw, "cs4281") == 0) cfg.sound = PCI_AUDIO_CS4281;
            else if (strcmp(hw, "ac97") == 0) cfg.sound = PCI_AUDIO_AC97;
            else {
                fprintf(stderr, "gemu: unknown -soundhw '%s' (cs4281, ac97, none; use -soundhw ?)\n", hw);
                return 1;
            }
        } else if (strcmp(rem[i], "-microprogram") == 0) {
            /* Architectural conformance harness - see src/ia64_selftest.c.
             * Runs bundles on a bare core and exits; no machine is created. */
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -microprogram requires an argument\n"); return 1; }
            return ia64_selftest_main(rem[++i]);
        } else if (strcmp(rem[i], "-serial") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -serial requires an argument\n"); return 1; }
            const char *spec = rem[++i];
            if (strcmp(spec, "stdio") != 0 && strncmp(spec, "tcp:", 4) != 0) {
                fprintf(stderr, "gemu: -serial: use 'stdio' or 'tcp:HOST:PORT'\n");
                return 1;
            }
            serial_spec = spec;
        } else if (strcmp(rem[i], "-device") == 0) {
            if (i + 1 >= nrem) { fprintf(stderr, "gemu: -device requires an argument\n"); return 1; }
            const char *dev = rem[++i];
            char model[32];
            if (gemu_net_device_model(dev, model, sizeof(model)) &&
                strcmp(model, "i82559") == 0) {
                if (!gemu_net_parse_device(dev)) return 1;
            } else if (strcmp(dev, "none") == 0) {
                /* no default devices (as on the other families): the mouse */
                cfg.mouse_enabled = false;
            } else if (strcmp(dev, "mouse") == 0) {
                cfg.mouse_enabled = true;
            } else {
                fprintf(stderr, "gemu: unknown device '%s' (use -device ? to list)\n", dev);
                return 1;
            }
        } else {
            fprintf(stderr, "gemu: unknown option '%s' (try -h)\n", rem[i]);
            return 1;
        }
    }

    cfg.display_type = args.display_type;
    cfg.display_scale = args.display_scale;
    bool is_i2000 = strcmp(alias, "generic-ia64") != 0;
    /* The i2000's display is the Rage 128 and its own video BIOS, or with
     * -vga std QEMU's standard VGA and SeaVGABIOS; "std" is the generic
     * machine's plain VGA. */
    cfg.vga = args.vga ? args.vga : (is_i2000 ? "rage128" : "std");
    if (is_i2000 && strcmp(cfg.vga, "rage128") != 0 && strcmp(cfg.vga, "std") != 0 &&
        strcmp(cfg.vga, "none") != 0) {
        fprintf(stderr, "gemu: %s has a Rage 128 display (-vga rage128), the standard "
                "VGA (-vga std) or none (-vga none)\n", alias);
        return 1;
    }
    if (!is_i2000 && strcmp(cfg.vga, "std") != 0) {
        fprintf(stderr, "gemu: %s has the standard VGA only (-vga std)\n", alias);
        return 1;
    }
    cfg.no_shutdown = args.no_shutdown;
    cfg.jit = !args.accel || strcmp(args.accel, "jit") == 0;

    /* An explicit -rom FILE picks the firmware; otherwise the scans' only
     * match, or the first by file name when a folder holds several. */
    const char *rom_arg = firmware_file;
    if (!rom_arg && roms.n_firmware) {
        qsort(roms.firmware, (size_t)roms.n_firmware, sizeof(char *), cmp_path);
        rom_arg = roms.firmware[0];
        for (int i = 1; i < roms.n_firmware; i++)
            fprintf(stderr, "gemu: %s: using firmware '%s', not '%s' "
                    "(-bios FILE selects one)\n", alias, rom_arg, roms.firmware[i]);
    }
    cfg.video_rom = roms.video_rom;
    if (is_i2000 && strcmp(cfg.vga, "std") == 0) {
        /* SeaVGABIOS: the -rom folder's, else an installed QEMU's or
         * SeaBIOS's (any release: it is a PCI option ROM like any other). */
        static const char *const sys[] = {
            "/usr/share/qemu/vgabios-stdvga.bin",
            "/usr/share/seabios/vgabios-stdvga.bin",
            "/usr/local/share/qemu/vgabios-stdvga.bin",
            "/opt/homebrew/share/qemu/vgabios-stdvga.bin",
        };
        cfg.video_rom = roms.std_vga_rom;
        for (size_t k = 0; !cfg.video_rom && k < sizeof sys / sizeof *sys; k++)
            if (access(sys[k], R_OK) == 0)
                cfg.video_rom = sys[k];
    }
    cfg.nic_rom = roms.nic_rom;

    /* Networking, QEMU-style: an 82559 is each machine's one adapter (the
     * i2000's onboard LAN; generic carries it on PCI 0:1.0) and its default
     * (on a user-mode backend); -nic none / -nodefaults leave it out. */
    {
        static const GemuDevDesc ia64_nics[] = {
            { "i82559", "Intel 82559 PRO/100" },
        };
        GemuNic **nics;
        int n_nics;
        if (!gemu_net_resolve(ia64_nics, 1,
                              gemu_drive_defaults() ? "i82559" : NULL,
                              &nics, &n_nics))
            return 1;
        if (n_nics > 1) {
            fprintf(stderr, "gemu: %s has one network adapter (an i82559); "
                    "%d were asked for\n", alias, n_nics);
            return 1;
        }
        cfg.nic = n_nics ? nics[0] : NULL;
    }

    /* The production firmware has its own 82559 UNDI driver; only the SDV
     * build needs one from the NIC's expansion ROM (an IA-64 build, which
     * QEMU's stock efi-eepro100.rom is not: it carries x86 drivers only). */
    if (cfg.nic && !cfg.nic_rom && rom_arg) {
        static const char sdv_sha256[] =
            "3a2ab2ecfd1b700ab6328fbc13c2b3d37111b1f1fdda17544dd1374c52aa5983";
        uint8_t digest[GEMU_SHA256_DIGEST_LEN];
        char hex[65];
        if (gemu_sha256_file(rom_arg, digest)) {
            gemu_sha256_hex(digest, hex);
            if (strcmp(hex, sdv_sha256) == 0)
                fprintf(stderr, "gemu: i2000: warning: this SDV EFI build has no "
                        "built-in network driver and no IA-64 UNDI ROM was found; "
                        "EFI network boot may fail (Windows' own driver is "
                        "unaffected)\n");
        }
    }

    if (serial_spec && strcmp(alias, "generic-ia64") != 0) {
        fprintf(stderr, "gemu: -serial is only supported by the generic machine\n");
        return 1;
    }

    bool sdl_up = (gemu_display_is_sdl(cfg.display_type));
    if (sdl_up && SDL_Init(0) < 0) {
        fprintf(stderr, "gemu: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    if (boot_spec && strcmp(alias, "generic-ia64") != 0) {
        fprintf(stderr, "gemu: -boot is for generic-ia64; the %s's firmware has its own "
                "Boot Manager for that\n", alias);
        return 1;
    }
    if (strcmp(alias, "generic-ia64") == 0) {
        if (rtc_given) {
            fprintf(stderr, "gemu: -rtc is for the i2000; generic-ia64's clock is the host's UTC\n");
            return 1;
        }
        GenericConfig gcfg = {
            .ram_size = cfg.ram_size,
            .display_type = cfg.display_type,
            .display_scale = cfg.display_scale,
            .no_shutdown = cfg.no_shutdown,
            .jit = cfg.jit,
            .cpu = cpu_name,
            .cpu_id = cpu_id,
            .serial_spec = serial_spec,
            .menu_disabled = cfg.menu_disabled,
            .mouse_enabled = cfg.mouse_enabled,
            .nvram = cfg.nvram,
            .boot = boot_spec,
            .builtin_firmware = !rom_arg,
            .nic = cfg.nic,
            .sound = cfg.sound,
        };
        /* Its disks are SCSI (the LSI53C895A): -hda/-cdrom and -drive
         * without if= go there. */
        if (!gemu_drive_resolve_default_if(GEMU_DRIVE_IF_SCSI))
            return 1;
        Ia64GenericState *g = ia64_generic_create(&gcfg);
        if (!g)
            return 1;
        if (!gemu_drive_check_unclaimed(alias)) {
            ia64_generic_destroy(g);
            return 1;
        }
        if (rom_arg && !ia64_generic_load_firmware(g, rom_arg)) {
            ia64_generic_destroy(g);
            return 1;
        }
        ia64_generic_run(g, &gcfg);
        ia64_generic_destroy(g);
        if (sdl_up)
            SDL_Quit();
        return 0;
    }

    Ia64I2000State *s = ia64_i2000_create(&cfg);
    if (!s)
        return 1;
    if (!gemu_drive_check_unclaimed(alias)) {
        ia64_i2000_destroy(s);
        return 1;
    }

    bool have_fw = false;
    if (rom_arg) {
        have_fw = ia64_i2000_load_firmware(s, rom_arg);
        if (!have_fw) {
            ia64_i2000_destroy(s);
            return 1;
        }
    }

    if (!have_fw) {
        fprintf(stderr, "gemu: %s needs a firmware image (-bios FILE, or -rom DIR to scan)\n", alias);
        romdb_print_needed(alias);
        ia64_i2000_destroy(s);
        return 1;
    }

    ia64_i2000_run(s, &cfg);
    ia64_i2000_destroy(s);
    if (sdl_up)
        SDL_Quit();
    return 0;
}
