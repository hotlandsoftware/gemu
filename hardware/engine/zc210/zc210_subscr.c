/*
 * Zelda Classic 2.10: Link's items, and the passive subscreen that shows
 * them above the playfield (subscr.cpp, zc_sys.cpp's item functions,
 * link.cpp's Bweapon in reference/zc210-libretro).
 *
 * The subscreen's layout is fixed in 2.10; a quest makes it its own with
 * its pictures and colours: the subscreen colours and tiles (the quest's
 * misc data), each DMap's minimap and title, the items' and the magic
 * meter's tiles, the magic rule, and which B items the init data's
 * subscreen style offers.
 */
#include "zc210_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Items (zc_sys.cpp) ──────────────────────────────────────────────────── */

/* The levels of each item type (imax_*); 0: counted, not levelled */
static const uint8_t imax[IT_MAX] = {
    [IT_SWORD] = 5, [IT_BRANG] = 4, [IT_ARROW] = 4, [IT_CANDLE] = 3, [IT_WHISTLE] = 2,
    [IT_BAIT] = 2, [IT_LETTER] = 3, [IT_POTION] = 3, [IT_WAND] = 2, [IT_RING] = 4,
    [IT_WALLET] = 3, [IT_AMULET] = 3, [IT_SHIELD] = 4, [IT_BOW] = 3, [IT_RAFT] = 2,
    [IT_LADDER] = 2, [IT_BOOK] = 2, [IT_MAGICKEY] = 2, [IT_BRACELET] = 3, [IT_FLIPPERS] = 2,
    [IT_BOOTS] = 2, [IT_HOOKSHOT] = 3, [IT_LENS] = 2, [IT_HAMMER] = 2, [IT_DINSFIRE] = 2,
    [IT_FARORESWIND] = 2, [IT_NAYRUSLOVE] = 2,
};

/* has_item (as ZC has it: the level items' tests are always true) */
static bool has_item(int type, int it)
{
    switch (type) {
    case IT_BOMB:
    case IT_SBOMB:
        return G.items[type] > 0;
    case IT_CLOCK:
        return false;                       /* (no clock yet) */
    case IT_KEY:
        return G.keys > 0;
    case IT_MAGICCONTAINER:
        return G.maxmagic >= MAGICPERBLOCK;
    case IT_TRIFORCEPIECE:
    case IT_MAP:
    case IT_COMPASS:
    case IT_BOSSKEY:
        return true;
    default:
        if (type >= IT_MAX || it < 1 || it > 8)
            return false;
        return (G.items[type] & (1 << (it - 1))) != 0;
    }
}

bool can_use_item(int type, int it)
{
    return has_item(type, it);
}

static int count_levels(int li)
{
    int n = 0;
    for (int i = 0; i < ZC_MAXLEVELS; i++)
        n += (G.lvlitems[i] & li) != 0;
    return n;
}

/* The item of a type Link has: its level (current_item, consecutive) */
int current_item(int type)
{
    switch (type) {
    case IT_BOMB:
    case IT_SBOMB:
        return can_use_item(type, 1) ? G.items[type] : 0;
    case IT_CLOCK:
        return has_item(IT_CLOCK, 1);
    case IT_KEY:
        return G.keys;
    case IT_MAGICCONTAINER:
        return G.maxmagic / MAGICPERBLOCK;
    case IT_TRIFORCEPIECE:
        return 0;                           /* (ZC counts them, then says 0) */
    case IT_MAP:
        return count_levels(LI_MAP);
    case IT_COMPASS:
        return count_levels(LI_COMPASS);
    case IT_BOSSKEY:
        return count_levels(LI_BOSSKEY);
    }
    if (type < 0 || type >= IT_MAX)
        return 0;
    for (int j = imax[type] - 1; j > 0; j--)
        if (can_use_item(type, j))
            return j;
    return 0;
}

/* What Link's items add to his tiles (item_tile_mod): each type's item
 * by its level (0: none) */
static const struct { uint8_t type, zero_level; int8_t ids[4]; } ltm_items[] = {
    { IT_SWORD,    1, { I_SWORD, I_WSWORD, I_MSWORD, I_XSWORD } },
    { IT_BRANG,    1, { I_BRANG, I_MBRANG, I_FBRANG, -1 } },
    { IT_ARROW,    1, { I_ARROW, I_SARROW, I_GARROW, -1 } },
    { IT_CANDLE,   1, { I_BCANDLE, I_RCANDLE, -1, -1 } },
    { IT_WHISTLE,  1, { I_WHISTLE, -1, -1, -1 } },
    { IT_BAIT,     1, { I_BAIT, -1, -1, -1 } },
    { IT_LETTER,   1, { I_LETTER, I_LETTER, -1, -1 } },
    { IT_POTION,   1, { I_BPOTION, I_RPOTION, -1, -1 } },
    { IT_WAND,     1, { I_WAND, -1, -1, -1 } },
    { IT_RING,     1, { I_BRING, I_RRING, I_GRING, -1 } },
    { IT_WALLET,   1, { I_WALLET500, I_WALLET999, -1, -1 } },
    { IT_AMULET,   1, { I_AMULET, I_L2AMULET, -1, -1 } },
    { IT_SHIELD,   1, { -1, I_SHIELD, I_MSHIELD, -1 } },
    { IT_BOW,      1, { I_BOW, I_BOW2, -1, -1 } },
    { IT_RAFT,     1, { I_RAFT, -1, -1, -1 } },
    { IT_LADDER,   1, { I_LADDER, -1, -1, -1 } },
    { IT_BOOK,     1, { I_BOOK, -1, -1, -1 } },
    { IT_MAGICKEY, 1, { I_MKEY, -1, -1, -1 } },
    { IT_BRACELET, 1, { I_BRACELET, I_L2BRACELET, -1, -1 } },
    { IT_FLIPPERS, 1, { I_FLIPPERS, -1, -1, -1 } },
    { IT_BOOTS,    1, { I_BOOTS, -1, -1, -1 } },
    { IT_HOOKSHOT, 1, { I_HOOKSHOT, -1, -1, -1 } },
    { IT_LENS,     1, { I_LENS, -1, -1, -1 } },
    { IT_HAMMER,   1, { I_HAMMER, -1, -1, -1 } },
    { IT_DINSFIRE, 1, { I_DINSFIRE, -1, -1, -1 } },
    { IT_FARORESWIND, 1, { I_FARORESWIND, -1, -1, -1 } },
    { IT_NAYRUSLOVE,  1, { I_NAYRUSLOVE, -1, -1, -1 } },
    { IT_CLOCK,    1, { I_CLOCK, -1, -1, -1 } },
};
/* ... and the counted ones: any at all */
static const struct { uint8_t type, id; } ltm_counted[] = {
    { IT_BOMB, I_BOMBS }, { IT_SBOMB, I_SBOMB }, { IT_KEY, I_KEY }, { IT_MAP, I_MAP },
    { IT_COMPASS, I_COMPASS }, { IT_BOSSKEY, I_BOSSKEY }, { IT_MAGICCONTAINER, I_MAGICC },
    { IT_TRIFORCEPIECE, I_TRIFORCE },
};

