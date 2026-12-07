#include "rp2c02.h"
#include "nes_pins.h"

#include <stddef.h>
#include <string.h>

#include <stdio.h>
#define PPU_LOG(...) do { if (ppu->debug) fprintf(stderr, "[PPU sl=%3d dot=%3d] ", ppu->scanline, ppu->dot), fprintf(stderr, __VA_ARGS__); } while(0)

const uint32_t rp2c02_palette_rgb[64] = {
    0xFF666666, 0xFF002A88, 0xFF1412A7, 0xFF3B00A4,
    0xFF5C007E, 0xFF6E0040, 0xFF6C0600, 0xFF561D00,
    0xFF333500, 0xFF0B4800, 0xFF005200, 0xFF004F08,
    0xFF00404D, 0xFF000000, 0xFF000000, 0xFF000000,
    0xFFADADAD, 0xFF155FD9, 0xFF4240FF, 0xFF7527FE,
    0xFFA01ACC, 0xFFB71E7B, 0xFFB53120, 0xFF994E00,
    0xFF6B6D00, 0xFF388700, 0xFF0C9300, 0xFF008F32,
    0xFF007C8D, 0xFF000000, 0xFF000000, 0xFF000000,
    0xFFFFFEFF, 0xFF64B0FF, 0xFF9290FF, 0xFFC676FF,
    0xFFF36AFF, 0xFFFE6ECC, 0xFFFE8170, 0xFFEA9E22,
    0xFFBCBE00, 0xFF88D800, 0xFF5CE430, 0xFF45E082,
    0xFF48CDDE, 0xFF4F4F4F, 0xFF000000, 0xFF000000,
    0xFFFFFEFF, 0xFFC0DFFF, 0xFFD3D2FF, 0xFFE8C8FF,
    0xFFFBC2FF, 0xFFFEC4EA, 0xFFFECCC5, 0xFFF7D8A5,
    0xFFE4E594, 0xFFCFEF96, 0xFFBDF4AB, 0xFFB3F3CC,
    0xFFB5EBF2, 0xFFB8B8B8, 0xFF000000, 0xFF000000,
};

static uint16_t nt_mirror(const Rp2c02 *ppu, uint16_t addr) {
    static const uint8_t map[5][4] = {
        {0, 0, 1, 1},
        {0, 1, 0, 1},
        {0, 0, 0, 0},
        {1, 1, 1, 1},
        {0, 1, 2, 3},
    };
    uint8_t mode = ppu->mirror < 5 ? ppu->mirror : RP2C02_MIRROR_VERTICAL;
    uint16_t nt = (addr >> 10) & 3u;
    uint16_t off = addr & 0x03FFu;
    if (mode == RP2C02_MIRROR_4SCREEN)
        return (uint16_t)(nt * 0x400u + off);
    return (uint16_t)(((map[mode][nt] & 1u) * 0x400u) + off);
}

uint16_t rp2c02_ciram_index(const Rp2c02 *ppu, uint16_t addr) { return nt_mirror(ppu, addr); }

void rp2c02_refresh_argb(Rp2c02 *ppu) {
    const uint32_t *pal = ppu->alt_palette_rgb ? ppu->alt_palette_rgb : rp2c02_palette_rgb;
    for (size_t i = 0; i < (size_t)RP2C02_WIDTH * RP2C02_HEIGHT; i++)
        ppu->pixels_argb[i] = pal[ppu->pixels[i] & 0x3Fu];
}

static uint8_t palette_index(uint8_t addr) {
    addr &= 0x1Fu;
    if ((addr & 0x13u) == 0x10u) addr &= (uint8_t)~0x10u;
    return addr;
}

static uint8_t palette_rd(const Rp2c02 *ppu, uint8_t addr) {
    uint8_t v = ppu->palette[palette_index(addr)] & 0x3Fu;
    if (ppu->ppumask & PPUMASK_GRAY) v &= 0x30u;
    return v;
}

static void palette_wr(Rp2c02 *ppu, uint8_t addr, uint8_t val) {
    ppu->palette[palette_index(addr)] = val & 0x3Fu;
}

static uint8_t cart_bus_rd(Rp2c02 *ppu, uint16_t addr);
static void    cart_bus_wr(Rp2c02 *ppu, uint16_t addr, uint8_t val);

/* Where a read of addr ($0000-$3EFF) can be taken from directly (see
 * rd_page in rp2c02.h), or NULL: ask the callbacks. */
static inline const uint8_t *direct_rd(const Rp2c02 *ppu, uint16_t addr) {
    if (!ppu->rd_gen || *ppu->rd_gen != ppu->rd_gen_ok) return NULL;
    const uint8_t *p = ppu->rd_page[addr >> 8];
    return p ? p + (addr & 0xFFu) : NULL;
}

static uint8_t ppu_bus_rd(Rp2c02 *ppu, uint16_t addr) {
    addr &= 0x3FFFu;
    if (ppu->cart_open && addr < 0x3F00u)
        return cart_bus_rd(ppu, addr);
    if (addr < 0x3F00u) {
        const uint8_t *p = direct_rd(ppu, addr);
        if (p) return *p;
    }
    if (addr < 0x2000u)
        return ppu->chr_read ? ppu->chr_read(addr, ppu->chr_ud) : 0;
    if (addr < 0x3F00u) {
        if (ppu->nt_read)
            return ppu->nt_read(addr & 0x2FFFu, ppu->nt_ud);
        return ppu->vram[nt_mirror(ppu, addr & 0x2FFFu)];
    }
    return palette_rd(ppu, (uint8_t)addr);
}

static void ppu_bus_wr(Rp2c02 *ppu, uint16_t addr, uint8_t val) {
    addr &= 0x3FFFu;
    if (ppu->cart_open && addr < 0x3F00u) {
        cart_bus_wr(ppu, addr, val);
    } else if (addr < 0x2000u) {
        if (ppu->chr_write) ppu->chr_write(addr, val, ppu->chr_ud);
    } else if (addr < 0x3F00u) {
        if (ppu->nt_write)
            ppu->nt_write(addr & 0x2FFFu, val, ppu->nt_ud);
        else
            ppu->vram[nt_mirror(ppu, addr & 0x2FFFu)] = val;
    } else {
        palette_wr(ppu, (uint8_t)addr, val);
    }
}

/* ── Accesses through a faulty cartridge connector ──────────────────────────
 * The cartridge sees the address with its open address pins high, enables
 * CHR when that has A13 low and /RD (or /WR) is connected, and drives
 * CIRAM's /CE and A10: /CE from /A13 (a wire on nearly every board), A10
 * from its mirroring of the address it sees.  CIRAM's A0-A9 and data come
 * straight from the PPU.  Whatever no chip drives reads as the address low
 * byte the multiplexed AD bus still holds; CHR and CIRAM both answering
 * fight (0 wins). */

static bool ciram_select(uint64_t open, uint16_t addr) {
    return (addr & 0x2000u) &&
           !(open & (NES_PIN_BIT(NP_CIRAM_CE) | NES_PIN_BIT(NP_PPU_A13N)));
}

/* The nametable address CIRAM gets: page bits from the cartridge. */
static uint16_t ciram_addr(uint16_t addr, uint16_t cart_addr) {
    return (uint16_t)(0x2000u | (cart_addr & 0x0C00u) | (addr & 0x03FFu));
}

