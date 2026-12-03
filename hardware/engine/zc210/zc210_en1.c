/*
 * Zelda Classic 2.10's enemies, part 1 (guys.cpp in reference/zc210-libretro,
 * eFire up to ePolsVoice): eFire, eArmos (and removearmos), eGhini,
 * eTektite, eItemFairy, ePeahat, eLeever, eGel, eZol, eGelTrib, eZolTrib,
 * eWallM, eTrap, eTrap2, eRock, eFBall, eTrigger, eNPC, eZora, eStalfos,
 * eGibdo, eBubble, eRope, eKeese, eVire, eKeeseTrib, eVireTrib.
 *
 * See zc210_spr.h for how the C++ became C.  Every one of these derives
 * from enemy directly.
 */
#include "zc210_int.h"
#include <math.h>

#define PI 3.14159265358979323846

/* NEEDED from elsewhere (not yet in the headers) */
int pan(int x);                     /* zc_sys.cpp: the sound's pan for an x */
extern const ZcBmp sb_bmp;          /* zelda.cpp's scrollbuf (zc210.c's, static there) */

/* ── helpers ─────────────────────────────────────────────────────────── */

static inline bool newtiles(void) { return zc_rule(Q, qr_NEWENEMYTILES); }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* the animation frame most draw()s work out first */
static int f2_of(const ZcSprite *e)
{
    return newtiles() ? (e->clk / (e->frate / 4)) : ((e->clk >= (e->frate >> 1)) ? 1 : 0);
}

/* guys.add(new eFoo(x, y, id, clk)) */
static void add_guy(void (*init)(ZcSprite *, zfix, zfix, int, int), zfix x, zfix y, int id, int clk)
{
    ZcSprite *s = spr_new();
    init(s, x, y, id, clk);
    list_add(&G.guys, s);
}

/* Ewpns.add(new weapon(x, y, id, type, pow, dir)) */
static void add_eweapon(zfix x, zfix y, int id, int type, int pow, int dir)
{
    ZcSprite *w = spr_new();
    wpn_init(w, x, y, id, type, pow, dir);
    list_add(&G.Ewpns, w);
}

/* swap(a, b) */
static inline void iswap(int32_t *a, int32_t *b)
{
    int32_t t = *a;
    *a = *b;
    *b = t;
}

/* tmpscr->data[i] as ZC reads it: past the end, data runs into sflag and
 * cset (as here); data[-1] is the last two of secretflag. */
static int tmpscr_data_raw(int i)
{
    if (i >= 0 && i < 176)
        return tmpscr->data[i];
    if (i >= 176 && i < 176 + 88) {
        int b = (i - 176) * 2;
        return tmpscr->sflag[b] | (tmpscr->sflag[b + 1] << 8);
    }
    if (i >= 176 + 88 && i < 176 + 176) {
        int b = (i - 176 - 88) * 2;
        return tmpscr->cset[b] | (tmpscr->cset[b + 1] << 8);
    }
    if (i == -1)
        return tmpscr->secretflag[126] | (tmpscr->secretflag[127] << 8);
    return 0;
}

static bool iswater_safe(int combo)
{
    return combo < ZC_MAXCOMBOS && iswater(combo);
}

/* the 8 directions from atan2(y - Link.y, Link.x - x) */
static int dir8_to_link(const ZcSprite *e)
{
    double ddir = atan2(fx_tod(e->y - G.link.y), fx_tod(G.link.x - e->x));
    if ((ddir <= (((-5) * PI) / 8)) && (ddir > (((-7) * PI) / 8)))
        return L_DOWN;
    else if ((ddir <= (((-3) * PI) / 8)) && (ddir > (((-5) * PI) / 8)))
        return DOWN;
    else if ((ddir <= (((-1) * PI) / 8)) && (ddir > (((-3) * PI) / 8)))
        return R_DOWN;
    else if ((ddir <= (((1) * PI) / 8)) && (ddir > (((-1) * PI) / 8)))
        return RIGHT;
    else if ((ddir <= (((3) * PI) / 8)) && (ddir > (((1) * PI) / 8)))
        return R_UP;
    else if ((ddir <= (((5) * PI) / 8)) && (ddir > (((3) * PI) / 8)))
        return UP;
    else if ((ddir <= (((7) * PI) / 8)) && (ddir > (((5) * PI) / 8)))
        return L_UP;
    else
        return LEFT;
}

/* the new-tiles offsets: up/down/left/right (+ diagonals) */
static void dir_tile4(ZcSprite *e, int d)
{
    switch (d) {
    case UP:     e->flip = 0; break;
    case DOWN:   e->flip = 0; e->tile += 4; break;
    case LEFT:   e->flip = 0; e->tile += 8; break;
    case RIGHT:  e->flip = 0; e->tile += 12; break;
    }
}

static void dir_tile8(ZcSprite *e, int d)
{
    switch (d) {
    case UP:     e->flip = 0; break;
    case DOWN:   e->flip = 0; e->tile += 4; break;
    case LEFT:   e->flip = 0; e->tile += 8; break;
    case RIGHT:  e->flip = 0; e->tile += 12; break;
    case L_UP:   e->flip = 0; e->tile += 20; break;
    case R_UP:   e->flip = 0; e->tile += 24; break;
    case L_DOWN: e->flip = 0; e->tile += 28; break;
    case R_DOWN: e->flip = 0; e->tile += 32; break;
    }
}

/* the floaters' (dir - 8): "directions get screwed up after 8.  *shrug*" */
static void dir_tile_floater(ZcSprite *e)
{
    switch (e->dir - 8) {
    case UP:     e->flip = 0; break;                 //u
    case L_UP:   e->flip = 0; e->tile += 4; break;   //d
    case L_DOWN: e->flip = 0; e->tile += 8; break;   //l
    case LEFT:   e->flip = 0; e->tile += 12; break;  //r
    case R_DOWN: e->flip = 0; e->tile += 20; break;  //ul
    case DOWN:   e->flip = 0; e->tile += 24; break;  //ur
    case R_UP:   e->flip = 0; e->tile += 28; break;  //dl
    case RIGHT:  e->flip = 0; e->tile += 32; break;  //dr
    }
}

/* ── eFire ───────────────────────────────────────────────────────────── */

void eFire_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_FIRE;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 1580;
        e->frate = 16;
    } else
        e->dummy_int[0] = e->tile;
}

static void eFire_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);
    e->dir = dir8_to_link(e);
    if (newtiles()) {
        dir_tile8(e, e->dir);
        e->tile += f2;
    } else
        e->flip = f2 ? 1 : 0;
    en_draw(e, b);
}

const EnClass ec_eFire = { .draw = eFire_draw };

/* ── removearmos, eArmos ─────────────────────────────────────────────── */

void removearmos(int ax, int ay)
{
    ax &= 0xF0;
    ay &= 0xF0;
    int cd = (ax >> 4) + ay;
    int f = MAPFLAG(ax, ay);

    if (Q->combos[tmpscr->data[cd]].type != cARMOS)
        return;
    tmpscr->data[cd] = tmpscr->undercombo;
    tmpscr->cset[cd] = tmpscr->undercset;
    tmpscr->sflag[cd] = 0;

    switch (f) {
    case mfARMOS_SECRET:
        tmpscr->data[cd] = tmpscr->secretcombo[sSTAIRS];
        tmpscr->cset[cd] = tmpscr->secretcset[sSTAIRS];
        tmpscr->sflag[cd] = tmpscr->secretflag[sSTAIRS];
        if (!G.nosecretsounds)
            sfx1(SFX_SECRET);
        break;

    case mfARMOS_ITEM:
        if (!getmapflag0()) {
            additem(ax, ay, tmpscr->catchall, (ipONETIME + ipBIGRANGE)
                    | ((tmpscr->flags3 & fHOLDITEM) ? ipHOLDUP : 0));
            if (!G.nosecretsounds)
                sfx1(SFX_SECRET);
        }
        break;
    }
    putcombo(&sb_bmp, ax, ay, tmpscr->data[cd], tmpscr->cset[cd]);
}

void eArmos_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)clk;
    en_init(e, x, y, id, 0);
    e->cls = EC_ARMOS;
    if (newtiles())
        e->dummy_int[0] = G.nets + 680;
    else
        e->dummy_int[0] = e->tile;
    e->fromstatue = true;
    e->superman = 1;
    e->fading = fade_flicker;
    e->step = fx_d((zc_rand() & 1) ? 1.5 : .5);
    e->count_enemy = false;
    if (!en_canmove3(e, DOWN, FX(8), spw_none))
        e->dir = -1;
    else {
        e->dir = DOWN;
        e->clk3 = (int)(13.0 / fx_tod(e->step));
    }
}

