/*
 * The VS. System's board (vssmb): what it has in place of the NES's
 * cartridge connector and controller ports.  Its program and character ROMs
 * are chips in sockets (assembled here into a fixed NROM-like board), its
 * PPU a 2C04 with its own palette, and $4016/$4017 carry the cabinet's coin
 * slots, service button and DIP switches with the two sticks; $4020-$5FFF
 * is the coin counter.  The rest of the console is machine_nes.c's.
 */
#include "nes.h"
#include "nes_vs.h"
#include "romdb.h"
#include "gemu/monitor.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

bool nes_vs_debug_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *env = getenv("GEMU_VS_DEBUG");
        enabled = env && env[0] && strcmp(env, "0") != 0;
    }
    return enabled != 0;
}

static uint8_t nes_pal3bit(uint8_t v) {
    v &= 7u;
    return (uint8_t)((v << 5) | (v << 2) | (v >> 1));
}

/* ── VS. SMB DIP switch table ────────────────────────────────────────────── */

typedef struct { const char *value; const char *desc; uint8_t bits; } VsDipOption;
typedef struct {
    const char       *name, *desc;
    uint8_t           mask;
    const VsDipOption *options;
    size_t             n_options;
} VsDip;

static const VsDipOption vs_coinage_opts[] = {
    {"1c-1c",     "1 Coin / 1 Credit",  0x00},
    {"3c-1c",     "3 Coins / 1 Credit", 0x02},
    {"2c-1c",     "2 Coins / 1 Credit", 0x04},
    {"1c-2c",     "1 Coin / 2 Credits", 0x06},
    {"1c-3c",     "1 Coin / 3 Credits", 0x01},
    {"1c-4c",     "1 Coin / 4 Credits", 0x05},
    {"1c-5c",     "1 Coin / 5 Credits", 0x03},
    {"free-play", "Free Play",          0x07},
};
static const VsDipOption vs_lives_opts[] = {
    {"3", "3 lives", 0x00},
    {"2", "2 lives", 0x08},
};
static const VsDipOption vs_bonus_opts[] = {
    {"200", "200 coins",  0x10},
    {"150", "150 coins",  0x20},
    {"100", "100 coins",  0x00},
    {"250", "250 coins",  0x30},
};
static const VsDipOption vs_speed_opts[] = {
    {"slow", "Slow", 0x00},
    {"fast", "Fast", 0x40},
};
static const VsDipOption vs_continue_opts[] = {
    {"4", "4 lives on continue", 0x00},
    {"3", "3 lives on continue", 0x80},
};

static const VsDip vs_dips[] = {
    {"coinage",  "Coinage",        0x07, vs_coinage_opts,  8},
    {"lives",    "Lives",          0x08, vs_lives_opts,    2},
    {"bonus",    "Bonus coins",    0x30, vs_bonus_opts,    4},
    {"timer",    "Timer speed",    0x40, vs_speed_opts,    2},
    {"continue", "Continue lives", 0x80, vs_continue_opts, 2},
};
/* FCEUX initializes VS. SMB with all DIP switches off. */

