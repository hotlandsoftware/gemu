/* The NES cartridge slot and some of its boards.  Run: ninja check-nes_cart */
#include "cart/nes_cart.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static Rp2c02 ppu;
static unsigned irq_calls;
static void on_irq(void *ud) { (void)ud; irq_calls++; }

/* An iNES image: every 8 KB PRG bank filled with its number, every 1 KB
 * CHR bank with its number.  The caller frees it. */
static uint8_t *image(unsigned mapper, unsigned prg16, unsigned chr8, uint8_t flags6, size_t *len) {
    *len = 16 + prg16 * 0x4000u + chr8 * 0x2000u;
    uint8_t *d = calloc(1, *len);
    memcpy(d, "NES\x1a", 4);
    d[4] = (uint8_t)prg16; d[5] = (uint8_t)chr8;
    d[6] = (uint8_t)(((mapper & 0x0F) << 4) | flags6);
    d[7] = (uint8_t)(mapper & 0xF0);
    for (unsigned i = 0; i < prg16 * 2; i++) memset(d + 16 + i * 0x2000u, (int)i, 0x2000);
    for (unsigned i = 0; i < chr8 * 8; i++) memset(d + 16 + prg16 * 0x4000u + i * 0x400u, (int)i, 0x400);
    return d;
}

static NesCart *insert(unsigned mapper, unsigned prg16, unsigned chr8, uint8_t flags6) {
    NesCart *c = calloc(1, sizeof(*c));
    c->ppu = &ppu;
    c->irq_changed = on_irq;
    size_t len;
    uint8_t *d = image(mapper, prg16, chr8, flags6, &len);
    CHECK(nes_cart_load_mem(c, d, len, "test"));
    free(d);
    ppu.mirror = c->info.mirror;
    nes_cart_reset(c);
    return c;
}

static void eject(NesCart *c) { nes_cart_free(c); free(c); }

static void test_load(void) {
    NesCart c = {0};
    size_t len;
    uint8_t *d = image(0, 1, 1, 0x01, &len);
    d[0] = 'X';
    CHECK(!nes_cart_load_mem(&c, d, len, "bad magic"));
    d[0] = 'N';
    d[6] = 0xF0; d[7] = 0xF0;                       /* mapper 255 */
    CHECK(!nes_cart_load_mem(&c, d, len, "mapper 255"));
    d[6] = 0x01; d[7] = 0;
    CHECK(!nes_cart_load_mem(&c, d, len - 1, "short"));
    CHECK(c.prg == NULL);
    free(d);

    /* NROM-128: the 16 KB is at both $8000 and $C000; vertical pads */
    NesCart *n = insert(0, 1, 1, 0x01);
    CHECK(n->info.mirror == RP2C02_MIRROR_VERTICAL);
    CHECK(nes_cart_prg(n, 0x8000) == 0 && nes_cart_prg(n, 0xA000) == 1);
    CHECK(nes_cart_prg(n, 0xC000) == 0 && nes_cart_prg(n, 0xE000) == 1);
    CHECK(nes_cart_chr_read(0x1C00, n) == 7);
    nes_cart_chr_write(0x0000, 0x55, n);           /* CHR ROM: ignored */
    CHECK(nes_cart_chr_read(0x0000, n) == 0);
    CHECK(nes_cart_read(n, 0x6000, 0xAB) == 0xAB); /* no PRG-RAM: open bus */
    uint8_t v;
    CHECK(!nes_cart_peek(n, 0x6000, &v) && nes_cart_peek(n, 0xFFFC, &v) && v == 1);
    eject(n);

    /* No CHR ROM: 8 KB of CHR RAM */
    n = insert(2, 8, 0, 0);
    CHECK(n->chr_is_ram && n->info.chr_banks == 1);
    nes_cart_chr_write(0x1234, 0x5A, n);
    CHECK(nes_cart_chr_read(0x1234, n) == 0x5A);
    size_t ram_len;
    CHECK(nes_cart_chr_ram(n, &ram_len) == n->chr && ram_len == 0x2000);
    eject(n);
}

static void test_uxrom_cnrom(void) {
    NesCart *c = insert(2, 8, 0, 0);
    CHECK(nes_cart_prg(c, 0xC000) == 14 && nes_cart_prg(c, 0xE000) == 15);   /* last 16 KB fixed */
    nes_cart_write(c, 0x8000, 3);
    CHECK(nes_cart_prg(c, 0x8000) == 6 && nes_cart_prg(c, 0xA000) == 7);
    CHECK(nes_cart_prg(c, 0xC000) == 14);
    eject(c);

    /* CNROM: bus conflicts AND the value with the ROM byte (bank 1's
     * 8 KB PRG is 1s at $A000) */
    c = insert(3, 2, 4, 0);
    nes_cart_write(c, 0xA000, 3);                  /* 3 & 1 = 1 */
    CHECK(nes_cart_chr_read(0x0000, c) == 8);      /* 8 KB bank 1 = 1 KB bank 8 */
    nes_cart_write(c, 0x8000, 3);                  /* 3 & 0 = 0 */
    CHECK(nes_cart_chr_read(0x0000, c) == 0);
    eject(c);
}

static void mmc1_load(NesCart *c, uint16_t addr, uint8_t val) {
    for (int i = 0; i < 5; i++) nes_cart_write(c, addr, (uint8_t)((val >> i) & 1u));
}

static void test_mmc1(void) {
    NesCart *c = insert(1, 8, 4, 0);
    /* power-on: PRG mode 3, last 16 KB at $C000 */
    CHECK(nes_cart_prg(c, 0xC000) == 14 && nes_cart_prg(c, 0xE000) == 15);
    mmc1_load(c, 0xE000, 0x02);
    CHECK(nes_cart_prg(c, 0x8000) == 4);
    /* four writes don't load the register; a write with bit 7 resets the
     * shift register */
    for (int i = 0; i < 4; i++) nes_cart_write(c, 0xE000, 1);
    CHECK(nes_cart_prg(c, 0x8000) == 4);
    nes_cart_write(c, 0x8000, 0x80);
    mmc1_load(c, 0xE000, 0x03);
    CHECK(nes_cart_prg(c, 0x8000) == 6);
    /* control: vertical mirroring, 4 KB CHR; CHR bank 1 (4 KB) at $0000 */
    mmc1_load(c, 0x8000, 0x1E);
    CHECK(ppu.mirror == RP2C02_MIRROR_VERTICAL);
    mmc1_load(c, 0xA000, 0x01);
    CHECK(nes_cart_chr_read(0x0000, c) == 4);
    /* PRG-RAM, and bit 4 of the PRG register disabling it */
    nes_cart_write(c, 0x6000, 0x42);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x42);
    mmc1_load(c, 0xE000, 0x13);
    CHECK(nes_cart_read(c, 0x6000, 0xEE) == 0xEE);
    eject(c);
}

static void test_mmc3(void) {
    NesCart *c = insert(4, 8, 8, 0);
    CHECK(nes_cart_prg(c, 0xC000) == 14 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x8000, 6);                  /* R6 */
    nes_cart_write(c, 0x8001, 5);
    CHECK(nes_cart_prg(c, 0x8000) == 5);
    nes_cart_write(c, 0x8000, 0x46);               /* PRG mode 1: R6 at $C000 */
    /* (the banks follow on the next $8001 write, not at once as on the chip) */
    nes_cart_write(c, 0x8001, 5);
    CHECK(nes_cart_prg(c, 0x8000) == 14 && nes_cart_prg(c, 0xC000) == 5);
    nes_cart_write(c, 0x8000, 2);                  /* R2: 1 KB at $1000 */
    nes_cart_write(c, 0x8001, 9);
    CHECK(nes_cart_chr_read(0x1000, c) == 9);
    nes_cart_write(c, 0xA000, 1);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);

    /* IRQ: latch 2, reload, enable; the counter reaches 0 on the third clock */
    CHECK(nes_cart_wants_scanline(c));
    nes_cart_write(c, 0xC000, 2);
    nes_cart_write(c, 0xC001, 0);
    nes_cart_write(c, 0xE001, 0);
    irq_calls = 0;
    nes_cart_scanline(c);
    nes_cart_scanline(c);
    CHECK(!c->irq);
    nes_cart_scanline(c);
    CHECK(c->irq && irq_calls == 1);
    nes_cart_write(c, 0xE000, 0);                  /* acknowledge and disable */
    CHECK(!c->irq && irq_calls == 2);
    eject(c);

    /* TQROM: bank values with bit 6 map the 8 KB of CHR RAM */
    c = insert(119, 8, 8, 0);
    nes_cart_write(c, 0x8000, 2);
    nes_cart_write(c, 0x8001, 0x41);
    nes_cart_chr_write(0x1000, 0x77, c);
    CHECK(nes_cart_chr_read(0x1000, c) == 0x77);
    nes_cart_chr_write(0x1400, 0x77, c);           /* R3 is ROM */
    CHECK(nes_cart_chr_read(0x1400, c) == 0);
    size_t ram_len;
    uint8_t *ram = nes_cart_chr_ram(c, &ram_len);
    CHECK(ram_len == 0x2000 && ram[0x400] == 0x77);
    eject(c);
}

