/*
 * NES cartridge boards: discrete-logic and simple ASIC mappers.
 *
 *   6/8/17 FFE Magic Card 11 Color Dreams         13 CPROM
 *   15 K-1029 multicart   16 Bandai FCG/LZ93D50   18 Jaleco SS88006
 *   19 Namco 163          21/22/23/25/27 Konami VRC2/VRC4 (and clone)
 *   29 Sealie Computing   30 UNROM 512            31 NSF-style 4K banks
 *   32 Irem G-101         33 Taito TC0190         36 TXC 01-22000-400
 *   38 Bit Corp PCI556    39 Study & Game 32-in-1 40 NTDEC 2722
 *   64 Tengen RAMBO-1     68 Sunsoft-4            75 Konami VRC1
 *   72 Jaleco JF-17       76 Namco 3446           77 Irem (Napoleon Senki)
 *   80 Taito X1-005       82 Taito X1-017         88 Namco 3433
 *   89/93 Sunsoft-2       140 Jaleco JF-11/14     152 74161 + one-screen
 *   159 Bandai + X24C01   163 Nanjing FC-001
 *   69 Sunsoft FME-7      70 Bandai 74161         71 Camerica
 *   78 Irem/Jaleco 74161  79 AVE NINA-03/06       87 Jaleco/Konami CHR
 *   95 Namco 3425         112 NTDEC/Asder         113 NINA-03/06 multicart
 *   132 TXC 22211         150 Sachen SA-015       180 UNROM (fixed $8000)
 *   184 Sunsoft-1         185 CNROM + CHR protect 206 Namco 108/118
 *   243 Sachen SA-020A
 *
 * Each one is the register decoding that points the slot's windows, plus
 * an IRQ counter for the few that have one.  Register layouts follow the
 * NESdev wiki's mapper pages.
 */
#include "cart/nes_cart_internal.h"
#include <stdio.h>
#include <string.h>

static void set_nt(NesCart *c, uint8_t a, uint8_t b, uint8_t d, uint8_t e) {
    c->m.board.nt[0] = a; c->m.board.nt[1] = b; c->m.board.nt[2] = d; c->m.board.nt[3] = e;
}

/* Power-on state common to every board: first banks low, last banks high,
 * CHR bank 0, nametables from the solder pads. */
static void board_reset(NesCart *c) {
    memset(&c->m.board, 0, sizeof(c->m.board));
    nc_prg8(c, 0, 0);
    nc_prg8(c, 1, 1);
    nc_prg8(c, 2, nc_last_8k(c) - 1u);
    nc_prg8(c, 3, nc_last_8k(c));
    nc_chr8(c, 0);
    bool vertical = c->info.mirror == RP2C02_MIRROR_VERTICAL;
    set_nt(c, 0, vertical, !vertical, 1);
    c->irq = false;
}

static void board_reset32(NesCart *c) {
    board_reset(c);
    nc_prg32(c, 0);
}

static bool board_prg_ram(const NesCart *c) { return c->m.board.prg6_ram; }

/* Nametables through nt[]: CIRAM page 0/1, or (Namco 163, values below
 * $E0) a CHR ROM bank used as a nametable. */
static uint8_t board_nt_read(NesCart *c, uint16_t addr) {
    uint8_t  p   = c->m.board.nt[(addr >> 10) & 3u];
    uint16_t off = addr & 0x3FFu;
    if (c->info.mapper == 19 && p < 0xE0u && !c->chr_is_ram)
        return c->chr[((unsigned)p % nc_chr_1k(c)) * 0x400u + off];
    return c->ppu->vram[(p & 1u) * 0x400u + off];
}

static void board_nt_write(NesCart *c, uint16_t addr, uint8_t val) {
    uint8_t p = c->m.board.nt[(addr >> 10) & 3u];
    if (c->info.mapper == 19 && p < 0xE0u) return;   /* ROM */
    c->ppu->vram[(p & 1u) * 0x400u + (addr & 0x3FFu)] = val;
}

static void board_dump(const NesCart *c, char *buf, size_t len) {
    const NesBoard *b = &c->m.board;
    int n = snprintf(buf, len, "board cmd=%02X regs=", b->cmd);
    for (int i = 0; i < 16 && n > 0 && (size_t)n < len; i++)
        n += snprintf(buf + n, len - (size_t)n, "%02X%s", b->regs[i], i < 15 ? " " : "\n");
    if (n > 0 && (size_t)n < len)
        snprintf(buf + n, len - (size_t)n,
                 "board irq counter=%04X latch=%04X enabled=%d nt=%02X %02X %02X %02X\n",
                 b->irq_counter, b->irq_latch, b->irq_enabled,
                 b->nt[0], b->nt[1], b->nt[2], b->nt[3]);
}

#define BOARD(num, nm, ...) { num, nm, .dump = board_dump, __VA_ARGS__ }

/* ── 11: Color Dreams ────────────────────────────────────────────────────── */

static bool colordreams_write(NesCart *c, uint16_t addr, uint8_t val) {   /* CCCC ..PP */
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    nc_prg32(c, val & 3u);
    nc_chr8(c, val >> 4);
    return true;
}

static const NesMapper colordreams = BOARD(11, "Color Dreams",
    .reset = board_reset32, .write = colordreams_write);

/* ── 16, 159: Bandai FCG / LZ93D50 (159: with an X24C01 EEPROM) ───────── */

/* 159's X24C01: a 128-byte serial EEPROM with no device address.  After
 * a start (data falling while the clock is high) come 7 address bits and
 * R/W, then data bytes, all least significant bit first; each byte is
 * acknowledged (data low through a ninth clock) and the address counts
 * up.  The master samples while the clock is high, so the chip changes
 * its output after a falling edge.  Its bytes are the start of the cart's
 * PRG-RAM, so they go in the battery save.
 * regs[8] clock, regs[9] data (the last levels written), regs[10] mode,
 * regs[11] the mode after the acknowledge, regs[12] bits so far (9: the
 * acknowledge's clock has risen), regs[13] address, regs[14] the byte,
 * regs[15] data out. */
enum { EE_IDLE, EE_ADDR, EE_ACK, EE_READ, EE_WAIT_ACK, EE_WRITE };

static void x24c01_put_bit(NesCart *c) {   /* READ: the next bit out */
    uint8_t *r = c->m.board.regs;
    r[15] = (r[14] >> r[12]) & 1u;
    r[12]++;
}

static void x24c01_write(NesCart *c, unsigned scl, unsigned sda) {
    uint8_t *r = c->m.board.regs;
    unsigned pscl = r[8], psda = r[9];
    r[8] = (uint8_t)scl;
    r[9] = (uint8_t)sda;
    if (pscl && scl && psda && !sda) {               /* start */
        r[10] = EE_ADDR; r[12] = 0; r[15] = 1;
        return;
    }
    if (pscl && scl && !psda && sda) {               /* stop */
        r[10] = EE_IDLE; r[15] = 1;
        return;
    }
    if (!pscl && scl) {                              /* clock rises: in */
        switch (r[10]) {
        case EE_ADDR:
            if (r[12] < 7) r[13] = (uint8_t)((r[13] & ~(1u << r[12])) | (sda << r[12]));
            else           r[11] = sda ? EE_READ : EE_WRITE;
            r[12]++;
            break;
        case EE_WRITE:
            r[14] = (uint8_t)((r[14] & ~(1u << r[12])) | (sda << r[12]));
            r[12]++;
            break;
        case EE_ACK:
            r[12] = 9;
            break;
        case EE_WAIT_ACK:                            /* the master's acknowledge */
            r[11] = sda ? EE_IDLE : EE_READ;
            r[12] = 9;
            break;
        default: break;
        }
    } else if (pscl && !scl) {                       /* clock falls: out */
        switch (r[10]) {
        case EE_ADDR:
            if (r[12] == 8) { r[10] = EE_ACK; r[15] = 0; }
            break;
        case EE_WRITE:
            if (r[12] == 8) {
                c->prg_ram[r[13] & 0x7Fu] = r[14];
                r[13] = (r[13] + 1u) & 0x7Fu;
                r[10] = EE_ACK; r[11] = EE_WRITE; r[15] = 0;
            }
            break;
        case EE_ACK: case EE_WAIT_ACK:
            if (r[12] != 9) break;
            r[10] = r[11]; r[12] = 0; r[15] = 1;
            if (r[10] == EE_READ) { r[14] = c->prg_ram[r[13] & 0x7Fu]; x24c01_put_bit(c); }
            break;
        case EE_READ:
            if (r[12] < 8) { x24c01_put_bit(c); break; }
            r[13] = (r[13] + 1u) & 0x7Fu;
            r[10] = EE_WAIT_ACK; r[12] = 8; r[15] = 1;
            break;
        default: break;
        }
    }
}

/* $6000 (FCG) or $8000 (LZ93D50): register = A3..A0 */
static bool bandai_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesBoard *b = &c->m.board;
    if (addr < 0x6000) return false;
    switch (addr & 0x0Fu) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:
        nc_chr1(c, addr & 7u, val);
        break;
    case 0x8: nc_prg16(c, 0, val & 0x0Fu); break;
    case 0x9: nc_mirror_vhab(c, val); break;
    case 0xA:
        b->irq_enabled = val & 1u;
        b->irq_counter = b->irq_latch;   /* LZ93D50 reload */
        nc_irq_ack(c);
        break;
    case 0xB:   /* FCG writes the counter, LZ93D50 the latch: do both */
        b->irq_latch   = (uint16_t)((b->irq_latch & 0xFF00u) | val);
        b->irq_counter = (uint16_t)((b->irq_counter & 0xFF00u) | val);
        break;
    case 0xC:
        b->irq_latch   = (uint16_t)((b->irq_latch & 0x00FFu) | (val << 8));
        b->irq_counter = (uint16_t)((b->irq_counter & 0x00FFu) | (val << 8));
        break;
    case 0xD:   /* 159: the X24C01's clock (bit 5) and data (bit 6) */
        if (c->info.mapper == 159) x24c01_write(c, (val >> 5) & 1u, (val >> 6) & 1u);
        break;
    default: break;
    }
    return true;
}

