#include "cga.h"
#include <string.h>

#define CGA_VISIBLE_LINES   200u
#define CGA_VISIBLE_CLOCKS  213u   /* 640 dots of 912 */
#define CGA_VSYNC_START     224u
#define CGA_VSYNC_LINES     16u

void cga_reset(CgaDevice *c) {
    memset(c, 0, sizeof *c);
}

uint8_t cga_io_read(CgaDevice *c, uint16_t port) {
    switch (port) {
    case 0x3D5:
        /* Only the cursor and start-address registers read back on a 6845. */
        return (c->crtc_index >= 12 && c->crtc_index <= 17) ? c->crtc[c->crtc_index] : 0;
    case 0x3DA: {
        uint32_t line = c->beam / CGA_CLOCKS_PER_LINE;
        uint32_t x    = c->beam % CGA_CLOCKS_PER_LINE;
        uint8_t v = 0xF0;
        if (line >= CGA_VISIBLE_LINES || x >= CGA_VISIBLE_CLOCKS)
            v |= 0x01;                       /* display enable inactive */
        if (line >= CGA_VSYNC_START && line < CGA_VSYNC_START + CGA_VSYNC_LINES)
            v |= 0x08;                       /* vertical retrace */
        return v;
    }
    default: return 0xFF;
    }
}

void cga_io_write(CgaDevice *c, uint16_t port, uint8_t val) {
    switch (port) {
    case 0x3D0: case 0x3D2: case 0x3D4: case 0x3D6:
        c->crtc_index = (uint8_t)(val & 0x1F); break;
    case 0x3D1: case 0x3D3: case 0x3D5: case 0x3D7:
        if (c->crtc_index < 18) c->crtc[c->crtc_index] = val;
        break;
    case 0x3D8: c->mode_ctrl = val; break;
    case 0x3D9: c->color_select = val; break;
    default: break;
    }
}

uint8_t cga_mem_read(const CgaDevice *c, uint32_t addr) { return c->vram[addr & (CGA_VRAM_SIZE - 1)]; }
void cga_mem_write(CgaDevice *c, uint32_t addr, uint8_t val) { c->vram[addr & (CGA_VRAM_SIZE - 1)] = val; }

bool cga_tick(CgaDevice *c, uint32_t clocks) {
    uint32_t before = c->beam;
    c->beam += clocks;
    bool vsync = before < CGA_VSYNC_START * CGA_CLOCKS_PER_LINE &&
                 c->beam >= CGA_VSYNC_START * CGA_CLOCKS_PER_LINE;
    while (c->beam >= CGA_CLOCKS_PER_FRAME) {
        c->beam -= CGA_CLOCKS_PER_FRAME;
        c->frame++;
        if (c->beam >= CGA_VSYNC_START * CGA_CLOCKS_PER_LINE) vsync = true;
    }
    return vsync;
}

uint32_t cga_clocks_to_frame(const CgaDevice *c) {
    const uint32_t vsync = CGA_VSYNC_START * CGA_CLOCKS_PER_LINE;
    return c->beam < vsync ? vsync - c->beam : CGA_CLOCKS_PER_FRAME - c->beam + vsync;
}

const uint32_t cga_palette[16] = {
    0xFF000000, 0xFF0000AA, 0xFF00AA00, 0xFF00AAAA,
    0xFFAA0000, 0xFFAA00AA, 0xFFAA5500, 0xFFAAAAAA,
    0xFF555555, 0xFF5555FF, 0xFF55FF55, 0xFF55FFFF,
    0xFFFF5555, 0xFFFF55FF, 0xFFFFFF55, 0xFFFFFFFF,
};

/* Eight pixels at once: byte i of expand8[bits] is FFh where bit 7-i is set
 * (the leftmost pixel first, in memory order); expand16[nibble] the same
 * for four bits each two pixels wide. */