static const VsDip *vs_find_dip(const char *name) {
    for (size_t i = 0; i < sizeof(vs_dips)/sizeof(vs_dips[0]); i++)
        if (strcasecmp(name, vs_dips[i].name) == 0) return &vs_dips[i];
    return NULL;
}
static const VsDipOption *vs_current_opt(const NesState *s, const VsDip *dip) {
    uint8_t bits = s->vs_dip & dip->mask;
    for (size_t i = 0; i < dip->n_options; i++)
        if (dip->options[i].bits == bits) return &dip->options[i];
    return NULL;
}
static void vs_list_dips(const NesState *s) {
    gemu_monitor_printf(s->monitor, "VS. SMB DIP switches (raw=0x%02X):\n", s->vs_dip);
    for (size_t i = 0; i < sizeof(vs_dips)/sizeof(vs_dips[0]); i++) {
        const VsDip *dip = &vs_dips[i];
        const VsDipOption *cur = vs_current_opt(s, dip);
        gemu_monitor_printf(s->monitor, "  %-10s  %-16s  current: %s\n",
               dip->name, dip->desc, cur ? cur->value : "?");
        gemu_monitor_printf(s->monitor, "             values:");
        for (size_t j = 0; j < dip->n_options; j++) gemu_monitor_printf(s->monitor, " %s", dip->options[j].value);
        gemu_monitor_printf(s->monitor, "\n");
    }
}
static bool vs_set_dip(NesState *s, const char *name, const char *value) {
    const VsDip *dip = vs_find_dip(name);
    if (!dip) { gemu_monitor_printf(s->monitor, "unknown DIP '%s' (try 'dipswitch list')\n", name); return true; }
    uint8_t bits = 0; bool found = false;
    for (size_t i = 0; i < dip->n_options; i++)
        if (strcasecmp(value, dip->options[i].value) == 0)
            { bits = dip->options[i].bits; found = true; break; }
    if (!found) {
        char *end; unsigned long v = strtoul(value, &end, 0);
        if (end && *end == '\0') { bits = (uint8_t)v & dip->mask; found = true; }
    }
    if (!found) { gemu_monitor_printf(s->monitor, "invalid value '%s' for DIP '%s'\n", value, name); return true; }
    s->vs_dip = (uint8_t)((s->vs_dip & ~dip->mask) | (bits & dip->mask));
    const VsDipOption *cur = vs_current_opt(s, dip);
    gemu_monitor_printf(s->monitor, "DIP %s = %s\n", dip->name, cur ? cur->value : value);
    return true;
}
static bool vs_dip_cmd(NesState *s, const char *args) {
    while (*args == ' ' || *args == '\t') args++;
    char buf[256]; snprintf(buf, sizeof(buf), "%s", args);
    char *name = strtok(buf, " \t"), *val = strtok(NULL, " \t");
    if (!name || strcasecmp(name, "list") == 0) { vs_list_dips(s); return true; }
    if (!val) { gemu_monitor_printf(s->monitor, "usage: dipswitch list | dipswitch <name> <value>\n"); return true; }
    return vs_set_dip(s, name, val);
}

static bool vs_coin_cmd(NesState *s, const char *args) {
    while (*args == ' ' || *args == '\t') args++;
    int slot = (*args == '2') ? 1 : 0;
    s->vs_coin_latch[slot] = 15;
    gemu_monitor_printf(s->monitor, "VS coin %d\n", slot + 1);
    return true;
}

static bool vs_service_cmd(NesState *s) {
    s->vs_service = true;
    gemu_monitor_printf(s->monitor, "VS service\n");
    return true;
}

static GemuMonCmd vs_cmd_dipswitch(GemuMonitor *mon, const char *args, void *ud) {
    (void)mon;
    vs_dip_cmd(ud, args);
    return GEMU_MON_NONE;
}

static GemuMonCmd vs_cmd_coin(GemuMonitor *mon, const char *args, void *ud) {
    (void)mon;
    vs_coin_cmd(ud, args);
    return GEMU_MON_NONE;
}

static GemuMonCmd vs_cmd_service(GemuMonitor *mon, const char *args, void *ud) {
    (void)mon; (void)args;
    vs_service_cmd(ud);
    return GEMU_MON_NONE;
}

void nes_vs_monitor_setup(NesState *s) {
    gemu_monitor_bind(s->monitor, "dipswitch", vs_cmd_dipswitch, s);
    gemu_monitor_bind(s->monitor, "coin",      vs_cmd_coin,      s);
    gemu_monitor_bind(s->monitor, "service",   vs_cmd_service,   s);
}

/* ── The cabinet's inputs on $4016/$4017 ───────────────────────────────── */

/* DIP switches and coin signals layered onto $4016/$4017.
 * Hardware wiring: left stick → $4017, right stick → $4016.
 * VS. SMB P1 uses left stick ($4017) and P2 uses right stick ($4016),
 * so ctrl_state[0] (P1 keys) feeds $4017 and ctrl_state[1] (P2 keys) feeds $4016.
 * $4016 D0 = P2 shift reg | D2 = coin1 | D3 = coin2 | D4-D5 = DIP[0:1] | D6 = service
 * $4017 D0 = P1 shift reg | D2-D7 = DIP[2:7] */
