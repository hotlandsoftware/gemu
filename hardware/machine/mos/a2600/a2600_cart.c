/*
 * Atari 2600 cartridges - see a2600_cart.h for the schemes.  Detection and
 * the DPC / Supercharger details follow Stella's CartDetector, CartDPC and
 * CartAR, which in turn follow the hardware documentation of each board.
 */
#include "gemu/util.h"
#include "a2600_cart.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const struct { const char *name; A26CartType type; bool sc; } type_names[] = {
    { "2K", A26_CART_2K, false }, { "4K", A26_CART_4K, false },
    { "F8", A26_CART_F8, false }, { "F6", A26_CART_F6, false }, { "F4", A26_CART_F4, false },
    { "F8SC", A26_CART_F8, true }, { "F6SC", A26_CART_F6, true }, { "F4SC", A26_CART_F4, true },
    { "F8S", A26_CART_F8, true }, { "F6S", A26_CART_F6, true }, { "F4S", A26_CART_F4, true },
    { "EF", A26_CART_EF, false }, { "EFSC", A26_CART_EF, true },
    { "DF", A26_CART_DF, false }, { "DFSC", A26_CART_DF, true },
    { "BF", A26_CART_BF, false }, { "BFSC", A26_CART_BF, true },
    { "FE", A26_CART_FE, false }, { "E0", A26_CART_E0, false }, { "3F", A26_CART_3F, false }, { "3E", A26_CART_3E, false },
    { "E7", A26_CART_E7, false }, { "FA", A26_CART_FA, false }, { "F0", A26_CART_F0, false }, { "MB", A26_CART_F0, false },
    { "UA", A26_CART_UA, false }, { "CV", A26_CART_CV, false }, { "0840", A26_CART_0840, false },
    { "084", A26_CART_0840, false }, { "SB", A26_CART_SB, false }, { "DPC", A26_CART_DPC, false },
    { "AR", A26_CART_AR, false },
};

const char *a26_cart_type_name(A26CartType t) {
    for (size_t i = 0; i < sizeof(type_names) / sizeof(type_names[0]); i++)
        if (type_names[i].type == t && !type_names[i].sc) return type_names[i].name;
    return "?";
}

/* ── Detection ───────────────────────────────────────────────────────────── */

static int count_bytes(const uint8_t *img, uint32_t size, const uint8_t *sig, int len) {
    int n = 0;
    for (uint32_t i = 0; i + (uint32_t)len <= size; i++)
        if (memcmp(img + i, sig, (size_t)len) == 0) n++;
    return n;
}

static bool has_any(const uint8_t *img, uint32_t size, const uint8_t (*sigs)[5],
                    int n_sigs, int len, int min_count) {
    for (int i = 0; i < n_sigs; i++)
        if (count_bytes(img, size, sigs[i], len) >= min_count) return true;
    return false;
}

/* Superchip carts repeat the RAM area: the first 128 bytes of each 4K bank
 * equal the next 128. */
static bool probably_sc(const uint8_t *img, uint32_t size) {
    for (uint32_t off = 0; off + 4096 <= size; off += 4096)
        if (memcmp(img + off, img + off + 128, 128) != 0) return false;
    return true;
}

static bool probably_e0(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = {
        { 0x8D, 0xE0, 0x1F }, { 0x8D, 0xE0, 0x5F }, { 0x8D, 0xE9, 0xFF },
        { 0x0C, 0xE0, 0x1F }, { 0xAD, 0xE0, 0x1F }, { 0xAD, 0xE9, 0xFF },
        { 0xAD, 0xED, 0xFF }, { 0xAD, 0xF3, 0xBF },
    };
    return has_any(img, size, sigs, 8, 3, 1);
}

static bool probably_3f(const uint8_t *img, uint32_t size) {
    static const uint8_t sig[] = { 0x85, 0x3F };   /* STA $3F */
    return count_bytes(img, size, sig, 2) >= 2;
}

static bool probably_3e(const uint8_t *img, uint32_t size) {
    static const uint8_t sig[] = { 0x85, 0x3E, 0xA9, 0x00 };   /* STA $3E; LDA #0 */
    return count_bytes(img, size, sig, 4) >= 1;
}

static bool probably_ua(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = {
        { 0x8D, 0x40, 0x02 }, { 0xAD, 0x40, 0x02 }, { 0xBD, 0x1F, 0x02 },
    };
    return has_any(img, size, sigs, 3, 3, 1);
}

static bool probably_fe(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = {
        { 0x20, 0x00, 0xD0, 0xC6, 0xC5 }, { 0x20, 0xC3, 0xF8, 0xA5, 0x82 },
        { 0xD0, 0xFB, 0x20, 0x73, 0xFE }, { 0x20, 0x00, 0xF0, 0x84, 0xD6 },
    };
    return has_any(img, size, sigs, 4, 5, 1);
}

static bool probably_0840(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = {
        { 0xAD, 0x00, 0x08 }, { 0xAD, 0x40, 0x08 }, { 0x2C, 0x00, 0x08 },
    };
    return has_any(img, size, sigs, 3, 3, 1);
}

static bool probably_e7(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = {
        { 0xAD, 0xE2, 0xFF }, { 0xAD, 0xE5, 0xFF }, { 0xAD, 0xE5, 0x1F },
        { 0xAD, 0xE7, 0x1F }, { 0x0C, 0xE7, 0x1F }, { 0x8D, 0xE7, 0xFF },
        { 0x8D, 0xE7, 0x1F },
    };
    return has_any(img, size, sigs, 7, 3, 1);
}

