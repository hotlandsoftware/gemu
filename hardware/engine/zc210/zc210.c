/*
 * Zelda Classic 2.10: the screens of a quest, drawn as the game draws them
 * (maps.cpp, tiles.cpp and pal.cpp in reference/zc210-libretro), and the
 * game's frames (zelda.cpp's game_loop, and the loops that run frames of
 * their own: scrolling, stepping through a door).  See zc210.h.
 *
 * The picture is 8-bit, as ZC's: 16 csets of 16 colours.  Tiles are
 * 16x16 4-bit pictures; a combo is a tile with a flip, and a cset from
 * the screen (or, per quarter, an offset from it).  A screen is 16x11
 * combos, with up to six layers from other maps' screens over it.
 *
 * All the game's state is in G (zc210_int.h), so that it can be saved;
 * what's worked out from it (the palette, the translucency table) is
 * worked out again after loading.
 */
#include "zc210_int.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

ZcQuest *Q;
static ZcGame game_store;
ZcGame *zc_g = &game_store;
static int dmap_count;

static uint8_t framebuf_store[ZC210_W * ZC210_H];
uint8_t *framebuf = framebuf_store;
ZcBmp fb_bmp = { framebuf_store, ZC210_W, 0, 0, ZC210_W, ZC210_H };

/* ZC's scrollbuf: the screen's combos are drawn here, then copied to the
 * picture; when scrolling, the two screens side by side */
#define SB_W 512
#define SB_H 352
static uint8_t scrollbuf_store[SB_W * SB_H];
static uint8_t *scrollbuf = scrollbuf_store;
ZcBmp sb_bmp = { scrollbuf_store, SB_W, 0, 0, SB_W, SB_H };

/* Translucency, [under][over] for G.trans_pal: a few tables kept by palette
 * (netplay switches between copies every frame, each with its own) */
#define TRANS_CACHE 8
static struct {
    uint8_t pal[256][3];
    uint8_t t[256][256];
    unsigned used;
    bool ok;
} trans_cache[TRANS_CACHE];
static unsigned trans_tick;
static uint8_t (*trans)[256] = trans_cache[0].t;
static bool trans_ok;
static void make_trans(void);

void zc_select(ZcGame *g, uint8_t *fb, uint8_t *sb)
{
    if (!g) {                   /* the player's own */
        g = &game_store;
        fb = framebuf_store;
        sb = scrollbuf_store;
    }
    if (g != zc_g)
        trans_ok = false;       /* (its palette's own) */
    zc_g = g;
    msg_bmp.p = g->msgbuf;
    prices_bmp.p = g->pricesbuf;
    framebuf = fb_bmp.p = fb;
    scrollbuf = sb_bmp.p = sb;
}

/* ── Buttons ─────────────────────────────────────────────────────────────── */

bool rbtn(uint32_t b)
{
    if (!(G.buttons & b)) {
        G.seen &= ~b;
    } else if (!(G.seen & b)) {
        G.seen |= b;
        return true;
    }
    return false;
}

void eat_buttons(void)
{
    rbtn(ZC210_A); rbtn(ZC210_B); rbtn(ZC210_START); rbtn(ZC210_SELECT);
    rbtn(ZC210_L); rbtn(ZC210_R); rbtn(ZC210_MAP);
}

/* ── Combo animation (tiles.cpp) ──────────────────────────────────────────
 * An animated combo (frames > 1) steps its tile on every speed+1 frames
 * through frames tiles; base tile is the quest's.  anim_slot is the
 * combo's place among the animated ones - for a combo that isn't, the
 * next one's, whose clock it then shares (as ZC's table has it).
 */
static uint16_t anim_slot[ZC_MAXCOMBOS];
static uint16_t anim_combo[ZC_MAXCOMBOS + 1];
static int anim_count;

static void setup_animations(void)
{
    anim_count = 0;
    memset(anim_combo, 0, sizeof anim_combo);
    for (int c = 0; c < ZC_MAXCOMBOS; c++) {
        anim_slot[c] = (uint16_t)anim_count;
        if (Q->combos[c].frames > 1)
            anim_combo[anim_count++] = (uint16_t)c;
    }
}

void reset_animations(void)
{
    for (int c = 0; c < ZC_MAXCOMBOS; c++)
        G.combo_tile[c] = Q->combos[c].tile;
    memset(G.anim_clock, 0, sizeof G.anim_clock);
}

static bool anim_at_end(int c)
{
    const ZcCombo *cb = &Q->combos[c];
    return G.combo_tile[c] - cb->frames >= cb->tile - 1;
}

/* At the end of its animation a combo with a next combo becomes that one
 * (update_combo_cycling; on the screen only: ZC means its layers too but
 * the loop never runs) */
static void cycle_combos(void)
{
    for (int i = 0; i < 176; i++) {
        int c = G.tmpscr0.data[i] < ZC_MAXCOMBOS ? G.tmpscr0.data[i] : 0;
        const ZcCombo *cb = &Q->combos[c];
        if (G.anim_clock[anim_slot[c]] >= cb->speed && anim_at_end(c) && cb->nextcombo != 0) {
            G.tmpscr0.data[i] = cb->nextcombo;
            G.tmpscr0.cset[i] = cb->nextcset;
        }
    }
}

void animate_combos(void)
{
    cycle_combos();
    for (int x = 0; x < anim_count; x++) {
        int c = anim_combo[x];
        if (G.anim_clock[x] >= Q->combos[c].speed) {
            if (anim_at_end(c))
                G.combo_tile[c] = Q->combos[c].tile;
            else
                G.combo_tile[c]++;
            G.anim_clock[x] = 0;
        } else {
            G.anim_clock[x]++;
        }
    }
}

/* ── Drawing tiles (tiles.cpp) ─────────────────────────────────────────── */

static int tile_pixel(int tile, int x, int y)
{
    if (tile < 0 || tile >= Q->tile_count)
        return 0;
    uint8_t b = Q->tiles[(size_t)tile * ZC_TILE_BYTES + y * 8 + (x >> 1)];
    return x & 1 ? b >> 4 : b & 15;
}

static inline void plot(const ZcBmp *b, int x, int y, int p, int cset, int mode)
{
    if (x < b->cx0 || y < b->cy0 || x >= b->cx1 || y >= b->cy1)
        return;
    uint8_t *d = &b->p[y * b->stride + x];
    if (mode == PUT)
        *d = (uint8_t)(p + cset);
    else if (p)
        *d = mode == OVER ? (uint8_t)(p + cset) : trans[*d][p + cset];
}

void rectfill(const ZcBmp *b, int x0, int y0, int x1, int y1, int c)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            plot(b, x, y, c, 0, PUT);
}

/* A 16x16 tile: flip 1 mirrors, 2 flips, 4 turns it (the translucent
 * drawing doesn't turn) */
void draw_tile16(const ZcBmp *b, int tile, int x, int y, int cset, int flip, int mode)
{
    if (tile < 0 || tile >= ZC_MAXTILES) {
        rectfill(b, x, y, x + 15, y + 15, 0);
        return;
    }
    cset = (cset & 15) << 4;
    if (mode == TRANS) {
        flip &= 3;
        if (!trans_ok)
            make_trans();
    }
    for (int dy = 0; dy < 16; dy++) {
        int r = flip & 2 ? 15 - dy : dy;
        for (int dx = 0; dx < 16; dx++) {
            int sx, sy;
            switch (flip & 5) {
            case 1:  sx = 15 - dx; sy = r; break;
            case 4:  sx = r; sy = 15 - dx; break;
            case 5:  sx = r; sy = dx; break;
            default: sx = dx; sy = r; break;
            }
            plot(b, x + dx, y + dy, tile_pixel(tile, sx, sy), cset, mode);
        }
    }
}

void draw_tile16_data(const ZcBmp *b, const uint8_t *data, int x, int y, int cset, int mode)
{
    cset = (cset & 15) << 4;
    for (int dy = 0; dy < 16; dy++)
        for (int dx = 0; dx < 16; dx++) {
            uint8_t v = data[dy * 8 + (dx >> 1)];
            plot(b, x + dx, y + dy, dx & 1 ? v >> 4 : v & 15, cset, mode);
        }
}

