/* GEMU's PC BIOS: INT 10h for the MDA, the Hercules card (its text mode),
 * the CGA and the EGA, one colour and one monochrome adapter at a time.
 *
 * Which adapter a mode set reaches goes by the mode: 7 the monochrome
 * one, the others the colour one (as DOS's MODE MONO / MODE CO80 expect;
 * the equipment word's video bits follow).  The EGA's modes are set from
 * the IBM EGA's register values, which are the hardware's facts: the
 * monitor's timing, the memory map.  The EGA keeps no BIOS of its own
 * here: its fonts are loaded from the ones the machine has. */
#include "pcbios_priv.h"
#include "cgafont8x8.h"
#include "mdafont8x14.h"
#include <stdarg.h>
#include <string.h>

/* ── The ROM's tables ───────────────────────────────────────────────────── */

/* INT 1Dh at F000:F0A4: the 6845's registers for 40x25, 80x25, graphics
 * and the monochrome adapter; the modes' buffer lengths, columns and mode
 * register values. */
static const uint8_t video_table[] = {
    0x38, 0x28, 0x2D, 0x0A, 0x1F, 0x06, 0x19, 0x1C, 0x02, 0x07, 0x06, 0x07, 0, 0, 0, 0,
    0x71, 0x50, 0x5A, 0x0A, 0x1F, 0x06, 0x19, 0x1C, 0x02, 0x07, 0x06, 0x07, 0, 0, 0, 0,
    0x38, 0x28, 0x2D, 0x0A, 0x7F, 0x06, 0x64, 0x70, 0x02, 0x01, 0x06, 0x07, 0, 0, 0, 0,
    0x61, 0x50, 0x52, 0x0F, 0x19, 0x06, 0x19, 0x19, 0x02, 0x0D, 0x0B, 0x0C, 0, 0, 0, 0,
    0x00, 0x08, 0x00, 0x10, 0x00, 0x40, 0x00, 0x40,     /* 2K, 4K, 16K, 16K */
    40, 40, 80, 80, 40, 40, 80, 80,
    0x2C, 0x28, 0x2D, 0x29, 0x2A, 0x2E, 0x1E, 0x29,
};

/* The EGA's modes: 64 bytes each - columns, rows - 1, character height,
 * page size; sequencer 1-4; miscellaneous output; CRTC 0-18h; attribute
 * 0-13h; graphics controller 0-8.  Entries 0-7 the modes, 8-0Ah unused,
 * 0Bh-0Ch the font load (unused), 0Dh-0Eh modes 0Dh/0Eh, 0Fh-10h modes
 * 0Fh/10h with 64K, 11h-12h with more, 13h-16h modes 0-3 on the ECD. */