static uint8_t ciram_rd(Rp2c02 *ppu, uint64_t open, uint16_t addr, uint16_t cart_addr) {
    uint16_t a = ciram_addr(addr, cart_addr);
    if (ppu->nt_read) return ppu->nt_read(a, ppu->nt_ud);
    if (open & NES_PIN_BIT(NP_CIRAM_A10)) return ppu->vram[0x400u | (addr & 0x3FFu)];   /* floats high */
    return ppu->vram[nt_mirror(ppu, a)];
}

static uint8_t cart_bus_rd(Rp2c02 *ppu, uint16_t addr) {
    uint64_t open = ppu->cart_open(ppu->cart_open_ud);
    if (!open) {
        if (addr < 0x2000u) return ppu->chr_read ? ppu->chr_read(addr, ppu->chr_ud) : 0;
        if (ppu->nt_read) return ppu->nt_read(addr & 0x2FFFu, ppu->nt_ud);
        return ppu->vram[nt_mirror(ppu, addr & 0x2FFFu)];
    }
    uint8_t floating = (uint8_t)addr, v = floating;
    uint16_t ca = (uint16_t)(addr | nes_pins_ppu_addr_open(open));
    bool chr = !nes_pins_dead(open) && !(ca & 0x2000u) &&
               !(open & NES_PIN_BIT(NP_PPU_RD)) && ppu->chr_read;
    if (chr) {
        uint8_t d = ppu->chr_read(ca & 0x1FFFu, ppu->chr_ud);
        uint8_t dopen = nes_pins_ppu_data_open(open);
        v = (uint8_t)((d & ~dopen) | (floating & dopen));
    }
    if (ciram_select(open, addr)) {
        uint8_t c = ciram_rd(ppu, open, addr, ca);
        v = chr ? (uint8_t)(v & c) : c;
    }
    return v;
}

static void cart_bus_wr(Rp2c02 *ppu, uint16_t addr, uint8_t val) {
    uint64_t open = ppu->cart_open(ppu->cart_open_ud);
    uint16_t ca = (uint16_t)(addr | nes_pins_ppu_addr_open(open));
    if (!nes_pins_dead(open) && !(ca & 0x2000u) && !(open & NES_PIN_BIT(NP_PPU_WR)) && ppu->chr_write)
        ppu->chr_write(ca & 0x1FFFu, (uint8_t)(val | nes_pins_ppu_data_open(open)), ppu->chr_ud);
    if (ciram_select(open, addr)) {
        uint16_t a = ciram_addr(addr, ca);
        if (ppu->nt_write) ppu->nt_write(a, val, ppu->nt_ud);
        else if (open & NES_PIN_BIT(NP_CIRAM_A10)) ppu->vram[0x400u | (addr & 0x3FFu)] = val;
        else ppu->vram[nt_mirror(ppu, a)] = val;
    }
}

static void incr_coarse_x(Rp2c02 *ppu);
static void incr_y(Rp2c02 *ppu);

static void increment_vram_addr(Rp2c02 *ppu) {
    if ((ppu->ppumask & (PPUMASK_SHOW_BG | PPUMASK_SHOW_SPR)) &&
        ((ppu->scanline >= 0 && ppu->scanline < 240) || ppu->scanline == ppu->lines_total - 1)) {
        incr_coarse_x(ppu);
        incr_y(ppu);
        return;
    }
    ppu->v = (uint16_t)((ppu->v + ((ppu->ppuctrl & PPUCTRL_VRAM_INC) ? 32 : 1)) & 0x7FFFu);
}

static bool rendering_enabled(const Rp2c02 *ppu);
static uint8_t oam_store(uint8_t addr, uint8_t val);

/* Rendering is on and this is a visible or pre-render line. */
static bool ppu_rendering_line(const Rp2c02 *ppu) {
    return rendering_enabled(ppu) &&
           (ppu->scanline < 240 || ppu->scanline == ppu->lines_total - 1);
}

/* What OAMDATA reads: OAM at OAMADDR, or during rendering whatever is on
 * the secondary OAM bus ($FF while it's being cleared, the byte being
 * evaluated, then the entries being fetched). */
static uint8_t oam_bus(const Rp2c02 *ppu) {
    if (!ppu_rendering_line(ppu)) return ppu->oam[ppu->oamaddr];
    int dot = ppu->dot;
    if (dot >= 1 && dot <= 64)   return 0xFF;
    if (dot >= 65 && dot <= 256) return ppu->oam[ppu->oamaddr];
    if (dot >= 257 && dot <= 320) {
        int i = (dot - 257) >> 3, b = (dot - 257) & 7;
        return ppu->oam2[i * 4 + (b > 3 ? 3 : b)];
    }
    return ppu->oam2[0];
}

uint8_t rp2c02_read(Rp2c02 *ppu, uint8_t reg) {
    uint8_t val = ppu->open_bus;

    switch (reg & 7u) {
    case 2:
        val = (uint8_t)((ppu->ppustatus & 0xE0u) | (ppu->open_bus & 0x1Fu));
        ppu->ppustatus &= (uint8_t)~PPUSTAT_VBLANK;
        ppu->nmi_pending = false;
        ppu->w = false;
        break;
    case 4:
        val = oam_bus(ppu);
        break;
    case 7: {
        uint16_t addr = ppu->v & 0x3FFFu;
        if (addr < 0x3F00u) {
            val = ppu->read_buf;
            ppu->read_buf = ppu_bus_rd(ppu, addr);
        } else {
            val = palette_rd(ppu, (uint8_t)addr);
            ppu->read_buf = ppu_bus_rd(ppu, (uint16_t)(addr - 0x1000u));
        }
        increment_vram_addr(ppu);
        break;
    }
    default:
        break;
    }

    ppu->open_bus = val;
    return val;
}