static bool eArmos_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->misc)
        ev_constant_walk3(e, en_d(e)->rate, en_d(e)->homing, 0);
    else if (++e->clk2 > 60) {
        e->misc = 1;
        e->superman = 0;
        e->fading = 0;
        removearmos(fx_toi(e->x), fx_toi(e->y));
        e->clk = -1;
        e->clk2 = 0;
        if (e->dir == -1) {
            e->dir = 0;
            e->y &= 0xF00000;
        }
    }
    return en_animate(e, index);
}

static void eArmos_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        if (e->step > FX(1))
            e->tile += 20;
        if (e->misc)
            e->tile += f2;
    } else {
        if (e->dir == UP)
            e->tile += 2;
        if (e->misc)
            e->tile += f2 ? 1 : 0;
    }
    en_draw(e, b);
}

const EnClass ec_eArmos = { .animate = eArmos_animate, .draw = eArmos_draw };

/* ── eGhini ──────────────────────────────────────────────────────────── */

void eGhini_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_GHINI;
    if (e->id == eGHINI2 && zc_rule(Q, qr_PHANTOMGHINI2))
        e->drawstyle = 1;
    if (newtiles())
        e->dummy_int[0] = G.nets + 620;
    else
        e->dummy_int[0] = e->tile;
    if (en_d(e)->misc1) {
        e->fading = fade_flicker;
        e->count_enemy = false;
        e->dir = 12;
        e->movestatus = 1;
        e->clk = 0;
    }
    e->frate = 256;        // don't use frate, allow clk to go up past 160
    e->foobyte = 0;
    e->c = 0;
}

static bool eGhini_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (en_d(e)->misc1 == 0 && e->clk >= 0)
        ev_constant_walk3(e, en_d(e)->rate, en_d(e)->homing, 0);
    if (en_d(e)->misc1) {
        if (e->misc) {
            if (e->clk > 160)
                e->misc = 2;
            ev_floater_walk7(e, (e->misc == 1) ? 0 : 4, 12, fx_d(0.625), fx_d(0.0625), 10, 120, 10);
        } else if (e->clk >= 60) {
            e->misc = 1;
            e->clk3 = 32;
            e->fading = 0;
            int gi = (fx_toi(e->y) & 0xF0) + (fx_toi(e->x) >> 4);
            if (gi >= 0 && gi < 176)
                G.guygrid[gi] = 0;
        }
    }

    int nx = spr_real_x(e, e->x);
    int ny = spr_real_y(e, e->y);
    if (e->ox != nx || e->oy != ny)
        ++e->c;
    if (e->c == 4)
        e->c = 0;
    e->dummy_int[1] = e->c;     // fix for BSZ style...
    e->ox = nx;
    e->oy = ny;

    return en_animate(e, index);
}

static void eGhini_draw(ZcSprite *e, const ZcBmp *b)
{
    if ((e->id == eGHINI2) && (zc_rule(Q, qr_GHINI2BLINK)) && (e->clk & 1))
        return;
    e->tile = e->dummy_int[0];
    if (newtiles()) {
        if (e->id == eGHINI2) {
            e->tile += 20;
            dir_tile_floater(e);
        } else
            dir_tile4(e, e->dir);
        e->tile += e->dummy_int[1];
    } else {
        switch (e->dir) {
        case 8:
        case 9:
        case UP:
            ++e->tile;
            e->flip = 0;
            break;
        case 15:
            ++e->tile;
            e->flip = 1;
            break;
        case 10:
        case 11:
        case RIGHT:
            e->flip = 1;
            break;
        default:
            e->flip = 0;
            break;
        }
    }
    en_draw(e, b);
}

static void eGhini_kickbucket(ZcSprite *e)
{
    e->hp = -1000;              // don't call death_sfx()
}

const EnClass ec_eGhini = { .animate = eGhini_animate, .draw = eGhini_draw,
                            .kickbucket = eGhini_kickbucket };

/* ── eTektite ────────────────────────────────────────────────────────── */

void eTektite_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_TEKTITE;
    e->dir = DOWN;
    e->misc = 1;
    e->clk = -15;
    if (!G.BSZ)
        e->clk *= zc_rand() % 3 + 1;

    // avoid divide by 0 errors
    if (en_d(e)->misc1 == 0)
        en_d(e)->misc1 = 24;
    if (en_d(e)->misc2 == 0)
        en_d(e)->misc2 = 3;
    if (newtiles())
        e->dummy_int[0] = G.nets + 760;
    else
        e->dummy_int[0] = e->tile;
}

static bool eTektite_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->clk >= 0 && !e->stunclk && (!G.watch || e->misc == 0))
        switch (e->misc) {
        case 0:                                     // normal
            if (!(zc_rand() % en_d(e)->misc1)) {
                e->misc = 1;
                e->clk2 = 32;
            }
            break;

        case 1:                                     // waiting to pounce
            if (--e->clk2 <= 0) {
                int r = zc_rand();
                e->misc = 2;
                e->step = fx_d(-2.5);               // initial speed
                e->clk3 = (r & 1) + 2;              // left or right
                e->clk2start = e->clk2 = (r & 31) + 10;   // flight time
                if (e->y < FX(32))
                    e->clk2 += 2;                   // make them come down from top of screen
                if (e->y > FX(112))
                    e->clk2 -= 2;                   // make them go back up
                e->cstart = e->c = 9 - ((r & 31) >> 3);   // time before gravity kicks in
            }
            break;

        case 2:                                     // in flight
            ev_move(e, e->step);
            if (e->step > 0) {                      //going down
                if (COMBOTYPE(fx_toi(e->x + FX(8)), fx_toi(e->y + FX(16))) == cNOJUMPZONE)
                    e->step = 0 - e->step;
            } else if (e->step < 0) {
                if (COMBOTYPE(fx_toi(e->x + FX(8)), fx_toi(e->y)) == cNOJUMPZONE)
                    e->step = 0 - e->step;
            }

            if (e->clk3 == LEFT) {
                if (COMBOTYPE(fx_toi(e->x), fx_toi(e->y + FX(8))) == cNOJUMPZONE)
                    e->clk3 ^= 1;
            } else {
                if (COMBOTYPE(fx_toi(e->x + FX(16)), fx_toi(e->y + FX(8))) == cNOJUMPZONE)
                    e->clk3 ^= 1;
            }
            --e->c;
            if (e->c < 0 && e->step < fx_d(2.5))
                e->step += fx_d(.5);
            if (e->x <= FX(16))
                e->clk3 = RIGHT;
            if (e->x >= FX(224))
                e->clk3 = LEFT;
            e->x += FX((e->clk3 == LEFT) ? -1 : 1);
            if ((--e->clk2 <= 0 && e->y >= FX(16)) || e->y >= FX(144)) {
                if (zc_rand() % en_d(e)->misc2)      //land and wait
                    e->clk = e->misc = 0;
                else {                              //land and jump again
                    e->misc = 1;
                    e->clk2 = 0;
                }
            }
            break;
        }                                           // switch

    if (e->stunclk && (e->clk & 31) == 1)
        e->clk = 0;
    return en_animate(e, index);
}

static void eTektite_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    int tempy = fx_toi(e->yofs);
    int f2 = f2_of(e);
    e->flip = 0;
    e->shadowtile = Q->weapons[iwShadow].tile;
    if (newtiles()) {
        if (e->misc == 0)
            e->shadowtile += f2;
        else if (e->misc != 1)
            e->shadowtile += 2;
    } else {
        if (e->misc == 0)
            e->shadowtile += f2 ? 1 : 0;
        else if (e->misc != 1)
            ++e->shadowtile;
    }
    e->yofs += FX(8);
    if (e->misc == 2)
        e->yofs += FX(imax(0, imin(e->clk2start - e->clk2, e->clk2)));
    en_drawshadow(e, b, translucent);
    e->yofs = FX(tempy);
}

static void eTektite_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        if (e->step < 0) {                          //up
            switch (e->clk3) {
            case LEFT:  e->flip = 0; e->tile += 20; break;
            case RIGHT: e->flip = 0; e->tile += 24; break;
            }
        } else if (e->step == 0) {
            switch (e->clk3) {
            case LEFT:  e->flip = 0; e->tile += 8; break;
            case RIGHT: e->flip = 0; e->tile += 12; break;
            }
        } else {                                    //down
            switch (e->clk3) {
            case LEFT:  e->flip = 0; e->tile += 28; break;
            case RIGHT: e->flip = 0; e->tile += 32; break;
            }
        }
        if (e->id == eBTEK)
            e->tile += 40;

        if (e->misc == 0)
            e->tile += f2;
        else if (e->misc != 1)
            e->tile += 2;
    } else {
        if (e->misc == 0)
            e->tile += f2 ? 1 : 0;
        else if (e->misc != 1)
            ++e->tile;
    }
    en_draw(e, b);
}