/* bit 4: the EEPROM's data out (16: no EEPROM emulated, low) */
static void bandai_reset(NesCart *c) {
    board_reset(c);
    c->m.board.regs[15] = 1;   /* the EEPROM's data out idles high */
}

static bool bandai_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr < 0x6000) return false;
    *val = (uint8_t)(c->info.mapper == 159 && c->m.board.regs[15] ? 0x10u : 0u);
    return true;
}

static float bandai_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_enabled) {
        if (b->irq_counter == 0) nc_irq_raise(c);
        b->irq_counter--;
    }
    return 0.0f;
}

static const NesMapper bandai = BOARD(16, "Bandai FCG",
    .reset = board_reset, .write = bandai_write, .read = bandai_read, .tick = bandai_tick);
static const NesMapper bandai159 = BOARD(159, "Bandai LZ93D50 + X24C01",
    .reset = bandai_reset, .write = bandai_write, .read = bandai_read, .tick = bandai_tick);

/* ── 18: Jaleco SS88006 ──────────────────────────────────────────────────
 * Every register takes a nibble; A15-A12, A1 and A0 pick it:
 *   $8000-$9001  PRG banks at $8000, $A000, $C000: low nibble, then high
 *                ($E000 is the last bank)
 *   $9002        PRG-RAM: bit 0 enabled, bit 1 writable
 *   $A000-$D003  CHR 1 KB banks 0-7: low nibble, then high
 *   $E000-$E003  the IRQ reload value, nibbles 0-3
 *   $F000        reload the counter (and acknowledge)
 *   $F001        bit 0 count; bits 3-1 the counter's width: 4 (bit 3),
 *                8 (bit 2), 12 (bit 1) or 16 bits (and acknowledge)
 *   $F002        mirroring: H, V, one-screen A, B
 *   $F003        the uPD7756 voice chip: not emulated
 * The counter counts CPU cycles down; only its low `width` bits count,
 * and the IRQ fires when they reach 0.
 * regs[0-2] the PRG banks, regs[3] the PRG-RAM control, regs[4] $F001. */

static void ss88006_reset(NesCart *c) {
    board_reset(c);
    nc_prg8(c, 2, nc_last_8k(c) - 1u);
}

static uint8_t nibble(uint8_t old, unsigned hi, uint8_t val) {
    return hi ? (uint8_t)((old & 0x0Fu) | ((val & 0x0Fu) << 4))
              : (uint8_t)((old & 0xF0u) | (val & 0x0Fu));
}

static bool ss88006_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesBoard *b = &c->m.board;
    if (addr >= 0x6000 && addr < 0x8000)    /* PRG-RAM: refused while write-protected */
        return b->prg6_ram && !(b->regs[3] & 2u);
    if (addr < 0x8000) return false;
    unsigned a = addr & 3u;
    switch (addr & 0xF000u) {
    case 0x8000:                                       /* banks 0 and 1 */
        b->regs[a >> 1] = nibble(b->regs[a >> 1], a & 1u, val);
        nc_prg8(c, (int)(a >> 1), b->regs[a >> 1] & 0x3Fu);
        break;
    case 0x9000:
        if (a < 2) {                                   /* bank 2 */
            b->regs[2] = nibble(b->regs[2], a & 1u, val);
            nc_prg8(c, 2, b->regs[2] & 0x3Fu);
        } else if (a == 2) {                           /* PRG-RAM */
            b->regs[3] = val;
            b->prg6_ram = val & 1u;
        }
        break;
    case 0xA000: case 0xB000: case 0xC000: case 0xD000: {
        int i = (int)((addr - 0xA000u) >> 12) * 2 + (int)(a >> 1);
        b->chr[i] = nibble((uint8_t)b->chr[i], a & 1u, val);
        nc_chr1(c, i, b->chr[i]);
        break;
    }
    case 0xE000:
        b->irq_latch = (uint16_t)((b->irq_latch & ~(0xFu << (a * 4))) | ((val & 0xFu) << (a * 4)));
        break;
    case 0xF000:
        switch (a) {
        case 0: b->irq_counter = b->irq_latch; nc_irq_ack(c); break;
        case 1: b->regs[4] = val; b->irq_enabled = val & 1u; nc_irq_ack(c); break;
        case 2: nc_mirror_vhab(c, (val & 2u) ? val : val ^ 1u); break;   /* H V A B */
        default: break;
        }
        break;
    }
    return true;
}

static float ss88006_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (!b->irq_enabled) return 0.0f;
    uint8_t  w = b->regs[4];
    uint16_t mask = (w & 8u) ? 0x000Fu : (w & 4u) ? 0x00FFu : (w & 2u) ? 0x0FFFu : 0xFFFFu;
    uint16_t low = (uint16_t)((b->irq_counter - 1u) & mask);
    b->irq_counter = (uint16_t)((b->irq_counter & ~mask) | low);
    if (low == 0) nc_irq_raise(c);
    return 0.0f;
}

static const NesMapper ss88006 = BOARD(18, "Jaleco SS88006",
    .reset = ss88006_reset, .write = ss88006_write, .prg_ram = board_prg_ram,
    .tick = ss88006_tick);

/* ── 19: Namco 163 ───────────────────────────────────────────────────────── */

static void n163_reset(NesCart *c) {
    board_reset(c);
    c->m.board.prg6_ram = true;
    bool vertical = c->info.mirror == RP2C02_MIRROR_VERTICAL;
    set_nt(c, 0xE0, vertical ? 0xE1 : 0xE0, vertical ? 0xE0 : 0xE1, 0xE1);
}

static bool n163_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesBoard *b = &c->m.board;
    if (addr >= 0x4800 && addr < 0x5000) {
        b->n163_ram[b->n163_addr & 0x7Fu] = val;
        if (b->n163_addr & 0x80u) b->n163_addr = (uint8_t)(0x80u | ((b->n163_addr + 1u) & 0x7Fu));
        return true;
    }
    if (addr >= 0x5000 && addr < 0x5800) {
        b->irq_counter = (uint16_t)((b->irq_counter & 0x7F00u) | val);
        nc_irq_ack(c);
        return true;
    }
    if (addr >= 0x5800 && addr < 0x6000) {
        b->irq_counter = (uint16_t)((b->irq_counter & 0x00FFu) | ((val & 0x7Fu) << 8));
        b->irq_enabled = (val & 0x80u) != 0;
        nc_irq_ack(c);
        return true;
    }
    if (addr < 0x8000) return false;
    if (addr < 0xC000)      nc_chr1(c, (addr - 0x8000u) >> 11, val);
    else if (addr < 0xE000) b->nt[(addr - 0xC000u) >> 11] = val;
    else if (addr < 0xE800) nc_prg8(c, 0, val & 0x3Fu);
    else if (addr < 0xF000) nc_prg8(c, 1, val & 0x3Fu);
    else if (addr < 0xF800) nc_prg8(c, 2, val & 0x3Fu);
    else                    b->n163_addr = val;
    return true;
}

static bool n163_read(NesCart *c, uint16_t addr, uint8_t *val) {
    NesBoard *b = &c->m.board;
    if (addr >= 0x4800 && addr < 0x5000) {
        *val = b->n163_ram[b->n163_addr & 0x7Fu];
        if (b->n163_addr & 0x80u) b->n163_addr = (uint8_t)(0x80u | ((b->n163_addr + 1u) & 0x7Fu));
        return true;
    }
    if (addr >= 0x5000 && addr < 0x5800) { *val = (uint8_t)b->irq_counter; return true; }
    if (addr >= 0x5800 && addr < 0x6000) {
        *val = (uint8_t)(((b->irq_counter >> 8) & 0x7Fu) | (b->irq_enabled ? 0x80u : 0u));
        return true;
    }
    return false;
}

static float n163_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_enabled && b->irq_counter < 0x7FFFu && ++b->irq_counter == 0x7FFFu)
        nc_irq_raise(c);
    return 0.0f;
}

static const NesMapper n163 = BOARD(19, "Namco 163",
    .reset = n163_reset, .write = n163_write, .read = n163_read, .prg_ram = board_prg_ram,
    .nt_read = board_nt_read, .nt_write = board_nt_write, .tick = n163_tick);

/* ── 21, 22, 23, 25, 27: Konami VRC2 / VRC4 ────────────────────────────────
 * One chip, wired to different CPU address lines for its two register
 * select inputs.  Where a mapper number covers two wirings (21: VRC4a A1 A2
 * and VRC4c A6 A7; 23: VRC2b/VRC4f A0 A1 and VRC4e A2 A3; 25: VRC4b A1 A0
 * and VRC4d A3 A2), OR-ing the lines serves both.  22 (VRC2a) drops the
 * CHR bank's low bit and has no IRQ or PRG swap; 27 (World Hero, a VRC4
 * clone) clocks its IRQ counter on scanlines, like MMC3.  The IRQ is
 * otherwise VRC6's counter. */

static unsigned vrc_reg(const NesCart *c, uint16_t a) {
    unsigned b0, b1;
    switch (c->info.mapper) {
    case 21: b0 = (a >> 1) | (a >> 6); b1 = (a >> 2) | (a >> 7); break;
    case 22: b0 = a >> 1;              b1 = a;                   break;
    case 25: b0 = (a >> 1) | (a >> 3); b1 = a | (a >> 2);        break;
    case 27: b0 = a;                   b1 = a >> 1;              break;
    default: b0 = a | (a >> 2);        b1 = (a >> 1) | (a >> 3); break;   /* 23 */
    }
    return (b0 & 1u) | ((b1 & 1u) << 1);
}


static void vrc_irq_clock(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_counter == 0xFF) {
        b->irq_counter = b->irq_latch;
        nc_irq_raise(c);
    } else {
        b->irq_counter++;
    }
}

static float vrc4_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (!b->irq_enabled) return 0.0f;
    if (b->irq_mode) {
        vrc_irq_clock(c);
    } else {
        b->irq_prescaler -= 3;   /* 341 PPU dots per scanline, 3 per CPU cycle */
        if (b->irq_prescaler <= 0) {
            b->irq_prescaler += 341;
            vrc_irq_clock(c);
        }
    }
    return 0.0f;
}