static bool probably_cv(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = { { 0x9D, 0xFF, 0xF3 }, { 0x99, 0x00, 0xF4 } };
    return has_any(img, size, sigs, 2, 3, 1);
}

static bool probably_ef(const uint8_t *img, uint32_t size) {
    static const uint8_t sigs[][5] = {
        { 0x0C, 0xE0, 0xFF }, { 0xAD, 0xE0, 0xFF }, { 0x0C, 0xE0, 0x1F }, { 0xAD, 0xE0, 0x1F },
    };
    return has_any(img, size, sigs, 4, 3, 1) || count_bytes(img, size, (const uint8_t *)"EFEF", 4) ||
           count_bytes(img, size, (const uint8_t *)"EFSC", 4);
}

static void detect(A2600Cart *c) {
    const uint8_t *img = c->rom;
    uint32_t size = c->rom_size;
    c->sc = false;
    if (size % 8448 == 0)                     c->type = A26_CART_AR;
    else if (size <= 2048)                    c->type = probably_cv(img, size) ? A26_CART_CV : A26_CART_2K;
    else if (size == 4096)                    c->type = probably_cv(img, size) ? A26_CART_CV : A26_CART_4K;
    else if (size == 8192) {
        static const uint8_t f8a[] = { 0x8D, 0xF9, 0x1F }, f8b[] = { 0x8D, 0xF9, 0xFF };
        bool f8 = count_bytes(img, size, f8a, 3) >= 2 || count_bytes(img, size, f8b, 3) >= 2;
        if (probably_sc(img, size))                     { c->type = A26_CART_F8; c->sc = true; }
        else if (memcmp(img, img + 4096, 4096) == 0)    c->type = A26_CART_4K;
        else if (probably_e0(img, size))                c->type = A26_CART_E0;
        else if (probably_3e(img, size))                c->type = A26_CART_3E;
        else if (probably_3f(img, size))                c->type = A26_CART_3F;
        else if (probably_ua(img, size))                c->type = A26_CART_UA;
        else if (probably_fe(img, size) && !f8)         c->type = A26_CART_FE;
        else if (probably_0840(img, size))              c->type = A26_CART_0840;
        else                                            c->type = A26_CART_F8;
    }
    else if (size >= 10240 && size <= 10496)  c->type = A26_CART_DPC;
    else if (size == 12288)                   c->type = A26_CART_FA;
    else if (size == 16384) {
        if (probably_sc(img, size))           { c->type = A26_CART_F6; c->sc = true; }
        else if (probably_e7(img, size))      c->type = A26_CART_E7;
        else if (probably_3e(img, size))      c->type = A26_CART_3E;
        else if (probably_3f(img, size))      c->type = A26_CART_3F;
        else                                  c->type = A26_CART_F6;
    }
    else if (size == 32768) {
        if (probably_sc(img, size))           { c->type = A26_CART_F4; c->sc = true; }
        else if (probably_3e(img, size))      c->type = A26_CART_3E;
        else if (probably_3f(img, size))      c->type = A26_CART_3F;
        else                                  c->type = A26_CART_F4;
    }
    else if (size == 65536) {
        if (probably_3e(img, size))           c->type = A26_CART_3E;
        else if (probably_3f(img, size))      c->type = A26_CART_3F;
        else if (probably_ef(img, size))      { c->type = A26_CART_EF; c->sc = probably_sc(img, size); }
        else                                  c->type = A26_CART_F0;
    }
    else if (size == 131072) {
        if (probably_3e(img, size))           c->type = A26_CART_3E;
        else if (probably_3f(img, size))      c->type = A26_CART_3F;
        else                                  { c->type = A26_CART_DF; c->sc = probably_sc(img, size); }
    }
    else if (size == 262144) {
        if (probably_3e(img, size))           c->type = A26_CART_3E;
        else if (probably_3f(img, size))      c->type = A26_CART_3F;
        else                                  { c->type = A26_CART_BF; c->sc = probably_sc(img, size); }
    }
    else if (probably_3e(img, size))          c->type = A26_CART_3E;
    else if (probably_3f(img, size))          c->type = A26_CART_3F;
    else                                      c->type = A26_CART_4K;
}

/* ".f8", ".e0", ".f6sc"... */
static bool type_from_extension(A2600Cart *c, const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot || strchr(dot, '/')) return false;
    for (size_t i = 0; i < sizeof(type_names) / sizeof(type_names[0]); i++)
        if (strcasecmp(dot + 1, type_names[i].name) == 0) {
            c->type = type_names[i].type;
            c->sc = type_names[i].sc;
            return true;
        }
    return false;
}

/* ── Supercharger BIOS ───────────────────────────────────────────────────── *
 *
 * A stand-in for the Supercharger's 2K BIOS (loads come from the image, not
 * a tape).  $F80A (reset): clear the TIA and RAM, load #0.  $F800 (games'
 * multiload entry, load number in $FA): load that one.  Reading $F850 with
 * the BIOS mapped makes the emulator copy the load into RAM and leave its
 * bank configuration in $80 and start address in $FE/$FF; the code there
 * then builds "CMP $F000,X / LDA $FFF8 / JMP ($00FE)" in zero page, which
 * writes the configuration (the byte is latched by the $F0xx access) and
 * starts the game. */
