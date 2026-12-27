#pragma once
/*
 * What the Machine Managers (GTK: machine_manager_gtk.c, macOS:
 * machine_manager_mac.m) know about the machines GEMU has: the tables
 * configure generates, what each family's setup takes, the drives a machine
 * type can have - and the questions asked of them.  Plain C, no toolkit; icon
 * names are freedesktop.org's, which the macOS one maps to its own.
 *
 * Definitions, not declarations: for the one file each manager is.
 */
#include "gemu/dev/device.h"
#include "gemu/dev/option.h"
#include "gemu/args.h"
#include "gemu/cores.h"
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Built-in tables ─────────────────────────────────────────────────────── */

typedef struct {
    const char *name, *family, *desc, *status, *alias, *long_desc, *devices;
    const char *cpu, *ram, *ram_min, *ram_max, *soundhw, *chipset, *media;
} MachineType;

static const MachineType types[] = {
#include "generated/manager_machines.inc"
};
#define N_TYPES ((int)(sizeof types / sizeof *types))

static const GemuDevDesc3 devices[] = {
#include "generated/devices.inc"
    { NULL, NULL, NULL }
};
#define N_DEVICES ((int)(sizeof devices / sizeof *devices) - 1)

typedef struct { const char *name, *category; } DeviceCategory;
static const DeviceCategory device_categories[] = {
#include "generated/manager_devices.inc"
    { NULL, NULL }
};

static const GemuDevDesc3 soundhws[] = {
#include "generated/soundhw.inc"
    { NULL, NULL, NULL }
};
#define N_SOUNDHW ((int)(sizeof soundhws / sizeof *soundhws) - 1)

/* ── Cores ───────────────────────────────────────────────────────────────── */

/* A family's core (gemu-core-FAMILY: gemu/cores.h), looked for once: the
 * manager offers and starts only the machines of the cores installed. */
static const char *family_core(const char *family) {
    static struct { const char *family; char *path; } seen[32];
    static int n_seen;
    for (int i = 0; i < n_seen; i++)
        if (strcmp(seen[i].family, family) == 0) return seen[i].path;
    char *path = gemu_core_path(family);
    if (n_seen < (int)(sizeof seen / sizeof *seen)) {
        seen[n_seen].family = family;
        seen[n_seen++].path = path;
    }
    return path;
}

static bool type_installed(const MachineType *t) {
    return family_core(t->family) != NULL;
}

/* A machine's -M NAME=VALUE settings (stage H1): the options of the parts
 * its XML marks settings="yes", as their types (in the device registry)
 * describe them.  A VM keeps the ones changed from their defaults.  The
 * types are in the cores, not here: the core is asked (gemu-core-FAMILY
 * --machine-settings NAME, src/main.c), once per machine. */
#define MAX_SETTINGS 32

typedef struct {
    char *machine;
    int n;
    GemuOptionDef opts[MAX_SETTINGS];
} CoreSettings;

/* one tab-separated field of line at *p (moved past it), malloc'd */
static char *settings_field(char **p) {
    char *s = *p, *e = strchr(s, '\t');
    size_t len = e ? (size_t)(e - s) : strlen(s);
    char *f = malloc(len + 1);
    if (f) { memcpy(f, s, len); f[len] = '\0'; }
    *p = e ? e + 1 : s + len;
    return f;
}

static void core_settings_line(CoreSettings *cs, char *line) {
    line[strcspn(line, "\r\n")] = '\0';
    if (!*line || cs->n >= MAX_SETTINGS) return;
    char *p = line;
    char *name = settings_field(&p), *kind = settings_field(&p), *def = settings_field(&p);
    char *min = settings_field(&p), *max = settings_field(&p), *choices = settings_field(&p);
    char *desc = settings_field(&p);
    if (name && kind && def && min && max && choices && desc && *name) {
        GemuOptionDef *o = &cs->opts[cs->n++];
        o->name = name;
        o->desc = desc;
        o->kind = (GemuOptKind)atoi(kind);
        o->def = def[0] == '=' ? strdup(def + 1) : NULL;
        o->min = strtoll(min, NULL, 10);
        o->max = strtoll(max, NULL, 10);
        o->choices = NULL;
        if (*choices) {
            int nc = 1;
            for (char *c = choices; *c; c++) nc += *c == '\x1f';
            const char **list = calloc((size_t)nc + 1, sizeof *list);
            char *c = choices;
            for (int k = 0; list && k < nc; k++) {
                char *e = strchr(c, '\x1f');
                if (e) *e = '\0';
                list[k] = strdup(c);
                c = e ? e + 1 : c + strlen(c);
            }
            o->choices = (const char *const *)list;
        }
        name = desc = NULL;          /* kept */
    }
    free(name); free(kind); free(def); free(min); free(max); free(choices); free(desc);
}