int item_tile_mod(void)
{
    long tile = 0;
    for (size_t i = 0; i < sizeof ltm_items / sizeof *ltm_items; i++) {
        int lv = current_item(ltm_items[i].type);
        if (lv >= 1 && lv <= 4 && ltm_items[i].ids[lv - 1] >= 0)
            tile += Q->items[ltm_items[i].ids[lv - 1]].ltm;
    }
    for (size_t i = 0; i < sizeof ltm_counted / sizeof *ltm_counted; i++)
        if (current_item(ltm_counted[i].type) != 0)
            tile += Q->items[ltm_counted[i].id].ltm;
    return (int)tile;
}

/* Link's colours, by his ring (pal.cpp) */
void ringcolor(void)
{
    switch (current_item(IT_RING)) {
    case 0: loadpalset(6, 6); break;
    case 1: loadpalset(6, 3343 + 6); break;
    case 2: loadpalset(6, 3343 + 7); break;
    case 3: loadpalset(6, 3343 + 8); break;
    }
}

/* ── The A and B items (link.cpp) ────────────────────────────────────────── */

/* The B item at a place of the subscreen's item list: the subscreen
 * style's list (zinit.subscreen: 0 the original, 1 the "new subscreen", 2
 * revision 2) */
static int bweapon(int pos)
{
    int c;
    if (Q->init.subscreen == 2) {
        switch (pos) {
        case 0:
            if ((c = current_item(IT_BRANG)) == 3) return I_FBRANG;
            if (c) return c - 1 + I_BRANG;
            break;
        case 1: if (current_item(IT_BOMB)) return I_BOMBS; break;
        case 2:
            if (current_item(IT_BOW) && (c = current_item(IT_ARROW)))
                return c < 3 ? c - 1 + I_ARROW : I_GARROW;
            break;
        case 3: if ((c = current_item(IT_CANDLE))) return c - 1 + I_BCANDLE; break;
        case 4: if (current_item(IT_DINSFIRE)) return I_DINSFIRE; break;
        case 5: if (current_item(IT_WHISTLE)) return I_WHISTLE; break;
        case 6: if (current_item(IT_BAIT)) return I_BAIT; break;
        case 7:
            if ((c = current_item(IT_POTION))) return c - 1 + I_BPOTION;
            if (current_item(IT_LETTER)) return I_LETTER;
            break;
        case 8: if (current_item(IT_WAND)) return I_WAND; break;
        case 9: if (current_item(IT_FARORESWIND)) return I_FARORESWIND; break;
        case 10: if (current_item(IT_HOOKSHOT)) return I_HOOKSHOT; break;
        case 11: if (current_item(IT_SBOMB)) return I_SBOMB; break;
        case 12: if (current_item(IT_LENS)) return I_LENS; break;
        case 13: if (current_item(IT_HAMMER)) return I_HAMMER; break;
        case 14: if (current_item(IT_NAYRUSLOVE)) return I_NAYRUSLOVE; break;
        }
        return 0;
    }
    if (Q->init.subscreen > 2)
        return 0;
    switch (pos) {
    case 0:
        if ((c = current_item(IT_BRANG)) == 3) return I_FBRANG;
        if (c) return c - 1 + I_BRANG;
        break;
    case 1: if (current_item(IT_BOMB)) return I_BOMBS; break;
    case 2:
        if (current_item(IT_BOW) && (c = current_item(IT_ARROW)))
            return c < 3 ? c - 1 + I_ARROW : I_GARROW;
        break;
    case 3: if ((c = current_item(IT_CANDLE))) return c - 1 + I_BCANDLE; break;
    case 4: if (current_item(IT_WHISTLE)) return I_WHISTLE; break;
    case 5: if (current_item(IT_BAIT)) return I_BAIT; break;
    case 6:
        if ((c = current_item(IT_POTION))) return c - 1 + I_BPOTION;
        if (current_item(IT_LETTER)) return I_LETTER;
        break;
    case 7: if (current_item(IT_WAND)) return I_WAND; break;
    case 8: if (current_item(IT_HOOKSHOT)) return I_HOOKSHOT; break;
    case 9: if (current_item(IT_SBOMB)) return I_SBOMB; break;
    case 10: if (current_item(IT_LENS)) return I_LENS; break;
    case 11: if (current_item(IT_HAMMER)) return I_HAMMER; break;
    }
    return 0;
}