const EnClass ec_eTektite = { .animate = eTektite_animate, .draw = eTektite_draw,
                              .drawshadow = eTektite_drawshadow };

/* ── eItemFairy ──────────────────────────────────────────────────────── */

void eItemFairy_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_ITEMFAIRY;
    e->hp = guysbuf[eITEMFAIRY].hp;
    e->step = FX(guysbuf[eITEMFAIRY].step) / 100;
    e->frate = guysbuf[eITEMFAIRY].frate;
    e->superman = 1;
    e->dir = 8;
    e->hxofs = 1000;
    e->mainguy = false;
    e->count_enemy = false;
}

static bool eItemFairy_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->clk > 32)
        e->misc = 1;
    bool w = G.watch;
    G.watch = false;
    en_variable_walk_8(e, e->misc ? 3 : 0, 8, spw_floater);
    G.watch = w;
    return en_animate(e, index);
}

static void eItemFairy_draw(ZcSprite *e, const ZcBmp *b)
{
    (void)e;
    (void)b;
}

const EnClass ec_eItemFairy = { .animate = eItemFairy_animate, .draw = eItemFairy_draw };

/* ── ePeahat ─────────────────────────────────────────────────────────── */

void ePeahat_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_PEAHAT;
    ev_floater_walk7(e, e->misc ? 4 : 0, 8, fx_d(0.625), fx_d(0.0625), 10, 80, 16);
    e->dir = 8;
    e->movestatus = 1;
    e->moving_superman = (en_d(e)->flags & guy_sbombonly) ? 2 : 1;
    if (newtiles())
        e->dummy_int[0] = G.nets + 720;
    else
        e->dummy_int[0] = e->tile;
    e->c = 0;
    e->dummy_int[1] = 0;
    e->foobyte = 0;
}

static bool ePeahat_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->stunclk == 0 && e->clk > 96)
        e->misc = 1;
    ev_floater_walk7(e, e->misc ? 4 : 0, 8, fx_d(0.625), fx_d(0.0625), 10, 80, 16);
    e->superman = (e->movestatus) ? e->moving_superman : 0;
    e->stunclk = 0;

    int nx = spr_real_x(e, e->x);
    int ny = spr_real_y(e, e->y);
    if (e->ox != nx || e->oy != ny)
        ++e->c;
    if (newtiles()) {
        if (e->c == 4)
            e->c = 0;
        e->dummy_int[1] = e->c;     // fix for BSZ style...
        e->foobyte = 0;
    } else {
        if (e->c >= 2) {
            e->foobyte ^= 1;        // fix for BSZ style...
            e->c = 0;
        }
    }
    e->ox = nx;
    e->oy = ny;

    return en_animate(e, index);
}

/* (ePeahat, eKeese, eKeeseTrib: the same) */
static void floater_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    int tempy = fx_toi(e->yofs);
    e->flip = 0;
    e->shadowtile = Q->weapons[iwShadow].tile + e->foobyte + e->dummy_int[1];
    e->yofs += FX(8);
    e->yofs += FX(fx_toi(fx_div(e->step, fx_d(0.0625))));
    en_drawshadow(e, b, translucent);
    e->yofs = FX(tempy);
}

static void ePeahat_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (newtiles())
        dir_tile_floater(e);
    e->tile += e->foobyte;
    e->tile += e->dummy_int[1];
    en_draw(e, b);
}

static int ePeahat_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx;
    (void)wpny;
    if (e->dying || e->clk < 0 || e->hclk > 0)
        return 0;
    if (e->superman && !(wpnId == wSBomb && e->superman == 2)   // vulnerable to super bombs
        // fire boomerang, for nailing peahats
        && !(wpnId == wBrang && current_item(itype_brang) == 3))
        return 0;

    switch (wpnId) {
    case wPhantom:
        return 0;
    case wLitBomb:
    case wLitSBomb:
    case wBait:
    case wWhistle:
    case wWind:
        return 0;
    case wBrang:
        if (!(en_d(e)->flags & guy_bhit)) {
            if (current_item(itype_brang) == 3) {
                e->stunclk = 160;
                e->clk2 = 0;
                e->movestatus = 0;
                e->misc = 0;
                e->clk = 0;
                e->step = 0;
            }
            break;
        }
        /* fall through */
    default:
        e->hp -= power;
        e->hclk = 33;
        if ((e->dir & 2) == (wpnDir & 2))
            e->sclk = (wpnDir << 8) + 16;
    }
    if (((wpnId == wBrang) || (zc_rule(Q, qr_NOFLASHDEATH))) && e->hp <= 0)
        e->fading = fade_blue_poof;
    sfx(SFX_EHIT, pan(fx_toi(e->x)));
    return 1;
}

const EnClass ec_ePeahat = { .animate = ePeahat_animate, .draw = ePeahat_draw,
                             .drawshadow = floater_drawshadow, .takehit = ePeahat_takehit };

/* ── eLeever ─────────────────────────────────────────────────────────── */

void eLeever_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_LEEVER;
    if (en_d(e)->misc1 == 0) {
        e->misc = -1;
        e->clk -= 16;
    }
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 1460;
        e->frate = 16;
    } else
        e->dummy_int[0] = e->tile;
    e->temprule = newtiles();
}

static bool eLeever_canplace(ZcSprite *e, int d)
{
    int nx = fx_toi(LinkX());
    int ny = fx_toi(LinkY());

    if (d < LEFT)
        ny &= 0xF0;
    else
        nx &= 0xF0;

    switch (d) {
    case UP:
        ny -= 32;
        break;
    case DOWN:
        ny += 32;
        if (FX(ny) - LinkY() < FX(32))
            ny += 16;
        break;
    case LEFT:
        nx -= 32;
        break;
    case RIGHT:
        nx += 32;
        if (FX(nx) - LinkX() < FX(32))
            nx += 16;
        break;
    }
    if (m_walkflag(nx, ny, spw_halfstep))       /*none*/
        return false;
    e->x = FX(nx);
    e->y = FX(ny);
    e->dir = d ^ 1;
    return true;
}

static bool eLeever_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->clk >= 0 && !en_slide(e))
        switch (en_d(e)->misc1) {
        case 0:
            switch (e->misc) {
            case -1: {
                int active = 0;
                for (int i = 0; i < list_count(&G.guys); i++)
                    if (list_spr(&G.guys, i)->id == e->id && list_spr(&G.guys, i)->misc >= 0)
                        ++active;
                if (active < 2)
                    e->misc = 0;
            }
            break;

            case 0: {
                int s = 0;
                for (int i = 0; i < list_count(&G.guys); i++)
                    if (list_spr(&G.guys, i)->id == e->id && list_spr(&G.guys, i)->misc == 1)
                        ++s;
                if (s > 0)
                    break;
                int d = zc_rand() & 1;
                if (LinkDir() >= LEFT)
                    d += 2;
                if (eLeever_canplace(e, d) || eLeever_canplace(e, d ^ 1)) {
                    e->misc = 1;
                    e->clk2 = 0;
                    e->clk = 0;
                }
            }
            break;

            case 1:
                if (++e->clk2 > 16)
                    e->misc = 2;
                break;
            case 2:
                if (++e->clk2 > 24)
                    e->misc = 3;
                break;
            case 3:
                if (e->stunclk)
                    break;
                if (e->scored)
                    e->dir ^= 1;
                if (!en_canmove1(e, e->dir))
                    e->misc = 4;
                else
                    ev_move(e, fx_d(0.5));
                break;

            case 4:
                if (--e->clk2 == 16) {
                    e->misc = 5;
                    e->clk = 8;
                }
                break;
            case 5:
                if (--e->clk2 == 0)
                    e->misc = 0;
                break;
            }                                       // switch(misc)
            break;

        default:
            e->step = fx_d(0.167);
            ++e->clk2;
            if (e->clk2 < 32)
                e->misc = 1;
            else if (e->clk2 < 48)
                e->misc = 2;
            else if (e->clk2 < 300) {
                e->misc = 3;
                e->step = fx_d(en_d(e)->step / 100.0);
            } else if (e->clk2 < 316)
                e->misc = 2;
            else if (e->clk2 < 412)
                e->misc = 1;
            else if (e->clk2 < 540) {
                e->misc = 0;
                e->step = 0;
            } else
                e->clk2 = 0;
            if (e->clk2 == 48)
                e->clk = 0;
            en_variable_walk(e, en_d(e)->rate, en_d(e)->homing, 0);
        }                                           // switch(d->misc1)

    e->hxofs = (e->misc >= 2) ? 0 : 1000;
    return en_animate(e, index);
}