static void test_vrc6(void) {
    NesCart *c = insert(24, 8, 8, 0);
    CHECK(nes_cart_ticks(c));
    nes_cart_write(c, 0xF000, 0xFD);               /* latch */
    nes_cart_write(c, 0xF001, 0x06);               /* enable, CPU-cycle mode */
    irq_calls = 0;
    for (int i = 0; i < 2; i++) nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_tick(c);                              /* $FD -> $FE -> $FF -> fire */
    CHECK(c->irq);
    nes_cart_write(c, 0xF002, 0);                  /* acknowledge */
    CHECK(!c->irq);
    eject(c);

    /* VRC6b: A0 and A1 swapped, so $F002 is the control register */
    c = insert(26, 8, 8, 0);
    nes_cart_write(c, 0xF000, 0xFF);
    nes_cart_write(c, 0xF002, 0x06);
    nes_cart_tick(c);
    CHECK(c->irq);
    eject(c);
}

static void test_vs_and_snapshot(void) {
    NesCart c = { .ppu = &ppu };
    uint8_t *prg = calloc(1, 0x8000), *chr = calloc(1, 0x4000);
    memset(chr + 0x2000, 0x22, 0x2000);
    CHECK(nes_cart_init_vs(&c, prg, chr));
    CHECK(nes_cart_chr_read(0x0000, &c) == 0);
    nes_cart_out(&c, 0x04);                        /* OUT2: the second bank */
    CHECK(nes_cart_chr_read(0x0000, &c) == 0x22 && nes_cart_chr_read(0x1FFF, &c) == 0x22);
    nes_cart_write(&c, 0x6000, 0x99);
    CHECK(nes_cart_read(&c, 0x6000, 0) == 0x99);

    /* A raw snapshot: the copy loses the pointers, rewire brings them back */
    NesCart snap = c;
    nes_cart_strip(&snap);
    CHECK(snap.prg == NULL && snap.ops == NULL && snap.ppu == NULL);
    CHECK(snap.prg_ram[0] == 0x99 && snap.chr_off[0] == 0x2000);
    nes_cart_rewire(&snap, &c);
    CHECK(snap.prg == prg && snap.ops == c.ops && nes_cart_chr_read(0x0000, &snap) == 0x22);
    nes_cart_free(&c);
    CHECK(c.prg == NULL && nes_cart_chr_read(0x0000, &c) == 0);
}

/* MMC5 as NES 64 uses it: 64 KB of PRG-RAM in 8 KB banks at $6000-$BFFF,
 * and ExRAM as the nametable (written in mode 2, shown in mode 0). */
static void test_mmc5(void) {
    NesCart *c = insert(5, 2, 1, 0);
    nes_cart_write(c, 0x5100, 3);                  /* four 8 KB windows */
    nes_cart_write(c, 0x5113, 0);                  /* $6000: RAM bank 0 */
    nes_cart_write(c, 0x5114, 1);                  /* $8000: RAM bank 1 */
    nes_cart_write(c, 0x5115, 2);                  /* $A000: RAM bank 2 */
    nes_cart_write(c, 0x5116, 0x80);               /* $C000: ROM bank 0 */
    nes_cart_write(c, 0x5117, 0x83);               /* $E000: ROM bank 3 */
    nes_cart_write(c, 0x6000, 0x11);
    nes_cart_write(c, 0x8000, 0x22);
    nes_cart_write(c, 0xA000, 0x33);
    nes_cart_write(c, 0xBFFF, 0x34);
    /* three separate banks, not one 8 KB mirrored */
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x11 && nes_cart_prg(c, 0x8000) == 0x22);
    CHECK(nes_cart_prg(c, 0xA000) == 0x33 && nes_cart_prg(c, 0xBFFF) == 0x34);
    CHECK(nes_cart_prg(c, 0xC000) == 0 && nes_cart_prg(c, 0xE000) == 3);
    nes_cart_write(c, 0xC000, 0x99);               /* a ROM window: no effect */
    CHECK(nes_cart_prg(c, 0xC000) == 0);
    /* bank 7 is the 64th KB; $6000 follows $5113 */
    nes_cart_write(c, 0x5113, 7);
    nes_cart_write(c, 0x7FFF, 0x77);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0 && c->m.mmc5.prg_ram_hi[6][0x1FFF] == 0x77);
    nes_cart_write(c, 0x5114, 7);                  /* the same bank at $8000 */
    CHECK(nes_cart_prg(c, 0x9FFF) == 0x77);
    nes_cart_write(c, 0x5113, 0);
    uint8_t v;
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x11 && nes_cart_peek(c, 0x6000, &v) && v == 0x11);
    /* 16 KB mode ($5100 = 1): $5115 bits 1-2 pick the RAM pair */
    nes_cart_write(c, 0x5100, 1);
    nes_cart_write(c, 0x5115, 0x03);               /* banks 2 and 3 (bit 0 ignored) */
    CHECK(nes_cart_prg(c, 0x8000) == 0x33 && nes_cart_prg(c, 0xBFFF) == 0);

    /* ExRAM: written by the CPU in mode 2, a nametable in modes 0 and 1 */
    nes_cart_write(c, 0x5105, 0xAA);               /* all four nametables: ExRAM */
    nes_cart_write(c, 0x5104, 2);
    nes_cart_write(c, 0x5C00, 0x2A);
    nes_cart_write(c, 0x5FBF, 0x2B);
    CHECK(nes_cart_read(c, 0x5C00, 0) == 0x2A);
    CHECK(nes_cart_nt_read(0x2000, c) == 0);       /* mode 2: the PPU reads 0 */
    nes_cart_write(c, 0x5104, 0);
    CHECK(nes_cart_nt_read(0x2000, c) == 0x2A && nes_cart_nt_read(0x2FBF, c) == 0x2B);
    CHECK(nes_cart_read(c, 0x5C00, 0xEE) == 0xEE); /* mode 0: CPU reads open bus */
    nes_cart_write(c, 0x5104, 3);
    CHECK(nes_cart_nt_read(0x2000, c) == 0);
    /* fill mode */
    nes_cart_write(c, 0x5105, 0xFF);
    nes_cart_write(c, 0x5106, 0x20);
    CHECK(nes_cart_nt_read(0x2400, c) == 0x20);
    eject(c);
}

/* Action 53 (28): 512 KB of PRG, 32 KB of CHR RAM.  A $5xxx write picks
 * the register, a $8000+ write loads it. */
static void m28_set(NesCart *c, uint8_t reg, uint8_t val) {
    nes_cart_write(c, 0x5000, reg);
    nes_cart_write(c, 0x8000, val);
}