static void vrc_irq_write(NesCart *c, unsigned reg, uint8_t val) {
    NesBoard *b = &c->m.board;
    switch (reg) {
    case 0: b->irq_latch = (uint16_t)((b->irq_latch & 0xF0u) | (val & 0x0Fu)); break;
    case 1: b->irq_latch = (uint16_t)((b->irq_latch & 0x0Fu) | ((val & 0x0Fu) << 4)); break;
    case 2:
        b->irq_after   = val & 1u;
        b->irq_enabled = (val & 2u) != 0;
        b->irq_mode    = (val & 4u) != 0;
        if (b->irq_enabled) {
            b->irq_counter   = b->irq_latch;
            b->irq_prescaler = 341;
        }
        nc_irq_ack(c);
        break;
    case 3:
        nc_irq_ack(c);
        b->irq_enabled = b->irq_after;
        break;
    }
}

static void vrc4_update_prg(NesCart *c) {
    NesBoard *b = &c->m.board;
    bool swap = (b->regs[2] & 2u) != 0;
    nc_prg8(c, swap ? 2 : 0, b->regs[0]);
    nc_prg8(c, swap ? 0 : 2, nc_last_8k(c) - 1u);
    nc_prg8(c, 1, b->regs[1]);
    nc_prg8(c, 3, nc_last_8k(c));
}

static void vrc4_reset(NesCart *c) {
    board_reset(c);
    c->m.board.prg6_ram = true;
}

static bool vrc4_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    NesBoard *b = &c->m.board;
    unsigned reg = vrc_reg(c, addr);
    bool vrc2a = c->info.mapper == 22;
    switch (addr & 0xF000u) {
    case 0x8000: b->regs[0] = val & 0x1Fu; vrc4_update_prg(c); break;
    case 0x9000:
        if (vrc2a) nc_mirror_vhab(c, val & 1u);
        else if (reg < 2) nc_mirror_vhab(c, val);
        else if (reg == 2) { b->regs[2] = val; vrc4_update_prg(c); }
        break;
    case 0xA000: b->regs[1] = val & 0x1Fu; vrc4_update_prg(c); break;
    case 0xB000: case 0xC000: case 0xD000: case 0xE000: {
        int i = (int)(((addr & 0xF000u) - 0xB000u) >> 11) + (int)(reg >> 1);
        if (reg & 1u) b->chr[i] = (uint16_t)((b->chr[i] & 0x0Fu) | ((val & 0x1Fu) << 4));
        else          b->chr[i] = (uint16_t)((b->chr[i] & 0x1F0u) | (val & 0x0Fu));
        nc_chr1(c, i, vrc2a ? b->chr[i] >> 1 : b->chr[i]);
        break;
    }
    case 0xF000: if (!vrc2a) vrc_irq_write(c, reg, val); break;
    }
    return true;
}

static void vrc27_scanline(NesCart *c) {
    if (c->m.board.irq_enabled) vrc_irq_clock(c);
}

static const NesMapper vrc4a = BOARD(21, "VRC4a/VRC4c",
    .reset = vrc4_reset, .write = vrc4_write, .prg_ram = board_prg_ram, .tick = vrc4_tick);
static const NesMapper vrc2a = BOARD(22, "VRC2a",
    .reset = vrc4_reset, .write = vrc4_write, .prg_ram = board_prg_ram);
static const NesMapper vrc4 = BOARD(23, "VRC2b/VRC4",
    .reset = vrc4_reset, .write = vrc4_write, .prg_ram = board_prg_ram, .tick = vrc4_tick);
static const NesMapper vrc4b = BOARD(25, "VRC4b/VRC4d",
    .reset = vrc4_reset, .write = vrc4_write, .prg_ram = board_prg_ram, .tick = vrc4_tick);
static const NesMapper vrc4_27 = BOARD(27, "VRC4 clone (World Hero)",
    .reset = vrc4_reset, .write = vrc4_write, .prg_ram = board_prg_ram,
    .scanline = vrc27_scanline);

/* ── 33: Taito TC0190 ────────────────────────────────────────────────────── */

static bool tc0190_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    switch (addr & 0xA003u) {
    case 0x8000: nc_prg8(c, 0, val & 0x3Fu); nc_mirror_hv(c, val & 0x40u); break;
    case 0x8001: nc_prg8(c, 1, val & 0x3Fu); break;
    case 0x8002: nc_chr2(c, 0, val); break;
    case 0x8003: nc_chr2(c, 1, val); break;
    default:     nc_chr1(c, 4 + (addr & 3u), val); break;   /* $A000-$A003 */
    }
    return true;
}

static const NesMapper tc0190 = BOARD(33, "Taito TC0190",
    .reset = board_reset, .write = tc0190_write);

/* ── 64: Tengen RAMBO-1 ──────────────────────────────────────────────────── */

static void rambo_update(NesCart *c) {
    NesBoard *b = &c->m.board;
    uint8_t *r = b->regs;
    unsigned ch[8];
    if (b->cmd & 0x20u) {   /* K: 1 KB banks throughout */
        ch[0] = r[0]; ch[1] = r[8]; ch[2] = r[1]; ch[3] = r[9];
    } else {
        ch[0] = r[0] & 0xFEu; ch[1] = r[0] | 1u; ch[2] = r[1] & 0xFEu; ch[3] = r[1] | 1u;
    }
    ch[4] = r[2]; ch[5] = r[3]; ch[6] = r[4]; ch[7] = r[5];
    int inv = (b->cmd & 0x80u) ? 4 : 0;
    for (int i = 0; i < 8; i++) nc_chr1(c, i ^ inv, ch[i]);

    if (b->cmd & 0x40u) { nc_prg8(c, 0, r[15]); nc_prg8(c, 1, r[6]); nc_prg8(c, 2, r[7]); }
    else                { nc_prg8(c, 0, r[6]);  nc_prg8(c, 1, r[7]); nc_prg8(c, 2, r[15]); }
    nc_prg8(c, 3, nc_last_8k(c));
}

static void rambo_clock(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_reload || b->irq_counter == 0) {
        b->irq_counter = b->irq_latch;
        b->irq_reload  = false;
    } else {
        b->irq_counter--;
    }
    if (b->irq_counter == 0 && b->irq_enabled) nc_irq_raise(c);
}

static void rambo_reset(NesCart *c) {
    board_reset(c);
    NesBoard *b = &c->m.board;
    b->regs[6] = 0; b->regs[7] = 1; b->regs[15] = (uint8_t)(nc_last_8k(c) - 1u);
    rambo_update(c);
}

static bool rambo_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    NesBoard *b = &c->m.board;
    switch (addr & 0xE001u) {
    case 0x8000: b->cmd = val; rambo_update(c); break;
    case 0x8001: b->regs[b->cmd & 0x0Fu] = val; rambo_update(c); break;
    case 0xA000: nc_mirror_hv(c, val & 1u); break;
    case 0xC000: b->irq_latch = val; break;
    case 0xC001:
        b->irq_mode      = val & 1u;
        b->irq_reload    = true;
        b->irq_prescaler = 0;
        break;
    case 0xE000: b->irq_enabled = false; nc_irq_ack(c); break;
    case 0xE001: b->irq_enabled = true; break;
    }
    return true;
}

/* CPU-cycle mode: a clock every four cycles */
static float rambo_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_mode && ++b->irq_prescaler >= 4) {
        b->irq_prescaler = 0;
        rambo_clock(c);
    }
    return 0.0f;
}

static void rambo_scanline(NesCart *c) {
    if (!c->m.board.irq_mode) rambo_clock(c);
}

static const NesMapper rambo = BOARD(64, "Tengen RAMBO-1",
    .reset = rambo_reset, .write = rambo_write, .tick = rambo_tick, .scanline = rambo_scanline);

/* ── 69: Sunsoft FME-7: command at $8000, parameter at $A000 ─────────────── */

static bool fme7_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesBoard *b = &c->m.board;
    if (addr >= 0x6000 && addr < 0x8000) {
        if (!b->prg6_rom && b->prg6_ram) c->prg_ram[addr & 0x1FFFu] = val;
        return true;
    }
    if (addr < 0x8000) return false;
    if (addr < 0xA000) { b->cmd = val & 0x0Fu; return true; }
    if (addr >= 0xC000) return true;   /* 5B audio: not emulated */
    switch (b->cmd) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:
        nc_chr1(c, b->cmd, val);
        break;
    case 8:
        b->prg6_rom    = !(val & 0x40u);
        b->prg6_ram    = (val & 0xC0u) == 0xC0u;
        b->prg6_offset = ((val & 0x3Fu) % nc_prg_8k(c)) * 0x2000u;
        break;
    case 9: case 10: case 11: nc_prg8(c, b->cmd - 9, val & 0x3Fu); break;
    case 12: nc_mirror_vhab(c, val); break;
    case 13:
        b->irq_enabled  = val & 1u;
        b->irq_counting = (val & 0x80u) != 0;
        nc_irq_ack(c);
        break;
    case 14: b->irq_counter = (uint16_t)((b->irq_counter & 0xFF00u) | val); break;
    case 15: b->irq_counter = (uint16_t)((b->irq_counter & 0x00FFu) | (val << 8)); break;
    }
    return true;
}

static bool fme7_read(NesCart *c, uint16_t addr, uint8_t *val) {
    NesBoard *b = &c->m.board;
    if (addr < 0x6000) return false;
    if (b->prg6_rom)      *val = c->prg[b->prg6_offset + (addr & 0x1FFFu)];
    else if (b->prg6_ram) *val = c->prg_ram[addr & 0x1FFFu];
    else                  *val = (uint8_t)(addr >> 8);   /* open bus */
    return true;
}

static float fme7_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_counting && --b->irq_counter == 0xFFFFu && b->irq_enabled)
        nc_irq_raise(c);
    return 0.0f;
}

/* $6000-$7FFF goes through fme7_read/fme7_write: no prg_ram hook */
static const NesMapper fme7 = BOARD(69, "Sunsoft FME-7",
    .reset = board_reset, .write = fme7_write, .read = fme7_read, .tick = fme7_tick);

