/* The Atari 400/800 cartridge slot - see a400_cart.h. */
#include "a400_cart.h"
#include "gemu/bytes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Maxflash 1 Mbit: decodes only $D500-$D51F - the rest of CCTL must not
 * alias it (SpartaDOS X probes other cartridges there).  Bits 0-3 the bank,
 * bit 4 switches the window off. */
static bool cctl_maxflash_1m(A400Cart *c, uint8_t off) {
    if (off > 0x1Fu) return false;
    c->bank = off & 0x0Fu;
    c->enabled = (off & 0x10u) == 0;
    return true;
}

/* Maxflash 8 Mbit: the whole page; bits 0-6 the bank, bit 7 off. */
static bool cctl_maxflash_8m(A400Cart *c, uint8_t off) {
    c->bank = off & 0x7Fu;
    c->enabled = (off & 0x80u) == 0;
    return true;
}

static const A400CartKind kinds[] = {
    /* name        CAR  size      base     end      bank     CCTL */
    { "",          0,   0x1000,   0xB000u, 0xC000u, 0,       NULL },
    { "",          0,   0x2000,   0xA000u, 0xC000u, 0,       NULL },
    { "",          0,   0x4000,   0x8000u, 0xC000u, 0,       NULL },
    { "Maxflash",  41,  0x20000,  0xA000u, 0xC000u, 0x2000u, cctl_maxflash_1m },
    { "Maxflash",  42,  0x100000, 0xA000u, 0xC000u, 0x2000u, cctl_maxflash_8m },
};

static const A400CartKind *kind_of(uint32_t car_type, long size) {
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
        if (kinds[i].car_type == car_type && (long)kinds[i].size == size)
            return &kinds[i];
    return NULL;
}

bool a400_cart_load(A400Cart *c, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "atari400: cannot open cartridge '%s'\n", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    uint8_t header[16];
    uint32_t type = 0;
    long payload_size = sz;
    if (sz >= 16 && fread(header, 1, sizeof(header), f) == sizeof(header) &&
        memcmp(header, "CART", 4) == 0) {
        type = gemu_get_be32(header + 4);
        payload_size -= 16;
    } else {
        rewind(f);
    }
    const A400CartKind *kind = kind_of(type, payload_size);
    if (!kind) {
        fprintf(stderr, "atari400: unsupported cartridge format/type %u "
                        "(%ld-byte payload; supported: raw 4/8/16K, "
                        "CAR type 41/42)\n", type, payload_size);
        fclose(f);
        return false;
    }
    uint8_t *image = malloc((size_t)payload_size);
    if (!image || fread(image, 1, (size_t)payload_size, f) != (size_t)payload_size) {
        fprintf(stderr, "atari400: read error on '%s'\n", path);
        free(image);
        fclose(f);
        return false;
    }
    fclose(f);
    free(c->image);
    c->image = image;
    c->kind = kind;
    a400_cart_reset(c);
    printf("atari400: cartridge '%s' (%ldK%s%s at $%04X)\n", path, payload_size / 1024,
           kind->name[0] ? " " : "", kind->name, kind->base);
    return true;
}

void a400_cart_eject(A400Cart *c) {
    free(c->image);
    memset(c, 0, sizeof *c);
}

void a400_cart_reset(A400Cart *c) {
    c->bank = 0;
    c->enabled = c->kind != NULL;
}

bool a400_cart_cctl(A400Cart *c, uint8_t off) {
    return c->kind && c->kind->cctl && c->kind->cctl(c, off);
}

bool a400_cart_window(const A400Cart *c, uint16_t *lo, uint32_t *hi,
                      uint8_t **bytes, bool *on) {
    if (!c->kind) return false;
    *lo = c->kind->base;
    *hi = c->kind->end;
    *bytes = c->image + (size_t)c->bank * c->kind->bank_size;
    *on = c->enabled;
    return true;
}

void a400_cart_status(const A400Cart *c, char *buf, size_t len) {
    if (!c->kind) {
        snprintf(buf, len, "no cartridge");
        return;
    }
    char bank[24] = "";
    if (a400_cart_banked(c)) snprintf(bank, sizeof bank, ", bank %u", c->bank);
    snprintf(buf, len, "%uK%s%s cartridge at $%04X%s%s",
             (unsigned)(c->kind->size / 1024u), c->kind->name[0] ? " " : "", c->kind->name,
             c->kind->base, bank, c->enabled ? "" : " (disabled)");
}