static void test_action53(void) {
    NesCart *c = insert(28, 32, 0, 0);
    size_t ram_len;
    CHECK(c->chr_is_ram && nes_cart_chr_ram(c, &ram_len) && ram_len == 0x8000);
    /* power-on: the last 32 KB (8 KB banks 60-63), one-screen A */
    CHECK(nes_cart_prg(c, 0x8000) == 60 && nes_cart_prg(c, 0xE000) == 63);
    CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_A);

    /* CHR RAM banks: each 8 KB its own */
    for (uint8_t b = 0; b < 4; b++) {
        m28_set(c, 0x00, b);
        nes_cart_chr_write(0x0010, (uint8_t)(0xA0 + b), c);
    }
    for (uint8_t b = 0; b < 4; b++) {
        m28_set(c, 0x00, b);
        CHECK(nes_cart_chr_read(0x0010, c) == 0xA0 + b);
    }
    /* one-screen: bit 4 of the CHR and inner writes picks the screen */
    m28_set(c, 0x00, 0x10);
    CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_B);
    m28_set(c, 0x01, 0x00);
    CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_A);

    /* a 128 KB UNROM game at 32 KB bank 4 (16 KB banks 8-15), $C000 fixed
     * to the outer bank's top half, vertical */
    m28_set(c, 0x81, 0x05);              /* outer: its last 32 KB is bank 5 */
    m28_set(c, 0x80, 0x2E);              /* 128 KB, mode 3, V */
    CHECK(ppu.mirror == RP2C02_MIRROR_VERTICAL);
    CHECK(nes_cart_prg(c, 0xC000) == 22 && nes_cart_prg(c, 0xE000) == 23); /* 16 KB bank 11 */
    m28_set(c, 0x01, 0x02);              /* inner 2: 16 KB bank 8 + 2 = 10 */
    CHECK(nes_cart_prg(c, 0x8000) == 20 && nes_cart_prg(c, 0xA000) == 21);
    m28_set(c, 0x01, 0x1F);              /* masked to 7: bank 15; bit 4 ignored in V */
    CHECK(nes_cart_prg(c, 0x8000) == 30 && ppu.mirror == RP2C02_MIRROR_VERTICAL);
    CHECK(nes_cart_prg(c, 0xC000) == 22);

    /* mode 2: $8000 fixed to the outer bank's bottom, $C000 switches; H */
    m28_set(c, 0x80, 0x2B);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    CHECK(nes_cart_prg(c, 0x8000) == 20 && nes_cart_prg(c, 0xC000) == 30);

    /* 32 KB mode, a 64 KB game: the inner bank's bit 0 picks the 32 KB */
    m28_set(c, 0x81, 0x02);
    m28_set(c, 0x80, 0x10);
    m28_set(c, 0x01, 0x00);
    CHECK(nes_cart_prg(c, 0x8000) == 8 && nes_cart_prg(c, 0xE000) == 11);
    m28_set(c, 0x01, 0x01);
    CHECK(nes_cart_prg(c, 0x8000) == 12 && nes_cart_prg(c, 0xE000) == 15);
    m28_set(c, 0x01, 0x02);              /* outside the game: wraps within it */
    CHECK(nes_cart_prg(c, 0x8000) == 8);

    /* $6000-$7FFF isn't the board's: no PRG-RAM, no register */
    CHECK(nes_cart_read(c, 0x6000, 0x5C) == 0x5C);
    eject(c);
}

/* 34: BNROM (CHR RAM) switches 32 KB at $8000+ with bus conflicts;
 * NINA-001 (CHR ROM) at $7FFD-$7FFF, its PRG-RAM taking the writes too. */
static void test_m34(void) {
    NesCart *c = insert(34, 16, 0, 0x01);   /* 256 KB BNROM, vertical */
    CHECK(!nes_cart_prg_ram_mapped(c));
    CHECK(nes_cart_prg(c, 0x8000) == 0 && nes_cart_prg(c, 0xE000) == 3);
    c->prg[0x8000 * 0 + 0x0123] = 0xFF;    /* a $FF byte at $8123 in bank 0 */
    nes_cart_write(c, 0x8123, 5);
    CHECK(nes_cart_prg(c, 0x8000) == 20 && nes_cart_prg(c, 0xE000) == 23);
    nes_cart_write(c, 0x8000, 0xFF);        /* bank 5's byte there is 20: 0xFF & 20 = 20 */
    CHECK(nes_cart_prg(c, 0x8000) == (20 % 8) * 4); /* bank 20 % 8 = 4 */
    nes_cart_chr_write(0x1000, 0x77, c);
    CHECK(nes_cart_chr_read(0x1000, c) == 0x77);
    eject(c);

    c = insert(34, 4, 8, 0);                /* 64 KB PRG, 64 KB CHR: NINA-001 */
    CHECK(nes_cart_prg_ram_mapped(c));
    CHECK(nes_cart_prg(c, 0x8000) == 0 && nes_cart_chr_read(0x1000, c) == 4);
    nes_cart_write(c, 0x7FFD, 1);
    CHECK(nes_cart_prg(c, 0x8000) == 4 && nes_cart_prg(c, 0xE000) == 7);
    nes_cart_write(c, 0x7FFE, 3);           /* 4 KB bank 3 = 1 KB banks 12-15 */
    nes_cart_write(c, 0x7FFF, 0x0F);        /* bank 15: 1 KB 60-63 */
    CHECK(nes_cart_chr_read(0x0000, c) == 12 && nes_cart_chr_read(0x0C00, c) == 15);
    CHECK(nes_cart_chr_read(0x1000, c) == 60);
    CHECK(nes_cart_read(c, 0x7FFE, 0) == 3);    /* the RAM kept the value */
    nes_cart_write(c, 0x8000, 0);               /* no register up there */
    CHECK(nes_cart_prg(c, 0x8000) == 4);
    nes_cart_write(c, 0x6000, 0x42);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x42);
    eject(c);
}

/* 18: Jaleco SS88006, every register a nibble. */
static void ss_write(NesCart *c, uint16_t addr, uint8_t val) {
    nes_cart_write(c, addr, val & 0x0Fu);
    nes_cart_write(c, (uint16_t)(addr + 1u), val >> 4);
}

static void test_ss88006(void) {
    NesCart *c = insert(18, 16, 32, 0);      /* 256 KB PRG, 256 KB CHR */
    CHECK(nes_cart_prg(c, 0xE000) == 31 && nes_cart_prg(c, 0xC000) == 30);
    ss_write(c, 0x8000, 0x13);
    ss_write(c, 0x8002, 0x07);
    nes_cart_write(c, 0x9000, 0x05);
    CHECK(nes_cart_prg(c, 0x8000) == 0x13 && nes_cart_prg(c, 0xA000) == 7);
    CHECK(nes_cart_prg(c, 0xC000) == 5 && nes_cart_prg(c, 0xE000) == 31);

    /* CHR: $A000/$A002 banks 0/1 ... $D002 bank 7, 8 bits each */
    ss_write(c, 0xA000, 0xC3);
    ss_write(c, 0xD002, 0x2A);
    CHECK(nes_cart_chr_read(0x0000, c) == 0xC3 && nes_cart_chr_read(0x1C00, c) == 0x2A);

    nes_cart_write(c, 0xF002, 0);  CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    nes_cart_write(c, 0xF002, 1);  CHECK(ppu.mirror == RP2C02_MIRROR_VERTICAL);
    nes_cart_write(c, 0xF002, 3);  CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_B);

    /* PRG-RAM: off, on, then write-protected */
    CHECK(!nes_cart_prg_ram_mapped(c));
    nes_cart_write(c, 0x9002, 3);
    nes_cart_write(c, 0x6000, 0x5A);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x5A);
    nes_cart_write(c, 0x9002, 1);
    nes_cart_write(c, 0x6000, 0x11);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x5A);

    /* IRQ: reload $1234; a 4-bit counter counts only its low nibble */
    CHECK(nes_cart_ticks(c));
    for (unsigned i = 0; i < 4; i++) nes_cart_write(c, (uint16_t)(0xE000u + i), (uint8_t)(4 - i));
    nes_cart_write(c, 0xF000, 0);            /* counter = $1234 */
    nes_cart_write(c, 0xF001, 0x09);         /* count, 4 bits */
    irq_calls = 0;
    for (int i = 0; i < 3; i++) nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_tick(c);                        /* $1234 -> $1230 */
    CHECK(c->irq && c->m.board.irq_counter == 0x1230);
    nes_cart_tick(c);                        /* wraps within the nibble: $123F */
    CHECK(c->m.board.irq_counter == 0x123F);
    nes_cart_write(c, 0xF001, 0x00);         /* stop, acknowledge */
    CHECK(!c->irq);
    nes_cart_tick(c);
    CHECK(c->m.board.irq_counter == 0x123F);
    /* 16 bits: counts the whole value down */
    nes_cart_write(c, 0xF000, 0);
    nes_cart_write(c, 0xF001, 0x01);
    for (int i = 0; i < 0x1233; i++) nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_tick(c);
    CHECK(c->irq && c->m.board.irq_counter == 0);
    nes_cart_write(c, 0xF000, 0);            /* reload acknowledges */
    CHECK(!c->irq && c->m.board.irq_counter == 0x1234);
    eject(c);
}