/* An 8x8 quarter (tile * 4 + 0-3: top left, top right, bottom left, right) */
void draw_tile8(const ZcBmp *b, int qtile, int x, int y, int cset, int flip, int mode)
{
    int tile = qtile >> 2, ox = (qtile & 1) * 8, oy = (qtile & 2) * 4;
    cset = (cset & 15) << 4;
    if (mode == TRANS && !trans_ok)
        make_trans();
    for (int dy = 0; dy < 8; dy++)
        for (int dx = 0; dx < 8; dx++)
            plot(b, x + dx, y + dy,
                 tile_pixel(tile, ox + (flip & 1 ? 7 - dx : dx), oy + (flip & 2 ? 7 - dy : dy)),
                 cset, mode);
}

#define ZC_PI 3.14159265358979323846

/* x, y: where on the bitmap it's drawn - which is also where the eyeballs
 * look from, whatever the bitmap (as ZC has it) */
static void draw_combo(const ZcBmp *b, int x, int y, int cmb, int cset, int mode)
{
    if (cmb >= ZC_MAXCOMBOS)
        cmb = 0;
    const ZcCombo *c = &Q->combos[cmb];
    int tile = G.combo_tile[cmb];
    int frames = c->frames > 1 ? c->frames : 1;
    if (c->type == ZC_C_EYEBALL_A || c->type == ZC_C_EYEBALL_B) {
        /* the tile for the direction to Link: in eighths of a turn from
         * down-left round to up-left (A's start a sixteenth off the axes),
         * anything else left.  (The viewer has no Link: the middle.) */
        static const int dir_tile[7] = { 5, 4, 3, 2, 1, 0, 7 };    /* dl d dr r ur u ul */
        int lx = G.viewer ? 120 : link_modified_x();
        int ly = G.viewer ? 80 : link_modified_y();
        double a = zc_atan2((double)(y - ly), (double)(lx - x));
        int start = c->type == ZC_C_EYEBALL_A ? -7 : -8, d = 6;     /* l */
        for (int k = 0; k < 7; k++)
            if (a <= ((start + 2 * k + 2) * ZC_PI) / 8 && a > ((start + 2 * k) * ZC_PI) / 8) {
                d = dir_tile[k];
                break;
            }
        tile += frames * d;
    }
    if (!(c->csets & 0xF0) || !(c->csets & 0x0F)) {
        draw_tile16(b, tile, x, y, cset, c->flip, mode);
        return;
    }
    int cofs = c->csets & 15;
    if (cofs & 8)
        cofs -= 16;
    int t[4], cs[4];
    for (int i = 0; i < 4; i++) {
        t[i] = (tile << 2) + i;
        cs[i] = c->csets & (16 << i) ? cset + cofs : cset;
    }
    if (c->flip & 1) {
        int s = t[0]; t[0] = t[1]; t[1] = s;
        s = t[2]; t[2] = t[3]; t[3] = s;
    }
    if (c->flip & 2) {
        int s = t[0]; t[0] = t[2]; t[2] = s;
        s = t[1]; t[1] = t[3]; t[3] = s;
    }
    for (int i = 0; i < 4; i++)
        draw_tile8(b, t[i], x + (i & 1) * 8, y + (i >> 1) * 8, cs[i], c->flip, mode);
}

/* ── Text (Allegro's textout with ZC's font) ─────────────────────────────── */

int text_length(const char *s)
{
    int w = 0;
    for (; *s; s++)
        w += zc_sys.font[(uint8_t)*s].w;
    return w;
}

/* fg the ink; bg the rest of each character's box, or < 0 for none */
void textout(const ZcBmp *b, const char *s, int x, int y, int fg, int bg)
{
    for (; *s; s++) {
        const ZcGlyph *g = &zc_sys.font[(uint8_t)*s];
        for (int gy = 0; gy < g->h; gy++)
            for (int gx = 0; gx < g->w; gx++) {
                if (g->px[gy * 16 + gx])
                    plot(b, x + gx, y + gy, fg, 0, PUT);
                else if (bg >= 0)
                    plot(b, x + gx, y + gy, bg, 0, PUT);
            }
        x += g->w;
    }
}

/* ── The palette (pal.cpp) ─────────────────────────────────────────────── */

/* The NES's colours, 6-bit (pal.cpp's nes_pal) */
const uint8_t nes_pal[64 * 3] = {
    31, 31, 31, 0, 0, 63, 0, 0, 47, 17, 10, 47,
    37, 0, 33, 42, 0, 8, 42, 4, 0, 34, 5, 0,
    20, 12, 0, 0, 30, 0, 0, 26, 0, 0, 22, 0,
    0, 16, 22, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    47, 47, 47, 0, 30, 62, 0, 22, 62, 26, 17, 63,
    54, 0, 51, 57, 0, 22, 62, 14, 0, 57, 23, 4,
    43, 31, 0, 0, 46, 0, 0, 42, 0, 0, 42, 17,
    0, 34, 34, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    62, 62, 62, 15, 47, 63, 26, 34, 63, 38, 30, 62,
    62, 30, 62, 62, 22, 38, 62, 30, 22, 63, 40, 17,
    62, 46, 0, 46, 62, 6, 22, 54, 21, 22, 62, 38,
    0, 58, 54, 30, 30, 30, 0, 0, 0, 0, 0, 0,
    63, 63, 63, 41, 57, 63, 52, 52, 62, 54, 46, 62,
    62, 46, 62, 62, 41, 48, 60, 52, 44, 63, 56, 42,
    62, 54, 30, 54, 62, 30, 46, 62, 46, 46, 62, 54,
    0, 63, 63, 62, 54, 62, 0, 54, 50, 31, 63, 63
};

/* The NES colour nearest c (reverse_NESpal) */
int reverse_NESpal(const uint8_t c[3])
{
    int dist = 12000, index = 0;
    for (int i = 0; i < 64 && dist != 0; i++) {
        int r = c[0] - nes_pal[i * 3], g = c[1] - nes_pal[i * 3 + 1], b = c[2] - nes_pal[i * 3 + 2];
        int d = r * r + g * g + b * b;
        if (d < dist) {
            dist = d;
            index = i;
        }
    }
    return index;
}


/* The colour data's first 240 colours; then ZC's GUI colours (loadfullpal;
 * the viewer: black, and white at 254) */
void loadfullpal(void)
{
    for (int i = 0; i < 240; i++)
        memcpy(G.pal[i], Q->colordata + i * 3, 3);
    for (int i = 240; i < 256; i++) {
        if (zc_sys.have_gui_pal && !G.viewer)
            memcpy(G.pal[i], zc_sys.gui_pal[i - 240], 3);
        else
            G.pal[i][0] = G.pal[i][1] = G.pal[i][2] = i == 254 ? 63 : 0;
    }
}

/* The level's own csets: 2-4, then 9 (loadlvlpal); translucency goes by
 * the palette as it is now */
void loadlvlpal(int color)
{
    const uint8_t *cd = Q->colordata;
    const uint8_t *si = cd + (size_t)(color * ZC_PAL_LEVEL_SETS + ZC_PAL_LEVEL) * 16 * 3;
    if (si + 64 * 3 > cd + sizeof Q->colordata)
        si = cd;
    memcpy(G.pal[2 * 16], si, 48 * 3);
    memcpy(G.pal[9 * 16], si + 48 * 3, 16 * 3);
    if (!zc_rule(Q, ZC_QR_NOLEVEL3FIX) && color == 3)
        memcpy(G.pal[6 * 16 + 2], (nes_pal + 0x37 * 3), 3);
    memcpy(G.trans_pal, G.pal, sizeof G.pal);
    trans_ok = false;
}

/* A fade's csets 2-4 (loadfadepal) */
void loadfadepal(int dataset)
{
    if (dataset >= 0 && dataset + 3 <= ZC_PAL_SETS)
        memcpy(G.pal[2 * 16], Q->colordata + (size_t)dataset * 16 * 3, 3 * 16 * 3);
}

/* A cset from the colour data (loadpalset) */
void loadpalset(int cset, int dataset)
{
    if (dataset >= 0 && dataset < ZC_PAL_SETS)
        memcpy(G.pal[cset * 16], Q->colordata + (size_t)dataset * 16 * 3, 16 * 3);
}

/* Colour distances, weighing green most (Allegro's col_diff): green, red,
 * blue, by the difference of 6-bit components (mod 128) */
static int col_diff[3 * 128];

