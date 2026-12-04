/*
 * Zelda Classic 2.10: Link, the rest of him (link.cpp in
 * reference/zc210-libretro): his tiles, drawing, sword/wand/hammer, being
 * hit, the B items, walking (movelink, walkflag), pushing blocks and
 * locks, the items he picks up and what they do, refilling; and from
 * zelda.cpp the magic being cast and the hookshot's chain.
 *
 * LinkClass's methods are link_foo (Link is G.link, his sprite, and G.L,
 * LinkClass's own); its free functions keep their names.  zc210_game.c
 * has the rest (animate, the specials, warps, scrolling ...).
 */
#include "zc210_int.h"
#include <math.h>
#include <string.h>

#define SCREENGRID        G.screengrid
#define LENS_HINT_ITEM    G.lens_hint_item
#define CAST_TEMPX        G.cast_tempx
#define CAST_TEMPY        G.cast_tempy
#define BEAM_HEARTS(i)    (Q->init.beam_hearts[i])
#define BEAM_PERCENT      (Q->init.beam_percent)
#define BEAM_POWER(i)     (Q->init.beam_power[i])
#define HOOKSHOT_LINKS    (Q->init.hookshot_links)

#define ZC_PI 3.14159265358979323846

static const uint8_t lsteps[8] = { 1, 1, 2, 1, 1, 2, 1, 1 };

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* int(x), int(y): Link's position, rounded (int(x + n) is ix() + n) */
static inline int ix(void) { return fx_toi(G.link.x); }
static inline int iy(void) { return fx_toi(G.link.y); }

/* ZC's buttons (zc_sys.cpp; drunk() is always false in 2.10) */
static bool DrunkUp(void)    { return btn(ZC210_UP); }
static bool DrunkDown(void)  { return btn(ZC210_DOWN); }
static bool DrunkLeft(void)  { return btn(ZC210_LEFT); }
static bool DrunkRight(void) { return btn(ZC210_RIGHT); }
static bool DrunkcBbtn(void) { return btn(ZC210_B); }
static bool DrunkrAbtn(void) { return rbtn(ZC210_A); }
static bool DrunkrBbtn(void) { return rbtn(ZC210_B); }

/* tmpscr[0] or tmpscr[1] */
static ZcScreen *tscr(int i) { return i ? &G.tmpscr1 : tmpscr; }

/* maps.cpp's MAPDATA2: a layer's combo (tmpscr2[layer]) */
static int l2_mapdata2(int layer, int x, int y)
{
    int combo = (y & 0xF0) + (x >> 4);
    if (combo > 175 || combo < 0)
        return 0;
    if (G.layer[layer].valid == 0)
        return 0;
    return G.layer[layer].data[combo];
}

/* tiles.cpp */
static int rotate_value(int flip)
{
    static const int rotate_table[8] = { 4, 6, 5, 7, 3, 1, 2, 0 };
    return rotate_table[flip & 7];
}

/* create_sub_bitmap(dest, x, y, w, h): the same pixels, clipped to it
 * (drawing on it at sx, sy is drawing on dest at sx + x, sy + y) */
static ZcBmp sub_bmp(const ZcBmp *b, int x, int y, int w, int h)
{
    ZcBmp s = *b;
    if (s.cx0 < x) s.cx0 = x;
    if (s.cy0 < y) s.cy0 = y;
    if (s.cx1 > x + w) s.cx1 = x + w;
    if (s.cy1 > y + h) s.cy1 = y + h;
    return s;
}

/* sword level - 1, as an index (ZC reads before the arrays with no sword) */
static int sword_idx(void)
{
    int s = current_item(itype_sword) - 1;
    return s < 0 ? 0 : s;
}

/* Lwpns.add(new weapon(...)), and what Lwpns.spr(Lwpns.Count() - 1) is then */
static ZcSprite *add_weapon(ZcList *l, zfix x, zfix y, int id, int type, int power, int dir)
{
    ZcSprite *w = spr_new();
    wpn_init(w, x, y, id, type, power, dir);
    list_add(l, w);
    return list_spr(l, list_count(l) - 1);
}

static void add_item(zfix x, zfix y, int id, int pickup, int clk)
{
    ZcSprite *s = spr_new();
    item_init(s, x, y, id, pickup, clk);
    list_add(&G.items_list, s);
}

static ZcSprite *add_decoration(int cls, zfix x, zfix y, int id, int clk)
{
    ZcSprite *d = spr_new();
    dec_init(d, cls, x, y, id, clk);
    list_add(&G.decorations, d);
    return list_spr(&G.decorations, list_count(&G.decorations) - 1);
}

/* items.del(j): with item::~item (list_del doesn't destroy) */
static void items_del(int j)
{
    list_del(&G.items_list, j);      /* (its spr_free runs item::~item) */
}

/* after items.del(j): the weapons dragging items */
static void fix_dragging(int j)
{
    for (int i = 0; i < list_count(&G.Lwpns); i++) {
        ZcSprite *w = list_spr(&G.Lwpns, i);
        if (w->dragging == j)
            w->dragging = -1;
        else if (w->dragging > j)
            w->dragging -= 1;
    }
}

/* ── Link's tiles ────────────────────────────────────────────────────────── */

enum { spr_tile, spr_flip };
enum { spr_standhold, spr_swimhold };
enum { spr_hold1, spr_hold2 };

/* set up from the quest by setuplinktiles */
static int swimspr, slashspr, linkspr;
static int walkspr[4][2], stabspr[4][2], slashspr2[4][2], swimspr2[4][2];
static int divespr[4][2], poundspr[4][2];
static int castingspr;
static int holdspr[2][2];

void linktile(int *tile, int *flip, int state, int dir, int style)
{
    (void)style;
    switch (state) {
    case ls_swim:
        *tile = swimspr2[dir][spr_tile];
        *flip = swimspr2[dir][spr_flip];
        break;
    case ls_dive:
        *tile = divespr[dir][spr_tile];
        *flip = divespr[dir][spr_flip];
        break;
    case ls_slash:
        *tile = slashspr2[dir][spr_tile];
        *flip = slashspr2[dir][spr_flip];
        break;
    case ls_walk:
        *tile = walkspr[dir][spr_tile];
        *flip = walkspr[dir][spr_flip];
        break;
    case ls_stab:
        *tile = stabspr[dir][spr_tile];
        *flip = stabspr[dir][spr_flip];
        break;
    case ls_pound:
        *tile = poundspr[dir][spr_tile];
        *flip = poundspr[dir][spr_flip];
        break;
    case ls_cast:
        *tile = castingspr;
        *flip = 0;
        break;
    case ls_hold1:
        *tile = holdspr[spr_standhold][spr_hold1];
        *flip = 0;
        break;
    case ls_hold2:
        *tile = holdspr[spr_standhold][spr_hold2];
        *flip = 0;
        break;
    case ls_swimhold1:
        *tile = holdspr[spr_swimhold][spr_hold1];
        *flip = 0;
        break;
    case ls_swimhold2:
        *tile = holdspr[spr_swimhold][spr_hold2];
        *flip = 0;
        break;
    default:
        *tile = 0;
        *flip = 0;
        break;
    }
}

static void set4(int t[4][2], int u, int uf, int d, int df, int l, int lf, int r, int rf)
{
    t[UP][spr_tile] = u;    t[UP][spr_flip] = uf;
    t[DOWN][spr_tile] = d;  t[DOWN][spr_flip] = df;
    t[LEFT][spr_tile] = l;  t[LEFT][spr_flip] = lf;
    t[RIGHT][spr_tile] = r; t[RIGHT][spr_flip] = rf;
}

void setuplinktiles(int style)
{
    swimspr = Q->weapons[iwSwim].tile;
    slashspr = Q->weapons[iwLinkSlash].tile;
    linkspr = 4;
    switch (style) {
    case 0:                                 /* normal */
        set4(walkspr, linkspr + 20, 0, linkspr + 18, 0, linkspr + 16, 1, linkspr + 16, 0);
        set4(stabspr, linkspr + 23, 0, linkspr + 22, 0, linkspr + 21, 1, linkspr + 21, 0);
        set4(slashspr2, slashspr, 0, slashspr + 1, 0, slashspr + 2, 0, slashspr + 3, 0);
        set4(swimspr2, swimspr + 4, 0, swimspr + 2, 0, swimspr, 1, swimspr, 0);
        set4(divespr, swimspr + 8, 0, swimspr + 8, 0, swimspr + 8, 0, swimspr + 8, 0);
        set4(poundspr, linkspr + 3, 0, linkspr + 2, 0, linkspr + 1, 1, linkspr + 1, 0);
        castingspr = linkspr;
        holdspr[spr_standhold][spr_hold1] = linkspr + 30;
        holdspr[spr_standhold][spr_hold2] = linkspr + 25;
        holdspr[spr_swimhold][spr_hold1] = swimspr + 7;
        holdspr[spr_swimhold][spr_hold2] = swimspr + 6;
        break;
    case 1:                                 /* BS */
        set4(walkspr, linkspr + 24, 0, linkspr + 19, 0, linkspr + 16, 1, linkspr + 16, 0);
        set4(stabspr, linkspr + 27, 0, linkspr + 23, 0, linkspr + 22, 1, linkspr + 22, 0);
        set4(slashspr2, slashspr, 0, slashspr + 1, 0, slashspr + 2, 0, slashspr + 3, 0);
        set4(swimspr2, swimspr + 6, 0, swimspr + 3, 0, swimspr, 1, swimspr, 0);
        set4(divespr, swimspr + 11, 0, swimspr + 11, 0, swimspr + 11, 0, swimspr + 11, 0);
        set4(poundspr, linkspr + 3, 0, linkspr + 2, 0, linkspr + 1, 1, linkspr + 1, 0);
        castingspr = linkspr;
        holdspr[spr_standhold][spr_hold1] = linkspr + 29;
        holdspr[spr_standhold][spr_hold2] = linkspr + 28;
        holdspr[spr_swimhold][spr_hold1] = swimspr + 10;
        holdspr[spr_swimhold][spr_hold2] = swimspr + 9;
        break;
    default:
        break;
    }
}

/* ── LinkClass's little ones ─────────────────────────────────────────────── */

int link_DrunkClock(void)
{
    return G.L.drunkclk;
}

/* called by ALLOFF() */
void link_resetflags(bool all)
{
    G.L.refilling = G.L.inlikelike = G.L.inwallm = false;
    G.L.blowcnt = G.L.whirlwind = G.L.hclk = G.L.fairyclk = G.L.didstuff = 0;
    if (G.L.swordclk > 0 || all)
        G.L.swordclk = 0;
    if (G.L.itemclk > 0 || all)
        G.L.itemclk = 0;
    if (all)
        G.L.NayrusLoveShieldClk = 0;
    G.L.hopclk = 0;
    G.L.attackclk = 0;
    G.L.diveclk = 0;
    G.L.action = LA_NONE;
    G.L.conveyor_flags = 0;
}

/* (netplay: every Link on the screen - a message is for them all) */
void LinkFreeze(void)
{
    int n = zc_nlinks(), cur = zc_link_cur();
    for (int i = 0; i < n; i++) {
        zc_link_load(i);
        G.L.action = LA_FREEZE;
    }
    zc_link_load(cur);
}

void LinkUnfreeze(void)
{
    int n = zc_nlinks(), cur = zc_link_cur();
    for (int i = 0; i < n; i++) {
        zc_link_load(i);
        if (G.L.action == LA_FREEZE)
            G.L.action = LA_NONE;
    }
    zc_link_load(cur);
}

void link_draw_all(const ZcBmp *b)
{
    int n = zc_nlinks(), cur = zc_link_cur();
    if (n <= 1) {
        link_draw(b);
        return;
    }
    for (int i = 0; i < n; i++)
        if (i != cur) {
            zc_link_load(i);
            link_draw(b);
        }
    zc_link_load(cur);
    link_draw(b);
}

void link_draw_under_all(const ZcBmp *b)
{
    int n = zc_nlinks(), cur = zc_link_cur();
    if (n <= 1) {
        link_draw_under(b);
        return;
    }
    for (int i = 0; i < n; i++) {
        zc_link_load(i);
        link_draw_under(b);
    }
    zc_link_load(cur);
}

void LinkBeatLikeLike(void)
{
    G.L.inlikelike = false;
}

zfix LinkX(void) { return G.link.x; }
zfix LinkY(void) { return G.link.y; }
zfix link_getXOfs(void) { return G.link.xofs; }
zfix link_getYOfs(void) { return G.link.yofs; }
void link_setXOfs(int newxofs) { G.link.xofs = FX(newxofs); }
void link_setYOfs(int newyofs) { G.link.yofs = FX(newyofs); }
int  link_getHXOfs(void) { return G.link.hxofs; }
int  link_getHYOfs(void) { return G.link.hyofs; }
int  link_getHXSz(void) { return G.link.hxsz; }
int  link_getHYSz(void) { return G.link.hysz; }
zfix link_getClimbCoverX(void) { return G.L.climb_cover_x; }
zfix link_getClimbCoverY(void) { return G.L.climb_cover_y; }
void LinkSetX(int new_x) { G.link.x = FX(new_x); }
void LinkSetY(int new_y) { G.link.y = FX(new_y); }
void link_setClimbCoverX(int new_x) { G.L.climb_cover_x = FX(new_x); }
void link_setClimbCoverY(int new_y) { G.L.climb_cover_y = FX(new_y); }
int  LinkLStep(void) { return G.L.lstep; }

zfix LinkModifiedX(void)
{
    zfix tempx = G.link.x;
    if (G.screenscrolling && G.link.dir == LEFT)
        tempx = tempx + FX(256);
    return tempx;
}

zfix LinkModifiedY(void)
{
    zfix tempy = G.link.y;
    if (G.screenscrolling && G.link.dir == UP)
        tempy = tempy + FX(176);
    return tempy;
}

int  LinkDir(void) { return G.link.dir; }
int  link_getClk(void) { return G.link.clk; }
int  link_getPushing(void) { return G.L.pushing; }

void link_Catch(void)
{
    if (!G.L.inwallm && (G.L.action == LA_NONE || G.L.action == LA_WALKING)) {
        G.L.action = LA_ATTACKING;
        G.L.attackclk = 0;
        G.L.attack = wCatching;
    }
}

void CatchBrang(void) { link_Catch(); }
bool getClock(void) { return G.L.superman; }
void setClock(bool state) { G.L.superman = state; }
int  LinkAction(void) { return G.L.action; }

bool link_isDiving(void)
{
    return G.L.diveclk > 30;
}

bool link_isSwimming(void)
{
    return G.L.action == LA_SWIMMING || G.L.action == LA_SWIMHIT ||
           G.L.action == LA_SWIMHOLD1 || G.L.action == LA_SWIMHOLD2 ||
           (G.L.hopclk & 0xFF) == 0xFF;
}

bool LinkIsSwimming(void) { return link_isSwimming(); }

void link_setDontDraw(bool new_dontdraw) { G.L.dontdraw = new_dontdraw; }
void link_setHClk(int newhclk) { G.L.hclk = newhclk; }
int  LinkHClk(void) { return G.L.hclk; }

void link_init(void)
{
    G.hookshot_used = false;
    G.hookshot_frozen = false;
    G.link.dir = UP;
    G.link.x = FX(tmpscr->warparrivalx);
    G.link.y = FX(tmpscr->warparrivaly);
    if (G.link.x == FX(0))
        G.link.dir = RIGHT;
    if (G.link.x == FX(240))
        G.link.dir = LEFT;
    if (G.link.y == FX(0))
        G.link.dir = DOWN;
    if (G.link.y == FX(160))
        G.link.dir = UP;
    G.L.lstep = 0;
    G.L.skipstep = 0;
    G.L.autostep = false;
    G.L.attackclk = G.L.holdclk = 0;
    G.L.attack = wNone;
    G.L.action = LA_NONE;
    G.link.xofs = 0;
    G.link.yofs = FX(56);
    G.link.cs = 6;
    G.L.pushing = G.L.fairyclk = 0;
    G.link.id = 0;
    G.L.inlikelike = G.L.superman = G.L.inwallm = false;
    G.L.blowcnt = G.L.whirlwind = 0;
    G.L.hopclk = G.L.diveclk = 0;
    G.L.conveyor_flags = 0;
    G.L.drunkclk = 0;
}