/* The B item: the one at Bpos, or the next along there is (selectBwpn) */
void select_bwpn(int xstep, int ystep)
{
    if (xstep == 0 && ystep == 0) {
        if ((G.bwpn = bweapon(G.bpos)))
            return;
        xstep = 1;
    }
    if (xstep == 8 && ystep == 8) {
        if ((G.bwpn = bweapon(G.bpos)))
            return;
        xstep = -1;
    }
    int pos = G.bpos;
    int cnt = Q->init.subscreen == 0 ? 8 : Q->init.subscreen == 1 ? 12 : Q->init.subscreen == 2 ? 20 : 0;
    if (cnt == 0) {
        G.bwpn = G.bpos = 0;
        return;
    }
    do {
        G.bpos += xstep + ystep * (Q->init.subscreen == 2 ? 5 : 4);
        while (G.bpos < 0)
            G.bpos += cnt;
        while (G.bpos >= cnt)
            G.bpos -= cnt;
        if ((G.bwpn = bweapon(G.bpos)))
            return;
    } while (G.bpos != pos);
    if (!G.bwpn)
        G.bpos = 0;
}

/* The A item: his sword (selectAwpn) */
void select_awpn(void)
{
    int s = current_item(IT_SWORD);
    G.awpn = s >= 1 && s <= 3 ? s - 1 + I_SWORD : s == 4 ? I_XSWORD : 0;
}

/* ── The subscreen (subscr.cpp) ──────────────────────────────────────────── */

static const ZcBmp *sub;            /* the subscreen: the picture's top 56 lines */

static void sb_overtile8(int tile, int x, int y, int cset)
{
    draw_tile8(sub, tile, x, y, cset, 0, OVER);
}

static void putdot(int x, int y, int c)
{
    rectfill(sub, x, y, x + 2, y + 2, c);
}

/* A frame of 8x8 pieces of four tiles - corners, edges and the middle -
 * xsize by ysize of them */
static void blueframe(int x, int y, int xsize, int ysize)
{
    int t8 = Q->colors.blueframe_tile << 2;
    int c = Q->colors.blueframe_cset;
    for (int dx = 0; dx < xsize; dx++) {
        bool right = dx >= (xsize >> 1);
        int top = right ? (dx == xsize - 1 ? t8 + 5 : t8 + 4) : (dx == 0 ? t8 : t8 + 1);
        int bottom = right ? (dx == xsize - 1 ? t8 + 87 : t8 + 86) : (dx == 0 ? t8 + 82 : t8 + 83);
        sb_overtile8(top, (dx << 3) + x, y, c);
        sb_overtile8(bottom, (dx << 3) + x, ((ysize - 1) << 3) + y, c);
    }
    for (int dy = 1; dy < ysize - 1; dy++) {
        bool low = dy >= (ysize >> 1);
        sb_overtile8(low ? t8 + 80 : t8 + 2, x, (dy << 3) + y, c);
        sb_overtile8(low ? t8 + 85 : t8 + 7, ((xsize - 1) << 3) + x, (dy << 3) + y, c);
        for (int dx = 1; dx < xsize - 1; dx++) {
            bool right = dx >= (xsize >> 1);
            int fill = low ? (right ? t8 + 84 : t8 + 81) : (right ? t8 + 6 : t8 + 3);
            sb_overtile8(fill, (dx << 3) + x, (dy << 3) + y, c);
        }
    }
}

/* The DMap's grid: its rooms (c2 < 0: just those) */
static void drawgrid(int c1, int c2)
{
    const ZcDMap *d = &Q->dmaps[G.dmap];
    int si = 0;
    for (int y = 16; y < 48; y += 4, si++) {
        uint8_t dl = d->grid[si];
        for (int x = 16; x < 76; x += 8, dl <<= 1) {
            if (c2 < 0) {
                if (dl & 0x80)
                    rectfill(sub, x, y, x + 6, y + 2, c1);
            } else {
                rectfill(sub, x, y, x + 6, y + 2, c2);
                if (dl & 0x80)
                    rectfill(sub, x + 2, y, x + 4, y + 2, c1);
            }
        }
    }
}

static void draw_block(int x, int y, int tile, int cset, int w, int h)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            draw_tile16(sub, tile + j * 20 + i, x + (i << 4), y + (j << 4), cset, 0, OVER);
}

/* The minimap: the DMap's own picture (in a level, the other one once
 * Link has its map), else the quest's, else a plain one */
static void drawdmap(void)
{
    const ZcColors *c = &Q->colors;
    const ZcDMap *d = &Q->dmaps[G.dmap];
    int type = d->type & 127;
    bool map = (G.lvlitems[G.level & 255] & LI_MAP) != 0;
    switch (type) {
    case ZC_DM_OVERWORLD:
    case ZC_DM_BSOVERWORLD:
        if (d->minimap_tile[0])
            draw_block(8, 8, d->minimap_tile[0], d->minimap_cset[0], 5, 3);
        else if (c->overworld_map_tile)
            draw_block(8, 8, c->overworld_map_tile, c->overworld_map_cset, 5, 3);
        else
            rectfill(sub, 16, 16, 79, 47, c->overw_bg);
        if (!d->minimap_tile[0] && type == ZC_DM_BSOVERWORLD)
            drawgrid(c->bs_goal, c->bs_dk);
        break;
    case ZC_DM_DUNGEON:
    case ZC_DM_CAVE: {
        int tile = d->minimap_tile[map], cset = d->minimap_cset[map];
        if (tile)
            draw_block(8, 8, tile, cset, 5, 3);
        else if (c->dungeon_map_tile)
            draw_block(8, 8, c->dungeon_map_tile, c->dungeon_map_cset, 5, 3);
        else
            rectfill(sub, 16, 16, 79, 47, c->dngn_bg);
        if (!d->minimap_tile[1] && map)
            drawgrid(type == ZC_DM_CAVE ? c->cave_fg : c->dngn_fg, -1);
        break;
    }
    }
}