/* An image with a 512-byte trainer filled with `fill`, its first bytes
 * `head` */
static NesCart *insert_trainer(unsigned mapper, unsigned prg16, unsigned chr8,
                               const uint8_t *head, size_t head_len) {
    size_t len;
    uint8_t *d = image(mapper, prg16, chr8, 0x04, &len);
    uint8_t *t = malloc(len + 512);
    memcpy(t, d, 16);
    memset(t + 16, 0xEA, 512);
    memcpy(t + 16, head, head_len);
    memcpy(t + 16 + 512, d + 16, len - 16);
    NesCart *c = calloc(1, sizeof(*c));
    c->ppu = &ppu;
    c->irq_changed = on_irq;
    CHECK(nes_cart_load_mem(c, t, len + 512, "trainer"));
    free(t); free(d);
    nes_cart_reset(c);
    return c;
}

static void test_load_fixups(void) {
    /* Famicom Wars [!]: the header claims 16 x 8 KB CHR, the file has 8;
     * the stated PRG ends in vectors, so the CHR count is the wrong one */
    size_t len;
    uint8_t *d = image(10, 8, 8, 0, &len);
    d[5] = 16;
    memset(d + 16 + 8 * 0x4000 - 6, 0x80, 6);
    NesCart c = {0};
    c.ppu = &ppu;
    CHECK(nes_cart_load_mem(&c, d, len, "short CHR"));
    CHECK(c.info.prg_banks == 8 && c.info.chr_banks == 8);
    nes_cart_free(&c);
    free(d);
    /* no vectors there: the PRG count is the wrong one (as before) */
    d = image(2, 4, 1, 0, &len);
    d[4] = 8;
    memset(&c, 0, sizeof c);
    CHECK(nes_cart_load_mem(&c, d, len, "short PRG"));
    CHECK(c.info.prg_banks == 4 && c.info.chr_banks == 1);
    nes_cart_free(&c);
    free(d);
}

static void test_ffe(void) {
    /* 6: ..PP PPCC, bank 7 at $C000, 32 KB CHR RAM */
    NesCart *c = insert(6, 16, 0, 0);
    CHECK(c->chr_is_ram && c->info.chr_banks == 4);
    CHECK(nes_cart_prg(c, 0xC000) == 14 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x8000, (5 << 2) | 2);
    CHECK(nes_cart_prg(c, 0x8000) == 10 && nes_cart_prg(c, 0xA000) == 11);
    CHECK(nes_cart_prg(c, 0xC000) == 14);
    nes_cart_chr_write(0x0000, 0xAA, c);
    nes_cart_write(c, 0x8000, 5 << 2);
    CHECK(nes_cart_chr_read(0x0000, c) == 0);
    nes_cart_write(c, 0x8000, (5 << 2) | 2);
    CHECK(nes_cart_chr_read(0x0000, c) == 0xAA);
    nes_cart_write(c, 0x42FE, 0x10); CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_B);
    nes_cart_write(c, 0x42FF, 0x10); CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    nes_cart_write(c, 0x42FF, 0x00); CHECK(ppu.mirror == RP2C02_MIRROR_VERTICAL);
    /* RAM at $5000-$5FFF */
    nes_cart_write(c, 0x5123, 0x42);
    uint8_t v;
    CHECK(nes_cart_read(c, 0x5123, 0) == 0x42 && nes_cart_peek(c, 0x5123, &v) && v == 0x42);
    /* IRQ: counts CPU cycles up, fires and stops at the wrap */
    nes_cart_write(c, 0x4502, 0xFE);
    nes_cart_write(c, 0x4503, 0xFF);
    nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_tick(c);
    CHECK(c->irq && !c->m.board.irq_enabled);
    nes_cart_write(c, 0x4501, 0);
    CHECK(!c->irq);
    /* $4500 bit 3: PPU A12 rises instead */
    nes_cart_write(c, 0x4500, 0x08);
    nes_cart_write(c, 0x4502, 0xFF);
    nes_cart_write(c, 0x4503, 0xFF);
    nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_scanline(c);
    CHECK(c->irq);
    eject(c);

    /* 8: ..PP ..CC: 32 KB PRG, 8 KB CHR */
    c = insert(8, 8, 4, 0);
    nes_cart_write(c, 0x8000, 0x21);
    CHECK(nes_cart_prg(c, 0x8000) == 8 && nes_cart_chr_read(0x0000, c) == 8);
    eject(c);

    /* 17: the last 32 KB at power-on; $4504-$4507, $4510-$4517 */
    c = insert(17, 8, 16, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 12 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x4504, 3);
    nes_cart_write(c, 0x4513, 0x21);
    CHECK(nes_cart_prg(c, 0x8000) == 3 && nes_cart_chr_read(0x0C00, c) == 0x21);
    eject(c);

    /* Trainers: at $7000, put back by a reset; where reset starts them */
    static const uint8_t init[] = { 0xA9, 0x28 };            /* LDA #$28 ... */
    static const uint8_t table[] = { 0x4C, 0xE2, 0x70, 0x4C, 0x18, 0x70 };
    c = insert_trainer(6, 16, 0, init, sizeof init);
    CHECK(c->has_trainer && c->boot_pc == 0x7003);
    CHECK(c->prg_ram[0x1000] == 0xA9 && c->prg_ram[0x11FF] == 0xEA);
    memset(c->prg_ram, 0, sizeof c->prg_ram);            /* a battery save */
    nes_cart_reset(c);
    CHECK(c->prg_ram[0x1000] == 0xA9 && nes_cart_prg(c, 0xE000) == 15);
    eject(c);
    c = insert_trainer(17, 8, 16, init, sizeof init);
    CHECK(c->boot_pc == 0x7000);
    eject(c);
    c = insert_trainer(17, 8, 16, table, sizeof table);
    CHECK(c->boot_pc == 0x7003);
    eject(c);
    c = insert_trainer(2, 8, 0, init, sizeof init);           /* loaded, not run */
    CHECK(c->has_trainer && c->boot_pc == 0 && c->prg_ram[0x1000] == 0xA9);
    eject(c);
}

static void mmc3_reg(NesCart *c, uint8_t sel, uint8_t val) {
    nes_cart_write(c, 0x8000, sel);
    nes_cart_write(c, 0x8001, val);
}