static void eLeever_draw(ZcSprite *e, const ZcBmp *b)
{
    e->cs = en_d(e)->cset;
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);
    bool f4 = ((e->clk / 5) & 1);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        if (e->id == eBLEV)
            e->tile += 60;
        switch (e->misc) {
        case -1:
        case 0:
            return;
        case 1:
        case 5:
            e->cs = en_d(e)->misc2;
            break;
        case 2:
        case 4:
            e->tile += 20;
            break;
        case 3:
            e->tile += 40;
            break;
        }
        e->tile += f2;
    } else {
        switch (e->misc) {
        case -1:
        case 0:
            return;
        case 1:
        case 5:
            e->tile += (f2) ? 1 : 0;
            e->cs = en_d(e)->misc2;
            break;
        case 2:
        case 4:
            e->tile += 2;
            break;
        case 3:
            e->tile += (f4) ? 4 : 3;
            break;
        }
    }
    en_draw(e, b);
}

const EnClass ec_eLeever = { .animate = eLeever_animate, .draw = eLeever_draw };

/* ── eGel, eZol, eGelTrib, eZolTrib ──────────────────────────────────── */

void eGel_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_GEL;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 200;
        e->frate = e->frate * 2;
    } else
        e->dummy_int[0] = e->tile;
    e->clk2 = -1;
    if (e->id >= 0x1000)
        e->count_enemy = false;
    e->hxsz = e->hysz = 14;
}

/* eGel's and eGelTrib's: the walking, or the split from a Zol */
static void gel_walk(ZcSprite *e)
{
    if (e->clk >= 0)
        switch (e->id >> 12) {
        case 0:
            en_halting_walk(e, en_d(e)->rate, en_d(e)->homing, spw_none, en_d(e)->hrate,
                            ((zc_rand() & 7) << 3) + 2);
            break;
        case 1:
            if (e->misc == 1) {
                e->dir = UP;
                e->step = FX(8);
            }
            if (e->misc <= 2) {
                ev_move(e, e->step);
                if (!en_canmove3(e, e->dir, 0, 0))
                    e->dir = DOWN;
            }
            if (e->misc == 3) {
                if (en_canmove3(e, RIGHT, FX(16), 0))
                    e->x += FX(16);
            }
            ++e->misc;
            break;
        case 2:
            if (e->misc == 1) {
                e->dir = DOWN;
                e->step = FX(8);
            }
            if (e->misc <= 2)
                ev_move(e, e->step);
            if (e->misc == 3) {
                if (en_canmove3(e, LEFT, FX(16), 0))
                    e->x -= FX(16);
            }
            ++e->misc;
            break;
        }
    if (e->misc >= 4) {
        e->id &= 0xFFF;
        e->step = fx_d(en_d(e)->step / 100.0);
        if (e->x < FX(32))
            e->x = FX(32);
        if (e->x > FX(208))
            e->x = FX(208);
        if (e->y < FX(32))
            e->y = FX(32);
        if (e->y > FX(128))
            e->y = FX(128);
    }
}

static bool eGel_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    gel_walk(e);
    return en_animate(e, index);
}

/* the draw of eGel, eZol, eGelTrib, eZolTrib, eGibdo's new tiles ... */
static void walker_draw(ZcSprite *e, const ZcBmp *b)
{
    int f2 = f2_of(e);

    e->tile = e->dummy_int[0];

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
    } else
        e->tile += f2 ? 1 : 0;
    en_draw(e, b);
}

const EnClass ec_eGel = { .animate = eGel_animate, .draw = walker_draw };

void eZol_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_ZOL;
    e->clk2 = -1;
    if (newtiles())
        e->dummy_int[0] = G.nets + 220;
    else
        e->dummy_int[0] = e->tile;
}

static bool eZol_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->hp > 0 && e->hp < guysbuf[eGEL + 1].hp && !en_slide(e)) {
        add_guy(eGel_init, e->x, e->y, eGEL + 0x1000, -21);
        add_guy(eGel_init, e->x, e->y, eGEL + 0x2000, -22);
        return true;
    } else
        en_halting_walk(e, en_d(e)->rate, en_d(e)->homing, spw_none, en_d(e)->hrate,
                        (zc_rand() & 7) << 4);
    return en_animate(e, index);
}

/* eZol's and eZolTrib's */
static int zol_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    int ret = en_takehit(e, wpnId, power, wpnx, wpny, wpnDir);
    if (e->sclk)
        e->sclk += 128;
    return ret;
}

const EnClass ec_eZol = { .animate = eZol_animate, .draw = walker_draw, .takehit = zol_takehit };

void eGelTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_GELTRIB;
    e->clk4 = 0;
    e->clk2 = -1;
    if (e->id >= 0x1000)
        e->count_enemy = false;
    e->hxsz = e->hysz = 14;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 240;
        e->frate = e->frate * 2;
    } else
        e->dummy_int[0] = e->tile;
}

static bool eGelTrib_animate(ZcSprite *e, int index)
{
    ++e->clk4;
    if (e->dying)
        return ev_Dead(e, -1);
    gel_walk(e);
    if (e->clk4 == 256) {
        int kids = list_count(&G.guys);
        if (zc_rule(Q, qr_OLDTRIBBLES))
            add_guy(eZol_init, e->x, e->y, eZOL, -21);
        else
            add_guy(eZolTrib_init, e->x, e->y, eZOLTRIB, -21);
        ZcSprite *k = list_spr(&G.guys, kids);
        if (k)
            k->count_enemy = e->count_enemy;
        return true;
    }
    return en_animate(e, index);
}

const EnClass ec_eGelTrib = { .animate = eGelTrib_animate, .draw = walker_draw };

void eZolTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_ZOLTRIB;
    e->clk2 = -1;
    if (newtiles())
        e->dummy_int[0] = G.nets + 260;
    else
        e->dummy_int[0] = e->tile;
}

static bool eZolTrib_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->hp > 0 && e->hp < guysbuf[eGELTRIB + 1].hp && !en_slide(e)) {
        add_guy(eGelTrib_init, e->x, e->y, eGELTRIB + 0x1000, -21);
        add_guy(eGelTrib_init, e->x, e->y, eGELTRIB + 0x2000, -22);
        return true;
    } else
        en_halting_walk(e, en_d(e)->rate, en_d(e)->homing, spw_none, en_d(e)->hrate,
                        (zc_rand() & 7) << 4);
    return en_animate(e, index);
}

const EnClass ec_eZolTrib = { .animate = eZolTrib_animate, .draw = walker_draw,
                              .takehit = zol_takehit };

/* ── eWallM ──────────────────────────────────────────────────────────── */

void eWallM_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_WALLM;
    e->haslink = false;
    if (newtiles())
        e->dummy_int[0] = G.nets + 1000;
    else
        e->dummy_int[0] = e->tile;
}

static void eWallM_wallm_crawl(ZcSprite *e)
{
    e->hxofs = 0;
    if (en_slide(e))
        return;
    if (e->dying || G.watch || (!e->haslink && e->stunclk))
        return;
    ++e->clk2;
    e->misc = (e->clk2 / 40) + 1;
    switch (e->misc) {
    case 1:
    case 2:
        iswap(&e->dir, &e->clk3);
        ev_move(e, e->step);
        iswap(&e->dir, &e->clk3);
        break;
    case 3:
    case 4:
    case 5:
        ev_move(e, e->step);
        break;
    case 6:
    case 7:
        iswap(&e->dir, &e->clk3);
        e->dir ^= 1;
        ev_move(e, e->step);
        e->dir ^= 1;
        iswap(&e->dir, &e->clk3);
        break;
    default:
        e->misc = 0;
        break;
    }
}

/* (never called in ZC 2.10) */
void eWallM_grablink(ZcSprite *e)
{
    e->haslink = true;
    e->superman = 1;
}