#define EGA_PARMS_N 23
static const uint8_t ega_parms[EGA_PARMS_N][64] = {
#define TXT40_200 0x28,0x18,0x08,0x00,0x08, 0x0B,0x03,0x00,0x03, 0x23, \
    0x37,0x27,0x2D,0x37,0x31,0x15,0x04,0x11,0x00,0x07,0x06,0x07,0x00,0x00,0x00,0x00, \
    0xE1,0x24,0xC7,0x14,0x08,0xE0,0xF0,0xA3,0xFF, \
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, \
    0x08,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x0E,0x00,0xFF
#define TXT80_200 0x50,0x18,0x08,0x00,0x10, 0x01,0x03,0x00,0x03, 0x23, \
    0x70,0x4F,0x5C,0x2F,0x5F,0x07,0x04,0x11,0x00,0x07,0x06,0x07,0x00,0x00,0x00,0x00, \
    0xE1,0x24,0xC7,0x28,0x08,0xE0,0xF0,0xA3,0xFF, \
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, \
    0x08,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x0E,0x00,0xFF
#define CGA320 0x28,0x18,0x08,0x00,0x40, 0x0B,0x03,0x00,0x02, 0x23, \
    0x37,0x27,0x2D,0x37,0x30,0x14,0x04,0x11,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00, \
    0xE1,0x24,0xC7,0x14,0x00,0xE0,0xF0,0xA2,0xFF, \
    0x00,0x13,0x15,0x17,0x02,0x04,0x06,0x07,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, \
    0x01,0x00,0x03,0x00, 0x00,0x00,0x00,0x00,0x00,0x30,0x0F,0x00,0xFF
#define UNUSED 0x28,0x18,0x08,0x00,0x40, 0x00,0x00,0x00,0x03, 0x23, \
    0x37,0x27,0x2D,0x37,0x31,0x15,0x04,0x11,0x00,0x07,0x06,0x07,0x00,0x00,0x00,0x00, \
    0xE1,0x24,0xC7,0x14,0x08,0xE0,0xF0,0xA3,0xFF, \
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, \
    0x08,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x0E,0x00,0xFF
#define TXT40_350 0x28,0x18,0x0E,0x00,0x08, 0x0B,0x03,0x00,0x03, 0xA7, \
    0x2D,0x27,0x2B,0x2D,0x28,0x6D,0x6C,0x1F,0x00,0x0D,0x06,0x07,0x00,0x00,0x00,0x00, \
    0x5E,0x2B,0x5D,0x14,0x0F,0x5E,0x0A,0xA3,0xFF, \
    0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F, \
    0x08,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x0E,0x00,0xFF
#define TXT80_350 0x50,0x18,0x0E,0x00,0x10, 0x01,0x03,0x00,0x03, 0xA7, \
    0x5B,0x4F,0x53,0x37,0x51,0x5B,0x6C,0x1F,0x00,0x0D,0x06,0x07,0x00,0x00,0x00,0x00, \
    0x5E,0x2B,0x5D,0x28,0x0F,0x5E,0x0A,0xA3,0xFF, \
    0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F, \
    0x08,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x0E,0x00,0xFF
    { TXT40_200 }, { TXT40_200 }, { TXT80_200 }, { TXT80_200 }, { CGA320 }, { CGA320 },
    { 0x50,0x18,0x08,0x00,0x40, 0x01,0x01,0x00,0x06, 0x23,
      0x70,0x4F,0x59,0x2D,0x5E,0x06,0x04,0x11,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,
      0xE0,0x23,0xC7,0x28,0x00,0xDF,0xEF,0xC2,0xFF,
      0x00,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,
      0x01,0x00,0x01,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x0D,0x00,0xFF },
    { 0x50,0x18,0x0E,0x00,0x10, 0x00,0x03,0x00,0x03, 0xA6,
      0x60,0x4F,0x56,0x3A,0x51,0x60,0x70,0x1F,0x00,0x0D,0x0B,0x0C,0x00,0x00,0x00,0x00,
      0x5E,0x2E,0x5D,0x28,0x0D,0x5E,0x6E,0xA3,0xFF,
      0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x10,0x18,0x18,0x18,0x18,0x18,0x18,0x18,
      0x0E,0x00,0x0F,0x08, 0x00,0x00,0x00,0x00,0x00,0x10,0x0A,0x00,0xFF },
    { UNUSED }, { UNUSED }, { UNUSED },
    { 0x50,0x18,0x08,0x00,0x10, 0x01,0x04,0x00,0x07, 0x23,
      0x70,0x4F,0x5C,0x2F,0x5F,0x07,0x04,0x11,0x00,0x07,0x06,0x07,0x00,0x00,0x00,0x00,
      0xE1,0x24,0xC7,0x28,0x08,0xE0,0xF0,0xA3,0xFF,
      0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x00,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x04,0x00,0xFF },
    { 0x50,0x18,0x0E,0x00,0x10, 0x00,0x04,0x00,0x07, 0xA6,
      0x60,0x4F,0x56,0x3A,0x51,0x60,0x70,0x1F,0x00,0x0D,0x0B,0x0C,0x00,0x00,0x00,0x00,
      0x5E,0x2E,0x5D,0x28,0x0D,0x5E,0x6E,0xA3,0xFF,
      0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x0E,0x00,0x0F,0x08, 0x00,0x00,0x00,0x00,0x00,0x00,0x04,0x00,0xFF },
    { 0x28,0x18,0x08,0x00,0x20, 0x0B,0x0F,0x00,0x06, 0x23,
      0x37,0x27,0x2D,0x37,0x30,0x14,0x04,0x11,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0xE1,0x24,0xC7,0x14,0x00,0xE0,0xF0,0xE3,0xFF,
      0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
      0x01,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x0F,0xFF },
    { 0x50,0x18,0x08,0x00,0x40, 0x01,0x0F,0x00,0x06, 0x23,
      0x70,0x4F,0x59,0x2D,0x5E,0x06,0x04,0x11,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0xE0,0x23,0xC7,0x28,0x00,0xDF,0xEF,0xE3,0xFF,
      0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
      0x01,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x0F,0xFF },
    { 0x50,0x18,0x0E,0x00,0x80, 0x05,0x0F,0x00,0x00, 0xA2,
      0x60,0x4F,0x56,0x1A,0x50,0xE0,0x70,0x1F,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x5E,0x2E,0x5D,0x14,0x0D,0x5E,0x6E,0x8B,0xFF,
      0x00,0x08,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x18,0x00,0x00,
      0x0B,0x00,0x05,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x07,0x0F,0xFF },
    { 0x50,0x18,0x0E,0x00,0x80, 0x05,0x0F,0x00,0x00, 0xA7,
      0x5B,0x4F,0x53,0x17,0x50,0xBA,0x6C,0x1F,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x5E,0x2B,0x5D,0x14,0x0F,0x5F,0x0A,0x8B,0xFF,
      0x00,0x01,0x00,0x00,0x04,0x07,0x00,0x00,0x00,0x01,0x00,0x00,0x04,0x07,0x00,0x00,
      0x01,0x00,0x05,0x00, 0x00,0x00,0x00,0x00,0x00,0x10,0x07,0x0F,0xFF },
    { 0x50,0x18,0x0E,0x00,0x80, 0x01,0x0F,0x00,0x06, 0xA2,
      0x60,0x4F,0x56,0x3A,0x50,0x60,0x70,0x1F,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x5E,0x2E,0x5D,0x28,0x0D,0x5E,0x6E,0xE3,0xFF,
      0x00,0x08,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x18,0x00,0x00,
      0x0B,0x00,0x05,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x0F,0xFF },
    { 0x50,0x18,0x0E,0x00,0x80, 0x01,0x0F,0x00,0x06, 0xA7,
      0x5B,0x4F,0x53,0x37,0x52,0x00,0x6C,0x1F,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x5E,0x2B,0x5D,0x28,0x0F,0x5F,0x0A,0xE3,0xFF,
      0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,
      0x01,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x0F,0xFF },
    { TXT40_350 }, { TXT40_350 }, { TXT80_350 }, { TXT80_350 },
#undef TXT40_200
#undef TXT80_200
#undef CGA320
#undef UNUSED
#undef TXT40_350
#undef TXT80_350
};

/* An entry's fields. */
enum { P_COLS = 0, P_ROWS = 1, P_CHAR = 2, P_PAGE = 3, P_SEQ = 5, P_MISC = 9,
       P_CRTC = 10, P_ATTR = 35, P_GC = 55 };

void pcbios_video_rom(PcBios *b) {
    memcpy(b->rom + ROM_VIDEO_TABLE, video_table, sizeof video_table);
    memcpy(b->rom + ROM_FONT8_LOW, cgafont8x8, 128 * 8);
    memcpy(b->rom + ROM_FONT8, cgafont8x8, 256 * 8);
    memcpy(b->rom + ROM_FONT14, mdafont8x14, 256 * 14);
    memcpy(b->rom + ROM_EGA_PARMS, ega_parms, sizeof ega_parms);
    /* 40:A8's table: the parameters; no palette save area, no fonts */
    uint8_t *p = b->rom + ROM_EGA_SAVEPTR;
    memset(p, 0, 28);
    p[0] = ROM_EGA_PARMS & 0xFF; p[1] = ROM_EGA_PARMS >> 8; p[2] = 0x00; p[3] = 0xF0;
    b->rom[ROM_FONT9_FIX] = 0;
}

/* ── The adapters ───────────────────────────────────────────────────────── */

static bool mono_card(PcBiosVideo v, const PcBios *b) {
    return v == PCBIOS_VIDEO_MDA || v == PCBIOS_VIDEO_HERCULES ||
           (v == PCBIOS_VIDEO_EGA && b->cfg.ega_monitor == PCBIOS_EGA_MONO);
}

