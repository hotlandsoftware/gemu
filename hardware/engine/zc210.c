/*
 * Zelda Classic 2.10: the screens of a quest, drawn as the game draws them
 * (maps.cpp, tiles.cpp and pal.cpp in reference/zc210-libretro), and the
 * level viewer that shows them.  See zc210.h.
 *
 * The picture is 8-bit, as ZC's: 16 csets of 16 colours.  Tiles are
 * 16x16 4-bit pictures; a combo is a tile with a flip, and a cset from
 * the screen (or, per quarter, an offset from it).  A screen is 16x11
 * combos, with up to six layers from other maps' screens over it.
 */
#include "zc210.h"
#include "zc210_qst.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PF_W 256
#define PF_H 176                /* a screen; the top 168 lines show */

static ZcQuest *Q;
static int dmap_count;

/* The screen being shown, as loadscr makes it (doors put in), and its layers */
static ZcScreen tmpscr, layer[6];
static int view_dmap, view_screen;
static bool view_valid;

static uint8_t scrollbuf[PF_W * PF_H];
static uint8_t framebuf[ZC210_W * ZC210_H];

static uint8_t rampal[256][3];  /* 6-bit RGB, as Allegro's */
static int pal_color = -1;      /* the level palette in it */
static uint8_t trans[256][256]; /* translucency: [under][over] */
static bool trans_ok;

/* ── Combo animation (tiles.cpp) ──────────────────────────────────────────
 * An animated combo (frames > 1) steps its tile on every speed+1 frames
 * through frames tiles; base_tile is where it starts.  anim_slot is the
 * combo's place among the animated ones - for a combo that isn't, the
 * next one's, whose clock it then shares (as ZC's table has it).
 */
static uint16_t base_tile[ZC_MAXCOMBOS];
static uint16_t anim_slot[ZC_MAXCOMBOS];
static uint16_t anim_combo[ZC_MAXCOMBOS + 1];
static uint16_t anim_clock[ZC_MAXCOMBOS + 1];
static int anim_count;

static void setup_animations(void)
{
    anim_count = 0;
    memset(anim_combo, 0, sizeof anim_combo);
    memset(anim_clock, 0, sizeof anim_clock);
    for (int c = 0; c < ZC_MAXCOMBOS; c++) {
        anim_slot[c] = (uint16_t)anim_count;
        base_tile[c] = Q->combos[c].tile;
        if (Q->combos[c].frames > 1)
            anim_combo[anim_count++] = (uint16_t)c;
    }
}

/* At the end of its animation a combo with a next combo becomes that one
 * (update_combo_cycling; on the screen only: ZC means its layers too but
 * the loop never runs) */
static void cycle_combos(void)
{
    for (int i = 0; i < 176; i++) {
        int c = tmpscr.data[i] < ZC_MAXCOMBOS ? tmpscr.data[i] : 0;
        const ZcCombo *cb = &Q->combos[c];
        if (anim_clock[anim_slot[c]] >= cb->speed &&
            cb->tile - cb->frames >= base_tile[c] - 1 && cb->nextcombo != 0) {
            tmpscr.data[i] = cb->nextcombo;
            tmpscr.cset[i] = cb->nextcset;
        }
    }
}

static void animate_combos(void)
{
    cycle_combos();
    for (int x = 0; x < anim_count; x++) {
        int c = anim_combo[x];
        ZcCombo *cb = &Q->combos[c];
        if (anim_clock[x] >= cb->speed) {
            if (cb->tile - cb->frames >= base_tile[c] - 1)
                cb->tile = base_tile[c];
            else
                cb->tile++;
            anim_clock[x] = 0;
        } else {
            anim_clock[x]++;
        }
    }
}

/* ── Drawing tiles (tiles.cpp) ─────────────────────────────────────────── */

enum { PUT, OVER, TRANS };      /* opaque; colour 0 transparent; and translucent */

static int tile_pixel(int tile, int x, int y)
{
    if (tile < 0 || tile >= Q->tile_count)
        return 0;
    uint8_t b = Q->tiles[(size_t)tile * ZC_TILE_BYTES + y * 8 + (x >> 1)];
    return x & 1 ? b >> 4 : b & 15;
}

static void plot(int x, int y, int p, int cset, int mode)
{
    if (x < 0 || y < 0 || x >= PF_W || y >= PF_H)
        return;
    uint8_t *d = &scrollbuf[y * PF_W + x];
    if (mode == PUT)
        *d = (uint8_t)(p + cset);
    else if (p)
        *d = mode == OVER ? (uint8_t)(p + cset) : trans[*d][p + cset];
}

/* A 16x16 tile: flip 1 mirrors, 2 flips, 4 turns it (the translucent
 * drawing doesn't turn) */
