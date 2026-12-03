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

static void lifemeter(int x, int y)
{
    for (int i = 0; i < G.maxlife; i += HP_PER_HEART) {
        int tile = 0;
        if (i + HP_PER_HEART / 2 >= G.life)
            tile = 1;
        if (i >= G.life)
            tile = 4;
        sb_overtile8(tile, x, y, 1);
        x += 8;
        if (((i >> 4) & 7) == 7) {
            x -= 64;
            y -= 8;
        }
    }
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

/* A subscreen item: new when it changes, then animating (item, animate) */
static void update_item(ZcSubItem *it, int id)
{
    if (it->id != id) {
        memset(it, 0, sizeof *it);
        if (id > 0 && id < I_MAX) {
            it->id = id;
            it->tile = Q->items[id].tile;
            it->cs = Q->items[id].csets & 15;
        }
    }
    if (!it->id)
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

void putsubscr(void)
{
    static const ZcBmp b = { framebuf, ZC210_W, 0, 0, ZC210_W, ZC210_PLAYFIELD_Y };
    sub = &b;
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

    if (col->link_dot != 255) {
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
