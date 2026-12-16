/*
 * video_win32.c - the Win32 video window (gemu/video_win32.h).
 */
#include "gemu/video_win32.h"
#include "gemu/win32_compat.h"   /* GetAncestor on NT 4 too */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VIDEO_CLASS L"GemuVideoWindow"

struct GemuVideoWin32 {
    HWND      hwnd;
    uint32_t *fb;                  /* the latest frame */
    int       fb_w, fb_h, fb_cap;
    int       width, height;       /* framebuffer geometry */
    int       aspect_w, aspect_h;
    int       want_w, want_h;      /* picture size asked for (client area) */
    /* A strip of the frame scaled to the picture's size, in the screen's
     * pixel format (draw_area) */
    uint8_t  *scaled;
    size_t    scaled_cap;
    int       sc_x, sc_y, sc_w, sc_h;  /* the picture rect it was scaled for */
    int       sc_bpp, sc_stride;       /* 16 or 32 (8 on Win32s); stride in pixels */
    int       sc_k;                    /* picture width / framebuffer width if whole, else 0 */
    bool      sc_gdi;                  /* GDI stretches the frame itself (gdi_stretch()) */
    uint32_t *src32;                   /* for that, an indexed frame in ARGB */
    int       src32_cap;
    bool      sc_valid;
    /* xmap[dx]: the framebuffer column picture column dx shows (worked out
     * once per size: a division per pixel is a library call on ARM); row:
     * one framebuffer row in RGB565 */
    int      *xmap;
    uint16_t *row;
    int       xmap_cap, row_cap;
    /* Or the frame as palette indices (take_indexed): ifb, shown through
     * ipal (ARGB) / ipal565, index & imask */
    bool      indexed;
    uint8_t  *ifb;
    int       ifb_cap;
    unsigned  imask;
    uint32_t  ipal[256];
    uint16_t  ipal565[256];
    /* Win32s: GDI draws 8-bit bottom-up DIBs only.  The frame goes to it
     * as palette indices into hpal - the frame's own palette (indexed) or
     * a 6x6x6 cube that q8 maps RGB555 to - stretched by StretchDIBits, or
     * (should that fail: w32s_nostretch) scaled here into 8-bit strips. */
    bool      w32s, w32s_nostretch;
    HPALETTE  hpal;
    uint32_t  pal_rgb[256];
    int       pal_n;
    uint8_t  *src8;                    /* rows of the frame as indices, bottom-up */
    size_t    src8_cap;
    uint8_t  *q8;                      /* RGB555 -> cube index */
    /* framebuffer area taken in but not drawn yet (x1 < 0: none) */
    int       pend_x0, pend_y0, pend_x1, pend_y1;
    bool    (*on_message)(void *ud, HWND, UINT, WPARAM, LPARAM, LRESULT *);
    void     *ud;
};

void gemu_win32_utf16(const char *s, wchar_t *out, int n) {
    if (n <= 0) return;
    out[0] = 0;
    if (!s) return;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, out, n))
        MultiByteToWideChar(CP_ACP, 0, s, -1, out, n);
    out[n - 1] = 0;
}

/* ── Drawing ─────────────────────────────────────────────────────────────── */

void gemu_video_win32_picture_rect(const GemuVideoWin32 *v, int *x, int *y, int *w, int *h) {
    RECT c;
    GetClientRect(v->hwnd, &c);
    int pw = v->width > 0 ? v->width : 1, ph = v->height > 0 ? v->height : 1;
    if (v->aspect_w > 0 && v->aspect_h > 0) { pw = v->aspect_w; ph = v->aspect_h; }
    int rw = c.right, rh = (int)((long long)c.right * ph / pw);
    if (rh > c.bottom) { rh = c.bottom; rw = (int)((long long)c.bottom * pw / ph); }
    *x = (c.right - rw) / 2;
    *y = (c.bottom - rh) / 2;
    *w = rw;
    *h = rh;
}

/* GEMU scales frames itself (nearest neighbour) and hands GDI rows that
 * need no stretching.  Stretching in GDI (StretchDIBits or StretchBlt with
 * COLORONCOLOR) draws nothing at all in a Remote Desktop session on PiXP,
 * while SetDIBitsToDevice works everywhere (tests/rdp/render_test.c).
 *
 * Each frame only the part that changed is scaled and drawn again: a big
 * window over Remote Desktop would otherwise send the whole picture every
 * frame.  It is scaled a strip of STRIP_ROWS picture rows at a time, each
 * strip drawn as soon as it's made, in the screen's own format (RGB565 on
 * a 16-bit screen, so GDI has nothing to convert).  A strip stays in the
 * cache; a whole picture doesn't (2x in 32 bits is nearly 1 MB), and on
 * the Pi writing that out to memory took four times as long as drawing it
 * (tests/rdp/blit_bench.c). */