static void draw_tile16(int tile, int x, int y, int cset, int flip, int mode)
{
    if (tile < 0 || tile >= ZC_MAXTILES) {
        for (int dy = 0; dy < 16; dy++)
            for (int dx = 0; dx < 16; dx++)
                plot(x + dx, y + dy, 0, 0, PUT);
        return;
    }
    cset = (cset & 15) << 4;
    if (mode == TRANS)
        flip &= 3;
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
            plot(x + dx, y + dy, tile_pixel(tile, sx, sy), cset, mode);
        }
    }
}

/* An 8x8 quarter (tile * 4 + 0-3: top left, top right, bottom left, right) */
static void draw_tile8(int qtile, int x, int y, int cset, int flip, int mode)
{
    int tile = qtile >> 2, ox = (qtile & 1) * 8, oy = (qtile & 2) * 4;
    cset = (cset & 15) << 4;
    for (int dy = 0; dy < 8; dy++)
        for (int dx = 0; dx < 8; dx++)
            plot(x + dx, y + dy,
                 tile_pixel(tile, ox + (flip & 1 ? 7 - dx : dx), oy + (flip & 2 ? 7 - dy : dy)),
                 cset, mode);
}

/* Where Link would be, for the eyeball combos that look at him: the viewer
 * has no Link, so the middle of the screen */
#define LINK_X 120
#define LINK_Y 80
#define ZC_PI  3.14159265358979323846

static void draw_combo(int x, int y, int cmb, int cset, int mode)
{
    if (cmb >= ZC_MAXCOMBOS)
        cmb = 0;
    const ZcCombo *c = &Q->combos[cmb];
    int tile = c->tile;
    int frames = c->frames > 1 ? c->frames : 1;
    if (c->type == ZC_C_EYEBALL_A || c->type == ZC_C_EYEBALL_B) {
        /* the tile for the direction to Link: in eighths of a turn from
         * down-left round to up-left (A's start a sixteenth off the axes),
         * anything else left */
        static const int dir_tile[7] = { 5, 4, 3, 2, 1, 0, 7 };    /* dl d dr r ur u ul */
        double a = atan2((double)(y - LINK_Y), (double)(LINK_X - x));
        int start = c->type == ZC_C_EYEBALL_A ? -7 : -8, d = 6;     /* l */
        for (int k = 0; k < 7; k++)
            if (a <= ((start + 2 * k + 2) * ZC_PI) / 8 && a > ((start + 2 * k) * ZC_PI) / 8) {
                d = dir_tile[k];
                break;
            }
        tile += frames * d;
    }
    if (!(c->csets & 0xF0) || !(c->csets & 0x0F)) {
        draw_tile16(tile, x, y, cset, c->flip, mode);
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
        draw_tile8(t[i], x + (i & 1) * 8, y + (i >> 1) * 8, cs[i], c->flip, mode);
}

/* ── The palette (pal.cpp) ─────────────────────────────────────────────── */

static const uint8_t nes_0x37[3] = { 63, 56, 42 };

static void load_palette(int color)
{
    if (color == pal_color)
        return;
    const uint8_t *cd = Q->colordata;
    for (int i = 0; i < 240; i++)
        memcpy(rampal[i], cd + i * 3, 3);
    for (int i = 240; i < 256; i++)
        rampal[i][0] = rampal[i][1] = rampal[i][2] = i == 254 ? 63 : 0;   /* white */
    /* the level's own csets: 2-4, then 9 (loadlvlpal) */
    const uint8_t *si = cd + (size_t)(color * ZC_PAL_LEVEL_SETS + ZC_PAL_LEVEL) * 16 * 3;
    if (si + 64 * 3 > cd + sizeof Q->colordata)
        si = cd;
    memcpy(rampal[2 * 16], si, 48 * 3);
    memcpy(rampal[9 * 16], si + 48 * 3, 16 * 3);
    if (!zc_rule(Q, ZC_QR_NOLEVEL3FIX) && color == 3)
        memcpy(rampal[6 * 16 + 2], nes_0x37, 3);
    pal_color = color;
    trans_ok = false;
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
    const uint8_t *pv = rampal[f->val];
    if (!rgb_map[i]) {
        rgb_map[i] = (uint8_t)f->val;
        rf_add(f, i);
    } else if (ts && rgb_map[i] != f->val) {
        int dist2 = (rp ? CD_R(r + 2 * rp - pv[0]) : f->r2) +
                    (gp ? CD_G(g + 2 * gp - pv[1]) : f->g2) +
                    (bp ? CD_B(b + 2 * bp - pv[2]) : f->b2);
        const uint8_t *po = rampal[rgb_map[i]];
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
        int c = (rampal[i][0] / 2) * 32 * 32 + (rampal[i][1] / 2) * 32 + rampal[i][2] / 2;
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
        const uint8_t *pv = rampal[f.val];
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
    if (rampal[0][0] == 63 && rampal[0][1] == 0 && rampal[0][2] == 63)
        rgb_map[31 * 32 * 32 + 31] = 0;
}

/* Half and half, through the RGB map (create_zc_trans_table with 128) */
static void make_trans(void)
{
    make_rgb_map();
    for (int a = 0; a < 256; a++)
        for (int b = 0; b < 256; b++) {
            int c[3];
            for (int k = 0; k < 3; k++)
                c[k] = (rampal[a][k] * 128 / 255 + rampal[b][k] * (255 - 128) / 255) >> 1;
            trans[a][b] = rgb_map[c[0] * 32 * 32 + c[1] * 32 + c[2]];
        }
    trans_ok = true;
}

/* ── The screen (maps.cpp) ─────────────────────────────────────────────── */

enum { UP, DOWN, LEFT, RIGHT };

static bool is_dungeon(void)
{
    const ZcDMap *d = &Q->dmaps[view_dmap];
    return (d->type & 127) == ZC_DM_DUNGEON && d->level;
}

static const ZcDoorSet *door_set(void)
{
    return &Q->doorsets[tmpscr.door_combo_set < ZC_MAXDOORSETS ? tmpscr.door_combo_set : 0];
}

static void set_combo(int pos, uint16_t combo, uint8_t cset)
{
    tmpscr.data[pos] = combo;
    tmpscr.cset[pos] = cset;
    tmpscr.sflag[pos] = 0;
}

/* A door's combos into the screen (put_door): 2x2 for up and down, 2x3
 * for left and right */
static void put_door(int pos, int side, int type)
{
    const ZcDoorSet *d = door_set();
    static const int ofs[6] = { 0, 1, 16, 17, 32, 33 };
    for (int k = 0; k < (side < LEFT ? 4 : 6); k++) {
        const uint16_t *c = side == UP ? d->combo_u[type] : side == DOWN ? d->combo_d[type]
                          : side == LEFT ? d->combo_l[type] : d->combo_r[type];
        const uint8_t *s = side == UP ? d->cset_u[type] : side == DOWN ? d->cset_d[type]
                         : side == LEFT ? d->cset_l[type] : d->cset_r[type];
        set_combo(pos + ofs[k], c[k], s[k]);
    }
}

static void put_door_kind(int side, int door)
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
    put_door(pos[side], side, type);
}

/* A bombed door's rubble, over the screen (over_door: the left and right
 * ones draw their third combo where the second was) */
static void over_door(int pos, int side)
{
    const ZcDoorSet *d = door_set();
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
            draw_combo(x + dx, y + dy, c[k], s[k], OVER);
    }
}

