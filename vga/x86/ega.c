/* IBM Enhanced Graphics Adapter: see ega.h. */
#include "ega.h"
#include "mda.h"
#include <stdio.h>
#include <string.h>

#define DOT_14MHZ 14318180u
#define DOT_16MHZ 16257000u

/* ── Setup ────────────────────────────────────────────────────────────────── */

void ega_init(EgaDevice *e, EgaMonitor monitor, uint32_t memory_kb) {
    memset(e, 0, sizeof *e);
    e->monitor = monitor;
    e->plane_size = memory_kb >= 256 ? 0x10000u : memory_kb >= 128 ? 0x8000u : 0x4000u;
    /* the configuration switches as IBM documents them for a primary EGA */
    e->switches = monitor == EGA_MONITOR_ECD ? 0x9 : monitor == EGA_MONITOR_CD ? 0x7 : 0xB;
    ega_reset(e);
}

void ega_reset(EgaDevice *e) {
    memset(e->vram, 0, sizeof e->vram);
    e->misc = 0;
    e->feature = 0;
    e->seq_index = e->crtc_index = e->gc_index = e->attr_index = 0;
    memset(e->seq, 0, sizeof e->seq);
    memset(e->crtc, 0, sizeof e->crtc);
    memset(e->gc, 0, sizeof e->gc);
    memset(e->gc_pos, 0, sizeof e->gc_pos);
    memset(e->attr, 0, sizeof e->attr);
    memset(e->latch, 0, sizeof e->latch);
    e->attr_flip = 0;
    e->dot = e->dot_frac = 0;
    e->frame = 0;
    e->vint = 0;
}

/* ── Timing ───────────────────────────────────────────────────────────────── */

typedef struct {
    uint32_t dot_hz;        /* the selected clock */
    uint32_t char_dots;     /* 8 or 9, times 2 with the clock halved */
    uint32_t line_dots;     /* dots a scan line (horizontal total) */
    uint32_t lines;         /* vertical total */
    uint32_t vde;           /* lines shown */
    uint32_t hde_dots;      /* dots shown a line */
    uint32_t vrs, vre;      /* vertical retrace: first line, and the line it ends at */
} Geometry;

static uint32_t crtc9(const EgaDevice *e, unsigned lo, unsigned ovf_bit) {
    return e->crtc[lo] | ((uint32_t)(e->crtc[7] >> ovf_bit & 1) << 8);
}

static Geometry geometry(const EgaDevice *e) {
    Geometry g;
    g.dot_hz = ((e->misc >> 2) & 3) == 1 ? DOT_16MHZ : DOT_14MHZ;
    g.char_dots = ((e->seq[1] & 1) ? 8u : 9u) * ((e->seq[1] & 8) ? 2u : 1u);
    g.line_dots = (e->crtc[0] + 2u) * g.char_dots;
    g.lines = crtc9(e, 6, 0) + 1;
    g.vde = crtc9(e, 0x12, 1) + 1;
    g.hde_dots = (e->crtc[1] + 1u) * g.char_dots;
    g.vrs = crtc9(e, 0x10, 2);
    /* unprogrammed (power-on, before the BIOS runs): a CGA-like frame */
    if (g.lines < 16 || g.line_dots < 160) {
        g.line_dots = 912;
        g.lines = 262;
        g.vde = 200;
        g.hde_dots = 640;
        g.vrs = 224;
    }
    if (g.vde > g.lines) g.vde = g.lines;
    if (g.hde_dots > g.line_dots) g.hde_dots = g.line_dots;
    if (g.vrs >= g.lines) g.vrs = g.lines - 1;
    /* retrace ends when the line counter's low 4 bits reach the end value */
    uint32_t end = e->crtc[0x11] & 0xF;
    g.vre = g.vrs + ((end - g.vrs) & 0xF);
    if (g.vre == g.vrs) g.vre += 16;
    return g;
}

/* The frame starts at vertical retrace: dots count from there. */
static uint32_t frame_dots(const Geometry *g) { return g->line_dots * g->lines; }

static void beam(const EgaDevice *e, const Geometry *g, uint32_t *line, uint32_t *hdot) {
    uint32_t d = e->dot % frame_dots(g);
    *line = (d / g->line_dots + g->vrs) % g->lines;
    *hdot = d % g->line_dots;
}