static void lifemeter_of(int x, int y, int life, int maxlife)
{
    for (int i = 0; i < maxlife; i += HP_PER_HEART) {
        int tile = 0;
        if (i + HP_PER_HEART / 2 >= life)
            tile = 1;
        if (i >= life)
            tile = 4;
        sb_overtile8(tile, x, y, 1);
        x += 8;
        if (((i >> 4) & 7) == 7) {
            x -= 64;
            y -= 8;
        }
    }
}

static void lifemeter(int x, int y)
{
    lifemeter_of(x, y, G.life, G.maxlife);
}

/* (for the select screen) */
void sb_lifemeter(const ZcBmp *b, int x, int y, int life, int maxlife)
{
    sub = b;
    lifemeter_of(x, y, life, maxlife);
}

void sb_blueframe(const ZcBmp *b, int x, int y, int xsize, int ysize)
{
    sub = b;
    blueframe(x, y, xsize, ysize);
}

/* zc_sys.cpp's: frames as h:mm:ss */
const char *time_str(uint32_t t)
{
    static char s[32];
    snprintf(s, sizeof s, "%u:%02u:%02u", (unsigned)(t / 216000), (unsigned)((t / 3600) % 60),
             (unsigned)((t / 60) % 60));
    return s;
}

static void magicmeter(int x, int y)
{
    if (!zc_rule(Q, ZC_QR_ENABLEMAGIC) || G.maxmagic == 0)
        return;
    int mmtile = Q->weapons[IW_MMETER].tile;
    int mmcset = Q->weapons[IW_MMETER].csets & 15;
    sb_overtile8(mmtile * 4 + 2, x - 8, y, mmcset);
    if (G.magicdrainrate == 1)
        sb_overtile8(mmtile * 4 + 1, x - 10, y, mmcset);
    for (int i = 0; i < G.maxmagic; i += MAGICPERBLOCK) {
        int tile;
        if (G.magic >= i + MAGICPERBLOCK)
            tile = mmtile * 4;                                  /* full */
        else if (i > G.magic)
            tile = (mmtile + 1) * 4;                            /* empty */
        else
            tile = (mmtile + 1) * 4 + (G.magic - i) % MAGICPERBLOCK;
        sb_overtile8(tile, x, y, mmcset);
        x += 8;
    }
    sb_overtile8(mmtile * 4 + 3, x, y, mmcset);
}

static void putxnum(int x, int y, int num)
{
    char s[16];
    snprintf(s, sizeof s, num >= 100 ? "%d" : "X%d", num);
    textout(sub, s, x, y, Q->colors.text, -1);
}

/* A subscreen item: as item's constructor has it */
static void sitem_init(ZcSubItem *it, int id)
{
    memset(it, 0, sizeof *it);
    if (id > 0 && id < I_MAX) {
        it->id = id;
        it->tile = Q->items[id].tile;
        it->cs = Q->items[id].csets & 15;
    }
}

/* ... and a frame of its animation (item::animate; id < 0: a fixed picture) */
static void sitem_animate(ZcSubItem *it)
{
    if (it->id <= 0)
        return;
    const ZcItemData *d = &Q->items[it->id];
    if (++it->clk >= 0x8000)
        it->clk = 0x7000;
    if (d->misc & 1)                        /* flashing */
        it->cs = G.frame & 8 ? d->csets >> 4 : d->csets & 15;
    if (d->frames > 0) {
        int spd = d->speed;
        if (it->aframe == 0)
            spd *= d->delay + 1;
        if (++it->aclk >= spd) {
            it->aclk = 0;
            if (++it->aframe >= d->frames)
                it->aframe = 0;
        }
        it->tile = d->tile + it->aframe;
    }
}

/* A subscreen item: new when it changes, then animating */
static void update_item(ZcSubItem *it, int id)
{
    if (it->id != id)
        sitem_init(it, id);
    sitem_animate(it);
}

/* The first ten characters of the title or the rest, without the spaces
 * around (stripspaces); its length, which (as ZC's) isn't 0 when it ends
 * early */
static int title_half(const char *src, char *dst)
{
    char s[11] = { 0 };
    for (int i = 0; i < 10 && src[i]; i++)
        s[i] = src[i];
    int begin = 0, end;
    while (begin < 10 && s[begin] == ' ')
        begin++;
    if (begin == 10) {
        dst[0] = 0;
        return 0;
    }
    for (end = 9; s[end] == ' '; end--)
        ;
    snprintf(dst, 11, "%.*s", end - begin + 1, s + begin);
    return end - begin + 1;
}

static void centre(const char *s, int x, int y, int fg, int bg)
{
    textout(sub, s, x - text_length(s) / 2, y, fg, bg);
}

static void putsubscr_to(const ZcBmp *b);