/* ── Drawing ────────────────────────────────────────────────────────────── */

void link_draw_under(const ZcBmp *b)
{
    const ZcItemData *raft = &Q->items[iRaft], *ladder = &Q->items[iLadder];
    if (G.L.action == LA_RAFTING) {
        if ((G.link.dir == LEFT || G.link.dir == RIGHT) && zc_rule(Q, qr_RLFIX))
            overtile16(b, raft->tile, ix(), fx_toi(G.link.y + FX(60)), raft->csets & 15,
                       rotate_value((raft->misc >> 2) & 3) ^ 3);
        else
            overtile16(b, raft->tile, ix(), fx_toi(G.link.y + FX(60)), raft->csets & 15,
                       (raft->misc >> 2) & 3);
    }
    if (G.L.ladderx + G.L.laddery) {
        if (G.L.ladderdir >= LEFT && zc_rule(Q, qr_RLFIX))
            /* (the raft's flip: ZC's) */
            overtile16(b, ladder->tile, G.L.ladderx, G.L.laddery + 56, ladder->csets & 15,
                       rotate_value((raft->misc >> 2) & 3) ^ 3);
        else
            overtile16(b, ladder->tile, G.L.ladderx, G.L.laddery + 56, ladder->csets & 15,
                       (ladder->misc >> 2) & 3);
    }
}

/* Link's yofs: 54 in a dungeon's rooms (unless the quest fixes that) */
static int link_yofs(void)
{
    return (!G.BSZ && is_dungeon() && G.scr < 128 && !zc_rule(Q, qr_LINKDUNGEONPOSFIX)) ? 54 : 56;
}

/* a weapon he holds: on the playfield, or in a dungeon's rooms within the
 * walls (a sub-bitmap at 16, 72) */
static void put_held(const ZcBmp *b, int t, int wx, int wy, int cs, int f)
{
    int sx = ix() + wx;
    int sy = fx_toi(G.link.y + G.link.yofs) + wy;
    if (is_dungeon() && G.scr < 128) {
        ZcBmp sub = sub_bmp(b, 16, 72, 224, 144);
        overtile16(&sub, t, sx, sy, cs, f);
    } else {
        overtile16(b, t, sx, sy, cs, f);
    }
}

void link_draw(const ZcBmp *b)
{
    ZcSprite *lk = &G.link;
    int style = Q->init.linkwalkstyle;

    if (tmpscr->flags3 & fINVISLINK)
        return;

    if (G.L.action == LA_DYING) {
        if (!G.L.dontdraw)
            spr_draw(lk, b);
        return;
    } else if (G.L.dontdraw) {
        return;
    }

    bool useltm = zc_rule(Q, qr_FULLLTM);

    lk->yofs = FX(link_yofs());
    if (G.L.action != LA_DYING) {
        lk->cs = 6;
        if (!zc_rule(Q, qr_LINKFLICKER)) {
            if (G.L.superman)
                lk->cs += ((~G.frame) >> 1) & 3;
            else if (G.L.hclk && G.L.NayrusLoveShieldClk <= 0)
                lk->cs += (G.L.hclk >> 1) & 3;
        }
    }

    if (G.L.attackclk || G.L.action == LA_ATTACKING) {
        int attack = G.L.attack, attackclk = G.L.attackclk;
        if (attackclk > 4) {
            if (attack == wSword || attack == wWand) {
                int wy = 1, wx = 1;
                int f = 0, t, cs;

                if (attack == wWand) {
                    t = Q->weapons[wWAND].tile;
                    cs = Q->weapons[wWAND].csets & 15;
                } else {
                    t = Q->weapons[sword_idx()].tile;
                    cs = Q->weapons[sword_idx()].csets & 15;
                }

                switch (lk->dir) {
                case UP:
                    wx = -1;
                    wy = -12;
                    if (!G.canslash || attack != wSword) {
                        if (attackclk == 13) wy += 4;
                        if (attackclk == 14) wy += 8;
                    }
                    break;
                case DOWN:
                    f = zc_rule(Q, qr_SWORDWANDFLIPFIX) ? 3 : 2;
                    wy = 11;
                    if (!G.canslash || attack != wSword) {
                        if (attackclk == 13) wy -= 4;
                        if (attackclk == 14) wy -= 8;
                    }
                    break;
                case LEFT:
                    f = 1;
                    wx = -11;
                    ++t;
                    if (!G.canslash || attack != wSword) {
                        if (attackclk == 13) wx += 4;
                        if (attackclk == 14) wx += 8;
                    }
                    break;
                case RIGHT:
                    wx = 11;
                    ++t;
                    if (!G.canslash || attack != wSword) {
                        if (attackclk == 13) wx -= 4;
                        if (attackclk == 14) wx -= 8;
                    }
                    break;
                }

                if (G.canslash && attack == wSword && attackclk < 11) {
                    const ZcItemData *slash = &Q->weapons[wSWORDSLASH + sword_idx()];
                    switch (lk->dir) {
                    case UP:
                        wx = 8;
                        wy = 0;
                        ++t;
                        f = 0;                      /* starts pointing right */
                        if (attackclk >= 8) {
                            wy -= 8;
                            t = slash->tile;
                            cs = slash->csets & 15;
                            f = 0;
                        }
                        break;
                    case DOWN:
                        wx = -8;
                        wy = 0;
                        ++t;
                        f = 1;                      /* starts pointing left */
                        if (attackclk >= 8) {
                            wy += 8;
                            t = slash->tile;
                            cs = slash->csets & 15;
                            ++t;
                            f = 0;
                        }
                        break;
                    case LEFT:
                        wx = 0;
                        wy = -8;
                        --t;
                        f = 0;                      /* starts pointing up */
                        if (attackclk >= 8) {
                            wx -= 8;
                            t = slash->tile;
                            cs = slash->csets & 15;
                            t += 2;
                            f = 0;
                        }
                        break;
                    case RIGHT:
                        wx = 0;
                        wy = -8;
                        --t;
                        f = 1;                      /* starts pointing up */
                        if (attackclk >= 8) {
                            wx += 8;
                            t = slash->tile;
                            cs = slash->csets & 15;
                            t += 3;
                            f = 0;
                        }
                        break;
                    }
                }

                if (G.BSZ || (is_dungeon() && G.scr < 128 && !zc_rule(Q, qr_LINKDUNGEONPOSFIX)))
                    wy += 2;
                put_held(b, t, wx, wy, cs, f);
            }
        }

        if (attackclk < 7 || ((attack == wSword || attack == wWand) && attackclk < 13) ||
            (attack == wHammer && attackclk <= 30)) {
            linktile(&lk->tile, &lk->flip, ls_stab, lk->dir, style);
            if (G.canslash && attack == wSword && attackclk < 7)
                linktile(&lk->tile, &lk->flip, ls_slash, lk->dir, style);
            if (attack == wHammer && attackclk < 13)
                linktile(&lk->tile, &lk->flip, ls_pound, lk->dir, style);
            link_masked_draw(b);
            if (attack != wHammer)
                return;
        }

        if (attack == wHammer) {
            int wy = 1, wx = 1;
            int f = 0;
            int t = Q->weapons[wHammer].tile;
            int cs = Q->weapons[wHammer].csets & 15;

            switch (lk->dir) {
            case UP:
                wx = -1;
                wy = -15;
                if (attackclk >= 13) {
                    wx -= 1;
                    wy += 1;
                    ++t;
                }
                if (attackclk >= 15)
                    ++t;
                break;
            case DOWN:
                wx = 3;
                wy = -14;
                t += 3;
                if (attackclk >= 13) {
                    wy += 16;
                    ++t;
                }
                if (attackclk >= 15) {
                    wx -= 1;
                    wy += 12;
                    ++t;
                }
                break;
            case LEFT:
                wx = 0;
                wy = -14;
                t += 6;
                f = 1;
                if (attackclk >= 13) {
                    wx -= 7;
                    wy += 8;
                    ++t;
                }
                if (attackclk >= 15) {
                    wx -= 8;
                    wy += 8;
                    ++t;
                }
                break;
            case RIGHT:
                wx = 0;
                wy = -14;
                t += 6;
                if (attackclk >= 13) {
                    wx += 7;
                    wy += 8;
                    ++t;
                }
                if (attackclk >= 15) {
                    wx += 8;
                    wy += 8;
                    ++t;
                }
                break;
            }

            if (G.BSZ || (is_dungeon() && G.scr < 128 && !zc_rule(Q, qr_LINKDUNGEONPOSFIX)))
                wy += 2;
            put_held(b, t, wx, wy, cs, f);

            if (attackclk == 15)
                sfx(SFX_HAMMER, pan(ix()));
            return;
        }
    }

    if (G.L.action != LA_CASTING) {
        bool swim = G.L.action == LA_SWIMMING || G.L.action == LA_SWIMHIT ||
                    (G.L.hopclk & 0xFF) == 0xFF;
        switch (style) {
        case 0:                             /* normal */
            if (swim) {
                linktile(&lk->tile, &lk->flip, ls_swim, lk->dir, style);
                if (G.L.lstep >= 6)
                    ++lk->tile;
                if (G.L.diveclk > 30) {
                    linktile(&lk->tile, &lk->flip, ls_dive, lk->dir, style);
                    lk->tile += (G.frame >> 3) & 1;
                }
            } else {
                linktile(&lk->tile, &lk->flip, ls_walk, lk->dir, style);
                if (lk->dir > UP)
                    useltm = true;
                if (G.L.lstep >= 6) {
                    if (lk->dir == UP)
                        ++lk->flip;
                    else
                        ++lk->tile;
                }
            }
            break;
        case 1:                             /* BS */
            if (swim) {
                linktile(&lk->tile, &lk->flip, ls_swim, lk->dir, style);
                lk->tile += anim_3_4(G.L.lstep, 7);
                if (G.L.diveclk > 30) {
                    linktile(&lk->tile, &lk->flip, ls_dive, lk->dir, style);
                    lk->tile += anim_3_4(G.L.lstep, 7);
                }
            } else {
                linktile(&lk->tile, &lk->flip, ls_walk, lk->dir, style);
                if (lk->dir > UP)
                    useltm = true;
                lk->tile += anim_3_4(G.L.lstep, 7);
            }
            break;
        default:                            /* (2: 4-frame, not in 2.10) */
            break;
        }
    }

    lk->yofs = FX(link_yofs());
    if (G.L.action == LA_WON)
        lk->yofs = FX(54);

    int holditem = G.L.holditem;
    if (G.L.action == LA_HOLDING1 || G.L.action == LA_HOLDING2) {
        useltm = zc_rule(Q, qr_FULLLTM);
        lk->yofs = FX(link_yofs());
        linktile(&lk->tile, &lk->flip, G.L.action == LA_HOLDING1 ? ls_hold1 : ls_hold2, lk->dir,
                 style);
        int hx = fx_toi(lk->x - FX(G.L.action == LA_HOLDING1 ? 4 : 0));
        int hy = fx_toi(lk->y + lk->yofs - FX(16));
        if (zc_rule(Q, qr_HOLDITEMANIMATION))
            putitem2(b, hx, hy, holditem, &LENS_HINT_ITEM[holditem & 255][0],
                     &LENS_HINT_ITEM[holditem & 255][1], 0);
        else
            putitem(b, hx, hy, holditem);
    } else if (G.L.action == LA_SWIMHOLD1 || G.L.action == LA_SWIMHOLD2) {
        useltm = zc_rule(Q, qr_FULLLTM);
        linktile(&lk->tile, &lk->flip, G.L.action == LA_SWIMHOLD1 ? ls_swimhold1 : ls_swimhold2,
                 lk->dir, style);
        int hx = fx_toi(lk->x - FX(G.L.action == LA_SWIMHOLD1 ? 4 : 0));
        int hy = fx_toi(lk->y + lk->yofs - FX(12));
        if (zc_rule(Q, qr_HOLDITEMANIMATION))
            putitem2(b, hx, hy, holditem, &LENS_HINT_ITEM[holditem & 255][0],
                     &LENS_HINT_ITEM[holditem & 255][1], 0);
        else
            putitem(b, hx, hy, holditem);
    }

    if (useltm && G.L.action != LA_CASTING)
        lk->tile += item_tile_mod();

    if (!(zc_rule(Q, qr_LINKFLICKER) && ((G.L.superman || G.L.hclk) && (G.frame & 1))))
        link_masked_draw(b);

    if ((G.L.didstuff & did_fairy) || G.L.fairyclk == 0 || zc_rule(Q, qr_NOHEARTRING))
        return;

    double a = G.L.fairyclk * 2 * ZC_PI / 80 + (ZC_PI / 2);
    int hearts = 0;
    int htile = 2;
    do {
        int nx = 125;
        if (zc_rule(Q, qr_HEARTRINGFIX))
            nx = ix();
        int ny = 88;
        if (zc_rule(Q, qr_HEARTRINGFIX))
            ny = iy();
        double tx = zc_cos(a) * 53 + nx;
        double ty = -zc_sin(a) * 53 + ny + 56;
        overtile8(b, htile, (int)tx, (int)ty, 1, 0);
        a -= ZC_PI / 4;
        ++hearts;
    } while (a > ZC_PI / 2 && hearts < 8);
}

void link_masked_draw(const ZcBmp *b)
{
    ZcSprite *lk = &G.link;
    if (is_dungeon() && G.scr < 128 &&
        (lk->x < FX(16) || lk->x > FX(224) || lk->y < FX(18) || lk->y > FX(146)) &&
        !zc_rule(Q, qr_FREEFORM)) {
        /* clip under doorways: drawn on the sub-bitmap at 16, 72 with his
         * offsets less that (the yofs stays so, as ZC leaves it) */
        ZcBmp sub = sub_bmp(b, 16, 72, 224, 144);
        ZcSprite t = *lk;               /* (where that is on b) */
        lk->yofs -= FX(72);
        lk->xofs -= FX(16);
        spr_draw(&t, &sub);
        lk->xofs = 0;
    } else {
        spr_draw(lk, b);
    }
}

/* ── The sword, wand and hammer ────────────────────────────────────────── */

/* separate case for sword/wand/hammer only; the main weapon checking is
 * in check_collisions() */