static void core_settings_read(CoreSettings *cs, const char *core, const char *machine) {
    if (!core || strpbrk(machine, "\"'`$\\ ")) return;
    size_t len = strlen(core) + strlen(machine) + 64;
    char *cmd = malloc(len);
    if (!cmd) return;
#ifdef _WIN32
    snprintf(cmd, len, "\"\"%s\" --machine-settings %s\"", core, machine);
    FILE *f = _popen(cmd, "r");
#else
    if (strchr(core, '\'')) { free(cmd); return; }
    snprintf(cmd, len, "'%s' --machine-settings %s 2>/dev/null", core, machine);
    FILE *f = popen(cmd, "r");
#endif
    free(cmd);
    if (!f) return;
    char line[2048];
    bool ok = fgets(line, sizeof line, f) && strncmp(line, "gemu-settings 1", 15) == 0;
    while (ok && fgets(line, sizeof line, f))
        core_settings_line(cs, line);
#ifdef _WIN32
    _pclose(f);
#else
    pclose(f);
#endif
}

static int machine_settings(const char *machine, const GemuOptionDef **out) {
    /* only machines with settings parts ask their core */
    size_t np;
    const GemuMachinePart *p = gemu_machine_parts(machine, &np);
    bool any = false;
    for (size_t i = 0; i < np && !any; i++) any = (p[i].flags & GEMU_PART_SETTINGS) != 0;
    if (!any) return 0;

    static CoreSettings *cache;
    static int n_cache, cap_cache;
    CoreSettings *cs = NULL;
    for (int i = 0; i < n_cache && !cs; i++)
        if (strcmp(cache[i].machine, machine) == 0) cs = &cache[i];
    if (!cs) {
        if (n_cache == cap_cache) {
            int cap = cap_cache ? cap_cache * 2 : 8;
            CoreSettings *c = realloc(cache, (size_t)cap * sizeof *c);
            if (!c) return 0;
            cache = c;
            cap_cache = cap;
        }
        cs = &cache[n_cache++];
        memset(cs, 0, sizeof *cs);
        cs->machine = strdup(machine);
        const char *family = NULL;
        for (int i = 0; i < N_TYPES && !family; i++)
            if (strcmp(types[i].name, machine) == 0) family = types[i].family;
        if (family && cs->machine) core_settings_read(cs, family_core(family), machine);
    }
    for (int i = 0; i < cs->n; i++) out[i] = &cs->opts[i];
    return cs->n;
}

/* An option's default as the text a VM would store. */
static const char *setting_default(const GemuOptionDef *o) {
    if (o->def) return o->def;
    switch (o->kind) {
    case GEMU_OPT_BOOL:   return "off";
    case GEMU_OPT_CHOICE: return o->choices && o->choices[0] ? o->choices[0] : "";
    case GEMU_OPT_INT:
    case GEMU_OPT_SIZE:   return "0";
    default:              return "";
    }
}

/* Same rows as hardware/romdb.c's table: the ROMs each machine knows by SHA-256. */
typedef struct {
    const char *sha256;
    uint32_t addr;
    const char *region, *machine, *label;
    uint32_t crc32, size;
    const char *bios;                            /* alternative set, or NULL */
    bool is_default;
} KnownRom;
static const KnownRom roms[] = {
#include "generated/romdb.inc"
};
#define N_ROMS ((int)(sizeof roms / sizeof *roms))
#define ROM_MAX_SIZE (64u << 20)                 /* romdb.c skips bigger files too */
#define MAX_MACHINE_ROMS 64

/* What each family's setup (src/<family>_setup.c) takes: the -cpu names,
 * whether it has -soundhw and -accel jit, and the unit of a bare -m number. */
typedef struct {
    const char *family, *label;
    bool soundhw, jit;
    uint64_t ram_unit;
} FamilyInfo;