static void init_col_diff(void)
{
    for (int i = 1; i < 64; i++) {
        int k = i * i;
        col_diff[i] = col_diff[128 - i] = k * (59 * 59);
        col_diff[128 + i] = col_diff[256 - i] = k * (30 * 30);
        col_diff[256 + i] = col_diff[384 - i] = k * (11 * 11);
    }
}

#define CD_G(d) col_diff[(d) & 0x7F]
#define CD_R(d) col_diff[128 + ((d) & 0x7F)]
#define CD_B(d) col_diff[256 + ((d) & 0x7F)]

/* The 5-bit RGB cube's nearest palette colours, as Allegro's
 * create_rgb_table finds them: seeded with the palette, grown out from
 * there a cell at a time (so not always the very nearest - but ZC's) */
static uint8_t rgb_map[32 * 32 * 32];

typedef struct {
    uint16_t next[32 * 32 * 32];
    int first, last;
    int r, g, b, val;
    int r2, g2, b2;
} RgbFill;

enum { RF_UNUSED = 65535, RF_LAST = 65532 };

static void rf_add(RgbFill *f, int i)
{
    if (f->next[i] != RF_UNUSED)
        return;
    f->next[i] = RF_LAST;
    if (f->first != RF_LAST)
        f->next[f->last] = (uint16_t)i;
    else
        f->first = i;
    f->last = i;
}

/* Grow to the cell (rp, gp, bp) away; ts: take it from another colour if
 * this one is nearer */
static void rf_try(RgbFill *f, int rp, int gp, int bp, bool ts)
{
    int r = f->r, g = f->g, b = f->b;
    if (!((rp > -1 || r > 0) && (rp < 1 || r < 61) && (gp > -1 || g > 0) &&
          (gp < 1 || g < 61) && (bp > -1 || b > 0) && (bp < 1 || b < 61)))
        return;
    int i = f->first + rp * 32 * 32 + gp * 32 + bp;
    const uint8_t *pv = G.trans_pal[f->val];
    if (!rgb_map[i]) {
        rgb_map[i] = (uint8_t)f->val;
        rf_add(f, i);
    } else if (ts && rgb_map[i] != f->val) {
        int dist2 = (rp ? CD_R(r + 2 * rp - pv[0]) : f->r2) +
                    (gp ? CD_G(g + 2 * gp - pv[1]) : f->g2) +
                    (bp ? CD_B(b + 2 * bp - pv[2]) : f->b2);
        const uint8_t *po = G.trans_pal[rgb_map[i]];
        int d = CD_G(g + 2 * gp - po[1]) + CD_R(r + 2 * rp - po[0]) + CD_B(b + 2 * bp - po[2]);
        if (d > dist2) {
            rgb_map[i] = (uint8_t)f->val;
            rf_add(f, i);
        }
    }
}

static void make_rgb_map(void)
{
    static RgbFill f;
    if (!col_diff[1])
        init_col_diff();
    memset(f.next, 0xFF, sizeof f.next);
    memset(rgb_map, 0, sizeof rgb_map);
    f.first = f.last = RF_LAST;
    for (int i = 1; i < 256; i++) {
        int c = (G.trans_pal[i][0] / 2) * 32 * 32 + (G.trans_pal[i][1] / 2) * 32 + G.trans_pal[i][2] / 2;
        if (f.next[c] == RF_UNUSED) {
            rgb_map[c] = (uint8_t)i;
            rf_add(&f, c);
        }
    }
    /* two passes in turn, the first also growing down in blue, the
     * second up */
    for (int pass = 0; f.first != RF_LAST; pass ^= 1) {
        f.b = (f.first & 31) * 2;
        f.g = ((f.first >> 5) & 31) * 2;
        f.r = ((f.first >> 10) & 31) * 2;
        f.val = rgb_map[f.first];
        const uint8_t *pv = G.trans_pal[f.val];
        f.r2 = CD_R(pv[0] - f.r);
        f.g2 = CD_G(pv[1] - f.g);
        f.b2 = CD_B(pv[2] - f.b);
        rf_try(&f, 0, 0, 1, true);
        rf_try(&f, 0, 0, -1, true);
        rf_try(&f, 1, 0, 0, true);
        rf_try(&f, -1, 0, 0, true);
        rf_try(&f, 0, 1, 0, true);
        rf_try(&f, 0, -1, 0, true);
        int step = pass ? 1 : -1;
        if ((pass ? f.b < 61 : f.b > 0) && rgb_map[f.first + step] == f.val) {
            f.b += 2 * step;
            f.first += step;
            f.b2 = CD_B(pv[2] - f.b);
            rf_try(&f, -1, 0, 0, false);
            rf_try(&f, 1, 0, 0, false);
            rf_try(&f, 0, -1, 0, false);
            rf_try(&f, 0, 1, 0, false);
            f.first -= step;
        }
        int i = f.first;
        f.first = f.next[i];
        f.next[i] = RF_UNUSED;
    }
    if (G.trans_pal[0][0] == 63 && G.trans_pal[0][1] == 0 && G.trans_pal[0][2] == 63)
        rgb_map[31 * 32 * 32 + 31] = 0;
}

/* Half and half, through the RGB map (create_zc_trans_table with 128) */
static void make_trans(void)
{
    int lru = 0;
    trans_ok = true;
    for (int i = 0; i < TRANS_CACHE; i++) {
        if (trans_cache[i].ok && !memcmp(trans_cache[i].pal, G.trans_pal, sizeof G.trans_pal)) {
            trans_cache[i].used = ++trans_tick;
            trans = trans_cache[i].t;
            return;
        }
        if (trans_cache[lru].ok && (!trans_cache[i].ok || trans_cache[i].used < trans_cache[lru].used))
            lru = i;
    }
    trans_cache[lru].ok = true;
    trans_cache[lru].used = ++trans_tick;
    memcpy(trans_cache[lru].pal, G.trans_pal, sizeof G.trans_pal);
    trans = trans_cache[lru].t;
    make_rgb_map();
    for (int a = 0; a < 256; a++)
        for (int b = 0; b < 256; b++) {
            int c[3];
            for (int k = 0; k < 3; k++)
                c[k] = (G.trans_pal[a][k] * 128 / 255 + G.trans_pal[b][k] * (255 - 128) / 255) >> 1;
            trans[a][b] = rgb_map[c[0] * 32 * 32 + c[1] * 32 + c[2]];
        }
}

/* ── The screen (maps.cpp) ─────────────────────────────────────────────── */

bool is_dungeon(void)
{
    const ZcDMap *d = &Q->dmaps[G.dmap];
    return (d->type & 127) == ZC_DM_DUNGEON && d->level;
}

/* tmpscr[tmp] */
static ZcScreen *tmp_screen(int tmp)
{
    return tmp ? &G.tmpscr1 : &G.tmpscr0;
}

static int combo_at(int x, int y)
{
    int c = (y & 0xF0) + (x >> 4);
    return c < 0 || c > 175 ? -1 : c;
}

int mapdata(int x, int y)
{
    int c = combo_at(x, y);
    if (c < 0)
        return 0;
    return G.tmpscr0.data[c] < ZC_MAXCOMBOS ? G.tmpscr0.data[c] : 0;
}

int MAPCSET(int x, int y)
{
    int c = combo_at(x, y);
    return c < 0 ? 0 : G.tmpscr0.cset[c];
}

int MAPFLAG(int x, int y)
{
    int c = combo_at(x, y);
    return c < 0 ? 0 : G.tmpscr0.sflag[c];
}

int COMBOTYPE(int x, int y)
{
    return Q->combos[mapdata(x, y)].type;
}

static int MAPFLAG2(int layer, int x, int y)
{
    int c = combo_at(x, y);
    if (c < 0 || !G.layer[layer].valid)
        return 0;
    return G.layer[layer].sflag[c];
}

bool iswater_type(int type)
{
    return type == cWATER || type == cSWIMWARP || type == cDIVEWARP;
}

bool iswater(int combo)
{
    return iswater_type(Q->combos[combo].type);
}

bool isstepable(int combo)
{
    int type = Q->combos[combo].type;
    return type == cWATER || type == cSWIMWARP || type == cDIVEWARP || type == cLADDERONLY ||
           type == cPIT || type == cLADDERHOOKSHOT;
}

static const ZcCombo *combo_of(const ZcScreen *s, int i)
{
    return &Q->combos[s->data[i] < ZC_MAXCOMBOS ? s->data[i] : 0];
}