bool ega_tick(EgaDevice *e, uint32_t clocks, uint32_t cpu_hz) {
    Geometry g = geometry(e);
    uint64_t n = (uint64_t)clocks * g.dot_hz + e->dot_frac;
    e->dot_frac = (uint32_t)(n % cpu_hz);
    uint64_t dots = e->dot + n / cpu_hz;
    uint32_t total = frame_dots(&g);
    if (dots < total) {
        e->dot = (uint32_t)dots;
        return false;
    }
    e->dot = (uint32_t)(dots % total);
    e->frame++;
    /* vertical retrace: the interrupt, when the CRTC enables it and isn't
     * holding it clear */
    if ((e->crtc[0x11] & 0x30) == 0x10)
        e->vint = 1;
    return true;
}

uint32_t ega_clocks_to_frame(const EgaDevice *e, uint32_t cpu_hz) {
    Geometry g = geometry(e);
    uint32_t total = frame_dots(&g);
    uint64_t left = total - e->dot % total;          /* dots */
    uint64_t need = left * cpu_hz;                   /* in CPU-clock x dot-clock units */
    need = need > e->dot_frac ? need - e->dot_frac : 0;
    uint64_t c = (need + g.dot_hz - 1) / g.dot_hz;
    return c ? (uint32_t)(c > UINT32_MAX ? UINT32_MAX : c) : 1;
}

bool ega_irq(const EgaDevice *e) { return e->vint; }

/* ── Ports ────────────────────────────────────────────────────────────────── */

static bool crtc_port(const EgaDevice *e, uint16_t port) {
    return (port & 0xFFF0) == ((e->misc & 1) ? 0x3D0 : 0x3B0);
}

static uint8_t beam_colour(const EgaDevice *e, const Geometry *g, uint32_t line, uint32_t hdot);

bool ega_io_read(EgaDevice *e, uint16_t port, uint8_t *val) {
    if ((port & 0xFFF0) == 0x3C0) {
        if (port == 0x3C2) {
            /* input status 0: the switch the clock select bits pick; the
             * vertical interrupt */
            unsigned sel = (e->misc >> 2) & 3;
            *val = (uint8_t)(((e->switches & (8u >> sel)) ? 0x10 : 0) | (e->vint ? 0x80 : 0) | 0x0F);
        } else {
            *val = 0xFF;                       /* the rest are write-only */
        }
        return true;
    }
    if (!crtc_port(e, port))
        return false;
    switch (port & 0xF) {
    case 0xA: {                                /* input status 1 */
        Geometry g = geometry(e);
        uint32_t line, hdot;
        beam(e, &g, &line, &hdot);
        bool vr = line >= g.vrs && line < g.vre;
        bool shown = line < g.vde && hdot < g.hde_dots;
        e->attr_flip = 0;
        /* bits 4-5: two of the colour outputs, as the colour plane enable
         * register's bits 4-5 pick (the BIOS's self-test reads them) */
        uint8_t c = beam_colour(e, &g, line, hdot), diag;
        switch ((e->attr[0x12] >> 4) & 3) {
        case 0:  diag = (uint8_t)((c & 1) | (c >> 2 & 1) << 1); break;       /* blue, red */
        case 1:  diag = (uint8_t)((c >> 1 & 1) | (c >> 3 & 1) << 1); break;  /* green, sec. blue */
        case 2:  diag = (uint8_t)((c >> 4 & 1) | (c >> 5 & 1) << 1); break;  /* sec. green, sec. red */
        default: diag = 0; break;
        }
        *val = (uint8_t)((shown ? 0 : 0x01) | (vr ? 0x08 : 0) | diag << 4);
        return true;
    }
    default:
        *val = 0xFF;                           /* the CRTC's registers are write-only too */
        return true;
    }
}

void ega_io_write(EgaDevice *e, uint16_t port, uint8_t val) {
    switch (port) {
    case 0x3C0:
    case 0x3C1:                                /* the same: one flip-flop for both */
        if (!e->attr_flip) {
            e->attr_index = val & 0x3F;        /* bit 5: the palette back to the display */
        } else if ((e->attr_index & 0x1F) < sizeof e->attr) {
            e->attr[e->attr_index & 0x1F] = val;
        }
        e->attr_flip ^= 1;
        return;
    case 0x3C2: e->misc = val; return;
    case 0x3C4: e->seq_index = val & 7; return;
    case 0x3C5: if (e->seq_index < sizeof e->seq) e->seq[e->seq_index] = val; return;
    case 0x3CC: e->gc_pos[0] = val; return;
    case 0x3CA: e->gc_pos[1] = val; return;
    case 0x3CE: e->gc_index = val & 0xF; return;
    case 0x3CF: if (e->gc_index < sizeof e->gc) e->gc[e->gc_index] = val; return;
    }
    if (!crtc_port(e, port))
        return;
    switch (port & 0xF) {
    case 0x4: case 0x0: case 0x2: case 0x6:
        e->crtc_index = val & 0x1F;
        return;
    case 0x5: case 0x1: case 0x3: case 0x7:
        if (e->crtc_index < sizeof e->crtc) {
            e->crtc[e->crtc_index] = val;
            if (e->crtc_index == 0x11 && !(val & 0x10))
                e->vint = 0;                   /* "clear vertical interrupt" */
        }
        return;
    case 0xA:
        e->feature = val;
        return;
    }
}