#define STRIP_ROWS 32

/* for GEMU_STATS: time taking frames in, scaling, and in GDI */
static LONGLONG st_take, st_scale, st_gdi;
static long st_calls;

void gemu_video_win32_stats(double *take_ms, double *scale_ms, double *gdi_ms, long *calls) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    double k = 1000.0 / (double)f.QuadPart;
    *take_ms = st_take * k; *scale_ms = st_scale * k; *gdi_ms = st_gdi * k; *calls = st_calls;
    st_take = st_scale = st_gdi = 0;
    st_calls = 0;
}

static LONGLONG qpc(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}

/* First picture pixel showing framebuffer pixel s (picture size dn,
 * framebuffer size sn): the smallest d with d * sn / dn >= s. */
static int dest_of(int s, int dn, int sn) {
    return (int)(((long long)s * dn + sn - 1) / sn);
}

/* ── Win32s: 8-bit, through a palette ───────────────────────────────────── */

#define CUBE 6                         /* levels a channel: 216 colours */

static const uint32_t *cube_colours(void) {
    static uint32_t c[CUBE * CUBE * CUBE];
    if (!c[CUBE * CUBE * CUBE - 1])
        for (int r = 0; r < CUBE; r++)
            for (int g = 0; g < CUBE; g++)
                for (int b = 0; b < CUBE; b++)
                    c[(r * CUBE + g) * CUBE + b] = (uint32_t)(r * 51) << 16 | (uint32_t)(g * 51) << 8 | (uint32_t)(b * 51);
    return c;
}

/* RGB555 -> the nearest cube colour, made once */
static bool make_q8(GemuVideoWin32 *v) {
    if (v->q8) return true;
    if (!(v->q8 = malloc(32768))) return false;
    for (int i = 0; i < 32768; i++) {
        int r = ((i >> 10) * 5 + 15) / 31, g = (((i >> 5) & 31) * 5 + 15) / 31, b = ((i & 31) * 5 + 15) / 31;
        v->q8[i] = (uint8_t)((r * CUBE + g) * CUBE + b);
    }
    return true;
}

/* A framebuffer pixel as its palette index */
static inline uint8_t index8(const GemuVideoWin32 *v, int sx, int sy) {
    if (v->indexed) return (uint8_t)(v->ifb[(size_t)sy * v->fb_w + sx] & v->imask);
    uint32_t c = v->fb[(size_t)sy * v->fb_w + sx];
    return v->q8[((c >> 9) & 0x7C00) | ((c >> 6) & 0x03E0) | ((c >> 3) & 0x001F)];
}

/* The palette the frame wants, selected into dc and realized (a new one
 * made when the frame's colours changed).  False without one. */
static bool select_palette(GemuVideoWin32 *v, HDC dc) {
    const uint32_t *cols = v->indexed ? v->ipal : cube_colours();
    int n = v->indexed ? (int)v->imask + 1 : CUBE * CUBE * CUBE;
    if (!v->indexed && !make_q8(v)) return false;
    if (!v->hpal || n != v->pal_n || memcmp(cols, v->pal_rgb, (size_t)n * sizeof *cols)) {
        struct { WORD ver, n; PALETTEENTRY e[256]; } lp = { 0x300, (WORD)n, { { 0 } } };
        for (int i = 0; i < n; i++)
            lp.e[i] = (PALETTEENTRY){ (BYTE)(cols[i] >> 16), (BYTE)(cols[i] >> 8), (BYTE)cols[i], 0 };
        HPALETTE p = CreatePalette((LOGPALETTE *)&lp);
        if (!p) return false;
        if (v->hpal) DeleteObject(v->hpal);   /* in no DC: each draw's own DC selects it */
        v->hpal = p;
        memcpy(v->pal_rgb, cols, (size_t)n * sizeof *cols);
        v->pal_n = n;
    }
    SelectPalette(dc, v->hpal, FALSE);
    RealizePalette(dc);
    return true;
}

/* An 8-bit DIB header, rows high, its colour table indices into the
 * palette selected (DIB_PAL_COLORS) */
typedef struct { BITMAPINFOHEADER h; WORD idx[256]; } Bmi8;

static void bmi8(const GemuVideoWin32 *v, Bmi8 *b, int width, int rows) {
    b->h = (BITMAPINFOHEADER){
        .biSize = sizeof(BITMAPINFOHEADER), .biWidth = width,
        .biHeight = rows,                 /* bottom-up: Win32s draws no other kind */
        .biPlanes = 1, .biBitCount = 8, .biCompression = BI_RGB, .biClrUsed = (DWORD)v->pal_n,
    };
    for (int i = 0; i < 256; i++) b->idx[i] = (WORD)(i < v->pal_n ? i : 0);
}

/* Framebuffer rows [sy0,sy1) stretched by GDI to the picture rows they
 * cover.  False if StretchDIBits failed (then it is scaled here). */