/* The screen as on arriving, walking up, with nothing done in the quest
 * yet: secrets not found, locked doors locked, the shutter behind you
 * open (loadscr) */
static void load_screen(int scr)
{
    for (int x = 0; x < anim_count; x++)
        if (Q->combos[anim_combo[x]].nextcombo != 0)
            anim_clock[x] = 0;
    tmpscr = Q->screens[Q->dmaps[view_dmap].map * ZC_MAPSCRS + scr];
    for (int i = 0; i < 6; i++) {
        int m = tmpscr.layermap[i];
        if (m > 0 && m <= Q->map_count && tmpscr.layerscreen[i] < ZC_MAPSCRS)
            layer[i] = Q->screens[(m - 1) * ZC_MAPSCRS + tmpscr.layerscreen[i]];
        else
            memset(&layer[i], 0, sizeof layer[i]);
    }
    if (!is_dungeon())
        return;
    for (int i = 0; i < 4; i++) {
        int door = tmpscr.door[i];
        if ((door == ZC_D_SHUTTER || door == ZC_D_1WAYSHUTTER) && i == (UP ^ 1))
            tmpscr.door[i] = ZC_D_OPENSHUTTER;
        put_door_kind(i, tmpscr.door[i]);
        if (door == ZC_D_SHUTTER || door == ZC_D_1WAYSHUTTER)
            tmpscr.door[i] = (uint8_t)door;
    }
}

static bool push_flag(int f)
{
    return f == ZC_MF_PUSHUD || f == ZC_MF_PUSH4 || f == ZC_MF_PUSHED ||
           (f >= ZC_MF_PUSHLR && f <= ZC_MF_PUSHRINS);
}

/* One layer of draw_screen: 0-5 the layers, -2 the screen's push blocks,
 * -1 its overhead combos */