uint8_t nes_vs_input_read(NesState *s, uint16_t addr) {
    if (addr == 0x4016) {
        uint8_t bit;
        if (s->ctrl_strobe)
            s->ctrl_shift[1] = s->ctrl_state[1];
        bit = s->ctrl_shift[1] & 1;
        s->ctrl_shift[1] >>= 1;
        uint8_t v = bit
             | (s->vs_coin_latch[0] > 0 ? 0x04u : 0u)         /* D2: coin 1 */
             | (s->vs_coin_latch[1] > 0 ? 0x08u : 0u)         /* D3: coin 2 */
             | (uint8_t)((s->vs_dip & 0x03u) << 4)             /* D4-D5: DIP bits 0-1 */
             | (s->vs_service           ? 0x40u : 0u);         /* D6: service */
        if (s->vs_service || s->vs_coin_latch[0] > 0 || s->vs_coin_latch[1] > 0)
            VS_DEBUG(s, "read 4016 -> %02X pc=%04X strobe=%d dip=%02X coin=%d/%d\n",
                     v, s->cpu.PC, s->ctrl_strobe ? 1 : 0, s->vs_dip,
                     s->vs_coin_latch[0], s->vs_coin_latch[1]);
        return v;
    }
    {   /* $4017 */
        uint8_t bit;
        if (s->ctrl_strobe)
            s->ctrl_shift[0] = s->ctrl_state[0];
        bit = s->ctrl_shift[0] & 1;
        s->ctrl_shift[0] >>= 1;
        uint8_t v = bit
             | (uint8_t)(s->vs_dip & ~0x03u);                 /* D2-D7: DIP bits 2-7 */
        return v;
    }
}

/* OUT0 (the strobe) latches both sticks while high. */
void nes_vs_strobe(NesState *s, bool strobe) {
    if (strobe) {
        s->ctrl_shift[0] = s->ctrl_state[0];
        s->ctrl_shift[1] = s->ctrl_state[1];
    }
}

/* $4020-$5FFF: the coin counter */
static uint8_t bus_vs_r(void *ud, uint64_t off) {
    NesState *s = ud;
    VS_DEBUG(s, "read %04X -> %02X pc=%04X coin_counter\n",
             (unsigned)(0x4020u + off), s->vs_coin_counter, s->cpu.PC);
    return s->vs_coin_counter;
}
static void bus_vs_w(void *ud, uint64_t off, uint8_t val) {
    NesState *s = ud;
    s->vs_coin_counter = val;
    VS_DEBUG(s, "write %04X <- %02X pc=%04X coin_counter\n",
             (unsigned)(0x4020u + off), val, s->cpu.PC);
}
const GemuHandlers nes_vs_bus = { .r8 = bus_vs_r, .w8 = bus_vs_w };

/* ── Arcade ROM chip assembler ───────────────────────────────────────────── */
/* Builds a NROM-256 cartridge in memory from individual chip files:
 *   region "prg"  = PRG chips at MAME region offsets 0x0000-0x7FFF
 *   region "gfx1" = CHR chips at MAME region offsets 0x0000-0x3FFF
 *   region "ppu1:palette" = 2C04 palette LUT.
 * Legacy manual loads without a region still accept PRG CPU addresses
 * 0x8000-0xFFFF, CHR at 0x10000-0x1FFFF, and metadata >= 0x20000. */