static uint64_t expand8[256], expand16[16];
static void make_tables(void) {
    if (expand8[1]) return;
    for (unsigned b = 0; b < 256; b++)
        for (unsigned i = 0; i < 8; i++)
            if (b & (0x80u >> i)) ((uint8_t *)&expand8[b])[i] = 0xFF;   /* bytes, not shifts: */
    for (unsigned n = 0; n < 16; n++)                   /* memory order on any host */
        for (unsigned i = 0; i < 4; i++)
            if (n & (0x8u >> i)) memset((uint8_t *)&expand16[n] + 2 * i, 0xFF, 2);
}
static inline void put8(uint8_t *o, uint64_t mask, uint64_t fg, uint64_t bg) {
    uint64_t v = (mask & fg) | (~mask & bg);
    memcpy(o, &v, 8);
}
#define ALL8(n) ((uint64_t)(n) * 0x0101010101010101ull)

/* Scan line y of the picture (doubled: lines 2y and 2y+1, filled in by
 * end_line once y is drawn). */
static inline uint8_t *line_at(uint8_t *px, int fb_w, int y, bool doubled) {
    return px + (size_t)(doubled ? 2 * y : y) * (size_t)fb_w;
}
static inline void end_line(uint8_t *px, int fb_w, int y, bool doubled) {
    if (doubled) memcpy(px + (size_t)(2 * y + 1) * fb_w, px + (size_t)(2 * y) * fb_w, (size_t)fb_w);
}

static void render_text(const CgaDevice *c, uint8_t *px, int fb_w, int lines, bool doubled,
                        const uint8_t *font8x8) {
    bool wide80 = (c->mode_ctrl & 0x01) != 0;
    int cols = wide80 ? 80 : 40;
    int cell_w = fb_w / cols;                    /* 8, or 16 in 40 columns */
    bool blink_enable = (c->mode_ctrl & 0x20) != 0;
    bool char_blink_on = (c->frame & 16) != 0;   /* characters: 32-frame cycle */
    bool cursor_blink_on = (c->frame & 8) != 0;  /* cursor: 16-frame cycle */

    uint16_t start  = (uint16_t)((c->crtc[12] << 8) | c->crtc[13]);
    uint16_t cursor = (uint16_t)((c->crtc[14] << 8) | c->crtc[15]);
    unsigned cur_start = c->crtc[10] & 0x1F, cur_end = c->crtc[11] & 0x1F;
    bool cursor_off = (c->crtc[10] & 0x60) == 0x20;

    for (int row = 0; row < 25; row++) {
        for (int col = 0; col < cols; col++) {
            uint16_t pos = (uint16_t)(start + row * cols + col);
            uint32_t cell = (uint32_t)pos * 2u;
            uint8_t ch   = c->vram[cell & (CGA_VRAM_SIZE - 1)];
            uint8_t attr = c->vram[(cell + 1) & (CGA_VRAM_SIZE - 1)];
            uint64_t fg = ALL8(attr & 0x0F), bg;
            bool show_fg = true;
            if (blink_enable) {
                bg = ALL8((attr >> 4) & 0x07);
                if ((attr & 0x80) && !char_blink_on) show_fg = false;
            } else {
                bg = ALL8((attr >> 4) & 0x0F);
            }
            bool is_cursor = !cursor_off && cursor_blink_on && pos == cursor;

            const uint8_t *glyph = font8x8 + (unsigned)ch * 8;
            for (int y = 0; y < 8; y++) {
                int oy = row * 8 + y;
                if (oy >= lines) break;
                uint8_t bits = show_fg ? glyph[y] : 0;
                if (is_cursor && (cur_start <= cur_end ? (y >= (int)cur_start && y <= (int)cur_end)
                                                       : (y >= (int)cur_start || y <= (int)cur_end)))
                    bits = 0xFF;                 /* a cursor row: all foreground */
                uint8_t *o = line_at(px, fb_w, oy, doubled) + col * cell_w;
                if (cell_w == 16) {
                    put8(o, expand16[bits >> 4], fg, bg);
                    put8(o + 8, expand16[bits & 15], fg, bg);
                } else {
                    put8(o, expand8[bits], fg, bg);
                }
            }
        }
        for (int y = row * 8; y < row * 8 + 8 && y < lines; y++) end_line(px, fb_w, y, doubled);
    }
}

/* Graphics VRAM is interleaved: even scanlines at 0x0000, odd at 0x2000,
 * 80 bytes per line. */
