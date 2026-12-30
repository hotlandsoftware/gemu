/* The IBM PCjr's Video Gate Array as a core device: see pcjr_video.h. */
#include "pcjr_video.h"
#include "cga.h"
#include "gemu/dev/line.h"
#include "gemu/dev/state.h"
#include <stdio.h>
#include <string.h>

#define PJ_W 640
#define PJ_H 400
#define VSYNC_LINES 16u          /* the 6845's vertical sync: 16 lines */

typedef struct {
    GemuScreen *screen;
    GemuLine   *irq;
    const uint8_t *ram;          /* system RAM (the machine's) */
    uint32_t    ram_size;
    const uint8_t *font;         /* 256 glyphs x 8 lines */
    void      (*on_page)(void *ud);
    void       *on_page_ud;
    /* registers */
    uint8_t  ga[32];             /* gate array: 0-4, palette at 10h-1Fh */
    uint8_t  ga_addr;
    bool     ga_data;            /* the next 3DA write is data */
    uint8_t  crtc_index;
    uint8_t  crtc[18];
    uint8_t  page;               /* 3DF */
    /* the beam, in dots from the frame's start (line 0, the first drawn) */
    uint32_t beam;
    bool     in_vsync;
    uint32_t frame;
    /* geometry from the registers (not saved: worked out again) */
    uint32_t ht, vt, hdisp, vdisp, vs;
} Pcjr;

/* ── Geometry ─────────────────────────────────────────────────────────────── */

static unsigned char_dots(const Pcjr *p) { return (p->ga[0] & 0x01) ? 8 : 16; }

static void geometry(Pcjr *p) {
    unsigned cw = char_dots(p), rows = (p->crtc[9] & 0x1F) + 1u;
    uint32_t ht = (p->crtc[0] + 1u) * cw;
    uint32_t vt = ((p->crtc[4] & 0x7Fu) + 1u) * rows + (p->crtc[5] & 0x1Fu);
    if (p->crtc[0] < 16 || vt < 64) {            /* not set up yet: the standard frame */
        p->ht = 912, p->vt = 262, p->hdisp = 640, p->vdisp = 200, p->vs = 224;
    } else {
        p->ht = ht;
        p->vt = vt;
        p->hdisp = p->crtc[1] * cw < ht ? p->crtc[1] * cw : ht;
        p->vdisp = (p->crtc[6] & 0x7Fu) * rows < vt ? (p->crtc[6] & 0x7Fu) * rows : vt;
        p->vs = (p->crtc[7] & 0x7Fu) * rows;     /* past vt: never */
    }
    uint32_t total = p->ht * p->vt;
    p->beam %= total;
}

static bool vsync_at(const Pcjr *p, uint32_t line) {
    if (p->vs >= p->vt) return false;
    uint32_t end = p->vs + VSYNC_LINES;
    return end <= p->vt ? line >= p->vs && line < end : line >= p->vs || line < end - p->vt;
}

/* After the geometry changed: the sync as the new frame has it here. */
static void resync(Pcjr *p) {
    bool v = vsync_at(p, p->beam / p->ht);
    if (v != p->in_vsync) {
        p->in_vsync = v;
        gemu_line_set(p->irq, v);
    }
}

/* ── The picture ──────────────────────────────────────────────────────────── */

/* The gate array's addresses are below 128K; 64K repeats there (the
 * machine's RAM size is a power of two). */
static uint8_t ram_at(const Pcjr *p, uint32_t a) {
    return p->ram_size ? p->ram[a & (p->ram_size - 1)] : 0xFF;
}