static const FamilyInfo families[] = {
    { "mos",   "MOS 65xx",      true,  false, 1u << 10 },
    { "ia64",  "Intel Itanium", true,  true,  1u << 20 },
    { "x86",   "Intel x86",     false, false, 1u << 10 },
    { "z80",   "Zilog Z80",     false, false, 1u << 10 },
    { "rca",   "RCA COSMAC",    true,  false, 1u << 10 },
    { "chip8", "CHIP-8",        false, false, 1u << 10 },
    { "mitsu", "Mitsubishi",    false, false, 1u << 10 },
    { "other", "Other",         false, false, 1u << 10 },
    { "engine", "Game engines", false, false, 1u << 10 },
};
#define N_FAMILIES ((int)(sizeof families / sizeof *families))

/* The -cpu lists of the setups. */
static const struct { const char *family, *id, *desc; } cpus[] = {
    { "mos",   "6501",    "MOS Technology 6501" },
    { "mos",   "6502",    "MOS Technology 6502" },
    { "mos",   "6507",    "MOS Technology 6507" },
    { "mos",   "2a03",    "Ricoh 2A03 (NTSC NES)" },
    { "mos",   "2a07",    "Ricoh 2A07 (PAL NES)" },
    { "mos",   "ua6527p", "UMC UA6527P (Dendy)" },
    { "ia64",  "merced",  "Intel Itanium (Merced)" },
    { "x86",   "8086",    "Intel 8086" },
    { "x86",   "8088",    "Intel 8088" },
    { "z80",   "z80",     "Zilog Z80" },
    { "rca",   "cdp1802", "RCA CDP1802 COSMAC" },
    { "chip8", "chip8",   "CHIP-8 interpreter" },
    { "other", "ssem",    "Manchester SSEM (Baby)" },
};
#define N_CPUS ((int)(sizeof cpus / sizeof *cpus))
#define MAX_CPU_COUNT 4                          /* the i2000 is a 4-way board */

/* The drives a machine type's media="slot[:device],..." can name. */
typedef struct {
    const char *key, *opt;                       /* opt "" = the positional argument */
    const char *label, *controller, *where, *icon, *what, *patterns;
    bool disk;                                   /* a hard disk: can create one */
} SlotInfo;

static const SlotInfo slot_info[] = {
    { "cartridge", "-cartridge", "Cartridge", "Cartridge Slot", "", "media-flash,drive-removable-media",
      "Cartridge images", "*.nes;*.unf;*.bin;*.a26;*.rom;*.car;*.st2;*.zip", false },
    { "tape", "-tape", "Cassette", "Cassette Recorder", "", "media-tape,media-flash",
      "Tape images", "*.wav;*.kim;*.pap;*.bin;*.hex;*.cas", false },
    { "fda", "-fda", "Floppy Drive A:", "Floppy Controller", "Drive 0", "media-floppy,drive-removable-media",
      "Disk images", "*.img;*.ima;*.dsk;*.fds;*.atr;*.xfd;*.vfd;*.vhd", false },
    { "fdb", "-fdb", "Floppy Drive B:", "Floppy Controller", "Drive 1", "media-floppy,drive-removable-media",
      "Disk images", "*.img;*.ima;*.dsk;*.vfd;*.vhd", false },
    { "hda", "-hda", "Hard Disk 1", "IDE Controller", "Primary Master", "drive-harddisk",
      "Hard disk images (raw, VHD)", "*.img;*.raw;*.hdd;*.dsk;*.vhd", true },
    { "hdb", "-hdb", "Hard Disk 2", "IDE Controller", "Primary Slave", "drive-harddisk",
      "Hard disk images (raw, VHD)", "*.img;*.raw;*.hdd;*.dsk;*.vhd", true },
    { "cdrom", "-cdrom", "CD/DVD Drive", "IDE Controller", "Secondary Master", "media-optical,drive-optical",
      "CD/DVD images", "*.iso;*.img", false },
    { "rom", "-rom", "ROM Image", "ROM Socket", "", "media-flash,drive-removable-media",
      "ROM images", "*.bin;*.rom;*.hex;*.qst", false },
    { "cpm", "-cpm", "CP/M Program", "CP/M", "", "application-x-executable",
      "CP/M programs", "*.com", false },
    { "program", "", "Program", "Program Memory", "", "application-x-executable",
      "Programs (CHIP-8, Baby snapshots)", "*.ch8;*.c8;*.snp;*.rom;*.bin", false },
};
#define N_SLOT_INFO ((int)(sizeof slot_info / sizeof *slot_info))
#define MAX_SLOTS 8

typedef struct { const SlotInfo *info; char need[48]; } Slot;   /* need: -device it takes */