bool nes_vs_assemble(NesState *s, const MosConfig *cfg) {
    uint8_t *prg = calloc(1, 32768);
    uint8_t *chr = calloc(1, 16384); /* 2 × 8 KB VROM banks */
    if (!prg || !chr) { free(prg); free(chr); return false; }

    bool has_prg = false, has_chr = false;

    /* Load PRG chips directly at their declared CPU offset.  VS. sockets are
     * 8 KB; keeping that boundary exact catches missing/swapped chips early. */
    for (int i = 0; i < cfg->n_roms; i++) {
        uint32_t a = cfg->roms[i].addr;
        bool is_prg = cfg->roms[i].region
                   ? strcmp(cfg->roms[i].region, "prg") == 0
                   : (a >= 0x8000 && a < 0x10000);
        if (!is_prg) continue;
        size_t off = cfg->roms[i].region ? a : a - 0x8000u;
        if (off > 32768u - 0x2000u) {
            fprintf(stderr, "arcade: PRG chip '%s' offset 0x%zX is out of range\n",
                    cfg->roms[i].path, off);
            free(prg); free(chr); return false;
        }
        FILE *f = fopen(cfg->roms[i].path, "rb");
        if (!f) continue;
        size_t n = fread(prg + off, 1, 0x2000u, f);
        fclose(f);
        if (n != 0x2000u) {
            fprintf(stderr, "arcade: PRG chip '%s' is %zu bytes, expected 8192\n",
                    cfg->roms[i].path, n);
            free(prg); free(chr); return false;
        }
        has_prg = true;
        VS_DEBUG(s, "loaded PRG %s -> prg:%04zX\n", cfg->roms[i].path, off);
    }

    /* Collect CHR chips, sort by addr, concatenate into the two 8KB VROM banks. */
    struct ChrChip { uint32_t addr; const char *path; } cc[16];
    int ncc = 0;
    for (int i = 0; i < cfg->n_roms && ncc < 16; i++) {
        uint32_t a = cfg->roms[i].addr;
        bool is_chr = cfg->roms[i].region
                   ? strcmp(cfg->roms[i].region, "gfx1") == 0
                   : (a >= 0x10000 && a < 0x20000);
        if (is_chr) {
            cc[ncc].addr = cfg->roms[i].region ? a : a - 0x10000u;
            cc[ncc].path = cfg->roms[i].path;
            ncc++;
        }
    }
    /* insertion sort by addr (tiny n) */
    for (int i = 1; i < ncc; i++) {
        struct ChrChip t = cc[i]; int j = i - 1;
        for (; j >= 0 && cc[j].addr > t.addr; j--) cc[j+1] = cc[j];
        cc[j+1] = t;
    }
    size_t chr_fill = 0;
    for (int i = 0; i < ncc && chr_fill < 16384; i++) {
        FILE *f = fopen(cc[i].path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f);
        size_t to = (size_t)sz < 16384 - chr_fill ? (size_t)sz : 16384 - chr_fill;
        chr_fill += fread(chr + chr_fill, 1, to, f);
        fclose(f);
        if (to != 0x2000u) {
            fprintf(stderr, "arcade: CHR chip '%s' is %zu bytes, expected 8192\n",
                    cc[i].path, to);
            free(prg); free(chr); return false;
        }
        has_chr = true;
        VS_DEBUG(s, "loaded CHR %s -> gfx1:%04zX\n", cc[i].path, chr_fill - to);
    }

    if (!has_prg) {
        fprintf(stderr, "arcade: no PRG ROM chips found in ROM set\n");
        romdb_print_needed("vssmb");
        free(prg); free(chr); return false;
    }

    if (!has_chr) { free(chr); chr = NULL; }
    if (!nes_cart_init_vs(&s->cart, prg, chr)) { free(prg); free(chr); return false; }

    /* Load 2C04 palette file if present.  MAME .pal files are 64 palette
     * indexes stored as RGB-looking triples; each first byte selects one of
     * the normal NES RGB entries. */
    for (int i = 0; i < cfg->n_roms; i++) {
        bool is_palette = cfg->roms[i].region
                       ? strcmp(cfg->roms[i].region, "ppu1:palette") == 0
                       : cfg->roms[i].addr >= 0x20000;
        if (!is_palette) continue;
        FILE *pf = fopen(cfg->roms[i].path, "rb");
        if (!pf) continue;
        uint8_t rgb[192];
        size_t n = fread(rgb, 1, sizeof(rgb), pf);
        fclose(pf);
        if (n == 192) {
            for (int j = 0; j < 64; j++)
                s->vs_palette_rgb[j] = 0xFF000000u
                    | ((uint32_t)nes_pal3bit(rgb[j * 3 + 0]) << 16)
                    | ((uint32_t)nes_pal3bit(rgb[j * 3 + 1]) <<  8)
                    |  (uint32_t)nes_pal3bit(rgb[j * 3 + 2]);
            /* ppu not initialised yet; pointer set after rp2c02_init in nes_create */
            VS_DEBUG(s, "loaded 2C04 palette %s\n", cfg->roms[i].path);
        }
        break;
    }

    snprintf(s->cart_path_buf, sizeof(s->cart_path_buf), "vssmb");
    return true;
}