static const uint8_t *gfx_line(const CgaDevice *c, int y) {
    return c->vram + ((y & 1) ? 0x2000 : 0) + (y >> 1) * 80;
}

static void render_graphics(const CgaDevice *c, uint8_t *px, int fb_w, int lines, bool doubled) {
    if (c->mode_ctrl & 0x10) {                   /* 640x200, 2 colors */
        uint64_t fg = ALL8(c->color_select & 0x0F);
        for (int y = 0; y < 200 && y < lines; y++) {
            const uint8_t *src = gfx_line(c, y);
            uint8_t *o = line_at(px, fb_w, y, doubled);
            for (int x = 0; x < 80; x++) put8(o + 8 * x, expand8[src[x]], fg, 0);
            end_line(px, fb_w, y, doubled);
        }
        return;
    }

    /* 320x200, 4 colors: color 0 is the background from the color select
     * register; 1-3 come from palette 0 (green/red/brown), palette 1
     * (cyan/magenta/white), or the B/W-mode palette (cyan/red/white). */
    unsigned bright = (c->color_select & 0x10) ? 8 : 0;
    uint8_t pal[4];
    pal[0] = c->color_select & 0x0F;
    if (c->mode_ctrl & 0x04) {
        pal[1] = (uint8_t)(3 + bright); pal[2] = (uint8_t)(4 + bright); pal[3] = (uint8_t)(7 + bright);
    } else if (c->color_select & 0x20) {
        pal[1] = (uint8_t)(3 + bright); pal[2] = (uint8_t)(5 + bright); pal[3] = (uint8_t)(7 + bright);
    } else {
        pal[1] = (uint8_t)(2 + bright); pal[2] = (uint8_t)(4 + bright); pal[3] = (uint8_t)(6 + bright);
    }
    uint64_t four[256];                          /* a byte's four pixels, each doubled */
    for (unsigned b = 0; b < 256; b++) {
        uint8_t *v = (uint8_t *)&four[b];        /* memory order, any host */
        for (unsigned i = 0; i < 4; i++)
            v[2 * i] = v[2 * i + 1] = pal[(b >> (6 - 2 * i)) & 3];
    }
    for (int y = 0; y < 200 && y < lines; y++) {
        const uint8_t *src = gfx_line(c, y);
        uint8_t *o = line_at(px, fb_w, y, doubled);
        for (int x = 0; x < 80; x++) memcpy(o + 8 * x, &four[src[x]], 8);
        end_line(px, fb_w, y, doubled);
    }
}

void cga_render_px(const CgaDevice *c, uint8_t *px, int fb_w, int fb_h, const uint8_t *font8x8) {
    /* Render the 200 CGA scanlines, each doubled if there's room: a real
     * CGA monitor's scanlines are about 2.4x as tall as its pixels are
     * wide, and 640x400 keeps that shape at integer scale.  Every mode
     * fills all of a 640-wide picture. */
    make_tables();
    bool doubled = fb_h >= 400;
    int lines = doubled ? 200 : fb_h;
    if (fb_w != 640 || !(c->mode_ctrl & 0x08)) {  /* video disabled (or no 640-wide picture) */
        memset(px, 0, (size_t)fb_w * (size_t)fb_h);
        return;
    }
    if (c->mode_ctrl & 0x02) render_graphics(c, px, fb_w, lines, doubled);
    else                     render_text(c, px, fb_w, lines, doubled, font8x8);
}

void cga_render(const CgaDevice *c, uint32_t *argb, int fb_w, int fb_h, const uint8_t *font8x8) {
    /* The colour numbers first, in the frame's last quarter, then each made
     * a colour from the front: pixel i's colour covers bytes 4i to 4i+3,
     * short of colour number i+1 at 3*fb_w*fb_h + i+1. */
    size_t n = (size_t)fb_w * (size_t)fb_h;
    uint8_t *px = (uint8_t *)argb + 3 * n;
    cga_render_px(c, px, fb_w, fb_h, font8x8);
    for (size_t i = 0; i < n; i++) argb[i] = cga_palette[px[i]];
}