static void test_mmc4_mmc3_variants(void) {
    /* 10 MMC4: 16 KB at $8000, the last 16 KB fixed, PRG-RAM */
    NesCart *c = insert(10, 8, 8, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 0 && nes_cart_prg(c, 0xC000) == 14);
    nes_cart_write(c, 0xA000, 3);
    CHECK(nes_cart_prg(c, 0x8000) == 6 && nes_cart_prg(c, 0xA000) == 7);
    CHECK(nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x6000, 0x5A);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x5A);
    eject(c);

    /* 12: $4100 bit 0 is CHR A18 for PPU $0000-$0FFF, bit 1 for $1000 */
    c = insert(12, 8, 64, 0);
    mmc3_reg(c, 0, 2);
    mmc3_reg(c, 2, 5);
    nes_cart_write(c, 0x4100, 1);
    CHECK(c->chr_off[0] == (256u + 2u) * 0x400u && c->chr_off[4] == 5u * 0x400u);
    nes_cart_write(c, 0x4100, 2);
    CHECK(c->chr_off[0] == 2u * 0x400u && c->chr_off[4] == (256u + 5u) * 0x400u);
    mmc3_reg(c, 0x80, 2);                 /* inverted: R2 at $0000 */
    nes_cart_write(c, 0x4100, 1);
    CHECK(c->chr_off[0] == (256u + 5u) * 0x400u);
    /* MMC3A: a counter of 0 reloading 0 raises no IRQ (only the reload
     * from $C001 does) */
    nes_cart_write(c, 0xC000, 0);
    nes_cart_write(c, 0xC001, 0);
    nes_cart_write(c, 0xE001, 0);
    nes_cart_scanline(c);
    CHECK(c->irq);
    nes_cart_write(c, 0xE000, 0);
    nes_cart_write(c, 0xE001, 0);
    nes_cart_scanline(c);
    CHECK(!c->irq);
    eject(c);
    c = insert(4, 8, 8, 0);               /* MMC3B/C: it does */
    nes_cart_write(c, 0xC000, 0);
    nes_cart_write(c, 0xC001, 0);
    nes_cart_write(c, 0xE001, 0);
    nes_cart_scanline(c);
    nes_cart_write(c, 0xE000, 0);
    nes_cart_write(c, 0xE001, 0);
    nes_cart_scanline(c);
    CHECK(c->irq);
    eject(c);

    /* 14: VRC2 registers at power-on, MMC3's with $A131 bit 1 */
    c = insert(14, 16, 64, 0);
    CHECK(nes_cart_prg(c, 0xA000) == 1 && nes_cart_prg(c, 0xC000) == 30);
    nes_cart_write(c, 0x8000, 5);
    nes_cart_write(c, 0xB000, 3);
    nes_cart_write(c, 0xB001, 1);
    nes_cart_write(c, 0xE002, 9);
    CHECK(nes_cart_prg(c, 0x8000) == 5 && nes_cart_chr_read(0x0000, c) == 0x13);
    CHECK(nes_cart_chr_read(0x1C00, c) == 9);
    nes_cart_write(c, 0x9000, 1);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    nes_cart_write(c, 0xA131, 0x0A);      /* MMC3, R0-R1 + 256 */
    mmc3_reg(c, 6, 4);
    mmc3_reg(c, 0, 2);
    CHECK(nes_cart_prg(c, 0x8000) == 4 && c->chr_off[0] == (256u + 2u) * 0x400u);
    eject(c);

    /* 37: the outer register at $6000 picks the game's block */
    c = insert(37, 16, 32, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 0 && nes_cart_prg(c, 0xE000) == 7);
    nes_cart_write(c, 0x6000, 3);
    CHECK(nes_cart_prg(c, 0x8000) == 8 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x6000, 4);
    CHECK(nes_cart_prg(c, 0x8000) == 16 && nes_cart_prg(c, 0xE000) == 31);
    mmc3_reg(c, 0, 2);
    CHECK(c->chr_off[0] == (128u + 2u) * 0x400u);
    nes_cart_write(c, 0x6000, 7);
    CHECK(nes_cart_prg(c, 0x8000) == 24);
    eject(c);
}

static void test_vrc_variants(void) {
    /* 21: VRC4a (A1 A2) and VRC4c (A6 A7) */
    NesCart *c = insert(21, 16, 32, 0);
    nes_cart_write(c, 0x8000, 3);
    nes_cart_write(c, 0xB000, 5);
    nes_cart_write(c, 0xB002, 1);         /* A1: high nibble */
    nes_cart_write(c, 0xB004, 7);         /* A2: bank 1 */
    CHECK(nes_cart_prg(c, 0x8000) == 3);
    CHECK(nes_cart_chr_read(0x0000, c) == 0x15 && nes_cart_chr_read(0x0400, c) == 7);
    nes_cart_write(c, 0xB040, 0);         /* A6: VRC4c's high nibble */
    CHECK(nes_cart_chr_read(0x0000, c) == 5);
    nes_cart_write(c, 0x9004, 2);         /* PRG swap */
    CHECK(nes_cart_prg(c, 0xC000) == 3 && nes_cart_prg(c, 0x8000) == 30);
    eject(c);

    /* 22: VRC2a (A1 A0), CHR banks shifted right, no IRQ */
    c = insert(22, 8, 16, 0);
    nes_cart_write(c, 0xB000, 6);
    nes_cart_write(c, 0xB001, 8);         /* A0: bank 1 */
    CHECK(nes_cart_chr_read(0x0000, c) == 3 && nes_cart_chr_read(0x0400, c) == 4);
    nes_cart_write(c, 0x9000, 1);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL && !nes_cart_ticks(c));
    eject(c);

    /* 25: VRC4b (A1 A0) and VRC4d (A3 A2) */
    c = insert(25, 8, 16, 0);
    nes_cart_write(c, 0xB001, 9);         /* A0: bank 1 */
    nes_cart_write(c, 0xB000, 2);
    nes_cart_write(c, 0xB002, 1);         /* A1: high nibble */
    CHECK(nes_cart_chr_read(0x0400, c) == 9 && nes_cart_chr_read(0x0000, c) == 0x12);
    nes_cart_write(c, 0xB008, 0);         /* A3: VRC4d's high nibble */
    nes_cart_write(c, 0xB004, 4);         /* A2: VRC4d's bank 1 */
    CHECK(nes_cart_chr_read(0x0000, c) == 2 && nes_cart_chr_read(0x0400, c) == 4);
    eject(c);

    /* 27: VRC4 clone, the IRQ counter clocked by scanlines */
    c = insert(27, 8, 16, 0);
    CHECK(nes_cart_wants_scanline(c) && !nes_cart_ticks(c));
    nes_cart_write(c, 0xF000, 0x0E);
    nes_cart_write(c, 0xF001, 0x0F);
    nes_cart_write(c, 0xF002, 2);
    nes_cart_scanline(c);
    CHECK(!c->irq);
    nes_cart_scanline(c);
    CHECK(c->irq);
    nes_cart_write(c, 0xF003, 0);
    CHECK(!c->irq);
    eject(c);
}

