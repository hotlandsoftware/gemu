/* NES mappers 1 and 105: Nintendo MMC1 (SxROM), and NES-EVENT (Nintendo
 * World Championships 1990: MMC1 with two 128 KB PRG chips and the
 * contest's timer).
 *
 * NES-EVENT, as Disch's notes have it (NESdev wiki, mapper 105):
 *   $A000 (CHR bank 0)  ...I OAA.  I: the timer is held at 0 (and its IRQ
 *       acknowledged) while set, counts while clear; O: the second PRG
 *       chip; AA: the first chip's 32 KB bank
 *   $E000 (PRG)         ...W BBBB  W: no PRG-RAM; B the second chip's 16 KB
 *       bank, in MMC1's PRG modes (16 KB modes: its bank 0 or 7 fixed)
 * Until I has been written 0 then 1 (the game's init), the first 32 KB is
 * mapped whatever the registers say.  CHR is 8 KB of RAM, unbanked.  The
 * timer counts CPU cycles up to $20000000 + DIP switches 4-1 << 25 and
 * then raises IRQ: the game ends.  The switches are c->dip (board option
 * nwc_dips; the contest's setting, 4, is 6:15 at NTSC speed). */
#include "cart/nes_cart_internal.h"
#include <stdio.h>

static void mmc1_update(NesCart *c) {
    NesMmc1 *m = &c->m.mmc1;
    uint8_t  prg_mode = (m->ctrl >> 2) & 3;
    uint8_t  chr_mode = (m->ctrl >> 4) & 1;
    uint8_t  prg_bank =  m->prg  & 0x0F;
    uint32_t prg_size = nc_prg_size(c);
    uint32_t chr_size = nc_chr_size(c);

    switch (prg_mode) {
    case 0: case 1: {   /* 32 KB: both halves together */
        uint32_t off = ((uint32_t)(prg_bank & ~1u) * 0x4000u) % prg_size;
        nc_prg16_at(c, 0, off);
        nc_prg16_at(c, 1, off + 0x4000u);
        break;
    }
    case 2:             /* first bank fixed at $8000, $C000 switched */
        nc_prg16_at(c, 0, 0);
        nc_prg16_at(c, 1, ((uint32_t)prg_bank * 0x4000u) % prg_size);
        break;
    case 3:             /* $8000 switched, last bank fixed at $C000 */
        nc_prg16_at(c, 0, ((uint32_t)prg_bank * 0x4000u) % prg_size);
        nc_prg16_at(c, 1, prg_size - 0x4000u);
        break;
    }

    if (chr_mode == 0) {   /* 8 KB */
        uint32_t off = ((uint32_t)(m->chr0 & ~1u) * 0x1000u) % chr_size;
        nc_chr4_at(c, 0, off);
        nc_chr4_at(c, 1, off + 0x1000u);
    } else {               /* two 4 KB */
        nc_chr4_at(c, 0, ((uint32_t)m->chr0 * 0x1000u) % chr_size);
        nc_chr4_at(c, 1, ((uint32_t)m->chr1 * 0x1000u) % chr_size);
    }

    static const uint8_t mirror_map[] = {
        RP2C02_MIRROR_SINGLE_A, RP2C02_MIRROR_SINGLE_B,
        RP2C02_MIRROR_VERTICAL, RP2C02_MIRROR_HORIZONTAL
    };
    c->ppu->mirror = mirror_map[m->ctrl & 3];
}

/* 105: PRG and CHR after mmc1_update */
static void nwc_update(NesCart *c) {
    const NesMmc1 *m = &c->m.mmc1;
    nc_chr8(c, 0);
    if (c->m.mmc1x.init < 2)  { nc_prg32(c, 0); return; }
    if (!(m->chr0 & 8u))      { nc_prg32(c, (m->chr0 >> 1) & 3u); return; }
    unsigned b = m->prg & 7u;
    switch ((m->ctrl >> 2) & 3u) {
    case 0: case 1: nc_prg32(c, 4u + (b >> 1)); break;
    case 2: nc_prg16(c, 0, 8); nc_prg16(c, 1, 8u + b); break;
    default: nc_prg16(c, 0, 8u + b); nc_prg16(c, 1, 15); break;
    }
}

static void mmc1_reset(NesCart *c) {
    c->m.mmc1x = (NesMmc1x){ .mmc1 = { .ctrl = 0x0C } };   /* PRG mode 3: last bank at $C000 */
    mmc1_update(c);
    if (c->info.mapper == 105) {
        c->m.mmc1x.mmc1.chr0 = 0x10;          /* the timer held */
        nwc_update(c);
    }
}

static bool mmc1_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    NesMmc1 *m = &c->m.mmc1;
    if (val & 0x80) {          /* reset: PRG mode 3 */
        m->shift = 0;
        m->shift_count = 0;
        m->ctrl |= 0x0C;
        mmc1_update(c);
        if (c->info.mapper == 105) nwc_update(c);
        return true;
    }
    /* bit 0 shifts in from the top; the fifth write loads the register */
    m->shift = (uint8_t)((m->shift >> 1) | ((val & 1u) << 4));
    if (++m->shift_count < 5) return true;
    switch ((addr >> 13) & 3) {
    case 0: m->ctrl = m->shift; break;
    case 1: m->chr0 = m->shift; break;
    case 2: m->chr1 = m->shift; break;
    case 3: m->prg  = m->shift; break;
    }
    m->shift = 0;
    m->shift_count = 0;
    mmc1_update(c);
    if (c->info.mapper == 105) {
        NesMmc1x *x = &c->m.mmc1x;
        bool hold = (m->chr0 & 0x10u) != 0;
        if (x->init == 0 && !hold) x->init = 1;
        else if (x->init == 1 && hold) x->init = 2;
        if (hold) { x->counter = 0; nc_irq_ack(c); }
        nwc_update(c);
    }
    return true;
}

static float nwc_tick(NesCart *c) {
    NesMmc1x *x = &c->m.mmc1x;
    if (x->init == 2 && !(x->mmc1.chr0 & 0x10u) &&
        ++x->counter == 0x20000000u + ((uint32_t)(c->dip & 0x0Fu) << 25))
        nc_irq_raise(c);
    return 0.0f;
}

/* PRG register bit 4 disables the RAM */
static bool mmc1_prg_ram(const NesCart *c) { return !(c->m.mmc1.prg & 0x10); }

static void mmc1_dump(const NesCart *c, char *buf, size_t len) {
    const NesMmc1 *m = &c->m.mmc1;
    int n = snprintf(buf, len, "ctrl=%02X chr0=%02X chr1=%02X prg=%02X shift=%02X/%u\n",
                     m->ctrl, m->chr0, m->chr1, m->prg, m->shift, m->shift_count);
    if (c->info.mapper == 105 && n > 0 && (size_t)n < len)
        snprintf(buf + n, len - (size_t)n, "nwc init=%u timer=%08X of %08X\n",
                 c->m.mmc1x.init, c->m.mmc1x.counter,
                 0x20000000u + ((uint32_t)(c->dip & 0x0Fu) << 25));
}

const NesMapper nes_mapper_mmc1 = {
    1, "MMC1", .reset = mmc1_reset, .write = mmc1_write,
    .prg_ram = mmc1_prg_ram, .dump = mmc1_dump,
};

const NesMapper nes_mapper_nwc = {
    105, "NES-EVENT (NWC 1990)", .reset = mmc1_reset, .write = mmc1_write,
    .prg_ram = mmc1_prg_ram, .tick = nwc_tick, .dump = mmc1_dump,
};