void link_checkstab(void)
{
    int attack = G.L.attack, attackclk = G.L.attackclk, dir = G.link.dir;
    if (G.L.action != LA_ATTACKING || (attack != wSword && attack != wWand && attack != wHammer) ||
        attackclk <= 4)
        return;

    int wx = 0, wy = 0, wxsz = 0, wysz = 0;
    switch (dir) {
    case UP:    wx = ix() + 1;  wy = iy() - 13; wxsz = 14; wysz = 20; break;
    case DOWN:  wx = ix() + 1;  wy = iy() + 5;  wxsz = 14; wysz = 20; break;
    case LEFT:  wx = ix() - 12; wy = iy() + 2;  wxsz = 20; wysz = 14; break;
    case RIGHT: wx = ix() + 8;  wy = iy() + 2;  wxsz = 20; wysz = 14; break;
    }

    if (attack == wHammer && attackclk < 15) {
        switch (dir) {
        case UP:    wx = ix() - 1;  wy = iy() - 4;  break;
        case DOWN:  wx = ix() + 8;  wy = iy() + 28; break;
        case LEFT:  wx = ix() - 13; wy = iy() + 14; break;
        case RIGHT: wx = ix() + 21; wy = iy() + 14; break;
        }
        if (attackclk == 12)
            add_decoration(DC_HAMMERSMACK, FX(wx), FX(wy), dHAMMERSMACK, 0);
        return;
    }

    if (G.canslash && attack == wSword && attackclk < 11) {
        switch (dir) {
        case UP:
            wx = ix() + 8;
            wy = iy();
            if (attackclk >= 8)
                wy -= 8;
            break;
        case DOWN:
            wx = ix() - 8;
            wy = iy();
            if (attackclk >= 8)
                wy += 8;
            break;
        case LEFT:
            wx = ix();
            wy = iy() - 7;
            if (attackclk >= 8)
                wx -= 8;
            break;
        case RIGHT:
            wx = ix();
            wy = iy() - 8;
            if (attackclk >= 8)
                wx += 8;
            break;
        }
        wxsz = 16;
        wysz = 16;
    }

    for (int i = 0; i < list_count(&G.guys); i++) {
        ZcSprite *e = list_spr(&G.guys, i);
        if (sp_hit_rect(e, wx, wy, wxsz, wysz) ||
            (attack == wWand && sp_hit_rect(e, ix(), iy() - 8, 16, 24)) ||
            (attack == wHammer && sp_hit_rect(e, ix(), iy() - 8, 16, 24))) {
            int power = attack == wSword ? (1 * DAMAGE_MULTIPLIER) << sword_idx()
                      : attack == wWand ? 2 * DAMAGE_MULTIPLIER
                      : 4 * DAMAGE_MULTIPLIER;
            int h = hit_enemy(i, attack, power, wx, wy, dir);
            if (h > 0 && G.L.hclk == 0 && !G.L.inlikelike) {
                if (GuyHit_i(i, ix() + 7, iy() + 7, 2, 2) != -1)
                    link_hitlink(i);
            }
            if (h == 2)
                break;
        }
    }

    if (!zc_rule(Q, qr_NOITEMMELEE)) {
        for (int j = 0; j < list_count(&G.items_list); j++) {
            ZcSprite *it = list_spr(&G.items_list, j);
            if ((it->pickup & ipTIMER) && it->clk2 >= 32) {
                if (sp_hit_rect(it, wx, wy, wxsz, wysz) ||
                    (attack == wWand && sp_hit_rect(it, ix(), iy() - 8, 16, 24)) ||
                    (attack == wHammer && sp_hit_rect(it, ix(), iy() - 8, 16, 24))) {
                    getitem(it->id);
                    items_del(j);
                    fix_dragging(j);
                    --j;
                }
            }
        }
    }

    int x = ix();
    if (attack == wSword) {
        memset(SCREENGRID, 0, 22);
        if (dir == UP && (x & 15) == 0) {
            link_check_slash_block(wx, wy);
            link_check_slash_block(wx, wy + 8);
        }
        if (dir == UP && (x & 15) == 8) {
            link_check_slash_block(wx, wy);
            link_check_slash_block(wx, wy + 8);
            link_check_slash_block(wx + 8, wy);
            link_check_slash_block(wx + 8, wy + 8);
        }
        if (dir == DOWN && (x & 15) == 0) {
            link_check_slash_block(wx, wy + wysz - 8);
            link_check_slash_block(wx, wy + wysz);
        }
        if (dir == DOWN && (x & 15) == 8) {
            link_check_slash_block(wx, wy + wysz - 8);
            link_check_slash_block(wx, wy + wysz);
            link_check_slash_block(wx + 8, wy + wysz - 8);
            link_check_slash_block(wx + 8, wy + wysz);
        }
        if (dir == LEFT) {
            link_check_slash_block(wx, wy + 8);
            link_check_slash_block(wx + 8, wy + 8);
        }
        if (dir == RIGHT) {
            link_check_slash_block(wx + wxsz, wy + 8);
            link_check_slash_block(wx + wxsz - 8, wy + 8);
        }
    } else if (attack == wWand) {
        memset(SCREENGRID, 0, 22);
        /* cutable blocks */
        if (dir == UP && (x & 15) == 0) {
            link_check_wand_block(x, wy);
            link_check_wand_block(x, wy + 8);
        }
        if (dir == UP && (x & 15) == 8) {
            link_check_wand_block(x, wy);
            link_check_wand_block(x, wy + 8);
            link_check_wand_block(x + 8, wy);
            link_check_wand_block(x + 8, wy + 8);
        }
        if (dir == DOWN && (x & 15) == 0) {
            link_check_wand_block(x, wy + wysz - 8);
            link_check_wand_block(x, wy + wysz);
        }
        if (dir == DOWN && (x & 15) == 8) {
            link_check_wand_block(x, wy + wysz - 8);
            link_check_wand_block(x, wy + wysz);
            link_check_wand_block(x + 8, wy + wysz - 8);
            link_check_wand_block(x + 8, wy + wysz);
        }
        if (dir == LEFT) {
            link_check_wand_block(wx, iy() + 8);
            link_check_wand_block(wx + 8, iy() + 8);
        }
        if (dir == RIGHT) {
            link_check_wand_block(wx + wxsz, iy() + 8);
            link_check_wand_block(wx + wxsz - 8, iy() + 8);
        }
    } else if (attack == wHammer && attackclk == 15) {
        /* poundable blocks */
        memset(SCREENGRID, 0, 22);
        if (dir == UP && (x & 15) == 0) {
            link_check_pound_block(x, wy);
            link_check_pound_block(x, wy + 8);
        }
        if (dir == UP && (x & 15) == 8) {
            link_check_pound_block(x, wy);
            link_check_pound_block(x, wy + 8);
            link_check_pound_block(x + 8, wy);
            link_check_pound_block(x + 8, wy + 8);
        }
        if (dir == DOWN && (x & 15) == 0) {
            link_check_pound_block(x, wy + wysz - 8);
            link_check_pound_block(x, wy + wysz);
        }
        if (dir == DOWN && (x & 15) == 8) {
            link_check_pound_block(x, wy + wysz - 8);
            link_check_pound_block(x, wy + wysz);
            link_check_pound_block(x + 8, wy + wysz - 8);
            link_check_pound_block(x + 8, wy + wysz);
        }
        if (dir == LEFT) {
            link_check_pound_block(wx, iy() + 8);
            link_check_pound_block(wx + 8, iy() + 8);
        }
        if (dir == RIGHT) {
            link_check_pound_block(wx + wxsz, iy() + 8);
            link_check_pound_block(wx + wxsz - 8, iy() + 8);
        }
    }
}

/* (ZC then putcombo()s the changed combo into scrollbuf: draw_screen draws
 * the screen from tmpscr every frame here, so that's left out) */

void link_check_slash_block(int bx, int by)
{
    bx &= 0xF0;
    by &= 0xF0;

    int type = COMBOTYPE(bx, by);
    int flag = MAPFLAG(bx, by);
    int i = (bx >> 4) + by;

    if (type != cSLASH && type != cSLASHITEM && type != cBUSH && type != cFLOWERS &&
        type != cTALLGRASS && (flag < mfSWORD || flag > mfXSWORD) && flag != mfSTRIKE)
        return;

    if (i > 175)
        return;

    if (zc_bit(SCREENGRID, i))
        return;

    ZcScreen *s = tscr(G.scr >= 128);

    if (flag >= 16 && flag <= 31) {
        int k = s->sflag[i] - 16 + 4;
        s->data[i] = s->secretcombo[k];
        s->cset[i] = s->secretcset[k];
        s->sflag[i] = s->secretflag[k];
    } else if (flag == mfARMOS_SECRET) {
        s->data[i] = s->secretcombo[sSTAIRS];
        s->cset[i] = s->secretcset[sSTAIRS];
        s->sflag[i] = s->secretflag[sSTAIRS];
        if (!G.nosecretsounds)
            sfx1(SFX_SECRET);
    } else if ((flag >= mfSWORD && flag <= mfXSWORD) || flag == mfSTRIKE) {
        for (int j = 0; j < current_item(itype_sword); j++)
            findentrance(bx, by, mfSWORD + j, true);
        findentrance(bx, by, mfSTRIKE, true);
    } else {
        s->data[i] = s->undercombo;
        s->cset[i] = s->undercset;
        s->sflag[i] = 0;
        SCREENGRID[i >> 3] |= (uint8_t)(1 << (i & 7));
    }

    if (flag == mfARMOS_ITEM && !getmapflag0()) {
        add_item(FX(bx), FX(by), tmpscr->catchall, ipONETIME + ipBIGRANGE + ipHOLDUP, 0);
        if (!G.nosecretsounds)
            sfx1(SFX_SECRET);
    } else if (type == cSLASHITEM || type == cBUSH || type == cFLOWERS || type == cTALLGRASS) {
        int it = -1;
        int r = zc_rand() % 100;
        if (r < 15)
            it = iHeart;                    /* 15% */
        else if (r < 35)
            it = iRupy;                     /* 20% */
        if (it != -1)
            add_item(FX(bx), FX(by), it, ipBIGRANGE + ipTIMER, 0);
    }

    switch (type) {
    case cBUSH:
        add_decoration(DC_BUSHLEAVES, FX(bx), FX(by), dBUSHLEAVES, 0);
        break;
    case cFLOWERS:
        add_decoration(DC_FLOWERCLIPPINGS, FX(bx), FX(by), dFLOWERCLIPPINGS, 0);
        break;
    case cTALLGRASS:
        add_decoration(DC_GRASSCLIPPINGS, FX(bx), FX(by), dGRASSCLIPPINGS, 0);
        break;
    }
}

void link_check_wand_block(int bx, int by)
{
    bx &= 0xF0;
    by &= 0xF0;

    int flag = MAPFLAG(bx, by);
    int i = (bx >> 4) + by;

    if (flag != mfWAND)
        return;

    if (i > 175)
        return;

    findentrance(bx, by, mfWAND, true);
    findentrance(bx, by, mfSTRIKE, true);
}

void link_check_pound_block(int bx, int by)
{
    bx &= 0xF0;
    by &= 0xF0;

    int type = COMBOTYPE(bx, by);
    int flag = MAPFLAG(bx, by);
    int i = (bx >> 4) + by;

    if (type != cPOUND && flag != mfHAMMER && flag != mfSTRIKE)
        return;

    if (i > 175)
        return;

    if (zc_bit(SCREENGRID, i))
        return;

    ZcScreen *s = tscr(G.scr >= 128);

    if (flag >= 16 && flag <= 31) {
        int k = s->sflag[i] - 16 + 4;
        s->data[i] = s->secretcombo[k];
        s->cset[i] = s->secretcset[k];
        s->sflag[i] = s->secretflag[k];
    } else if (flag == mfARMOS_SECRET) {
        s->data[i] = s->secretcombo[sSTAIRS];
        s->cset[i] = s->secretcset[sSTAIRS];
        s->sflag[i] = s->secretflag[sSTAIRS];
        if (!G.nosecretsounds)
            sfx1(SFX_SECRET);
    } else if (flag == mfHAMMER || flag == mfSTRIKE) {
        findentrance(bx, by, mfHAMMER, true);
        findentrance(bx, by, mfSTRIKE, true);
    } else {
        s->data[i] += 1;
        SCREENGRID[i >> 3] |= (uint8_t)(1 << (i & 7));
    }

    if (flag == mfARMOS_ITEM && !getmapflag0()) {
        add_item(FX(bx), FX(by), tmpscr->catchall, ipONETIME + ipBIGRANGE + ipHOLDUP, 0);
        if (!G.nosecretsounds)
            sfx1(SFX_SECRET);
    }
}

/* ── Being hit ──────────────────────────────────────────────────────────── */

/* is a weapon going dir coming at his shield, him facing ldir? */
static bool at_shield(int ldir, int wdir)
{
    switch (ldir) {
    case UP:    return wdir == DOWN || wdir == L_DOWN || wdir == R_DOWN;
    case DOWN:  return wdir == UP || wdir == L_UP || wdir == R_UP;
    case LEFT:  return wdir == RIGHT || wdir == R_UP || wdir == R_DOWN;
    case RIGHT: return wdir == LEFT || wdir == L_UP || wdir == L_DOWN;
    }
    return false;
}

int link_EwpnHit(void)
{
    for (int i = 0; i < list_count(&G.Ewpns); i++) {
        ZcSprite *ew = list_spr(&G.Ewpns, i);
        if (!sp_hit_rect(ew, ix() + 7, iy() + 7, 2, 2))
            continue;
        if (ew->ignoreLink)
            break;
        if (ew->id == ewWind) {
            G.link.xofs = FX(1000);
            G.L.action = LA_FREEZE;
            ew->misc = 999;                 /* in enemy wind */
            G.L.attackclk = 0;
            return -1;
        }

        bool hitshield = at_shield(G.link.dir, ew->dir);
        if (!hitshield || G.L.action == LA_ATTACKING || G.L.action == LA_SWIMMING ||
            (G.L.hopclk & 0xFF) == 0xFF)
            return i;

        switch (ew->id) {
        case ewFireball:
        case ewMagic:
        case ewSword:
            if (current_item(itype_shield) < i_largeshield || ew->type)
                return i;
            break;
        case ewFlame:
            if (current_item(itype_shield) < i_mirrorshield)
                return i;
            break;
        }

        int oldid = ew->id;
        wpn_onhit3(ew, false, current_item(itype_shield) >= i_mirrorshield ? 2 : 1, G.link.dir);
        if (ew->id != oldid) {              /* changed type from ewX to wX */
            list_add(&G.Lwpns, ew);
            list_remove(&G.Ewpns, ew);
        }
        if (ew->id == wRefMagic) {
            ew->ignoreLink = true;
            ew->ignorecombo = -1;
        }

        sfx(SFX_CHINK, pan(ix()));
    }
    return -1;
}

/* only here to check magic hits */
int link_LwpnHit(void)
{
    for (int i = 0; i < list_count(&G.Lwpns); i++) {
        ZcSprite *lw = list_spr(&G.Lwpns, i);
        if (!sp_hit_rect(lw, ix() + 7, iy() + 7, 2, 2))
            continue;
        if (lw->ignoreLink)
            break;

        bool hitshield = at_shield(G.link.dir, lw->dir);

        switch (lw->id) {
        case wMagic:
        case wRefMagic:
            if (current_item(itype_shield) < i_largeshield || lw->type)
                return i;
            break;
        default:
            return -1;
        }

        if (!hitshield || G.L.action == LA_ATTACKING || G.L.action == LA_SWIMMING ||
            (G.L.hopclk & 0xFF) == 0xFF)
            return i;

        wpn_onhit3(lw, false, current_item(itype_shield) >= i_mirrorshield ? 2 : 1, G.link.dir);
        if (lw->id == wRefMagic) {
            lw->ignoreLink = true;
            lw->ignorecombo = -1;
        }

        sfx(SFX_CHINK, pan(ix()));
    }
    return -1;
}