/* Whether a pixel of the screen (and, cnt 2, the one 8 to its right) can't
 * be walked on: the screen's combos' and layers 1 and 2's; not water the
 * whistle has dried up (_walkflag) */
bool walkflag_at(int x, int y, int cnt)
{
    if (x < 0 || y < 0 || x > 248 || (x > 240 && cnt == 2) || y > 168)
        return false;
    const ZcScreen *s1 = G.tmpscr0.layermap[0] > 0 ? &G.layer[0] : &G.tmpscr0;
    const ZcScreen *s2 = G.tmpscr0.layermap[1] > 0 ? &G.layer[1] : &G.tmpscr0;
    int bx = (x >> 4) + (y & 0xF0);
    const ZcCombo *c = combo_of(&G.tmpscr0, bx), *c1 = combo_of(s1, bx), *c2 = combo_of(s2, bx);
    bool dried = iswater_type(c->type) && iswater_type(c1->type) && iswater_type(c2->type) &&
                 G.whistleclk >= 88;
    int b = 1;
    if (x & 8)
        b <<= 2;
    if (y & 8)
        b <<= 1;
    if (((c->walk | c1->walk | c2->walk) & b) && !dried)
        return true;
    if (cnt == 1)
        return false;
    if (!(x & 8)) {
        b <<= 2;                            /* the same combo's right half */
    } else {
        ++bx;                               /* the next combo's left half */
        if (bx > 175)
            return false;
        c = combo_of(&G.tmpscr0, bx);
        c1 = combo_of(s1, bx);
        c2 = combo_of(s2, bx);
        dried = iswater_type(c->type) && iswater_type(c1->type) && iswater_type(c2->type) &&
                G.whistleclk >= 88;
        b = 1;
        if (y & 8)
            b <<= 1;
    }
    return (c->walk | c1->walk | c2->walk) & b ? !dried : false;
}

bool water_walkflag(int x, int y, int cnt)
{
    if (x < 0 || y < 0 || x > 248 || (x > 240 && cnt == 2) || y > 168)
        return false;
    const ZcScreen *s1 = G.tmpscr0.layermap[0] > 0 ? &G.layer[0] : &G.tmpscr0;
    const ZcScreen *s2 = G.tmpscr0.layermap[1] > 0 ? &G.layer[1] : &G.tmpscr0;
    int bx = (x >> 4) + (y & 0xF0);
    const ZcCombo *c = combo_of(&G.tmpscr0, bx), *c1 = combo_of(s1, bx), *c2 = combo_of(s2, bx);
    int b = 1;
    if (x & 8)
        b <<= 2;
    if (y & 8)
        b <<= 1;
    if ((c->walk & b) && !iswater_type(c->type))
        return true;
    if ((c1->walk & b) && !iswater_type(c1->type))
        return true;
    if ((c2->walk & b) && !iswater_type(c2->type))
        return true;
    if (cnt == 1)
        return false;
    if (x & 8) {
        b <<= 2;
    } else {
        if (++bx > 175)
            return false;
        c = combo_of(&G.tmpscr0, bx);
        c1 = combo_of(s1, bx);
        c2 = combo_of(s2, bx);
        b = 1;
        if (y & 8)
            b <<= 1;
    }
    return c->walk & b ? !iswater_type(c->type) : c1->walk & b ? !iswater_type(c1->type)
         : c2->walk & b ? !iswater_type(c2->type) : false;
}

bool hit_walkflag(int x, int y, int cnt)
{
    if (G.level && (x < 32 || y < 40 || x + (cnt - 1) * 8 >= 224 || y >= 144))
        return true;
    if (G.blockpath && y < 88)
        return true;
    if (x < 16 || y < 16 || x + (cnt - 1) * 8 >= 240 || y >= 160)
        return true;
    if (G.mblock2.clk && sp_hit_rect(&G.mblock2, x, y, cnt * 8, 1))
        return true;
    return _walkflag(x, y, cnt);
}

/* game.maps: what's been done on this screen */
static uint16_t *map_flags(void)
{
    return &G.maps[((G.map << 7) + G.homescr) & 0x7FFF];
}
void setmapflag(int flag)   { *map_flags() |= (uint16_t)flag; }
void unsetmapflag(int flag) { *map_flags() &= (uint16_t)~flag; }
bool getmapflag(int flag)   { return (*map_flags() & flag) != 0; }
void setmapflag0(void)      { setmapflag(G.scr >= 128 ? mBELOW : mITEM); }
void unsetmapflag0(void)    { unsetmapflag(G.scr >= 128 ? mBELOW : mITEM); }
bool getmapflag0(void)      { return getmapflag(G.scr >= 128 ? mBELOW : mITEM); }

/* ── Doors ── */

static const ZcDoorSet *door_set(const ZcScreen *s)
{
    return &Q->doorsets[s->door_combo_set < ZC_MAXDOORSETS ? s->door_combo_set : 0];
}

static void set_combo(ZcScreen *s, int pos, uint16_t combo, uint8_t cset)
{
    s->data[pos] = combo;
    s->cset[pos] = cset;
    s->sflag[pos] = 0;
}

/* A door's combos into the screen (put_door): 2x2 for up and down, 2x3
 * for left and right */
static void put_door(ZcScreen *s, int pos, int side, int type)
{
    const ZcDoorSet *d = door_set(s);
    static const int ofs[6] = { 0, 1, 16, 17, 32, 33 };
    for (int k = 0; k < (side < LEFT ? 4 : 6); k++) {
        const uint16_t *c = side == UP ? d->combo_u[type] : side == DOWN ? d->combo_d[type]
                          : side == LEFT ? d->combo_l[type] : d->combo_r[type];
        const uint8_t *cs = side == UP ? d->cset_u[type] : side == DOWN ? d->cset_d[type]
                          : side == LEFT ? d->cset_l[type] : d->cset_r[type];
        set_combo(s, pos + ofs[k], c[k], cs[k]);
    }
}

/* putdoor (the bombed rubble, redraw's over_door, is drawn by put_screen) */
void putdoor(int tmp, int side, int door)
{
    int type;
    switch (door) {
    case ZC_D_OPEN:        type = ZC_DT_PASS; break;
    case ZC_D_LOCKED:      type = ZC_DT_LOCK; break;
    case ZC_D_UNLOCKED:    type = ZC_DT_OLCK; break;
    case ZC_D_1WAYSHUTTER:
    case ZC_D_SHUTTER:     type = ZC_DT_SHUT; break;
    case ZC_D_OPENSHUTTER: type = ZC_DT_OSHT; break;
    case ZC_D_BOSS:        type = ZC_DT_BOSS; break;
    case ZC_D_OPENBOSS:    type = ZC_DT_OBOS; break;
    case ZC_D_BOMBED:      type = ZC_DT_BOMB; break;
    default:               return;
    }
    static const int pos[4] = { 7, 151, 64, 78 };
    put_door(tmp_screen(tmp), pos[side], side, type);
}

/* A bombed door's rubble, over the scroll buffer (over_door: where the
 * current screen is, whichever screen it's for; the left and right ones
 * draw their third combo where the second was) */
static void over_door(int pos, int side)
{
    const ZcDoorSet *d = door_set(&G.tmpscr0);
    int x = (pos & 15) << 4, y = pos & 0xF0;
    const uint16_t *c;
    const uint8_t *s;
    int n;
    switch (side) {
    case UP:    c = d->bomb_u; s = d->bombcset_u; n = 2; break;
    case DOWN:  c = d->bomb_d; s = d->bombcset_d; n = 2; break;
    case LEFT:  c = d->bomb_l; s = d->bombcset_l; n = 3; break;
    default:    c = d->bomb_r; s = d->bombcset_r; n = 3; break;
    }
    for (int k = 0; k < n; k++) {
        int dx = side < LEFT ? k * 16 : 0, dy = side < LEFT ? 0 : (k ? 16 : 0);
        if (c[k])
            draw_combo(&sb_bmp, x + dx, y + dy, c[k], s[k], OVER);
    }
}

void openshutters(void)
{
    for (int i = 0; i < 4; i++)
        if (G.tmpscr0.door[i] == ZC_D_SHUTTER) {
            putdoor(0, i, ZC_D_OPENSHUTTER);
            G.tmpscr0.door[i] = ZC_D_OPENSHUTTER;
        }
    sfx(SFX_DOOR, 128);
}