static bool stretch_rows8(GemuVideoWin32 *v, HDC dc, int sy0, int sy1) {
    int rows = sy1 - sy0;
    int dy0 = dest_of(sy0, v->sc_h, v->fb_h), dy1 = dest_of(sy1, v->sc_h, v->fb_h);
    if (rows <= 0 || dy1 <= dy0) return true;
    int stride = (v->fb_w + 3) & ~3;
    size_t need = (size_t)stride * rows;
    if (need > v->src8_cap) {
        uint8_t *p = realloc(v->src8, need);
        if (!p) return true;
        v->src8 = p;
        v->src8_cap = need;
    }
    LONGLONG t0 = qpc();
    for (int j = 0; j < rows; j++) {
        uint8_t *o = v->src8 + (size_t)(rows - 1 - j) * stride;   /* bottom-up */
        for (int sx = 0; sx < v->fb_w; sx++) o[sx] = index8(v, sx, sy0 + j);
    }
    Bmi8 b;
    bmi8(v, &b, v->fb_w, rows);
    LONGLONG t1 = qpc();
    st_scale += t1 - t0;
    SetStretchBltMode(dc, COLORONCOLOR);
    int r = StretchDIBits(dc, v->sc_x, v->sc_y + dy0, v->sc_w, dy1 - dy0, 0, 0, v->fb_w, rows,
                          v->src8, (BITMAPINFO *)&b, DIB_PAL_COLORS, SRCCOPY);
    st_gdi += qpc() - t1;
    st_calls++;
    return r != 0 && r != (int)GDI_ERROR;
}

/* Draw picture rows [y0,y1), columns [dx0,dx1), from the strip (its row 0
 * is picture row y0). */
static void blit_strip(GemuVideoWin32 *v, HDC dc, int y0, int y1, int dx0, int dx1) {
    int rows = y1 - y0, cols = dx1 - dx0;
    if (rows <= 0 || cols <= 0) return;
    if (v->sc_bpp == 8) {                /* Win32s: bottom-up, palette indices */
        Bmi8 b;
        bmi8(v, &b, v->sc_stride, rows);
        LONGLONG t0 = qpc();
        SetDIBitsToDevice(dc, v->sc_x + dx0, v->sc_y + y0, cols, rows,
                          dx0, 0, 0, rows, v->scaled, (BITMAPINFO *)&b, DIB_PAL_COLORS);
        st_gdi += qpc() - t0;
        st_calls++;
        return;
    }
    struct { BITMAPINFOHEADER h; DWORD masks[3]; } bmi = { .h = {
        .biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = v->sc_stride,
        .biHeight = -rows,             /* top-down rows */
        .biPlanes = 1,
        .biBitCount = (WORD)v->sc_bpp, /* 32: 0xAARRGGBB in memory is B,G,R,A, a DIB's order */
        .biCompression = v->sc_bpp == 16 ? BI_BITFIELDS : BI_RGB,
    }, .masks = { 0xF800, 0x07E0, 0x001F } };
    LONGLONG t0 = qpc();
    SetDIBitsToDevice(dc, v->sc_x + dx0, v->sc_y + y0, cols, rows,
                      dx0, 0, 0, rows, v->scaled, (BITMAPINFO *)&bmi, DIB_RGB_COLORS);
    st_gdi += qpc() - t0;
    st_calls++;
}

/* One framebuffer row's [sx0,sx1) at twice the width into out (the
 * picture column 2 * sx0).  On a 16-bit screen two pixels are one 32-bit
 * store (out is 4-byte aligned: 2 * sx0 pixels of 2 bytes). */