void link_checkhit(void)
{
    if (G.checklink) {
        if (G.L.hclk > 0)
            --G.L.hclk;
        if (G.L.NayrusLoveShieldClk > 0)
            --G.L.NayrusLoveShieldClk;
    }

    if (G.L.hclk < 39 && G.L.action == LA_GOTHIT)
        G.L.action = LA_NONE;
    if (G.L.hclk < 39 && G.L.action == LA_SWIMHIT)
        G.L.action = LA_SWIMMING;

    if (G.L.hclk >= 40 && G.L.action == LA_GOTHIT) {
        if (((G.L.ladderx + G.L.laddery) && ((G.L.hitdir & 2) == G.L.ladderdir)) ||
            !(G.L.ladderx + G.L.laddery)) {
            for (int i = 0; i < 4; i++) {
                switch (G.L.hitdir) {
                case UP:
                    if (hit_walkflag(ix(), iy() + 7, 2))
                        G.L.action = LA_NONE;
                    else
                        G.link.y -= FX(1);
                    break;
                case DOWN:
                    if (hit_walkflag(ix(), iy() + 16, 2))
                        G.L.action = LA_NONE;
                    else
                        G.link.y += FX(1);
                    break;
                case LEFT:
                    if (hit_walkflag(ix() - 1, iy() + 8, 1))
                        G.L.action = LA_NONE;
                    else
                        G.link.x -= FX(1);
                    break;
                case RIGHT:
                    if (hit_walkflag(ix() + 16, iy() + 8, 1))
                        G.L.action = LA_NONE;
                    else
                        G.link.x += FX(1);
                    break;
                }
            }
        }
    }

    if (G.L.hclk > 0 || G.L.inlikelike || G.L.action == LA_INWIND || G.L.inwallm ||
        G.L.diveclk > 30 || (G.L.action == LA_HOPPING && (G.L.hopclk & 0xFF) < 255))
        return;

    for (int i = 0; i < list_count(&G.Lwpns); i++) {
        ZcSprite *s = list_spr(&G.Lwpns, i);

        if (!zc_rule(Q, qr_FIREPROOFLINK)) {
            if (s->id == wFire &&
                (G.L.superman ? sp_hit_rect(s, ix() + 7, iy() + 7, 2, 2) : sp_hit(s, &G.link)) &&
                s->type < 3) {
                if (G.L.NayrusLoveShieldClk <= 0)
                    G.life = imax(G.life - ((HP_PER_HEART / 2) >> current_item(itype_ring)), 0);
                G.L.hitdir = spr_hitdir(s, ix(), iy(), 16, 16, G.link.dir);
                if (G.L.action != LA_RAFTING && G.L.action != LA_FREEZE)
                    G.L.action = LA_GOTHIT;
                if (G.L.action == LA_SWIMMING || (G.L.hopclk & 0xFF) == 0xFF)
                    G.L.action = LA_SWIMHIT;
                G.L.hclk = 48;
                sfx(SFX_OUCH, pan(ix()));
                return;
            }
        }

        /* check enemy weapons true, 1, -1 */
        if (zc_rule(Q, qr_Z3BRANG_HSHOT)) {
            if (s->id == wBrang || s->id == wHookshot) {
                int w = s->id == wHookshot ? 0 : current_item(itype_brang);
                for (int j = 0; j < list_count(&G.Ewpns); j++) {
                    ZcSprite *t = list_spr(&G.Ewpns, j);
                    if (!sp_hit_rect(s, fx_toi(t->x) + 7, fx_toi(t->y) + 7, 2, 2))
                        continue;
                    switch (w) {
                    case 0:                     /* hookshot */
                        switch (t->id) {
                        case ewFireball:
                        case ewSword:
                        case ewBrang:
                        case ewArrow:
                        case ewRock:
                            s->dead = 1;
                            wpn_onhit3(t, true, 1, -1);
                            break;
                        case ewMagic:
                            break;
                        }
                        break;
                    case 1:                     /* wooden boomerang */
                        switch (t->id) {
                        case ewBrang:
                        case ewArrow:
                        case ewRock:
                            s->dead = 1;
                            wpn_onhit3(t, true, 1, -1);
                            break;
                        case ewFireball:
                        case ewSword:
                        case ewMagic:
                            break;
                        }
                        break;
                    case 2:                     /* magic boomerang */
                        switch (t->id) {
                        case ewBrang:
                        case ewArrow:
                        case ewRock:
                        case ewFireball:
                        case ewSword:
                        case ewMagic:
                            s->dead = 1;
                            wpn_onhit3(t, true, 1, -1);
                            if (s->dummy_bool[0]) {
                                add_grenade(fx_toi(s->x), fx_toi(s->y), 0);
                                s->dummy_bool[0] = false;
                            }
                            break;
                        }
                        break;
                    case 3:                     /* fire boomerang */
                        switch (t->id) {
                        case ewBrang:
                        case ewArrow:
                        case ewRock:
                        case ewFireball:
                        case ewSword:
                        case ewMagic: {
                            ZcSprite *ew = t;
                            int oldid = ew->id;
                            s->dead = 1;
                            wpn_onhit3(ew, true, 2, ew->dir);
                            if (s->dummy_bool[0]) {
                                add_grenade(fx_toi(s->x), fx_toi(s->y), 1);
                                s->dummy_bool[0] = false;
                            }
                            if (ew->id != oldid) {      /* changed type from ewX to wX */
                                list_add(&G.Lwpns, ew);
                                list_remove(&G.Ewpns, ew);
                            }
                            if (ew->id == wRefMagic) {
                                ew->ignoreLink = true;
                                ew->ignorecombo = -1;
                            }
                            break;
                        }
                        }
                        break;
                    }
                }
            }
        }

        if (zc_rule(Q, qr_OUCHBOMBS)) {
            if ((s->id == wBomb || s->id == wSBomb) && sp_hit(s, &G.link) && !G.L.superman) {
                if (G.L.NayrusLoveShieldClk <= 0) {
                    G.life = imax(G.life - ((4 * HP_PER_HEART / 2) >> current_item(itype_ring)), 0);
                    if (s->id == wSBomb)
                        G.life = imax(G.life - ((12 * HP_PER_HEART / 2) >> current_item(itype_ring)), 0);
                }
                G.L.hitdir = spr_hitdir(s, ix(), iy(), 16, 16, G.link.dir);
                if (G.L.action != LA_RAFTING && G.L.action != LA_FREEZE)
                    G.L.action = LA_GOTHIT;
                if (G.L.action == LA_SWIMMING || (G.L.hopclk & 0xFF) == 0xFF)
                    G.L.action = LA_SWIMHIT;
                G.L.hclk = 48;
                sfx(SFX_OUCH, pan(ix()));
                return;
            }
        }
        if (G.L.hclk == 0 && s->id == wWind && sp_hit_rect(s, ix() + 7, iy() + 7, 2, 2)) {
            G.link.xofs = FX(1000);
            G.L.action = LA_INWIND;
            G.L.attackclk = 0;
            return;
        }
    }

    if (G.L.action == LA_RAFTING || G.L.action == LA_FREEZE || G.L.action == LA_CASTING ||
        G.L.superman)
        return;

    int hit = GuyHit(ix() + 7, iy() + 7, 2, 2);
    if (hit != -1) {
        link_hitlink(hit);
        return;
    }

    hit = link_LwpnHit();
    if (hit != -1) {
        if (G.L.NayrusLoveShieldClk <= 0)
            G.life = imax(G.life - (lwpn_dp(hit) >> current_item(itype_ring)), 0);
        G.L.hitdir = spr_hitdir(list_spr(&G.Lwpns, hit), ix(), iy(), 16, 16, G.link.dir);
        wpn_onhit(list_spr(&G.Lwpns, hit), false);
        if (G.L.action == LA_SWIMMING || (G.L.hopclk & 0xFF) == 0xFF)
            G.L.action = LA_SWIMHIT;
        else
            G.L.action = LA_GOTHIT;
        G.L.hclk = 48;
        sfx(SFX_OUCH, pan(ix()));
        return;
    }

    hit = link_EwpnHit();
    if (hit != -1) {
        if (G.L.NayrusLoveShieldClk <= 0)
            G.life = imax(G.life - (ewpn_dp(hit) >> current_item(itype_ring)), 0);
        G.L.hitdir = spr_hitdir(list_spr(&G.Ewpns, hit), ix(), iy(), 16, 16, G.link.dir);
        wpn_onhit(list_spr(&G.Ewpns, hit), false);
        if (G.L.action == LA_SWIMMING || (G.L.hopclk & 0xFF) == 0xFF)
            G.L.action = LA_SWIMHIT;
        else
            G.L.action = LA_GOTHIT;
        G.L.hclk = 48;
        sfx(SFX_OUCH, pan(ix()));
        return;
    }

    int ctype1 = Q->combos[MAPDATA(ix(), iy() + 8)].type;
    int ctype2 = Q->combos[MAPDATA(ix() + 8, iy() + 8)].type;
    int ctype = imax(ctype1, ctype2);

    if (ctype >= cDAMAGE1 && ctype <= cDAMAGE4) {
        if (!current_item(itype_boots) ||
            (zc_rule(Q, qr_MAGICBOOTS) &&
             G.magic + G.dmagic < BOOTSDRAINAMOUNT * G.magicdrainrate)) {
            if (G.L.NayrusLoveShieldClk <= 0)
                G.life = imax(G.life - ((HP_PER_HEART << 2) >> (cDAMAGE4 - ctype)), 0);
            G.L.hitdir = G.link.dir ^ 1;
            if (G.L.action != LA_RAFTING && G.L.action != LA_FREEZE)
                G.L.action = LA_GOTHIT;
            if (G.L.action == LA_SWIMMING || (G.L.hopclk & 0xFF) == 0xFF)
                G.L.action = LA_SWIMHIT;
            G.L.hclk = 48;
            sfx(SFX_OUCH, pan(ix()));
            return;
        } else if (zc_rule(Q, qr_MAGICBOOTS)) {
            if (!(G.magicdrainclk % BOOTSDRAINSPEED))
                G.magic -= BOOTSDRAINAMOUNT * G.magicdrainrate;
        }
    }
}

void link_hitlink(int hit)
{
    if (G.L.superman)
        return;

    ZcSprite *e = list_spr(&G.guys, hit);
    if (G.L.NayrusLoveShieldClk <= 0)
        G.life = imax(G.life - (enemy_dp(hit) >> current_item(itype_ring)), 0);
    G.L.hitdir = spr_hitdir(e, ix(), iy(), 16, 16, G.link.dir);

    if (G.L.action == LA_SWIMMING || (G.L.hopclk & 0xFF) == 0xFF)
        G.L.action = LA_SWIMHIT;
    else
        G.L.action = LA_GOTHIT;
    G.L.hclk = 48;
    sfx(SFX_OUCH, pan(ix()));
    enemy_scored(hit);
    switch (e->id) {
    case eLIKE:
        EatLink(hit);
        G.L.inlikelike = true;
        G.L.action = LA_NONE;
        break;
    case eWALLM:
        GrabLink(hit);
        G.L.inwallm = true;
        G.L.action = LA_NONE;
        break;
    case eBUBBLE:
        if (G.L.swordclk >= 0)
            G.L.swordclk = 150;
        break;
    case eRBUBBLE:
        G.L.swordclk = -1;
        break;
    case eBBUBBLE:
        G.L.swordclk = 0;
        break;
    case eIBUBBLE:
        if (G.L.itemclk >= 0)
            G.L.itemclk = 150;
        break;
    case eRIBUBBLE:
        G.L.itemclk = -1;
        break;
    case eBIBUBBLE:
        G.L.itemclk = 0;
        break;
    }
}

/* ── The B items ────────────────────────────────────────────────────────── */

/* wpn: an item index */
bool link_startwpn(int wpn)
{
    int dir = G.link.dir;
    if ((dir == UP && G.link.y < FX(24)) || (dir == DOWN && G.link.y > FX(128)) ||
        (dir == LEFT && G.link.x < FX(32)) || (dir == RIGHT && G.link.x > FX(208)))
        return false;

    int wx = ix();
    int wy = iy();
    switch (dir) {
    case UP:    wy -= 16; break;
    case DOWN:  wy += 16; break;
    case LEFT:  wx -= 16; break;
    case RIGHT: wx += 16; break;
    }
    bool use_hookshot = true;

    switch (wpn) {
    case iRPotion:
    case iBPotion:
        G.items[itype_potion] = G.items[itype_potion] >> 1;
        G.bwpn = 0;
        G.refill_what = REFILL_ALL;
        link_StartRefill(REFILL_POTION);
        /* while (refill()) { putsubscr(); advanceframe(); } selectBwpn(0, 0); */
        link_mode_potion();
        return false;

    case iLetter:
        if (current_item(itype_letter) == i_letter &&
            tscr(G.scr >= 128)->room == rP_SHOP && tscr(G.scr >= 128)->guy &&
            ((G.scr < 128 && G.level) || (G.scr >= 128 && !is_dungeon()))) {
            G.items[itype_letter] |= i_letter_used;
            setupscreen();
            G.L.action = LA_NONE;
        }
        return false;

    case iWhistle:
        sfx1(SFX_WHISTLE);
        if (dir == UP || dir == RIGHT)
            ++G.L.blowcnt;
        else
            --G.L.blowcnt;
        /* 150 frames of advanceframe(), then link_whistle_after() */
        link_mode_whistle();
        return false;

    case iBombs:
        if (list_idCount(&G.Lwpns, wLitBomb))
            return false;
        --G.items[itype_bomb];
        select_bwpn(8, 8);
        if (is_dungeon())
            wy = imax(wy, 16);
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wBomb, 0, 4 * DAMAGE_MULTIPLIER, dir);
        sfx(SFX_PLACE, pan(wx));
        break;

    case iSBomb:
        if (list_idCount(&G.Lwpns, wLitSBomb))
            return false;
        --G.items[itype_sbomb];
        select_bwpn(8, 8);
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wSBomb, 0, 16 * DAMAGE_MULTIPLIER, dir);
        sfx(SFX_PLACE, pan(wx));
        break;

    case iWand:
        if (list_idCount(&G.Lwpns, wMagic))
            return false;
        if (zc_rule(Q, qr_ENABLEMAGIC) &&
            G.magic + G.dmagic < WANDDRAINAMOUNT * G.magicdrainrate && zc_rule(Q, qr_MAGICWAND))
            return false;
        if (list_idCount(&G.Lwpns, wBeam))
            list_del(&G.Lwpns, list_idFirst(&G.Lwpns, wBeam));
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wMagic, 0, 2 * DAMAGE_MULTIPLIER, dir);
        if (zc_rule(Q, qr_MAGICWAND))
            G.magic -= WANDDRAINAMOUNT * G.magicdrainrate;
        sfx(SFX_WAND, pan(wx));
        break;

    case iSword: {
        if (list_idCount(&G.Lwpns, wBeam) || list_idCount(&G.Lwpns, wMagic))
            return false;
        float temppower;
        temppower = (float)(DAMAGE_MULTIPLIER << sword_idx());
        temppower = temppower * BEAM_POWER(sword_idx());
        temppower = temppower / 100;
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wBeam, 0, (int)temppower, dir);
        sfx(SFX_BEAM, pan(wx));
        break;
    }

    case iBCandle:
        if (G.L.didstuff & did_candle)
            return false;
        /* fall through */
    case iRCandle:
        if (list_idCount(&G.Lwpns, wFire) >= 2)
            return false;
        if (zc_rule(Q, qr_ENABLEMAGIC) &&
            G.magic + G.dmagic < CANDLEDRAINAMOUNT * G.magicdrainrate && zc_rule(Q, qr_MAGICCANDLE))
            return false;
        G.L.didstuff |= did_candle;
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wFire, wpn == iBCandle ? 0 : 1,
                   1 * DAMAGE_MULTIPLIER, dir);
        if (zc_rule(Q, qr_MAGICCANDLE))
            G.magic -= CANDLEDRAINAMOUNT * G.magicdrainrate;
        sfx(SFX_FIRE, pan(wx));
        G.L.attack = wFire;
        break;

    case iGArrow:
    case iSArrow:
    case iArrow: {
        if (list_idCount(&G.Lwpns, wArrow))
            return false;
        if (G.drupy + G.rupies <= 0)
            return false;
        --G.drupy;
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wArrow, current_item(itype_arrow),
                   (1 * DAMAGE_MULTIPLIER) << current_item(itype_arrow), dir);
        ZcSprite *w = list_spr(&G.Lwpns, list_count(&G.Lwpns) - 1);
        if (w)
            w->step *= current_item(itype_bow);
        sfx(SFX_ARROW, pan(wx));
        break;
    }

    case iBait:
        if (list_idCount(&G.Lwpns, wBait))
            return false;
        if (tmpscr->room == rGRUMBLE && !getmapflag0()) {
            add_item(FX(wx), FX(wy), iBait, ipDUMMY + ipFADE, 0);
            G.fadeclk = 66;
            G.msgstr = 0;
            clear_msgbuf();
            G.anymsg = false;
            clear_pricesbuf();
            G.anyprice = false;
            setmapflag0();
            G.items[itype_bait] = 0;
            select_bwpn(0, 0);
            if (!G.nosecretsounds)
                sfx1(SFX_SECRET);
            return false;
        }
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wBait, 0, 0, dir);
        break;

    case iBrang:
    case iMBrang:
    case iFBrang:
        if (list_idCount(&G.Lwpns, wBrang))
            return false;
        add_weapon(&G.Lwpns, FX(wx), FX(wy), wBrang, current_item(itype_brang),
                   current_item(itype_brang) * DAMAGE_MULTIPLIER, dir);
        break;

    case iHookshot:
        if (list_idCount(&G.Lwpns, wHookshot))
            return false;
        if (dir == UP) {
            if (Q->combos[MAPDATA(ix(), iy() - 7)].type == cHSGRAB ||
                (_walkflag(ix() + 2, iy() + 4, 1) && !isstepable(MAPDATA(ix(), iy() + 4))))
                use_hookshot = false;
        }
        if (dir == DOWN) {
            if (ix() & 8) {
                if (Q->combos[MAPDATA(ix() + 16, iy() + 23)].type == cHSGRAB)
                    use_hookshot = false;
            } else if (Q->combos[MAPDATA(ix(), iy() + 23)].type == cHSGRAB) {
                use_hookshot = false;
            }
        }
        if (dir == LEFT) {
            if (iy() & 8) {
                if (Q->combos[MAPDATA(ix() - 7, iy() + 16)].type == cHSGRAB)
                    use_hookshot = false;
            } else if (Q->combos[MAPDATA(ix() - 7, iy())].type == cHSGRAB) {
                use_hookshot = false;
            }
        }
        if (dir == RIGHT) {
            if (iy() & 8) {
                if (Q->combos[MAPDATA(ix() + 23, iy() + 16)].type == cHSGRAB)
                    use_hookshot = false;
            } else if (Q->combos[MAPDATA(ix() + 23, iy())].type == cHSGRAB) {
                use_hookshot = false;
            }
        }

        if (use_hookshot) {
            int hx = wx, hy = wy;
            switch (dir) {
            case UP:    hy = wy - 4; break;
            case DOWN:  hy = wy + 4; break;
            case LEFT:  hx = wx - 4; break;
            case RIGHT: hx = wx + 4; break;
            }
            G.hookshot_used = true;
            add_weapon(&G.Lwpns, FX(wx), FX(wy), wHSHandle, 0, DAMAGE_MULTIPLIER, dir);
            add_weapon(&G.Lwpns, FX(hx), FX(hy), wHookshot, 0, DAMAGE_MULTIPLIER, dir);
            G.hs_startx = hx;
            G.hs_starty = hy;
            G.hookshot_frozen = true;
        }
        break;

    case iDinsFire:
        if (zc_rule(Q, qr_ENABLEMAGIC) && G.magic + G.dmagic < DINSFIREDRAINAMOUNT * G.magicdrainrate)
            return false;
        G.magic -= DINSFIREDRAINAMOUNT * G.magicdrainrate;
        G.L.action = LA_CASTING;
        G.magictype = mgc_dinsfire;
        break;

    case iFaroresWind:
        if (zc_rule(Q, qr_ENABLEMAGIC) &&
            G.magic + G.dmagic < FARORESWINDDRAINAMOUNT * G.magicdrainrate)
            return false;
        G.magic -= FARORESWINDDRAINAMOUNT * G.magicdrainrate;
        G.L.action = LA_CASTING;
        G.magictype = mgc_faroreswind;
        break;

    case iNayrusLove:
        if (zc_rule(Q, qr_ENABLEMAGIC) &&
            G.magic + G.dmagic < NAYRUSLOVEDRAINAMOUNT * G.magicdrainrate)
            return false;
        G.magic -= NAYRUSLOVEDRAINAMOUNT * G.magicdrainrate;
        G.L.action = LA_CASTING;
        G.magictype = mgc_nayruslove;
        break;

    default:
        return false;
    }

    return true;
}