/* The adapter on the monochrome (or colour) monitor, or NONE. */
static PcBiosVideo card(const PcBios *b, bool mono) {
    if (b->cfg.video != PCBIOS_VIDEO_NONE && mono_card(b->cfg.video, b) == mono) return b->cfg.video;
    if (b->cfg.video2 != PCBIOS_VIDEO_NONE && mono_card(b->cfg.video2, b) == mono) return b->cfg.video2;
    return PCBIOS_VIDEO_NONE;
}

static uint8_t cur_mode(PcBios *b) { return bda8(b, BDA_MODE) & 0x7F; }
/* The monochrome monitor's modes: text, and the EGA's graphics. */
static bool mono_mode(uint8_t m) { return m == 7 || m == 0x0F; }
/* The adapter the current mode is on. */
static PcBiosVideo cur_card(PcBios *b) { return card(b, mono_mode(cur_mode(b))); }
static bool cur_ega(PcBios *b) { return cur_card(b) == PCBIOS_VIDEO_EGA; }

static bool text_mode(uint8_t m) { return m <= 3 || m == 7; }
static bool cga_gfx(uint8_t m) { return m >= 4 && m <= 6; }
static bool planar(uint8_t m) { return m >= 0x0D && m <= 0x10; }

static uint16_t cols(PcBios *b) { return bda16(b, BDA_COLS); }
static unsigned rows(PcBios *b) { return cur_ega(b) ? bda8(b, BDA_ROWS) + 1u : 25u; }
static unsigned char_height(PcBios *b) {
    if (cur_ega(b)) return bda8(b, BDA_CHAR_HEIGHT);
    return cur_mode(b) == 7 ? 14 : 8;
}
static uint32_t regen(PcBios *b) {
    uint8_t m = cur_mode(b);
    return m == 7 ? 0xB0000u : planar(m) ? 0xA0000u : 0xB8000u;
}
static uint16_t crtc_port(PcBios *b) { return bda16(b, BDA_CRTC); }

static void crtc_w(PcBios *b, uint8_t reg, uint8_t v) {
    uint16_t p = crtc_port(b);
    outb(b, p, reg);
    outb(b, (uint16_t)(p + 1), v);
}
static void seq_w(PcBios *b, uint8_t i, uint8_t v) { outb(b, 0x3C4, i); outb(b, 0x3C5, v); }
static void gc_w(PcBios *b, uint8_t i, uint8_t v)  { outb(b, 0x3CE, i); outb(b, 0x3CF, v); }
static void attr_w(PcBios *b, uint8_t i, uint8_t v) {
    (void)inb(b, (uint16_t)(crtc_port(b) + 6));     /* the flip-flop to the index */
    outb(b, 0x3C0, i);
    outb(b, 0x3C0, v);
    outb(b, 0x3C0, 0x20);                           /* the palette back to the display */
}

static const uint8_t *ega_entry(PcBios *b, uint8_t mode) {
    unsigned e;
    bool big = b->cfg.ega_memory_kb > 64;
    if (mode <= 3) e = b->cfg.ega_monitor == PCBIOS_EGA_ECD ? 0x13u + mode : mode;
    else if (mode <= 7) e = mode;
    else if (mode == 0x0F) e = big ? 0x11 : 0x0F;
    else if (mode == 0x10) e = big ? 0x12 : 0x10;
    else e = mode;      /* 0Dh, 0Eh */
    return b->rom + ROM_EGA_PARMS + e * 64;
}

/* ── The cursor ─────────────────────────────────────────────────────────── */

static uint32_t page_base(PcBios *b, uint8_t page) {
    return regen(b) + (uint32_t)page * bda16(b, BDA_PAGE_SIZE);
}

static void hw_cursor(PcBios *b) {
    uint8_t page = bda8(b, BDA_PAGE);
    if (!text_mode(cur_mode(b))) return;
    uint16_t pos = bda16(b, BDA_CURSOR + 2 * page);
    unsigned a = bda16(b, BDA_PAGE_START) / 2 + (pos >> 8) * cols(b) + (pos & 0xFF);
    crtc_w(b, 0x0E, (uint8_t)(a >> 8));
    crtc_w(b, 0x0F, (uint8_t)a);
}

static void set_cursor(PcBios *b, uint8_t page, uint8_t row, uint8_t col) {
    bda_w16(b, BDA_CURSOR + 2 * (page & 7), (uint16_t)(row << 8 | col));
    if (page == bda8(b, BDA_PAGE)) hw_cursor(b);
}

static void set_cursor_type(PcBios *b, uint16_t cx) {
    bda_w16(b, BDA_CURSOR_TYPE, cx);
    uint8_t start = cx >> 8, end = (uint8_t)cx;
    if (cur_ega(b)) {
        unsigned h = char_height(b);
        if ((start & 0x60) == 0x20) {   /* off: below the character */
            start = 0x1E;
            end = 0;
        } else if (!(bda8(b, BDA_EGA_INFO) & 0x01) && h > 8 && (start & 0x1F) <= 7 && end <= 7) {
            /* CGA shapes, scaled to the taller cell (06 07: 0B 0C) */
            if ((start & 0x1F) >= 4) start = (uint8_t)(start + h - 9);
            if (end >= 4) end = (uint8_t)(end + h - 9);
        }
    }
    crtc_w(b, 0x0A, start);
    crtc_w(b, 0x0B, end);
}

/* ── Mode sets ──────────────────────────────────────────────────────────── */

static void equip_video(PcBios *b, bool mono, uint8_t mode) {
    uint16_t e = bda16(b, BDA_EQUIP);
    uint16_t bits = mono ? 0x30 : (mode == 0 || mode == 1) ? 0x10 : 0x20;
    bda_w16(b, BDA_EQUIP, (uint16_t)((e & ~0x30u) | bits));
}