static void build_ar_bios(uint8_t *rom) {
    static const uint8_t entry[] = {
        0xA5, 0xFA, 0x85, 0x80, 0x4C, 0x50, 0xF8,             /* F800 */
        0xEA, 0xEA, 0xEA,
        0x78, 0xD8, 0xA2, 0x00, 0x8A, 0x95, 0x00, 0xE8,       /* F80A */
        0xD0, 0xFB, 0x4C, 0x50, 0xF8,
    };
    static const uint8_t load[] = {
        0xA6, 0x80,                                           /* F850: LDX $80 */
        0xA9, 0xDD, 0x85, 0xF5, 0xA9, 0x00, 0x85, 0xF6,
        0xA9, 0xF0, 0x85, 0xF7, 0xA9, 0xAD, 0x85, 0xF8,
        0xA9, 0xF8, 0x85, 0xF9, 0xA9, 0xFF, 0x85, 0xFA,
        0xA9, 0x6C, 0x85, 0xFB, 0xA9, 0xFE, 0x85, 0xFC,
        0xA9, 0x00, 0x85, 0xFD,
        0x4C, 0xF5, 0x00,                                     /* JMP $00F5 */
    };
    memset(rom, 0xEA, 2048);
    memcpy(rom, entry, sizeof(entry));
    memcpy(rom + 0x50, load, sizeof(load));
    rom[0x7FC] = 0x0A; rom[0x7FD] = 0xF8;   /* reset */
    rom[0x7FE] = 0x0A; rom[0x7FF] = 0xF8;   /* IRQ/BRK */
}

/* ── DPC ─────────────────────────────────────────────────────────────────── */

static void dpc_clock_random(A26Dpc *d) {
    uint8_t r = d->random;
    uint8_t parity = (uint8_t)(((r >> 7) ^ (r >> 5) ^ (r >> 4) ^ (r >> 3)) & 1u);
    d->random = (uint8_t)((r << 1) | (parity ^ 1u));
}

#define DPC_OSC_HZ 20000.0

static void dpc_update_music(A2600Cart *c, uint64_t cycle) {
    A26Dpc *d = &c->dpc;
    double clocks = (double)(cycle - d->music_cycle) * DPC_OSC_HZ / c->cpu_hz + d->music_frac;
    d->music_cycle = cycle;
    uint32_t whole = (uint32_t)clocks;
    d->music_frac = clocks - whole;
    if (!whole) return;
    for (int x = 5; x <= 7; x++) {
        if (!d->music[x - 5]) continue;
        int top = d->tops[x] + 1;
        int low = d->counters[x] & 0xFF;
        if (d->tops[x]) {
            low -= (int)(whole % (uint32_t)top);
            if (low < 0) low += top;
        } else {
            low = 0;
        }
        if (low <= d->bottoms[x])   d->flags[x] = 0x00;
        else if (low <= d->tops[x]) d->flags[x] = 0xFF;
        d->counters[x] = (uint16_t)((d->counters[x] & 0x0700u) | (uint16_t)low);
    }
}

static uint8_t dpc_read(A2600Cart *c, uint16_t a, uint64_t cycle) {
    A26Dpc *d = &c->dpc;
    int index = a & 7, function = (a >> 3) & 7;
    const uint8_t *display = c->rom + 8192;
    uint8_t result = 0;

    if ((d->counters[index] & 0xFF) == d->tops[index])         d->flags[index] = 0xFF;
    else if ((d->counters[index] & 0xFF) == d->bottoms[index]) d->flags[index] = 0x00;

    switch (function) {
    case 0:
        if (index < 4) {
            result = d->random;
        } else {
            static const uint8_t amplitude[8] = { 0x00, 0x04, 0x05, 0x09, 0x06, 0x0A, 0x0B, 0x0F };
            dpc_update_music(c, cycle);
            int i = 0;
            if (d->music[0] && d->flags[5]) i |= 1;
            if (d->music[1] && d->flags[6]) i |= 2;
            if (d->music[2] && d->flags[7]) i |= 4;
            result = amplitude[i];
        }
        break;
    case 1: result = display[2047 - d->counters[index]]; break;
    case 2: result = display[2047 - d->counters[index]] & d->flags[index]; break;
    case 7: result = d->flags[index]; break;
    default: break;
    }
    if (index < 5 || !d->music[index - 5])
        d->counters[index] = (uint16_t)((d->counters[index] - 1u) & 0x07FFu);
    return result;
}

static void dpc_write(A2600Cart *c, uint16_t a, uint8_t val, uint64_t cycle) {
    A26Dpc *d = &c->dpc;
    int index = a & 7, function = (a >> 3) & 7;
    dpc_update_music(c, cycle);
    switch (function) {
    case 0: d->tops[index] = val; d->flags[index] = 0; break;
    case 1: d->bottoms[index] = val; break;
    case 2:
        if (index >= 5 && d->music[index - 5])
            d->counters[index] = (uint16_t)((d->counters[index] & 0x0700u) | d->tops[index]);
        else
            d->counters[index] = (uint16_t)((d->counters[index] & 0x0700u) | val);
        break;
    case 3:
        d->counters[index] = (uint16_t)(((val & 7u) << 8) | (d->counters[index] & 0xFFu));
        if (index >= 5) d->music[index - 5] = val & 0x10u;
        break;
    case 6: d->random = 1; break;
    default: break;
    }
}

/* ── Supercharger ────────────────────────────────────────────────────────── */