/* Disks a controller only takes in set sizes: Create offers these. */
static const struct { const char *device, *label; uint64_t bytes; } disk_presets[] = {
    /* the 5000059 ROM's drive table (17 sectors of 512 bytes a track) */
    { "ibm-fixed-disk", "Type 0: 5 MB (153 cylinders, 4 heads)",  5326848 },
    { "ibm-fixed-disk", "Type 3: 10 MB (306 cylinders, 4 heads)", 10653696 },
    { "ibm-fixed-disk", "Type 2: 15 MB (306 cylinders, 6 heads)", 15980544 },
    { "ibm-fixed-disk", "Type 1: 26 MB (375 cylinders, 8 heads)", 26112000 },
};
#define N_DISK_PRESETS ((int)(sizeof disk_presets / sizeof *disk_presets))

static const FamilyInfo *family_info(const char *family) {
    for (int i = 0; i < N_FAMILIES; i++)
        if (strcmp(families[i].family, family) == 0) return &families[i];
    return NULL;
}

static int find_type(const char *name) {
    for (int i = 0; i < N_TYPES; i++)
        if (strcmp(types[i].name, name) == 0) return i;
    return -1;
}

static int type_roms(const MachineType *t, int *idx, int max) {
    int n = 0;
    for (int i = 0; i < N_ROMS && n < max; i++)
        if (strcmp(roms[i].machine, t->name) == 0) idx[n++] = i;
    return n;
}

static bool has_known_roms(const MachineType *t) {
    int idx[1];
    return type_roms(t, idx, 1) > 0;
}

static int type_slots(const MachineType *t, Slot *out) {
    int n = 0;
    for (const char *p = t->media; *p && n < MAX_SLOTS; ) {
        size_t len = strcspn(p, ",");
        char item[96];
        snprintf(item, sizeof item, "%.*s", (int)len, p);
        p += len + (p[len] == ',');
        char *key = item + strspn(item, " ");
        for (size_t l = strlen(key); l && key[l - 1] == ' '; ) key[--l] = '\0';
        char *colon = strchr(key, ':');
        if (colon) *colon++ = '\0';
        for (int k = 0; k < N_SLOT_INFO; k++)
            if (strcmp(slot_info[k].key, key) == 0) {
                out[n].info = &slot_info[k];
                snprintf(out[n].need, sizeof out[n].need, "%s", colon ? colon : "");
                n++;
                break;
            }
    }
    return n;
}

/* "a, b, c" or "a,b,c" contains name as a whole item */
static bool list_has(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; *p; ) {
        while (*p == ' ' || *p == ',') p++;
        const char *e = p;
        while (*e && *e != ',') e++;
        const char *t = e;
        while (t > p && t[-1] == ' ') t--;
        if ((size_t)(t - p) == n && strncmp(p, name, n) == 0) return true;
        p = e;
    }
    return false;
}

static bool fits(const char *machines, const MachineType *t) {
    return list_has(machines, t->name) || (t->alias[0] && list_has(machines, t->alias));
}

static const GemuDevDesc3 *find_device(const char *name) {
    for (int i = 0; i < N_DEVICES; i++)
        if (strcmp(devices[i].name, name) == 0) return &devices[i];
    return NULL;
}

static const char *device_category(const char *name) {
    for (int i = 0; device_categories[i].name; i++)
        if (strcmp(device_categories[i].name, name) == 0) return device_categories[i].category;
    return "other";
}

/* hay contains needle (lower case), whatever hay's case */
static bool ci_has(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && tolower((unsigned char)hay[i]) == needle[i]) i++;
        if (i == n) return true;
    }
    return n == 0;
}

/* Icon names (first one the theme has wins) for a device: by its category,
 * and for input devices by what it is. */
static const char *device_icon(const char *name) {
    const char *cat = device_category(name);
    const GemuDevDesc3 *d = find_device(name);
    const char *desc = d ? d->desc : "";
    if (strcmp(cat, "input") == 0) {
        if (ci_has(name, "mouse") || ci_has(desc, "mouse"))        return "input-mouse";
        if (ci_has(name, "mic") || ci_has(desc, "microphone"))     return "audio-input-microphone,input-gaming";
        if (ci_has(name, "key") || ci_has(desc, "keyboard") || ci_has(desc, "keypad"))
            return "input-keyboard";
        return "input-gaming";
    }
    if (strcmp(cat, "display") == 0) return "video-display";
    if (strcmp(cat, "network") == 0) return "network-wired,network-card";
    if (strcmp(cat, "data") == 0) {
        if (ci_has(desc, "fixed disk") || ci_has(desc, "hard"))    return "drive-harddisk";
        if (ci_has(desc, "cassette") || ci_has(desc, "tape"))      return "media-tape,drive-removable-media";
        if (ci_has(desc, "disk") || ci_has(desc, "810"))           return "media-floppy,drive-removable-media";
        return "drive-removable-media";
    }
    if (ci_has(desc, "terminal")) return "utilities-terminal";
    if (ci_has(desc, "memory") || ci_has(desc, "ram"))             return "media-flash,application-x-addon";
    return "application-x-addon,applications-other";
}