void rp2c02_write(Rp2c02 *ppu, uint8_t reg, uint8_t val) {
    ppu->open_bus = val;

    switch (reg & 7u) {
    case 0: {
        PPU_LOG("PPUCTRL  <- %02X (NMI=%d SPR_PT=%d BG_PT=%d 8x16=%d inc=%d NT=%d)\n",
                val, !!(val & PPUCTRL_NMI_EN), !!(val & PPUCTRL_SPR_PT),
                !!(val & PPUCTRL_BG_PT), !!(val & PPUCTRL_SPR_8x16),
                !!(val & PPUCTRL_VRAM_INC), val & PPUCTRL_NT_SELECT);
        bool was_nmi_en = (ppu->ppuctrl & PPUCTRL_NMI_EN) != 0;
        ppu->ppuctrl = val;
        ppu->t = (uint16_t)((ppu->t & 0xF3FFu) | ((uint16_t)(val & PPUCTRL_NT_SELECT) << 10));
        if ((ppu->ppustatus & PPUSTAT_VBLANK) && (val & PPUCTRL_NMI_EN) && !was_nmi_en)
            ppu->nmi_pending = true;
        break;
    }
    case 1: {
        bool was = (ppu->ppumask & (PPUMASK_SHOW_BG | PPUMASK_SHOW_SPR)) != 0;
        ppu->ppumask = val;
        ppu->ppumask_pending = val;
        ppu->ppumask_delay = 0;
        bool now = (ppu->ppumask & (PPUMASK_SHOW_BG | PPUMASK_SHOW_SPR)) != 0;
        if (was != now)
            PPU_LOG("PPUMASK  <- %02X (rendering %s)\n", val, now ? "ON" : "OFF");
        else
            PPU_LOG("PPUMASK  <- %02X\n", val);
        break;
    }
    case 3:
        ppu->oamaddr = val;
        break;
    case 4:
        if (ppu_rendering_line(ppu)) {
            /* No write during rendering; OAMADDR's top 6 bits are bumped. */
            ppu->oamaddr = (uint8_t)(ppu->oamaddr + 4);
        } else {
            ppu->oam[ppu->oamaddr] = oam_store(ppu->oamaddr, val);
            ppu->oamaddr++;
        }
        break;
    case 5:
        if (!ppu->w) {
            PPU_LOG("PPUSCROLL X <- %d (coarse=%d fine=%d) t=%04X\n",
                    val, val >> 3, val & 7, ppu->t);
            ppu->t = (uint16_t)((ppu->t & 0xFFE0u) | (val >> 3));
            ppu->x = val & 7u;
        } else {
            PPU_LOG("PPUSCROLL Y <- %d (coarse=%d fine=%d) t=%04X\n",
                    val, val >> 3, val & 7, ppu->t);
            ppu->t = (uint16_t)((ppu->t & 0x8C1Fu) |
                                (((uint16_t)val & 0xF8u) << 2) |
                                (((uint16_t)val & 0x07u) << 12));
        }
        ppu->w = !ppu->w;
        break;
    case 6:
        if (!ppu->w) {
            PPU_LOG("PPUADDR  hi <- %02X t=%04X\n", val, ppu->t);
            ppu->t = (uint16_t)((ppu->t & 0x00FFu) | (((uint16_t)val & 0x3Fu) << 8));
        } else {
            ppu->t = (uint16_t)((ppu->t & 0xFF00u) | val);
            ppu->v = ppu->t;
            PPU_LOG("PPUADDR  lo <- %02X v=%04X\n", val, ppu->v);
        }
        ppu->w = !ppu->w;
        break;
    case 7:
        if (ppu->scanline >= 0 && ppu->scanline < 240 &&
            (ppu->ppumask & (PPUMASK_SHOW_BG | PPUMASK_SHOW_SPR))) {
            increment_vram_addr(ppu);
            break;
        }
        ppu_bus_wr(ppu, ppu->v, val);
        increment_vram_addr(ppu);
        break;
    default:
        break;
    }
}

/* OAM byte 2 (attributes) has no bits 2-4. */
static uint8_t oam_store(uint8_t addr, uint8_t val) {
    return (addr & 3u) == 2u ? (uint8_t)(val & 0xE3u) : val;
}

/* The DMA writes through OAMDATA: 256 bytes starting at OAMADDR. */
void rp2c02_oam_dma(Rp2c02 *ppu, const uint8_t *page) {
    for (int i = 0; i < 256; i++) {
        uint8_t a = (uint8_t)(ppu->oamaddr + i);
        ppu->oam[a] = oam_store(a, page[i]);
    }
}

static bool rendering_enabled(const Rp2c02 *ppu) {
    return (ppu->ppumask & (PPUMASK_SHOW_BG | PPUMASK_SHOW_SPR)) != 0;
}

static void incr_coarse_x(Rp2c02 *ppu) {
    if ((ppu->v & 0x001Fu) == 31) {
        ppu->v &= (uint16_t)~0x001Fu;
        ppu->v ^= 0x0400u;
    } else {
        ppu->v++;
    }
}

static void incr_y(Rp2c02 *ppu) {
    if ((ppu->v & 0x7000u) != 0x7000u) {
        ppu->v += 0x1000u;
    } else {
        ppu->v &= (uint16_t)~0x7000u;
        uint16_t cy = (ppu->v >> 5) & 0x1Fu;
        if (cy == 29) {
            cy = 0;
            ppu->v ^= 0x0800u;
        } else if (cy == 31) {
            cy = 0;
        } else {
            cy++;
        }
        ppu->v = (uint16_t)((ppu->v & ~0x03E0u) | (cy << 5));
    }
}

static void copy_x_from_t(Rp2c02 *ppu) {
    ppu->v = (uint16_t)((ppu->v & ~0x041Fu) | (ppu->t & 0x041Fu));
}

static void copy_y_from_t(Rp2c02 *ppu) {
    ppu->v = (uint16_t)((ppu->v & ~0x7BE0u) | (ppu->t & 0x7BE0u));
}

static void bg_shift_tick(Rp2c02 *ppu) {
    ppu->bg_shift_lo <<= 1;
    ppu->bg_shift_hi <<= 1;
    ppu->bg_attr_lo <<= 1;
    ppu->bg_attr_hi <<= 1;
}

static void bg_shift_reload(Rp2c02 *ppu) {
    ppu->bg_shift_lo = (uint16_t)((ppu->bg_shift_lo & 0xFF00u) | ppu->pt_lo_latch);
    ppu->bg_shift_hi = (uint16_t)((ppu->bg_shift_hi & 0xFF00u) | ppu->pt_hi_latch);
    ppu->bg_attr_lo = (uint16_t)((ppu->bg_attr_lo & 0xFF00u) | (ppu->at_latch_lo ? 0x00FFu : 0));
    ppu->bg_attr_hi = (uint16_t)((ppu->bg_attr_hi & 0xFF00u) | (ppu->at_latch_hi ? 0x00FFu : 0));
}

static uint8_t fetch_attr(Rp2c02 *ppu) {
    uint16_t addr = (uint16_t)(0x23C0u |
                              (ppu->v & 0x0C00u) |
                              ((ppu->v >> 4) & 0x38u) |
                              ((ppu->v >> 2) & 0x07u));
    uint8_t attr = ppu_bus_rd(ppu, addr);
    uint8_t shift = (uint8_t)(((ppu->v >> 4) & 4u) | (ppu->v & 2u));
    return (uint8_t)((attr >> shift) & 3u);
}

static void bg_fetch(Rp2c02 *ppu, int dot) {
    switch (dot & 7) {
    case 1:
        bg_shift_reload(ppu);
        ppu->nt_latch = ppu_bus_rd(ppu, (uint16_t)(0x2000u | (ppu->v & 0x0FFFu)));
        break;
    case 3:
        ppu->at_latch = fetch_attr(ppu);
        ppu->at_latch_lo = ppu->at_latch & 1u;
        ppu->at_latch_hi = (ppu->at_latch >> 1) & 1u;
        break;
    case 5: {
        uint16_t base = (ppu->ppuctrl & PPUCTRL_BG_PT) ? 0x1000u : 0x0000u;
        uint8_t fine_y = (uint8_t)((ppu->v >> 12) & 7u);
        ppu->pt_lo_latch = ppu_bus_rd(ppu, (uint16_t)(base + ((uint16_t)ppu->nt_latch << 4) + fine_y));
        break;
    }
    case 7: {
        uint16_t base = (ppu->ppuctrl & PPUCTRL_BG_PT) ? 0x1000u : 0x0000u;
        uint8_t fine_y = (uint8_t)((ppu->v >> 12) & 7u);
        ppu->pt_hi_latch = ppu_bus_rd(ppu, (uint16_t)(base + ((uint16_t)ppu->nt_latch << 4) + fine_y + 8u));
        incr_coarse_x(ppu);
        break;
    }
    default:
        break;
    }
}