/* ── Memory ───────────────────────────────────────────────────────────────── */

static void window(const EgaDevice *e, uint32_t *base, uint32_t *size) {
    switch ((e->gc[6] >> 2) & 3) {
    case 0:  *base = 0xA0000; *size = 0x20000; break;
    case 1:  *base = 0xA0000; *size = 0x10000; break;
    case 2:  *base = 0xB0000; *size = 0x8000;  break;
    default: *base = 0xB8000; *size = 0x8000;  break;
    }
}

bool ega_mem_decoded(const EgaDevice *e, uint32_t addr) {
    uint32_t base, size;
    if (!(e->misc & 2))                        /* RAM disabled */
        return false;
    window(e, &base, &size);
    return addr >= base && addr < base + size;
}

/* The offset within a plane, and in odd/even mode the address's bit 0
 * choosing the plane pair: bit 0 then comes from bit 14 on the 64K card
 * (so its 16K planes hold a 32K window), else it is 0. */
static uint32_t plane_offset(const EgaDevice *e, uint32_t off, bool odd_even) {
    if (odd_even)
        off = (off & ~1u) | (e->plane_size == 0x4000 ? (off >> 14) & 1 : 0);
    return off & (e->plane_size - 1);
}

static uint32_t cpu_offset(const EgaDevice *e, uint32_t addr) {
    uint32_t base, size;
    window(e, &base, &size);
    return addr - base;
}

uint8_t ega_mem_read(EgaDevice *e, uint32_t addr) {
    uint32_t off = cpu_offset(e, addr);
    bool odd_even = (e->gc[5] & 0x10) != 0;
    uint32_t p = plane_offset(e, off, odd_even);
    for (int i = 0; i < 4; i++)
        e->latch[i] = e->vram[i][p];
    if (e->gc[5] & 0x08) {                     /* read mode 1: colour compare */
        uint8_t r = 0xFF;
        for (int i = 0; i < 4; i++) {
            if (!(e->gc[7] >> i & 1)) continue;    /* don't care */
            uint8_t want = (e->gc[2] >> i & 1) ? 0xFF : 0x00;
            r &= (uint8_t)~(e->latch[i] ^ want);
        }
        return r;
    }
    unsigned plane = odd_even ? (e->gc[4] & 2) | (off & 1) : e->gc[4] & 3;
    return e->latch[plane];
}

uint8_t ega_mem_peek(const EgaDevice *e, uint32_t addr) {
    uint32_t off = cpu_offset(e, addr);
    bool odd_even = (e->gc[5] & 0x10) != 0;
    unsigned plane = odd_even ? (e->gc[4] & 2) | (off & 1) : e->gc[4] & 3;
    return e->vram[plane][plane_offset(e, off, odd_even)];
}

static uint8_t alu(const EgaDevice *e, uint8_t v, int plane) {
    uint8_t l = e->latch[plane];
    switch ((e->gc[3] >> 3) & 3) {
    case 1: v &= l; break;
    case 2: v |= l; break;
    case 3: v ^= l; break;
    }
    uint8_t mask = e->gc[8];
    return (uint8_t)((v & mask) | (l & ~mask));
}