int nextscr(int dir)
{
    int m = G.map, s = G.scr;
    switch (dir) {
    case UP:    s -= 16; break;
    case DOWN:  s += 16; break;
    case LEFT:  s -= 1; break;
    case RIGHT: s += 1; break;
    }
    if (G.tmpscr0.sidewarptype == 3) {           /* a scrolling warp */
        static const uint8_t wf[4] = { wfUP, wfDOWN, wfLEFT, wfRIGHT };
        if (dir >= 0 && dir < 4 && (G.tmpscr0.flags2 & wf[dir])) {
            m = Q->dmaps[G.tmpscr0.sidewarpdmap].map;
            s = G.tmpscr0.sidewarpscr + Q->dmaps[G.tmpscr0.sidewarpdmap].xoff;
        }
    }
    return (m << 7) + s;
}

static bool in_rect(int x, int y, int x0, int y0, int x1, int y1)
{
    return x >= x0 && x <= x1 && y >= y0 && y <= y1;
}

void bombdoor(int x, int y)
{
    static const int rect[4][4] = { { 100, 0, 139, 48 }, { 100, 112, 139, 176 },
                                    { 0, 60, 48, 98 }, { 192, 60, 240, 98 } };
    for (int i = 0; i < 4; i++)
        if (G.tmpscr0.door[i] == ZC_D_BOMB &&
            in_rect(x, y, rect[i][0], rect[i][1], rect[i][2], rect[i][3])) {
            G.tmpscr0.door[i] = ZC_D_BOMBED;
            putdoor(0, i, ZC_D_BOMBED);
            G.maps[((G.map << 7) + G.homescr) & 0x7FFF] |= (uint16_t)(1 << i);
            G.maps[nextscr(i) & 0x7FFF] |= (uint16_t)(1 << (i ^ 1));
            markBmap(-1);
        }
}

/* ── Secrets ── */

bool hiddenstair(int tmp, bool redraw)
{
    (void)redraw;
    ZcScreen *s = tmp_screen(tmp);
    if (s->stairx || s->stairy) {
        int di = (s->stairy & 0xF0) + (s->stairx >> 4);
        s->data[di] = s->secretcombo[sSTAIRS];
        s->cset[di] = s->secretcset[sSTAIRS];
        s->sflag[di] = s->secretflag[sSTAIRS];
        return true;
    }
    return false;
}

static bool remove_blocks(int tmp, int t1, int t2)
{
    ZcScreen *s = tmp_screen(tmp);
    bool didit = false;
    for (int i = 0; i < 176; i++) {
        int t = combo_of(s, i)->type;
        if (t == t1 || t == t2) {
            s->data[i]++;
            didit = true;
        }
    }
    for (int j = 0; j < 6; j++)
        for (int i = 0; i < 176; i++) {
            int t = combo_of(&G.layer[j], i)->type;
            if (t == t1 || t == t2) {
                G.layer[j].data[i]++;
                didit = true;
            }
        }
    return didit;
}

bool remove_lockblocks(int tmp, bool redraw)
{
    (void)redraw;
    return remove_blocks(tmp, cLOCKBLOCK, cLOCKBLOCK2);
}

bool remove_bosslockblocks(int tmp, bool redraw)
{
    (void)redraw;
    return remove_blocks(tmp, cBOSSLOCKBLOCK, cBOSSLOCKBLOCK2);
}

bool overheadcombos(const ZcScreen *s)
{
    for (int i = 0; i < 176; i++)
        if (combo_of(s, i)->type == cOVERHEAD)
            return true;
    return false;
}

/* A statue that shoots fireballs, gone: its shooter too */
static void delete_fireball_shooter(const ZcScreen *s, int i)
{
    int cx = 0, cy = 0;
    int ct = combo_of(s, i)->type;
    switch (ct) {
    case cL_STATUE: cx = ((i & 15) << 4) + 4; cy = (i & 0xF0) + 7; break;
    case cR_STATUE: cx = ((i & 15) << 4) - 8; cy = (i & 0xF0) - 1; break;
    case cC_STATUE: cx = (i & 15) << 4;       cy = i & 0xF0; break;
    default: return;
    }
    for (int j = 0; j < G.guys.count; j++) {
        ZcSprite *g = list_spr(&G.guys, j);
        if (fx_toi(g->x) == cx && fx_toi(g->y) == cy)
            list_del(&G.guys, j);
    }
}

/* Which secret combo a flag becomes, or -1 */
static int secret_for(int flag)
{
    switch (flag) {
    case mfBCANDLE:     return sBCANDLE;
    case mfRCANDLE:     return sRCANDLE;
    case mfWANDFIRE:    return sWANDFIRE;
    case mfDINSFIRE:    return sDINSFIRE;
    case mfARROW:       return sARROW;
    case mfSARROW:      return sSARROW;
    case mfGARROW:      return sGARROW;
    case mfSBOMB:       return sSBOMB;
    case mfBOMB:        return sBOMB;
    case mfBRANG:       return sBRANG;
    case mfMBRANG:      return sMBRANG;
    case mfFBRANG:      return sFBRANG;
    case mfWANDMAGIC:   return sWANDMAGIC;
    case mfREFMAGIC:    return sREFMAGIC;
    case mfREFFIREBALL: return sREFFIREBALL;
    case mfSWORD:       return sSWORD;
    case mfWSWORD:      return sWSWORD;
    case mfMSWORD:      return sMSWORD;
    case mfXSWORD:      return sXSWORD;
    case mfSWORDBEAM:   return sSWORDBEAM;
    case mfWSWORDBEAM:  return sWSWORDBEAM;
    case mfMSWORDBEAM:  return sMSWORDBEAM;
    case mfXSWORDBEAM:  return sXSWORDBEAM;
    case mfHOOKSHOT:    return sHOOKSHOT;
    case mfWAND:        return sWAND;
    case mfHAMMER:      return sHAMMER;
    case mfSTRIKE:      return sSTRIKE;
    default:            return -1;
    }
}

static void put_secret(ZcScreen *s, int i, int ft)
{
    s->data[i] = s->secretcombo[ft];
    s->cset[i] = s->secretcset[ft];
    s->sflag[i] = s->secretflag[ft];
}

/* The screen's secrets, found (hidden_entrance): high16only, only those
 * of the 16 secret flags */
void hidden_entrance(int tmp, bool refresh, bool high16only)
{
    (void)refresh;
    ZcScreen *s = tmp_screen(tmp);
    for (int i = 0; i < 176; i++) {
        if (!high16only) {
            int ft = secret_for(s->sflag[i]);
            if (ft >= 0) {
                delete_fireball_shooter(s, i);
                put_secret(s, i, ft);
            }
            for (int j = 0; j < 6; j++)
                if ((ft = secret_for(G.layer[j].sflag[i])) >= 0)
                    put_secret(&G.layer[j], i, ft);
        }
        /* an enemies -> secret screen: the 16 only if told to */
        if (!(s->flags2 & fCLEARSECRET) || high16only) {
            if (s->sflag[i] > 15 && s->sflag[i] < 32) {
                delete_fireball_shooter(s, i);
                put_secret(s, i, s->sflag[i] - 16 + 4);
            }
            for (int j = 0; j < 6; j++)
                if (G.layer[j].sflag[i] > 15 && G.layer[j].sflag[i] < 32)
                    put_secret(&G.layer[j], i, G.layer[j].sflag[i] - 16 + 4);
        }
    }
}

bool findentrance(int x, int y, int flag, bool setflag)
{
    bool found = MAPFLAG(x, y) == flag || MAPFLAG(x + 15, y) == flag ||
                 MAPFLAG(x, y + 15) == flag || MAPFLAG(x + 15, y + 15) == flag;
    for (int i = 0; i < 6; i++)
        if (MAPFLAG2(i, x, y) == flag || MAPFLAG2(i, x + 15, y) == flag ||
            MAPFLAG2(i, x, y + 15) == flag || MAPFLAG2(i, x + 15, y + 15) == flag)
            found = true;
    if (!found)
        return false;
    if (setflag && !isdungeon())
        setmapflag(mSECRET);
    hidden_entrance(0, true, false);
    if (!G.nosecretsounds)
        sfx1(SFX_SECRET);
    return true;
}

bool hitcombo(int x, int y, int combotype)
{
    return COMBOTYPE(x, y) == combotype;
}

bool hitflag(int x, int y, int flagtype)
{
    return MAPFLAG(x, y) == flagtype;
}