static bool eWallM_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    e->hxofs = 1000;
    if (e->misc == 0) {
        if (G.frame - G.wallm_load_clk > 80 && !G.watch && e->clk >= 0) {
            int wall = link_on_wall();
            int wallm_cnt = 0;
            for (int i = 0; i < list_count(&G.guys); i++)
                if (list_spr(&G.guys, i)->id == eWALLM) {
                    int m = list_spr(&G.guys, i)->misc;
                    if (m && list_spr(&G.guys, i)->clk3 == (wall ^ 1))
                        ++wallm_cnt;
                }
            if (wall > 0) {
                --wall;
                e->misc = 1;
                e->clk2 = 0;
                e->clk3 = wall ^ 1;
                G.wallm_load_clk = G.frame;
                if (wall <= DOWN) {
                    if (LinkDir() == LEFT)
                        e->dir = RIGHT;
                    else
                        e->dir = LEFT;
                } else {
                    if (LinkDir() == UP)
                        e->dir = DOWN;
                    else
                        e->dir = UP;
                }
                switch (wall) {
                case UP:    e->y = 0; break;
                case DOWN:  e->y = FX(160); break;
                case LEFT:  e->x = 0; break;
                case RIGHT: e->x = FX(240); break;
                }
                switch (e->dir) {
                case UP:
                    e->y = LinkY() + FX(48) - FX((wallm_cnt & 1) * 12);
                    e->flip = wall & 1;
                    break;
                case DOWN:
                    e->y = LinkY() - FX(48) + FX((wallm_cnt & 1) * 12);
                    e->flip = ((wall & 1) ^ 1) + 2;
                    break;
                case LEFT:
                    e->x = LinkX() + FX(48) - FX((wallm_cnt & 1) * 12);
                    e->flip = (wall == UP ? 2 : 0) + 1;
                    break;
                case RIGHT:
                    e->x = LinkX() - FX(48) + FX((wallm_cnt & 1) * 12);
                    e->flip = (wall == UP ? 2 : 0);
                    break;
                }
            }
        }
    } else
        eWallM_wallm_crawl(e);
    return en_animate(e, index);
}

static void eWallM_draw(ZcSprite *e, const ZcBmp *b)
{
    int f2 = f2_of(e);
    int tempdir = 0;

    e->tile = e->dummy_int[0];

    switch (e->misc) {
    case 1:
    case 2:
        tempdir = e->clk3;
        break;
    case 3:
    case 4:
    case 5:
        tempdir = e->dir;
        break;
    case 6:
    case 7:
        tempdir = e->clk3 ^ 1;
        break;
    }
    if (newtiles()) {
        dir_tile4(e, tempdir);
        if (!e->haslink)
            e->tile += f2;
    } else {
        if (!e->haslink)
            e->tile += f2 ? 1 : 0;
    }
    if (e->misc > 0)
        en_masked_draw(e, b, 16, 72, 224, 144);
}

const EnClass ec_eWallM = { .animate = eWallM_animate, .draw = eWallM_draw };

/* ── eTrap, eTrap2 ───────────────────────────────────────────────────── */

void eTrap_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_TRAP;
    e->ox = fx_toi(e->x);       //original x
    e->oy = fx_toi(e->y);       //original y
    e->mainguy = false;
    e->count_enemy = false;
    if (newtiles())
        e->dummy_int[0] = G.nets + 420;
    else
        e->dummy_int[0] = e->tile;
    e->dummy_int[1] = 0;
}

static bool eTrap_trapmove(ZcSprite *e, int ndir)
{
    if (zc_rule(Q, qr_MEANTRAPS)) {
        if (tmpscr->flags2 & fFLOATTRAPS)
            return ev_canmove7(e, ndir, FX(1), spw_floater, 0, 0, 15, 15);
        return ev_canmove7(e, ndir, FX(1), spw_water, 0, 0, 15, 15);
    }

    if (e->oy == 80 && ndir < LEFT)
        return false;
    if (e->oy < 80 && ndir == UP)
        return false;
    if (e->oy > 80 && ndir == DOWN)
        return false;
    if (e->ox < 128 && ndir == LEFT)
        return false;
    if (e->ox > 128 && ndir == RIGHT)
        return false;
    return true;
}

static bool eTrap_clip(ZcSprite *e)
{
    if (zc_rule(Q, qr_MEANPLACEDTRAPS)) {
        switch (e->dir) {
        case UP:
            if (e->y <= 0)
                return true;
            break;
        case DOWN:
            if (e->y >= FX(160))
                return true;
            break;
        case LEFT:
            if (e->x <= 0)
                return true;
            break;
        case RIGHT:
            if (e->x >= FX(240))
                return true;
            break;
        }
        return false;
    } else {
        switch (e->dir) {
        case UP:
            if (e->oy > 80 && e->y <= FX(86))
                return true;
            break;
        case DOWN:
            if (e->oy < 80 && e->y >= FX(80))
                return true;
            break;
        case LEFT:
            if (e->ox > 128 && e->x <= FX(124))
                return true;
            break;
        case RIGHT:
            if (e->ox < 120 && e->x >= FX(116))
                return true;
            break;
        }
        return false;
    }
}

static bool eTrap_animate(ZcSprite *e, int index)
{
    if (e->clk < 0)
        return en_animate(e, index);

    if (e->misc == 0) {                             // waiting
        double ddir = atan2(fx_tod(e->y - G.link.y), fx_tod(G.link.x - e->x));
        if ((ddir <= (((-1) * PI) / 4)) && (ddir > (((-3) * PI) / 4)))
            e->dir = DOWN;
        else if ((ddir <= (((1) * PI) / 4)) && (ddir > (((-1) * PI) / 4)))
            e->dir = RIGHT;
        else if ((ddir <= (((3) * PI) / 4)) && (ddir > (((1) * PI) / 4)))
            e->dir = UP;
        else
            e->dir = LEFT;
        int d = en_lined_up(e, 15);
        if (((d < LEFT) && (e->id == eTRAP_H)) ||
            ((d > DOWN) && (e->id == eTRAP_V)))
            d = -1;
        if (d != -1 && eTrap_trapmove(e, d)) {
            e->dir = d;
            e->misc = 1;
            e->clk2 = (e->dir == DOWN) ? 3 : 0;
        }
    }

    if (e->misc == 1) {                             // charging
        e->clk2 = (e->clk2 + 1) & 3;
        e->step = FX((e->clk2 == 3) ? 1 : 2);
        if (!eTrap_trapmove(e, e->dir) || eTrap_clip(e)) {
            e->misc = 2;
            e->dir = e->dir ^ 1;
        } else
            spr_move(e, e->step);
    }
    if (e->misc == 2) {                             // retreating
        e->step = FX((++e->clk2 & 1) ? 1 : 0);
        switch (e->dir) {
        case UP:
        case LEFT:
            if (fx_toi(e->x) <= e->ox && fx_toi(e->y) <= e->oy) {
                e->x = FX(e->ox);
                e->y = FX(e->oy);
                e->misc = 0;
            } else
                spr_move(e, e->step);
            break;
        case DOWN:
        case RIGHT:
            if (fx_toi(e->x) >= e->ox && fx_toi(e->y) >= e->oy) {
                e->x = FX(e->ox);
                e->y = FX(e->oy);
                e->misc = 0;
            } else
                spr_move(e, e->step);
            break;
        }
    }

    return en_animate(e, index);
}

static void eTrap_draw(ZcSprite *e, const ZcBmp *b)
{
    int f2 = f2_of(e);

    e->tile = e->dummy_int[0];

    if (newtiles()) {
        dir_tile4(e, e->dir);
        switch (e->id) {
        case eTRAP:
            e->tile += e->dummy_int[1] * 20;
            break;
        case eTRAP_V:
            e->tile += 60;
            break;
        case eTRAP_H:
            e->tile += 80;
            break;
        }
        e->tile += f2;
    }
    en_draw(e, b);
}

/* (eTrap, eTrap2, eRock, eNPC: can't be hurt) */
static int nohit_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)e; (void)wpnId; (void)power; (void)wpnx; (void)wpny; (void)wpnDir;
    return 0;
}

const EnClass ec_eTrap = { .animate = eTrap_animate, .draw = eTrap_draw,
                           .takehit = nohit_takehit };

void eTrap2_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_TRAP2;
    e->lasthit = -1;
    e->lasthitclk = 0;
    e->mainguy = false;
    e->count_enemy = false;
    e->step = FX(2);

    if (e->id == eTRAP_LR)
        e->dir = (e->x <= FX(112)) ? RIGHT : LEFT;
    if (e->id == eTRAP_UD)
        e->dir = (e->y <= FX(72)) ? DOWN : UP;
    if (newtiles())
        e->dummy_int[0] = G.nets + ((e->id == eTRAP_LR) ? 540 : 520);
    else
        e->dummy_int[0] = e->tile;
}

static bool eTrap2_trapmove(ZcSprite *e, int ndir)
{
    if (tmpscr->flags2 & fFLOATTRAPS)
        return ev_canmove7(e, ndir, FX(1), spw_floater, 0, 0, 15, 15);
    return ev_canmove7(e, ndir, FX(1), spw_water, 0, 0, 15, 15);
}