static void test_discrete_boards(void) {
    /* 13 CPROM: 16 KB CHR RAM, $1000 switched (bus conflicts) */
    NesCart *c = insert(13, 2, 0, 0);
    CHECK(c->info.chr_banks == 2);
    nes_cart_chr_write(0x0000, 0x11, c);
    nes_cart_write(c, 0xE000, 1);         /* ROM byte 3: 1 & 3 */
    nes_cart_chr_write(0x1000, 0x22, c);
    CHECK(c->chr[0x1000] == 0x22);
    nes_cart_write(c, 0xE000, 2);
    CHECK(nes_cart_chr_read(0x1000, c) == 0 && nes_cart_chr_read(0x0000, c) == 0x11);
    nes_cart_write(c, 0x8000, 1);         /* ROM byte 0: 1 & 0 = page 0 */
    CHECK(nes_cart_chr_read(0x1000, c) == 0x11);
    eject(c);

    /* 15: A1-A0 the mode */
    c = insert(15, 32, 0, 0);
    nes_cart_write(c, 0x8000, 5);         /* NROM-256 */
    CHECK(nes_cart_prg(c, 0x8000) == 8 && nes_cart_prg(c, 0xC000) == 10);
    nes_cart_write(c, 0x8001, 0x42);      /* UNROM, horizontal */
    CHECK(nes_cart_prg(c, 0x8000) == 4 && nes_cart_prg(c, 0xC000) == 14);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    nes_cart_write(c, 0x8002, 0x83);      /* NROM-64: 8 KB bank 7 */
    CHECK(nes_cart_prg(c, 0x8000) == 7 && nes_cart_prg(c, 0xE000) == 7);
    nes_cart_write(c, 0x8003, 6);         /* NROM-128 */
    CHECK(nes_cart_prg(c, 0x8000) == 12 && nes_cart_prg(c, 0xC000) == 12);
    nes_cart_chr_write(0x0000, 0x33, c);
    CHECK(nes_cart_chr_read(0x0000, c) == 0x33);
    eject(c);

    /* 29: ...P PPCC, 32 KB CHR RAM, PRG-RAM */
    c = insert(29, 8, 0, 0);
    CHECK(c->info.chr_banks == 4);
    nes_cart_write(c, 0x8000, (3 << 2) | 1);
    CHECK(nes_cart_prg(c, 0x8000) == 6 && nes_cart_prg(c, 0xC000) == 14);
    CHECK(c->chr_off[0] == 0x2000);
    nes_cart_write(c, 0x6000, 0x77);
    CHECK(nes_cart_read(c, 0x6000, 0) == 0x77);
    eject(c);

    /* 30: the self-flashing one-screen board (battery + four-screen bit) */
    c = insert(30, 16, 0, 0x0A);
    CHECK(c->info.mirror == RP2C02_MIRROR_SINGLE_A && c->info.chr_banks == 4);
    nes_cart_write(c, 0x8000, 0x03);      /* flash, not the register */
    CHECK(nes_cart_prg(c, 0x8000) == 0);
    nes_cart_write(c, 0xC000, 0xC3);
    CHECK(nes_cart_prg(c, 0x8000) == 6 && nes_cart_prg(c, 0xC000) == 30);
    CHECK(c->chr_off[0] == 2u * 0x2000u && ppu.mirror == RP2C02_MIRROR_SINGLE_B);
    eject(c);
    c = insert(30, 16, 0, 0x01);          /* plain: vertical, bus conflicts */
    nes_cart_write(c, 0xE000, 0x23);      /* & $1F */
    CHECK(nes_cart_prg(c, 0x8000) == 6 && c->chr_off[0] == 0);
    CHECK(ppu.mirror == RP2C02_MIRROR_VERTICAL);
    eject(c);

    /* 31: 4 KB banks at $5000-$5007; the last 32 KB at power-on */
    c = insert(31, 8, 1, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 12 && nes_cart_prg(c, 0xF000) == 15);
    nes_cart_write(c, 0x5000, 5);
    nes_cart_write(c, 0x5FFF, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 2 && nes_cart_prg(c, 0xF000) == 0);
    CHECK(nes_cart_prg(c, 0x9000) == 12);
    eject(c);

    /* 32: Irem G-101 */
    c = insert(32, 8, 16, 0);
    nes_cart_write(c, 0x8000, 4);
    nes_cart_write(c, 0xA000, 5);
    CHECK(nes_cart_prg(c, 0x8000) == 4 && nes_cart_prg(c, 0xA000) == 5);
    CHECK(nes_cart_prg(c, 0xC000) == 14);
    nes_cart_write(c, 0x9000, 3);
    CHECK(nes_cart_prg(c, 0x8000) == 14 && nes_cart_prg(c, 0xC000) == 4);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    nes_cart_write(c, 0xB003, 0x21);
    CHECK(nes_cart_chr_read(0x0C00, c) == 0x21);
    eject(c);

    /* 36: TXC 01-22000-400 */
    c = insert(36, 8, 16, 0);
    nes_cart_write(c, 0x4102, 0x20);      /* PP = 2 */
    nes_cart_write(c, 0x4100, 0);         /* RR = PP */
    CHECK(nes_cart_prg(c, 0x8000) == 0);  /* not until $8000 */
    nes_cart_write(c, 0x8000, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 8 && ((nes_cart_read(c, 0x4100, 0) >> 4) & 3u) == 2);
    nes_cart_write(c, 0x4101, 0x10);      /* invert */
    nes_cart_write(c, 0x4100, 0);
    nes_cart_write(c, 0x8000, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 4);
    nes_cart_write(c, 0x4103, 0x10);      /* increment */
    nes_cart_write(c, 0x4100, 0);
    nes_cart_write(c, 0x8000, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 8);
    nes_cart_write(c, 0x4200, 5);
    CHECK(nes_cart_chr_read(0x0000, c) == 40);
    eject(c);

    /* 38: $7000 ....CCPP */
    c = insert(38, 8, 4, 0);
    nes_cart_write(c, 0x7000, 0x06);
    CHECK(nes_cart_prg(c, 0x8000) == 8 && nes_cart_chr_read(0x0000, c) == 8);
    eject(c);

    /* 39: 32 KB banks */
    c = insert(39, 8, 0, 0);
    nes_cart_write(c, 0x8000, 3);
    CHECK(nes_cart_prg(c, 0x8000) == 12 && nes_cart_prg(c, 0xE000) == 15);
    eject(c);

    /* 40: ROM bank 6 at $6000; the IRQ 4096 cycles after it starts */
    c = insert(40, 4, 1, 0);
    CHECK(nes_cart_read(c, 0x6000, 0) == 6 && nes_cart_prg(c, 0x8000) == 4);
    CHECK(nes_cart_prg(c, 0xA000) == 5 && nes_cart_prg(c, 0xC000) == 0);
    CHECK(nes_cart_prg(c, 0xE000) == 7);
    nes_cart_write(c, 0xE000, 2);
    CHECK(nes_cart_prg(c, 0xC000) == 2);
    nes_cart_write(c, 0xA000, 0);
    for (int i = 0; i < 4095; i++) nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_tick(c);
    CHECK(c->irq);
    nes_cart_write(c, 0x8000, 0);
    CHECK(!c->irq && c->m.board.irq_counter == 0);
    eject(c);
}