/* A screen as on arriving from ldir: what's been done there before
 * (game.maps) done again; the shutter behind you open (loadscr) */
void loadscr(int tmp, int scr, int ldir)
{
    for (int x = 0; x < anim_count; x++)
        if (Q->combos[anim_combo[x]].nextcombo != 0)
            G.anim_clock[x] = 0;
    ZcScreen *s = tmp_screen(tmp);
    if (G.map < Q->map_count && scr >= 0 && scr < ZC_MAPSCRS)
        *s = Q->screens[G.map * ZC_MAPSCRS + scr];
    else
        memset(s, 0, sizeof *s);
    if (tmp == 0)
        for (int i = 0; i < 6; i++) {
            int m = s->layermap[i];
            if (m > 0 && m <= Q->map_count && s->layerscreen[i] < ZC_MAPSCRS)
                G.layer[i] = Q->screens[(m - 1) * ZC_MAPSCRS + s->layerscreen[i]];
            else
                memset(&G.layer[i], 0, sizeof G.layer[i]);
        }
    uint16_t flags = G.maps[((G.map << 7) + scr) & 0x7FFF];
    if (!isdungeon() && (flags & mSECRET)) {        /* special stuff done before */
        hiddenstair(tmp, false);
        hidden_entrance(tmp, false, false);
    }
    if (flags & mLOCKBLOCK)
        remove_lockblocks(tmp, false);
    if (flags & mBOSSLOCKBLOCK)
        remove_bosslockblocks(tmp, false);
    if (!isdungeon())
        return;
    for (int i = 0; i < 4; i++) {
        int door = s->door[i];
        switch (door) {
        case ZC_D_1WAYSHUTTER:
        case ZC_D_SHUTTER:
            if ((ldir ^ 1) == i)
                s->door[i] = ZC_D_OPENSHUTTER;
            break;
        case ZC_D_LOCKED:
            if (flags & (1 << i))
                s->door[i] = ZC_D_UNLOCKED;
            break;
        case ZC_D_BOSS:
            if (flags & (1 << i))
                s->door[i] = ZC_D_OPENBOSS;
            break;
        case ZC_D_BOMB:
            if (flags & (1 << i))
                s->door[i] = ZC_D_BOMBED;
            break;
        }
        putdoor(tmp, i, s->door[i]);
        if (door == ZC_D_SHUTTER || door == ZC_D_1WAYSHUTTER)
            s->door[i] = (uint8_t)door;
    }
}

/* ── Drawing the screen ── */

static bool push_flag(int f)
{
    return f == ZC_MF_PUSHUD || f == ZC_MF_PUSH4 || f == ZC_MF_PUSHED ||
           (f >= ZC_MF_PUSHLR && f <= ZC_MF_PUSHRINS);
}

/* The screen's combos into the scroll buffer at x, y (putscr) */
void put_screen(const ZcScreen *s, int x, int y)
{
    if (!s->valid) {
        rectfill(&sb_bmp, x, y, x + 255, y + 175, 0);
        return;
    }
    for (int i = 0; i < 176; i++)
        draw_combo(&sb_bmp, ((i & 15) << 4) + x, (i & 0xF0) + y, s->data[i], s->cset[i], PUT);
    static const int bomb_pos[4] = { 39, 135, 66, 77 };
    for (int i = 0; i < 4; i++)
        if (s->door[i] == ZC_D_BOMBED)
            over_door(bomb_pos[i], i);
}

/* Moving the scroll buffer's screen aside for the next (scrollscr's blits) */
void sb_shift(int dir)
{
    if (dir == UP)
        memmove(scrollbuf + 176 * SB_W, scrollbuf, (size_t)176 * SB_W);
    else if (dir == LEFT)
        for (int y = 0; y < 176; y++)
            memmove(scrollbuf + y * SB_W + 256, scrollbuf + y * SB_W, 256);
}

/* The scroll buffer at sx, sy onto the playfield */
void sb_to_frame(int sx, int sy)
{
    for (int y = 0; y < 168; y++)
        memcpy(framebuf + (y + ZC210_PLAYFIELD_Y) * ZC210_W, scrollbuf + (sy + y) * SB_W + sx,
               ZC210_W);
}

/* One layer of a screen (do_layer), drawn at -x, -y: 0-5 the layers
 * (lay: the screen's), -2 its push blocks, -1 its overhead combos */
void draw_layer(const ZcBmp *b, int type, const ZcScreen *s, const ZcScreen *lay,
                int x, int y, int yofs)
{
    for (int i = 0; i < 176; i++) {
        int cx = ((i & 15) << 4) - x, cy = (i & 0xF0) + yofs - y;
        if (type == -2) {
            if (push_flag(s->sflag[i]))
                draw_combo(b, cx, cy, s->data[i], s->cset[i], OVER);
        } else if (type == -1) {
            if (combo_of(s, i)->type == ZC_C_OVERHEAD)
                draw_combo(b, cx, cy, s->data[i], s->cset[i], OVER);
        } else if (s->layermap[type] > 0) {
            int mode = s->layeropacity[type] == 255 ? OVER : TRANS;
            if (mode == TRANS && !trans_ok)
                make_trans();
            draw_combo(b, cx, cy, lay[type].data[i], lay[type].cset[i], mode);
        }
    }
}

void overcombo(const ZcBmp *b, int x, int y, int cmb, int cset)
{
    draw_combo(b, x, y, cmb, cset, OVER);
}

void putcombo(const ZcBmp *b, int x, int y, int cmb, int cset)
{
    draw_combo(b, x, y, cmb, cset, PUT);
}

/* Drawn with what's under it, shifted a pixel (overtilecloaked16) */
void overtilecloaked16(const ZcBmp *b, int tile, int x, int y, int flip)
{
    if (x < -15 || y < -15)
        return;
    if (tile < 0 || tile >= ZC_MAXTILES) {
        rectfill(b, x, y, x + 15, y + 15, 0);
        return;
    }
    for (int dy = 0; dy < 16; dy++)
        for (int dx = 0; dx < 16; dx++) {
            int px = x + dx, py = y + dy;
            int sx = flip & 1 ? 15 - dx : dx, sy = flip & 2 ? 15 - dy : dy;
            if (!tile_pixel(tile, sx, sy))
                continue;
            int qx = px ^ 1, qy = py ^ 1;
            if (px < b->cx0 || py < b->cy0 || px >= b->cx1 || py >= b->cy1 ||
                qx < 0 || qy < 0 || qx >= b->cx1 || qy >= b->cy1)
                continue;
            b->p[py * b->stride + px] = b->p[qy * b->stride + qx];
        }
}

/* msgdisplaybuf and pricesdisplaybuf */
ZcBmp msg_bmp = { game_store.msgbuf, 256, 0, 0, 256, 168 };
ZcBmp prices_bmp = { game_store.pricesbuf, 256, 0, 0, 256, 168 };

void clear_msgbuf(void)
{
    memset(G.msgbuf, 0, sizeof G.msgbuf);
}

void clear_pricesbuf(void)
{
    memset(G.pricesbuf, 0, sizeof G.pricesbuf);
}

/* A buffer drawn over the playfield where it isn't 0 (masked_blit) */
static void over_playfield(const uint8_t *buf)
{
    for (int y = 0; y < 168; y++)
        for (int x = 0; x < 256; x++)
            if (buf[y * 256 + x])
                framebuf[(y + ZC210_PLAYFIELD_Y) * ZC210_W + x] = buf[y * 256 + x];
}

/* The game's picture (maps.cpp's draw_screen): the screen, its lower
 * layers, the sprites and Link, the upper layers, the messages; and the
 * subscreen (ZC's frame has it drawn after) */