static const char *category_title(const char *cat) {
    if (strcmp(cat, "input") == 0)   return "Input devices";
    if (strcmp(cat, "display") == 0) return "Displays";
    if (strcmp(cat, "data") == 0)    return "Storage and data";
    if (strcmp(cat, "network") == 0) return "Network";
    return "Other devices";
}

/* The network adapter models (network devices) that fit a type. */
static int type_nics(const MachineType *t, const GemuDevDesc3 **out, int max) {
    int n = 0;
    for (int i = 0; i < N_DEVICES && n < max; i++)
        if (strcmp(device_category(devices[i].name), "network") == 0 && fits(devices[i].machines, t))
            out[n++] = &devices[i];
    return n;
}

/* The sound hardware a type can be given (not "none"). */
static int type_sound(const MachineType *t, const GemuDevDesc3 **out, int max) {
    int n = 0;
    const FamilyInfo *fi = family_info(t->family);
    if (!fi || !fi->soundhw) return 0;
    for (int i = 0; i < N_SOUNDHW && n < max; i++)
        if (strcmp(soundhws[i].name, "none") != 0 && fits(soundhws[i].machines, t))
            out[n++] = &soundhws[i];
    return n;
}

static bool type_has_audio(const MachineType *t) {
    const FamilyInfo *fi = family_info(t->family);
    const GemuDevDesc3 *s[1];
    return fi && fi->soundhw &&
           ((t->soundhw[0] && strcmp(t->soundhw, "none") != 0) || type_sound(t, s, 1) > 0);
}

static const char *cpu_desc(const char *id) {
    for (int i = 0; i < N_CPUS; i++)
        if (strcmp(cpus[i].id, id) == 0) return cpus[i].desc;
    return id;
}

/* ── Sizes ───────────────────────────────────────────────────────────────── */

/* "64K", "512M", "2G"; a bare number is in unit bytes.  0 if unreadable. */
static uint64_t size_parse(const char *s, uint64_t unit) {
    if (!s || !s[0]) return 0;
    char *end;
    uint64_t v = strtoull(s, &end, 10);
    if (end == s) return 0;
    switch (toupper((unsigned char)*end)) {
    case '\0': return v * unit;
    case 'K':  return v << 10;
    case 'M':  return v << 20;
    case 'G':  return v << 30;
    }
    return 0;
}

static uint64_t type_ram_unit(const MachineType *t) {
    const FamilyInfo *fi = family_info(t->family);
    return fi ? fi->ram_unit : 1024;
}

static bool type_ram_settable(const MachineType *t) {
    return t->ram_max[0] && size_parse(t->ram_max, type_ram_unit(t)) > 0;
}

/* Whether the family's setup takes -device none (no default devices), so
 * a default device can be taken off. */
static bool family_device_none(const char *family) {
    return strcmp(family, "mos") == 0 || strcmp(family, "rca") == 0 ||
           strcmp(family, "ia64") == 0;
}

static bool is_default_device(const MachineType *t, const char *dev) {
    return list_has(t->devices, dev);
}

static bool valid_mac(const char *s) {
    unsigned v[6];
    char tail;
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x%c", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &tail) != 6)
        return false;
    return strlen(s) == 17 && !(v[0] & 1);                 /* unicast */
}

/* Consoles and arcade boards get a gamepad, everything else a computer. */
static const char *type_icon(const MachineType *t) {
    if (list_has(t->devices, "cx40") || list_has(t->devices, "nes-controller") ||
        strstr(t->desc, "Game") || strstr(t->desc, "Famiclone") || strstr(t->desc, "Poker") ||
        strstr(t->desc, "arcade") || strstr(t->media, "cartridge"))
        return "input-gaming";
    return "computer";
}

