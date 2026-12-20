#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The Atari 400/800 cartridge slot: the image in it, its kind, and the
 * window it opens on the bus ($8000-$BFFF at most).
 *
 * Each kind of cartridge is one row of a table (a400_cart.c): what CAR
 * header type and payload size it is, where its window lies, how big a
 * bank is, and what an access to the CCTL page ($D500-$D5FF) does to it.
 * A new kind (XEGS, OSS, SpartaDOS X, ...) is a new row and, if it banks
 * differently, its CCTL decode - nothing in the machine changes.
 *
 * Kinds today: raw 4/8/16 KB images (no CAR header, no banks: under $C000),
 * and CAR types 41 (Maxflash 1 Mbit) and 42 (Maxflash 8 Mbit), 8 KB banks
 * at $A000, switched (and switched off) by CCTL accesses.
 */

typedef struct A400Cart A400Cart;

typedef struct A400CartKind {
    const char *name;        /* "" for plain ROM, else shown in its status */
    uint32_t    car_type;    /* CAR header type; 0: a raw image */
    uint32_t    size;        /* payload bytes */
    uint16_t    base;        /* the window: [base, end) */
    uint32_t    end;
    uint32_t    bank_size;   /* 0: not banked (the image is the window) */
    /* An access (read or write) to $D500 + off; true if it is the
     * cartridge's (and bank / enabled may have changed). */
    bool (*cctl)(A400Cart *c, uint8_t off);
} A400CartKind;

struct A400Cart {
    const A400CartKind *kind;    /* NULL: the slot is empty */
    uint8_t *image;
    uint8_t  bank;               /* the bank in the window (banked kinds) */
    bool     enabled;            /* the window is switched on */
};

/* Load the cartridge at path into the slot (the old one goes); false (with
 * a message, the slot as it was) if it can't be read or isn't a kind the
 * table knows. */
bool a400_cart_load(A400Cart *c, const char *path);
void a400_cart_eject(A400Cart *c);
/* Power-on / reset: bank 0, switched on if there is one. */
void a400_cart_reset(A400Cart *c);

/* An access to the CCTL page; true if it changed the window. */
bool a400_cart_cctl(A400Cart *c, uint8_t off);

/* The window: [*lo, *hi) and the bytes at *lo now (the bank's), whether
 * it is switched on.  False for an empty slot. */
bool a400_cart_window(const A400Cart *c, uint16_t *lo, uint32_t *hi,
                      uint8_t **bytes, bool *on);

static inline bool a400_cart_banked(const A400Cart *c) {
    return c->kind && c->kind->bank_size;
}

/* "16K cartridge at $8000", "128K Maxflash cartridge at $A000, bank 3
 * (disabled)", "no cartridge". */
void a400_cart_status(const A400Cart *c, char *buf, size_t len);