/* ── 70: Bandai 74161: PPPP CCCC ─────────────────────────────────────────── */

static bool bandai74_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    nc_prg16(c, 0, val >> 4);
    nc_chr8(c, val & 0x0Fu);
    return true;
}

static const NesMapper bandai74 = BOARD(70, "Bandai 74161",
    .reset = board_reset, .write = bandai74_write);

/* ── 71: Camerica: $C000 PRG, $9000 one-screen select (Fire Hawk) ────────── */

static bool camerica_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    if (addr >= 0xC000) nc_prg16(c, 0, val & 0x0Fu);
    else if (addr >= 0x9000 && addr < 0xA000)
        c->ppu->mirror = (val & 0x10u) ? RP2C02_MIRROR_SINGLE_B : RP2C02_MIRROR_SINGLE_A;
    return true;
}

static const NesMapper camerica = BOARD(71, "Camerica",
    .reset = board_reset, .write = camerica_write);

/* ── 78: Irem (Holy Diver) / Jaleco JF-16: CCCC MPPP ─────────────────────── */

static void irem78_reset(NesCart *c) {
    board_reset(c);
    NesBoard *b = &c->m.board;
    b->regs[15] = c->info.mirror == RP2C02_MIRROR_4SCREEN;   /* Holy Diver: H/V */
    if (b->regs[15]) c->ppu->mirror = RP2C02_MIRROR_HORIZONTAL;
}

static bool irem78_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    nc_prg16(c, 0, val & 7u);
    nc_chr8(c, val >> 4);
    if (c->m.board.regs[15])
        c->ppu->mirror = (val & 8u) ? RP2C02_MIRROR_VERTICAL : RP2C02_MIRROR_HORIZONTAL;
    else
        c->ppu->mirror = (val & 8u) ? RP2C02_MIRROR_SINGLE_B : RP2C02_MIRROR_SINGLE_A;
    return true;
}

static const NesMapper irem78 = BOARD(78, "Irem/Jaleco 74161",
    .reset = irem78_reset, .write = irem78_write);

/* ── 79, 113: AVE NINA-03/06: register at $4100 (A8 set) ────────────────── */

static bool nina_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x4100 || addr >= 0x6000 || (addr & 0x0100u) == 0) return false;
    if (c->info.mapper == 79) {
        nc_prg32(c, (val >> 3) & 1u);
        nc_chr8(c, val & 7u);
    } else {   /* MCPP PCCC */
        nc_prg32(c, (val >> 3) & 7u);
        nc_chr8(c, (val & 7u) | ((val >> 3) & 8u));
        nc_mirror_hv(c, !(val & 0x80u));
    }
    return true;
}

static const NesMapper nina = BOARD(79, "AVE NINA-03/06",
    .reset = board_reset32, .write = nina_write);
static const NesMapper nina_multi = BOARD(113, "NINA-03/06 multicart",
    .reset = board_reset32, .write = nina_write);

/* ── 87: Jaleco/Konami: CHR bank at $6000, bits swapped ──────────────────── */

static bool jaleco87_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x6000 || addr >= 0x8000) return false;
    nc_chr8(c, ((val & 1u) << 1) | ((val >> 1) & 1u));
    return true;
}

static const NesMapper jaleco87 = BOARD(87, "Jaleco/Konami CHR",
    .reset = board_reset32, .write = jaleco87_write);

/* ── 76, 88, 95, 206: Namco 108 family: $8000 select, $8001 data ───────── */

static void namco108_update(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    uint8_t mask = c->info.mapper == 95 ? 0x1Fu : 0x3Fu;   /* 95: bit 5 is the nametable */
    /* 88: CHR A16 is PPU A12 - the 2 KB banks in the first 64 KB, the
     * 1 KB banks in the second */
    uint8_t hi = c->info.mapper == 88 ? 0x40u : 0u;
    if (c->info.mapper == 76) {         /* 76: R2-R5 are 2 KB banks; R0-R1 unused */
        for (int i = 0; i < 4; i++) nc_chr2(c, i, r[2 + i] & 0x3Fu);
    } else {
        nc_chr2(c, 0, (r[0] & mask) >> 1);
        nc_chr2(c, 1, (r[1] & mask) >> 1);
        for (int i = 0; i < 4; i++) nc_chr1(c, 4 + i, (r[2 + i] & mask) | hi);
    }
    nc_prg8(c, 0, r[6] & 0x0Fu);
    nc_prg8(c, 1, r[7] & 0x0Fu);
    nc_prg8(c, 2, nc_last_8k(c) - 1u);
    nc_prg8(c, 3, nc_last_8k(c));
    if (c->info.mapper == 95) {
        uint8_t lo = (r[0] >> 5) & 1u, hi = (r[1] >> 5) & 1u;
        set_nt(c, lo, lo, hi, hi);
    }
}

static void namco108_reset(NesCart *c) {
    board_reset(c);
    c->m.board.regs[7] = 1;
    namco108_update(c);
}

/* nothing above $9FFF */
static bool namco108_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    NesBoard *b = &c->m.board;
    if (addr < 0xA000) {
        if (addr & 1u) { b->regs[b->cmd] = val; namco108_update(c); }
        else           b->cmd = val & 7u;
    }
    return true;
}

static const NesMapper namco3425 = BOARD(95, "Namco 3425",
    .reset = namco108_reset, .write = namco108_write,
    .nt_read = board_nt_read, .nt_write = board_nt_write);
static const NesMapper namco108 = BOARD(206, "Namco 108/118",
    .reset = namco108_reset, .write = namco108_write);
static const NesMapper namco3433 = BOARD(88, "Namco 3433/3443",
    .reset = namco108_reset, .write = namco108_write);
static const NesMapper namco3446 = BOARD(76, "Namco 3446",
    .reset = namco108_reset, .write = namco108_write);

/* ── 112: NTDEC / Asder ──────────────────────────────────────────────────── */

static void ntdec_update(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    nc_prg8(c, 0, r[0]);
    nc_prg8(c, 1, r[1]);
    nc_prg8(c, 2, nc_last_8k(c) - 1u);
    nc_prg8(c, 3, nc_last_8k(c));
    nc_chr2(c, 0, r[2] >> 1);
    nc_chr2(c, 1, r[3] >> 1);
    for (int i = 0; i < 4; i++) nc_chr1(c, 4 + i, r[4 + i]);
}

static void ntdec_reset(NesCart *c) {
    board_reset(c);
    c->m.board.regs[1] = 1;
    ntdec_update(c);
}

static bool ntdec_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    NesBoard *b = &c->m.board;
    switch (addr & 0xE001u) {
    case 0x8000: b->cmd = val & 7u; break;
    case 0xA000: b->regs[b->cmd] = val; ntdec_update(c); break;
    case 0xE000: nc_mirror_hv(c, val & 1u); break;
    default: break;   /* $C000: outer CHR bank (unused by single-chip carts) */
    }
    return true;
}

static const NesMapper ntdec = BOARD(112, "NTDEC/Asder",
    .reset = ntdec_reset, .write = ntdec_write);

/* ── 132: TXC 22211: registers at $4100-$4103, latch on $8000 writes ─────── */

static bool txc_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesBoard *b = &c->m.board;
    if (addr >= 0x4100 && addr <= 0x4103) { b->regs[addr & 3u] = val; return true; }
    if (addr < 0x8000) return false;
    nc_prg32(c, (b->regs[2] >> 2) & 1u);
    nc_chr8(c, b->regs[2] & 3u);
    return true;
}

static bool txc_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr != 0x4100) return false;
    *val = (uint8_t)((c->m.board.regs[1] ^ c->m.board.regs[2]) | 0x40u);
    return true;
}

static const NesMapper txc = BOARD(132, "TXC 22211",
    .reset = board_reset32, .write = txc_write, .read = txc_read);

/* ── 150, 243: Sachen 74LS374N: index at $4100, data at $4101 ────────────── */

static void sachen_update(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    unsigned chr;
    if (c->info.mapper == 150)
        chr = ((r[2] & 1u) << 3) | ((r[4] & 1u) << 2) | (r[6] & 3u);
    else
        chr = (r[2] & 1u) | ((r[4] & 1u) << 1) | ((r[6] & 3u) << 2);
    nc_prg32(c, r[5] & 7u);
    nc_chr8(c, chr);
    switch ((r[7] >> 1) & 3u) {
    case 0: set_nt(c, 0, 1, 0, 1); break;   /* vertical */
    case 1: set_nt(c, 0, 0, 1, 1); break;   /* horizontal */
    case 2: set_nt(c, 0, 1, 1, 1); break;
    case 3: set_nt(c, 1, 1, 1, 1); break;
    }
}

static void sachen_reset(NesCart *c) {
    board_reset32(c);
    sachen_update(c);
}

static bool sachen_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x4100 || addr >= 0x8000 || (addr & 0xC100u) != 0x4100u) return false;
    NesBoard *b = &c->m.board;
    if (addr & 1u) { b->regs[b->cmd] = val; sachen_update(c); }
    else           b->cmd = val & 7u;
    return true;
}

static bool sachen150_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr < 0x4100 || addr >= 0x6000 || (addr & 0xC100u) != 0x4100u) return false;
    *val = (uint8_t)(0x40u | (~c->m.board.cmd & 0x3Fu));
    return true;
}

static const NesMapper sachen150 = BOARD(150, "Sachen SA-015",
    .reset = sachen_reset, .write = sachen_write, .read = sachen150_read,
    .nt_read = board_nt_read, .nt_write = board_nt_write);
static const NesMapper sachen243 = BOARD(243, "Sachen SA-020A",
    .reset = sachen_reset, .write = sachen_write,
    .nt_read = board_nt_read, .nt_write = board_nt_write);

/* ── 180: UNROM with the switchable bank at $C000 ────────────────────────── */

static void unrom180_reset(NesCart *c) {
    board_reset(c);
    nc_prg16(c, 0, 0);
    nc_prg16(c, 1, 0);
}