static void test_more_boards(void) {
    /* 68 Sunsoft-4: 2 KB CHR, 16 KB PRG + RAM enable, ROM nametables */
    NesCart *c = insert(68, 8, 32, 0);
    nes_cart_write(c, 0x9000, 3);
    nes_cart_write(c, 0xF000, 0x12);
    CHECK(nes_cart_chr_read(0x0800, c) == 6 && nes_cart_prg(c, 0x8000) == 4);
    CHECK(nes_cart_prg(c, 0xC000) == 14 && nes_cart_prg_ram_mapped(c));
    CHECK(nes_cart_wants_nt(c));
    nes_cart_write(c, 0xE000, 0x01);      /* CIRAM, horizontal */
    nes_cart_nt_write(0x2400, 0x5A, c);
    CHECK(ppu.vram[0x000] == 0x5A && nes_cart_nt_read(0x2000, c) == 0x5A);
    nes_cart_nt_write(0x2800, 0xA5, c);
    CHECK(ppu.vram[0x400] == 0xA5);
    nes_cart_write(c, 0xC000, 0x05);      /* bank $85 */
    nes_cart_write(c, 0xD000, 0x86);
    nes_cart_write(c, 0xE000, 0x10);      /* CHR ROM, vertical */
    CHECK(nes_cart_nt_read(0x2000, c) == 0x85 && nes_cart_nt_read(0x2400, c) == 0x86);
    CHECK(nes_cart_nt_read(0x2800, c) == 0x85);
    nes_cart_nt_write(0x2000, 0x11, c);   /* ROM */
    CHECK(ppu.vram[0x000] == 0x5A);
    nes_cart_write(c, 0xF000, 0x02);
    CHECK(!nes_cart_prg_ram_mapped(c));
    eject(c);

    /* 75 VRC1 */
    c = insert(75, 8, 16, 0);
    nes_cart_write(c, 0x8000, 3);
    nes_cart_write(c, 0xA000, 4);
    nes_cart_write(c, 0xC000, 5);
    CHECK(nes_cart_prg(c, 0x8000) == 3 && nes_cart_prg(c, 0xA000) == 4);
    CHECK(nes_cart_prg(c, 0xC000) == 5 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0xE000, 2);
    nes_cart_write(c, 0xF000, 1);
    nes_cart_write(c, 0x9000, 0x05);      /* horizontal, CHR1 bit 4 */
    CHECK(nes_cart_chr_read(0x0000, c) == 8 && nes_cart_chr_read(0x1000, c) == 68);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    eject(c);

    /* 80 Taito X1-005: registers also at $7E7x; 128 bytes of RAM at $7F00 */
    c = insert(80, 8, 16, 0);
    nes_cart_write(c, 0x7EFA, 3);
    nes_cart_write(c, 0x7E7C, 4);         /* A7 ignored */
    nes_cart_write(c, 0x7EFF, 5);
    CHECK(nes_cart_prg(c, 0x8000) == 3 && nes_cart_prg(c, 0xA000) == 4);
    CHECK(nes_cart_prg(c, 0xC000) == 5 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x7EF0, 0x07);      /* 2 KB: bit 0 ignored */
    nes_cart_write(c, 0x7EF5, 0x21);
    CHECK(nes_cart_chr_read(0x0400, c) == 7 && nes_cart_chr_read(0x1C00, c) == 0x21);
    nes_cart_write(c, 0x7EF6, 1);
    CHECK(ppu.mirror == RP2C02_MIRROR_HORIZONTAL);
    nes_cart_write(c, 0x7F05, 0x42);      /* RAM disabled */
    CHECK(nes_cart_read(c, 0x7F05, 0xEE) == 0xEE);
    nes_cart_write(c, 0x7EF8, 0xA3);
    nes_cart_write(c, 0x7F05, 0x42);
    CHECK(nes_cart_read(c, 0x7F85, 0) == 0x42 && c->prg_ram[5] == 0x42);
    eject(c);

    /* 82 Taito X1-017: PRG in bits 5-2, CHR halves swap, three RAM areas */
    c = insert(82, 8, 16, 0);
    nes_cart_write(c, 0x7EFA, 3 << 2);
    nes_cart_write(c, 0x7EFC, 5 << 2);
    CHECK(nes_cart_prg(c, 0x8000) == 3 && nes_cart_prg(c, 0xC000) == 5);
    nes_cart_write(c, 0x7EF0, 0x08);
    nes_cart_write(c, 0x7EF2, 0x31);
    CHECK(nes_cart_chr_read(0x0000, c) == 8 && nes_cart_chr_read(0x1000, c) == 0x31);
    nes_cart_write(c, 0x7EF6, 2);         /* swap halves, vertical */
    CHECK(nes_cart_chr_read(0x1000, c) == 8 && nes_cart_chr_read(0x0000, c) == 0x31);
    CHECK(ppu.mirror == RP2C02_MIRROR_VERTICAL);
    nes_cart_write(c, 0x7EF8, 0x69);
    nes_cart_write(c, 0x6000, 1);
    nes_cart_write(c, 0x6800, 2);
    CHECK(nes_cart_read(c, 0x6000, 0xEE) == 0xEE && nes_cart_read(c, 0x6800, 0) == 2);
    nes_cart_write(c, 0x7EF7, 0xCA);
    nes_cart_write(c, 0x6000, 1);
    CHECK(nes_cart_read(c, 0x6000, 0) == 1 && nes_cart_read(c, 0x7400, 0xEE) == 0xEE);
    eject(c);

    /* 88: the 1 KB banks in the second 64 KB of CHR */
    c = insert(88, 8, 16, 0);
    nes_cart_write(c, 0x8000, 0);
    nes_cart_write(c, 0x8001, 0x44);
    nes_cart_write(c, 0x8000, 2);
    nes_cart_write(c, 0x8001, 0x05);
    CHECK(nes_cart_chr_read(0x0000, c) == 4 && nes_cart_chr_read(0x1000, c) == 0x45);
    eject(c);

    /* 118 TxSROM: CHR bank bit 7 is the nametable's CIRAM page */
    c = insert(118, 8, 16, 0);
    CHECK(nes_cart_wants_nt(c));
    mmc3_reg(c, 0, 0x80);
    mmc3_reg(c, 1, 0x00);
    nes_cart_nt_write(0x2400, 0x12, c);
    nes_cart_nt_write(0x2800, 0x34, c);
    CHECK(ppu.vram[0x400] == 0x12 && ppu.vram[0x000] == 0x34);
    mmc3_reg(c, 0x82, 0x80);              /* inverted: R2 for $2000 */
    CHECK(nes_cart_nt_read(0x2000, c) == 0x12 && nes_cart_nt_read(0x2400, c) == 0x34);
    eject(c);

    /* 163: PRG bank 3 at power-on; the F latch; auto CHR switching */
    c = insert(163, 32, 0, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 12);
    nes_cart_write(c, 0x5000, 0x04);      /* A clear: |3 */
    CHECK(nes_cart_prg(c, 0x8000) == 28);
    nes_cart_write(c, 0x5300, 0x04);
    CHECK(nes_cart_prg(c, 0x8000) == 16);
    nes_cart_write(c, 0x5301, 0x05);      /* swap D0/D1 on $5000-$5200 */
    nes_cart_write(c, 0x5000, 0x01);
    CHECK(nes_cart_prg(c, 0x8000) == 8);
    nes_cart_write(c, 0x5300, 0x04);
    nes_cart_write(c, 0x5200, 0x01);
    nes_cart_write(c, 0x5000, 0x00);
    CHECK(nes_cart_prg(c, 0x8000) == 0);  /* 16 x 32 KB wraps in 512 KB */
    nes_cart_write(c, 0x5100, 0x04);      /* F = 1 */
    CHECK(!(nes_cart_read(c, 0x5500, 0) & 4u));
    nes_cart_write(c, 0x5101, 0x01);      /* flip */
    CHECK(nes_cart_read(c, 0x5100, 0) & 4u);
    nes_cart_chr_write(0x0010, 0x0A, c);
    nes_cart_chr_write(0x1010, 0x0B, c);
    nes_cart_write(c, 0x5000, 0x80);
    nes_cart_nt_read(0x2000, c);          /* top half: left table */
    CHECK(nes_cart_chr_read(0x1010, c) == 0x0A);
    nes_cart_nt_read(0x2200, c);          /* bottom half: right table */
    nes_cart_nt_read(0x23C0, c);          /* (the attribute fetch doesn't latch) */
    CHECK(nes_cart_chr_read(0x0010, c) == 0x0B);
    nes_cart_write(c, 0x5000, 0x00);
    CHECK(nes_cart_chr_read(0x0010, c) == 0x0A);
    eject(c);
}

/* 159's X24C01, through $800D bits 5 (clock) and 6 (data) and bit 4 of
 * $6000-$7FFF */
static void ee_lines(NesCart *c, unsigned scl, unsigned sda) {
    nes_cart_write(c, 0x800D, (uint8_t)((scl << 5) | (sda << 6)));
}
static unsigned ee_out(NesCart *c) { return (nes_cart_read(c, 0x6000, 0) >> 4) & 1u; }
static void ee_start(NesCart *c) { ee_lines(c, 0, 1); ee_lines(c, 1, 1); ee_lines(c, 1, 0); ee_lines(c, 0, 0); }
static void ee_stop(NesCart *c)  { ee_lines(c, 0, 0); ee_lines(c, 1, 0); ee_lines(c, 1, 1); }
static unsigned ee_bit(NesCart *c, unsigned sda) {   /* returns what was sampled */
    ee_lines(c, 0, sda);
    ee_lines(c, 1, sda);
    unsigned b = ee_out(c);
    ee_lines(c, 0, sda);
    return b;
}
static unsigned ee_byte_out(NesCart *c, uint8_t v) {  /* returns the acknowledge */
    for (int i = 0; i < 8; i++) ee_bit(c, (v >> i) & 1u);
    return ee_bit(c, 1);
}