static void ar_configure(A2600Cart *c, uint8_t config) {
    static const uint8_t map[8][2] = {   /* banks at $1000 and $1800; 3 = BIOS */
        { 2, 3 }, { 0, 3 }, { 2, 0 }, { 0, 2 }, { 2, 3 }, { 1, 3 }, { 2, 1 }, { 1, 2 },
    };
    A26Supercharger *ar = &c->ar;
    ar->control = config;
    ar->write_enabled = config & 0x02u;
    for (int i = 0; i < 2; i++) {
        uint8_t b = map[(config >> 2) & 7u][i];
        ar->page_rom[i] = b == 3;
        ar->page[i] = b == 3 ? 0 : b * 2048u;
    }
}

static uint8_t checksum(const uint8_t *p, int n) {
    uint8_t s = 0;
    for (int i = 0; i < n; i++) s = (uint8_t)(s + p[i]);
    return s;
}

/* Copy multiload number `load` into RAM; returns false if it's missing.
 * hdr receives the load's start address and bank configuration. */
static bool ar_load(A2600Cart *c, uint8_t load, uint8_t hdr[3]) {
    for (uint32_t i = 0; i < c->ar.load_count; i++) {
        const uint8_t *img = c->rom + i * 8448u;
        const uint8_t *h = img + 8192;
        if (h[5] != load) continue;
        if (checksum(h, 8) != 0x55)
            fprintf(stderr, "atari2600: Supercharger load %u header checksum is bad\n", load);
        for (uint32_t j = 0; j < h[3] && j < 32; j++) {
            uint32_t bank = h[16 + j] & 3u, page = (h[16 + j] >> 2) & 7u;
            if (bank < 3) memcpy(c->ram + bank * 2048u + page * 256u, img + j * 256u, 256);
        }
        hdr[0] = h[0]; hdr[1] = h[1]; hdr[2] = h[2];
        return true;
    }
    fprintf(stderr, "atari2600: Supercharger load %u is not in the image\n", load);
    return false;
}

/* One cartridge access (read or write) to the Supercharger.  Writes reach
 * its RAM indirectly: an access to $1000-$10FF latches the low address
 * byte, and the fifth distinct bus access after it stores that byte at
 * the address being accessed, if writing is enabled.  The BIOS hotspot
 * ($1850) loads from the image, through the console's RAM hooks. */
static uint8_t ar_access(A2600Cart *c, uint16_t a, uint64_t distinct) {
    A26Supercharger *ar = &c->ar;
    int half = (a & 0x0800u) ? 1 : 0;

    if ((a & 0x1FFFu) == 0x1850 && ar->page_rom[1] && c->ram_peek) {
        uint8_t hdr[3];
        if (ar_load(c, c->ram_peek(c->ram_ud, 0x80), hdr)) {
            c->ram_poke(c->ram_ud, 0xFE, hdr[0]);
            c->ram_poke(c->ram_ud, 0xFF, hdr[1]);
            c->ram_poke(c->ram_ud, 0x80, hdr[2]);
        }
        return ar->bios[a & 0x07FFu];
    }

    if (ar->data_pending && distinct > ar->data_cycle + 5) ar->data_pending = false;

    if (!(a & 0x0F00u) && (!ar->write_enabled || !ar->data_pending)) {
        ar->data_hold = (uint8_t)a;
        ar->data_cycle = distinct;
        ar->data_pending = true;
    } else if ((a & 0x1FFFu) == 0x1FF8) {
        ar->data_pending = false;
        ar_configure(c, ar->data_hold);
    } else if (ar->write_enabled && ar->data_pending && distinct == ar->data_cycle + 5) {
        if (!ar->page_rom[half]) c->ram[ar->page[half] + (a & 0x07FFu)] = ar->data_hold;
        ar->data_pending = false;
    }
    return ar->page_rom[half] ? ar->bios[a & 0x07FFu] : c->ram[ar->page[half] + (a & 0x07FFu)];
}

void a26_cart_set_ram_access(A2600Cart *c, uint8_t (*peek)(void *, uint8_t),
                             void (*poke)(void *, uint8_t, uint8_t), void *ud) {
    c->ram_peek = peek;
    c->ram_poke = poke;
    c->ram_ud = ud;
}

/* ── The schemes ─────────────────────────────────────────────────────────────
 * One row each (schemes[], below): how its banks are counted, its RAM, its
 * fast path, and what it does on a reset, a read, a write, an access
 * anywhere on the bus (snoop) and a peek.  a = the address ($1000-$1FFF for
 * reads and writes, A12 set), off = a & $0FFF. */

typedef struct {
    uint32_t    bank_size;     /* banks = rom_size / bank_size (at least 1) */
    uint32_t    fixed_banks;   /* or this many, whatever the size */
    uint16_t    hotspot;       /* Atari-style: an access to hotspot + n selects 4K bank n */
    uint32_t    ram_size;      /* its own RAM (0: none, or the Superchip's with sc) */
    A26FastKind fast;
    void    (*loaded)(A2600Cart *c);                    /* after the image is in */
    void    (*reset)(A2600Cart *c);                     /* bank[] zeroed first */
    uint8_t (*read)(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle);
    void    (*write)(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle);
    void    (*snoop)(A2600Cart *c, uint16_t a, uint8_t val, bool write);
    uint8_t (*peek)(const A2600Cart *c, uint16_t off);
    /* the banking part of the description; NULL: " bank=n/banks" */
    void    (*describe)(const A2600Cart *c, char *buf, size_t len);
} A26Scheme;

static const A26Scheme *scheme_of(const A2600Cart *c);

static void reset_last_bank(A2600Cart *c) { c->bank[0] = (uint16_t)(c->banks - 1); }
static void describe_none(const A2600Cart *c, char *buf, size_t len) { (void)c; if (len) buf[0] = '\0'; }