void putsubscr(void)
{
    const ZcBmp b = { framebuf, ZC210_W, 0, 0, ZC210_W, ZC210_PLAYFIELD_Y };
    putsubscr_to(&b);
}

static void putsubscr_to(const ZcBmp *b)
{
    sub = b;
    const ZcColors *col = &Q->colors;
    const ZcDMap *d = &Q->dmaps[G.dmap];
    int type = d->type & 127;
    if (G.tmpscr0.flags3 & ZC_F_NOSUBSCR) {
        rectfill(sub, 0, 0, 255, 55, 0);
        return;
    }
    rectfill(sub, 0, 0, 255, 55, col->subscr_bg);
    drawdmap();

    uint8_t li = G.lvlitems[G.level & 255];
    if ((type == ZC_DM_DUNGEON || type == ZC_DM_CAVE) && (li & LI_COMPASS)) {
        int c = col->compass_dk;
        if (!(li & LI_TRIFORCE) && (G.frame & 16))
            c = col->compass_lt;
        putdot(((d->compass & 15) << 3) + 18, ((d->compass & 0xF0) >> 2) + 16, c);
    }

    char t1[11], t2[11];
    int l1 = title_half(d->title, t1);
    int l2 = title_half(d->title + 10, t2);
    if (l1 > 0 && l2 > 0) {
        centre(t1, 48, 0, col->text, 0);
        centre(t2, 48, 8, col->text, 0);
    } else if (l1 > 0) {
        centre(t1, 48, 4, col->text, 0);
    } else if (l2 > 0) {
        centre(t2, 48, 4, col->text, 0);
    }

    if (col->link_dot != 255 && !G.nolinkdot) {
        for (int p = 0; p < G.np_players; p++) {    /* netplay: the others', under his */
            const ZcGame *o = zc_np_peer(p);
            if (!o || o->dmap != G.dmap)
                continue;
            if (type == ZC_DM_OVERWORLD)
                putdot(((o->homescr & 15) << 2) + 17, ((o->homescr & 0xF0) >> 2) + 16, NP_COLOR(p));
            else if (type == ZC_DM_BSOVERWORLD || ((type == ZC_DM_DUNGEON || type == ZC_DM_CAVE) && o->scr < 128))
                putdot((((o->homescr & 15) - d->xoff) << 3) + 18, ((o->homescr & 0xF0) >> 2) + 16,
                       NP_COLOR(p));
        }
        if (type == ZC_DM_OVERWORLD)
            putdot(((G.homescr & 15) << 2) + 17, ((G.homescr & 0xF0) >> 2) + 16, col->link_dot);
        else if (type == ZC_DM_BSOVERWORLD || ((type == ZC_DM_DUNGEON || type == ZC_DM_CAVE) && G.scr < 128))
            putdot((((G.homescr & 15) - d->xoff) << 3) + 18, ((G.homescr & 0xF0) >> 2) + 16,
                   col->link_dot);
    }

    /* rupees, keys, bombs (and super bombs) */
    int yofs = can_use_item(IT_SBOMB, 1) ? 8 : 0;
    sb_overtile8(5, 88, 16, 1);
    sb_overtile8(8, 88, 32 - yofs, 1);
    sb_overtile8(9, 88, 40 - yofs, 0);
    putxnum(96, 16, G.rupies);
    if (current_item(IT_MAGICKEY) >= 1)
        textout(sub, "XA", 96, 32 - yofs, col->text, -1);
    else
        putxnum(96, 32 - yofs, G.keys);
    putxnum(96, 40 - yofs, current_item(IT_BOMB));
    if (can_use_item(IT_SBOMB, 1)) {
        sb_overtile8(13, 88, 40, 1);
        putxnum(96, 40, current_item(IT_SBOMB));
    }

    if (G.timevalid && !G.cheat && zc_rule(Q, qr_TIME)) {
        const char *ts = time_str(G.time);
        textout(sub, ts, 240 - ((int)strlen(ts) << 3), 0, col->text, -1);
    }

    bool magic = zc_rule(Q, ZC_QR_ENABLEMAGIC);
    textout(sub, "-LIFE-", 184, magic ? 12 : 16, col->caption, -1);
    lifemeter(176, magic ? 36 : 40);
    magicmeter(176, 44);
    blueframe(120, 16, 3, 4);
    blueframe(144, 16, 3, 4);

    update_item(&G.bitem, G.bwpn);
    update_item(&G.aitem, G.awpn);
    if (G.bitem.id)
        draw_tile16(sub, G.bitem.tile, 124, 24, G.bitem.cs, 0, OVER);
    if (G.aitem.id)
        draw_tile16(sub, G.aitem.tile, 148, 24, G.aitem.cs, 0, OVER);

    textout(sub, "B", 128, 16, col->text, col->subscr_bg);
    textout(sub, "A", 152, 16, col->text, col->subscr_bg);
}

/* ── The active subscreen (subscr.cpp) ───────────────────────────────────── */

/* Where the triforce's pieces go: x, y, flip */
static const uint8_t tripiece[8 * 3] = {
    112, 112, 0, 128, 112, 1, 96, 128, 0, 144, 128, 1,
    112, 128, 2, 112, 128, 1, 128, 128, 3, 128, 128, 0
};
/* The plain level map's frame: its fringe, top and bottom */
static const uint8_t bmap[16 * 2] = {
    0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0,
    0, 3, 0, 0, 0, 3, 0, 0, 0, 0, 3, 0, 0, 0, 3, 0
};
static const int fringe[8] = { 6, 2, 4, 7, 6, 8, 7, 5 };
static const uint8_t bmaptiles[8 * 5] = {
    0, 1, 2, 3, 2, 3, 3, 4,
    20, 21, 22, 23, 22, 23, 23, 24,
    20, 21, 22, 23, 22, 23, 23, 24,
    20, 21, 22, 23, 22, 23, 23, 24,
    40, 41, 42, 43, 42, 43, 43, 44
};