void ega_mem_write(EgaDevice *e, uint32_t addr, uint8_t val) {
    uint32_t off = cpu_offset(e, addr);
    bool odd_even = !(e->seq[4] & 4);
    uint8_t planes = e->seq[2] & 0xF;
    if (odd_even)
        planes &= (off & 1) ? 0xA : 0x5;
    uint32_t p = plane_offset(e, off, odd_even);
    switch (e->gc[5] & 3) {
    case 0: {
        unsigned rot = e->gc[3] & 7;
        uint8_t v = (uint8_t)((val >> rot) | (val << (8 - rot)));
        for (int i = 0; i < 4; i++) {
            if (!(planes >> i & 1)) continue;
            uint8_t d = (e->gc[1] >> i & 1) ? ((e->gc[0] >> i & 1) ? 0xFF : 0x00) : v;
            e->vram[i][p] = alu(e, d, i);
        }
        break;
    }
    case 1:                                    /* the latches, as they are */
        for (int i = 0; i < 4; i++)
            if (planes >> i & 1) e->vram[i][p] = e->latch[i];
        break;
    default:                                   /* 2: the data's low bits, one a plane */
        for (int i = 0; i < 4; i++)
            if (planes >> i & 1) e->vram[i][p] = alu(e, (val >> i & 1) ? 0xFF : 0x00, i);
        break;
    }
}

/* ── The picture ──────────────────────────────────────────────────────────── */

/* What the monitor makes of a 6-bit colour output. */
static uint32_t monitor_colour(const EgaDevice *e, uint8_t c, bool lines350) {
    if (e->monitor == EGA_MONITOR_MONO) {
        static uint32_t pal[4];
        if (!pal[1]) mda_palette(MDA_PHOSPHOR_GREEN, pal);
        bool video = c & 0x08, intense = c & 0x10;
        return video ? (intense ? pal[2] : pal[1]) : 0xFF000000u;
    }
    if (e->monitor == EGA_MONITOR_ECD && lines350) {
        unsigned r = (c >> 2 & 1) * 0xAA + (c >> 5 & 1) * 0x55;
        unsigned g = (c >> 1 & 1) * 0xAA + (c >> 4 & 1) * 0x55;
        unsigned b = (c & 1) * 0xAA + (c >> 3 & 1) * 0x55;
        return 0xFF000000u | r << 16 | g << 8 | b;
    }
    /* IRGB, as on the 5153 (and the 5154 in its 200-line mode): bit 4 is
     * intensity; dark yellow is brown */
    unsigned i = (c >> 4) & 1;
    unsigned r = (c >> 2 & 1) * 0xAA + i * 0x55;
    unsigned g = (c >> 1 & 1) * 0xAA + i * 0x55;
    unsigned b = (c & 1) * 0xAA + i * 0x55;
    if ((c & 0x17) == 0x06) g = 0x55;
    return 0xFF000000u | r << 16 | g << 8 | b;
}

void ega_screen_size(const EgaDevice *e, int *w, int *h) {
    Geometry g = geometry(e);
    *w = (int)g.hde_dots;
    *h = (int)(g.vde <= 240 ? g.vde * 2 : g.vde);
    if (*w < 320) *w = 320;
    if (*w > 800) *w = 800;
    if (*h < 200) *h = 200;
    if (*h > 480) *h = 480;
}

/* The CRTC's memory address for character clock ma on row-scan line rs. */
static uint32_t crtc_address(const EgaDevice *e, uint32_t ma, uint32_t rs) {
    uint8_t mode = e->crtc[0x17];
    uint32_t a;
    if (mode & 0x40)
        a = ma;                                /* byte mode */
    else
        a = (ma << 1) | (((mode & 0x20) ? ma >> 15 : ma >> 13) & 1);
    if (!(mode & 0x01)) a = (a & ~0x2000u) | (rs & 1) << 13;   /* CGA's interleave */
    if (!(mode & 0x02)) a = (a & ~0x4000u) | (rs >> 1 & 1) << 14;
    return a & (e->plane_size - 1);
}

/* What the CRTC and attribute controller fetch: the settings a frame's dots
 * come from. */
typedef struct {
    bool graphics, nine, half;
    unsigned cw, max_scan, pan, cs, ce;
    uint32_t chars, offset, lc, start, cursor;
    bool count2, blink_on, char_blink;
    uint8_t enable, map_a, map_b;
} Fetch;