/* The colour (IRGB) of the dot at x, line y of the displayed area. */
static uint8_t colour_at(const Pcjr *p, uint32_t x, uint32_t y) {
    if (!(p->ga[0] & 0x08)) return 0;            /* video off */
    unsigned cw = char_dots(p), rows = (p->crtc[9] & 0x1F) + 1u;
    unsigned row = y / rows, ra = y % rows, sub = x % cw;
    unsigned ma = (((unsigned)p->crtc[12] << 8 | p->crtc[13]) + row * p->crtc[1] + x / cw) & 0x3FFF;
    unsigned crt = p->page & 7;
    uint8_t idx;
    if (!(p->ga[0] & 0x02)) {                     /* text: character, attribute */
        uint32_t a = crt * 0x4000u + ((ma * 2u) & 0x3FFF);
        uint8_t ch = ram_at(p, a), attr = ram_at(p, a + 1);
        unsigned px = sub * 8 / cw;
        bool on = ra < 8 && p->font && (p->font[ch * 8u + ra] >> (7 - px) & 1);
        uint8_t fg = attr & 0x0F, bg = attr >> 4;
        if (p->ga[3] & 0x02) {                    /* blink: attribute bit 7 */
            bg &= 7;
            if ((attr & 0x80) && !(p->frame & 16)) on = false;
        }
        unsigned cur = ((unsigned)p->crtc[14] << 8 | p->crtc[15]) & 0x3FFF;
        unsigned cs = p->crtc[10] & 0x1F, ce = p->crtc[11] & 0x1F;
        if (ma == cur && (p->crtc[10] & 0x60) != 0x20 && (p->frame & 8) &&
            (cs <= ce ? ra >= cs && ra <= ce : ra >= cs || ra <= ce))
            on = true;
        idx = on ? fg : bg;
    } else {                                     /* graphics: two bytes a character */
        uint32_t a;
        if ((p->page & 0xC0) == 0xC0)
            a = (crt & 6) * 0x4000u + ((ra & 3u) << 13) + ((ma * 2u) & 0x1FFF);
        else
            a = crt * 0x4000u + ((ra & 1u) << 13) + ((ma * 2u) & 0x1FFF);
        uint8_t b0 = ram_at(p, a), b1 = ram_at(p, (a & ~0x1FFFu) | ((a + 1) & 0x1FFF));
        if (p->ga[0] & 0x10) {                   /* 16 colours: two dots a byte */
            unsigned px = sub * 4 / cw;
            uint8_t b = px < 2 ? b0 : b1;
            idx = (px & 1) ? (b & 0x0F) : (b >> 4);
        } else if (p->ga[3] & 0x08) {            /* two colours: a bit a dot */
            unsigned px = sub * 16 / cw;
            idx = ((px < 8 ? b0 : b1) >> (7 - (px & 7))) & 1;
        } else if (p->ga[0] & 0x01) {            /* four colours, high bandwidth: a bit of each byte */
            unsigned px = sub * 8 / cw;
            idx = (uint8_t)(((b0 >> (7 - px)) & 1) | (((b1 >> (7 - px)) & 1) << 1));
        } else {                                 /* four colours: two bits a dot */
            unsigned px = sub * 8 / cw;
            idx = ((px < 4 ? b0 : b1) >> (6 - 2 * (px & 3))) & 3;
        }
    }
    return p->ga[0x10 + (idx & p->ga[1] & 0x0F)] & 0x0F;
}

/* The 640x200 area the standard modes draw, with the border outside what
 * the 6845 displays; lines doubled into argb (640x400). */
static void render(const Pcjr *p, uint32_t *argb) {
    uint32_t border = cga_palette[p->ga[2] & 0x0F];
    for (uint32_t y = 0; y < 200; y++) {
        uint32_t *o = argb + (size_t)y * 2 * PJ_W;
        for (uint32_t x = 0; x < PJ_W; x++)
            o[x] = y < p->vdisp && x < p->hdisp ? cga_palette[colour_at(p, x, y)] : border;
        memcpy(o + PJ_W, o, PJ_W * sizeof *o);
    }
}

static void screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip) {
    const Pcjr *p = ud;
    if (clip->y0 == 0 && clip->y1 == bmp->height && bmp->stride == PJ_W && bmp->height == PJ_H) {
        render(p, bmp->pix);
        return;
    }
    static uint32_t tmp[PJ_W * PJ_H];
    render(p, tmp);
    for (int y = clip->y0; y < clip->y1; y++)
        memcpy(&bmp->pix[(size_t)y * (size_t)bmp->stride + (size_t)clip->x0],
               &tmp[(size_t)y * PJ_W + (size_t)clip->x0],
               (size_t)(clip->x1 - clip->x0) * sizeof *tmp);
}

/* ── Ports ────────────────────────────────────────────────────────────────── */