static void scale_row_2x(GemuVideoWin32 *v, uint8_t *out, int sy, int sx0, int sx1) {
    if (v->indexed) {
        const uint8_t *in = v->ifb + (size_t)sy * v->fb_w;
        const unsigned m = v->imask;
        uint32_t *o = (uint32_t *)out;
        if (v->sc_bpp == 16) {
            const uint16_t *pal = v->ipal565;
            for (int sx = sx0; sx < sx1; sx++) *o++ = pal[in[sx] & m] * 0x00010001u;
        } else {
            const uint32_t *pal = v->ipal;
            for (int sx = sx0; sx < sx1; sx++) { uint32_t c = pal[in[sx] & m]; o[0] = c; o[1] = c; o += 2; }
        }
        return;
    }
    const uint32_t *in = v->fb + (size_t)sy * v->fb_w;
    uint32_t *o = (uint32_t *)out;
    if (v->sc_bpp == 16) {
        for (int sx = sx0; sx < sx1; sx++) {
            uint32_t c = in[sx];
            *o++ = (((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F)) * 0x00010001u;
        }
    } else {
        for (int sx = sx0; sx < sx1; sx++) { o[0] = in[sx]; o[1] = in[sx]; o += 2; }
    }
}

/* Whether GDI should stretch the frame itself: on the Pi's own 32-bit
 * screen GDI stretches a 256x240 frame to the whole screen in ~9 ms, where
 * making the big picture here (memory runs at 150-450 MB/s) and handing it
 * over took ~25 ms (tests/rdp/stretch_bench.c, mem_bench.c).  Not over
 * Remote Desktop, where PiXP's GDI stretching draws nothing; not on a
 * 16-bit screen (untried); not at 1x, nothing to stretch. */
static bool gdi_stretch(const GemuVideoWin32 *v, int bpp, int w, int h) {
    return bpp == 32 && (w != v->fb_w || h != v->fb_h) && !GetSystemMetrics(SM_REMOTESESSION);
}

/* Framebuffer rows [sy0,sy1), all their width, stretched by GDI to the
 * picture rows they cover. */
static void stretch_rows(GemuVideoWin32 *v, HDC dc, int sy0, int sy1) {
    int rows = sy1 - sy0;
    int dy0 = dest_of(sy0, v->sc_h, v->fb_h), dy1 = dest_of(sy1, v->sc_h, v->fb_h);
    if (rows <= 0 || dy1 <= dy0) return;
    LONGLONG t0 = qpc();
    const uint32_t *bits;
    if (v->indexed) {
        const unsigned m = v->imask;
        uint32_t *o = v->src32 + (size_t)sy0 * v->fb_w;
        const uint8_t *in = v->ifb + (size_t)sy0 * v->fb_w;
        for (size_t i = 0, n = (size_t)rows * v->fb_w; i < n; i++) o[i] = v->ipal[in[i] & m];
        bits = v->src32 + (size_t)sy0 * v->fb_w;
    } else {
        bits = v->fb + (size_t)sy0 * v->fb_w;
    }
    BITMAPINFOHEADER bmi = {
        .biSize = sizeof(BITMAPINFOHEADER), .biWidth = v->fb_w, .biHeight = -rows,
        .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
    };
    LONGLONG t1 = qpc();
    st_scale += t1 - t0;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, v->sc_x, v->sc_y + dy0, v->sc_w, dy1 - dy0, 0, 0, v->fb_w, rows,
                  bits, (BITMAPINFO *)&bmi, DIB_RGB_COLORS, SRCCOPY);
    st_gdi += qpc() - t1;
    st_calls++;
}