static bool unrom180_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    nc_prg16(c, 1, val & 7u);
    return true;
}

static const NesMapper unrom180 = BOARD(180, "UNROM (fixed $8000)",
    .reset = unrom180_reset, .write = unrom180_write);

/* ── 184: Sunsoft-1: .HHH .LLL 4 KB CHR banks at $6000 ───────────────────── */

static bool sunsoft1_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x6000 || addr >= 0x8000) return false;
    nc_chr4(c, 0, val & 7u);
    nc_chr4(c, 1, ((val >> 4) & 7u) | 4u);
    return true;
}

static const NesMapper sunsoft1 = BOARD(184, "Sunsoft-1",
    .reset = board_reset32, .write = sunsoft1_write);

/* ── 185: CNROM whose CHR only answers to the right latch value ──────────── */

static bool cnrom185_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    c->m.board.chr_disabled = !((val & 3u) && val != 0x13u);
    return true;
}

static uint8_t cnrom185_chr_read(NesCart *c, uint16_t addr) {
    return c->m.board.chr_disabled ? 0xFF : nc_chr_win(c, addr);
}

static const NesMapper cnrom185 = BOARD(185, "CNROM + CHR protect",
    .reset = board_reset32, .write = cnrom185_write, .chr_read = cnrom185_chr_read);

/* ── 6, 8, 17: Front Fareast Magic Card copier formats ─────────────────────
 * Games copied from disk to a Magic Card's RAM.  Common registers:
 *   $42FE  bit 4: one-screen page        $42FF  bit 4: 0 vertical, 1 horizontal
 *   $4500  bit 3: the IRQ counter counts PPU A12 rises, not CPU cycles
 *   $4501  stop the IRQ counter, acknowledge
 *   $4502  counter low, $4503 counter high and start (both acknowledge)
 * The counter counts up and fires (and stops) when it wraps from $FFFF
 * to 0.
 *   6   UN1ROM + CHR switch: $8000-$FFFF ..PP PPCC, 16 KB PRG at $8000 (bank
 *       7 at $C000), 8 KB of 32 KB CHR RAM
 *   8   GNROM: ..PP ..CC, 32 KB PRG, 8 KB CHR
 *   17  8 KB PRG banks at $4504-$4507 (power-on: the last 32 KB), 1 KB CHR
 *       banks at $4510-$4517
 * Most carry a trainer that has to run at reset (nes_cart.c, boot_pc);
 * some put code in the card's RAM at $5000-$5FFF (Megami Tensei II's
 * trainer leaves a JMP at $503B for the game).  regs[0] the $8000 latch;
 * regs[1] $4500; the RAM is NesFfe's. */

static void ffe_reset(NesCart *c) {
    board_reset(c);   /* the RAM is kept, like PRG-RAM */
    c->m.board.prg6_ram = true;
    switch (c->info.mapper) {
    case 6:  nc_prg16(c, 0, 0); nc_prg16(c, 1, 7); break;
    case 8:  nc_prg32(c, 0); break;
    default:
        for (int i = 0; i < 4; i++) nc_prg8(c, i, nc_prg_8k(c) - 4u + (unsigned)i);
        break;
    }
}

static bool ffe_write(NesCart *c, uint16_t addr, uint8_t val) {
    NesBoard *b = &c->m.board;
    if (addr >= 0x8000) {
        b->regs[0] = val;
        if (c->info.mapper == 6) {
            nc_prg16(c, 0, (val >> 2) & 0x3Fu);
            nc_chr8(c, val & 3u);
        } else if (c->info.mapper == 8) {
            nc_prg32(c, (val >> 4) & 3u);
            nc_chr8(c, val & 3u);
        }
        return true;
    }
    switch (addr) {
    case 0x42FE:
        c->ppu->mirror = (val & 0x10u) ? RP2C02_MIRROR_SINGLE_B : RP2C02_MIRROR_SINGLE_A;
        return true;
    case 0x42FF: nc_mirror_hv(c, val & 0x10u); return true;
    case 0x4500: b->regs[1] = val; return true;
    case 0x4501: b->irq_enabled = false; nc_irq_ack(c); return true;
    case 0x4502:
        b->irq_counter = (uint16_t)((b->irq_counter & 0xFF00u) | val);
        nc_irq_ack(c);
        return true;
    case 0x4503:
        b->irq_counter = (uint16_t)((b->irq_counter & 0x00FFu) | (val << 8));
        b->irq_enabled = true;
        nc_irq_ack(c);
        return true;
    default: break;
    }
    if (c->info.mapper == 17) {
        if (addr >= 0x4504 && addr <= 0x4507) { nc_prg8(c, addr - 0x4504, val); return true; }
        if (addr >= 0x4510 && addr <= 0x4517) { nc_chr1(c, addr - 0x4510, val); return true; }
    }
    if (addr >= 0x5000 && addr < 0x6000) { c->m.ffe.ram[addr & 0x0FFFu] = val; return true; }
    return false;
}

static bool ffe_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr < 0x5000 || addr >= 0x6000) return false;
    *val = c->m.ffe.ram[addr & 0x0FFFu];
    return true;
}

static bool ffe_peek(const NesCart *c, uint16_t addr, uint8_t *val) {
    return ffe_read((NesCart *)c, addr, val);
}

static void ffe_irq_clock(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_enabled && ++b->irq_counter == 0) {
        b->irq_enabled = false;
        nc_irq_raise(c);
    }
}

static float ffe_tick(NesCart *c) {
    if (!(c->m.board.regs[1] & 8u)) ffe_irq_clock(c);
    return 0.0f;
}

/* $4500 bit 3: count PPU A12 rises (one a scanline) instead */
static void ffe_scanline(NesCart *c) {
    if (c->m.board.regs[1] & 8u) ffe_irq_clock(c);
}

static const NesMapper ffe6 = BOARD(6, "FFE Magic Card (UN1ROM)",
    .reset = ffe_reset, .write = ffe_write, .read = ffe_read, .peek = ffe_peek,
    .prg_ram = board_prg_ram, .tick = ffe_tick, .scanline = ffe_scanline);
static const NesMapper ffe8 = BOARD(8, "FFE Magic Card (GNROM)",
    .reset = ffe_reset, .write = ffe_write, .read = ffe_read, .peek = ffe_peek,
    .prg_ram = board_prg_ram, .tick = ffe_tick, .scanline = ffe_scanline);
static const NesMapper ffe17 = BOARD(17, "FFE Magic Card (8K/1K banks)",
    .reset = ffe_reset, .write = ffe_write, .read = ffe_read, .peek = ffe_peek,
    .prg_ram = board_prg_ram, .tick = ffe_tick, .scanline = ffe_scanline);

/* ── 13: CPROM: 16 KB CHR RAM, 4 KB at $0000 fixed, $1000 switched ──────── */

static void cprom_reset(NesCart *c) {
    board_reset32(c);
    nc_chr4(c, 0, 0);
    nc_chr4(c, 1, 0);
}

static bool cprom_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    nc_chr4(c, 1, val & 3u);
    return true;
}

static const NesMapper cprom = BOARD(13, "CPROM",
    .reset = cprom_reset, .write = cprom_write);

/* ── 15: K-1029 (100-in-1 Contra Function 16) ──────────────────────────────
 * $8000-$FFFF, A1-A0 the mode, data pMBB BBBB: B a 16 KB bank, M
 * horizontal mirroring, p the 8 KB half in mode 2.
 *   0  NROM-256: B&~1 at $8000, B|1 at $C000     1  UNROM: B, B|7
 *   2  NROM-64: 8 KB bank 2B+p everywhere        3  NROM-128: B twice
 * The wiki has CHR RAM write-protected in modes 0 and 3, but Pokemon Gold
 * fills it in mode 0 (blank screen otherwise): left writable.
 * regs[0] data, regs[1] mode. */

static void k1029_update(NesCart *c) {
    uint8_t  v = c->m.board.regs[0];
    unsigned bank = v & 0x3Fu;
    switch (c->m.board.regs[1] & 3u) {
    case 0: nc_prg16(c, 0, bank & ~1u); nc_prg16(c, 1, bank | 1u); break;
    case 1: nc_prg16(c, 0, bank);       nc_prg16(c, 1, bank | 7u); break;
    case 2:
        for (int i = 0; i < 4; i++) nc_prg8(c, i, bank * 2u + (v >> 7));
        break;
    case 3: nc_prg16(c, 0, bank);       nc_prg16(c, 1, bank);      break;
    }
    nc_mirror_hv(c, v & 0x40u);
}

static void k1029_reset(NesCart *c) {
    board_reset(c);
    k1029_update(c);
}

static bool k1029_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    c->m.board.regs[0] = val;
    c->m.board.regs[1] = addr & 3u;
    k1029_update(c);
    return true;
}

static const NesMapper k1029 = BOARD(15, "K-1029 multicart",
    .reset = k1029_reset, .write = k1029_write);

/* ── 29: Sealie Computing: ...P PPCC, 16 KB at $8000, 8 KB of 32 KB CHR RAM ─ */

static void sealie_reset(NesCart *c) {
    board_reset(c);
    c->m.board.prg6_ram = true;
}

static bool sealie_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    nc_prg16(c, 0, (val >> 2) & 7u);
    nc_chr8(c, val & 3u);
    return true;
}

static const NesMapper sealie = BOARD(29, "Sealie Computing",
    .reset = sealie_reset, .write = sealie_write, .prg_ram = board_prg_ram);

/* ── 30: UNROM 512: MCCP PPPP ───────────────────────────────────────────────
 * 16 KB at $8000 (the last at $C000), 8 KB of 32 KB CHR RAM, and on the
 * one-screen board (nes_cart.c maps the header's choice to SINGLE_A) the
 * page.  The self-flashing board (battery bit) decodes only $C000-$FFFF
 * and has no bus conflicts; flash writes are not emulated. */