static bool eTrap2_clip(ZcSprite *e)
{
    switch (e->dir) {
    case UP:
        if (e->y <= 0)
            return true;
        break;
    case DOWN:
        if (e->y >= FX(160))
            return true;
        break;
    case LEFT:
        if (e->x <= 0)
            return true;
        break;
    case RIGHT:
        if (e->x >= FX(240))
            return true;
        break;
    }
    return false;
}

static bool eTrap2_animate(ZcSprite *e, int index)
{
    if (e->clk < 0)
        return en_animate(e, index);

    if (!zc_rule(Q, qr_PHANTOMPLACEDTRAPS)) {
        if (e->lasthitclk > 0)
            --e->lasthitclk;
        else
            e->lasthit = -1;
        bool hitenemy = false;
        for (int j = 0; j < list_count(&G.guys); j++) {
            if ((j != index) && (e->lasthit != j)) {
                ZcSprite *g = list_spr(&G.guys, j);
                if (ev_hit(e, g)) {
                    e->lasthit = j;
                    e->lasthitclk = 10;
                    hitenemy = true;
                    g->lasthit = index;
                    g->lasthitclk = 10;

                    g->dir = g->dir ^ 1;
                }
            }
        }
        if (!eTrap2_trapmove(e, e->dir) || eTrap2_clip(e) || hitenemy) {
            if (!eTrap2_trapmove(e, e->dir) || eTrap2_clip(e)) {
                e->lasthit = -1;
                e->lasthitclk = 0;
            }
            e->dir = e->dir ^ 1;
        }
        spr_move(e, e->step);
    } else {
        if (!eTrap2_trapmove(e, e->dir) || eTrap2_clip(e))
            e->dir = e->dir ^ 1;
        spr_move(e, e->step);
    }
    return en_animate(e, index);
}

static void eTrap2_draw(ZcSprite *e, const ZcBmp *b)
{
    int f2 = f2_of(e);

    e->tile = e->dummy_int[0];

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
    }
    en_draw(e, b);
}

const EnClass ec_eTrap2 = { .animate = eTrap2_animate, .draw = eTrap2_draw,
                            .takehit = nohit_takehit };

/* ── eRock ───────────────────────────────────────────────────────────── */

void eRock_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_ROCK;
    e->mainguy = false;
    e->clk2 = e->clk;
    e->hxofs = e->hyofs = -2;
    e->hxsz = e->hysz = 20;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 1640;
        e->frate = 16;
    } else
        e->dummy_int[0] = e->tile;
}

static bool eRock_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (++e->clk2 == 0) {                           // start it
        e->x = FX(zc_rand() & 0xF0);
        e->y = 0;
        e->clk3 = 0;
        e->clk2 = zc_rand() & 15;
    }
    if (e->clk2 > 16) {                             // move it
        if (e->clk3 <= 0) {                         // start bounce
            e->dir = zc_rand() & 1;
            if (e->x < FX(32))
                e->dir = 1;
            if (e->x > FX(208))
                e->dir = 0;
        }
        if (e->clk3 < 13 + 16) {
            e->x += FX(e->dir ? 1 : -1);            //right, left
            e->dummy_int[1] = e->dir;
            if (e->clk3 < 2) {
                e->y -= FX(2);                      //up
                e->dummy_int[2] = (e->dummy_int[1] == 1) ? R_UP : L_UP;
            } else if (e->clk3 < 5) {
                e->y -= FX(1);                      //up
                e->dummy_int[2] = (e->dummy_int[1] == 1) ? R_UP : L_UP;
            } else if (e->clk3 < 8)
                e->dummy_int[2] = (e->dummy_int[1] == 1) ? RIGHT : LEFT;
            else if (e->clk3 < 11) {
                e->y += FX(1);                      //down
                e->dummy_int[2] = (e->dummy_int[1] == 1) ? R_DOWN : L_DOWN;
            } else {
                e->y += FX(2);                      //down
                e->dummy_int[2] = (e->dummy_int[1] == 1) ? R_DOWN : L_DOWN;
            }

            ++e->clk3;
        } else if (e->y < FX(176))
            e->clk3 = 0;                            // next bounce
        else
            e->clk2 = -(zc_rand() & 63);            // back to top
    }
    return en_animate(e, index);
}

static void eRock_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    int tempy = fx_toi(e->yofs);
    e->flip = 0;
    int f2 = f2_of(e);
    e->shadowtile = Q->weapons[iwShadow].tile + f2;

    e->yofs += FX(8);
    e->yofs += FX(imax(0, imin(29 - e->clk3, e->clk3)));
    en_drawshadow(e, b, translucent);
    e->yofs = FX(tempy);
}

static void eRock_draw(ZcSprite *e, const ZcBmp *b)
{
    int f2 = f2_of(e);

    e->tile = e->dummy_int[0];
    if (e->clk >= 0) {
        if (newtiles())
            dir_tile8(e, e->dummy_int[2]);
        e->tile += f2;
        en_draw(e, b);
    }
}

const EnClass ec_eRock = { .animate = eRock_animate, .draw = eRock_draw,
                           .drawshadow = eRock_drawshadow, .takehit = nohit_takehit };

/* ── eFBall ──────────────────────────────────────────────────────────── */

void eFBall_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_FBALL;
    /* fixing
        hp=1;
    */
    e->mainguy = false;
    e->count_enemy = false;
    e->superman = 1;
    e->hxofs = 1000;
    e->hclk = e->clk;           // the "no fire" range
    e->clk = 96;
}

static bool eFBall_animate(ZcSprite *e, int index)
{
    (void)index;
    if (++e->clk > 80) {
        unsigned r = (unsigned)zc_rand();
        if (!(r & 63) && !en_LinkInRange(e, e->hclk)) {
            addEwpn(fx_toi(e->x), fx_toi(e->y), ewFireball, 0, en_d(e)->wdp, 0);
            if (!((r >> 7) & 15))
                addEwpn(fx_toi(e->x - FX(4)), fx_toi(e->y), ewFireball, 0, en_d(e)->wdp, 0);
            e->clk = 0;
        }
    }
    return false;
}

/* (eFBall, eTrigger: never seen) */
static void nodraw_draw(ZcSprite *e, const ZcBmp *b)
{
    (void)e;
    (void)b;
}

const EnClass ec_eFBall = { .animate = eFBall_animate, .draw = nodraw_draw };

/* ── eTrigger ────────────────────────────────────────────────────────── */

void eTrigger_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_TRIGGER;
    e->x = FX(-1000);
    e->y = FX(-1000);
}

const EnClass ec_eTrigger = { .draw = nodraw_draw };

/* ── eNPC ────────────────────────────────────────────────────────────── */

void eNPC_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_NPC;
    e->dummy_int[0] = e->tile + Q->weapons[iwNPCs].tile;
    e->count_enemy = false;
}

static bool eNPC_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);

    switch (e->id) {
    case eNPCSTAND1:
    case eNPCSTAND2:
    case eNPCSTAND3:
    case eNPCSTAND4:
    case eNPCSTAND5:
    case eNPCSTAND6: {
        double ddir = atan2(fx_tod(e->y - G.link.y), fx_tod(G.link.x - e->x));
        if ((ddir <= (((-1) * PI) / 4)) && (ddir > (((-3) * PI) / 4)))
            e->dir = DOWN;
        else if ((ddir <= (((1) * PI) / 4)) && (ddir > (((-1) * PI) / 4)))
            e->dir = RIGHT;
        else if ((ddir <= (((3) * PI) / 4)) && (ddir > (((1) * PI) / 8)))   /* (sic: / 8) */
            e->dir = UP;
        else
            e->dir = LEFT;
    }
    break;
    case eNPCWALK1:
    case eNPCWALK2:
    case eNPCWALK3:
    case eNPCWALK4:
    case eNPCWALK5:
    case eNPCWALK6:
        en_halting_walk(e, en_d(e)->rate, en_d(e)->homing, 0, en_d(e)->hrate, 48);

        if (e->clk2 == 1 && (e->misc < en_d(e)->misc1) && !(zc_rand() & 15)) {
            ev_newdir3(e, en_d(e)->rate, en_d(e)->homing, 0);
            e->clk2 = 48;
            ++e->misc;
        }

        if (e->clk2 == 0)
            e->misc = 0;

        break;
    }
    return en_animate(e, index);
}

static void eNPC_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
    } else {
        switch (e->dir) {
        case UP:    e->flip = 0; break;
        case DOWN:  e->flip = 0; e->tile += 2; break;
        case LEFT:  e->flip = 0; e->tile += 4; break;
        case RIGHT: e->flip = 1; e->tile += 4; break;
        }
        e->tile += (f2 ? 1 : 0);
    }
    en_draw(e, b);
}

const EnClass ec_eNPC = { .animate = eNPC_animate, .draw = eNPC_draw, .takehit = nohit_takehit };