static void load_font(PcBios *b, const uint8_t *font, unsigned height, unsigned first,
                      unsigned count, uint8_t block, const uint8_t *mode_parms) {
    seq_w(b, 2, 0x04);              /* plane 2, sequential */
    seq_w(b, 4, 0x07);
    gc_w(b, 4, 0x02);
    gc_w(b, 5, 0x00);
    gc_w(b, 6, 0x04);               /* A0000h, 64K */
    uint32_t base = 0xA0000u + (uint32_t)(block & 3) * 0x4000u;
    for (unsigned ch = 0; ch < count; ch++)
        for (unsigned r = 0; r < 32; r++)
            wr8(b, base + (first + ch) * 32 + r, r < height ? font[ch * height + r] : 0);
    seq_w(b, 2, mode_parms[P_SEQ + 1]);
    seq_w(b, 4, mode_parms[P_SEQ + 3]);
    gc_w(b, 4, mode_parms[P_GC + 4]);
    gc_w(b, 5, mode_parms[P_GC + 5]);
    gc_w(b, 6, mode_parms[P_GC + 6]);
}

static void set_mode_ega(PcBios *b, uint8_t mode, bool clear) {
    const uint8_t *p = ega_entry(b, mode);
    uint16_t crtc = (p[P_MISC] & 1) ? 0x3D4 : 0x3B4;
    bda_w16(b, BDA_CRTC, crtc);
    seq_w(b, 0, 0x01);
    for (int i = 0; i < 4; i++) seq_w(b, (uint8_t)(i + 1), p[P_SEQ + i]);
    outb(b, 0x3C2, p[P_MISC]);
    seq_w(b, 0, 0x03);
    for (int i = 0; i < 25; i++) crtc_w(b, (uint8_t)i, p[P_CRTC + i]);
    (void)inb(b, (uint16_t)(crtc + 6));
    for (int i = 0; i < 20; i++) {
        outb(b, 0x3C0, (uint8_t)i);
        outb(b, 0x3C0, p[P_ATTR + i]);
    }
    for (int i = 0; i < 9; i++) gc_w(b, (uint8_t)i, p[P_GC + i]);

    unsigned h = p[P_CHAR];
    if (clear) {
        if (text_mode(mode)) {
            uint32_t a = mode == 7 ? 0xB0000u : 0xB8000u;
            for (uint32_t i = 0; i < 0x8000; i += 2) {
                wr8(b, a + i, 0x20);
                wr8(b, a + i + 1, 0x07);
            }
        } else if (planar(mode)) {
            for (uint32_t i = 0; i < 0x10000; i++) wr8(b, 0xA0000u + i, 0);
        } else {
            for (uint32_t i = 0; i < 0x4000; i++) wr8(b, 0xB8000u + i, 0);
        }
    }
    if (text_mode(mode))
        load_font(b, h == 14 ? mdafont8x14 : cgafont8x8, h, 0, 256, 0, p);
    (void)inb(b, (uint16_t)(crtc + 6));
    outb(b, 0x3C0, 0x20);           /* the display on */

    bda_w16(b, BDA_COLS, p[P_COLS]);
    bda_w16(b, BDA_PAGE_SIZE, (uint16_t)(p[P_PAGE] | p[P_PAGE + 1] << 8));
    bda_w8(b, BDA_ROWS, p[P_ROWS]);
    bda_w16(b, BDA_CHAR_HEIGHT, (uint16_t)h);
    static const uint8_t mem_bits[4] = { 0x00, 0x20, 0x40, 0x60 };
    unsigned mi = b->cfg.ega_memory_kb >= 256 ? 3 : b->cfg.ega_memory_kb >= 192 ? 2
                : b->cfg.ega_memory_kb >= 128 ? 1 : 0;
    bda_w8(b, BDA_EGA_INFO, (uint8_t)((clear ? 0 : 0x80) | mem_bits[mi] |
                                      (b->cfg.ega_monitor == PCBIOS_EGA_MONO ? 0x02 : 0)));
    bda_w8(b, BDA_EGA_SWITCHES, b->cfg.ega_switches);
    wr16(b, BDA + BDA_SAVE_PTR, ROM_EGA_SAVEPTR);
    wr16(b, BDA + BDA_SAVE_PTR + 2, 0xF000);
    /* graphics characters: INT 43h */
    wr16(b, 0x43 * 4, h == 14 ? ROM_FONT14 : ROM_FONT8);
    wr16(b, 0x43 * 4 + 2, 0xF000);
}

static void set_mode_6845(PcBios *b, uint8_t mode, bool clear, bool mono) {
    const uint8_t *t = b->rom + ROM_VIDEO_TABLE;
    uint16_t base = mono ? 0x3B4 : 0x3D4;
    uint8_t reg = video_table[64 + 16 + mode];
    bda_w16(b, BDA_CRTC, base);
    outb(b, (uint16_t)(base + 4), (uint8_t)(reg & ~0x08));     /* the picture off */
    const uint8_t *crtc = t + 16 * (mono ? 3 : mode <= 1 ? 0 : mode <= 3 ? 1 : 2);
    for (int i = 0; i < 16; i++) crtc_w(b, (uint8_t)i, crtc[i]);
    if (clear) {
        uint32_t a = mono ? 0xB0000u : 0xB8000u, n = mono ? 0x1000u : 0x4000u;
        for (uint32_t i = 0; i < n; i += 2) {
            wr8(b, a + i, text_mode(mode) ? 0x20 : 0);
            wr8(b, a + i + 1, text_mode(mode) ? 0x07 : 0);
        }
    }
    outb(b, (uint16_t)(base + 4), reg);
    uint8_t pal = mode == 6 ? 0x3F : 0x30;
    if (!mono) outb(b, 0x3D9, pal);
    bda_w8(b, BDA_MODE_REG, reg);
    bda_w8(b, BDA_PALETTE, pal);
    bda_w16(b, BDA_COLS, video_table[64 + 8 + mode]);
    static const uint16_t page_size[4] = { 0x800, 0x1000, 0x4000, 0x4000 };
    bda_w16(b, BDA_PAGE_SIZE, mono ? 0x1000 : page_size[mode >> 1]);
}