static uint8_t status(const Pcjr *p) {
    uint32_t line = p->beam / p->ht, x = p->beam % p->ht;
    uint8_t v = 0x04;                            /* no light pen: switch open */
    if (line < p->vdisp && x < p->hdisp) {
        v |= 0x01;
        if (colour_at(p, x, line) >> (p->ga_addr & 3) & 1) v |= 0x10;
    }
    if (p->in_vsync) v |= 0x08;
    return v;
}

static Pcjr *of(void *ud) { return ((GemuDevice *)ud)->priv; }

static uint8_t io_r8(void *ud, uint64_t off) {
    Pcjr *p = of(ud);
    switch (off) {
    case 0x5: case 0x1: case 0x3: case 0x7:
        return p->crtc_index >= 12 && p->crtc_index <= 17 ? p->crtc[p->crtc_index] : 0;
    case 0xA:
        p->ga_data = false;                      /* the flip-flop back to address */
        return status(p);
    default:
        return 0xFF;
    }
}

static bool io_peek(void *ud, uint64_t off, uint8_t *v) {
    if (off != 0xA) return false;
    *v = status(of(ud));
    return true;
}

static void io_w8(void *ud, uint64_t off, uint8_t v) {
    Pcjr *p = of(ud);
    switch (off) {
    case 0x0: case 0x2: case 0x4: case 0x6:
        p->crtc_index = v & 0x1F;
        return;
    case 0x1: case 0x3: case 0x5: case 0x7:
        if (p->crtc_index < 18) {
            p->crtc[p->crtc_index] = v;
            if (p->crtc_index <= 9) {
                geometry(p);
                resync(p);
            }
        }
        return;
    case 0xA:
        if (!p->ga_data) {
            p->ga_addr = v & 0x1F;
        } else {
            p->ga[p->ga_addr] = v;
            if (p->ga_addr == 0) {               /* bandwidth: the character's width */
                geometry(p);
                resync(p);
            }
        }
        p->ga_data = !p->ga_data;
        return;
    case 0xF:
        p->page = v;
        if (p->on_page) p->on_page(p->on_page_ud);
        return;
    default:
        return;
    }
}

const GemuHandlers gemu_pcjr_video_io = { .r8 = io_r8, .w8 = io_w8, .peek8 = io_peek };

/* ── The machine's side ───────────────────────────────────────────────────── */

void gemu_pcjr_video_set_ram(GemuDevice *d, const uint8_t *ram, uint32_t size) {
    Pcjr *p = d->priv;
    p->ram = ram;
    p->ram_size = size;
}
void gemu_pcjr_video_set_font(GemuDevice *d, const uint8_t *font) { ((Pcjr *)d->priv)->font = font; }
void gemu_pcjr_video_on_page(GemuDevice *d, void (*cb)(void *ud), void *ud) {
    Pcjr *p = d->priv;
    p->on_page = cb;
    p->on_page_ud = ud;
}
uint8_t gemu_pcjr_video_page(GemuDevice *d) { return ((Pcjr *)d->priv)->page; }
GemuScreen *gemu_pcjr_video_screen(GemuDevice *d) { return ((Pcjr *)d->priv)->screen; }

bool gemu_pcjr_video_tick(GemuDevice *d, uint32_t clocks) {
    Pcjr *p = d->priv;
    uint64_t dots = (uint64_t)clocks * 3u;
    uint32_t total = p->ht * p->vt;
    bool frame = false;
    if (p->vs >= p->vt) {                        /* no vertical sync at all */
        p->beam = (uint32_t)((p->beam + dots) % total);
        return false;
    }
    uint32_t on = p->vs * p->ht, off = (p->vs + VSYNC_LINES) % p->vt * p->ht;
    while (dots) {
        uint32_t edge = p->in_vsync ? off : on;
        uint32_t dist = (edge + total - p->beam) % total;
        if (!dist) dist = total;
        if (dots < dist) {
            p->beam = (uint32_t)((p->beam + dots) % total);
            break;
        }
        dots -= dist;
        p->beam = edge;
        p->in_vsync = !p->in_vsync;
        gemu_line_set(p->irq, p->in_vsync);
        if (p->in_vsync) {
            p->frame++;
            gemu_screen_frame_begin(p->screen);
            frame = true;
        }
    }
    return frame;
}