static bool in_level(int type)
{
    return type == ZC_DM_DUNGEON || type == ZC_DM_CAVE;
}

/* The room he's in, on his map of the level (in a dungeon, with its doors) */
void markBmap(int dir)
{
    const ZcDMap *d = &Q->dmaps[G.dmap];
    int type = d->type & 127;
    if (type == ZC_DM_OVERWORLD || G.scr >= 128)
        return;
    int col = (G.scr & 15) - d->xoff;
    int di = ((G.dmap - 1) << 6) + ((G.scr >> 4) << 3) + col;
    if (type == ZC_DM_DUNGEON) {
        if (col < 0 || col > 7 || !(d->grid[G.scr >> 4] & (1 << (7 - col))))
            return;
    }
    if (di < 0 || di >= (int)sizeof G.bmaps)
        return;
    if (type == ZC_DM_DUNGEON) {
        int code = 0;
        for (int i = 3; i >= 0; i--)
            code = (code << 1) + (G.tmpscr0.door[i] & 1);
        G.bmaps[di] = (uint8_t)(code | 128);
    } else {
        G.bmaps[di] |= 128;
        if (dir >= 0)
            G.bmaps[di] |= (uint8_t)(1 << dir);
    }
}

/* Allegro's line(): both ends */
static void line(int x0, int y0, int x1, int y1, int c)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        rectfill(sub, x0, y0, x0, y0, c);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void puttriframe(void)
{
    const ZcColors *c = &Q->colors;
    if (c->triframe_tile) {
        draw_block(80, 104, c->triframe_tile, c->triframe_cset, 6, 3);
    } else {
        int cs = c->triframe_color;
        line(127, 104, 81, 150, cs);
        line(128, 104, 174, 150, cs);
        rectfill(sub, 80, 151, 175, 151, cs);
        line(127, 111, 95, 143, cs);
        line(128, 111, 160, 143, cs);
        rectfill(sub, 95, 144, 160, 144, cs);
    }
    for (int i = 0; i < 8; i++) {
        int lvl = i + 1;
        if (zc_rule(Q, qr_4TRI) && lvl > 4)
            lvl -= 4;
        if (!(G.lvlitems[lvl] & LI_TRIFORCE))
            continue;
        int tp = 0;
        while (tp < 8 && Q->triforce[tp] != i + 1)
            tp++;
        if (tp == 8)            /* (ZC reads past the table) */
            continue;
        draw_tile16(sub, c->triforce_tile, tripiece[tp * 3], tripiece[tp * 3 + 1],
                    c->triforce_cset, tripiece[tp * 3 + 2], OVER);
    }
}

/* The level's map: its picture, the rooms he's been in, where he is */
static void putBmap(void)
{
    const ZcColors *c = &Q->colors;
    const ZcDMap *d = &Q->dmaps[G.dmap];
    bool map = (G.lvlitems[G.level & 255] & LI_MAP) != 0;
    int maptile = d->largemap_tile[map], mapcset = d->largemap_cset[map];
    int si = 0;
    if (maptile) {
        draw_block(96, 88, maptile, mapcset, 9, 5);
    } else if (c->dungeon_map_tile) {
        for (int y = 0; y < 5; y++)
            for (int x = 0; x < 8; x++, si++)
                draw_tile16(sub, c->dungeon_map_tile + bmaptiles[si], 96 + (x << 4), 88 + (y << 4),
                            c->dungeon_map_cset, 0, OVER);
    } else {
        rectfill(sub, 96, 88, 223, 167, c->bmap_bg);
        for (int y = 88; y <= 88 + 72; y += 72)
            for (int x = 96; x < 96 + 128; x += 8, si++) {
                if (!bmap[si])
                    continue;
                rectfill(sub, x, y, x + 7, y + 7, c->subscr_bg);
                for (int px = 0; px < 8; px++)
                    for (int py = 8 - fringe[px]; py < 8; py++) {
                        int yy = bmap[si] == 3 ? 7 - py : py;   /* (draw_sprite_v_flip) */
                        rectfill(sub, x + px, y + yy, x + px, y + yy, c->bmap_bg);
                    }
            }
    }
    int fg = c->bmap_fg, ox = maptile ? 8 : 0;
    if (G.dmap >= 1) {
        si = (G.dmap - 1) << 6;
        for (int y = 96; y < 160; y += 8)
            for (int x = 128 + ox; x < 192 + ox; x += 8, si++) {
                uint8_t m = G.bmaps[si];
                if (!m)
                    continue;
                rectfill(sub, x + 1, y + 1, x + 6, y + 6, fg);
                if (m & 1) rectfill(sub, x + 3, y, x + 4, y, fg);
                if (m & 2) rectfill(sub, x + 3, y + 7, x + 4, y + 7, fg);
                if (m & 4) rectfill(sub, x, y + 3, x, y + 4, fg);
                if (m & 8) rectfill(sub, x + 7, y + 3, x + 7, y + 4, fg);
            }
    }
    for (int p = 0; p < G.np_players; p++) {        /* netplay: the others' */
        const ZcGame *o = zc_np_peer(p);
        if (o && o->dmap == G.dmap && o->scr < 128)
            putdot((((o->homescr & 15) - d->xoff) << 3) + 130 + ox, ((o->homescr & 0xF0) >> 1) + 99,
                   NP_COLOR(p));
    }
    if (G.scr < 128)
        putdot((((G.homescr & 15) - d->xoff) << 3) + 130 + ox, ((G.homescr & 0xF0) >> 1) + 99,
               c->link_dot);
}