static void set_mode(PcBios *b, uint8_t al) {
    uint8_t mode = al & 0x7F;
    bool clear = !(al & 0x80);
    bool mono = mono_mode(mode);
    PcBiosVideo v = card(b, mono);
    if (v == PCBIOS_VIDEO_NONE) {           /* no such adapter: the other's text */
        mono = !mono;
        mode = mono ? 7 : 2;
        v = card(b, mono);
        if (v == PCBIOS_VIDEO_NONE) return;
    }
    if (v == PCBIOS_VIDEO_EGA) {
        if (mode > 7 && mode < 0x0D) return;
        if (mode > 0x10) return;
        if (mono && mode != 7 && mode != 0x0F) mode = 7;
        set_mode_ega(b, mode, clear);
    } else {
        if (v != PCBIOS_VIDEO_CGA) mode = 7;
        else if (mode > 6) return;
        set_mode_6845(b, mode, clear, v != PCBIOS_VIDEO_CGA);
    }
    equip_video(b, mono, mode);
    bda_w8(b, BDA_MODE, mode);
    bda_w16(b, BDA_PAGE_START, 0);
    for (int i = 0; i < 8; i++) bda_w16(b, BDA_CURSOR + 2 * i, 0);
    bda_w8(b, BDA_PAGE, 0);
    if (v == PCBIOS_VIDEO_EGA) {
        crtc_w(b, 0x0C, 0);
        crtc_w(b, 0x0D, 0);
    }
    set_cursor_type(b, mono ? 0x0B0C : 0x0607);
    hw_cursor(b);
}

void pcbios_video_init(PcBios *b) {
    bda_w8(b, BDA_MODE, 3);
    /* the other monitor's adapter first, the primary last: it is current */
    PcBiosVideo order[2] = { b->cfg.video2, b->cfg.video };
    for (int i = 0; i < 2; i++) {
        if (order[i] == PCBIOS_VIDEO_NONE) continue;
        set_mode(b, mono_card(order[i], b) ? 7 : 3);
    }
}

/* ── Text ───────────────────────────────────────────────────────────────── */

static uint32_t cell(PcBios *b, uint8_t page, unsigned row, unsigned col) {
    return page_base(b, page) + (row * cols(b) + col) * 2u;
}

/* ── Graphics ───────────────────────────────────────────────────────────── */

static uint32_t cga_addr(unsigned x, unsigned y, unsigned bits) {
    return 0xB8000u + (y & 1) * 0x2000u + (y >> 1) * 80u + x * bits / 8u;
}

/* The EGA's write mode 0 with set/reset: color's planes into the mask's
 * bits (XOR when bit 7). */
static void ega_put(PcBios *b, uint32_t a, uint8_t mask, uint8_t color) {
    gc_w(b, 0, color & 0x0F);
    gc_w(b, 1, 0x0F);
    gc_w(b, 3, (color & 0x80) ? 0x18 : 0x00);
    gc_w(b, 8, mask);
    (void)rd8(b, a);                /* the latches */
    wr8(b, a, 0xFF);
    gc_w(b, 0, 0);
    gc_w(b, 1, 0);
    gc_w(b, 3, 0);
    gc_w(b, 8, 0xFF);
}

static uint8_t ega_get(PcBios *b, uint32_t a, unsigned bit) {
    uint8_t c = 0;
    for (uint8_t p = 0; p < 4; p++) {
        gc_w(b, 4, p);
        if (rd8(b, a) & (0x80 >> bit)) c |= (uint8_t)(1 << p);
    }
    gc_w(b, 4, 0);
    return c;
}

static void put_pixel(PcBios *b, uint8_t page, unsigned x, unsigned y, uint8_t color) {
    uint8_t m = cur_mode(b);
    if (cga_gfx(m)) {
        unsigned bits = m == 6 ? 1 : 2;
        uint32_t a = cga_addr(x, y, bits);
        unsigned sh = bits == 1 ? 7 - (x & 7) : (3 - (x & 3)) * 2;
        uint8_t mask = (uint8_t)((bits == 1 ? 1 : 3) << sh), v = rd8(b, a);
        uint8_t c = (uint8_t)((color & (bits == 1 ? 1 : 3)) << sh);
        wr8(b, a, (color & 0x80) ? (uint8_t)(v ^ c) : (uint8_t)((v & ~mask) | c));
    } else if (planar(m)) {
        uint32_t a = page_base(b, page) + y * cols(b) + x / 8;
        ega_put(b, a, (uint8_t)(0x80 >> (x & 7)), color);
    }
}

static uint8_t get_pixel(PcBios *b, uint8_t page, unsigned x, unsigned y) {
    uint8_t m = cur_mode(b);
    if (cga_gfx(m)) {
        unsigned bits = m == 6 ? 1 : 2;
        unsigned sh = bits == 1 ? 7 - (x & 7) : (3 - (x & 3)) * 2;
        return (uint8_t)((rd8(b, cga_addr(x, y, bits)) >> sh) & (bits == 1 ? 1 : 3));
    }
    if (planar(m)) return ega_get(b, page_base(b, page) + y * cols(b) + x / 8, x & 7);
    return 0;
}

/* The glyph of ch in the current graphics mode's font: 8 or 14 rows. */
static uint32_t glyph(PcBios *b, uint8_t ch) {
    if (planar(cur_mode(b))) {
        uint32_t f = lin(rd16(b, 0x43 * 4 + 2), rd16(b, 0x43 * 4));
        return f + ch * char_height(b);
    }
    if (ch < 0x80) return 0xFFA6Eu + ch * 8u;
    return lin(rd16(b, 0x1F * 4 + 2), rd16(b, 0x1F * 4)) + (ch - 0x80u) * 8u;
}

/* A character cell's top-left byte and the bytes a row takes. */
static void gfx_char(PcBios *b, uint8_t page, unsigned row, unsigned col, uint8_t ch, uint8_t color) {
    uint8_t m = cur_mode(b);
    unsigned h = char_height(b);
    uint32_t g = glyph(b, ch);
    for (unsigned r = 0; r < h; r++) {
        uint8_t bits = rd8(b, g + r);
        unsigned y = row * h + r;
        if (m == 6) {
            uint32_t a = cga_addr(col * 8, y, 1);
            wr8(b, a, (color & 0x80) ? (uint8_t)(rd8(b, a) ^ bits) : bits);
        } else if (cga_gfx(m)) {
            uint16_t w = 0;
            for (int i = 0; i < 8; i++)
                if (bits & (0x80 >> i)) w |= (uint16_t)((color & 3) << (14 - 2 * i));
            uint32_t a = cga_addr(col * 8, y, 2);
            if (color & 0x80) {
                wr8(b, a, (uint8_t)(rd8(b, a) ^ (w >> 8)));
                wr8(b, a + 1, (uint8_t)(rd8(b, a + 1) ^ w));
            } else {
                wr8(b, a, (uint8_t)(w >> 8));
                wr8(b, a + 1, (uint8_t)w);
            }
        } else if (planar(m)) {
            uint32_t a = page_base(b, page) + y * cols(b) + col;
            if (color & 0x80) {
                ega_put(b, a, bits, color);
            } else {
                ega_put(b, a, bits, color & 0x0F);
                ega_put(b, a, (uint8_t)~bits, 0);
            }
        }
    }
}

