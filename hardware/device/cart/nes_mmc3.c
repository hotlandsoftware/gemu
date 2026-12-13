/* NES mappers 4 and 119: Nintendo MMC3 (TxROM), and TQROM (MMC3 with 8 KB
 * of CHR RAM beside the CHR ROM), 118 TxSROM (CHR bank bit 7 picks the
 * nametables' CIRAM page).  And boards with an MMC3 (or a clone) and a
 * register beside it (NesMmc3x):
 *   12  Rex Soft SL-5020B (Dragon Ball Z 5): $4100 (mask $E100) bit 0 is
 *       CHR A18 for PPU $0000-$0FFF, bit 1 for $1000-$1FFF; MMC3A's IRQ
 *   14  Gouder SL-1632 (Samurai Spirits): $A131 bit 1 picks MMC3 (1) or
 *       VRC2 (0) registers; bits 3, 5, 7 are CHR A18 for R0-R1, R2-R3,
 *       R4-R5 in MMC3 mode
 *   47  Nintendo's Super Spike V'Ball + World Cup: $6000-$7FFF bit 0 picks
 *       the 128 KB PRG and CHR block
 *   37  Nintendo's SMB + Tetris + World Cup: $6000-$7FFF picks the game's
 *       block: bit 2 is PRG and CHR A17; with bits 1-0 = 3 PRG A16 is set,
 *       otherwise it is the MMC3's A16 while bit 2 is set */
#include "cart/nes_cart_internal.h"
#include <stdio.h>

/* 37, 47: the PRG bank within the block the outer register picks */
static unsigned prg_outer(const NesCart *c, unsigned b) {
    if (c->info.mapper == 47) return (b & 0x0Fu) | ((c->m.mmc3x.outer & 1u) << 4);
    if (c->info.mapper != 37) return b;
    unsigned o = c->m.mmc3x.outer & 7u, q = o >> 2;
    unsigned a16 = (o & 3u) == 3u ? 1u : ((b >> 3) & q);
    return (b & 7u) | (a16 << 3) | (q << 4);
}

/* 12, 14, 37, 47: the CHR bank with the outer register's bits; reg is the
 * bank's MMC3 register order (0-7), window the PPU's 1 KB window */
static unsigned chr_outer(const NesCart *c, int reg, int window, unsigned bank) {
    uint8_t o = c->m.mmc3x.outer;
    switch (c->info.mapper) {
    case 12: return bank | (((unsigned)o >> (window >> 2) & 1u) << 8);
    case 14: {
        static const uint8_t bit[8] = { 3, 3, 3, 3, 5, 5, 7, 7 };
        return bank | (((unsigned)o >> bit[reg] & 1u) << 8);
    }
    case 37: return (bank & 0x7Fu) | ((o & 4u) << 5);
    case 47: return (bank & 0x7Fu) | ((o & 1u) << 7);
    default: return bank;
    }
}

/* 14 with its VRC2 registers */
static void sl1632_vrc2(NesCart *c) {
    NesMmc3x *x = &c->m.mmc3x;
    nc_prg8(c, 0, x->vrc_prg[0]);
    nc_prg8(c, 1, x->vrc_prg[1]);
    nc_prg8(c, 2, nc_last_8k(c) - 1u);
    nc_prg8(c, 3, nc_last_8k(c));
    if (!c->chr_is_ram)
        for (int i = 0; i < 8; i++) nc_chr1(c, i, x->vrc_chr[i]);
    nc_mirror_hv(c, x->vrc_mirror & 1u);
}