static void add_sitem(int x, int y, int id)
{
    if (G.nsitems >= (int)(sizeof G.sitems / sizeof G.sitems[0]))
        return;
    sitem_init(&G.sitems[G.nsitems].it, id);
    G.sitems[G.nsitems].x = x;
    G.sitems[G.nsitems].y = y;
    G.nsitems++;
}

/* The subscreen's items: what he has, where the subscreen style has them
 * (load_Sitems) */
void load_sitems(void)
{
    int style = Q->init.subscreen;
    int ofs = 0, y = 0, x[6] = { 0 }, c;
    G.nsitems = 0;
    G.sel.id = 0;
    switch (style) {
    case 0:
        y = 24;
        x[0] = 128; x[1] = 148; x[2] = 160; x[3] = 176; x[4] = 192; x[5] = 204;
        if (G.BSZ)
            x[1] = 146;
        break;
    case 1:
    case 2:
        ofs = 108;
        y = 48;
        for (int i = 0; i < 6; i++)
            x[i] = (i << 4) + (style == 1 ? 128 : 122);
        break;
    }
    if (current_item(IT_RAFT) >= 1) add_sitem(x[0] - ofs, y, I_RAFT);
    if (current_item(IT_BOOK) >= 1) add_sitem(x[1] - ofs, y, I_BOOK);
    if ((c = current_item(IT_RING)))
        add_sitem(x[2] - ofs, y, c >= 3 ? I_GRING : c - 1 + I_BRING);
    if (current_item(IT_LADDER) >= 1) add_sitem(x[3] - ofs, y, I_LADDER);
    if (current_item(IT_MAGICKEY) >= 1) add_sitem(x[4] - ofs, y, I_MKEY);
    if (current_item(IT_BRACELET) >= 2) add_sitem(x[5] - ofs, y, I_L2BRACELET);
    else if (current_item(IT_BRACELET) >= 1) add_sitem(x[5] - ofs, y, I_BRACELET);

    if (style > 0) {
        y = 64;
        if (current_item(IT_SHIELD) >= 3) add_sitem(x[0] - ofs, y, I_MSHIELD);
        else if (current_item(IT_SHIELD) >= 2) add_sitem(x[0] - ofs, y, I_SHIELD);
        if ((c = current_item(IT_WALLET))) add_sitem(x[1] - ofs, y, I_WALLET500 - 1 + c);
        if (current_item(IT_AMULET) >= 2) add_sitem(x[2] - ofs, y, I_L2AMULET);
        else if (current_item(IT_AMULET) >= 1) add_sitem(x[2] - ofs, y, I_AMULET);
        if (current_item(IT_FLIPPERS) >= 1) add_sitem(x[3] - ofs, y, I_FLIPPERS);
        if (current_item(IT_BOOTS) >= 1) add_sitem(x[4] - ofs, y, I_BOOTS);
        if (Q->colors.hcpieces_tile && G.nsitems < (int)(sizeof G.sitems / sizeof G.sitems[0])) {
            ZcSubItem *it = &G.sitems[G.nsitems].it;     /* (an item of no kind: the picture) */
            memset(it, 0, sizeof *it);
            it->id = -1;
            it->tile = Q->colors.hcpieces_tile + (G.hcpieces < 0 ? 0 : G.hcpieces > 3 ? 3 : G.hcpieces);
            it->cs = Q->colors.hcpieces_cset;
            G.sitems[G.nsitems].x = x[5] - ofs;
            G.sitems[G.nsitems].y = y;
            G.nsitems++;
        }
    }

    /* the B items */
    ofs = style == 0 ? 0 : style == 1 ? 16 : -2;
    y = style == 0 ? 48 : 32;
    if ((c = current_item(IT_BRANG)))
        add_sitem(128 + ofs, y, c < 3 ? c - 1 + I_BRANG : I_FBRANG);
    if (current_item(IT_BOMB)) add_sitem(152 + ofs, y, I_BOMBS);
    if ((c = current_item(IT_ARROW)))
        add_sitem(172 + ofs, y, c < 3 ? c - 1 + I_ARROW : I_GARROW);
    if ((c = current_item(IT_BOW)))
        add_sitem(180 + ofs, y, c == 2 ? I_BOW2 : I_BOW);
    if ((c = current_item(IT_CANDLE)))
        add_sitem(200 + ofs, y, c - 1 + I_BCANDLE);
    y = style == 0 ? 64 : 48;
    if (current_item(IT_WHISTLE)) add_sitem(128 + ofs, y, I_WHISTLE);
    if (current_item(IT_BAIT)) add_sitem(152 + ofs, y, I_BAIT);
    if ((c = current_item(IT_POTION))) add_sitem(176 + ofs, y, c - 1 + I_BPOTION);
    else if (current_item(IT_LETTER)) add_sitem(176 + ofs, y, I_LETTER);
    if (current_item(IT_WAND)) add_sitem(200 + ofs, y, I_WAND);
    if (style == 1 || style == 2) {
        y = 64;
        if (current_item(IT_HOOKSHOT)) add_sitem(128 + ofs, y, I_HOOKSHOT);
        if (current_item(IT_SBOMB)) add_sitem(152 + ofs, y, I_SBOMB);
        if (current_item(IT_LENS)) add_sitem(176 + ofs, y, I_LENS);
        if (current_item(IT_HAMMER)) add_sitem(200 + ofs, y, I_HAMMER);
        if (style == 2) {
            if (current_item(IT_DINSFIRE)) add_sitem(224 + ofs, y - 32, I_DINSFIRE);
            if (current_item(IT_FARORESWIND)) add_sitem(224 + ofs, y - 16, I_FARORESWIND);
            if (current_item(IT_NAYRUSLOVE)) add_sitem(224 + ofs, y, I_NAYRUSLOVE);
        }
    }

    /* the level's map, compass (and boss key) */
    if (in_level(Q->dmaps[G.dmap].type & 127)) {
        uint8_t li = G.lvlitems[G.level & 255];
        if (style < 2) {
            if (li & LI_MAP) add_sitem(44, 112, I_MAP);
            if (li & LI_COMPASS) add_sitem(44, 152, I_COMPASS);
        } else if (style == 2) {
            if (li & LI_MAP) add_sitem(24, 112, I_MAP);
            if (li & LI_COMPASS) add_sitem(44, 112, I_COMPASS);
            if (li & LI_BOSSKEY) add_sitem(64, 112, I_BOSSKEY);
        }
    }
}