static void test_last_boards(void) {
    /* 72 JF-17: latches on bits 7 (PRG) and 6 (CHR); bus conflicts */
    NesCart *c = insert(72, 8, 16, 0);
    c->prg[0x1E000] = 0xFF;
    nes_cart_write(c, 0xE000, 0x83);
    CHECK(nes_cart_prg(c, 0x8000) == 6 && nes_cart_prg(c, 0xC000) == 14);
    nes_cart_write(c, 0xE000, 0x45);
    CHECK(nes_cart_chr_read(0x0000, c) == 40 && nes_cart_prg(c, 0x8000) == 6);
    eject(c);

    /* 77: 32 KB PRG, 2 KB CHR ROM at $0000, RAM above */
    c = insert(77, 4, 4, 0);
    c->prg[0] = 0xFF;
    nes_cart_write(c, 0x8000, 0x31);
    CHECK(nes_cart_prg(c, 0x8000) == 4);
    CHECK(nes_cart_chr_read(0x0000, c) == 6 && nes_cart_chr_read(0x0400, c) == 7);
    nes_cart_chr_write(0x0800, 0x77, c);
    nes_cart_chr_write(0x1FFF, 0x66, c);
    nes_cart_chr_write(0x0000, 0x55, c);  /* ROM */
    CHECK(nes_cart_chr_read(0x0800, c) == 0x77 && nes_cart_chr_read(0x1FFF, c) == 0x66);
    CHECK(nes_cart_chr_read(0x0000, c) == 6);
    eject(c);

    /* 89, 93, 152: Sunsoft-2 latches */
    c = insert(89, 8, 16, 0);
    c->prg[0x1E000] = 0xFF;
    nes_cart_write(c, 0xE000, 0x9D);
    CHECK(nes_cart_prg(c, 0x8000) == 2 && nes_cart_chr_read(0x0000, c) == 104);
    CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_B);
    eject(c);
    c = insert(93, 8, 0, 0);
    c->prg[0x1E000] = 0xFF;
    nes_cart_write(c, 0xE000, 0x31);
    CHECK(nes_cart_prg(c, 0x8000) == 6 && nes_cart_prg(c, 0xC000) == 14);
    eject(c);
    c = insert(152, 8, 16, 0);
    nes_cart_write(c, 0x8000, 0xA3);      /* no bus conflicts */
    CHECK(nes_cart_prg(c, 0x8000) == 4 && nes_cart_chr_read(0x0000, c) == 24);
    CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_B);
    nes_cart_write(c, 0x8000, 0x00);
    CHECK(ppu.mirror == RP2C02_MIRROR_SINGLE_A);
    eject(c);

    /* 140 JF-11: ..PP CCCC at $6000-$7FFF */
    c = insert(140, 8, 16, 0);
    nes_cart_write(c, 0x6000, 0x25);
    CHECK(nes_cart_prg(c, 0x8000) == 8 && nes_cart_chr_read(0x0000, c) == 40);
    eject(c);

    /* 76: R2-R5 are 2 KB CHR banks */
    c = insert(76, 8, 16, 0);
    nes_cart_write(c, 0x8000, 2);
    nes_cart_write(c, 0x8001, 5);
    nes_cart_write(c, 0x8000, 5);
    nes_cart_write(c, 0x8001, 7);
    CHECK(nes_cart_chr_read(0x0000, c) == 10 && nes_cart_chr_read(0x0400, c) == 11);
    CHECK(nes_cart_chr_read(0x1800, c) == 14 && nes_cart_chr_read(0x1C00, c) == 15);
    eject(c);

    /* 47: MMC3 with a 128 KB / 128 KB outer bank at $6000 */
    c = insert(47, 16, 32, 0);
    CHECK(nes_cart_prg(c, 0xE000) == 15);
    mmc3_reg(c, 2, 5);
    nes_cart_write(c, 0x6000, 1);
    CHECK(nes_cart_prg(c, 0xE000) == 31 && nes_cart_chr_read(0x1000, c) == 133);
    eject(c);

    /* 159: write a byte to the EEPROM, read it back */
    c = insert(159, 8, 16, 0);
    CHECK(c->info.has_battery && ee_out(c) == 1);
    ee_start(c);
    CHECK(ee_byte_out(c, 3 << 0 | 0x00) == 0);        /* address 3, write */
    CHECK(ee_byte_out(c, 0x5A) == 0);
    CHECK(ee_byte_out(c, 0xC3) == 0);                 /* address 4 */
    ee_stop(c);
    CHECK(c->prg_ram[3] == 0x5A && c->prg_ram[4] == 0xC3);
    ee_start(c);
    CHECK(ee_byte_out(c, 3 | 0x80) == 0);             /* address 3, read */
    uint8_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint8_t)(ee_bit(c, 1) << i);
    ee_bit(c, 0);                                     /* acknowledge: more */
    uint8_t w = 0;
    for (int i = 0; i < 8; i++) w |= (uint8_t)(ee_bit(c, 1) << i);
    ee_bit(c, 1);
    ee_stop(c);
    CHECK(v == 0x5A && w == 0xC3);
    eject(c);

    /* 105 NWC: 32 KB banks of the first chip until the timer's reset is
     * toggled, then MMC1 on the second; the timer's IRQ */
    c = insert(105, 16, 0, 0);
    CHECK(nes_cart_prg(c, 0x8000) == 0 && nes_cart_ticks(c));
    mmc1_load(c, 0xA000, 0x00);
    mmc1_load(c, 0xA000, 0x10);
    CHECK(c->m.mmc1x.init == 2);
    mmc1_load(c, 0xA000, 0x02);           /* first chip, bank 1; timer runs */
    CHECK(nes_cart_prg(c, 0x8000) == 4 && nes_cart_prg(c, 0xE000) == 7);
    c->m.mmc1x.counter = 0x20000000u - 2u;
    nes_cart_tick(c);
    CHECK(!c->irq);
    nes_cart_tick(c);
    CHECK(c->irq);
    mmc1_load(c, 0xA000, 0x18);           /* second chip; timer held */
    CHECK(!c->irq && c->m.mmc1x.counter == 0);
    mmc1_load(c, 0xE000, 0x03);
    CHECK(nes_cart_prg(c, 0x8000) == 22 && nes_cart_prg(c, 0xC000) == 30);
    eject(c);
}

/* 111 GTROM: 32 KB pages, two CHR RAM banks, two pages of nametable RAM
 * covering $2000-$3EFF, and the self-programmed flash */
static void flash_cmd(NesCart *c, uint8_t cmd) {
    nes_cart_write(c, 0xD555, 0xAA);
    nes_cart_write(c, 0xAAAA, 0x55);
    nes_cart_write(c, 0xD555, cmd);
}

static void test_gtrom(void) {
    NesCart *c = insert(111, 32, 0, 0);
    CHECK(c->prg_flash && !c->flash_dirty && nes_cart_wants_nt(c));
    nes_cart_write(c, 0x5000, 0x03);
    CHECK(nes_cart_prg(c, 0x8000) == 12 && nes_cart_prg(c, 0xE000) == 15);
    nes_cart_write(c, 0x7FFF, 0x05);          /* the $7000 mirror */
    CHECK(nes_cart_prg(c, 0x8000) == 20);
    nes_cart_chr_write(0x0010, 0x11, c);
    nes_cart_write(c, 0x5000, 0x10);
    nes_cart_chr_write(0x0010, 0x22, c);
    CHECK(nes_cart_chr_read(0x0010, c) == 0x22);
    nes_cart_write(c, 0x5000, 0x00);
    CHECK(nes_cart_chr_read(0x0010, c) == 0x11);
    /* four screens and the bonus RAM, in two pages */
    for (unsigned i = 0; i < 4; i++) nes_cart_nt_write((uint16_t)(0x2000 + i * 0x400), (uint8_t)i, c);
    nes_cart_nt_write(0x3000, 0x5A, c);
    CHECK(nes_cart_nt_read(0x2C00, c) == 3 && nes_cart_nt_read(0x2400, c) == 1);
    CHECK(nes_cart_nt_read(0x3000, c) == 0x5A && nes_cart_nt_read(0x2000, c) == 0);
    nes_cart_write(c, 0x5000, 0x20);
    nes_cart_nt_write(0x2000, 0x77, c);
    CHECK(nes_cart_nt_read(0x3000, c) != 0x5A && nes_cart_nt_read(0x2000, c) == 0x77);
    nes_cart_write(c, 0x5000, 0x00);
    CHECK(nes_cart_nt_read(0x2000, c) == 0 && nes_cart_chr_read(0x0010, c) == 0x11);
    /* flash: program only clears bits; a sector erase; the ID */
    nes_cart_write(c, 0x5000, 0x02);          /* page 2: chip $10000 */
    flash_cmd(c, 0xA0);
    nes_cart_write(c, 0x9234, 0x5A);
    CHECK(c->prg[0x11234] == (0x08 & 0x5A) && c->flash_dirty);
    nes_cart_write(c, 0x9234, 0x00);          /* not a command: ignored */
    CHECK(c->prg[0x11234] == 0x08);
    flash_cmd(c, 0x80);                       /* sector erase: AA 55 at the */
    nes_cart_write(c, 0xD555, 0xAA);          /* command addresses, $30 at */
    nes_cart_write(c, 0xAAAA, 0x55);          /* the sector */
    nes_cart_write(c, 0x9000, 0x30);
    CHECK(c->prg[0x11000] == 0xFF && c->prg[0x11FFF] == 0xFF && c->prg[0x10FFF] == 8);
    CHECK(c->prg[0x12000] == 9);
    flash_cmd(c, 0xA0);
    nes_cart_write(c, 0x9000, 0x3C);
    CHECK(c->prg[0x11000] == 0x3C);
    uint8_t first = c->prg[0];
    flash_cmd(c, 0x90);
    CHECK(c->prg[0] == 0xBF && c->prg[1] == 0xB7);
    nes_cart_write(c, 0x8000, 0xF0);
    CHECK(c->prg[0] == first && c->prg[1] == first);
    eject(c);
}

int main(void) {
    test_load();
    test_uxrom_cnrom();
    test_mmc1();
    test_mmc3();
    test_mmc5();
    test_vrc6();
    test_action53();
    test_m34();
    test_ss88006();
    test_load_fixups();
    test_ffe();
    test_mmc4_mmc3_variants();
    test_vrc_variants();
    test_discrete_boards();
    test_more_boards();
    test_last_boards();
    test_gtrom();
    test_vs_and_snapshot();
    printf("nes_cart: %u checks passed\n", checks);
    return 0;
}