/* ── eZora ───────────────────────────────────────────────────────────── */

void eZora_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)clk;
    en_init(e, x, y, id, 0);
    e->cls = EC_ZORA;
    e->mainguy = false;
    e->count_enemy = false;
    /* (ZC reads past data[] when he's off the screen, as at (-16, -16):
     * tmpscr_data_raw reads what it read) */
    if (iswater_safe(tmpscr_data_raw(((fx_toi(e->y) & 0xF0) + (fx_toi(e->x) >> 4)))) &&
        (e->x > FX(-17) && e->x < 0))
        e->clk = 1;
    if (newtiles())
        e->dummy_int[0] = G.nets + 880;
    else
        e->dummy_int[0] = e->tile;
}

/* (virtual in ZC, but nothing overrides it) */
static void eZora_facelink(ZcSprite *e)
{
    if (G.link.x - e->x == 0)
        e->dir = (G.link.y + FX(8) < e->y) ? UP : DOWN;
    else
        e->dir = dir8_to_link(e);
}

static bool eZora_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);

    if (G.watch) {
        ++G.clock_zoras;
        return true;
    }

    if (newtiles())
        eZora_facelink(e);
    switch (e->clk) {
    case 0: {                                       // reposition him
        int t = 0;
        int pos = zc_rand() % 160 + 16;
        bool placed = false;
        while (!placed && t < 160) {
            if (iswater(tmpscr->data[pos]) && (pos & 15) > 0 && (pos & 15) < 15) {
                e->x = FX((pos & 15) << 4);
                e->y = FX(pos & 0xF0);
                e->hp = guysbuf[eZORA].hp;          // refill life each time
                e->hxofs = 1000;                    // avoid hit detection
                e->stunclk = 0;
                placed = true;
            }
            pos += 19;
            if (pos >= 176)
                pos -= 160;
            ++t;
        }
        if (!placed || G.whistleclk >= 88)          // can't place him, he's gone
            return true;
    }
    break;
    case 35:
        if (!newtiles())
            e->dir = (G.link.y + FX(8) < e->y) ? UP : DOWN;
        e->hxofs = 0;
        break;
    case 35 + 19:
        addEwpn(fx_toi(e->x), fx_toi(e->y), ewFireball, 0, en_d(e)->wdp, 0);
        break;
    case 35 + 66:
        e->hxofs = 1000;
        break;
    case 198:
        e->clk = -1;
        break;
    }

    return en_animate(e, index);
}

static void eZora_draw(ZcSprite *e, const ZcBmp *b)
{
    if (e->clk < 3)
        return;

    int f2 = newtiles() ? (e->clk / 16) % 4 : ((e->clk >= (e->frate >> 1)) ? 1 : 0);

    e->tile = e->dummy_int[0];

    if (newtiles()) {
        dir_tile8(e, e->dir);

        int dl;
        if ((e->clk > 35) && (e->clk < 36 + 67)) {              //surfaced
            if ((e->clk >= (35 + 10)) && (e->clk < (38 + 56)))  //mouth open
                e->tile += 80;
            else                                                //mouth closed
                e->tile += 40;
            e->tile += f2;
        } else {
            if (e->clk < 36)
                dl = e->clk + 5;
            else
                dl = e->clk - 36 - 66;
            e->tile += ((dl / 5) & 3);
        }
    } else {
        int dl;
        if (e->clk < 36) {
            dl = e->clk + 5;
            e->tile = ((dl / 11) & 1) + 96;         /* (waves2) */
        } else if (e->clk < 36 + 66)
            e->tile = (e->dir == UP) ? 113 : 112;
        else {
            dl = e->clk - 36 - 66;
            e->tile = ((dl / 11) & 1) + 96;
        }
    }
    en_draw(e, b);
}

const EnClass ec_eZora = { .animate = eZora_animate, .draw = eZora_draw };

/* ── eStalfos ────────────────────────────────────────────────────────── */

void eStalfos_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_STALFOS;
    e->doubleshot = false;
    if (newtiles())
        e->dummy_int[0] = G.nets + 2380;
    else
        e->dummy_int[0] = e->tile;
}

static bool eStalfos_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->id == eSTALFOS)
        ev_constant_walk3(e, 4, 128, 0);
    else {
        en_halting_walk(e, 4, 128, 0, 4, 48);
        if (e->clk2 == 16 && e->sclk == 0 && !e->stunclk && !G.watch) {
            if (e->id == eSTALFOS3) {
                add_eweapon(e->x, e->y, ewSword, 0, en_d(e)->wdp, UP);
                add_eweapon(e->x, e->y, ewSword, 0, en_d(e)->wdp, DOWN);
                add_eweapon(e->x, e->y, ewSword, 0, en_d(e)->wdp, LEFT);
                add_eweapon(e->x, e->y, ewSword, 0, en_d(e)->wdp, RIGHT);
            } else
                add_eweapon(e->x, e->y, ewSword, 0, en_d(e)->wdp, e->dir);
        }
        if (e->clk2 == 1 && !e->doubleshot && !(zc_rand() & 15)) {
            ev_newdir3(e, 4, 128, 0);
            e->clk2 = 48;
            e->doubleshot = true;
        }
        if (e->clk2 == 0)
            e->doubleshot = false;
    }
    return en_animate(e, index);
}

static void eStalfos_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
        if (e->id != eSTALFOS) {
            e->tile += 20;
            if (e->id == eSTALFOS3)
                e->tile += 60;
            if (e->clk2 > 0) {                      //stopped to fire
                e->tile += 20;
                if (e->clk2 < 17)                   //firing
                    e->tile += 20;
            }
        }
    } else
        e->flip = f2 ? 1 : 0;
    en_draw(e, b);
}

const EnClass ec_eStalfos = { .animate = eStalfos_animate, .draw = eStalfos_draw };

/* ── eGibdo ──────────────────────────────────────────────────────────── */

void eGibdo_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_GIBDO;
    if (newtiles())
        e->dummy_int[0] = G.new_enemy_tile_start + 560;
    else
        e->dummy_int[0] = e->tile;
}

static bool eGibdo_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    ev_constant_walk3(e, 4, 128, 0);
    return en_animate(e, index);
}

static void eGibdo_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
    } else
        e->flip = f2 ? 1 : 0;
    en_draw(e, b);
}

const EnClass ec_eGibdo = { .animate = eGibdo_animate, .draw = eGibdo_draw };

/* ── eBubble ─────────────────────────────────────────────────────────── */

void eBubble_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_BUBBLE;
    e->superman = 1;
    e->mainguy = false;
    if (newtiles())
        e->dummy_int[0] = G.nets + 300;
    else
        e->dummy_int[0] = e->tile;
}

static bool eBubble_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    en_constant_walk0(e);
    return en_animate(e, index);
}

static void eBubble_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        switch (e->id) {
        case eBUBBLE:
            break;
        case eRBUBBLE:
            e->tile += 20;
            break;
        case eBBUBBLE:
            e->tile += 40;
            break;
        case eIBUBBLE:
            e->tile += 60;
            break;
        case eRIBUBBLE:
            e->tile += 80;
            break;
        case eBIBUBBLE:
            e->tile += 100;
            break;
        }
        e->tile += f2;
    } else
        e->flip = f2 ? 1 : 0;
    if (((e->id == eBUBBLE) || (e->id == eIBUBBLE)) && (!zc_rule(Q, qr_NOBUBBLEFLASH)))
        e->cs = (G.frame & 3) + 6;
    en_draw(e, b);
}

const EnClass ec_eBubble = { .animate = eBubble_animate, .draw = eBubble_draw };

/* ── eRope ───────────────────────────────────────────────────────────── */

void eRope_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_ROPE;
    e->charging = false;
    if (newtiles())
        e->dummy_int[0] = G.new_enemy_tile_start + 840;
    else
        e->dummy_int[0] = e->tile;
}

static void eRope_charge_attack(ZcSprite *e)
{
    if (en_slide(e))
        return;
    if (e->clk < 0 || e->dir < 0 || e->stunclk || G.watch)
        return;

    if (e->clk3 <= 0) {
        e->x = FX(fx_toi(e->x) & 0xF0);
        e->y = FX(fx_toi(e->y) & 0xF0);
        if (!e->charging) {
            int ldir = en_lined_up(e, 7);
            if (ldir != -1 && en_canmove1(e, ldir)) {
                e->dir = ldir;
                e->charging = true;
                e->step = fx_d(1.5);
            } else
                ev_newdir3(e, 4, 0, 0);
        }
        if (!en_canmove1(e, e->dir)) {
            en_newdir0(e);
            e->charging = false;
            e->step = fx_d(0.5);
        }
        e->clk3 = (int)(16.0 / fx_tod(e->step));
    }

    ev_move(e, e->step);
    --e->clk3;
}