/* startwpn's iWhistle, after its 150 frames */
void link_whistle_after(void)
{
    add_weapon(&G.Lwpns, G.link.x, G.link.y, wWhistle, 0, 0, G.link.dir);

    if (findentrance(ix(), iy(), mfWHISTLE, false))
        G.L.didstuff |= did_whistle;

    if ((G.L.didstuff & did_whistle) || G.scr >= 128)
        return;

    G.L.didstuff |= did_whistle;
    if (tmpscr->flags & fWHISTLE)
        G.whistleclk = 0;                   /* signal to start drying lake or doing other stuff */
    else if (G.level == 0 && TriforceCount())
        add_weapon(&G.Lwpns, FX(0), G.link.y, wWind, 0, 0, RIGHT);
}

bool link_doattack(void)
{
    int s = G.BSZ ? 0 : 11;
    int attack = G.L.attack;

    if (attack != wHammer && G.L.attackclk >= 14)
        return false;

    if (G.L.attackclk > 29)
        return false;

    if (attack == wCatching && G.L.attackclk > 4) {
        if (DrunkUp() || DrunkDown() || DrunkLeft() || DrunkRight()) {
            G.L.lstep = s;
            return false;
        }
    } else if (attack != wWand && attack != wSword && attack != wHammer && G.L.attackclk > 7) {
        if (DrunkUp() || DrunkDown() || DrunkLeft() || DrunkRight()) {
            G.L.lstep = s;
            return false;
        }
    }
    G.L.lstep = 0;
    ++G.L.attackclk;
    if (G.L.attackclk == 2 && attack == wBrang) {
        if (DrunkUp() && !DrunkLeft() && !DrunkRight() && !DrunkDown())
            G.link.dir = UP;
        if (!DrunkUp() && !DrunkLeft() && !DrunkRight() && DrunkDown())
            G.link.dir = DOWN;
        if (!DrunkUp() && DrunkLeft() && !DrunkRight() && !DrunkDown())
            G.link.dir = LEFT;
        if (!DrunkUp() && !DrunkLeft() && DrunkRight() && !DrunkDown())
            G.link.dir = RIGHT;
    }
    if (G.L.attackclk == 13) {
        int templife = BEAM_HEARTS(sword_idx());
        if ((BEAM_PERCENT >> sword_idx()) & 1) {
            templife = templife * G.maxlife;
            templife = templife / 100;
        } else {
            templife *= HP_PER_HEART;
        }

        if (attack == wSword && G.life + ((HP_PER_HEART / 2) - 1) >= templife)
            link_startwpn(iSword);
        if (attack == wWand)
            link_startwpn(iWand);
    }
    if (G.L.attackclk == 14)
        G.L.lstep = s;
    return true;
}

bool link_can_attack(void)
{
    int action = G.L.action;
    if (action == LA_HOPPING || action == LA_SWIMMING || action == LA_FREEZE ||
        (action == LA_ATTACKING && !zc_rule(Q, qr_QUICKSWORD)))
        return false;
    int r = is_dungeon() ? 16 : 0;
    switch (G.link.dir) {
    case UP:
    case DOWN:
        return !(G.link.y < FX(8 + r) || G.link.y > FX(152 - r));
    case LEFT:
    case RIGHT:
        return !(G.link.x < FX(8 + r) || G.link.x > FX(232 - r));
    }
    return true;
}

bool isRaftFlag(int flag)
{
    return flag == mfRAFT || flag == mfRAFT_BRANCH;
}

void do_lens(void)
{
    if (DrunkcBbtn() && G.lensclk == 0 &&
        (G.lenscnt > 0 || (zc_rule(Q, qr_ENABLEMAGIC) ? G.dmagic + G.magic > 0
                                                       : G.drupy + G.rupies > 0))) {
        if (G.lenscnt) {
            --G.lenscnt;
        } else {
            if (zc_rule(Q, qr_ENABLEMAGIC)) {
                if (!(G.magicdrainclk % LENSDRAINSPEED))
                    G.magic -= LENSDRAINAMOUNT * G.magicdrainrate;
            } else {
                G.drupy -= LENSDRAINAMOUNT / 2;
            }
            G.lenscnt = 4;
        }
        G.lensclk = 3;
    }
}

/* ── Hopping, swimming, rafting ─────────────────────────────────────────── */

void link_do_hopping(void)
{
    if (G.bwpn == iLens && G.L.itemclk == 0)
        do_lens();

    if ((G.L.hopclk & 0xFF) == 0xFF) {      /* swimming */
        if (G.L.diveclk > 0)
            --G.L.diveclk;
        else if (DrunkrAbtn())
            G.L.diveclk = 80;

        if (!(ix() & 7) && !(iy() & 7)) {
            G.L.action = LA_SWIMMING;
            G.L.hopclk = 0;
        } else {
            linkstep();
            if (G.L.diveclk <= 30 || (G.frame & 1)) {
                switch (G.link.dir) {
                case UP:    G.link.y -= FX(1); break;
                case DOWN:  G.link.y += FX(1); break;
                case LEFT:  G.link.x -= FX(1); break;
                case RIGHT: G.link.x += FX(1); break;
                }
            }
        }
    } else {                                /* hopping in or out */
        if (G.link.dir < LEFT ? !(ix() & 7) && !(iy() & 15) : !(ix() & 15) && !(iy() & 7)) {
            G.L.action = LA_NONE;
            G.L.hopclk = 0;
            G.L.diveclk = 0;
            if (iswater(MAPDATA(ix(), iy() + 8)))
                G.L.action = LA_SWIMMING;   /* hopped in */
        } else {
            linkstep();
            linkstep();
            int xofs = ix() & 15;
            int yofs = iy() & 15;
            int s = 1 + (G.frame & 1);
            switch (G.link.dir) {
            case UP:
                if (yofs < 3 || yofs > 13)
                    G.link.y -= FX(1);
                else
                    G.link.y -= FX(s);
                break;
            case DOWN:
                if (yofs < 3 || yofs > 13)
                    G.link.y += FX(1);
                else
                    G.link.y += FX(s);
                break;
            case LEFT:
                if (xofs < 3 || xofs > 13)
                    G.link.x -= FX(1);
                else
                    G.link.x -= FX(s);
                break;
            case RIGHT:
                if (xofs < 3 || xofs > 13)
                    G.link.x += FX(1);
                else
                    G.link.x += FX(s);
                break;
            }
        }
    }
}

void link_do_rafting(void)
{
    if (G.bwpn == iLens && G.L.itemclk == 0)
        do_lens();

    linkstep();
    if (!(ix() & 15) && !(iy() & 15)) {
        int x = ix(), y = iy();
        int dir = G.link.dir;
        if (MAPFLAG(x, y) == mfRAFT_BRANCH) {
            if (dir != DOWN && DrunkUp() && isRaftFlag(link_nextflag(x, y, UP))) {
                G.link.dir = UP;
                goto skip;
            }
            if (dir != UP && DrunkDown() && isRaftFlag(link_nextflag(x, y, DOWN))) {
                G.link.dir = DOWN;
                goto skip;
            }
            if (dir != RIGHT && DrunkLeft() && isRaftFlag(link_nextflag(x, y, LEFT))) {
                G.link.dir = LEFT;
                goto skip;
            }
            if (dir != LEFT && DrunkRight() && isRaftFlag(link_nextflag(x, y, RIGHT))) {
                G.link.dir = RIGHT;
                goto skip;
            }
        }

        if (!isRaftFlag(link_nextflag(x, y, dir))) {
            if (dir < LEFT) {
                if (isRaftFlag(link_nextflag(x, y, RIGHT)))
                    G.link.dir = RIGHT;
                else if (isRaftFlag(link_nextflag(x, y, LEFT)))
                    G.link.dir = LEFT;
                else if (G.link.y > FX(0) && G.link.y < FX(160))
                    G.L.action = LA_NONE;
            } else {
                if (isRaftFlag(link_nextflag(x, y, DOWN)))
                    G.link.dir = DOWN;
                else if (isRaftFlag(link_nextflag(x, y, UP)))
                    G.link.dir = UP;
                else if (G.link.x > FX(0) && G.link.x < FX(240))
                    G.L.action = LA_NONE;
            }
        }
    }

skip:
    switch (G.link.dir) {
    case UP:    G.link.y -= FX(1); break;
    case DOWN:  G.link.y += FX(1); break;
    case LEFT:  G.link.x -= FX(1); break;
    case RIGHT: G.link.x += FX(1); break;
    }
}

/* ── Walking ────────────────────────────────────────────────────────────── */

/* the four ways, as movelink tries them */
static bool wf_up(void)    { return link_walkflag(ix(), iy() + 8 - lsteps[iy() & 7], 2, UP); }
static bool wf_down(void)  { return link_walkflag(ix(), iy() + 15 + lsteps[iy() & 7], 2, DOWN); }
static bool wf_left(void)  { return link_walkflag(ix() - lsteps[ix() & 7], iy() + 8, 1, LEFT); }
static bool wf_right(void) { return link_walkflag(ix() + 15 + lsteps[ix() & 7], iy() + 8, 1, RIGHT); }

void link_movelink(void)
{
    int xoff = ix() & 7;
    int yoff = iy() & 7;
    int push = G.L.pushing;
    G.L.pushing = 0;

    if (G.L.diveclk > 0) {
        --G.L.diveclk;
    } else if (G.L.action == LA_SWIMMING) {
        if (DrunkrAbtn())
            G.L.diveclk = 80;
    }

    if (G.L.action == LA_RAFTING) {
        link_do_rafting();
        if (G.L.action == LA_RAFTING)
            return;
    }

    if (link_can_attack() && current_item(itype_sword) > 0 && G.L.swordclk == 0 && DrunkrAbtn()) {
        G.L.action = LA_ATTACKING;
        G.L.attack = wSword;
        G.L.attackclk = 0;
        sfx(SFX_SWORD, pan(ix()));
    }

    /* (wx, wy: worked out, not used) */

    if (G.bwpn == iLens && G.L.itemclk == 0) {
        do_lens();
    } else if (link_can_attack() && G.L.itemclk == 0 && DrunkrBbtn()) {
        if (G.bwpn == iWand) {
            G.L.action = LA_ATTACKING;
            G.L.attack = wWand;
            G.L.attackclk = 0;
        } else if (G.bwpn == iHammer && !(G.L.action == LA_ATTACKING && G.L.attack == wHammer)) {
            G.L.action = LA_ATTACKING;
            G.L.attack = wHammer;
            G.L.attackclk = 0;
        } else if (link_startwpn(G.bwpn)) {
            if (G.L.action == LA_CASTING) {
                return;
            } else {
                G.L.action = LA_ATTACKING;
                G.L.attackclk = 0;
                G.L.attack = wNone;          /* (ZC: none) */
                if (G.bwpn == iBrang || G.bwpn == iMBrang || G.bwpn == iFBrang)
                    G.L.attack = wBrang;
            }
        }
    }

    if (G.L.attackclk || G.L.action == LA_ATTACKING) {
        if (!G.L.inlikelike && G.L.attackclk > 4 && (G.L.attackclk & 3) == 0) {
            if (xoff == 0) {
                if (DrunkUp())
                    G.link.dir = UP;
                if (DrunkDown())
                    G.link.dir = DOWN;
            }
            if (yoff == 0) {
                if (DrunkLeft())
                    G.link.dir = LEFT;
                if (DrunkRight())
                    G.link.dir = RIGHT;
            }
        }
        if (link_doattack())
            return;
        G.L.action = LA_NONE;
        G.L.attackclk = 0;
    }

    if (G.L.action == LA_WALKING) {
        if (!DrunkUp() && !DrunkDown() && !DrunkLeft() && !DrunkRight() && !G.L.autostep) {
            G.L.action = LA_NONE;
            return;
        }
        G.L.autostep = false;
        if (xoff || yoff) {
            /* (ZC tests int(x) & 8 for up and down, then does the same) */
            if (G.link.dir == UP) {
                if (!wf_up())
                    link_movedir(UP);
                else
                    G.L.action = LA_NONE;
            }
            if (G.link.dir == DOWN) {
                if (!wf_down())
                    link_movedir(DOWN);
                else
                    G.L.action = LA_NONE;
            }
            if (G.link.dir == LEFT) {
                if (!wf_left())
                    link_movedir(LEFT);
                else
                    G.L.action = LA_NONE;
            }
            if (G.link.dir == RIGHT) {
                if (!wf_right())
                    link_movedir(RIGHT);
                else
                    G.L.action = LA_NONE;
            }
            return;
        }
    }

    if (G.L.action != LA_SWIMMING && G.L.action != LA_CASTING)
        G.L.action = LA_NONE;

    bool freeform = zc_rule(Q, qr_FREEFORM);
    if (is_dungeon() && (G.link.x <= FX(26) || G.link.x >= FX(214)) && !freeform)
        goto LEFTRIGHT;

    /* make it easier to get in left & right doors */
    if (is_dungeon() && DrunkLeft() && G.link.x == FX(32) && G.link.y == FX(80) && !wf_left()) {
        link_movedir(LEFT);
        return;
    }
    if (is_dungeon() && DrunkRight() && G.link.x == FX(208) && G.link.y == FX(80) && !wf_right()) {
        link_movedir(RIGHT);
        return;
    }

    if (DrunkUp()) {
        if (xoff) {
            if (G.link.dir != UP && G.link.dir != DOWN) {
                if (xoff > 2 && xoff < 6)
                    link_movedir(G.link.dir);
                else if (xoff >= 6)
                    link_movedir(RIGHT);
                else if (xoff >= 1)
                    link_movedir(LEFT);
            }
        } else {
            /* (ZC: the same either way, isdungeon() or int(x) & 8) */
            if (!wf_up()) {
                link_movedir(UP);
                return;
            }
            if (!DrunkLeft() && !DrunkRight()) {
                G.L.pushing = push + 1;
                G.link.dir = UP;
                if (G.L.action != LA_SWIMMING)
                    linkstep();
                return;
            } else {
                goto LEFTRIGHT;
            }
        }
        return;
    }

    if (DrunkDown()) {
        if (xoff) {
            if (G.link.dir != UP && G.link.dir != DOWN) {
                if (xoff > 2 && xoff < 6)
                    link_movedir(G.link.dir);
                else if (xoff >= 6)
                    link_movedir(RIGHT);
                else if (xoff >= 1)
                    link_movedir(LEFT);
            }
        } else {
            if (!wf_down()) {
                link_movedir(DOWN);
                return;
            }
            if (!DrunkLeft() && !DrunkRight()) {
                G.L.pushing = push + 1;
                G.link.dir = DOWN;
                if (G.L.action != LA_SWIMMING)
                    linkstep();
                return;
            } else {
                goto LEFTRIGHT;
            }
        }
        return;
    }

LEFTRIGHT:
    if (is_dungeon() && (G.link.y <= FX(26) || G.link.y >= FX(134)) && !freeform)
        return;

    if (DrunkLeft()) {
        if (yoff) {
            if (G.link.dir != LEFT && G.link.dir != RIGHT) {
                if (yoff > 2 && yoff < 6)
                    link_movedir(G.link.dir);
                else if (yoff >= 6)
                    link_movedir(DOWN);
                else if (yoff >= 1)
                    link_movedir(UP);
            }
        } else {
            if (!wf_left()) {
                link_movedir(LEFT);
            } else if (!DrunkUp() && !DrunkDown()) {
                G.L.pushing = push + 1;
                G.link.dir = LEFT;
                if (G.L.action != LA_SWIMMING)
                    linkstep();
                return;
            }
        }
        return;
    }

    if (DrunkRight()) {
        if (yoff) {
            if (G.link.dir != LEFT && G.link.dir != RIGHT) {
                if (yoff > 2 && yoff < 6)
                    link_movedir(G.link.dir);
                else if (yoff >= 6)
                    link_movedir(DOWN);
                else if (yoff >= 1)
                    link_movedir(UP);
            }
        } else {
            if (!wf_right()) {
                link_movedir(RIGHT);
            } else if (!DrunkUp() && !DrunkDown()) {
                G.L.pushing = push + 1;
                G.link.dir = RIGHT;
                if (G.L.action != LA_SWIMMING)
                    linkstep();
                return;
            }
        }
    }
}