/* A 4K bank at $1000, the Superchip's RAM under it (write $1000-$107F,
 * read $1080-$10FF) with sc. */
static uint8_t bank4k_peek(const A2600Cart *c, uint16_t off) {
    if (c->sc && off < 0x100) return c->ram[off & 0x7Fu];
    return c->rom[(c->bank[0] % c->banks) * 4096u + off];
}

/* 2K, 4K: plain ROM */
static uint8_t plain_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)a; (void)bus; (void)cycle;
    return c->rom[off % c->rom_size];
}
static uint8_t plain_peek(const A2600Cart *c, uint16_t off) { return c->rom[off % c->rom_size]; }

/* F8, F6, F4, EF, DF, BF (and FA, DPC): Atari hotspots */
static void hotspot_access(A2600Cart *c, uint16_t a) {
    uint16_t base = scheme_of(c)->hotspot;
    if (base && a >= base && a < base + c->banks) c->bank[0] = (uint16_t)(a - base);
}
static uint8_t atari_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)cycle;
    if (c->sc && off < 0x100) {
        if (off < 0x80) { c->ram[off] = bus; return bus; }   /* read of the write port */
        return c->ram[off & 0x7Fu];
    }
    hotspot_access(c, a);
    return c->rom[c->bank[0] * 4096u + off];
}
static void atari_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)cycle;
    if (c->sc && off < 0x80) { c->ram[off] = val; return; }
    hotspot_access(c, a);
}

/* FA: CBS RAM Plus, 256 bytes (write $1000-$10FF, read $1100-$11FF) */
static uint8_t fa_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)cycle;
    if (off < 0x100) { c->ram[off] = bus; return bus; }
    if (off < 0x200) return c->ram[off & 0xFFu];
    hotspot_access(c, a);
    return c->rom[c->bank[0] * 4096u + off];
}
static void fa_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)cycle;
    if (off < 0x100) { c->ram[off] = val; return; }
    hotspot_access(c, a);
}
static uint8_t fa_peek(const A2600Cart *c, uint16_t off) {
    if (off < 0x200) return c->ram[off & 0xFFu];
    return c->rom[(c->bank[0] % c->banks) * 4096u + off];
}

/* F0: Megaboy, $1FF0 steps to the next bank */
static uint8_t f0_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)bus; (void)cycle;
    if (a == 0x1FF0) c->bank[0] = (uint16_t)((c->bank[0] + 1u) % c->banks);
    return c->rom[c->bank[0] * 4096u + off];
}
static void f0_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)off; (void)val; (void)cycle;
    if (a == 0x1FF0) c->bank[0] = (uint16_t)((c->bank[0] + 1u) % c->banks);
}

/* FE, UA, 0840, SB: a 4K bank picked by what they see on the bus */
static uint8_t snooped_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)a; (void)bus; (void)cycle;
    return c->rom[(c->bank[0] % c->banks) * 4096u + off];
}
static void fe_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    (void)write;
    /* The byte after an access to $01FE is the high byte of a JSR/RTS
     * address: $Fxxx (bit 5 set) selects bank 0, $Dxxx bank 1. */
    if (c->fe_pending) {
        c->bank[0] = (val & 0x20u) ? 0 : 1;
        c->fe_pending = false;
    } else {
        c->fe_pending = a == 0x01FE;
    }
}
static void ua_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    (void)val; (void)write;
    if ((a & 0x1260u) == 0x0220u) c->bank[0] = 0;
    else if ((a & 0x1260u) == 0x0240u) c->bank[0] = 1;
}
static void e0840_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    (void)val; (void)write;
    if ((a & 0x1840u) == 0x0800u) c->bank[0] = 0;
    else if ((a & 0x1840u) == 0x0840u) c->bank[0] = 1;
}
static void sb_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    (void)val; (void)write;
    if ((a & 0x1800u) == 0x0800u) c->bank[0] = (uint16_t)(a & (c->banks - 1u));
}

/* E0: Parker Bros, three switchable 1K slices and a fixed one */
static void e0_access(A2600Cart *c, uint16_t a) {
    if (a >= 0x1FE0 && a <= 0x1FF7) c->bank[(a - 0x1FE0) >> 3] = a & 7u;
}
static uint8_t e0_peek(const A2600Cart *c, uint16_t off) {
    return c->rom[(off < 0xC00 ? c->bank[off >> 10] : 7u) * 1024u % c->rom_size + (off & 0x3FFu)];
}
static uint8_t e0_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)bus; (void)cycle;
    e0_access(c, a);
    return e0_peek(c, off);
}
static void e0_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)off; (void)val; (void)cycle;
    e0_access(c, a);
}
static void e0_reset(A2600Cart *c) { c->bank[0] = 4; c->bank[1] = 5; c->bank[2] = 6; }
static void e0_describe(const A2600Cart *c, char *buf, size_t len) {
    snprintf(buf, len, " slices=%u,%u,%u,7", c->bank[0], c->bank[1], c->bank[2]);
}

/* 3F, 3E: Tigervision, a 2K bank at $1000 (3E: or a 1K RAM bank, write
 * $1400-$17FF, read $1000-$13FF; bank[1] = 1), the last 2K at $1800 */