static bool unrom512_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    if (c->info.has_battery) {
        if (addr < 0xC000) return true;
    } else {
        val &= nc_rom_at(c, addr);
    }
    nc_prg16(c, 0, val & 0x1Fu);
    nc_chr8(c, (val >> 5) & 3u);
    if (c->info.mirror == RP2C02_MIRROR_SINGLE_A || c->info.mirror == RP2C02_MIRROR_SINGLE_B)
        c->ppu->mirror = (val & 0x80u) ? RP2C02_MIRROR_SINGLE_B : RP2C02_MIRROR_SINGLE_A;
    return true;
}

static const NesMapper unrom512 = BOARD(30, "UNROM 512",
    .reset = board_reset, .write = unrom512_write);

/* ── 31: NSF-style 4 KB banks: $5000-$5FFF, A2-A0 the window ────────────── */

static void m31_reset(NesCart *c) {
    board_reset(c);
    c->m.board.prg6_ram = true;
    for (int i = 0; i < 8; i++) c->m.board.regs[i] = (uint8_t)(0xF8u | (unsigned)i);
}

static bool m31_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x5000 || addr >= 0x6000) return false;
    c->m.board.regs[addr & 7u] = val;
    return true;
}

static uint8_t m31_prg_read(const NesCart *c, uint16_t addr) {
    unsigned bank = c->m.board.regs[(addr >> 12) & 7u] % (nc_prg_8k(c) * 2u);
    return c->prg[bank * 0x1000u + (addr & 0x0FFFu)];
}

static const NesMapper m31 = BOARD(31, "NSF-style 4K banks",
    .reset = m31_reset, .write = m31_write, .prg_ram = board_prg_ram,
    .prg_read = m31_prg_read);

/* ── 32: Irem G-101 ─────────────────────────────────────────────────────────
 *   $8000-$8FFF  8 KB PRG at $8000 (or $C000)    $A000-$AFFF  8 KB at $A000
 *   $9000-$9FFF  bit 0 horizontal mirroring, bit 1 swap $8000/$C000
 *   $B000-$B007  1 KB CHR banks
 * regs[0] $8000, regs[1] $A000, regs[2] $9000.  (Major League's board
 * wires one-screen mirroring: NES 2.0 submapper 1, not told apart here.) */

static void g101_update(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    bool swap = (r[2] & 2u) != 0;
    nc_prg8(c, swap ? 2 : 0, r[0]);
    nc_prg8(c, swap ? 0 : 2, nc_last_8k(c) - 1u);
    nc_prg8(c, 1, r[1]);
    nc_prg8(c, 3, nc_last_8k(c));
}

static void g101_reset(NesCart *c) {
    board_reset(c);
    c->m.board.regs[1] = 1;
    c->m.board.prg6_ram = true;
    g101_update(c);
}

static bool g101_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    uint8_t *r = c->m.board.regs;
    switch (addr & 0xF000u) {
    case 0x8000: r[0] = val & 0x1Fu; g101_update(c); break;
    case 0x9000: r[2] = val; nc_mirror_hv(c, val & 1u); g101_update(c); break;
    case 0xA000: r[1] = val & 0x1Fu; g101_update(c); break;
    case 0xB000: nc_chr1(c, addr & 7u, val); break;
    default: break;
    }
    return true;
}

static const NesMapper g101 = BOARD(32, "Irem G-101",
    .reset = g101_reset, .write = g101_write, .prg_ram = board_prg_ram);

/* ── 36: TXC 01-22000-400 (Strike Wolf, Policeman) ─────────────────────────
 *   $4200 (mask $E200)  .... CCCC  8 KB CHR
 *   $4100 (mask $E103)  RR = RR + 1 (increment mode) or PP (inverted in
 *                       invert mode); reads ..RR .... (the rest open bus)
 *   $4101  bit 4 invert mode     $4102  ..PP .... PP     $4103  bit 4 increment mode
 *   $8000-$FFFF         RR picks the 32 KB PRG bank
 * regs[0] RR, regs[1] PP, regs[2] invert, regs[3] increment. */

static bool txc36_write(NesCart *c, uint16_t addr, uint8_t val) {
    uint8_t *r = c->m.board.regs;
    if (addr >= 0x8000) { nc_prg32(c, r[0] & 3u); return true; }
    if (addr >= 0x6000) return false;
    bool took = false;
    if ((addr & 0xE200u) == 0x4200u) { nc_chr8(c, val & 0x0Fu); took = true; }
    if ((addr & 0xE100u) == 0x4100u) {
        switch (addr & 3u) {
        case 0: r[0] = r[3] ? (uint8_t)((r[0] + 1u) & 3u) : (uint8_t)((r[2] ? ~r[1] : r[1]) & 3u); break;
        case 1: r[2] = (val >> 4) & 1u; break;
        case 2: r[1] = (val >> 4) & 3u; break;
        case 3: r[3] = (val >> 4) & 1u; break;
        }
        took = true;
    }
    return took;
}

static bool txc36_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr >= 0x6000 || (addr & 0xE100u) != 0x4100u) return false;
    *val = (uint8_t)(((addr >> 8) & 0xCFu) | ((c->m.board.regs[0] & 3u) << 4));
    return true;
}

static bool txc36_peek(const NesCart *c, uint16_t addr, uint8_t *val) {
    return txc36_read((NesCart *)c, addr, val);
}

static const NesMapper txc36 = BOARD(36, "TXC 01-22000-400",
    .reset = board_reset32, .write = txc36_write, .read = txc36_read, .peek = txc36_peek);

/* ── 38: Bit Corp PCI556 (Crime Busters): $7000-$7FFF ....CCPP ────────────── */

static bool pci556_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x7000 || addr >= 0x8000) return false;
    nc_prg32(c, val & 3u);
    nc_chr8(c, (val >> 2) & 3u);
    return true;
}

static const NesMapper pci556 = BOARD(38, "Bit Corp PCI556",
    .reset = board_reset32, .write = pci556_write);

/* ── 39: Study & Game 32-in-1: 32 KB PRG bank at $8000-$FFFF ─────────────── */

static bool sg32_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    nc_prg32(c, val);
    return true;
}

static const NesMapper sg32 = BOARD(39, "Study & Game 32-in-1",
    .reset = board_reset32, .write = sg32_write);

/* ── 40: NTDEC 2722 (SMB2J pirate) ──────────────────────────────────────────
 * 8 KB banks 6 at $6000, 4, 5, (switched), 7.  $8000-$9FFF stops and
 * clears the IRQ counter (and acknowledges), $A000-$BFFF starts it,
 * $E000-$FFFF picks the bank at $C000.  The counter fires 4096 CPU cycles
 * after it starts. */

static void ntdec2722_reset(NesCart *c) {
    board_reset(c);
    nc_prg8(c, 0, 4);
    nc_prg8(c, 1, 5);
    nc_prg8(c, 2, 0);
    nc_prg8(c, 3, 7);
    c->m.board.prg6_offset = (6u % nc_prg_8k(c)) * 0x2000u;
}

static bool ntdec2722_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x6000) return false;
    if (addr < 0x8000) return true;   /* ROM */
    NesBoard *b = &c->m.board;
    switch (addr & 0xE000u) {
    case 0x8000: b->irq_enabled = false; b->irq_counter = 0; nc_irq_ack(c); break;
    case 0xA000: b->irq_enabled = true; break;
    case 0xE000: nc_prg8(c, 2, val & 7u); break;
    default: break;
    }
    return true;
}

static bool ntdec2722_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr < 0x6000) return false;
    *val = c->prg[c->m.board.prg6_offset + (addr & 0x1FFFu)];
    return true;
}

static float ntdec2722_tick(NesCart *c) {
    NesBoard *b = &c->m.board;
    if (b->irq_enabled && ++b->irq_counter == 4096) {
        b->irq_enabled = false;
        nc_irq_raise(c);
    }
    return 0.0f;
}

static const NesMapper ntdec2722 = BOARD(40, "NTDEC 2722",
    .reset = ntdec2722_reset, .write = ntdec2722_write, .read = ntdec2722_read,
    .tick = ntdec2722_tick);

/* ── 68: Sunsoft-4 ──────────────────────────────────────────────────────────
 *   $8000/$9000/$A000/$B000  2 KB CHR banks
 *   $C000/$D000  CHR ROM 1 KB banks used as nametables (bit 7 forced on)
 *   $E000  .... R.MM: R nametables from CHR ROM; MM V, H, one-screen A, B
 *   $F000  ...E PPPP: 16 KB PRG at $8000 (the last at $C000), E PRG-RAM
 * regs[0] $C000, regs[1] $D000, regs[2] $E000.  (Nantettatte!! Baseball's
 * option ROM cartridge and licensing timer are not emulated.) */

/* The CIRAM page (0/1) a nametable quadrant gets from MM */
static unsigned sunsoft4_page(const NesCart *c, unsigned q) {
    switch (c->m.board.regs[2] & 3u) {
    case 0:  return q & 1u;
    case 1:  return q >> 1;
    case 2:  return 0;
    default: return 1;
    }
}

static uint8_t sunsoft4_nt_read(NesCart *c, uint16_t addr) {
    unsigned p = sunsoft4_page(c, (addr >> 10) & 3u);
    if (c->m.board.regs[2] & 0x10u) {
        unsigned bank = (c->m.board.regs[p] | 0x80u) % nc_chr_1k(c);
        return c->chr[bank * 0x400u + (addr & 0x3FFu)];
    }
    return c->ppu->vram[p * 0x400u + (addr & 0x3FFu)];
}

static void sunsoft4_nt_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (c->m.board.regs[2] & 0x10u) return;   /* ROM */
    c->ppu->vram[sunsoft4_page(c, (addr >> 10) & 3u) * 0x400u + (addr & 0x3FFu)] = val;
}

static void sunsoft4_reset(NesCart *c) {
    board_reset(c);
    c->m.board.regs[2] = c->info.mirror == RP2C02_MIRROR_VERTICAL ? 0 : 1;
}

static bool sunsoft4_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    NesBoard *b = &c->m.board;
    switch (addr & 0xF000u) {
    case 0x8000: case 0x9000: case 0xA000: case 0xB000:
        nc_chr2(c, (int)((addr - 0x8000u) >> 12), val);
        break;
    case 0xC000: b->regs[0] = val; break;
    case 0xD000: b->regs[1] = val; break;
    case 0xE000: b->regs[2] = val; break;
    default:
        nc_prg16(c, 0, val & 0x0Fu);
        b->prg6_ram = (val & 0x10u) != 0;
        break;
    }
    return true;
}