/* The top of it: what doesn't move (put_topsubscr) */
static void put_topsubscr(const ZcBmp *b)
{
    sub = b;
    const ZcColors *c = &Q->colors;
    int type = Q->dmaps[G.dmap].type & 127;
    rectfill(sub, 0, 0, 255, 173, c->subscr_bg);
    switch (Q->init.subscreen) {
    case 0:
        blueframe(56, 40, 4, 4);
        textout(sub, "INVENTORY", 32, 24, c->caption, -1);
        textout(sub, "USE B BUTTON", 16, 72, c->text, -1);
        textout(sub, "FOR THIS", 32, 80, c->text, -1);
        break;
    case 1:
        textout(sub, "INVENTORY", 32, 24, c->caption, -1);
        blueframe(12, 40, 14, 6);
        break;
    case 2:
        textout(sub, "INVENTORY", 26, 24, c->caption, -1);
        blueframe(6, 40, 14, 6);
        break;
    }
    if (type == ZC_DM_OVERWORLD || type == ZC_DM_BSOVERWORLD) {
        textout(sub, "TRIFORCE", 96, 160, c->caption, -1);
        puttriframe();
    } else {
        if (Q->init.subscreen < 2) {
            textout(sub, "MAP", 40, 96, c->caption, -1);
            textout(sub, "COMPASS", 24, 136, c->caption, -1);
        }
        putBmap();
    }
    switch (Q->init.subscreen) {
    case 0: blueframe(120, 40, 13, 6); break;
    case 1: blueframe(136, 24, 13, 8); break;
    case 2:
        if (in_level(type))
            blueframe(16, 104, 9, 4);
        blueframe(118, 24, 16, 8);
        break;
    }
}

/* A frame of dosubscr's: the subscreen y lines into its scroll (174: shut,
 * 0 - or 6 with COOLSCROLL - open) over the playfield as it was; the
 * cool scroll slides over it, the other pushes it down.  Its items move
 * on a frame (update_topsubscr), and the cursor's drawn on the B item. */
void draw_active_subscr(int y, bool cool, bool cursor)
{
    /* the picture: the top (174 lines), the passive subscreen (56), the
     * playfield (168), as scrollbuf has them */
    static uint8_t v[ZC210_W * 398];
    const ZcBmp top = { v, ZC210_W, 0, 0, ZC210_W, 174 };
    const ZcBmp pas = { v + 174 * ZC210_W, ZC210_W, 0, 0, ZC210_W, 56 };
    put_topsubscr(&top);
    putsubscr_to(&pas);
    memcpy(v + 230 * ZC210_W, G.subpf, sizeof G.subpf);
    if (y < 0)
        y = 0;
    if (y > 174)
        y = 174;
    if (!cool) {
        memcpy(framebuf, v + y * ZC210_W, (size_t)ZC210_W * 224);
    } else {
        memcpy(framebuf + 56 * ZC210_W, G.subpf, sizeof G.subpf);
        int rows = 230 - y < 224 ? 230 - y : 224;
        memcpy(framebuf, v + y * ZC210_W, (size_t)ZC210_W * (size_t)rows);
    }

    if (Q->init.subscreen == 0 && G.bitem.id)
        draw_tile16(&fb_bmp, G.bitem.tile, 64, 48 - y, G.bitem.cs, 0, OVER);
    for (int i = 0; i < G.nsitems; i++)
        sitem_animate(&G.sitems[i].it);
    for (int i = G.nsitems - 1; i >= 0; i--)
        draw_tile16(&fb_bmp, G.sitems[i].it.tile, G.sitems[i].x, G.sitems[i].y - y,
                    G.sitems[i].it.cs, 0, OVER);
    if (!cursor)
        return;
    if (G.sel.id != I_SELECT)
        sitem_init(&G.sel, I_SELECT);
    sitem_animate(&G.sel);
    int sx, sy;
    switch (Q->init.subscreen) {
    case 0: sx = (G.bpos % 4) * 24 + 128; sy = (G.bpos / 4) * 16 + 48 - y; break;
    case 1: sx = (G.bpos % 4) * 24 + 144; sy = (G.bpos / 4) * 16 + 32 - y; break;
    case 2: sx = (G.bpos % 5) * 24 + 126; sy = (G.bpos / 5) * 16 + 32 - y; break;
    default: return;
    }
    draw_tile16(&fb_bmp, G.sel.tile, sx, sy, G.sel.cs, 0, OVER);
}