static uint8_t bit_reverse(uint8_t b) {
    b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
    b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
    b = (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
    return b;
}

/* Is OAM value v (a Y, or misread X) within sprite height of this line? */
static bool spr_in_range(const Rp2c02 *ppu, uint8_t v) {
    int spr_h = (ppu->ppuctrl & PPUCTRL_SPR_8x16) ? 16 : 8;
    int d = ppu->scanline - (int)v;
    return d >= 0 && d < spr_h;
}

/* Sprite evaluation for the next line, one dot at a time (visible lines,
 * rendering on).  Dots 1-64 clear secondary OAM; dots 65-256 read OAM at
 * OAMADDR on odd dots and act on the byte on even dots:
 *   Y in range       copy the entry, OAMADDR +1 per byte; the X byte gets the
 *                    same range check, and failing it ANDs OAMADDR with $FC
 *   Y out of range   OAMADDR += 4, AND $FC
 *   secondary full   in range: set overflow, read 3 more bytes; out of range:
 *                    OAMADDR += 5 (the hardware's n+m increment bug)
 * Whatever is in range on dot 66 is "sprite zero" for the next line, so
 * starting from a nonzero OAMADDR makes another object sprite zero.  Once
 * OAMADDR wraps every entry has been seen and evaluation idles. */
static void sprite_eval_dot(Rp2c02 *ppu, int dot) {
    if (dot >= 1 && dot <= 64) {
        if (!(dot & 1)) ppu->oam2[(dot - 1) >> 1] = 0xFF;
        return;
    }
    if (dot == 65) {
        ppu->eval_slot = 0;
        ppu->eval_byte = 0;
        ppu->eval_ovf_copy = 0;
        ppu->eval_done = false;
        ppu->spr0_next = false;
    }
    if (dot & 1) {   /* read */
        ppu->eval_s = ppu->oam[ppu->oamaddr];
        return;
    }

    unsigned a = ppu->oamaddr, next;
    uint8_t v = ppu->eval_s;
    if (ppu->eval_done) {
        next = a + 4;
    } else if (ppu->eval_slot < 8) {
        uint8_t *slot = &ppu->oam2[ppu->eval_slot * 4];
        if (ppu->eval_byte == 0) {
            slot[0] = v;
            if (spr_in_range(ppu, v)) {
                if (dot == 66) ppu->spr0_next = true;
                ppu->eval_byte = 1;
                next = a + 1;
            } else {
                next = (a + 4) & 0x1FCu;
            }
        } else {
            slot[ppu->eval_byte] = v;
            next = a + 1;
            if (ppu->eval_byte == 3) {
                if (!spr_in_range(ppu, v)) next &= 0x1FCu;
                ppu->eval_byte = 0;
                ppu->eval_slot++;
            } else {
                ppu->eval_byte++;
            }
        }
    } else if (ppu->eval_ovf_copy) {
        next = a + 1;
        if (--ppu->eval_ovf_copy == 0) ppu->eval_done = true;
    } else if (spr_in_range(ppu, v)) {
        ppu->ppustatus |= PPUSTAT_SPR_OVF;
        ppu->eval_ovf_copy = 3;
        next = a + 1;
    } else {
        next = a + 5;
    }
    if (next > 0xFFu) ppu->eval_done = true;
    ppu->oamaddr = (uint8_t)next;
}

/* sprite_eval_dot() over dots [dot, end), all 65-255, with its state in
 * locals; stops early, returning the dot, once every entry has been seen
 * (the idle part is the caller's). */
static int sprite_eval_span(Rp2c02 *ppu, int dot, int end) {
    const unsigned d0 = (unsigned)ppu->scanline;
    const unsigned h = (ppu->ppuctrl & PPUCTRL_SPR_8x16) ? 16u : 8u;
#define IN_RANGE(v) ((unsigned)(d0 - (v)) < h)     /* spr_in_range(): 0 <= line - y < h */
    const uint8_t *oam = ppu->oam;
    uint8_t *oam2 = ppu->oam2;
    unsigned a = ppu->oamaddr;
    uint8_t es = ppu->eval_s;
    unsigned slot = ppu->eval_slot, byte = ppu->eval_byte, ovf = ppu->eval_ovf_copy;
    bool done = ppu->eval_done, spr0 = ppu->spr0_next;
    uint8_t stat = 0;
    for (; dot < end; dot++) {
        /* the usual case, two dots an entry: looking for sprites on this
         * line (a free slot, none being copied) and this one isn't */
        if ((dot & 1) && dot != 65 && !done && slot < 8 && byte == 0) {
            while (dot + 1 < end) {
                const uint8_t v = oam[a];
                if (IN_RANGE(v)) break;
                es = v;                              /* the odd dot's read */
                oam2[slot * 4] = v;                  /* the even dot's copy */
                const unsigned next = (a + 4) & 0x1FCu;
                dot += 2;
                a = next & 0xFFu;
                if (next > 0xFFu) { done = true; break; }
            }
            if (dot >= end) break;
        }
        if (dot == 65) { slot = byte = ovf = 0; done = spr0 = false; }
        else if (done) break;
        if (dot & 1) { es = oam[a]; continue; }
        unsigned next;
        const uint8_t v = es;
        if (slot < 8) {
            uint8_t *sl = &oam2[slot * 4];
            if (byte == 0) {
                sl[0] = v;
                if (IN_RANGE(v)) {
                    if (dot == 66) spr0 = true;
                    byte = 1;
                    next = a + 1;
                } else {
                    next = (a + 4) & 0x1FCu;
                }
            } else {
                sl[byte] = v;
                next = a + 1;
                if (byte == 3) {
                    if (!IN_RANGE(v)) next &= 0x1FCu;
                    byte = 0;
                    slot++;
                } else {
                    byte++;
                }
            }
        } else if (ovf) {
            next = a + 1;
            if (--ovf == 0) done = true;
        } else if (IN_RANGE(v)) {
            stat |= PPUSTAT_SPR_OVF;
            ovf = 3;
            next = a + 1;
        } else {
            next = a + 5;
        }
        if (next > 0xFFu) done = true;
        a = next & 0xFFu;
    }
#undef IN_RANGE
    ppu->oamaddr = (uint8_t)a;
    ppu->eval_s = es;
    ppu->eval_slot = (uint8_t)slot; ppu->eval_byte = (uint8_t)byte;
    ppu->eval_ovf_copy = (uint8_t)ovf;
    ppu->eval_done = done; ppu->spr0_next = spr0;
    ppu->ppustatus |= stat;
    return dot;
}

static void load_sprite_shifters(Rp2c02 *ppu) {
    int target = ppu->scanline + 1;
    if (target >= ppu->lines_total) target = 0;
    bool visible = ppu->scanline >= 0 && ppu->scanline < 240;
    ppu->n_spr = visible ? ppu->eval_slot : 0;
    memset(ppu->spr_is_zero, 0, sizeof(ppu->spr_is_zero));
    ppu->spr_is_zero[0] = visible && ppu->spr0_next;

    for (int i = 0; i < (int)ppu->n_spr; i++) {
        uint8_t spr_y = ppu->oam2[i * 4 + 0];
        uint8_t tile = ppu->oam2[i * 4 + 1];
        uint8_t attr = ppu->oam2[i * 4 + 2];
        uint8_t spr_x = ppu->oam2[i * 4 + 3];
        bool flip_v = (attr & 0x80u) != 0;
        bool flip_h = (attr & 0x40u) != 0;
        int row = target - ((int)spr_y + 1);

        uint16_t addr;
        if (ppu->ppuctrl & PPUCTRL_SPR_8x16) {
            uint16_t base = (tile & 1u) ? 0x1000u : 0x0000u;
            uint8_t t = tile & 0xFEu;
            if (flip_v) row ^= 15;
            if (row >= 8) {
                row -= 8;
                t++;
            }
            addr = (uint16_t)(base + ((uint16_t)t << 4) + (uint8_t)row);
        } else {
            uint16_t base = (ppu->ppuctrl & PPUCTRL_SPR_PT) ? 0x1000u : 0x0000u;
            if (flip_v) row ^= 7;
            addr = (uint16_t)(base + ((uint16_t)tile << 4) + (uint8_t)row);
        }

        uint8_t lo = ppu_bus_rd(ppu, addr);
        uint8_t hi = ppu_bus_rd(ppu, (uint16_t)(addr + 8));
        if (flip_h) {
            lo = bit_reverse(lo);
            hi = bit_reverse(hi);
        }

        ppu->spr_shift_lo[i] = lo;
        ppu->spr_shift_hi[i] = hi;
        ppu->spr_attr[i] = attr;
        ppu->spr_x[i] = spr_x;
    }

    for (int i = (int)ppu->n_spr; i < 8; i++) {
        ppu->spr_shift_lo[i] = 0;
        ppu->spr_shift_hi[i] = 0;
        ppu->spr_attr[i] = 0;
        ppu->spr_x[i] = 0xFFu;
        ppu->spr_is_zero[i] = false;
    }

    ppu->spr0_active = ppu->spr0_next;
}

static uint8_t output_pixel(Rp2c02 *ppu, int x) {
    uint8_t bg_px = 0;
    uint8_t bg_pal = 0;

    if ((ppu->ppumask & PPUMASK_SHOW_BG) &&
        (x >= 8 || (ppu->ppumask & PPUMASK_BG_LEFT))) {
        uint16_t bit = (uint16_t)(0x8000u >> ppu->x);
        bg_px = (uint8_t)(((ppu->bg_shift_lo & bit) ? 1 : 0) |
                          ((ppu->bg_shift_hi & bit) ? 2 : 0));
        bg_pal = (uint8_t)(((ppu->bg_attr_lo & bit) ? 1 : 0) |
                           ((ppu->bg_attr_hi & bit) ? 2 : 0));
    }

    uint8_t spr_px = 0;
    uint8_t spr_pal = 0;
    bool spr_front = false;
    bool spr0_candidate = false;

    if ((ppu->ppumask & PPUMASK_SHOW_SPR) &&
        (x >= 8 || (ppu->ppumask & PPUMASK_SPR_LEFT))) {
        for (int i = 0; i < (int)ppu->n_spr; i++) {
            if (ppu->spr_x[i] != 0) continue;

            uint8_t lo = (ppu->spr_shift_lo[i] >> 7) & 1u;
            uint8_t hi = (ppu->spr_shift_hi[i] >> 7) & 1u;
            uint8_t px = (uint8_t)(lo | (hi << 1));
            if (!px) continue;

            spr_px = px;
            spr_pal = (uint8_t)((ppu->spr_attr[i] & 3u) + 4u);
            spr_front = (ppu->spr_attr[i] & 0x20u) == 0;
            spr0_candidate = ppu->spr_is_zero[i];
            break;
        }
    }

    if (spr0_candidate && bg_px && x < 255) {
        if (!(ppu->ppustatus & PPUSTAT_SPR0_HIT))
            PPU_LOG("SPR0 HIT at x=%d\n", x);
        ppu->ppustatus |= PPUSTAT_SPR0_HIT;
    }

    uint8_t px;
    uint8_t pal;
    if (!bg_px && !spr_px) {
        px = 0;
        pal = 0;
    } else if (!bg_px) {
        px = spr_px;
        pal = spr_pal;
    } else if (!spr_px) {
        px = bg_px;
        pal = bg_pal;
    } else if (spr_front) {
        px = spr_px;
        pal = spr_pal;
    } else {
        px = bg_px;
        pal = bg_pal;
    }

    return palette_rd(ppu, px ? (uint8_t)((pal << 2) | px) : 0);
}

void rp2c02_tick(Rp2c02 *ppu) {
    int sl = ppu->scanline;
    int dot = ppu->dot;

    /* Post-render and vertical blank lines: nothing happens but VBlank
     * starting, so skip the rendering checks. */
    if (sl >= 240 && sl < ppu->lines_total - 1) {
        if (sl == ppu->vblank_line && dot == 1) {
            ppu->ppustatus |= PPUSTAT_VBLANK;
            if (ppu->ppuctrl & PPUCTRL_NMI_EN) ppu->nmi_pending = true;
        }
        if (++ppu->dot == 341) {
            ppu->dot = 0;
            ppu->scanline++;
        }
        return;
    }
    bool rendering = rendering_enabled(ppu);
    bool visible = sl >= 0 && sl < 240;
    bool prerender = sl == ppu->lines_total - 1;
    bool active = visible || prerender;

    if (sl == ppu->vblank_line && dot == 1) {
        ppu->ppustatus |= PPUSTAT_VBLANK;
        if (ppu->ppuctrl & PPUCTRL_NMI_EN) {
            ppu->nmi_pending = true;
            PPU_LOG("NMI fired (vblank)\n");
        }
    }

    if (prerender && dot == 1) {
        ppu->ppustatus &= (uint8_t)~(PPUSTAT_VBLANK | PPUSTAT_SPR0_HIT | PPUSTAT_SPR_OVF);
        ppu->nmi_pending = false;
    }

    if (rendering && active) {
        bool fetch = (dot >= 1 && dot <= 256) || (dot >= 321 && dot <= 336);
        if (fetch) {
            bg_shift_tick(ppu);
            bg_fetch(ppu, dot);
        }
        if (visible && dot >= 1 && dot <= 256) sprite_eval_dot(ppu, dot);
        if (dot == 256) incr_y(ppu);
        if (dot == 257) {
            copy_x_from_t(ppu);
            load_sprite_shifters(ppu);
        }
        if (dot >= 257 && dot <= 320) ppu->oamaddr = 0;
        if (prerender && dot >= 280 && dot <= 304)
            copy_y_from_t(ppu);
    }

    if (visible && dot >= 1 && dot <= 256) {
        size_t idx = (size_t)sl * RP2C02_WIDTH + (size_t)(dot - 1);
        uint8_t color = output_pixel(ppu, dot - 1);
        ppu->pixels[idx] = color;
        if (!ppu->no_argb) ppu->pixels_argb[idx] = rp2c02_rgb(ppu)[color & 0x3Fu];
    }

    if (rendering && visible && dot >= 1 && dot <= 256) {
        /* only the sprites loaded for this line (the rest are blank) */
        for (int i = 0; i < (int)ppu->n_spr; i++) {
            if (ppu->spr_x[i] > 0) {
                ppu->spr_x[i]--;
            } else {
                ppu->spr_shift_lo[i] <<= 1;
                ppu->spr_shift_hi[i] <<= 1;
            }
        }
    }

    if (dot == 260 && active && rendering && ppu->irq_scanline &&
        !(ppu->cart_open && (ppu->cart_open(ppu->cart_open_ud) & NES_PIN_BIT(NP_PPU_A12))))
        ppu->irq_scanline(ppu->irq_ud);

    ppu->dot++;
    if (ppu->dot == 341 ||
        (!ppu->no_odd_skip && ppu->dot == 340 && prerender && ppu->odd_frame && rendering)) {
        ppu->dot = 0;
        ppu->scanline++;
        if (ppu->scanline == ppu->lines_total) {
            ppu->scanline = 0;
            ppu->odd_frame = !ppu->odd_frame;
            ppu->frame++;
            ppu->dirty = true;
        }
    }
}

/* ── Batched ticks ───────────────────────────────────────────────────────────
 * rp2c02_run() does what that many rp2c02_tick() calls would, but runs the
 * common stretches of a line in loops specialized for them: the visible
 * dots 1-255 (rendering on or off), the sprite-fetch dots 258-320, and
 * lines and dots where nothing happens.  Everything else, and every access
 * through a faulty cartridge connector, goes through rp2c02_tick().
 * Fetches are ppu_bus_rd()'s, taken straight from rd_page where it can. */

uint32_t rp2c02_ticks_to_event(const Rp2c02 *ppu) {
    const int L = RP2C02_DOTS_PER_LINE;
    int frame = ppu->lines_total * L, pos = ppu->scanline * L + ppu->dot;
    /* VBlank, and the end of the frame: dot 340 of the pre-render line, or
     * 339 when an odd frame skips a dot */
    int ev[3] = { ppu->vblank_line * L + 1, (ppu->lines_total - 1) * L + 339,
                  (ppu->lines_total - 1) * L + 340 };
    int best = frame;
    for (int i = 0; i < 3; i++) {
        int d = ev[i] - pos;
        if (d < 0) d += frame;
        if (d < best) best = d;
    }
    if (ppu->irq_scanline) {          /* dot 260 of any line, to be safe */
        int d = 260 - ppu->dot;
        if (d < 0) d += L;
        if (d < best) best = d;
    }
    return (uint32_t)best + 1;
}

static inline uint8_t span_nt(Rp2c02 *ppu) {
    return ppu_bus_rd(ppu, (uint16_t)(0x2000u | (ppu->v & 0x0FFFu)));
}

static inline uint8_t span_attr(Rp2c02 *ppu) { return fetch_attr(ppu); }

static inline uint8_t span_chr(Rp2c02 *ppu, uint16_t addr) { return ppu_bus_rd(ppu, addr); }

/* Rendering on, a visible line's dots 321-336 or the pre-render line's
 * 2-255: only the background shifters and fetches (bg_shift_tick and
 * bg_fetch, which these are, with the direct reads above). */
static void fetch_span(Rp2c02 *ppu, uint32_t m) {
    const uint16_t pt_base = (ppu->ppuctrl & PPUCTRL_BG_PT) ? 0x1000u : 0x0000u;
    int dot = ppu->dot;
    for (int end = dot + (int)m; dot < end; dot++) {
        ppu->dot = dot;
        bg_shift_tick(ppu);
        switch (dot & 7) {
        case 1:
            bg_shift_reload(ppu);
            ppu->nt_latch = span_nt(ppu);
            break;
        case 3:
            ppu->at_latch = span_attr(ppu);
            ppu->at_latch_lo = ppu->at_latch & 1u;
            ppu->at_latch_hi = (ppu->at_latch >> 1) & 1u;
            break;
        case 5:
            ppu->pt_lo_latch = span_chr(ppu, (uint16_t)(pt_base + ((uint16_t)ppu->nt_latch << 4) + ((ppu->v >> 12) & 7u)));
            break;
        case 7:
            ppu->pt_hi_latch = span_chr(ppu, (uint16_t)(pt_base + ((uint16_t)ppu->nt_latch << 4) + ((ppu->v >> 12) & 7u) + 8u));
            incr_coarse_x(ppu);
            break;
        default:
            break;
        }
    }
    ppu->dot = dot;
}

/* spread[h][b]: bits 7-4 (h = 0) or 3-0 (h = 1) of b, one per byte, most
 * significant byte first - a tile row's planes to one byte per pixel. */
static uint32_t spread[2][256];

static void init_spread(void) {
    if (spread[0][0x80]) return;
    for (int b = 0; b < 256; b++)
        for (int j = 0; j < 4; j++) {
            spread[0][b] |= (uint32_t)((b >> (7 - j)) & 1) << (24 - 8 * j);
            spread[1][b] |= (uint32_t)((b >> (3 - j)) & 1) << (24 - 8 * j);
        }
}

/* Visible line, rendering on: m dots from ppu->dot, all within 1-255.  The
 * dot-by-dot work of rp2c02_tick() there (background shifters and fetches,
 * sprite evaluation, the pixel, the sprite shifters), in the same order,
 * with the background shifters kept in locals: nothing the fetches call
 * (the CHR and nametable hooks) looks at them. */
static void visible_span(Rp2c02 *ppu, uint32_t m) {
    uint8_t pal[32];
    for (int i = 0; i < 32; i++) pal[i] = palette_rd(ppu, (uint8_t)i);
    const uint8_t mask = ppu->ppumask;
    const bool show_bg = mask & PPUMASK_SHOW_BG, bg_left = mask & PPUMASK_BG_LEFT;
    const bool show_spr = mask & PPUMASK_SHOW_SPR, spr_left = mask & PPUMASK_SPR_LEFT;
    const unsigned fx = 15u - ppu->x;
    const uint16_t pt_base = (ppu->ppuctrl & PPUCTRL_BG_PT) ? 0x1000u : 0x0000u;
    uint8_t *out = ppu->pixels + (size_t)ppu->scanline * RP2C02_WIDTH;
    uint32_t *argb_out = ppu->pixels_argb + (size_t)ppu->scanline * RP2C02_WIDTH;
    const uint32_t *argb = ppu->no_argb ? NULL : rp2c02_rgb(ppu);
    uint16_t lo = ppu->bg_shift_lo, hi = ppu->bg_shift_hi;
    uint16_t alo = ppu->bg_attr_lo, ahi = ppu->bg_attr_hi;
    const int n_spr = ppu->n_spr;
    const int dot0 = ppu->dot;

    /* The sprites' pixels for these dots, worked out in advance: each one's
     * X counter and shifters run on their own through the line, so dot
     * dot0 + k shows sprite i's bit k - spr_x[i] (once its counter is
     * down), and the first opaque sprite in OAM order wins.  sp[k]: colour
     * index (0 = none), | 0x40 behind the background, | 0x80 sprite zero. */
    uint8_t sp[256];
    if (n_spr) {
        memset(sp, 0, m);
        for (int i = n_spr - 1; i >= 0; i--) {
            int start = ppu->spr_x[i];
            if (start >= (int)m) continue;
            uint8_t lo_s = ppu->spr_shift_lo[i], hi_s = ppu->spr_shift_hi[i];
            uint8_t tag = (uint8_t)((((ppu->spr_attr[i] & 3u) + 4u) << 2) |
                                    ((ppu->spr_attr[i] & 0x20u) ? 0x40u : 0) |
                                    (ppu->spr_is_zero[i] ? 0x80u : 0));
            for (int b = 0; b < 8 && start + b < (int)m; b++) {
                uint8_t px = (uint8_t)(((lo_s >> (7 - b)) & 1u) | (((hi_s >> (7 - b)) & 1u) << 1));
                if (px) sp[start + b] = (uint8_t)(tag | px);
            }
        }
        /* where the counters and shifters are after the span */
        for (int i = 0; i < n_spr; i++) {
            if ((int)m <= ppu->spr_x[i]) { ppu->spr_x[i] = (uint8_t)(ppu->spr_x[i] - m); continue; }
            int sh = (int)m - ppu->spr_x[i];
            ppu->spr_x[i] = 0;
            ppu->spr_shift_lo[i] = sh >= 8 ? 0 : (uint8_t)(ppu->spr_shift_lo[i] << sh);
            ppu->spr_shift_hi[i] = sh >= 8 ? 0 : (uint8_t)(ppu->spr_shift_hi[i] << sh);
        }
    }

    /* sprite_eval_dot() for the span's dots first: it only touches OAM,
     * secondary OAM, its own state and the overflow flag, which nothing
     * below reads (the CPU sees them after the span). */
    const int end = dot0 + (int)m;
    int dot = dot0;
    if (dot <= 64) {                                      /* clearing secondary OAM */
        const int last = end - 1 < 64 ? end - 1 : 64;    /* even dot d clears oam2[d/2 - 1] */
        const int i0 = (dot + 1) / 2 - 1, i1 = last / 2 - 1;
        if (i1 >= i0) memset(ppu->oam2 + i0, 0xFF, (size_t)(i1 - i0 + 1));
        dot = last + 1;
    }
    if (dot < end) dot = sprite_eval_span(ppu, dot, end);
    if (dot < end) {                                      /* every entry seen: idling */
        /* odd dots read OAM at oamaddr, even dots step it by 4: the last
         * odd dot's read, and the steps of the even dots */
        const int last_odd = (end - 1) & 1 ? end - 1 : end - 2;
        if (last_odd >= dot) {
            const int evens_before = last_odd / 2 - (dot - 1) / 2;   /* even dots in [dot, last_odd) */
            ppu->eval_s = ppu->oam[(uint8_t)(ppu->oamaddr + 4u * (unsigned)evens_before)];
        }
        const int evens = (end - 1) / 2 - (dot - 1) / 2;              /* even dots in [dot, end) */
        ppu->oamaddr = (uint8_t)(ppu->oamaddr + 4u * (unsigned)evens);
        dot = end;
    }

    /* Whole tiles (dots 8k+1 .. 8k+8) when the four fetches come straight
     * from memory (nothing can watch them) and no clipping applies: the
     * fetches, then the eight pixels from an 8-bit window of the shifters. */
    const bool tiles = show_bg && !ppu->cart_open;
    const bool left_ok = bg_left && (spr_left || !show_spr);   /* tile 0: no clipping */
    uint8_t pal16[16];
    for (int i = 0; i < 16; i++) pal16[i] = pal[(i & 3) ? i : 0];
    const unsigned wsh = fx - 7u;                         /* window: bits fx .. fx-7 */
    init_spread();

    dot = dot0;
    while (dot < end) {
        if (tiles && (dot & 7) == 1 && dot + 8 <= end && (dot > 8 || left_ok) &&
            ppu->rd_gen && *ppu->rd_gen == ppu->rd_gen_ok) {
            /* A run of whole tiles.  v and the latches are kept in locals
             * meanwhile: nothing here calls out (direct reads only), and
             * otherwise every byte stored - a latch, a pixel - would have
             * them all read from ppu again.  The map can't change during
             * the run either, so direct_rd()'s check is made once. */
            const uint8_t *const *pg = ppu->rd_page;
            uint16_t v = ppu->v;
            uint8_t nt = ppu->nt_latch, at = ppu->at_latch;
            uint8_t at_lo = ppu->at_latch_lo, at_hi = ppu->at_latch_hi;
            uint8_t pt_lo = ppu->pt_lo_latch, pt_hi = ppu->pt_hi_latch;
            do {
                const uint16_t a_nt = (uint16_t)(0x2000u | (v & 0x0FFFu));
                const uint16_t a_at = (uint16_t)(0x23C0u | (v & 0x0C00u) | ((v >> 4) & 0x38u) |
                                                 ((v >> 2) & 0x07u));
                const uint8_t *p_nt = pg[a_nt >> 8], *p_at = pg[a_at >> 8];
                if (!p_nt || !p_at) break;
                const uint8_t n = p_nt[a_nt & 0xFFu];
                const uint16_t a_lo = (uint16_t)(pt_base + ((uint16_t)n << 4) + ((v >> 12) & 7u));
                const uint16_t a_hi = (uint16_t)(a_lo + 8u);
                const uint8_t *p_lo = pg[a_lo >> 8], *p_hi = pg[a_hi >> 8];
                if (!p_lo || !p_hi) break;
                lo  = (uint16_t)(((lo  << 1) & 0xFF00u) | pt_lo);
                hi  = (uint16_t)(((hi  << 1) & 0xFF00u) | pt_hi);
                alo = (uint16_t)(((alo << 1) & 0xFF00u) | (at_lo ? 0x00FFu : 0));
                ahi = (uint16_t)(((ahi << 1) & 0xFF00u) | (at_hi ? 0x00FFu : 0));
                nt = n;
                at = (uint8_t)((p_at[a_at & 0xFFu] >> (((v >> 4) & 4u) | (v & 2u))) & 3u);
                at_lo = at & 1u;
                at_hi = (at >> 1) & 1u;
                pt_lo = p_lo[a_lo & 0xFFu];
                pt_hi = p_hi[a_hi & 0xFFu];
                if ((v & 0x001Fu) == 31) v = (uint16_t)((v & ~0x001Fu) ^ 0x0400u);   /* incr_coarse_x() */
                else v++;

                /* bits 0-1 the pixel, 2-3 its palette; one byte per dot */
                const unsigned wl = (lo >> wsh) & 0xFFu, wh = (hi >> wsh) & 0xFFu;
                const unsigned wal = (alo >> wsh) & 0xFFu, wah = (ahi >> wsh) & 0xFFu;
                uint32_t ia = spread[0][wl] | spread[0][wh] << 1 | spread[0][wal] << 2 | spread[0][wah] << 3;
                uint32_t ib = spread[1][wl] | spread[1][wh] << 1 | spread[1][wal] << 2 | spread[1][wah] << 3;
                const int x = dot - 1;
                uint8_t *o = out + x;
                const uint8_t *spk = sp + (dot - dot0);
                uint32_t any = 0;
                if (n_spr && show_spr) {
                    uint32_t s0, s1;
                    memcpy(&s0, spk, 4); memcpy(&s1, spk + 4, 4);
                    any = s0 | s1;
                }
                for (int j = 0; j < 8; j++) {
                    const unsigned idx = (j < 4 ? ia >> (24 - 8 * j) : ib >> (56 - 8 * j)) & 0x0Fu;
                    uint8_t color = pal16[idx];
                    uint8_t spx;
                    if (any && (spx = spk[j]) != 0) {
                        const unsigned bg_px = idx & 3u;
                        if ((spx & 0x80u) && bg_px && x + j < 255) {
                            if (!(ppu->ppustatus & PPUSTAT_SPR0_HIT))
                                PPU_LOG("SPR0 HIT at x=%d\n", x + j);
                            ppu->ppustatus |= PPUSTAT_SPR0_HIT;
                        }
                        if (!bg_px || !(spx & 0x40u)) color = pal[spx & 0x1Fu];
                    }
                    o[j] = color;
                    if (argb) argb_out[x + j] = argb[color & 0x3Fu];
                }
                lo <<= 7; hi <<= 7; alo <<= 7; ahi <<= 7;
                dot += 8;
            } while (dot + 8 <= end);
            ppu->v = v;
            ppu->nt_latch = nt; ppu->at_latch = at;
            ppu->at_latch_lo = at_lo; ppu->at_latch_hi = at_hi;
            ppu->pt_lo_latch = pt_lo; ppu->pt_hi_latch = pt_hi;
            if (dot >= end) break;
            /* fewer than 8 dots left, or a fetch the callbacks must make:
             * on dot by dot, below (as when the run couldn't start) */
        }

        lo <<= 1; hi <<= 1; alo <<= 1; ahi <<= 1;
        switch (dot & 7) {           /* bg_fetch() */
        case 1:
            lo  = (uint16_t)((lo  & 0xFF00u) | ppu->pt_lo_latch);
            hi  = (uint16_t)((hi  & 0xFF00u) | ppu->pt_hi_latch);
            alo = (uint16_t)((alo & 0xFF00u) | (ppu->at_latch_lo ? 0x00FFu : 0));
            ahi = (uint16_t)((ahi & 0xFF00u) | (ppu->at_latch_hi ? 0x00FFu : 0));
            ppu->dot = dot;          /* the CHR / nametable hooks may look */
            ppu->nt_latch = span_nt(ppu);
            break;
        case 3:
            ppu->dot = dot;
            ppu->at_latch = span_attr(ppu);
            ppu->at_latch_lo = ppu->at_latch & 1u;
            ppu->at_latch_hi = (ppu->at_latch >> 1) & 1u;
            break;
        case 5:
            ppu->dot = dot;
            ppu->pt_lo_latch = span_chr(ppu, (uint16_t)(pt_base + ((uint16_t)ppu->nt_latch << 4) +
                                                        ((ppu->v >> 12) & 7u)));
            break;
        case 7:
            ppu->dot = dot;
            ppu->pt_hi_latch = span_chr(ppu, (uint16_t)(pt_base + ((uint16_t)ppu->nt_latch << 4) +
                                                        ((ppu->v >> 12) & 7u) + 8u));
            incr_coarse_x(ppu);
            break;
        default:
            break;
        }

        /* output_pixel() */
        const int x = dot - 1;
        uint8_t bg_px = 0, bg_pal = 0;
        if (show_bg && (x >= 8 || bg_left)) {
            bg_px  = (uint8_t)(((lo  >> fx) & 1u) | (((hi  >> fx) & 1u) << 1));
            bg_pal = (uint8_t)(((alo >> fx) & 1u) | (((ahi >> fx) & 1u) << 1));
        }
        uint8_t color = bg_px ? pal[(bg_pal << 2) | bg_px] : pal[0];
        uint8_t spx;
        if (n_spr && (spx = sp[dot - dot0]) != 0 && show_spr && (x >= 8 || spr_left)) {
            if ((spx & 0x80u) && bg_px && x < 255) {
                if (!(ppu->ppustatus & PPUSTAT_SPR0_HIT))
                    PPU_LOG("SPR0 HIT at x=%d\n", x);
                ppu->ppustatus |= PPUSTAT_SPR0_HIT;
            }
            if (!bg_px || !(spx & 0x40u)) color = pal[spx & 0x1Fu];
        }
        out[x] = color;
        if (argb) argb_out[x] = argb[color & 0x3Fu];
        dot++;
    }
    ppu->dot = dot;
    ppu->bg_shift_lo = lo; ppu->bg_shift_hi = hi;
    ppu->bg_attr_lo = alo; ppu->bg_attr_hi = ahi;
}

/* Visible line, rendering off: the backdrop colour. */
static void blank_span(Rp2c02 *ppu, uint32_t m) {
    uint8_t color = palette_rd(ppu, 0);
    size_t at = (size_t)ppu->scanline * RP2C02_WIDTH + (size_t)(ppu->dot - 1);
    memset(ppu->pixels + at, color, m);
    if (!ppu->no_argb) {
        const uint32_t c = rp2c02_rgb(ppu)[color & 0x3Fu];
        for (uint32_t i = 0; i < m; i++) ppu->pixels_argb[at + i] = c;
    }
    ppu->dot += (int)m;
}

void rp2c02_run(Rp2c02 *ppu, uint32_t n) {
    while (n) {
        int sl = ppu->scanline, dot = ppu->dot;
        uint32_t m = 0;
        if (ppu->cart_open) {
            /* connector faults: the plain path */
        } else if (sl < 240) {
            bool rendering = rendering_enabled(ppu);
            if (dot >= 1 && dot <= 255) {
                m = (uint32_t)(256 - dot);
                if (m > n) m = n;
                if (rendering) visible_span(ppu, m);
                else           blank_span(ppu, m);
                n -= m;
                continue;
            }
            if (rendering && dot >= 258 && dot <= 320) {
                /* sprite fetches (done at 257): only OAMADDR held at 0 */
                int end = ppu->irq_scanline && dot <= 260 ? 260 : 321;
                m = (uint32_t)(end - dot);
                if (m) ppu->oamaddr = 0;
            } else if (rendering && dot >= 321 && dot <= 336) {
                m = (uint32_t)(337 - dot);     /* next line's first two tiles */
                if (m > n) m = n;
                fetch_span(ppu, m);
                n -= m;
                continue;
            } else if (dot >= 337 || (!rendering && dot >= 257)) {
                m = (uint32_t)(340 - dot);     /* nothing until the line ends */
            }
        } else if (sl == ppu->lines_total - 1) {
            /* pre-render line: dots 2-255 and 321-336 only fetch */
            if (rendering_enabled(ppu) && ((dot >= 2 && dot <= 255) || (dot >= 321 && dot <= 336))) {
                m = (uint32_t)((dot <= 255 ? 256 : 337) - dot);
                if (m > n) m = n;
                fetch_span(ppu, m);
                n -= m;
                continue;
            }
        } else {
            /* post-render and VBlank lines: only VBlank starting, at dot 1 */
            if (sl == ppu->vblank_line && dot <= 1) m = (uint32_t)(1 - dot);
            else                                    m = (uint32_t)(340 - dot);
        }
        if (m) {
            if (m > n) m = n;
            ppu->dot += (int)m;
            n -= m;
            continue;
        }
        rp2c02_tick(ppu);
        n--;
    }
}

void rp2c02_reset(Rp2c02 *ppu) {
    ppu->ppuctrl = 0;
    ppu->ppumask = 0;
    ppu->ppumask_pending = 0;
    ppu->ppumask_delay = 0;
    ppu->ppustatus &= PPUSTAT_VBLANK;
    ppu->v = 0;
    ppu->t = 0;
    ppu->x = 0;
    ppu->w = false;
    ppu->oamaddr = 0;
    ppu->read_buf = 0;
    ppu->open_bus = 0;
    ppu->scanline = ppu->lines_total - 1;
    ppu->dot = 0;
    ppu->odd_frame = false;
    ppu->nmi_pending = false;
    ppu->dirty = false;
    ppu->nt_latch = 0;
    ppu->at_latch = 0;
    ppu->pt_lo_latch = 0;
    ppu->pt_hi_latch = 0;
    ppu->bg_shift_lo = 0;
    ppu->bg_shift_hi = 0;
    ppu->bg_attr_lo = 0;
    ppu->bg_attr_hi = 0;
    ppu->at_latch_lo = 0;
    ppu->at_latch_hi = 0;
    memset(ppu->oam2, 0xFF, sizeof(ppu->oam2));
    memset(ppu->spr_shift_lo, 0, sizeof(ppu->spr_shift_lo));
    memset(ppu->spr_shift_hi, 0, sizeof(ppu->spr_shift_hi));
    memset(ppu->spr_attr, 0, sizeof(ppu->spr_attr));
    memset(ppu->spr_x, 0xFF, sizeof(ppu->spr_x));
    memset(ppu->spr_is_zero, 0, sizeof(ppu->spr_is_zero));
    ppu->n_spr = 0;
    ppu->spr0_next = false;
    ppu->spr0_active = false;
}

void rp2c02_init(Rp2c02 *ppu, bool is_pal) {
    memset(ppu, 0, sizeof(*ppu));
    ppu->mirror      = RP2C02_MIRROR_VERTICAL;
    ppu->lines_total = is_pal ? 312 : 262;
    ppu->vblank_line = 241;   /* overridden to 291 by caller for Dendy */
    rp2c02_reset(ppu);
}