void link_movedir(int d)
{
    if (G.L.inlikelike)
        return;
    int dx = 0, dy = 0;
    int xstep = lsteps[ix() & 7];
    int ystep = lsteps[iy() & 7];
    if (Q->combos[MAPDATA(ix() + 7, iy() + 8)].type == cWALKSLOW) {
        if (d < LEFT) {
            if (ystep > 1) {
                G.L.skipstep = (G.L.skipstep ^ 1) & 0xFF;
                ystep = G.L.skipstep;
            }
        } else {
            if (xstep > 1) {
                G.L.skipstep = (G.L.skipstep ^ 1) & 0xFF;
                xstep = G.L.skipstep;
            }
        }
    }
    switch (d) {
    case UP:    dy -= ystep; break;
    case DOWN:  dy += ystep; break;
    case LEFT:  dx -= xstep; break;
    case RIGHT: dx += xstep; break;
    }
    G.link.dir = d;
    linkstep();
    if (G.L.action != LA_SWIMMING)
        G.L.action = LA_WALKING;
    spr_move_xy(&G.link, FX(dx), FX(dy));
}

/* d: ZC's uint8_t (0-3 here) */
bool link_walkflag(int wx, int wy, int cnt, int d)
{
    d &= 0xFF;
    if (G.blockpath && wy < 88)
        return true;

    if (G.mblock2.clk && sp_hit_rect(&G.mblock2, wx, wy, d <= DOWN ? 16 : 1, 1))
        return true;

    if (is_dungeon() && G.scr < 128 && wy < 40 &&
        (G.link.x != FX(120) || _walkflag(120, 24, 2)) && !zc_rule(Q, qr_FREEFORM))
        return true;

    bool wf = _walkflag(wx, wy, cnt);

    if (G.L.action == LA_SWIMMING) {
        if (!wf) {
            G.L.hopclk = 16;                /* hop out of the water */
        } else {
            bool wtrx = iswater(MAPDATA(wx, wy));
            bool wtrx8 = iswater(MAPDATA(ix() + 8, wy));
            if ((d >= LEFT && wtrx) || (d <= DOWN && wtrx && wtrx8)) {
                G.L.hopclk = 0xFF;          /* swim */
                return false;
            }
        }
    } else if (G.L.ladderx + G.L.laddery) {     /* ladder is being used */
        int ladderx = G.L.ladderx, laddery = G.L.laddery;
        if ((d & 2) == G.L.ladderdir) {         /* same direction */
            switch (d) {
            case UP:
                if (iy() <= laddery)
                    return _walkflag(ladderx, laddery - 8, 1) ||
                           _walkflag(ladderx + 8, laddery - 8, 1);
                /* fall through */
            case DOWN:
                if ((wy & 0xF0) == laddery)
                    return false;
                break;
            default:
                if ((wx & 0xF0) == ladderx)
                    return false;
            }

            if (d <= DOWN)
                return _walkflag(ladderx, wy, 1) || _walkflag(ladderx + 8, wy, 1);
            return _walkflag(wx & 0xF8, wy, 1) && _walkflag((wx & 0xF8) + 8, wy, 1);
        }
        return true;                        /* different dir */
    } else if (wf) {
        /* see if it's a good spot for the ladder or for swimming */
        bool wtrx = iswater(MAPDATA(wx, wy));
        bool wtrx8 = iswater(MAPDATA(ix() + 8, wy));
        bool flgx, flgx8;

        /* check if he can swim */
        if (current_item(itype_flippers)) {
            if ((d >= LEFT && wtrx) || (d <= DOWN && wtrx && wtrx8)) {
                G.L.hopclk = 16;
                return false;
            }
        }

        /* check if he can use the ladder */
        if (can_use_item(itype_ladder, i_ladder) && ((tmpscr->flags & fLADDER) || is_dungeon())) {
            /* add ladder combos */
            wtrx = isstepable(MAPDATA(wx, wy));
            wtrx8 = isstepable(MAPDATA(ix() + 8, wy));
            flgx = _walkflag(wx, wy, 1) && !wtrx;
            flgx8 = _walkflag(ix() + 8, wy, 1) && !wtrx8;

            if ((d >= LEFT && wtrx) || (d <= DOWN && ((wtrx && !flgx8) || (wtrx8 && !flgx)))) {
                if (iy() + 15 < wy || iy() + 8 > wy)
                    G.L.ladderdir = UP;
                else
                    G.L.ladderdir = LEFT;

                if (G.L.ladderdir == UP) {
                    G.L.ladderx = ix() & 0xF8;
                    G.L.laddery = wy & 0xF0;
                } else {
                    G.L.ladderx = wx & 0xF0;
                    G.L.laddery = iy() & 0xF8;
                }
                return false;
            }
        }
    }
    return wf;
}

/* ── Blocks, locks ──────────────────────────────────────────────────────── */

void link_checkpushblock(void)
{
    if (ix() & 15)
        return;

    int bx = ix() & 0xF0;
    int by = iy() & 0xF0;
    int dir = G.link.dir;
    switch (dir) {
    case UP:
        if (G.link.y < FX(16))
            return;
        break;
    case DOWN:
        if (G.link.y > FX(128))
            return;
        by += 16;
        break;
    case LEFT:
        if (G.link.x < FX(32))
            return;
        bx -= 16;
        if (iy() & 8)
            by += 16;
        break;
    case RIGHT:
        if (G.link.x > FX(208))
            return;
        bx += 16;
        if (iy() & 8)
            by += 16;
        break;
    }

    int f = MAPFLAG(bx, by);
    int t = Q->combos[MAPDATA(bx, by)].type;

    if ((t == cPUSH_WAIT || t == cPUSH_HW || t == cPUSH_HW2) && (G.L.pushing < 16 || hasMainGuy()))
        return;
    if ((t == cPUSH_HEAVY || t == cPUSH_HW) && current_item(itype_bracelet) < 1)
        return;
    if ((t == cPUSH_HEAVY2 || t == cPUSH_HW2) && current_item(itype_bracelet) < 2)
        return;

    if (zc_rule(Q, qr_HESITANTPUSHBLOCKS) && G.L.pushing < 4)
        return;

    bool doit = false;

    if (((f == mfPUSHUD || f == mfPUSHUDNS || f == mfPUSHUDINS) && dir <= DOWN) ||
        ((f == mfPUSHLR || f == mfPUSHLRNS || f == mfPUSHLRINS) && dir >= LEFT) ||
        ((f == mfPUSHU || f == mfPUSHUNS || f == mfPUSHUINS) && dir == UP) ||
        ((f == mfPUSHD || f == mfPUSHDNS || f == mfPUSHDINS) && dir == DOWN) ||
        ((f == mfPUSHL || f == mfPUSHLNS || f == mfPUSHLINS) && dir == LEFT) ||
        ((f == mfPUSHR || f == mfPUSHRNS || f == mfPUSHRINS) && dir == RIGHT) ||
        f == mfPUSH4 || f == mfPUSH4NS || f == mfPUSH4INS)
        doit = true;

    if (zc_rule(Q, qr_SOLIDBLK)) {
        switch (dir) {
        case UP:    if (_walkflag(bx, by - 8, 2))       doit = false; break;
        case DOWN:  if (_walkflag(bx, by + 24, 2))      doit = false; break;
        case LEFT:  if (_walkflag(bx - 16, by + 8, 2))  doit = false; break;
        case RIGHT: if (_walkflag(bx + 16, by + 8, 2))  doit = false; break;
        }
    }

    switch (dir) {
    case UP:    if (MAPFLAG(bx, by - 8) == mfNOBLOCKS)      doit = false; break;
    case DOWN:  if (MAPFLAG(bx, by + 24) == mfNOBLOCKS)     doit = false; break;
    case LEFT:  if (MAPFLAG(bx - 16, by + 8) == mfNOBLOCKS) doit = false; break;
    case RIGHT: if (MAPFLAG(bx + 16, by + 8) == mfNOBLOCKS) doit = false; break;
    }

    if (doit) {
        if (!G.blockmoving) {
            tmpscr->sflag[(by & 0xF0) + (bx >> 4)] = 0;
            if (G.mblock2.clk <= 0)
                mblock_push(&G.mblock2, FX(bx), FX(by), dir, f);
        }
    }
}

bool usekey(void)
{
    if (!can_use_item(itype_magickey, i_magickey)) {
        if (G.keys == 0)
            return false;
        --G.keys;
    }
    return true;
}

/* the lock block (or boss lock block) he's pushing at, if any */
static bool find_lockblock(int type)
{
    int bx = ix() & 0xF0;
    int bx2 = (ix() + 8) & 0xF0;
    int by = iy() & 0xF0;

    switch (G.link.dir) {
    case UP:
        break;
    case DOWN:
        by += 16;
        break;
    case LEFT:
        bx -= 16;
        if (iy() & 8)
            by += 16;
        bx2 = bx;
        break;
    case RIGHT:
        bx += 16;
        if (iy() & 8)
            by += 16;
        bx2 = bx;
        break;
    }

    if (Q->combos[MAPDATA(bx, by)].type == type || Q->combos[MAPDATA(bx2, by)].type == type)
        return true;
    for (int i = 0; i < 2; i++)
        if (Q->combos[l2_mapdata2(i, bx, by)].type == type ||
            Q->combos[l2_mapdata2(i, bx2, by)].type == type)
            return true;
    return false;
}

void link_checklockblock(void)
{
    bool found = find_lockblock(cLOCKBLOCK);
    if (!found || G.L.pushing < 8)
        return;

    if (!usekey())
        return;
    setmapflag(mLOCKBLOCK);
    remove_lockblocks(G.scr >= 128 ? 1 : 0, true);
    sfx1(SFX_DOOR);
}

void link_checkbosslockblock(void)
{
    bool found = find_lockblock(cBOSSLOCKBLOCK);
    if (!found || G.L.pushing < 8)
        return;

    if (!(G.lvlitems[G.level] & liBOSSKEY))
        return;
    setmapflag(mBOSSLOCKBLOCK);
    remove_bosslockblocks(G.scr >= 128 ? 1 : 0, true);
    sfx1(SFX_DOOR);
}

void link_checklocked(void)
{
    if (!is_dungeon())
        return;
    if (G.L.pushing != 8)
        return;
    int dir = G.link.dir;
    if (tmpscr->door[dir] != dLOCKED && tmpscr->door[dir] != dBOSS)
        return;

    int si = (G.map << 7) + G.scr;
    int di = nextscr(dir);

    /* the doors' bits on this screen and the next */
    static const uint8_t bit_here[4] = { 1, 2, 4, 8 }, bit_there[4] = { 2, 1, 8, 4 };
    switch (dir) {
    case UP:
        if (G.link.y > FX(32) || G.link.x != FX(120))
            return;
        break;
    case DOWN:
        if (G.link.y != FX(128) || G.link.x != FX(120))
            return;
        break;
    case LEFT:
        if (G.link.y != FX(80) || G.link.x != FX(32))
            return;
        break;
    case RIGHT:
        if (G.link.y != FX(80) || G.link.x != FX(208))
            return;
        break;
    }

    if (tmpscr->door[dir] == dLOCKED) {
        if (usekey()) {
            putdoor(0, dir, dUNLOCKED);
            tmpscr->door[dir] = dUNLOCKED;
            G.maps[si] |= bit_here[dir];
            G.maps[di] |= bit_there[dir];
        } else {
            return;
        }
    } else if (tmpscr->door[dir] == dBOSS) {
        if (G.lvlitems[G.level] & liBOSSKEY) {
            putdoor(0, dir, dOPENBOSS);
            tmpscr->door[dir] = dOPENBOSS;
            G.maps[si] |= bit_here[dir];
            G.maps[di] |= bit_there[dir];
        } else {
            return;
        }
    }
    sfx1(SFX_DOOR);
    markBmap(-1);
}

void link_fairycircle(void)
{
    if (G.L.didstuff & did_fairy)
        return;

    if (G.L.fairyclk == 0) {
        G.refill_what = REFILL_LIFE;
        link_StartRefill(REFILL_FAIRY);
        G.L.action = LA_FREEZE;
        G.L.holdclk = 0;
        G.L.hopclk = 0;
    }

    ++G.L.fairyclk;

    if (!link_refill() && ++G.L.holdclk > 80) {
        G.L.action = LA_NONE;
        G.L.didstuff |= did_fairy;
    }
}

int touchcombo(int x, int y)
{
    switch (Q->combos[MAPDATA(x, y)].type) {
    case cBSGRAVE:
    case cGRAVE:
        if (MAPFLAG(x, y))
            break;
        /* fall through */
    case cARMOS:
        return Q->combos[MAPDATA(x, y)].type;
    }
    return 0;
}

void link_checktouchblk(void)
{
    if (!G.L.pushing)
        return;

    int x = ix(), y = iy();
    int tx = 0, ty = -1;
    switch (G.link.dir) {
    case UP:
        if (touchcombo(x, y + 7)) {
            tx = x;
            ty = y + 7;
        } else if (touchcombo(x + 8, y + 7)) {
            tx = x + 8;
            ty = y + 7;
        }
        break;
    case DOWN:
        if (touchcombo(x, y + 16)) {
            tx = x;
            ty = y + 16;
        } else if (touchcombo(x + 8, y + 16)) {
            tx = x + 8;
            ty = y + 16;
        }
        break;
    case LEFT:
        if (touchcombo(x - 1, y + 15)) {
            tx = x - 1;
            ty = y + 15;
        }
        break;
    case RIGHT:
        if (touchcombo(x + 16, y + 15)) {
            tx = x + 16;
            ty = y + 15;
        }
        break;
    }
    if (ty >= 0) {
        ty &= 0xF0;
        tx &= 0xF0;
        int di = ty + (tx >> 4);
        int gc = 0;
        for (int i = 0; i < list_count(&G.guys); ++i)
            if (list_spr(&G.guys, i)->mainguy)
                ++gc;
        if (di < 176 && !G.guygrid[di] && gc < 11) {
            G.guygrid[di] = 1;
            int id = 0;
            switch (Q->combos[MAPDATA(tx, ty)].type) {
            case cARMOS:
                id = eARMOS;
                break;
            case cBSGRAVE:
                tmpscr->data[di]++;
                /* fall through */
            case cGRAVE:
                id = eGHINI2;
                break;
            }
            addenemy(tx, ty + 3, id, 0);
        }
    }
}