static uint8_t tiger_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)a; (void)cycle;
    if (off >= 0x800) return c->rom[(c->banks - 1u) * 2048u + (off & 0x7FFu)];
    if (c->type == A26_CART_3E && c->bank[1]) {
        uint32_t r = (c->bank[0] & 31u) * 1024u + (off & 0x3FFu);
        if (off >= 0x400) { c->ram[r] = bus; return bus; }
        return c->ram[r];
    }
    return c->rom[(c->bank[0] % c->banks) * 2048u + (off & 0x7FFu)];
}
static void e3e_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)a; (void)cycle;
    if (c->bank[1] && off >= 0x400 && off < 0x800)
        c->ram[(c->bank[0] & 31u) * 1024u + (off & 0x3FFu)] = val;
}
static uint8_t tiger_peek(const A2600Cart *c, uint16_t off) {
    if (off >= 0x800) return c->rom[(c->banks - 1u) * 2048u + (off & 0x7FFu)];
    if (c->type == A26_CART_3E && c->bank[1])
        return c->ram[(c->bank[0] & 31u) * 1024u + (off & 0x3FFu)];
    return c->rom[(c->bank[0] % c->banks) * 2048u + (off & 0x7FFu)];
}
static void e3f_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    if (write && a < 0x40) c->bank[0] = val;
}
static void e3e_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    if (write && a == 0x3F) { c->bank[0] = val; c->bank[1] = 0; }
    else if (write && a == 0x3E) { c->bank[0] = val; c->bank[1] = 1; }
}
static void e3e_describe(const A2600Cart *c, char *buf, size_t len) {
    snprintf(buf, len, " bank=%u %s", c->bank[0], c->bank[1] ? "RAM" : "ROM");
}

/* E7: M Network, 2K banks (bank 7: 1K RAM) and 4 x 256 bytes of RAM */
static void e7_access(A2600Cart *c, uint16_t a) {
    if (a >= 0x1FE0 && a <= 0x1FE7) c->bank[0] = a & 7u;
    else if (a >= 0x1FE8 && a <= 0x1FEB) c->bank[1] = a & 3u;
}
static uint8_t e7_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)cycle;
    e7_access(c, a);
    if (off < 0x800) {
        if (c->bank[0] == 7) {   /* 1K RAM: write $1000-$13FF, read $1400-$17FF */
            if (off < 0x400) { c->ram[off] = bus; return bus; }
            return c->ram[off & 0x3FFu];
        }
        return c->rom[(c->bank[0] % c->banks) * 2048u + off];
    }
    if (off < 0x900) { c->ram[1024u + c->bank[1] * 256u + (off & 0xFFu)] = bus; return bus; }
    if (off < 0xA00) return c->ram[1024u + c->bank[1] * 256u + (off & 0xFFu)];
    return c->rom[(c->banks - 1u) * 2048u + (off & 0x7FFu)];
}
static void e7_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)cycle;
    e7_access(c, a);
    if (off < 0x400 && c->bank[0] == 7) c->ram[off] = val;
    else if (off >= 0x800 && off < 0x900) c->ram[1024u + c->bank[1] * 256u + (off & 0xFFu)] = val;
}
static uint8_t e7_peek(const A2600Cart *c, uint16_t off) {
    if (off < 0x800) return c->bank[0] == 7 ? c->ram[off & 0x3FFu]
                                            : c->rom[(c->bank[0] % c->banks) * 2048u + off];
    if (off < 0xA00) return c->ram[1024u + c->bank[1] * 256u + (off & 0xFFu)];
    return c->rom[(c->banks - 1u) * 2048u + (off & 0x7FFu)];
}
static void e7_describe(const A2600Cart *c, char *buf, size_t len) {
    snprintf(buf, len, " bank=%u%s ram256=%u", c->bank[0], c->bank[0] == 7 ? "(RAM)" : "", c->bank[1]);
}

/* CV: CommaVid, 1K RAM (read $1000-$13FF, write $1400-$17FF), 2K ROM */
static uint8_t cv_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)a; (void)cycle;
    if (off >= 0x800) return c->rom[(c->rom_size - 2048u) + (off & 0x7FFu)];
    if (off < 0x400) return c->ram[off];
    c->ram[off & 0x3FFu] = bus;
    return bus;
}
static void cv_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)a; (void)cycle;
    if (off >= 0x400 && off < 0x800) c->ram[off & 0x3FFu] = val;
}
static uint8_t cv_peek(const A2600Cart *c, uint16_t off) {
    if (off >= 0x800) return c->rom[(c->rom_size - 2048u) + (off & 0x7FFu)];
    return c->ram[off & 0x3FFu];
}

/* DPC: Pitfall II's chip at $1000-$107F, F8 banking */
static uint8_t dpc_cart_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)bus;
    dpc_clock_random(&c->dpc);
    if (off < 0x40) return dpc_read(c, off, cycle);
    hotspot_access(c, a);
    return c->rom[c->bank[0] * 4096u + off];
}
static void dpc_cart_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    if (off >= 0x40 && off < 0x80) { dpc_write(c, off, val, cycle); return; }
    hotspot_access(c, a);
}
/* The DPC's registers as dpc_read() would give them, without clocking
 * anything (the random number, the counters, the music, the flags). */