static int cat_rank(const char *name) {
    static const char *order[] = { "input", "display", "data", "other" };
    const char *c = device_category(name);
    for (int i = 0; i < 4; i++) if (strcmp(order[i], c) == 0) return i;
    return 4;
}

static bool port_ok(const char *s) {
    char *end;
    long v = strtol(s, &end, 10);
    return s[0] && !*end && v > 0 && v < 65536;
}

/* ── Text the managers show ──────────────────────────────────────────────────
 * Into buf; each manager turns it into its toolkit's string. */

/* The length of desc without the " [status]" devices.inc descriptions end in. */
static size_t desc_len(const char *desc) {
    size_t n = strlen(desc);
    const char *b = strrchr(desc, '[');
    if (b && n && desc[n - 1] == ']' && b > desc && b[-1] == ' ') n = (size_t)(b - 1 - desc);
    return n;
}

/* For -m: the biggest unit that is exact. */
static void size_arg_text(uint64_t b, char *buf, size_t len) {
    unsigned long long v = b;
    if (v >= 1ull << 30 && !(v & ((1ull << 30) - 1)))      snprintf(buf, len, "%lluG", v >> 30);
    else if (v >= 1ull << 20 && !(v & ((1ull << 20) - 1))) snprintf(buf, len, "%lluM", v >> 20);
    else                                                   snprintf(buf, len, "%lluK", v >> 10);
}

static void size_human_text(uint64_t b, char *buf, size_t len) {
    unsigned long long v = b;
    if (v >= 1ull << 30 && !(v & ((1ull << 30) - 1)))      snprintf(buf, len, "%llu GB", v >> 30);
    else if (v >= 1ull << 20 && !(v & ((1ull << 20) - 1))) snprintf(buf, len, "%llu MB", v >> 20);
    else if (v >= 1ull << 30) snprintf(buf, len, "%.1f GB", (double)v / (1ull << 30));
    else if (v >= 1ull << 20) snprintf(buf, len, "%.1f MB", (double)v / (1ull << 20));
    else if (v >= 1ull << 10) snprintf(buf, len, "%llu KB", v >> 10);
    else                      snprintf(buf, len, "%llu bytes", v);
}

/* A type's description without its "(1977) (NTSC)" tail, for a default
 * name - the details show the whole description anyway. */
static void short_name_text(const char *desc, char *buf, size_t len) {
    snprintf(buf, len, "%s", desc);
    for (;;) {
        size_t n = strlen(buf);
        while (n && isspace((unsigned char)buf[n - 1])) buf[--n] = '\0';
        char *open = n && buf[n - 1] == ')' ? strrchr(buf, '(') : NULL;
        if (!open || open == buf) break;
        *open = '\0';
    }
    if (!buf[0]) snprintf(buf, len, "%s", desc);
}

/* "nes  ·  MOS 6502  ·  working  ·  variant of famicom" */
static void type_subtitle_text(const MachineType *t, char *buf, size_t len) {
    const FamilyInfo *fi = family_info(t->family);
    snprintf(buf, len, "%s  ·  %s%s%s%s%s", t->name, fi ? fi->label : t->family,
             t->status[0] ? "  ·  " : "", t->status,
             t->alias[0] ? "  ·  variant of " : "", t->alias);
}

/* A -soundhw value as shown: its description (names can carry options:
 * "2a03,output=midi"), else its chips', "A + B" for several
 * ("ay8910,msm6295"); a name not in the table as it is. */
static void sound_label_text(const char *ids, char *buf, size_t len) {
    for (int i = 0; i < N_SOUNDHW; i++)
        if (strcmp(soundhws[i].name, ids) == 0) {
            snprintf(buf, len, "%.*s", (int)desc_len(soundhws[i].desc), soundhws[i].desc);
            return;
        }
    size_t at = 0;
    buf[0] = '\0';
    for (const char *p = ids; *p && at < len; ) {
        size_t n = strcspn(p, ",");
        const char *label = p;
        int label_len = (int)n;
        for (int i = 0; i < N_SOUNDHW; i++)
            if (strlen(soundhws[i].name) == n && !strncmp(soundhws[i].name, p, n)) {
                label = soundhws[i].desc;
                label_len = (int)desc_len(label);
                break;
            }
        int w = snprintf(buf + at, len - at, "%s%.*s", at ? " + " : "", label_len, label);
        if (w < 0) break;
        at += (size_t)w;
        p += n + (p[n] == ',');
    }
}