static void mmc3_update(NesCart *c) {
    NesMmc3 *m = &c->m.mmc3;
    uint32_t prg_8k = nc_prg_8k(c);
    uint32_t chr_1k = nc_chr_1k(c);
    if (c->info.mapper == 14 && !(c->m.mmc3x.outer & 2u)) { sl1632_vrc2(c); return; }

    /* PRG: four 8 KB windows; R6 at $8000 or $C000, R7 at $A000, the
     * second-to-last bank in the other, the last at $E000 */
    uint32_t r6 = (prg_outer(c, m->regs[6]) % prg_8k) * 0x2000u;
    uint32_t r7 = (prg_outer(c, m->regs[7]) % prg_8k) * 0x2000u;
    uint32_t f0 = (prg_outer(c, prg_8k - 2) % prg_8k) * 0x2000u;
    uint32_t f1 = (prg_outer(c, prg_8k - 1) % prg_8k) * 0x2000u;
    bool prg_mode = (m->bank_sel >> 6) & 1;
    c->prg_off[0] = prg_mode ? f0 : r6;
    c->prg_off[1] = r7;
    c->prg_off[2] = prg_mode ? r6 : f0;
    c->prg_off[3] = f1;

    /* CHR: R0/R1 2 KB at $0000/$0800 (bit 0 ignored), R2-R5 1 KB at
     * $1000-$1FFF; the invert bit swaps the halves. */
    if (c->chr_is_ram || chr_1k == 0) return;
    bool inv = (m->bank_sel >> 7) & 1;
    uint8_t bank[8] = {
        (uint8_t)(m->regs[0] & 0xFEu), (uint8_t)(m->regs[0] | 1u),
        (uint8_t)(m->regs[1] & 0xFEu), (uint8_t)(m->regs[1] | 1u),
        m->regs[2], m->regs[3], m->regs[4], m->regs[5],
    };
    bool tqrom = c->ops == &nes_mapper_tqrom;
    c->chr_wmask = 0;
    for (int i = 0; i < 8; i++) {
        int w = inv ? i ^ 4 : i;
        if (tqrom && (bank[i] & 0x40u)) {   /* TQROM: the CHR RAM */
            c->chr_off[w] = chr_1k * 0x400u + (bank[i] & 7u) * 0x400u;
            c->chr_wmask |= (uint8_t)(1u << w);
        } else {
            c->chr_off[w] = (chr_outer(c, i, w, bank[i]) % chr_1k) * 0x400u;
        }
    }
}

static void mmc3_reset(NesCart *c) {
    c->m.mmc3x = (NesMmc3x){0};
    c->m.mmc3x.vrc_prg[1] = 1;
    c->irq = false;
    mmc3_update(c);
}

static bool mmc3_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesMmc3x *x = &c->m.mmc3x;
    if (c->info.mapper == 12 && addr < 0x6000 && (addr & 0xE100u) == 0x4100u) {
        x->outer = val;
        mmc3_update(c);
        return true;
    }
    if ((c->info.mapper == 37 || c->info.mapper == 47) && addr >= 0x6000 && addr < 0x8000) {
        x->outer = val;
        mmc3_update(c);
        return true;
    }
    if (addr < 0x8000) return false;
    if (c->info.mapper == 14) {
        if (addr == 0xA131) { x->outer = val; mmc3_update(c); }
        if (!(x->outer & 2u)) {      /* VRC2b's registers */
            if (addr >= 0xB000 && addr <= 0xE003) {
                int i = (int)((addr - 0xB000u) >> 11) | (int)((addr >> 1) & 1u);
                x->vrc_chr[i] = (addr & 1u) ? (uint8_t)((x->vrc_chr[i] & 0x0Fu) | (val << 4))
                                            : (uint8_t)((x->vrc_chr[i] & 0xF0u) | (val & 0x0Fu));
            } else {
                switch (addr & 0xF003u) {
                case 0x8000: x->vrc_prg[0] = val; break;
                case 0xA000: x->vrc_prg[1] = val; break;
                case 0x9000: x->vrc_mirror = val; break;
                default: break;
                }
            }
            mmc3_update(c);
            return true;
        }
    }
    NesMmc3 *m = &c->m.mmc3;
    bool odd = (addr & 1) != 0;
    if (addr < 0xA000) {
        if (!odd) m->bank_sel = val;
        else    { m->regs[m->bank_sel & 7] = val; mmc3_update(c); }
    } else if (addr < 0xC000) {
        if (!odd) nc_mirror_hv(c, val & 1);
        /* $A001 PRG-RAM protect: ignored */
    } else if (addr < 0xE000) {
        if (!odd) m->irq_latch = val;
        else    { m->irq_reload = true; m->irq_counter = 0; }
    } else {
        if (!odd) { m->irq_enabled = false; nc_irq_ack(c); }
        else        m->irq_enabled = true;
    }
    return true;
}