static uint8_t gfx_read_char(PcBios *b, uint8_t page, unsigned row, unsigned col) {
    unsigned h = char_height(b);
    uint8_t cellb[16];
    for (unsigned r = 0; r < h && r < 16; r++) {
        uint8_t v = 0;
        for (unsigned i = 0; i < 8; i++)
            if (get_pixel(b, page, col * 8 + i, row * h + r)) v |= (uint8_t)(0x80 >> i);
        cellb[r] = v;
    }
    for (unsigned ch = 0; ch < 256; ch++) {
        uint32_t g = glyph(b, (uint8_t)ch);
        unsigned r = 0;
        while (r < h && rd8(b, g + r) == cellb[r]) r++;
        if (r == h) return (uint8_t)ch;
    }
    return 0;
}

/* ── Scrolling ──────────────────────────────────────────────────────────── */

/* Copy a character row's band of columns [c0, c1] from row src to dst, or
 * blank it (src < 0). */
static void gfx_row(PcBios *b, unsigned dst, int src, unsigned c0, unsigned c1, uint8_t fill) {
    uint8_t m = cur_mode(b);
    unsigned h = char_height(b);
    uint8_t page = bda8(b, BDA_PAGE);
    for (unsigned r = 0; r < h; r++) {
        unsigned yd = dst * h + r, ys = (unsigned)src * h + r;
        if (cga_gfx(m)) {
            unsigned per = m == 6 ? 1 : 2;
            for (unsigned c = c0 * per; c < (c1 + 1) * per; c++) {
                uint32_t d = cga_addr(0, yd, 1) + c;
                wr8(b, d, src < 0 ? fill : rd8(b, cga_addr(0, ys, 1) + c));
            }
        } else if (planar(m)) {
            uint32_t d = page_base(b, page) + yd * cols(b), s = page_base(b, page) + ys * cols(b);
            if (src < 0) {
                gc_w(b, 0, fill & 0x0F);
                gc_w(b, 1, 0x0F);
                for (unsigned c = c0; c <= c1; c++) wr8(b, d + c, 0);
                gc_w(b, 0, 0);
                gc_w(b, 1, 0);
            } else {
                gc_w(b, 5, 0x01);   /* write mode 1: the latches */
                for (unsigned c = c0; c <= c1; c++) {
                    (void)rd8(b, s + c);
                    wr8(b, d + c, 0);
                }
                gc_w(b, 5, 0x00);
            }
        }
    }
}

static void scroll(PcBios *b, int lines, uint8_t attr, unsigned r0, unsigned c0,
                   unsigned r1, unsigned c1) {
    unsigned nr = rows(b), nc = cols(b);
    if (r1 >= nr) r1 = nr - 1;
    if (c1 >= nc) c1 = nc - 1;
    if (r0 > r1 || c0 > c1) return;
    unsigned height = r1 - r0 + 1;
    unsigned n = lines < 0 ? (unsigned)-lines : (unsigned)lines;
    if (n == 0 || n > height) n = height;
    bool up = lines >= 0;
    uint8_t m = cur_mode(b), page = bda8(b, BDA_PAGE);
    for (unsigned i = 0; i < height; i++) {
        unsigned dst = up ? r0 + i : r1 - i;
        int src = i + n < height ? (int)(up ? dst + n : dst - n) : -1;
        if (text_mode(m)) {
            for (unsigned c = c0; c <= c1; c++) {
                uint32_t d = cell(b, page, dst, c);
                if (src < 0) {
                    wr8(b, d, ' ');
                    wr8(b, d + 1, attr);
                } else {
                    uint32_t s = cell(b, page, (unsigned)src, c);
                    wr8(b, d, rd8(b, s));
                    wr8(b, d + 1, rd8(b, s + 1));
                }
            }
        } else {
            gfx_row(b, dst, src, c0, c1, attr);
        }
    }
}

/* ── Writing ────────────────────────────────────────────────────────────── */

static void write_chars(PcBios *b, uint8_t page, uint8_t ch, uint8_t attr, unsigned count,
                        bool with_attr) {
    uint16_t pos = bda16(b, BDA_CURSOR + 2 * (page & 7));
    unsigned row = pos >> 8, col = pos & 0xFF;
    uint8_t m = cur_mode(b);
    unsigned nc = cols(b);
    for (unsigned i = 0; i < count; i++) {
        if (text_mode(m)) {
            uint32_t a = cell(b, page, row, col);
            wr8(b, a, ch);
            if (with_attr) wr8(b, a + 1, attr);
        } else {
            gfx_char(b, page, row, col, ch, attr);
        }
        if (++col >= nc) {
            col = 0;
            if (++row >= rows(b)) break;
        }
    }
}

/* Teletype: ch at the cursor (unless written already), the cursor on,
 * scrolling at the bottom. */
static void tty(PcBios *b, uint8_t page, uint8_t ch, uint8_t color, bool written) {
    uint16_t pos = bda16(b, BDA_CURSOR + 2 * (page & 7));
    unsigned row = pos >> 8, col = pos & 0xFF;
    uint8_t m = cur_mode(b);
    switch (written ? 0 : ch) {
    case 0x07: pcbios_beep(b); return;
    case 0x08: if (col) col--; break;
    case 0x0D: col = 0; break;
    case 0x0A: row++; break;
    default:
        if (written) {
        } else if (text_mode(m)) {
            wr8(b, cell(b, page, row, col), ch);
        } else {
            gfx_char(b, page, row, col, ch, color);
        }
        if (++col >= cols(b)) {
            col = 0;
            row++;
        }
    }
    if (row >= rows(b)) {
        row = rows(b) - 1;
        uint8_t attr = text_mode(m) ? rd8(b, cell(b, page, row, col) + 1) : 0;
        uint8_t keep = bda8(b, BDA_PAGE);
        bda_w8(b, BDA_PAGE, page);
        scroll(b, 1, attr, 0, 0, row, cols(b) - 1u);
        bda_w8(b, BDA_PAGE, keep);
    }
    set_cursor(b, page, (uint8_t)row, (uint8_t)col);
}