static uint8_t dpc_peek(const A2600Cart *c, uint16_t off) {
    if (off >= 0x40) return bank4k_peek(c, off);
    const A26Dpc *d = &c->dpc;
    int index = off & 7, function = (off >> 3) & 7;
    uint8_t low = (uint8_t)(d->counters[index] & 0xFFu);
    uint8_t flag = low == d->tops[index] ? 0xFF : low == d->bottoms[index] ? 0x00 : d->flags[index];
    const uint8_t *display = c->rom + 8192;
    switch (function) {
    case 0:
        if (index < 4) return d->random;
        else {
            static const uint8_t amplitude[8] = { 0x00, 0x04, 0x05, 0x09, 0x06, 0x0A, 0x0B, 0x0F };
            int i = (d->music[0] && d->flags[5] ? 1 : 0) | (d->music[1] && d->flags[6] ? 2 : 0) |
                    (d->music[2] && d->flags[7] ? 4 : 0);
            return amplitude[i];
        }
    case 1: return display[2047 - d->counters[index]];
    case 2: return display[2047 - d->counters[index]] & flag;
    case 7: return flag;
    default: return 0;
    }
}
static void dpc_reset(A2600Cart *c) {
    reset_last_bank(c);
    memset(&c->dpc, 0, sizeof(c->dpc));
    c->dpc.random = 1;
}

/* AR: the Supercharger */
static uint8_t ar_read(A2600Cart *c, uint16_t a, uint16_t off, uint8_t bus, uint64_t cycle) {
    (void)off; (void)bus; (void)cycle;
    return ar_access(c, a, c->distinct);
}
static void ar_write(A2600Cart *c, uint16_t a, uint16_t off, uint8_t val, uint64_t cycle) {
    (void)off; (void)val; (void)cycle;
    (void)ar_access(c, a, c->distinct);
}
static uint8_t ar_peek(const A2600Cart *c, uint16_t off) {
    int half = (off & 0x800u) ? 1 : 0;
    return c->ar.page_rom[half] ? c->ar.bios[off & 0x7FFu] : c->ram[c->ar.page[half] + (off & 0x7FFu)];
}
static void ar_loaded(A2600Cart *c) {
    c->ar.load_count = c->rom_size / 8448u;
    build_ar_bios(c->ar.bios);
}
static void ar_reset(A2600Cart *c) {
    c->ar.data_pending = false;
    ar_configure(c, 0);
}
static void ar_describe(const A2600Cart *c, char *buf, size_t len) {
    snprintf(buf, len, " control=%02X loads=%u write=%d", c->ar.control, c->ar.load_count,
             c->ar.write_enabled);
}

#define ATARI(hot) { 4096, 0, hot, 0, A26_FAST_NONE, NULL, reset_last_bank, atari_read, \
                     atari_write, NULL, bank4k_peek, NULL }
#define ATARI_FAST(hot) { 4096, 0, hot, 0, A26_FAST_BANKED, NULL, reset_last_bank, atari_read, \
                          atari_write, NULL, bank4k_peek, NULL }
#define SNOOPED(fn) { 4096, 0, 0, 0, A26_FAST_NONE, NULL, NULL, snooped_read, NULL, fn, \
                      bank4k_peek, NULL }

static const A26Scheme schemes[A26_CART_COUNT] = {
    /*            bank   fixed hotspot  RAM       fast */
    [A26_CART_2K]   = { 4096, 0, 0,      0,       A26_FAST_PLAIN, NULL, NULL, plain_read, NULL,
                        NULL, plain_peek, describe_none },
    [A26_CART_4K]   = { 4096, 0, 0,      0,       A26_FAST_PLAIN, NULL, NULL, plain_read, NULL,
                        NULL, plain_peek, describe_none },
    [A26_CART_F8]   = ATARI_FAST(0x1FF8),
    [A26_CART_F6]   = ATARI_FAST(0x1FF6),
    [A26_CART_F4]   = ATARI_FAST(0x1FF4),
    [A26_CART_EF]   = ATARI(0x1FE0),
    [A26_CART_DF]   = ATARI(0x1FC0),
    [A26_CART_BF]   = ATARI(0x1F80),
    [A26_CART_FE]   = SNOOPED(fe_snoop),
    [A26_CART_E0]   = { 1024, 0, 0,      0,       A26_FAST_NONE, NULL, e0_reset, e0_read, e0_write,
                        NULL, e0_peek, e0_describe },
    [A26_CART_3F]   = { 2048, 0, 0,      0,       A26_FAST_NONE, NULL, NULL, tiger_read, NULL,
                        e3f_snoop, tiger_peek, NULL },
    [A26_CART_3E]   = { 2048, 0, 0,      A26_CART_RAM_MAX, A26_FAST_NONE, NULL, NULL, tiger_read,
                        e3e_write, e3e_snoop, tiger_peek, e3e_describe },
    [A26_CART_E7]   = { 2048, 0, 0,      2048,    A26_FAST_NONE, NULL, NULL, e7_read, e7_write,
                        NULL, e7_peek, e7_describe },
    [A26_CART_FA]   = { 4096, 0, 0x1FF8, 256,     A26_FAST_NONE, NULL, reset_last_bank, fa_read,
                        fa_write, NULL, fa_peek, NULL },
    [A26_CART_F0]   = { 4096, 0, 0,      0,       A26_FAST_NONE, NULL, reset_last_bank, f0_read,
                        f0_write, NULL, bank4k_peek, NULL },
    [A26_CART_UA]   = SNOOPED(ua_snoop),
    [A26_CART_CV]   = { 4096, 0, 0,      1024,    A26_FAST_NONE, NULL, NULL, cv_read, cv_write,
                        NULL, cv_peek, describe_none },
    [A26_CART_0840] = SNOOPED(e0840_snoop),
    [A26_CART_SB]   = SNOOPED(sb_snoop),
    [A26_CART_DPC]  = { 4096, 2, 0x1FF8, 0,       A26_FAST_NONE, NULL, dpc_reset, dpc_cart_read,
                        dpc_cart_write, NULL, dpc_peek, NULL },
    [A26_CART_AR]   = { 4096, 4, 0,      6144,    A26_FAST_NONE, ar_loaded, ar_reset, ar_read,
                        ar_write, NULL, ar_peek, ar_describe },
};