/* Clocked by PPU A12 rising, once a scanline while rendering. */
static void mmc3_scanline(NesCart *c) {
    NesMmc3 *m = &c->m.mmc3;
    bool was = m->irq_counter != 0 || m->irq_reload;
    if (m->irq_reload || m->irq_counter == 0) {
        m->irq_counter = m->irq_latch;
        m->irq_reload  = false;
    } else {
        m->irq_counter--;
    }
    /* MMC3A (12's ASIC): no IRQ when a counter of 0 reloads 0 */
    if (m->irq_counter == 0 && m->irq_enabled && (c->info.mapper != 12 || was))
        nc_irq_raise(c);
}

static bool always(const NesCart *c) { (void)c; return true; }

/* 118 TxSROM: bit 7 of a CHR bank is CIRAM A10 for the nametables it
 * stands beside - R0 for $2000/$2400 and R1 for $2800/$2C00, or (CHR
 * inverted) R2-R5 one each.  $A000's mirroring is not wired. */
static unsigned txsrom_page(const NesCart *c, uint16_t addr) {
    const NesMmc3 *m = &c->m.mmc3;
    unsigned q = (addr >> 10) & 3u;
    uint8_t r = (m->bank_sel & 0x80u) ? m->regs[2 + q] : m->regs[q >> 1];
    return r >> 7;
}

static uint8_t txsrom_nt_read(NesCart *c, uint16_t addr) {
    return c->ppu->vram[txsrom_page(c, addr) * 0x400u + (addr & 0x3FFu)];
}

static void txsrom_nt_write(NesCart *c, uint16_t addr, uint8_t val) {
    c->ppu->vram[txsrom_page(c, addr) * 0x400u + (addr & 0x3FFu)] = val;
}

static void mmc3_dump(const NesCart *c, char *buf, size_t len) {
    const NesMmc3 *m = &c->m.mmc3;
    snprintf(buf, len, "bank_sel=%02X regs=%02X %02X %02X %02X %02X %02X %02X %02X\n"
             "irq latch=%02X counter=%02X reload=%d enabled=%d\n",
             m->bank_sel, m->regs[0], m->regs[1], m->regs[2], m->regs[3],
             m->regs[4], m->regs[5], m->regs[6], m->regs[7],
             m->irq_latch, m->irq_counter, m->irq_reload, m->irq_enabled);
}

const NesMapper nes_mapper_mmc3 = {
    4, "MMC3", .reset = mmc3_reset, .write = mmc3_write, .prg_ram = always,
    .scanline = mmc3_scanline, .dump = mmc3_dump,
};

const NesMapper nes_mapper_tqrom = {
    119, "TQROM", .reset = mmc3_reset, .write = mmc3_write, .prg_ram = always,
    .scanline = mmc3_scanline, .dump = mmc3_dump,
};

const NesMapper nes_mapper_m12 = {
    12, "MMC3 + CHR A18 (SL-5020B)", .reset = mmc3_reset, .write = mmc3_write,
    .prg_ram = always, .scanline = mmc3_scanline, .dump = mmc3_dump,
};

const NesMapper nes_mapper_m14 = {
    14, "MMC3/VRC2 (SL-1632)", .reset = mmc3_reset, .write = mmc3_write,
    .prg_ram = always, .scanline = mmc3_scanline, .dump = mmc3_dump,
};

const NesMapper nes_mapper_m37 = {
    37, "MMC3 multicart (SMB+Tetris+NWC)", .reset = mmc3_reset, .write = mmc3_write,
    .scanline = mmc3_scanline, .dump = mmc3_dump,
};

const NesMapper nes_mapper_txsrom = {
    118, "TxSROM", .reset = mmc3_reset, .write = mmc3_write, .prg_ram = always,
    .nt_read = txsrom_nt_read, .nt_write = txsrom_nt_write,
    .scanline = mmc3_scanline, .dump = mmc3_dump,
};

const NesMapper nes_mapper_m47 = {
    47, "MMC3 multicart (V'Ball+NWC)", .reset = mmc3_reset, .write = mmc3_write,
    .scanline = mmc3_scanline, .dump = mmc3_dump,
};