void draw_screen(void)
{
    const int Y = ZC210_PLAYFIELD_Y;
    put_screen(&G.tmpscr0, 0, 0);
    sb_to_frame(0, 0);
    int act = G.L.action;
    bool climbing = act == LA_CLIMBCOVERTOP || act == LA_CLIMBCOVERBOTTOM;
    if (climbing) {
        int cmby2 = act == LA_CLIMBCOVERTOP ? 16 : -16;
        int cx = fx_toi(G.L.climb_cover_x), cy = fx_toi(G.L.climb_cover_y);
        list_draw2(&G.decorations, &fb_bmp, true);
        link_draw_all(&fb_bmp);
        list_draw(&G.decorations, &fb_bmp, true);
        overcombo(&fb_bmp, cx, cy + cmby2 + Y, MAPDATA(cx, cy + cmby2), MAPCSET(cx, cy + cmby2));
        putcombo(&fb_bmp, cx, cy + Y, MAPDATA(cx, cy), MAPCSET(cx, cy));
        if (fx_toi(G.link.x) & 15) {
            overcombo(&fb_bmp, cx + 16, cy + cmby2 + Y, MAPDATA(cx + 16, cy + cmby2),
                      MAPCSET(cx + 16, cy + cmby2));
            putcombo(&fb_bmp, cx + 16, cy + Y, MAPDATA(cx + 16, cy), MAPCSET(cx + 16, cy));
        }
    }
    draw_layer(&fb_bmp, 0, &G.tmpscr0, G.layer, 0, 0, Y);
    draw_layer(&fb_bmp, 1, &G.tmpscr0, G.layer, 0, 0, Y);
    draw_layer(&fb_bmp, -2, &G.tmpscr0, G.layer, 0, 0, Y);
    if (G.lensclk)
        draw_lens_under();
    if (G.anymsg)
        over_playfield(G.msgbuf);
    if (G.anyprice)
        over_playfield(G.pricesbuf);
    if (!climbing) {
        link_draw_under_all(&fb_bmp);
        mblock_draw(&G.mblock2, &fb_bmp);
        if (LinkIsSwimming()) {
            list_draw2(&G.decorations, &fb_bmp, true);
            link_draw_all(&fb_bmp);
            list_draw(&G.decorations, &fb_bmp, true);
        }
    }
    if (G.drawguys) {
        bool shadows = zc_rule(Q, qr_SHADOWS) &&
                       (!zc_rule(Q, qr_SHADOWSFLICKER) || (G.frame & 1));
        bool trans_shadows = zc_rule(Q, qr_TRANSSHADOWS);
        if (zc_rule(Q, qr_NOFLICKER) || (G.frame & 1)) {
            if (shadows)
                list_drawshadow(&G.guys, &fb_bmp, trans_shadows, true);
            list_draw(&G.guys, &fb_bmp, true);
            list_draw(&G.chainlinks, &fb_bmp, true);
            list_draw(&G.Lwpns, &fb_bmp, true);
            list_draw(&G.Ewpns, &fb_bmp, true);
            list_draw(&G.items_list, &fb_bmp, true);
        } else {
            if (shadows)
                list_drawshadow(&G.guys, &fb_bmp, trans_shadows, true);
            list_draw(&G.items_list, &fb_bmp, false);
            list_draw(&G.chainlinks, &fb_bmp, false);
            list_draw(&G.Lwpns, &fb_bmp, false);
            list_draw(&G.guys, &fb_bmp, false);
            list_draw(&G.Ewpns, &fb_bmp, false);
        }
        list_draw2(&G.guys, &fb_bmp, true);
    }
    if (!climbing && !LinkIsSwimming()) {
        list_draw2(&G.decorations, &fb_bmp, true);
        link_draw_all(&fb_bmp);
        list_draw(&G.decorations, &fb_bmp, true);
    }
    /* like likes and wall masters holding Link: over him */
    for (int i = 0; i < G.guys.count; i++) {
        ZcSprite *g = list_spr(&G.guys, i);
        if ((g->id == eLIKE || g->id == eWALLM) && g->haslink)
            sp_draw(g, &fb_bmp);
    }
    /* the upper layers; messages stay over them, but not over what they
     * cover of the sprites */
    bool cmp = (G.tmpscr0.layermap[2] || G.tmpscr0.layermap[3] || overheadcombos(&G.tmpscr0)) &&
               (G.anymsg || G.anyprice);
    if (cmp)
        for (int y = 0; y < 168; y++)
            memcpy(scrollbuf + y * SB_W, framebuf + (y + Y) * ZC210_W, 256);
    draw_layer(&fb_bmp, 2, &G.tmpscr0, G.layer, 0, 0, Y);
    draw_layer(&fb_bmp, 3, &G.tmpscr0, G.layer, 0, 0, Y);
    draw_layer(&fb_bmp, -1, &G.tmpscr0, G.layer, 0, 0, Y);
    if (cmp)
        for (int y = 0; y < 168; y++)
            for (int x = 0; x < 256; x++) {
                uint8_t *f = &framebuf[(y + Y) * ZC210_W + x];
                int c0 = scrollbuf[y * SB_W + x], c2 = G.msgbuf[y * 256 + x],
                    c3 = G.pricesbuf[y * 256 + x];
                if (c3 && c0 != *f)
                    *f = (uint8_t)c3;
                else if (c2 && c0 != *f)
                    *f = (uint8_t)c2;
            }
    /* fliers over the upper layers */
    for (int i = 0; i < G.guys.count; i++) {
        ZcSprite *g = list_spr(&G.guys, i);
        if (isflier(g->id))
            sp_draw(g, &fb_bmp);
    }
    draw_layer(&fb_bmp, 4, &G.tmpscr0, G.layer, 0, 0, Y);
    draw_layer(&fb_bmp, 5, &G.tmpscr0, G.layer, 0, 0, Y);
    if (G.curtain > 0) {
        /* draw_screen_clip_rect (getTriforce's curtain): black but for
         * Link outside it */
        int c = G.curtain;
        ZcBmp l = fb_bmp, r = fb_bmp;
        l.cx1 = c;
        r.cx0 = 256 - c;
        rectfill(&fb_bmp, 0, 0, c - 1, 223, 0);
        rectfill(&fb_bmp, 256 - c, 0, 255, 223, 0);
        for (int k = 0; k < 2; k++) {
            const ZcBmp *b = k ? &r : &l;
            if (G.curtain_guys) {   /* draw_screen_clip_rect_show_guys (the ending's) */
                list_draw(&G.guys, b, true);
                list_draw2(&G.guys, b, true);
            }
            list_draw2(&G.decorations, b, true);
            link_draw(b);
            list_draw(&G.decorations, b, true);
            if (G.curtain_guys)
                for (int i = 0; i < G.guys.count; i++) {
                    ZcSprite *g = list_spr(&G.guys, i);
                    if (isflier(g->id))
                        sp_draw(g, b);
                }
        }
    }
    putsubscr();
}

/* The viewer's picture: the screen and all its layers, drawn as on the
 * scroll buffer, nothing else */
void draw_view(void)
{
    memset(framebuf, 0, ZC210_W * ZC210_H);
    if (!G.tmpscr0.valid)
        return;
    put_screen(&G.tmpscr0, 0, 0);
    static const int order[] = { 0, 1, -2, 2, 3, -1, 4, 5 };
    for (int i = 0; i < 8; i++)
        draw_layer(&sb_bmp, order[i], &G.tmpscr0, G.layer, 0, 0, 0);
    sb_to_frame(0, 0);
}

/* ── The quest and the API ──────────────────────────────────────────────── */

/* The DMaps in use: up to the last that isn't blank (count_dmaps) */
static int count_dmaps(void)
{
    int i = ZC_MAXDMAPS - 1;
    while (i >= 0 && !Q->dmaps[i].used)
        i--;
    return i + 1;
}

static char sys_warning[512];
static const char *soundfont;

void zc210_set_soundfont(const char *path)
{
    soundfont = path;
}

bool zc210_load(const char *qst, const char *sysdir, char *err, size_t errlen)
{
    zc210_unload();
    if (!(Q = zc_quest_load(qst, err, errlen)))
        return false;
    zc_sys_load(sysdir, qst, sys_warning, sizeof sys_warning);
    char snd[400];
    zc_sound_load(soundfont, sysdir, qst, snd, sizeof snd);
    if (snd[0]) {
        size_t l = strlen(sys_warning);
        snprintf(sys_warning + l, sizeof sys_warning - l, "%s%s", l ? "; " : "", snd);
    }
    setup_animations();
    zc_saves_load(qst);
    dmap_count = count_dmaps();
    if (dmap_count < 1)
        dmap_count = 1;
    memset(&G, 0, sizeof G);
    zc210_new_game();
    return true;
}

const char *zc210_warning(void)
{
    return sys_warning[0] ? sys_warning : NULL;
}

void zc210_unload(void)
{
    zc_sound_unload();
    zc_sys_free();
    zc_quest_free(Q);
    Q = NULL;
}