static void teletype(PcBios *b, uint8_t page, uint8_t ch, uint8_t color) {
    tty(b, page, ch, color, false);
}

void pcbios_putc(PcBios *b, char ch) {
    if (b->cfg.video == PCBIOS_VIDEO_NONE && b->cfg.video2 == PCBIOS_VIDEO_NONE) return;
    teletype(b, bda8(b, BDA_PAGE), (uint8_t)ch, 0x07);
}

void pcbios_puts(PcBios *b, const char *s) {
    while (*s) pcbios_putc(b, *s++);
}

void pcbios_printf(PcBios *b, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    pcbios_puts(b, buf);
}

/* ── The EGA's own functions ────────────────────────────────────────────── */

static void ega_palette(PcBios *b) {
    X86Cpu *c = b->cpu;
    switch (AL(c)) {
    case 0x00: attr_w(b, BL(c) & 0x0F, BH(c)); break;
    case 0x01: attr_w(b, 0x11, BH(c)); break;
    case 0x02: {
        uint32_t a = lin(c->es, c->dx.x);
        for (uint8_t i = 0; i < 16; i++) attr_w(b, i, rd8(b, a + i));
        attr_w(b, 0x11, rd8(b, a + 16));
        break;
    }
    case 0x03: {        /* bit 3 of the mode control: blink or intensity */
        const uint8_t *p = ega_entry(b, cur_mode(b));
        uint8_t v = p[P_ATTR + 0x10];
        attr_w(b, 0x10, BL(c) ? (uint8_t)(v | 0x08) : (uint8_t)(v & ~0x08));
        break;
    }
    }
}

/* AH=11h AL=1xh: the rows the font makes, as the EGA BIOS sets them. */
static void ega_recalc(PcBios *b, unsigned h) {
    unsigned lines = cur_mode(b) == 7 || b->cfg.ega_monitor == PCBIOS_EGA_ECD ? 350 : 200;
    unsigned r = lines / h;
    unsigned vde = r * h - 1;
    crtc_w(b, 0x09, (uint8_t)(h - 1));
    crtc_w(b, 0x12, (uint8_t)vde);
    if (cur_mode(b) == 7) crtc_w(b, 0x14, (uint8_t)(h - 1));    /* the underline */
    bda_w8(b, BDA_ROWS, (uint8_t)(r - 1));
    bda_w16(b, BDA_CHAR_HEIGHT, (uint16_t)h);
    bda_w16(b, BDA_PAGE_SIZE, (uint16_t)(((r * cols(b) * 2) + 0xFF) & ~0xFFu));
    set_cursor_type(b, cur_mode(b) == 7 ? 0x0B0C : 0x0607);
}

static void ega_font(PcBios *b) {
    X86Cpu *c = b->cpu;
    const uint8_t *p = ega_entry(b, cur_mode(b));
    uint8_t al = AL(c);
    switch (al) {
    case 0x00: case 0x10: {
        unsigned h = BH(c);
        uint8_t font[256 * 32];
        unsigned n = c->cx.x > 256 ? 256 : c->cx.x;
        if (!h || h > 32) return;
        for (unsigned i = 0; i < n * h; i++) font[i] = rd8(b, lin(c->es, (uint16_t)(c->bp + i)));
        load_font(b, font, h, c->dx.x & 0xFF, n, BL(c), p);
        if (al == 0x10) ega_recalc(b, h);
        break;
    }
    case 0x01: case 0x11:
        load_font(b, mdafont8x14, 14, 0, 256, BL(c), p);
        if (al == 0x11) ega_recalc(b, 14);
        break;
    case 0x02: case 0x12:
        load_font(b, cgafont8x8, 8, 0, 256, BL(c), p);
        if (al == 0x12) ega_recalc(b, 8);
        break;
    case 0x03:
        seq_w(b, 3, BL(c));
        break;
    case 0x20:
        wr16(b, 0x1F * 4, c->bp);
        wr16(b, 0x1F * 4 + 2, c->es);
        break;
    case 0x21: case 0x22: case 0x23: case 0x24: {
        uint16_t off = al == 0x21 ? c->bp : al == 0x22 ? ROM_FONT14 : ROM_FONT8;
        uint16_t seg = al == 0x21 ? c->es : 0xF000;
        unsigned h = al == 0x21 ? c->cx.x : al == 0x22 ? 14 : 8;
        wr16(b, 0x43 * 4, off);
        wr16(b, 0x43 * 4 + 2, seg);
        unsigned lines = cur_mode(b) == 0x0F || cur_mode(b) == 0x10 ? 350 : 200;
        unsigned r = BL(c) == 0 ? DL(c) : BL(c) == 1 ? 14 : BL(c) == 2 ? 25 : BL(c) == 3 ? 43
                   : lines / (h ? h : 8);
        if (r) bda_w8(b, BDA_ROWS, (uint8_t)(r - 1));
        if (h) bda_w16(b, BDA_CHAR_HEIGHT, (uint16_t)h);
        break;
    }
    case 0x30: {
        c->cx.x = bda16(b, BDA_CHAR_HEIGHT);
        DL(c) = bda8(b, BDA_ROWS);
        uint16_t seg = 0xF000, off = 0;
        switch (BH(c)) {
        case 0: seg = rd16(b, 0x1F * 4 + 2); off = rd16(b, 0x1F * 4); break;
        case 1: seg = rd16(b, 0x43 * 4 + 2); off = rd16(b, 0x43 * 4); break;
        case 2: off = ROM_FONT14; break;
        case 3: off = ROM_FONT8; break;
        case 4: off = ROM_FONT8_HIGH; break;
        case 5: off = ROM_FONT9_FIX; break;
        default: return;
        }
        c->es = seg;
        c->bp = off;
        break;
    }
    }
}