static const A26Scheme *scheme_of(const A2600Cart *c) {
    return &schemes[(unsigned)c->type < A26_CART_COUNT ? c->type : A26_CART_4K];
}

/* ── Loading ─────────────────────────────────────────────────────────────── */

bool a26_cart_load(A2600Cart *c, const char *path) {
    size_t size;
    uint8_t *rom = gemu_read_file(path, &size);
    if (!rom) { fprintf(stderr, "atari2600: cannot read cartridge '%s'\n", path); return false; }
    if (size == 0 || size > 512 * 1024) {
        fprintf(stderr, "atari2600: '%s': unsupported cartridge size %zu\n", path, size);
        free(rom);
        return false;
    }
    /* An Atari 8-bit disk image run as cartridge code plays the TIA's
     * noise at full volume; say what it is instead. */
    if (size >= 16 && rom[0] == 0x96 && rom[1] == 0x02) {
        fprintf(stderr, "atari2600: '%s' is an ATR disk image for the Atari 400/800, not a 2600 "
                        "cartridge: use -M atari400 -device atari810 -fda FILE\n", path);
        free(rom);
        return false;
    }

    /* what belongs to the console, not the cartridge */
    double hz = c->cpu_hz;
    uint8_t (*ram_peek)(void *, uint8_t) = c->ram_peek;
    void (*ram_poke)(void *, uint8_t, uint8_t) = c->ram_poke;
    void *ram_ud = c->ram_ud;
    a26_cart_free(c);
    memset(c, 0, sizeof(*c));
    c->cpu_hz = hz;
    a26_cart_set_ram_access(c, ram_peek, ram_poke, ram_ud);
    c->rom = rom;
    c->rom_size = (uint32_t)size;
    if (!type_from_extension(c, path)) detect(c);

    const A26Scheme *k = scheme_of(c);
    c->banks = k->fixed_banks ? k->fixed_banks : c->rom_size / k->bank_size;
    if (c->banks == 0) c->banks = 1;
    c->ram_size = k->ram_size ? k->ram_size : c->sc ? 128u : 0u;
    if (k->loaded) k->loaded(c);

    printf("atari2600: cartridge '%s' (%uK, %s%s)\n", path,
           (unsigned)((c->rom_size + 1023) / 1024), a26_cart_type_name(c->type),
           c->sc ? " + Superchip" : "");
    a26_cart_reset(c);
    return true;
}

void a26_cart_free(A2600Cart *c) {
    free(c->rom);
    c->rom = NULL;
    c->rom_size = 0;
}

void a26_cart_reset(A2600Cart *c) {
    memset(c->bank, 0, sizeof(c->bank));
    c->fe_pending = false;
    const A26Scheme *k = scheme_of(c);
    if (k->reset) k->reset(c);
}

/* ── Access: to the scheme ───────────────────────────────────────────────── */

uint8_t a26_cart_read(A2600Cart *c, uint16_t a, uint8_t bus, uint64_t cycle) {
    a &= 0x1FFFu;
    if (!c->rom) return bus;
    return scheme_of(c)->read(c, a, a & 0x0FFFu, bus, cycle);
}

void a26_cart_write(A2600Cart *c, uint16_t a, uint8_t val, uint64_t cycle) {
    a &= 0x1FFFu;
    const A26Scheme *k = scheme_of(c);
    if (c->rom && k->write) k->write(c, a, a & 0x0FFFu, val, cycle);
}

void a26_cart_snoop(A2600Cart *c, uint16_t a, uint8_t val, bool write) {
    const A26Scheme *k = scheme_of(c);
    if (k->snoop) k->snoop(c, a & 0x1FFFu, val, write);
}

uint8_t a26_cart_peek(const A2600Cart *c, uint16_t a) {
    if (!c->rom) return 0;
    return scheme_of(c)->peek(c, a & 0x0FFFu);
}

A26FastKind a26_cart_fast_kind(const A2600Cart *c) {
    if (!c->rom) return A26_FAST_NONE;
    switch (scheme_of(c)->fast) {
    case A26_FAST_PLAIN:
        return c->rom_size == 2048 || c->rom_size == 4096 ? A26_FAST_PLAIN : A26_FAST_NONE;
    case A26_FAST_BANKED:
        return c->sc ? A26_FAST_NONE : A26_FAST_BANKED;   /* the Superchip's RAM is in the way */
    default:
        return A26_FAST_NONE;
    }
}

const uint8_t *a26_cart_fast_rom(const A2600Cart *c) {
    return a26_cart_fast_kind(c) == A26_FAST_BANKED ? c->rom + (size_t)c->bank[0] * 4096u : c->rom;
}

void a26_cart_describe(const A2600Cart *c, char *buf, int len) {
    if (!c->rom) { snprintf(buf, (size_t)len, "no cartridge"); return; }
    int n = snprintf(buf, (size_t)len, "type=%s%s size=%uK", a26_cart_type_name(c->type),
                     c->sc ? "SC" : "", (unsigned)((c->rom_size + 1023) / 1024));
    if (n < 0 || n >= len) return;
    const A26Scheme *k = scheme_of(c);
    if (k->describe) k->describe(c, buf + n, (size_t)(len - n));
    else snprintf(buf + n, (size_t)(len - n), " bank=%u/%u", c->bank[0], c->banks);
}