void zc210_quest(Zc210Quest *q)
{
    memset(q, 0, sizeof *q);
    if (!Q)
        return;
    snprintf(q->title, sizeof q->title, "%s", Q->title);
    snprintf(q->author, sizeof q->author, "%s", Q->author);
    q->zelda_version = Q->version;
    q->build = Q->build;
    q->start_dmap = Q->start_dmap;
    q->dmaps = dmap_count;
    q->maps = Q->map_count;
}

/* Where a DMap starts you */
static int dmap_start_screen(int dmap)
{
    const ZcDMap *d = &Q->dmaps[dmap];
    return ((d->type & 127) == ZC_DM_OVERWORLD ? d->cont : d->cont + d->xoff) & 0x7F;
}

/* All of the game's state afresh (the viewer's flag and the frame kept) */
static void reset_game(bool viewer)
{
    int frame = G.frame, currgame = G.currgame, listpos = G.listpos;
    uint32_t buttons = G.buttons, seen = G.seen;
    memset(&G, 0, sizeof G);
    G.viewer = viewer;
    G.frame = frame;
    G.currgame = currgame;
    G.listpos = listpos;
    G.buttons = buttons;
    G.seen = seen;
    G.started = true;
    G.rand_seed = 0x2F6E2B1u;
    G.drawguys = true;
    G.whistleclk = -1;
    G.fadeclk = -1;
    G.heart_beep_timer = 0;
    G.nets = G.new_enemy_tile_start = 1580;     /* (zelda.cpp's initial values) */
    G.conveyclk = 3;
    G.checklink = true;
    for (int i = 0; i < 4; i++)
        G.L.lastdir[i] = -1;
    reset_animations();
    init_guys();
}

/* The viewer's screen: as on arrival, alone */
static void view_at(int dmap, int scr)
{
    const ZcDMap *d = &Q->dmaps[dmap];
    G.dmap = dmap;
    G.map = d->map;
    G.level = d->level;
    G.scr = G.homescr = scr;
    G.newscr_clk = G.frame;
    /* (the viewer, as it always has, leaves screens that aren't there
     * alone: their combos' animations aren't reset) */
    if (d->map < Q->map_count && Q->screens[d->map * ZC_MAPSCRS + scr].valid)
        loadscr(0, scr, UP);
    else
        memset(&G.tmpscr0, 0, sizeof G.tmpscr0);
    put_screen(&G.tmpscr0, 0, 0);
    loadfullpal();
    loadlvlpal(d->color);
}

void zc_reset_game(void)
{
    reset_game(false);
}

void zc210_new_game(void)
{
    if (!Q)
        return;
    reset_game(false);
    G.currgame = -1;
    G.continue_scrn = 0xFF;
    zc_init_game();
    draw_screen();
}

void zc210_title(void)
{
    if (!Q)
        return;
    zc_to_title();
}

void zc210_typed(uint32_t ch)
{
    if (Q && G.nkeys < (int)(sizeof G.keybuf / sizeof G.keybuf[0]))
        G.keybuf[G.nkeys++] = ch;
}

/* Is the select screen up (not a game)? */
static bool on_title(void)
{
    for (int i = 0; i < G.ntask; i++)
        if (G.task[i].type == T_SELECT || G.task[i].type == T_REGISTER || G.task[i].type == T_DETAILS)
            return true;
    return false;
}

void zc210_warp(int dmap, int screen)
{
    if (!Q)
        return;
    if (!G.started || (!G.viewer && on_title())) {
        if (G.viewer)
            reset_game(true);
        else
            zc210_new_game();
    }
    if (dmap < 0)
        dmap = 0;
    if (dmap >= dmap_count)
        dmap = dmap_count - 1;
    int scr = screen < 0 ? dmap_start_screen(dmap) : screen & 0x7F;
    if (G.viewer) {
        view_at(dmap, scr);
        draw_view();
    } else {
        zc_play_at(dmap, scr);
        draw_screen();
    }
}

void zc210_frame(uint32_t buttons)
{
    if (!Q)
        return;
    G.buttons = buttons;
    if (G.viewer) {
        animate_combos();
        draw_view();
    } else {
        zc_game_frame();
        if (G.is_playing && G.time < 21405240u)     /* (MAXTIME) */
            ++G.time;
        bool registering = false;     /* (what's typed is for the name) */
        for (int i = 0; i < G.ntask; i++)
            registering |= G.task[i].type == T_REGISTER;
        if (!registering)
            G.nkeys = 0;
    }
    G.frame++;
}

void zc210_info(Zc210View *v)
{
    memset(v, 0, sizeof *v);
    if (!Q)
        return;
    const ZcDMap *d = &Q->dmaps[G.dmap];
    v->dmap = G.dmap;
    v->dmaps = dmap_count;
    v->map = d->map;
    v->maps = Q->map_count;
    v->screen = G.scr;
    v->level = d->level;
    v->type = d->type & 127;
    v->valid = G.tmpscr0.valid;
    v->link_x = fx_toi(G.link.x);
    v->link_y = fx_toi(G.link.y);
    v->link_dir = G.link.dir;
    v->scrolling = G.ntask > 1;     /* (anything but the plain game's frames) */
    v->life = G.life;
    v->maxlife = G.maxlife;
    snprintf(v->dmap_name, sizeof v->dmap_name, "%s", d->name);
    snprintf(v->dmap_title, sizeof v->dmap_title, "%s", d->title);
}

void *zc210_state(size_t *n)
{
    *n = sizeof G;
    return &G;
}

static void post_load(void);

void zc210_post_load(void)
{
    trans_ok = false;
    if (!Q)
        return;
    if (zc210_np_active()) {
        /* the state is the player's own game's (kept aside): that's what
         * to fix up, not the netplay copy being shown */
        ZcGame *g = zc_g;
        uint8_t *fb = framebuf, *sb = scrollbuf;
        zc_select(NULL, NULL, NULL);
        post_load();
        zc_select(g, fb, sb);
        return;
    }
    post_load();
}

static void post_load(void)
{
    if (G.dmap < 0 || G.dmap >= ZC_MAXDMAPS)
        G.dmap = 0;
    if (G.ntask < 0 || G.ntask > ZC_TASKS)
        G.ntask = 0;
    zc_sound_post_load();
    if (G.viewer) {
        put_screen(&G.tmpscr0, 0, 0);
        draw_view();
        return;
    }
    zc_game_post_load();
    if (G.ntask <= 1)
        draw_screen();
}

/* The level viewer: a screen as it is on arrival, with nothing else */
void zc210_view(int dmap, int screen)
{
    if (!Q)
        return;
    if (!G.viewer || !G.started) {
        G.viewer = true;
        reset_game(true);
    }
    zc210_warp(dmap, screen);
    zc210_frame(0);
}

void zc210_view_frame(void)
{
    zc210_frame(0);
}

const uint8_t *zc210_pixels(void)
{
    if (!Q)
        return NULL;
    if (zc210_np_active())
        return zc_np_pixels();
    if (G.started && !G.viewer && (G.tmpscr0.flags3 & ZC_F_NOSUBSCR)) {
        /* no subscreen: the playfield in the middle (update_video_frame) */
        static uint8_t out[ZC210_W * ZC210_H];
        memset(out, 0, sizeof out);
        memcpy(out + 28 * ZC210_W, framebuf + 56 * ZC210_W, (size_t)ZC210_W * 168);
        return out;
    }
    return framebuf;
}

void zc210_palette(uint32_t argb[256])
{
    /* 6-bit components, widened */
    for (int i = 0; i < 256; i++) {
        uint32_t r = G.pal[i][0] & 63, g = G.pal[i][1] & 63, b = G.pal[i][2] & 63;
        if (G.wavepal) {            /* wavyout/wavyin's wavepal */
            double p = G.wavepal / 126.0;
            int c[3] = { (int)(r + p * (63 - (int)r)), (int)(g + p * (63 - (int)g)), (int)(b + p * (63 - (int)b)) };
            for (int k = 0; k < 3; k++)
                c[k] = c[k] < 0 ? 0 : c[k] > 63 ? 63 : c[k];
            r = (uint32_t)c[0]; g = (uint32_t)c[1]; b = (uint32_t)c[2];
        }
        argb[i] = 0xFF000000u | (r << 2 | r >> 4) << 16 | (g << 2 | g >> 4) << 8 | (b << 2 | b >> 4);
    }    if (zc210_np_active())
        zc_np_palette(argb);
}