static bool eRope_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    eRope_charge_attack(e);
    return en_animate(e, index);
}

static void eRope_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
        if (e->id == eROPE2)
            e->tile += 20;
    } else {
        e->tile += f2 ? 0 : 1;
        e->flip = e->dir == LEFT ? 1 : 0;
    }
    if ((e->id == eROPE2) && (!zc_rule(Q, qr_NOROPE2FLASH)))
        e->cs = (G.frame & 3) + 6;
    en_draw(e, b);
}

const EnClass ec_eRope = { .animate = eRope_animate, .draw = eRope_draw };

/* ── eKeese ──────────────────────────────────────────────────────────── */

void eKeese_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_KEESE;
    e->dir = (zc_rand() & 7) + 8;
    e->step = 0;
    e->movestatus = 1;
    e->c = 0;
    e->hxofs = 2;
    e->hxsz = 12;
    e->hyofs = 4;
    e->hysz = 8;

    if (newtiles())
        e->dummy_int[0] = G.nets;
    else
        e->dummy_int[0] = e->tile;
    e->dummy_int[1] = 0;
}

/* eKeese's and eKeeseTrib's, after the walk */
static void keese_frame(ZcSprite *e)
{
    int nx = spr_real_x(e, e->x);
    int ny = spr_real_y(e, e->y);
    if (e->ox != nx || e->oy != ny)
        ++e->c;
    if (newtiles()) {
        if (e->c == 4)
            e->c = 0;
        e->dummy_int[1] = e->c;     // fix for BSZ style...
        e->foobyte = 0;
    } else {
        if (e->c >= 2) {
            e->foobyte ^= 1;        // fix for BSZ style...
            e->c = 0;
        }
    }
    e->ox = nx;
    e->oy = ny;
}

static bool eKeese_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->id == eBAT)
        ev_floater_walk7(e, 2, 8, FX(1), 0, 10, 0, 0);
    else
        ev_floater_walk7(e, 2, 8, fx_d(0.625), fx_d(0.0625), 10, 120, 16);

    keese_frame(e);
    return en_animate(e, index);
}

static void eKeese_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (newtiles()) {
        dir_tile_floater(e);
        switch (e->id) {
        case eKEESE1:
            break;
        case eKEESE2:
            e->tile += 40;
            break;
        case eKEESE3:
            e->tile += 80;
            break;
        case eBAT:
            e->tile += 3300;
            break;
        }
    }

    e->tile += e->foobyte;
    e->tile += e->dummy_int[1];

    en_draw(e, b);
}

const EnClass ec_eKeese = { .animate = eKeese_animate, .draw = eKeese_draw,
                            .drawshadow = floater_drawshadow };

/* ── eVire ───────────────────────────────────────────────────────────── */

void eVire_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_VIRE;
    e->dir = zc_rand() & 3;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 180;
        e->frate = 16;
    } else
        e->dummy_int[0] = e->tile;
}

/* eVire::vire_hop (eVireTrib::vire_hop is the same) */
static void eVire_vire_hop(ZcSprite *e)
{
    if (en_slide(e))
        return;
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (e->clk3 <= 0) {
        en_fix_coords(e);
        ev_newdir3(e, 4, 64, spw_none);
        e->clk3 = 32;
    }
    --e->clk3;
    ev_move(e, e->step);
    if (e->dir >= LEFT) {
        zfix h = fx_d((31 - e->clk3) * 0.125 - 2.0);
        e->y += h;
    }
}

static bool eVire_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->hp > 0 && e->hp < guysbuf[eVIRE].hp && !en_fslide(e)) {
        int kids = list_count(&G.guys);
        add_guy(eKeese_init, e->x, e->y, eKEESE2, -24);
        add_guy(eKeese_init, e->x, e->y, eKEESE2, -24);
        ZcSprite *k;
        if ((k = list_spr(&G.guys, kids)) != NULL)
            k->count_enemy = false;
        if ((k = list_spr(&G.guys, kids + 1)) != NULL)
            k->count_enemy = false;
        return true;
    }
    eVire_vire_hop(e);
    return en_animate(e, index);
}

static void eVire_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    int tempy = fx_toi(e->yofs);
    e->flip = 0;
    int f2 = f2_of(e);
    e->shadowtile = Q->weapons[iwShadow].tile + f2;
    e->yofs += FX(8);
    if (e->dir >= LEFT) {
        e->yofs += FX((fx_toi(e->y) + 17) & 0xF0) - e->y;
        e->yofs -= FX(3);
    }
    en_drawshadow(e, b, translucent);
    e->yofs = FX(tempy);
}

static void eVire_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles())
        dir_tile4(e, e->dir);
    e->tile += f2;
    en_draw(e, b);
}

const EnClass ec_eVire = { .animate = eVire_animate, .draw = eVire_draw,
                           .drawshadow = eVire_drawshadow };

/* ── eKeeseTrib ──────────────────────────────────────────────────────── */

void eKeeseTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_KEESETRIB;
    e->clk4 = 0;
    e->dir = (zc_rand() & 7) + 8;
    e->movestatus = 1;
    e->c = 0;
    e->hxofs = 2;
    e->hxsz = 12;
    e->hyofs = 4;
    e->hysz = 8;
    if (newtiles())
        e->dummy_int[0] = G.nets + 120;
    else
        e->dummy_int[0] = e->tile;
    e->dummy_int[1] = 0;
}

static bool eKeeseTrib_animate(ZcSprite *e, int index)
{
    ++e->clk4;
    if (e->dying)
        return ev_Dead(e, -1);
    ev_floater_walk7(e, 2, 8, fx_d(0.625), fx_d(0.0625), 10, 120, 16);
    if (e->clk4 == 256) {
        if (!m_walkflag(fx_toi(e->x), fx_toi(e->y), 0)) {
            int kids = list_count(&G.guys);
            if (zc_rule(Q, qr_OLDTRIBBLES))
                add_guy(eVire_init, e->x, e->y, eVIRE, -24);
            else
                add_guy(eVireTrib_init, e->x, e->y, eVIRETRIB, -24);
            ZcSprite *k = list_spr(&G.guys, kids);
            if (k)
                k->count_enemy = e->count_enemy;
            return true;
        } else
            e->clk4 = 0;
    }

    keese_frame(e);
    return en_animate(e, index);
}

static void eKeeseTrib_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (newtiles())
        dir_tile_floater(e);

    e->tile += e->foobyte;
    e->tile += e->dummy_int[1];

    en_draw(e, b);
}

const EnClass ec_eKeeseTrib = { .animate = eKeeseTrib_animate, .draw = eKeeseTrib_draw,
                                .drawshadow = floater_drawshadow };

/* ── eVireTrib ───────────────────────────────────────────────────────── */

void eVireTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_VIRETRIB;
    e->dir = zc_rand() & 3;
    if (newtiles())
        e->dummy_int[0] = G.nets + 160;
    else
        e->dummy_int[0] = e->tile;
}

static bool eVireTrib_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->hp > 0 && e->hp < guysbuf[eKEESETRIB + 1].hp && !en_fslide(e)) {
        int kids = list_count(&G.guys);
        add_guy(eKeeseTrib_init, e->x, e->y, eKEESETRIB, -24);
        add_guy(eKeeseTrib_init, e->x, e->y, eKEESETRIB, -24);
        ZcSprite *k;
        if ((k = list_spr(&G.guys, kids)) != NULL)
            k->count_enemy = false;
        if ((k = list_spr(&G.guys, kids + 1)) != NULL)
            k->count_enemy = false;
        return true;
    }
    eVire_vire_hop(e);          /* eVireTrib::vire_hop: the same */
    return en_animate(e, index);
}

static void eVireTrib_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    int tempy = fx_toi(e->yofs);
    e->flip = 0;
    int f2 = f2_of(e);
    e->shadowtile = Q->weapons[iwShadow].tile + f2;
    e->yofs += FX(8);
    if (e->dir >= LEFT)
        e->yofs += FX((fx_toi(e->y) + 17) & 0xF0) - e->y;
    en_drawshadow(e, b, translucent);
    e->yofs = FX(tempy);
}

static void eVireTrib_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = f2_of(e);

    if (newtiles()) {
        dir_tile4(e, e->dir);
        e->tile += f2;
    } else {
        if (e->dir == UP)
            e->tile += 2;
        e->tile += f2 ? 1 : 0;
    }
    en_draw(e, b);
}

const EnClass ec_eVireTrib = { .animate = eVireTrib_animate, .draw = eVireTrib_draw,
                               .drawshadow = eVireTrib_drawshadow };