static void draw_layer(int type)
{
    for (int i = 0; i < 176; i++) {
        int x = (i & 15) << 4, y = i & 0xF0;
        if (type == -2) {
            if (push_flag(tmpscr.sflag[i]))
                draw_combo(x, y, tmpscr.data[i], tmpscr.cset[i], OVER);
        } else if (type == -1) {
            int c = tmpscr.data[i] < ZC_MAXCOMBOS ? tmpscr.data[i] : 0;
            if (Q->combos[c].type == ZC_C_OVERHEAD)
                draw_combo(x, y, tmpscr.data[i], tmpscr.cset[i], OVER);
        } else if (tmpscr.layermap[type] > 0) {
            int mode = tmpscr.layeropacity[type] == 255 ? OVER : TRANS;
            if (mode == TRANS && !trans_ok)
                make_trans();
            draw_combo(x, y, layer[type].data[i], layer[type].cset[i], mode);
        }
    }
}

static void draw_screen(void)
{
    memset(scrollbuf, 0, sizeof scrollbuf);
    for (int i = 0; i < 176; i++)
        draw_combo((i & 15) << 4, i & 0xF0, tmpscr.data[i], tmpscr.cset[i], PUT);
    static const int bomb_pos[4] = { 39, 135, 66, 77 };
    for (int i = 0; i < 4; i++)
        if (tmpscr.door[i] == ZC_D_BOMBED)
            over_door(bomb_pos[i], i);
    static const int order[] = { 0, 1, -2, 2, 3, -1, 4, 5 };
    for (int i = 0; i < 8; i++)
        draw_layer(order[i]);
}

/* ── The quest and the viewer ────────────────────────────────────────────── */

/* The DMaps in use: up to the last that isn't blank (count_dmaps) */
static int count_dmaps(void)
{
    int i = ZC_MAXDMAPS - 1;
    while (i >= 0 && !Q->dmaps[i].used)
        i--;
    return i + 1;
}

bool zc210_load(const char *qst, char *err, size_t errlen)
{
    zc210_unload();
    if (!(Q = zc_quest_load(qst, err, errlen)))
        return false;
    setup_animations();
    dmap_count = count_dmaps();
    if (dmap_count < 1)
        dmap_count = 1;
    pal_color = -1;
    zc210_view(Q->start_dmap, -1);
    return true;
}

void zc210_unload(void)
{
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
}

void zc210_view(int dmap, int screen)
{
    if (!Q)
        return;
    if (dmap < 0)
        dmap = 0;
    if (dmap >= dmap_count)
        dmap = dmap_count - 1;
    const ZcDMap *d = &Q->dmaps[dmap];
    if (screen < 0)
        screen = (d->type & 127) == ZC_DM_OVERWORLD ? d->cont : d->cont + d->xoff;
    screen &= 0x7F;
    view_dmap = dmap;
    view_screen = screen;
    load_palette(d->color);
    view_valid = d->map < Q->map_count && Q->screens[d->map * ZC_MAPSCRS + screen].valid;
    if (view_valid)
        load_screen(screen);
    else
        memset(&tmpscr, 0, sizeof tmpscr);
    zc210_view_frame();
}

void zc210_view_info(Zc210View *v)
{
    memset(v, 0, sizeof *v);
    if (!Q)
        return;
    const ZcDMap *d = &Q->dmaps[view_dmap];
    v->dmap = view_dmap;
    v->dmaps = dmap_count;
    v->map = d->map;
    v->maps = Q->map_count;
    v->screen = view_screen;
    v->level = d->level;
    v->type = d->type & 127;
    v->valid = view_valid;
    snprintf(v->dmap_name, sizeof v->dmap_name, "%s", d->name);
    snprintf(v->dmap_title, sizeof v->dmap_title, "%s", d->title);
}

void zc210_view_frame(void)
{
    if (!Q)
        return;
    animate_combos();
    memset(framebuf, 0, sizeof framebuf);
    if (view_valid) {
        draw_screen();
        memcpy(framebuf + ZC210_PLAYFIELD_Y * ZC210_W, scrollbuf, (size_t)PF_W * 168);
    }
}

const uint8_t *zc210_pixels(void)
{
    return Q ? framebuf : NULL;
}

void zc210_palette(uint32_t argb[256])
{
    /* 6-bit components, widened */
    for (int i = 0; i < 256; i++) {
        uint32_t r = rampal[i][0] & 63, g = rampal[i][1] & 63, b = rampal[i][2] & 63;
        argb[i] = 0xFF000000u | (r << 2 | r >> 4) << 16 | (g << 2 | g >> 4) << 8 | (b << 2 | b >> 4);
    }
}