/* the combo (or flag) next along cdir, perhaps on the next screen */
static int next_at(int cx, int cy, int cdir, bool flag)
{
    switch (cdir) {
    case UP:    cy -= 16; break;
    case DOWN:  cy += 16; break;
    case LEFT:  cx -= 16; break;
    case RIGHT: cx += 16; break;
    }

    /* off the screen */
    if (cx < 0 || cy < 0 || cx > 255 || cy > 175) {
        int ns = nextscr(cdir);

        /* want actual screen index, not game.maps[] index */
        ns = (ns & 127) + (ns >> 7) * ZC_MAPSCRS;

        switch (cdir) {
        case UP:    cy = 160; break;
        case DOWN:  cy = 0; break;
        case LEFT:  cx = 240; break;
        case RIGHT: cx = 0; break;
        }

        /* from MAPDATA() */
        int cmb = (cy & 0xF0) + (cx >> 4);
        if (cmb > 175)
            return 0;
        if (ns < 0 || ns >= Q->map_count * ZC_MAPSCRS)
            return 0;
        return flag ? Q->screens[ns].sflag[cmb] : Q->screens[ns].data[cmb];
    }

    return flag ? MAPFLAG(cx, cy) : MAPDATA(cx, cy);
}

int link_nextcombo(int cx, int cy, int cdir)
{
    return next_at(cx, cy, cdir, false);
}

int link_nextflag(int cx, int cy, int cdir)
{
    return next_at(cx, cy, cdir, true);
}

/* ── Items ──────────────────────────────────────────────────────────────── */

bool canget(int id)
{
    const int32_t *swordhearts = G.swordhearts;
    if (id == iSword && G.maxlife < swordhearts[0] * HP_PER_HEART)
        return false;
    if (id == iWSword && G.maxlife < swordhearts[1] * HP_PER_HEART)
        return false;
    if (id == iMSword && G.maxlife < swordhearts[2] * HP_PER_HEART)
        return false;
    if (id == iXSword && G.maxlife < swordhearts[3] * HP_PER_HEART)
        return false;
    return true;
}

static const int gambledat[12 * 6] = {
    20, -10, -10, 20, -10, -10, 20, -40, -10, 20, -10, -40,
    50, -10, -10, 50, -10, -10, 50, -40, -10, 50, -10, -40,
    -10, 20, -10, -10, 20, -10, -40, 20, -10, -10, 20, -40,
    -10, 50, -10, -10, 50, -10, -40, 50, -10, -10, 50, -40,
    -10, -10, 20, -10, -10, 20, -10, -40, 20, -40, -10, 20,
    -10, -10, 50, -10, -10, 50, -10, -40, 50, -40, -10, 50
};

/* items.spr(i)->pickup = p (ZC would crash on one that isn't there) */
static void set_pickup(int i, int p)
{
    ZcSprite *s = list_spr(&G.items_list, i);
    if (s)
        s->pickup = p;
}

/* prices[index - 1][0] (index 0: ZC reads before the array; 0 here) */
static int price(int index)
{
    return index >= 1 && index <= 3 ? G.prices[index - 1][0] : 0;
}

void dospecialmoney(int index)
{
    int tmp = G.scr >= 128 ? 1 : 0;
    ZcScreen *s = tscr(tmp);
    switch (s->room) {
    case rINFO:                             /* pay for info */
        if (G.rupies < abs(price(index)))
            return;
        G.drupy -= abs(price(index));
        G.msgstr = index >= 1 && index <= 3 ? Q->infos[s->catchall & 15].str[index - 1] : 0;
        G.msgclk = G.msgpos = 0;
        rectfill(&msg_bmp, 0, 0, 256, 80, 0);
        for (int i = 1; i < 4; i++)
            set_pickup(i, ipDUMMY);
        break;

    case rMONEY:                            /* secret money */
        set_pickup(0, ipDUMMY);
        G.drupy += (G.prices[0][0] = s->catchall);
        putprices(false);
        setmapflag0();
        break;

    case rGAMBLE: {                         /* gamble */
        if (G.rupies < 10)
            return;
        unsigned si = (unsigned)(zc_rand() % 24) * 3;
        for (int i = 0; i < 3; i++)
            G.prices[i][0] = gambledat[si++];
        G.drupy += price(index);
        putprices(true);
        for (int i = 1; i < 4; i++)
            set_pickup(i, ipDUMMY);
        break;
    }

    case rBOMBS:
        if (G.rupies < s->catchall)
            return;
        G.drupy -= s->catchall;
        setmapflag0();
        G.maxbombs += 4;
        G.items[itype_bomb] = (uint8_t)G.maxbombs;
        set_pickup(index, ipDUMMY + ipFADE);
        G.fadeclk = 66;
        G.msgstr = 0;
        clear_msgbuf();
        G.anymsg = false;
        clear_pricesbuf();
        G.anyprice = false;
        select_bwpn(0, 0);
        break;

    case rSWINDLE: {
        ZcSprite *it = list_spr(&G.items_list, index);
        if (it && it->id == iRupy) {
            if (G.rupies < s->catchall)
                return;
            G.drupy -= s->catchall;
        } else {
            if (G.maxlife <= HP_PER_HEART)
                return;
            G.life = imax(G.life - HP_PER_HEART, 0);
            G.maxlife = imax(G.maxlife - HP_PER_HEART, HP_PER_HEART);
        }
        setmapflag0();
        set_pickup(0, ipDUMMY + ipFADE);
        set_pickup(1, ipDUMMY + ipFADE);
        G.fadeclk = 66;
        G.msgstr = 0;
        clear_msgbuf();
        G.anymsg = false;
        clear_pricesbuf();
        G.anyprice = false;
        break;
    }
    }
}

/* an item of a type with levels: the level's bit (instead of the lower
 * ones, unless the quest keeps old items) */
static void get_level(int type, int level)
{
    if (!zc_rule(Q, qr_KEEPOLDITEMS)) {
        if (current_item(type) < level)
            G.items[type] = (uint8_t)(1 << (level - 1));
    } else {
        G.items[type] |= (uint8_t)(1 << (level - 1));
    }
}

void getitem(int id)
{
    switch (id) {
    case iRupy:       ++G.drupy; break;
    case i5Rupies:    G.drupy += 5; break;
    case i20Rupies:   G.drupy += 20; break;
    case i50Rupies:   G.drupy += 50; break;
    case i200Rupies:  G.drupy += 200; break;
    case iWallet500:  G.items[itype_wallet] |= i_swallet; break;
    case iWallet999:  G.items[itype_wallet] |= i_lwallet; break;
    case iBombs:
        G.items[itype_bomb] = (uint8_t)imin(G.items[itype_bomb] + 4, G.maxbombs);
        break;
    case iSBomb:
        G.items[itype_sbomb] = (uint8_t)imin(G.items[itype_sbomb] + 1, G.maxbombs >> 2);
        break;
    case iClock:
        setClock(G.watch = true);
        G.clock_zoras = 0;
        if (zc_rule(Q, qr_TEMPCLOCKS))
            G.clockclk = 0;
        break;
    case iSword:      get_level(itype_sword, i_sword); break;
    case iWSword:     get_level(itype_sword, i_wsword); break;
    case iMSword:     get_level(itype_sword, i_msword); break;
    case iXSword:     get_level(itype_sword, i_xsword); break;
    case iKey:
        if (G.keys < 255)
            ++G.keys;
        break;
    case iBCandle:    get_level(itype_candle, i_bcandle); break;
    case iRCandle:    get_level(itype_candle, i_rcandle); break;
    case iArrow:      get_level(itype_arrow, i_warrow); break;
    case iSArrow:     get_level(itype_arrow, i_sarrow); break;
    case iGArrow:     get_level(itype_arrow, i_garrow); break;
    case iBRing:
        get_level(itype_ring, i_bring);
        if (G.scr < 128 || G.level)
            ringcolor();
        break;
    case iRRing:
        get_level(itype_ring, i_rring);
        if (G.scr < 128 || G.level)
            ringcolor();
        break;
    case iGRing:
        get_level(itype_ring, i_gring);
        if (G.scr < 128 || G.level)
            ringcolor();
        break;
    case iBrang:      get_level(itype_brang, i_wbrang); break;
    case iMBrang:     get_level(itype_brang, i_mbrang); break;
    case iFBrang:     get_level(itype_brang, i_fbrang); break;
    case iBPotion:
        G.items[itype_potion] = (uint8_t)imin(current_item(itype_potion) + 1, 2);
        break;
    case iRPotion:
        G.items[itype_potion] = 2;
        break;
    case iBracelet:   get_level(itype_bracelet, i_bracelet1); break;
    case iRaft:       get_level(itype_raft, i_raft); break;
    case iLadder:     get_level(itype_ladder, i_ladder); break;
    case iBow:        get_level(itype_bow, i_shortbow); break;
    case iBow2:       get_level(itype_bow, i_longbow); break;
    case iBook:       get_level(itype_book, i_book); break;
    case iShield:     get_level(itype_shield, i_largeshield); break;
    case iMShield:    get_level(itype_shield, i_mirrorshield); break;
    case iMKey:       get_level(itype_magickey, i_magickey); break;
    case iMap:        G.lvlitems[G.level] |= liMAP; break;
    case iCompass:    G.lvlitems[G.level] |= liCOMPASS; break;
    case iBossKey:    G.lvlitems[G.level] |= liBOSSKEY; break;
    case iLetter:     get_level(itype_letter, i_letter); break;
    case iBait:       get_level(itype_bait, i_bait); break;
    case iWand:       G.items[itype_wand] |= i_wand; break;
    case iWhistle:    get_level(itype_whistle, i_recorder); break;
    case iFairyStill:
    case iFairyMoving:
        G.life = imin(G.life + 3 * HP_PER_HEART, G.maxlife);
        G.np_heal += 3 * HP_PER_HEART;      /* (netplay: everyone's healed) */
        break;
    case iAmulet:     get_level(itype_amulet, i_amulet1); break;
    case iL2Amulet:   get_level(itype_amulet, i_amulet2); break;
    case iFlippers:   get_level(itype_flippers, i_flippers); break;
    case iBoots:      get_level(itype_boots, i_boots); break;
    case iL2Bracelet: get_level(itype_bracelet, i_bracelet2); break;
    case iHookshot:   get_level(itype_hookshot, i_hookshot); break;
    case iLens:       get_level(itype_lens, i_lens); break;
    case iHammer:     get_level(itype_hammer, i_hammer); break;

    case iMagicC:
        if (G.maxmagic < MAGICPERBLOCK * 8)
            G.maxmagic += MAGICPERBLOCK;
        /* fall through */
    case iSMagic:
        G.dmagic += MAGICPERBLOCK;
        break;
    case iLMagic:
        G.dmagic = MAGICPERBLOCK * 8;
        break;

    case iHCPiece:
        if (++G.hcpieces < 4)
            break;
        G.hcpieces = 0;
        /* fall through */
    case iHeartC:
        if (G.maxlife < (zc_rule(Q, qr_24HC) ? 24 * HP_PER_HEART : 16 * HP_PER_HEART))
            G.maxlife += HP_PER_HEART;
        /* fall through */
    case iHeart:
        G.life = imin(G.life + HP_PER_HEART, G.maxlife);
        G.np_heal += HP_PER_HEART;
        break;
    case iKillAll:
        kill_em_all();
        break;
    case iDinsFire:     get_level(itype_dinsfire, i_dinsfire); break;
    case iFaroresWind:  get_level(itype_faroreswind, i_faroreswind); break;
    case iNayrusLove:   get_level(itype_nayruslove, i_nayruslove); break;
    }

    select_bwpn(0, 0);
    select_awpn();

    switch (id) {
    case iRupy:
    case i5Rupies:
        sfx1(SFX_CHIME);
        break;
    case iHeart:
    case iKey:
        sfx1(SFX_PLINK);
        break;
    case iTriforce:
    case iBigTri:
        break;
    default:
        sfx1(SFX_SCALE);
    }
}

void getdraggeditem(int j)
{
    ZcSprite *it = list_spr(&G.items_list, j);
    if (!it)
        return;
    getitem(it->id);
    items_del(j);
    fix_dragging(j);
}

void link_checkitems(void)
{
    int tmp = G.scr >= 128 ? 1 : 0;
    int index = list_hit_rect(&G.items_list, ix(), iy() + 8, 1, 1);
    if (index == -1)
        return;

    ZcSprite *it = list_spr(&G.items_list, index);
    int pickup = it->pickup;
    int id = it->id;

    if ((pickup & ipTIMER) && it->clk2 < 32)
        if (it->id != iFairyMoving && it->id != iFairyMoving)
            /* wait for it to stop flashing, doesn't check for other items yet */
            return;

    if (pickup & ipENEMY)                   /* item was being carried by enemy */
        G.hasitem = 0;

    if (pickup & ipDUMMY) {                 /* dummy item (usually a rupy) */
        if (pickup & ipMONEY)
            dospecialmoney(index);
        return;
    }

    if (zc_rule(Q, qr_NOPOTIONCOMBINE)) {
        if ((id == iBPotion || id == iRPotion) && current_item(itype_potion))
            return;
    }

    if (pickup & ipCHECK) {                 /* check restrictions */
        switch (tscr(tmp)->room) {
        case rSP_ITEM:                      /* special item */
            if (!canget(id))
                return;
            break;

        case rP_SHOP:                       /* potion shop */
            if (G.msgpos < 72)
                return;
            /* fall through */
        case rSHOP: {                       /* shop */
            if (G.rupies < abs(price(index)))
                return;
            G.drupy -= abs(price(index));
            /* make the other shop items untouchable after you buy something */
            int count = 0;
            for (int i = 0; i < 3; i++)
                if (Q->shops[tscr(tmp)->catchall & 15].item[i])
                    ++count;
            for (int i = 1; i <= count; i++)
                set_pickup(i, ipDUMMY + ipFADE);
            break;
        }
        }
    }

    if (pickup & ipONETIME)                 /* set screen item flag for one-time-only items */
        setmapflag0();

    getitem(id);

    if (pickup & ipHOLDUP) {
        if (G.msgstr) {
            G.msgstr = 0;
            clear_msgbuf();
            clear_pricesbuf();
        }

        G.fadeclk = 66;

        if (id != iBombs || G.L.action == LA_SWIMMING || zc_rule(Q, qr_BOMBHOLDFIX)) {
            /* don't hold up bombs unless swimming or the bomb hold fix quest rule is on */
            if (G.L.action == LA_SWIMMING)
                G.L.action = LA_SWIMHOLD1;
            else
                G.L.action = LA_HOLDING1;

            if (it->twohand) {
                if (G.L.action == LA_SWIMHOLD1)
                    G.L.action = LA_SWIMHOLD2;
                else
                    G.L.action = LA_HOLDING2;
            }

            G.L.holdclk = 130;
            G.L.holditem = id;
            G.freeze_guys = true;
        }

        if (id != iTriforce)
            sfx1(SFX_PICKUP);
        items_del(index);
        fix_dragging(index);
        /* clear up shop stuff */
        if (is_dungeon() == 0 && index != 0) {
            ZcSprite *i0 = list_spr(&G.items_list, 0);
            if (i0 && (i0->pickup & ipDUMMY)) {
                items_del(0);
                fix_dragging(0);
            }
            clear_msgbuf();
            G.anymsg = false;
            clear_pricesbuf();
            G.anyprice = false;
        }
    } else {
        items_del(index);
        fix_dragging(index);
        clear_msgbuf();
        G.anymsg = false;
        clear_pricesbuf();
        G.anyprice = false;
    }
    if (id == iTriforce)
        link_getTriforce(iTriforce);
    if (id == iBigTri)
        getBigTri();
}