/* Scale framebuffer area [sx0,sx1) x [sy0,sy1) and draw it. */
static void draw_area(GemuVideoWin32 *v, HDC dc, int sx0, int sy0, int sx1, int sy1) {
    if (v->sc_gdi && v->sc_bpp == 8) {
        if (stretch_rows8(v, dc, sy0, sy1)) return;
        v->w32s_nostretch = true;        /* scaled here from now on: the whole picture */
        v->sc_valid = false;
        InvalidateRect(v->hwnd, NULL, FALSE);
        return;
    }
    if (v->sc_gdi) {
        stretch_rows(v, dc, sy0, sy1);
        return;
    }
    int w = v->sc_w, h = v->sc_h;
    int dx0 = dest_of(sx0, w, v->fb_w), dx1 = dest_of(sx1, w, v->fb_w);
    int dy0 = dest_of(sy0, h, v->fb_h), dy1 = dest_of(sy1, h, v->fb_h);
    if (dx1 <= dx0 || dy1 <= dy0) return;
    size_t px = v->sc_bpp / 8, row = (size_t)v->sc_stride * px;
    const int *xmap = v->xmap;
    int sxa = xmap[dx0], sxb = xmap[dx1 - 1];   /* framebuffer columns needed */
    for (int y0 = dy0; y0 < dy1; y0 += STRIP_ROWS) {
        int y1 = y0 + STRIP_ROWS < dy1 ? y0 + STRIP_ROWS : dy1;
        int last_sy = -1;
        LONGLONG t0 = qpc();
        if (v->sc_bpp == 8) {           /* Win32s: indices, the strip's rows bottom-up */
            uint8_t *line = (uint8_t *)v->row;
            for (int dy = y0; dy < y1; dy++) {
                int sy = (int)((long long)dy * v->fb_h / h);
                uint8_t *out = v->scaled + (size_t)(y1 - 1 - dy) * row + dx0;
                if (sy == last_sy) {
                    memcpy(out, out + row, (size_t)(dx1 - dx0));
                    continue;
                }
                last_sy = sy;
                for (int sx = sxa; sx <= sxb; sx++) line[sx] = index8(v, sx, sy);
                for (int dx = dx0; dx < dx1; dx++) *out++ = line[xmap[dx]];
            }
            st_scale += qpc() - t0;
            blit_strip(v, dc, y0, y1, dx0, dx1);
            continue;
        }
        for (int dy = y0; dy < y1; dy++) {
            int sy = (int)((long long)dy * v->fb_h / h);
            uint8_t *out = v->scaled + (size_t)(dy - y0) * row + dx0 * px;
            if (sy == last_sy) {               /* same framebuffer row: copy the last one */
                memcpy(out, out - row, (size_t)(dx1 - dx0) * px);
                continue;
            }
            last_sy = sy;
            if (v->sc_k == 2) {             /* 2x: each pixel twice, no column map */
                scale_row_2x(v, out, sy, sx0, sx1);
                continue;
            }
            if (v->indexed) {               /* palette indices: straight to the screen's format */
                const uint8_t *in = v->ifb + (size_t)sy * v->fb_w;
                const unsigned m = v->imask;
                if (v->sc_bpp == 16) {
                    uint16_t *line = v->row;
                    for (int sx = sxa; sx <= sxb; sx++) line[sx] = v->ipal565[in[sx] & m];
                    uint16_t *o = (uint16_t *)out;
                    for (int dx = dx0; dx < dx1; dx++) *o++ = line[xmap[dx]];
                } else {
                    uint32_t *o = (uint32_t *)out;
                    for (int dx = dx0; dx < dx1; dx++) *o++ = v->ipal[in[xmap[dx]] & m];
                }
                continue;
            }
            const uint32_t *in = v->fb + (size_t)sy * v->fb_w;
            if (v->sc_bpp == 16) {
                uint16_t *line = v->row;         /* each column converted once */
                for (int sx = sxa; sx <= sxb; sx++) {
                    uint32_t c = in[sx];
                    line[sx] = (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
                }
                uint16_t *o = (uint16_t *)out;
                for (int dx = dx0; dx < dx1; dx++) *o++ = line[xmap[dx]];
            } else {
                uint32_t *o = (uint32_t *)out;
                for (int dx = dx0; dx < dx1; dx++) *o++ = in[xmap[dx]];
            }
        }
        st_scale += qpc() - t0;
        blit_strip(v, dc, y0, y1, dx0, dx1);
    }
}

/* Make sure the strip, xmap and row match the window and the screen;
 * *remade if they changed (all of the picture is to be drawn).  False if
 * there's nothing to draw. */
static bool picture_ready(GemuVideoWin32 *v, HDC dc, bool *remade) {
    int x, y, w, h;
    gemu_video_win32_picture_rect(v, &x, &y, &w, &h);
    *remade = false;
    if (w <= 0 || h <= 0 || !(v->indexed ? (void *)v->ifb : (void *)v->fb) ||
        v->fb_w <= 0 || v->fb_h <= 0)
        return false;
    int bpp = GetDeviceCaps(dc, BITSPIXEL) * GetDeviceCaps(dc, PLANES) == 16 ? 16 : 32;
    bool gdi = gdi_stretch(v, bpp, w, h);
    if (v->w32s) {                       /* 8-bit DIBs only; GDI stretches them fast there */
        bpp = 8;
        gdi = !v->w32s_nostretch;
        if (!v->indexed && !make_q8(v)) return false;
    }
    if (v->sc_valid && x == v->sc_x && y == v->sc_y && w == v->sc_w && h == v->sc_h &&
        bpp == v->sc_bpp && gdi == v->sc_gdi)
        return true;
    if (gdi && v->fb_w * v->fb_h > v->src32_cap) {
        uint32_t *p = realloc(v->src32, (size_t)v->fb_w * v->fb_h * sizeof(*p));
        if (!p) gdi = false;
        else { v->src32 = p; v->src32_cap = v->fb_w * v->fb_h; }
    }
    int stride = bpp == 8 ? (w + 3) & ~3 : bpp == 16 ? (w + 1) & ~1 : w;   /* DIB rows are whole DWORDs */
    size_t need = (size_t)stride * STRIP_ROWS * (bpp / 8);   /* 8-bit: its row needs fb_w bytes of row */
    if (need > v->scaled_cap) {
        uint8_t *p = realloc(v->scaled, need);
        if (!p) { v->sc_valid = false; return false; }
        v->scaled = p;
        v->scaled_cap = need;
    }
    if (w > v->xmap_cap) {
        int *p = realloc(v->xmap, (size_t)w * sizeof(*p));
        if (!p) { v->sc_valid = false; return false; }
        v->xmap = p;
        v->xmap_cap = w;
    }
    if (v->fb_w > v->row_cap) {
        uint16_t *p = realloc(v->row, (size_t)v->fb_w * sizeof(*p));
        if (!p) { v->sc_valid = false; return false; }
        v->row = p;
        v->row_cap = v->fb_w;
    }
    for (int dx = 0; dx < w; dx++) v->xmap[dx] = (int)((long long)dx * v->fb_w / w);
    v->sc_x = x; v->sc_y = y; v->sc_w = w; v->sc_h = h;
    v->sc_bpp = bpp;
    v->sc_stride = stride;
    v->sc_k = bpp != 8 && w % v->fb_w == 0 ? w / v->fb_w : 0;   /* (no 2x shortcut in 8 bits) */
    v->sc_gdi = gdi;
    v->sc_valid = true;
    *remade = true;
    return true;
}

static void draw_picture(GemuVideoWin32 *v, HDC dc) {
    bool remade;
    if (!picture_ready(v, dc, &remade)) {
        int x, y, w, h;
        gemu_video_win32_picture_rect(v, &x, &y, &w, &h);
        RECT r = { x, y, x + w, y + h };
        FillRect(dc, &r, GetStockObject(BLACK_BRUSH));
        return;
    }
    draw_area(v, dc, 0, 0, v->fb_w, v->fb_h);
}

/* The whole client area: the picture and black bars around it. */
static void paint(GemuVideoWin32 *v, HDC dc) {
    if (v->w32s && (v->indexed ? (void *)v->ifb : (void *)v->fb)) select_palette(v, dc);
    RECT c;
    int x, y, w, h;
    GetClientRect(v->hwnd, &c);
    gemu_video_win32_picture_rect(v, &x, &y, &w, &h);
    RECT bars[4] = {
        { 0, 0, c.right, y }, { 0, y + h, c.right, c.bottom },
        { 0, y, x, y + h },   { x + w, y, c.right, y + h },
    };
    for (int i = 0; i < 4; i++)
        if (bars[i].right > bars[i].left && bars[i].bottom > bars[i].top)
            FillRect(dc, &bars[i], GetStockObject(BLACK_BRUSH));
    draw_picture(v, dc);
}

/* A whole new frame (in fb or ifb): all of it to draw */
static void take_all(GemuVideoWin32 *v, int w, int h, bool resized) {
    v->fb_w = w;
    v->fb_h = h;
    if (resized) {
        v->sc_valid = false;
        v->pend_x1 = -1;
        InvalidateRect(v->hwnd, NULL, FALSE);
    } else {
        v->pend_x0 = 0; v->pend_y0 = 0;
        v->pend_x1 = w - 1; v->pend_y1 = h - 1;
    }
}

static void take_indexed(GemuVideoWin32 *v, const uint8_t *px, const uint32_t *pal,
                         unsigned mask, int w, int h);

void gemu_video_win32_take_indexed(GemuVideoWin32 *v, const uint8_t *px, const uint32_t *pal,
                                   unsigned mask, int w, int h) {
    if (!v || !px || !pal || w <= 0 || h <= 0) return;
    LONGLONG t0 = qpc();
    take_indexed(v, px, pal, mask, w, h);
    st_take += qpc() - t0;
}

static void take_indexed(GemuVideoWin32 *v, const uint8_t *px, const uint32_t *pal,
                         unsigned mask, int w, int h) {
    mask &= 0xFFu;
    bool resized = (w != v->fb_w || h != v->fb_h);
    if (w * h > v->ifb_cap) {
        uint8_t *p = realloc(v->ifb, (size_t)w * h);
        if (!p) return;
        v->ifb = p;
        v->ifb_cap = w * h;
    }
    if (resized || !v->indexed || mask != v->imask ||
        memcmp(pal, v->ipal, (mask + 1) * sizeof(*pal))) {
        memcpy(v->ipal, pal, (mask + 1) * sizeof(*pal));
        for (unsigned i = 0; i <= mask; i++) {
            uint32_t c = pal[i];
            v->ipal565[i] = (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
        }
        v->imask = mask;
        memcpy(v->ifb, px, (size_t)w * h);
        v->indexed = true;
        take_all(v, w, h, resized);
        return;
    }
    if (v->pend_x1 < 0) { v->pend_x0 = w; v->pend_y0 = h; v->pend_y1 = -1; }
    for (int y = 0; y < h; y++) {
        const uint8_t *in = px + (size_t)y * w;
        uint8_t *old = v->ifb + (size_t)y * w;
        if (!memcmp(in, old, (size_t)w)) continue;
        int l = 0, r = w - 1;
        while (in[l] == old[l]) l++;
        while (in[r] == old[r]) r--;
        if (l < v->pend_x0) v->pend_x0 = l;
        if (r > v->pend_x1) v->pend_x1 = r;
        if (y < v->pend_y0) v->pend_y0 = y;
        if (y > v->pend_y1) v->pend_y1 = y;
        memcpy(old + l, in + l, (size_t)(r - l + 1));
    }
}

void gemu_video_win32_take_argb(GemuVideoWin32 *v, const uint32_t *pixels, int w, int h) {
    if (!v || !pixels || w <= 0 || h <= 0) return;
    bool resized = (w != v->fb_w || h != v->fb_h);
    if (w * h > v->fb_cap) {
        uint32_t *fb = realloc(v->fb, (size_t)w * h * sizeof(*fb));
        if (!fb) return;
        v->fb = fb;
        v->fb_cap = w * h;
    }
    if (resized || v->indexed) {
        memcpy(v->fb, pixels, (size_t)w * h * sizeof(*pixels));
        v->indexed = false;
        take_all(v, w, h, resized);
        return;
    }
    /* What changed since the last frame, added to what's waiting */
    if (v->pend_x1 < 0) { v->pend_x0 = w; v->pend_y0 = h; v->pend_y1 = -1; }
    for (int y = 0; y < h; y++) {
        const uint32_t *in = pixels + (size_t)y * w;
        uint32_t *old = v->fb + (size_t)y * w;
        if (!memcmp(in, old, (size_t)w * sizeof(*in))) continue;
        int l = 0, r = w - 1;
        while (in[l] == old[l]) l++;
        while (in[r] == old[r]) r--;
        if (l < v->pend_x0) v->pend_x0 = l;
        if (r > v->pend_x1) v->pend_x1 = r;
        if (y < v->pend_y0) v->pend_y0 = y;
        if (y > v->pend_y1) v->pend_y1 = y;
        memcpy(old + l, in + l, (size_t)(r - l + 1) * sizeof(*in));
    }
}

bool gemu_video_win32_pending(const GemuVideoWin32 *v) {
    return v && v->pend_x1 >= 0;
}

void gemu_video_win32_draw(GemuVideoWin32 *v) {
    if (!v || !(v->indexed ? (void *)v->ifb : (void *)v->fb)) return;
    HDC dc = GetDC(v->hwnd);
    bool remade;
    if (v->w32s && !select_palette(v, dc)) {
        ReleaseDC(v->hwnd, dc);
        return;
    }
    if (picture_ready(v, dc, &remade)) {
        if (remade)
            draw_area(v, dc, 0, 0, v->fb_w, v->fb_h);
        else if (v->pend_x1 >= 0)
            draw_area(v, dc, v->pend_x0, v->pend_y0, v->pend_x1 + 1, v->pend_y1 + 1);
    }
    v->pend_x1 = -1;
    ReleaseDC(v->hwnd, dc);
}

void gemu_video_win32_present_argb(GemuVideoWin32 *v, const uint32_t *pixels, int w, int h) {
    gemu_video_win32_take_argb(v, pixels, w, h);
    gemu_video_win32_draw(v);
}

/* ── Window ──────────────────────────────────────────────────────────────── */

static LRESULT CALLBACK video_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
    }
    GemuVideoWin32 *v = (GemuVideoWin32 *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!v) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_ERASEBKGND:
        return 1;                    /* paint() covers everything */
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint(v, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_QUERYNEWPALETTE:             /* Win32s: our colours back when we're active */
    case WM_PALETTECHANGED:              /* or another program's palette took them */
        if (!v->hpal || (msg == WM_PALETTECHANGED && (HWND)wp == hwnd)) break;
        {
            HDC dc = GetDC(hwnd);
            SelectPalette(dc, v->hpal, FALSE);
            UINT changed = RealizePalette(dc);
            ReleaseDC(hwnd, dc);
            if (changed || msg == WM_PALETTECHANGED) InvalidateRect(hwnd, NULL, FALSE);
            if (msg == WM_QUERYNEWPALETTE) return changed != 0;
        }
        return 0;
    }
    LRESULT result = 0;
    if (v->on_message && v->on_message(v->ud, hwnd, msg, wp, lp, &result))
        return result;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool register_class(HINSTANCE inst) {
    static bool done;
    if (done) return true;
    WNDCLASSEXW wc = {
        .cbSize        = sizeof(wc),
        .style         = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc   = video_wndproc,
        .hInstance     = inst,
        .hIcon         = LoadIconW(inst, MAKEINTRESOURCEW(1)),   /* packaging/windows/gemu.rc */
        .hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
        .lpszClassName = VIDEO_CLASS,
    };
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    done = RegisterClassExW(&wc) != 0;
    return done;
}

/* Size the window so its client area is cw x ch.  AdjustWindowRect counts a
 * one-line menu bar; one that wraps takes more, so measure and make up the
 * difference. */
static void set_client_size(GemuVideoWin32 *v, int cw, int ch) {
    v->want_w = cw;
    v->want_h = ch;
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRect(&r, (DWORD)GetWindowLongW(v->hwnd, GWL_STYLE), GetMenu(v->hwnd) != NULL);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    SetWindowPos(v->hwnd, NULL, 0, 0, ww, wh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT c;
    GetClientRect(v->hwnd, &c);
    if (c.right != cw || c.bottom != ch)
        SetWindowPos(v->hwnd, NULL, 0, 0, ww + cw - c.right, wh + ch - c.bottom,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static int shown_height(const GemuVideoWin32 *v, int w) {
    if (v->aspect_w > 0 && v->aspect_h > 0) return w * v->aspect_h / v->aspect_w;
    return v->width > 0 ? w * v->height / v->width : w;
}

GemuVideoWin32 *gemu_video_win32_create(const GemuVideoWin32Spec *spec) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!register_class(inst)) {
        fprintf(stderr, "gemu: RegisterClassEx failed (%lu)\n", GetLastError());
        return NULL;
    }
    GemuVideoWin32 *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->pend_x1 = -1;
    v->w32s = gemu_win_32s();
    v->width = spec->width;
    v->height = spec->height;
    v->aspect_w = spec->aspect_w;
    v->aspect_h = spec->aspect_h;
    v->on_message = spec->on_message;
    v->ud = spec->ud;
    int cw = spec->window_width  ? spec->window_width  : spec->width;
    int ch = spec->window_height ? spec->window_height : shown_height(v, cw);

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRect(&r, style, FALSE);
    wchar_t title[256];
    gemu_win32_utf16(spec->title ? spec->title : "GEMU", title, 256);
    v->hwnd = CreateWindowExW(0, VIDEO_CLASS, title, style, CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, inst, v);
    if (!v->hwnd) {
        fprintf(stderr, "gemu: CreateWindowEx failed (%lu)\n", GetLastError());
        free(v);
        return NULL;
    }
    v->want_w = cw;
    v->want_h = ch;
    if (!spec->hidden) {
        ShowWindow(v->hwnd, SW_SHOWNORMAL);
        UpdateWindow(v->hwnd);
        SetForegroundWindow(v->hwnd);
    }
    return v;
}

void gemu_video_win32_destroy(GemuVideoWin32 *v) {
    if (!v) return;
    if (v->hwnd) {
        SetWindowLongPtrW(v->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(v->hwnd);
    }
    free(v->fb);
    free(v->ifb);
    free(v->src32);
    free(v->scaled);
    free(v->xmap);
    free(v->row);
    free(v->src8);
    free(v->q8);
    if (v->hpal) DeleteObject(v->hpal);
    free(v);
}

#define MAX_DIALOGS 8
static HWND dialogs[MAX_DIALOGS];

void gemu_win32_dialog_add(HWND hwnd) {
    for (int i = 0; i < MAX_DIALOGS; i++)
        if (!dialogs[i]) { dialogs[i] = hwnd; return; }
}

void gemu_win32_dialog_remove(HWND hwnd) {
    for (int i = 0; i < MAX_DIALOGS; i++)
        if (dialogs[i] == hwnd) dialogs[i] = NULL;
}

/* Esc is the window's Cancel (IDCANCEL) from any of its controls; the
 * rest is IsDialogMessage's. */
static bool dialog_message(MSG *msg) {
    if (!msg->hwnd) return false;
    HWND root = GetAncestor(msg->hwnd, GA_ROOT);
    for (int i = 0; i < MAX_DIALOGS; i++)
        if (dialogs[i] && dialogs[i] == root) {
            if (msg->message == WM_KEYDOWN && msg->wParam == VK_ESCAPE) {
                SendMessageW(root, WM_COMMAND, IDCANCEL, 0);
                return true;
            }
            return IsDialogMessageW(root, msg) != 0;
        }
    return false;
}

void gemu_video_win32_poll(void) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (dialog_message(&msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

HWND gemu_video_win32_window(const GemuVideoWin32 *v) { return v ? v->hwnd : NULL; }
int  gemu_video_win32_width(const GemuVideoWin32 *v)  { return v->width; }
int  gemu_video_win32_height(const GemuVideoWin32 *v) { return v->height; }

void gemu_video_win32_set_title(GemuVideoWin32 *v, const char *title) {
    wchar_t w[256];
    gemu_win32_utf16(title ? title : "GEMU", w, 256);
    SetWindowTextW(v->hwnd, w);
}

void gemu_video_win32_menu_changed(GemuVideoWin32 *v) {
    set_client_size(v, v->want_w, v->want_h);
}

int gemu_video_win32_get_scale(const GemuVideoWin32 *v) {
    RECT c;
    GetClientRect(v->hwnd, &c);
    if (v->width <= 0) return 0;
    return c.right % v->width == 0 ? c.right / v->width : 0;
}

void gemu_video_win32_set_scale(GemuVideoWin32 *v, int scale) {
    if (scale < 1) return;
    int w = v->width * scale;
    set_client_size(v, w, shown_height(v, w));
}

void gemu_video_win32_set_geometry(GemuVideoWin32 *v, int w, int h, int aspect_w, int aspect_h) {
    v->width = w;
    v->height = h;
    v->aspect_w = aspect_w;
    v->aspect_h = aspect_h;
    v->sc_valid = false;
    InvalidateRect(v->hwnd, NULL, FALSE);
}