static const NesMapper sunsoft4 = BOARD(68, "Sunsoft-4",
    .reset = sunsoft4_reset, .write = sunsoft4_write, .prg_ram = board_prg_ram,
    .nt_read = sunsoft4_nt_read, .nt_write = sunsoft4_nt_write);

/* ── 75: Konami VRC1 ────────────────────────────────────────────────────────
 *   $8000/$A000/$C000  8 KB PRG banks ($E000 the last)
 *   $9000  .... .BAM: M horizontal mirroring; A, B bit 4 of the CHR banks
 *   $E000/$F000  4 KB CHR banks at $0000/$1000, low 4 bits
 * regs[0] $9000, regs[1] $E000, regs[2] $F000. */

static void vrc1_chr(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    nc_chr4(c, 0, (r[1] & 0x0Fu) | ((r[0] & 2u) << 3));
    nc_chr4(c, 1, (r[2] & 0x0Fu) | ((r[0] & 4u) << 2));
}

static bool vrc1_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    uint8_t *r = c->m.board.regs;
    switch (addr & 0xF000u) {
    case 0x8000: nc_prg8(c, 0, val & 0x0Fu); break;
    case 0xA000: nc_prg8(c, 1, val & 0x0Fu); break;
    case 0xC000: nc_prg8(c, 2, val & 0x0Fu); break;
    case 0x9000: r[0] = val; nc_mirror_hv(c, val & 1u); vrc1_chr(c); break;
    case 0xE000: r[1] = val; vrc1_chr(c); break;
    case 0xF000: r[2] = val; vrc1_chr(c); break;
    default: break;
    }
    return true;
}

static const NesMapper vrc1 = BOARD(75, "Konami VRC1",
    .reset = board_reset, .write = vrc1_write);

/* ── 80, 82: Taito X1-005 and X1-017 ───────────────────────────────────────
 * Registers at $7EF0-$7EFF (X1-005 ignores A7: also $7E70-$7E7F):
 *   $7EF0/$7EF1  2 KB CHR banks (bit 0 ignored)   $7EF2-$7EF5  1 KB CHR banks
 *   $7EF6  bit 0 mirroring: 0 vertical, 1 horizontal; X1-017 bit 1 swaps
 *          the 2 KB and 1 KB halves
 *   80     $7EF8/$7EF9 = $A3 enables 128 bytes of RAM at $7F00 (mirrored
 *          at $7F80); $7EFA/B, $7EFC/D, $7EFE/F 8 KB PRG at $8000, $A000, $C000
 *   82     $7EF7 = $CA, $7EF8 = $69, $7EF9 = $84 enable RAM at $6000-$67FF,
 *          $6800-$6FFF, $7000-$73FF; $7EFA-$7EFC PRG banks in bits 5-2
 *          (its IRQ, which no game uses, is not emulated)
 * $E000 is the last bank.  The RAM is the cart's PRG-RAM (battery-backed).
 * regs[0-5] CHR, regs[6] $7EF6, regs[7-9] the RAM enables. */

static void taito_x1_chr(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    int big = (c->info.mapper == 82 && (r[6] & 2u)) ? 1 : 0;   /* 2 KB banks' half */
    nc_chr2(c, big * 2,     r[0] >> 1);
    nc_chr2(c, big * 2 + 1, r[1] >> 1);
    for (int i = 0; i < 4; i++) nc_chr1(c, (1 - big) * 4 + i, r[2 + i]);
}

static bool taito_x1_ram_ok(const NesCart *c, uint16_t addr) {
    const uint8_t *r = c->m.board.regs;
    if (c->info.mapper == 80) return addr >= 0x7F00 && r[8] == 0xA3u;
    if (addr < 0x6800) return r[7] == 0xCAu;
    if (addr < 0x7000) return r[8] == 0x69u;
    if (addr < 0x7400) return r[9] == 0x84u;
    return false;
}

static uint8_t *taito_x1_ram(NesCart *c, uint16_t addr) {
    return &c->prg_ram[c->info.mapper == 80 ? (addr & 0x7Fu) : (addr & 0x1FFFu)];
}

static bool taito_x1_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x6000 || addr >= 0x8000) return addr >= 0x8000;
    uint8_t *r = c->m.board.regs;
    bool x1005 = c->info.mapper == 80;
    uint16_t reg = x1005 ? (uint16_t)(addr | 0x80u) : addr;
    if (reg >= 0x7EF0 && reg <= 0x7EFF) {
        unsigned n = reg & 0x0Fu;
        if (n <= 5) { r[n] = val; taito_x1_chr(c); }
        else if (n == 6) { r[6] = val; nc_mirror_hv(c, val & 1u); taito_x1_chr(c); }
        else if (x1005) {
            if (n == 8 || n == 9) r[8] = val;
            else if (n >= 0xA) nc_prg8(c, (int)((n - 0xA) >> 1), val & 0x3Fu);
        } else {
            if (n <= 9) r[n] = val;
            else if (n <= 0xC) nc_prg8(c, (int)(n - 0xA), (val >> 2) & 0x0Fu);
        }
        return true;
    }
    if (taito_x1_ram_ok(c, addr)) *taito_x1_ram(c, addr) = val;
    return true;
}

static bool taito_x1_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr < 0x6000 || !taito_x1_ram_ok(c, addr)) return false;
    *val = *taito_x1_ram(c, addr);
    return true;
}

static bool taito_x1_peek(const NesCart *c, uint16_t addr, uint8_t *val) {
    return taito_x1_read((NesCart *)c, addr, val);
}

static const NesMapper taito_x1005 = BOARD(80, "Taito X1-005",
    .reset = board_reset, .write = taito_x1_write, .read = taito_x1_read,
    .peek = taito_x1_peek);
static const NesMapper taito_x1017 = BOARD(82, "Taito X1-017",
    .reset = board_reset, .write = taito_x1_write, .read = taito_x1_read,
    .peek = taito_x1_peek);

/* ── 163: Nanjing FC-001 ────────────────────────────────────────────────────
 *   $5000 (mask $FF00)  C... PPPP: PRG A18-A15; C auto-switches the CHR
 *                       RAM's 4 KB halves: CHR A12 = PPU A9 at the last
 *                       nametable fetch (top half of the screen from the
 *                       left table, bottom half from the right)
 *   $5200               .... ..PP: PRG A20-A19
 *   $5300               .... .A.B: A clear forces PRG A16-A15 to 11; B swaps
 *                       data bits 0 and 1 of writes to $5000-$5200
 *   $5100/$5101 (mask $FF01)  .... .F.E: $5100 latches F, $5101 flips it
 *                       when E is set; read at $5100 (mask $F300) bit 2 = !F
 * 32 KB PRG, 8 KB CHR RAM, PRG-RAM, mirroring from the solder pads.
 * regs[0] $5000, regs[1] $5200, regs[2] $5300, regs[3] F, regs[4] the A9
 * latch. */

static void nanjing_prg(NesCart *c) {
    uint8_t *r = c->m.board.regs;
    unsigned bank = ((unsigned)(r[1] & 3u) << 4) | (r[0] & 0x0Fu);
    if (!(r[2] & 4u)) bank |= 3u;
    nc_prg32(c, bank);
}

static void nanjing_reset(NesCart *c) {
    board_reset(c);
    c->m.board.prg6_ram = true;
    nanjing_prg(c);
}

static bool nanjing_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr >= 0x6000) return addr >= 0x8000;   /* $8000+: ROM; $6000: PRG-RAM */
    uint8_t *r = c->m.board.regs;
    if (addr < 0x5000) return false;
    unsigned page = addr & 0xFF00u;
    if (page <= 0x5200 && (r[2] & 1u))
        val = (uint8_t)((val & 0xFCu) | ((val & 1u) << 1) | ((val >> 1) & 1u));
    switch (page) {
    case 0x5000: r[0] = val; nanjing_prg(c); break;
    case 0x5100:
        if (!(addr & 1u))   r[3] = (val >> 2) & 1u;
        else if (val & 1u)  r[3] ^= 1u;
        break;
    case 0x5200: r[1] = val; nanjing_prg(c); break;
    case 0x5300: r[2] = val; nanjing_prg(c); break;
    default: break;
    }
    return true;
}

static bool nanjing_read(NesCart *c, uint16_t addr, uint8_t *val) {
    if (addr >= 0x6000 || (addr & 0xF300u) != 0x5100u) return false;
    *val = (uint8_t)(((addr >> 8) & ~4u) | (c->m.board.regs[3] ? 0u : 4u));
    return true;
}

static bool nanjing_peek(const NesCart *c, uint16_t addr, uint8_t *val) {
    return nanjing_read((NesCart *)c, addr, val);
}

/* A13 rises at the tile fetch and stays up through the attribute fetch
 * after it: only the former latches */
static uint8_t nanjing_nt_read(NesCart *c, uint16_t addr) {
    if ((addr & 0x3FFu) < 0x3C0u) c->m.board.regs[4] = (addr >> 9) & 1u;
    return board_nt_read(c, addr);
}

static uint8_t nanjing_chr_read(NesCart *c, uint16_t addr) {
    if (c->m.board.regs[0] & 0x80u)
        addr = (uint16_t)((addr & 0x0FFFu) | (c->m.board.regs[4] << 12));
    return c->chr[addr & 0x1FFFu];
}

static const NesMapper nanjing = BOARD(163, "Nanjing FC-001",
    .reset = nanjing_reset, .write = nanjing_write, .read = nanjing_read,
    .peek = nanjing_peek, .prg_ram = board_prg_ram,
    .nt_read = nanjing_nt_read, .nt_write = board_nt_write, .chr_read = nanjing_chr_read);

/* ── 72: Jaleco JF-17: PC.. CCCC (bus conflicts) ────────────────────────────
 * P set: 16 KB PRG at $8000 from the low bits; C set: 8 KB CHR from them.
 * The last 16 KB at $C000.  (The uPD7756 voice chip, bits 5-4: not emulated.) */