uint32_t gemu_pcjr_video_quiet(GemuDevice *d) {
    const Pcjr *p = d->priv;
    if (p->vs >= p->vt) return UINT32_MAX;
    uint32_t total = p->ht * p->vt;
    uint32_t edge = p->in_vsync ? (p->vs + VSYNC_LINES) % p->vt * p->ht : p->vs * p->ht;
    uint32_t dist = (edge + total - p->beam) % total;
    if (!dist) dist = total;
    return (dist + 2) / 3;
}

const char *gemu_pcjr_video_desc(GemuDevice *d) {
    const Pcjr *p = d->priv;
    static char buf[96];
    const char *mode;
    if (!(p->ga[0] & 0x02)) mode = (p->ga[0] & 0x01) ? "80x25 text" : "40x25 text";
    else if (p->ga[0] & 0x10) mode = (p->ga[0] & 0x01) ? "320x200, 16 colours" : "160x200, 16 colours";
    else if (p->ga[3] & 0x08) mode = "640x200, 2 colours";
    else mode = (p->ga[0] & 0x01) ? "640x200, 4 colours" : "320x200, 4 colours";
    snprintf(buf, sizeof buf, "%s, video %s; CRT page %u, CPU page %u", mode,
             (p->ga[0] & 0x08) ? "on" : "off", p->page & 7, (p->page >> 3) & 7);
    return buf;
}

/* ── The device ───────────────────────────────────────────────────────────── */

static bool pj_init(GemuDevice *d) {
    Pcjr *p = d->priv;
    if (!(p->screen = gemu_screen_new(d, "screen")) || !gemu_screen_set_size(p->screen, PJ_W, PJ_H) ||
        !(p->irq = gemu_line_out(d, "irq")))
        return false;
    gemu_screen_set_raw(p->screen, 14318180, 912, 0, 640, 262, 0, 200, false);
    gemu_screen_set_update(p->screen, screen_update, p);
    geometry(p);
    return GEMU_STATE_ARRAY(d, "ga", p->ga) && GEMU_STATE_VAR(d, "ga_addr", p->ga_addr) &&
           GEMU_STATE_VAR(d, "ga_data", p->ga_data) && GEMU_STATE_VAR(d, "crtc_index", p->crtc_index) &&
           GEMU_STATE_ARRAY(d, "crtc", p->crtc) && GEMU_STATE_VAR(d, "page", p->page) &&
           GEMU_STATE_VAR(d, "beam", p->beam) && GEMU_STATE_VAR(d, "in_vsync", p->in_vsync) &&
           GEMU_STATE_VAR(d, "frame", p->frame);
}

static void pj_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    Pcjr *p = d->priv;
    memset(p->ga, 0, sizeof p->ga);
    memset(p->crtc, 0, sizeof p->crtc);
    p->ga_addr = 0;
    p->ga_data = false;
    p->crtc_index = 0;
    p->page = 0;
    p->beam = 0;
    p->in_vsync = false;
    geometry(p);
    gemu_line_set(p->irq, false);
    if (p->on_page) p->on_page(p->on_page_ud);
}

static void pj_post_load(GemuDevice *d) {
    Pcjr *p = d->priv;
    geometry(p);
    gemu_line_set(p->irq, p->in_vsync);
    if (p->on_page) p->on_page(p->on_page_ud);
}

static void pj_describe(GemuDevice *d, char *buf, size_t len) {
    const Pcjr *p = d->priv;
    snprintf(buf, len, "%s\nmode %02X/%02X, palette mask %X, border %X; page register %02X\n"
             "start %04X, cursor %04X; beam line %u of %u, frame %u",
             gemu_pcjr_video_desc(d), p->ga[0], p->ga[3], p->ga[1] & 15, p->ga[2] & 15, p->page,
             (unsigned)(p->crtc[12] << 8 | p->crtc[13]), (unsigned)(p->crtc[14] << 8 | p->crtc[15]),
             p->beam / p->ht, p->vt, p->frame);
}

const GemuDeviceType gemu_pcjr_video_type = {
    .name = "pcjr-video", .desc = "IBM PCjr Video Gate Array", .size = sizeof(Pcjr),
    .init = pj_init, .reset = pj_reset, .post_load = pj_post_load, .describe = pj_describe,
};