static void fetch_setup(const EgaDevice *e, Fetch *f) {
    f->graphics = e->attr[0x10] & 1;
    f->nine = !(e->seq[1] & 1) && !f->graphics;
    f->half = e->seq[1] & 8;
    f->cw = f->nine ? 9 : 8;
    f->max_scan = e->crtc[9] & 0x1F;
    f->chars = e->crtc[1] + 1u;
    f->offset = e->crtc[0x13] * 2u;
    f->lc = crtc9(e, 0x18, 4);
    f->start = (uint32_t)e->crtc[0xC] << 8 | e->crtc[0xD];
    f->cursor = (uint32_t)e->crtc[0xE] << 8 | e->crtc[0xF];
    f->cs = e->crtc[0xA] & 0x1F;
    f->ce = e->crtc[0xB] & 0x1F;
    f->count2 = e->crtc[0x17] & 0x08;
    f->enable = e->attr[0x12] & 0xF;
    f->blink_on = (e->frame & 16) != 0;        /* the cursor's rate; characters at half it */
    f->char_blink = (e->frame & 32) != 0;
    unsigned pan = e->attr[0x13] & 0xF;
    f->pan = f->nine ? (pan >= 8 ? 0 : pan + 1) : (pan & 7);
    f->map_a = (uint8_t)((e->seq[3] >> 2) & 3);
    f->map_b = (uint8_t)(e->seq[3] & 3);
}

/* The palette indexes of character clock c on a line at (ma_row, rs):
 * f->cw of them (8 in graphics). */
static void fetch_char(const EgaDevice *e, const Fetch *f, uint32_t ma_row, uint32_t rs,
                       uint32_t c, uint8_t *out) {
    uint32_t ma = ma_row + (f->count2 ? c / 2 : c);
    uint32_t a = crtc_address(e, ma, rs);
    if (!f->graphics) {
        uint8_t ch = e->vram[0][a], at = e->vram[1][a];
        uint8_t map = (at & 8) ? f->map_a : f->map_b;
        uint32_t fa = ((uint32_t)map * 0x4000u + (uint32_t)ch * 32u + rs) & (e->plane_size - 1);
        uint8_t bits = e->vram[2][fa];
        uint8_t fg = at & 0xF, bg = at >> 4;
        if (e->attr[0x10] & 0x08) {            /* blink, not bright backgrounds */
            if ((bg & 8) && !f->char_blink) fg = bg & 7;
            bg &= 7;
        }
        bool ul = (e->attr[0x10] & 0x02) && (at & 7) == 1 && rs == (e->crtc[0x14] & 0x1Fu);
        bool cur = ma == f->cursor && f->blink_on && rs >= f->cs && (rs < f->ce || f->ce <= f->cs);
        for (unsigned x = 0; x < f->cw; x++) {
            bool on;
            if (x < 8) on = bits >> (7 - x) & 1;
            else on = (e->attr[0x10] & 0x04) && ch >= 0xC0 && ch <= 0xDF && (bits & 1);
            if (ul || cur) on = true;
            out[x] = (on ? fg : bg) & f->enable;
        }
    } else if (e->gc[5] & 0x20) {              /* the CGA's 2 bits a pixel */
        uint8_t p0 = e->vram[0][a], p1 = e->vram[1][a], p2 = e->vram[2][a], p3 = e->vram[3][a];
        for (unsigned x = 0; x < 8; x++) {
            uint8_t lo = x < 4 ? p0 : p1, hi = x < 4 ? p2 : p3;
            unsigned sh = 6 - 2 * (x & 3);
            out[x] = (uint8_t)((((lo >> sh) & 3) | ((hi >> sh) & 3) << 2) & f->enable);
        }
    } else {                                   /* planar */
        uint8_t p0 = e->vram[0][a], p1 = e->vram[1][a], p2 = e->vram[2][a], p3 = e->vram[3][a];
        for (unsigned x = 0; x < 8; x++) {
            unsigned b = 7 - x;
            out[x] = (uint8_t)(((p0 >> b & 1) | (p1 >> b & 1) << 1 |
                                (p2 >> b & 1) << 2 | (p3 >> b & 1) << 3) & f->enable);
        }
    }
}

/* The next line's row address and row scan. */
static void next_line(const Fetch *f, uint32_t *ma_row, uint32_t *rs) {
    if (*rs == f->max_scan) { *rs = 0; *ma_row += f->offset; }
    else *rs = (*rs + 1) & 0x1F;
}

/* Where shown line y fetches from. */
static void line_start(const EgaDevice *e, const Fetch *f, uint32_t y, uint32_t *ma_row, uint32_t *rs) {
    uint32_t from = 0;
    *ma_row = f->start;
    *rs = e->crtc[8] & 0x1F;
    if (y >= f->lc) { from = f->lc; *ma_row = 0; *rs = 0; }
    uint32_t n = y - from;
    if (*rs <= f->max_scan) {                  /* the usual case, at once */
        uint32_t k = *rs + n, scans = f->max_scan + 1;
        *ma_row += k / scans * f->offset;
        *rs = k % scans;
    } else {
        while (n--) next_line(f, ma_row, rs);
    }
}