static bool jf17_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    if (val & 0x80u) nc_prg16(c, 0, val & 0x0Fu);
    if (val & 0x40u) nc_chr8(c, val & 0x0Fu);
    return true;
}

static const NesMapper jf17 = BOARD(72, "Jaleco JF-17",
    .reset = board_reset, .write = jf17_write);

/* ── 77: Irem (Napoleon Senki): CCCC PPPP ──────────────────────────────────
 * 32 KB PRG, 2 KB CHR ROM at PPU $0000; $0800-$1FFF is 6 KB of the board's
 * 8 KB RAM (kept after the CHR ROM, as TQROM's), its last 2 KB the
 * four-screen nametables the PPU keeps. */

static void irem77_reset(NesCart *c) {
    board_reset32(c);
    if (c->chr_is_ram) return;   /* a dump without its CHR ROM: plain CHR RAM */
    uint32_t ram = nc_chr_size(c);
    nc_chr2(c, 0, 0);
    for (int i = 2; i < 8; i++) c->chr_off[i] = ram + (uint32_t)i * 0x400u;
    c->chr_wmask = 0xFCu;
}

static bool irem77_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    val &= nc_rom_at(c, addr);
    nc_prg32(c, val & 0x0Fu);
    if (!c->chr_is_ram) nc_chr2(c, 0, val >> 4);
    return true;
}

static const NesMapper irem77 = BOARD(77, "Irem 74161/32",
    .reset = irem77_reset, .write = irem77_write);

/* ── 89, 93, 152: Sunsoft-2 and kin (bus conflicts on 89 and 93) ──────────
 *   89   CPPP MCCC  16 KB PRG at $8000, 8 KB CHR (C bit 3 is bit 7), one-screen M
 *   93   .PPP ...E  16 KB PRG at $8000; E (CHR RAM enable) not emulated
 *   152  MPPP CCCC  16 KB PRG at $8000, 8 KB CHR, one-screen M
 * The last 16 KB at $C000. */

static bool sunsoft2_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x8000) return false;
    unsigned m = c->info.mapper;
    if (m != 152) val &= nc_rom_at(c, addr);
    nc_prg16(c, 0, (val >> 4) & 7u);
    if (m == 93) return true;
    bool page;
    if (m == 89) { nc_chr8(c, ((val >> 4) & 8u) | (val & 7u)); page = val & 0x08u; }
    else         { nc_chr8(c, val & 0x0Fu);                    page = val & 0x80u; }
    c->ppu->mirror = page ? RP2C02_MIRROR_SINGLE_B : RP2C02_MIRROR_SINGLE_A;
    return true;
}

static const NesMapper sunsoft2_89 = BOARD(89, "Sunsoft-2 (Sunsoft-3 board)",
    .reset = board_reset, .write = sunsoft2_write);
static const NesMapper sunsoft2_93 = BOARD(93, "Sunsoft-2 (Sunsoft-3R board)",
    .reset = board_reset, .write = sunsoft2_write);
static const NesMapper taito152 = BOARD(152, "Bandai/Taito 74161 + one-screen",
    .reset = board_reset, .write = sunsoft2_write);

/* ── 140: Jaleco JF-11/JF-14: $6000-$7FFF ..PP CCCC ───────────────────────── */

static bool jf11_write(NesCart *c, uint16_t addr, uint8_t val) {
    if (addr < 0x6000 || addr >= 0x8000) return false;
    nc_prg32(c, (val >> 4) & 3u);
    nc_chr8(c, val & 0x0Fu);
    return true;
}

static const NesMapper jf11 = BOARD(140, "Jaleco JF-11/JF-14",
    .reset = board_reset32, .write = jf11_write);

/* ── 111: GTROM (Cheapocabra) ───────────────────────────────────────────────
 * $5000-$5FFF and $7000-$7FFF: GRNC PPPP.  32 KB PRG page P of a 512 KB
 * SST39SF040 flash; C picks the 8 KB of the board's 32 KB RAM at PPU $0000,
 * N one of its last two 8 KB as the PPU's whole $2000-$3EFF (four screens
 * and the bonus RAM above $3000); R and G light the LEDs when clear.
 * The flash's commands come through $8000-$FFFF, $D555 and $AAAA being its
 * $5555 and $2AAA whatever the page; programs and erases finish at once.
 * regs[0] the register, regs[1] the command step, regs[2] software ID mode
 * (regs[3..4] the PRG bytes the ID replaces). */

enum { FL_IDLE, FL_AA, FL_55, FL_PROGRAM, FL_ERASE, FL_ERASE_AA, FL_ERASE_55 };

static void gtrom_update(NesCart *c) {
    uint8_t r = c->m.board.regs[0];
    nc_prg32(c, r & 0x0Fu);
    nc_chr8(c, (r >> 4) & 1u);
}

static void gtrom_id(NesCart *c, bool on);

static void gtrom_reset(NesCart *c) {
    gtrom_id(c, false);
    board_reset(c);
    gtrom_update(c);
}

static uint8_t gtrom_nt_read(NesCart *c, uint16_t addr) {
    return c->chr[0x4000u + ((c->m.board.regs[0] >> 5) & 1u) * 0x2000u + (addr & 0x1FFFu)];
}

static void gtrom_nt_write(NesCart *c, uint16_t addr, uint8_t val) {
    c->chr[0x4000u + ((c->m.board.regs[0] >> 5) & 1u) * 0x2000u + (addr & 0x1FFFu)] = val;
}

/* Software ID: the manufacturer and device bytes at chip addresses 0 and 1
 * (only page 0's first bytes are read in that mode). */
static void gtrom_id(NesCart *c, bool on) {
    uint8_t *r = c->m.board.regs;
    if (on == (r[2] != 0)) return;
    if (on) { r[3] = c->prg[0]; r[4] = c->prg[1]; c->prg[0] = 0xBF; c->prg[1] = 0xB7; }
    else    { c->prg[0] = r[3]; c->prg[1] = r[4]; }
    r[2] = on;
}

static bool gtrom_write(NesCart *c, uint16_t addr, uint8_t val) {
    uint8_t *r = c->m.board.regs;
    if ((addr & 0xD000u) == 0x5000u) {           /* $5000-$5FFF, $7000-$7FFF */
        r[0] = val;
        gtrom_update(c);
        return true;
    }
    if (addr < 0x8000) return false;
    uint32_t size = nc_prg_size(c);
    uint32_t chip = ((r[0] & 0x0Fu) * 0x8000u + (addr & 0x7FFFu)) % size;
    unsigned cmd = addr & 0x7FFFu;
    switch (r[1]) {
    case FL_PROGRAM:
        if (!r[2]) { c->prg[chip] &= val; c->flash_dirty = true; }
        r[1] = FL_IDLE;
        return true;
    case FL_IDLE: case FL_ERASE:
        if (cmd == 0x5555 && val == 0xAA) { r[1] = r[1] == FL_ERASE ? FL_ERASE_AA : FL_AA; return true; }
        break;
    case FL_AA: case FL_ERASE_AA:
        if (cmd == 0x2AAA && val == 0x55) { r[1] = r[1] == FL_ERASE_AA ? FL_ERASE_55 : FL_55; return true; }
        break;
    case FL_55:
        if (cmd == 0x5555) {
            if (val == 0xA0) { r[1] = FL_PROGRAM; return true; }
            if (val == 0x80) { r[1] = FL_ERASE; return true; }
            if (val == 0x90) { gtrom_id(c, true); r[1] = FL_IDLE; return true; }
            if (val == 0xF0) { gtrom_id(c, false); r[1] = FL_IDLE; return true; }
        }
        break;
    case FL_ERASE_55:
        if (val == 0x30) {                       /* a 4 KB sector */
            memset(c->prg + (chip & ~0xFFFu), 0xFF, 0x1000);
            c->flash_dirty = true;
        } else if (val == 0x10 && cmd == 0x5555) {   /* the whole chip */
            memset(c->prg, 0xFF, size);
            c->flash_dirty = true;
        }
        r[1] = FL_IDLE;
        return true;
    default: break;
    }
    if (val == 0xF0) gtrom_id(c, false);         /* exit ID mode / reset */
    r[1] = FL_IDLE;
    return true;
}

static void gtrom_dump(const NesCart *c, char *buf, size_t len) {
    const uint8_t *r = c->m.board.regs;
    snprintf(buf, len, "reg=%02X prg=%u chr=%u nt=%u led red=%s green=%s flash step=%u%s%s\n",
             r[0], r[0] & 15u, (r[0] >> 4) & 1u, (r[0] >> 5) & 1u,
             r[0] & 0x40u ? "off" : "on", r[0] & 0x80u ? "off" : "on", r[1],
             r[2] ? " id" : "", c->flash_dirty ? " (written)" : "");
}

static const NesMapper gtrom = { 111, "GTROM (Cheapocabra)",
    .reset = gtrom_reset, .write = gtrom_write, .nt_read = gtrom_nt_read,
    .nt_write = gtrom_nt_write, .nt_full = true, .dump = gtrom_dump };

/* ────────────────────────────────────────────────────────────────────────── */

const NesMapper *const nes_boards[] = {
    &ffe6, &ffe8, &colordreams, &cprom, &k1029, &bandai, &ffe17, &ss88006, &n163,
    &vrc4a, &vrc2a, &vrc4, &vrc4b, &vrc4_27, &sealie, &unrom512, &m31, &g101, &tc0190,
    &txc36, &pci556, &sg32, &ntdec2722, &rambo, &fme7, &bandai74,
    &camerica, &irem78, &nina, &nina_multi, &jaleco87, &namco3425, &namco108,
    &ntdec, &txc, &sachen150, &sachen243, &unrom180, &sunsoft1, &cnrom185,
    &sunsoft4, &vrc1, &taito_x1005, &taito_x1017, &namco3433, &nanjing,
    &jf17, &irem77, &sunsoft2_89, &sunsoft2_93, &taito152, &jf11, &namco3446,
    &bandai159, &gtrom,
    NULL,
};