/* ── INT 10h ────────────────────────────────────────────────────────────── */

void pcbios_int10(PcBios *b) {
    X86Cpu *c = b->cpu;
    if (b->cfg.video == PCBIOS_VIDEO_NONE && b->cfg.video2 == PCBIOS_VIDEO_NONE) return;
    uint8_t m = cur_mode(b);
    switch (AH(c)) {
    case 0x00:
        set_mode(b, AL(c));
        break;
    case 0x01:
        set_cursor_type(b, c->cx.x);
        break;
    case 0x02:
        set_cursor(b, BH(c) & 7, DH(c), DL(c));
        break;
    case 0x03:
        c->dx.x = bda16(b, BDA_CURSOR + 2 * (BH(c) & 7));
        c->cx.x = bda16(b, BDA_CURSOR_TYPE);
        break;
    case 0x04:          /* no light pen */
        AH(c) = 0;
        break;
    case 0x05: {
        uint8_t page = AL(c) & 7;
        if (cga_gfx(m)) break;
        bda_w8(b, BDA_PAGE, page);
        uint16_t start = (uint16_t)(page * bda16(b, BDA_PAGE_SIZE));
        bda_w16(b, BDA_PAGE_START, start);
        uint16_t a = text_mode(m) ? start / 2 : start;
        crtc_w(b, 0x0C, (uint8_t)(a >> 8));
        crtc_w(b, 0x0D, (uint8_t)a);
        hw_cursor(b);
        break;
    }
    case 0x06:
    case 0x07: {
        int n = AL(c);
        scroll(b, AH(c) == 0x06 ? n : -n, BH(c), CH(c), CL(c), DH(c), DL(c));
        break;
    }
    case 0x08: {
        uint8_t page = BH(c) & 7;
        uint16_t pos = bda16(b, BDA_CURSOR + 2 * page);
        if (text_mode(m)) {
            c->ax.x = rd16(b, cell(b, page, pos >> 8, pos & 0xFF));
        } else {
            AL(c) = gfx_read_char(b, page, pos >> 8, pos & 0xFF);
            AH(c) = 0;
        }
        break;
    }
    case 0x09:
    case 0x0A:
        write_chars(b, BH(c) & 7, AL(c), BL(c), c->cx.x, AH(c) == 0x09 || !text_mode(m));
        break;
    case 0x0B:
        if (cur_ega(b)) {
            if (BH(c) == 0) {
                uint8_t col = (uint8_t)((BL(c) & 7) | (BL(c) & 0x10 ? 0x10 : 0) |
                                        (BL(c) & 0x08 ? 0x10 : 0));
                if (!text_mode(m)) attr_w(b, 0, col);
                attr_w(b, 0x11, col);
            } else if (cga_gfx(m)) {
                uint8_t base = BL(c) & 1 ? 0x13 : 0x12;
                for (uint8_t i = 1; i < 4; i++) attr_w(b, i, (uint8_t)(base + 2 * (i - 1)));
            }
            break;
        }
        {
            uint8_t pal = bda8(b, BDA_PALETTE);
            if (BH(c) == 0) pal = (uint8_t)((pal & 0xE0) | (BL(c) & 0x1F));
            else pal = (uint8_t)((pal & 0xDF) | (BL(c) & 1 ? 0x20 : 0));
            bda_w8(b, BDA_PALETTE, pal);
            if (cur_card(b) == PCBIOS_VIDEO_CGA) outb(b, 0x3D9, pal);
        }
        break;
    case 0x0C:
        put_pixel(b, BH(c) & 7, c->cx.x, c->dx.x, AL(c));
        break;
    case 0x0D:
        AL(c) = get_pixel(b, BH(c) & 7, c->cx.x, c->dx.x);
        break;
    case 0x0E:
        teletype(b, cur_ega(b) ? BH(c) & 7 : bda8(b, BDA_PAGE), AL(c), BL(c));
        break;
    case 0x0F:
        AL(c) = (uint8_t)(m | (cur_ega(b) ? bda8(b, BDA_EGA_INFO) & 0x80 : 0));
        AH(c) = (uint8_t)cols(b);
        BH(c) = bda8(b, BDA_PAGE);
        break;
    case 0x10:
        if (cur_ega(b)) ega_palette(b);
        break;
    case 0x11:
        if (cur_ega(b)) ega_font(b);
        break;
    case 0x12:
        /* BL=10h: the EGA's configuration (left alone without one, which
         * is how software tells) */
        if (BL(c) != 0x10 || (card(b, false) != PCBIOS_VIDEO_EGA && card(b, true) != PCBIOS_VIDEO_EGA))
            break;
        BH(c) = b->cfg.ega_monitor == PCBIOS_EGA_MONO;
        BL(c) = b->cfg.ega_memory_kb >= 256 ? 3 : b->cfg.ega_memory_kb >= 192 ? 2
              : b->cfg.ega_memory_kb >= 128 ? 1 : 0;
        CH(c) = 0;
        CL(c) = b->cfg.ega_switches;
        break;
    case 0x13: {
        uint8_t page = BH(c) & 7, attr = BL(c);
        uint16_t keep = bda16(b, BDA_CURSOR + 2 * page);
        set_cursor(b, page, DH(c), DL(c));
        uint32_t s = lin(c->es, c->bp);
        for (unsigned i = 0; i < c->cx.x; i++) {
            uint8_t ch = rd8(b, s++);
            if (AL(c) & 2) attr = rd8(b, s++);
            if (ch == 7 || ch == 8 || ch == 10 || ch == 13) {
                teletype(b, page, ch, attr);
            } else {
                uint16_t pos = bda16(b, BDA_CURSOR + 2 * page);
                if (text_mode(m)) {
                    uint32_t a = cell(b, page, pos >> 8, pos & 0xFF);
                    wr8(b, a, ch);
                    wr8(b, a + 1, attr);
                    tty(b, page, ch, attr, true);
                } else {
                    teletype(b, page, ch, attr);
                }
            }
        }
        if (!(AL(c) & 1)) set_cursor(b, page, (uint8_t)(keep >> 8), (uint8_t)keep);
        break;
    }
    }
}