/* ── Refilling ──────────────────────────────────────────────────────────── */

void link_StartRefill(int refill_why)
{
    if (!G.L.refilling) {
        G.L.refillclk = 21;
        stop_sfx(SFX_ER);
        sfx_loop(SFX_REFILL, 128, true);
        G.L.refilling = true;
        if (refill_why == REFILL_POTION && !zc_rule(Q, qr_NONBUBBLEMEDICINE))
            G.L.swordclk = 0;
        if (refill_why == REFILL_FAIRY && !zc_rule(Q, qr_NONBUBBLEFAIRIES))
            G.L.swordclk = 0;
        if (refill_why == REFILL_TRIFORCE && !zc_rule(Q, qr_NONBUBBLETRIFORCE))
            G.L.swordclk = 0;
    }
}

bool link_refill(void)
{
    if (!G.L.refilling)
        return false;
    ++G.L.refillclk;
    int speed = zc_rule(Q, qr_FASTFILL) ? 6 : 22;
    if (G.L.refillclk % speed == 0) {
        switch (G.refill_what) {
        case REFILL_LIFE:
            G.life = imin(G.maxlife, G.life + HP_PER_HEART / 2);
            G.np_heal += HP_PER_HEART / 2;
            if (G.life >= G.maxlife) {
                G.life = G.maxlife;
                kill_sfx();
                sfx1(SFX_MSG);
                G.L.refilling = false;
                return false;
            }
            break;
        case REFILL_MAGIC:
            G.magic = imin(G.maxmagic, G.magic + MAGICPERBLOCK / 4);
            if (G.magic >= G.maxmagic) {
                G.magic = G.maxmagic;
                kill_sfx();
                sfx1(SFX_MSG);
                G.L.refilling = false;
                return false;
            }
            break;
        case REFILL_ALL:
            G.life = imin(G.maxlife, G.life + HP_PER_HEART / 2);
            G.np_heal += HP_PER_HEART / 2;
            G.magic = imin(G.maxmagic, G.magic + MAGICPERBLOCK / 2);
            if (G.life >= G.maxlife && G.magic >= G.maxmagic) {
                G.life = G.maxlife;
                G.magic = G.maxmagic;
                kill_sfx();
                sfx1(SFX_MSG);
                G.L.refilling = false;
                return false;
            }
            break;
        }
    }
    return true;
}

/* ── The rest ───────────────────────────────────────────────────────────── */

void link_reset_hookshot(void)
{
    if (G.L.action != LA_RAFTING)
        G.L.action = LA_NONE;
    G.hookshot_frozen = false;
    G.hookshot_used = false;
    G.pull_link = false;
    G.add_chainlink = false;
    G.del_chainlink = false;
    G.hs_fix = false;
    /* (as ZC: the count goes down as it goes, so half of them) */
    for (int i = 0; i < list_count(&G.chainlinks); i++)
        list_del(&G.chainlinks, list_idFirst(&G.chainlinks, wHSChain));
    G.hs_xdist = 0;
    G.hs_ydist = 0;
}

void link_reset_ladder(void)
{
    G.L.ladderx = G.L.laddery = 0;
}

/* the hookshot (and its chain) go along with him on a conveyor */
static void move_hookshot(int dx, int dy)
{
    G.hs_startx += dx;
    G.hs_starty += dy;
    for (int i = 0; i < list_count(&G.chainlinks); i++) {
        ZcSprite *c = list_spr(&G.chainlinks, i);
        c->x += FX(dx);
        c->y += FX(dy);
    }
    if (list_idFirst(&G.Lwpns, wHookshot) > -1) {
        ZcSprite *h = list_spr(&G.Lwpns, list_idFirst(&G.Lwpns, wHookshot));
        h->x += FX(dx);
        h->y += FX(dy);
    }
    if (list_idFirst(&G.Lwpns, wHSHandle) > -1) {
        ZcSprite *h = list_spr(&G.Lwpns, list_idFirst(&G.Lwpns, wHSHandle));
        h->x += FX(dx);
        h->y += FX(dy);
    }
}

void link_check_conveyor(void)
{
    if (G.L.action == LA_CASTING || G.L.inlikelike)
        return;
    if (G.conveyclk <= 0) {
        static const int8_t px[4] = { 4, 11, 4, 11 }, py[4] = { 12, 12, 15, 15 };
        G.L.conveyor_flags = 0;
        G.is_on_conveyor = false;
        for (int i = 0; i < 4; i++) {
            int ctype = Q->combos[MAPDATA(ix() + px[i], iy() + py[i])].type;
            if (ctype >= cCVUP && ctype <= cCVRIGHT)
                G.L.conveyor_flags |= 1 << (ctype - cCVUP);
            if (G.L.conveyor_flags != 0)
                G.is_on_conveyor = true;
        }
        for (int i = 0; i < 4; i++) {
            if (!((G.L.conveyor_flags >> i) & 1))
                continue;
            switch (i) {
            case 0:
                if (!link_walkflag(ix(), iy() + 8 - 2, 2, UP)) {
                    G.link.y = G.link.y - FX(2);
                    move_hookshot(0, -2);
                }
                break;
            case 1:
                if (!link_walkflag(ix(), iy() + 15 + 2, 2, DOWN)) {
                    G.link.y = G.link.y + FX(2);
                    move_hookshot(0, 2);
                }
                break;
            case 2:
                if (!link_walkflag(ix() - lsteps[ix() & 7], iy() + 8, 1, LEFT)) {
                    G.link.x = G.link.x - FX(2);
                    move_hookshot(-2, 0);
                }
                break;
            case 3:
                if (!link_walkflag(ix() + 15 + 2, iy() + 8, 1, RIGHT)) {
                    G.link.x = G.link.x + FX(2);
                    move_hookshot(2, 0);
                }
                break;
            }
        }
    }
}

void link_setNayrusLoveShieldClk(int newclk)
{
    G.L.NayrusLoveShieldClk = newclk;
    if (list_idCount(&G.decorations, dNAYRUSLOVESHIELD) == 0) {
        ZcSprite *d = add_decoration(DC_NAYRUSLOVESHIELD, LinkX(), LinkY(), dNAYRUSLOVESHIELD, 0);
        if (d)
            d->misc = 0;
        d = add_decoration(DC_NAYRUSLOVESHIELD, LinkX(), LinkY(), dNAYRUSLOVESHIELD, 0);
        if (d)
            d->misc = 1;
    }
}

int LinkNayrusLoveShieldClk(void)
{
    return G.L.NayrusLoveShieldClk;
}

/* ── zelda.cpp: the magic being cast, the hookshot's chain ─────────────── */

/* the pixels of a tile that aren't 0 (unpack_tile, for Farore's Wind's
 * dust: one particle each) */
static int tile_ink(int tile)
{
    if (tile < 0 || tile >= Q->tile_count)
        return 0;
    const uint8_t *p = &Q->tiles[(size_t)tile * ZC_TILE_BYTES];
    int n = 0;
    for (int i = 0; i < ZC_TILE_BYTES; i++)
        n += ((p[i] & 15) != 0) + ((p[i] >> 4) != 0);
    return n;
}

void do_magic_casting(void)
{
    int style = Q->init.linkwalkstyle;
    int ltile = 0, lflip = 0;
    switch (G.magictype) {
    case mgc_none:
        G.magiccastclk = 0;
        break;

    case mgc_dinsfire: {
        int flamemax = 32;
        if (G.magiccastclk == 0) {
            ZcSprite *w1 = add_weapon(&G.Lwpns, LinkX(), LinkY(), wPhantom, pDINSFIREROCKET, 0, UP);
            if (w1)
                w1->step = FX(4);
            linktile(&G.link.tile, &G.link.flip, ls_hold2, G.link.dir, style);
            G.casty = fx_toi(G.link.y);
        }
        if (G.magiccastclk == 64) {
            ZcSprite *w1 = add_weapon(&G.Lwpns, LinkX(), FX(-32), wPhantom, pDINSFIREROCKETRETURN,
                                      0, DOWN);
            if (w1)
                w1->step = FX(4);
            linktile(&G.link.tile, &G.link.flip, ls_hold2, G.link.dir, style);
            G.castnext = false;
        }
        if (G.castnext) {
            linktile(&G.link.tile, &G.link.flip, ls_cast, G.link.dir, style);
            for (int flamecounter = -(flamemax / 2) + 1; flamecounter < (flamemax / 2) + 1;
                 flamecounter++) {
                ZcSprite *w = add_weapon(&G.Lwpns, LinkX(), LinkY(), wFire, 3,
                                         8 * DAMAGE_MULTIPLIER, 0);
                if (w) {
                    w->step = FX(2);
                    w->angular = true;
                    w->angle = flamecounter * ZC_PI / (flamemax / 2);
                }
            }
            G.castnext = false;
            G.magiccastclk = 128;
        }

        if ((G.magiccastclk++) == 226)
            G.magictype = mgc_none;
        break;
    }

    case mgc_faroreswind:
        if (G.magiccastclk == 0) {
            linktile(&ltile, &lflip, ls_stab, DOWN, style);
            /* (linktilebuf: ltile, unpacked; see 96) */
            CAST_TEMPX = fx_toi(G.link.x);
            CAST_TEMPY = fx_toi(G.link.y);
            linktile(&G.link.tile, &G.link.flip, ls_pound, DOWN, style);
        }
        if (G.magiccastclk >= 0 && G.magiccastclk < 64) {
            LinkSetX(CAST_TEMPX + ((zc_rand() % 3) - 1));
            LinkSetY(CAST_TEMPY + ((zc_rand() % 3) - 1));
        }
        if (G.magiccastclk == 64) {
            LinkSetX(CAST_TEMPX);
            LinkSetY(CAST_TEMPY);
            linktile(&G.link.tile, &G.link.flip, ls_stab, DOWN, style);
        }
        if (G.magiccastclk == 96) {
            link_setDontDraw(true);
            /* a pFaroresWindDust for each of his pixels: there are no
             * particles here, but their rand()s are taken as ZC takes them
             * (rand() % 96 for its clock, rand() for its angle) */
            linktile(&ltile, &lflip, ls_stab, DOWN, style);
            int n = tile_ink(ltile);
            for (int k = 0; k < n; k++) {
                (void)(zc_rand() % 96);
                (void)zc_rand();
            }
        }
        if ((G.magiccastclk++) == 226) {
            restart_level();
            G.magictype = mgc_none;
            link_setDontDraw(false);
        }
        break;

    case mgc_nayruslove:
        if (G.magiccastclk == 0) {
            ZcSprite *w1 = add_weapon(&G.Lwpns, LinkX(), LinkY(), wPhantom, pNAYRUSLOVEROCKET1, 0,
                                      LEFT);
            if (w1)
                w1->step = FX(4);
            w1 = add_weapon(&G.Lwpns, LinkX(), LinkY(), wPhantom, pNAYRUSLOVEROCKET2, 0, RIGHT);
            if (w1)
                w1->step = FX(4);
            linktile(&G.link.tile, &G.link.flip, ls_cast, G.link.dir, style);
            G.castx = fx_toi(G.link.x);
        }
        if (G.magiccastclk == 64) {
            zfix a = LinkX(), b = FX(256) - LinkX();
            int d = fx_toi((a > b ? a : b) + FX(32));
            ZcSprite *w1 = add_weapon(&G.Lwpns, LinkX() - FX(d), LinkY(), wPhantom,
                                      pNAYRUSLOVEROCKETRETURN1, 0, RIGHT);
            if (w1)
                w1->step = FX(4);
            w1 = add_weapon(&G.Lwpns, LinkX() + FX(d), LinkY(), wPhantom, pNAYRUSLOVEROCKETRETURN2,
                            0, LEFT);
            if (w1)
                w1->step = FX(4);
            linktile(&G.link.tile, &G.link.flip, ls_cast, G.link.dir, style);
            G.castnext = false;
        }
        if (G.castnext) {
            linktile(&G.link.tile, &G.link.flip, ls_hold2, G.link.dir, style);
            link_setNayrusLoveShieldClk(512);
            G.castnext = false;
            G.magiccastclk = 128;
        }

        if ((G.magiccastclk++) == 160)
            G.magictype = mgc_none;
        break;

    default:
        G.magiccastclk = 0;
        break;
    }
}

void update_hookshot(void)
{
    int hs_x, hs_y, hs_dx, hs_dy;
    int dist_bx, dist_by, hs_w;
    ZcList *cl = &G.chainlinks;
    list_animate(cl);

    /* find out where the head is and make it easy to reference */
    int head = list_idFirst(&G.Lwpns, wHookshot);
    if (head <= -1)
        return;
    ZcSprite *h = list_spr(&G.Lwpns, head);
    hs_x = fx_toi(h->x);
    hs_y = fx_toi(h->y);
    hs_dx = hs_x - G.hs_startx;
    hs_dy = hs_y - G.hs_starty;
    bool horiz = G.link.dir > DOWN;

    if (h->misc == 0) {                     /* extending */
        if (list_count(cl) < HOOKSHOT_LINKS) {  /* extending chain */
            if (abs(hs_dx) >= G.hs_xdist + 8) {
                G.hs_xdist = abs(hs_x - G.hs_startx);
                add_weapon(cl, FX(hs_x), FX(hs_y), wHSChain, 0, 0, G.link.dir);
            } else if (abs(hs_dy) >= G.hs_ydist + 8) {
                G.hs_ydist = abs(hs_y - G.hs_starty);
                add_weapon(cl, FX(hs_x), FX(hs_y), wHSChain, 0, 0, G.link.dir);
            }
        } else {                            /* stretching chain */
            int n = list_count(cl);
            dist_bx = (abs(hs_dx) - 8 * n) / (n + 1);
            dist_by = (abs(hs_dy) - 8 * n) / (n + 1);
            hs_w = 8;
            if (hs_dx < 0) {
                dist_bx = 0 - dist_bx;
                hs_w = -8;
            }
            if (hs_dy < 0) {
                dist_by = 0 - dist_by;
                hs_w = -8;
            }
            for (int counter = 0; counter < list_count(cl); counter++) {
                if (horiz)                  /* chain is moving horizontally */
                    list_spr(cl, counter)->x =
                        FX(G.hs_startx + hs_w + dist_bx + counter * (hs_w + dist_bx));
                else
                    list_spr(cl, counter)->y =
                        FX(G.hs_starty + hs_w + dist_by + counter * (hs_w + dist_by));
            }
        }
    } else if (h->misc == 1) {              /* retracting */
        int n = list_count(cl);
        dist_bx = (abs(hs_dx) - 8 * n) / (n + 1);
        dist_by = (abs(hs_dy) - 8 * n) / (n + 1);
        hs_w = 8;
        if (hs_dx < 0) {
            dist_bx = 0 - dist_bx;
            hs_w = -8;
        }
        if (hs_dy < 0) {
            dist_by = 0 - dist_by;
            hs_w = -8;
        }
        if (horiz) {                        /* chain is moving horizontally */
            if (abs(hs_dx) - 8 * list_count(cl) > 0) {  /* chain is stretched */
                for (int counter = 0; counter < list_count(cl); counter++)
                    list_spr(cl, counter)->x =
                        FX(G.hs_startx + hs_w + dist_bx + counter * (hs_w + dist_bx));
            } else if (abs(hs_x - G.hs_startx) <= G.hs_xdist - 8) {
                G.hs_xdist = abs(hs_x - G.hs_startx);
                if (G.pull_link == false)
                    list_del(cl, list_idLast(cl, wHSChain));
                else
                    list_del(cl, list_idFirst(cl, wHSChain));
            }
        } else {                            /* chain is moving vertically */
            if (abs(hs_dy) - 8 * list_count(cl) > 0) {  /* chain is stretched */
                for (int counter = 0; counter < list_count(cl); counter++)
                    list_spr(cl, counter)->y =
                        FX(G.hs_starty + hs_w + dist_by + counter * (hs_w + dist_by));
            } else if (abs(hs_y - G.hs_starty) <= G.hs_ydist - 8) {
                G.hs_ydist = abs(hs_y - G.hs_starty);
                if (G.pull_link == false)
                    list_del(cl, list_idLast(cl, wHSChain));
                else
                    list_del(cl, list_idFirst(cl, wHSChain));
            }
        }
    }
}