/* The 6-bit colour the attribute controller puts out at the beam: what
 * input status 1's diagnostic bits look at. */
static uint8_t beam_colour(const EgaDevice *e, const Geometry *g, uint32_t line, uint32_t hdot) {
    if (line >= g->vde || hdot >= g->hde_dots || !(e->attr_index & 0x20) || !(e->crtc[0x17] & 0x80))
        return 0;
    Fetch f;
    fetch_setup(e, &f);
    uint32_t ma_row, rs;
    line_start(e, &f, line, &ma_row, &rs);
    uint32_t i = (f.half ? hdot / 2 : hdot) + f.pan;
    uint8_t px[16];
    fetch_char(e, &f, ma_row, rs, i / f.cw, px);
    return e->attr[px[i % f.cw]] & 0x3F;
}

void ega_render(const EgaDevice *e, uint32_t *argb, int w, int h) {
    Geometry g = geometry(e);
    bool lines350 = g.vde > 240;
    int rep = lines350 ? 1 : 2;
    /* the palette being loaded (attribute index bit 5 clear) or the CRTC
     * held in reset: no picture */
    bool blank = !(e->attr_index & 0x20) || !(e->crtc[0x17] & 0x80);
    uint32_t pal[16];
    for (int i = 0; i < 16; i++)
        pal[i] = monitor_colour(e, e->attr[i] & 0x3F, lines350);
    for (int i = 0; i < w * h; i++) argb[i] = 0xFF000000u;
    if (blank) return;

    Fetch f;
    fetch_setup(e, &f);
    uint8_t line_px[1024 + 16];
    uint32_t ma_row, rs;
    line_start(e, &f, 0, &ma_row, &rs);
    for (uint32_t y = 0; y < g.vde; y++) {
        if (y == f.lc) { ma_row = 0; rs = 0; }
        uint32_t n = 0;                        /* pixels (at the character clock's dots) */
        for (uint32_t c = 0; c <= f.chars && n + f.cw <= sizeof line_px; c++, n += f.cw)
            fetch_char(e, &f, ma_row, rs, c, line_px + n);
        /* to the bitmap: panned, dots doubled with the clock halved, lines
         * doubled in 200-line modes */
        for (int r = 0; r < rep; r++) {
            int yy = (int)y * rep + r;
            if (yy >= h) break;
            uint32_t *row = argb + (size_t)yy * (size_t)w;
            for (int x = 0; x < w; x++) {
                uint32_t i = (uint32_t)(f.half ? x / 2 : x) + f.pan;
                if (i < n && (uint32_t)x < g.hde_dots) row[x] = pal[line_px[i]];
            }
        }
        next_line(&f, &ma_row, &rs);
    }
}

void ega_describe(const EgaDevice *e, char *buf, unsigned len) {
    Geometry g = geometry(e);
    bool graphics = e->attr[0x10] & 1;
    static const char *const mon[] = { "Enhanced Color Display", "Color Display", "Monochrome Display" };
    snprintf(buf, len, "%s, %ux%u dots%s, %s clock; %uK; %s\n"
             "misc %02X, seq %02X %02X %02X %02X %02X, gc mode %02X misc %02X; "
             "start %04X, cursor %04X; frame %u%s",
             graphics ? ((e->gc[5] & 0x20) ? "CGA graphics" : "planar graphics") : "text",
             g.hde_dots, g.vde, (e->seq[1] & 8) ? " (dots doubled)" : "",
             g.dot_hz == DOT_16MHZ ? "16.257 MHz" : "14.318 MHz",
             e->plane_size * 4 / 1024, mon[e->monitor],
             e->misc, e->seq[0], e->seq[1], e->seq[2], e->seq[3], e->seq[4], e->gc[5], e->gc[6],
             (unsigned)(e->crtc[0xC] << 8 | e->crtc[0xD]), (unsigned)(e->crtc[0xE] << 8 | e->crtc[0xF]),
             e->frame, e->vint ? ", vertical interrupt pending" : "");
    size_t n = strlen(buf);
    if (n + 8 < len) {
        n += (size_t)snprintf(buf + n, len - n, "\ncrtc");
        for (unsigned i = 0; i < sizeof e->crtc && n + 4 < len; i++)
            n += (size_t)snprintf(buf + n, len - n, " %02X", e->crtc[i]);
    }
}
