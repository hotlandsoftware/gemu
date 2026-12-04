/*
 * Zelda Classic 2.10: Link's and the enemies' weapons (weapons.cpp), the
 * items lying about (items.cpp), the decorations -- leaves, clippings,
 * ripples, Nayru's Love's shield (decorations.cpp) -- and zelda.cpp's
 * addLwpn, add_grenade and distance; from reference/zc210-libretro.
 */
#include "zc210_int.h"
#include <stdlib.h>
#include <string.h>

#ifndef PI
#define PI 3.14159265358979323846     /* zdefs.h */
#endif

#define CSET(x) ((x) << 4)            /* zdefs.h (CSET_SHFT 4) */

#define TEMPPAL   G.temppal
#define FAIRY_CNT G.fairy_cnt

static inline int mini(int a, int b) { return a < b ? a : b; }
static inline int maxi(int a, int b) { return a > b ? a : b; }

/* ZC's Up() ... : the directions held */
static inline bool Up(void) { return btn(ZC210_UP); }
static inline bool Down(void) { return btn(ZC210_DOWN); }
static inline bool Left(void) { return btn(ZC210_LEFT); }
static inline bool Right(void) { return btn(ZC210_RIGHT); }

#define wpnsbuf (Q->weapons)
#define itemsbuf (Q->items)

/**************************************/
/***********  Weapon Class  ***********/
/**************************************/

const uint8_t boomframe[16] = {0, 0, 1, 0, 2, 0, 1, 1, 0, 1, 1, 3, 2, 2, 1, 2};
const uint8_t bszboomflip[4] = {0, 2, 3, 1};

/* (seekLink's and seekEnemy's: the direction the angle is closest to) */
static void dir_from_angle(ZcSprite *w)
{
    double angle = w->angle;
    if (angle == -PI || angle == PI)
        w->dir = LEFT;
    else if (angle == -PI / 2)
        w->dir = UP;
    else if (angle == PI / 2)
        w->dir = DOWN;
    else if (angle == 0)
        w->dir = RIGHT;
    else if (angle < -PI / 2)
        w->dir = L_UP;
    else if (angle < 0)
        w->dir = R_UP;
    else if (angle > PI / 2)
        w->dir = L_DOWN;
    else
        w->dir = R_DOWN;
}

static void seekLink(ZcSprite *w)
{
    w->angular = true;
    w->angle = zc_atan2(fx_tod(LinkY() - w->y), fx_tod(LinkX() - w->x));
    dir_from_angle(w);
}

/* (weapon::seekEnemy: nothing in 2.10 calls it) */
static __attribute__((unused)) void seekEnemy(ZcSprite *w, int j)
{
    w->angular = true;
    zfix mindistance = FX(1000000);     /* (fix)1000000: itofix overflows, as ZC's did */
    zfix tempdistance;
    if ((j == -1) || (j >= GuyCount())) {
        j = -1;
        for (int i = 0; i < GuyCount(); i++) {
            tempdistance = distance(fx_toi(w->x), fx_toi(w->y), fx_toi(GuyX(i)), fx_toi(GuyY(i)));
            if ((tempdistance < mindistance) && (GuyID(i) >= 10) && !GuySuperman(i)) {
                mindistance = tempdistance;
                j = i;
            }
        }
    }
    if (j == -1)
        return;
    w->angle = zc_atan2(fx_tod(GuyY(j) - w->y), fx_tod(GuyX(j) - w->x));
    dir_from_angle(w);
}

/* the tile a weapon's picture faces left or right with */
static inline int wpn_side_tile(const ZcSprite *w)
{
    return wpnsbuf[w->wid].tile + ((wpnsbuf[w->wid].frames > 1) ? wpnsbuf[w->wid].frames : 1);
}

void wpn_init(ZcSprite *w, zfix X, zfix Y, int Id, int Type, int pow, int Dir)
{
    /* (w: as sprite() makes one -- spr_new) */
    w->kind = SK_WEAPON;
    w->x = X;
    w->y = Y;
    w->id = Id;
    w->type = Type;
    w->power = pow;
    w->dir = maxi(Dir, 0);
    w->clk = w->clk2 = w->flip = w->misc = w->misc2 = 0;
    w->flash = w->wid = w->aframe = w->csclk = 0;
    w->ignorecombo = -1;
    w->step = 0;
    w->dead = -1;
    w->bounce = w->ignoreLink = false;
    w->yofs = FX(54);
    w->dragging = -1;

    if (w->id > wEnemyWeapons)
        w->canfreeze = true;

    switch (w->id) {
    case wWhistle:
        w->xofs = FX(1000);   // don't show
        w->hyofs = 0;
        w->hxofs = w->hyofs;
        w->y = FX(w->hxofs);
        w->x = w->y;
        w->hxsz = w->hysz = 255;   // hit the whole screen
        break;
    case wWind:
        wpn_LOADGFX(w, wWIND);
        w->clk = -14;
        w->step = FX(2);
        break;
    case wBeam:
        w->step = FX(3);
        wpn_LOADGFX(w, current_item(itype_sword) - 1 + wSWORD);
        w->flash = 1;
        w->cs = 6;
        switch (w->dir) {
        case DOWN:
            w->flip = zc_rule(Q, qr_SWORDWANDFLIPFIX) ? 3 : 2;
            /* fall through */
        case UP:
            w->hyofs = 2;
            w->hysz = 12;
            break;
        case LEFT:
            w->flip = 1;
            /* fall through */
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->hxofs = 2;
            w->hxsz = 12;
            w->yofs = FX(G.BSZ ? 59 : 57);
            break;
        }
        break;
    case wArrow:
        if (current_item(itype_arrow) < 3)
            wpn_LOADGFX(w, wARROW + w->type - 1);
        else
            wpn_LOADGFX(w, wGARROW);
        w->step = FX(3);
        switch (w->dir) {
        case DOWN:
            w->flip = 2;
            /* fall through */
        case UP:
            w->hyofs = 2;
            w->hysz = 12;
            break;
        case LEFT:
            w->flip = 1;
            /* fall through */
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->yofs = FX(57);
            w->hyofs = 2;
            w->hysz = 14;
            w->hxofs = 2;
            w->hxsz = 12;
            break;
        }
        break;
    case wSSparkle:
        wpn_LOADGFX(w, wSSPARKLE);
        w->step = 0;
        break;
    case wGSparkle:
        wpn_LOADGFX(w, wGSPARKLE);
        w->step = 0;
        break;
    case wMSparkle:
        wpn_LOADGFX(w, wMSPARKLE);
        w->step = 0;
        break;
    case wFSparkle:
        wpn_LOADGFX(w, wFSPARKLE);
        w->step = 0;
        break;
    case wFire:
        wpn_LOADGFX(w, wFIRE);
        w->step = fx_d((w->type < 2) ? .5 : 0);
        w->hxofs = w->hyofs = 1;
        w->hxsz = w->hysz = 14;
        if (G.BSZ)
            w->yofs += FX(2);
        break;
    case wBomb:
        wpn_LOADGFX(w, wBOMB);
        w->hxofs = w->hyofs = 4;
        w->hxsz = w->hysz = 8;
        w->id = wLitBomb;
        break;
    case wSBomb:
        wpn_LOADGFX(w, wSBOMB);
        w->hxofs = w->hyofs = 4;
        w->hxsz = w->hysz = 8;
        w->id = wLitSBomb;
        break;
    case wBait:
        wpn_LOADGFX(w, wBAIT);
        break;
    case wMagic:
        wpn_LOADGFX(w, wMAGIC);
        w->step = fx_d(G.BSZ ? 3 : 2.5);
        switch (w->dir) {
        case DOWN:
            w->flip = 2;
            /* fall through */
        case UP:
            w->hyofs = 2;
            w->hysz = 12;
            break;
        case LEFT:
            w->flip = 1;
            /* fall through */
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->yofs = FX(G.BSZ ? 59 : 57);
            w->hxofs = 2;
            w->hxsz = 12;
            break;
        }
        break;
    case wBrang:
        wpn_LOADGFX(w, wBRANG + w->type - 1);
        if (w->type >= 2)
            w->clk2 = 256;
        w->hxofs = 4;
        w->hxsz = 7;
        w->hyofs = 2;
        w->hysz = 11;
        w->dummy_bool[0] = false;  //grenade armed?
        break;

    case wHookshot:
    case wHSHandle:
        if (w->id == wHookshot) {
            G.hookshot_used = true;
            wpn_LOADGFX(w, wHSHEAD);
            w->step = FX(4);
            w->clk2 = 256;
        } else {
            w->step = 0;
            wpn_LOADGFX(w, wHSHANDLE);
        }
        switch (w->dir) {
        case DOWN:
            w->flip = 2;
            w->xofs += FX(4);
            w->yofs += FX(1);
            w->hyofs = 2;
            w->hysz = 12;
            break;
        case UP:
            w->yofs += FX(3);
            w->xofs -= FX(5);
            w->hyofs = 2;
            w->hysz = 12;
            break;
        case LEFT:
            w->flip = 1;
            w->tile = wpn_side_tile(w);
            w->xofs += FX(2);
            w->yofs = FX(60);
            w->hxofs = 2;
            w->hxsz = 12;
            break;
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->xofs -= FX(2);
            w->yofs = FX(60);
            w->hxofs = 2;
            w->hxsz = 12;
            break;
        }
        break;

    case wHSChain:
        w->step = 0;
        switch (w->dir) {
        case DOWN:
            wpn_LOADGFX(w, wHSCHAIN_V);
            w->xofs += FX(4);
            w->yofs -= FX(7);
            break;
        case UP:
            wpn_LOADGFX(w, wHSCHAIN_V);
            w->xofs -= FX(5);
            w->yofs += FX(11);
            break;
        case LEFT:
            wpn_LOADGFX(w, wHSCHAIN_H);
            w->xofs += FX(10);
            w->yofs = FX(60);
            break;
        case RIGHT:
            wpn_LOADGFX(w, wHSCHAIN_H);
            w->xofs -= FX(10);
            w->yofs = FX(60);
            break;
        }
        break;

    case ewBrang:
        w->hxofs = 4;
        w->hxsz = 8;
        w->wid = mini(maxi(current_item(itype_brang), 1), 3) - 1 + wBRANG;
        break;

    case ewFireball:
        wpn_LOADGFX(w, ewFIREBALL);
        w->step = fx_d(1.75);
        w->misc = w->dir - 1;
        seekLink(w);
        break;

    case ewRock:
        wpn_LOADGFX(w, ewROCK);
        w->hxofs = 4;
        w->hxsz = 8;
        w->step = FX(3);
        break;
    case ewArrow:
        wpn_LOADGFX(w, ewARROW);
        w->step = FX(2);
        switch (w->dir) {
        case DOWN:
            w->flip = 2;
            /* fall through */
        case UP:
            w->xofs = FX(-4);
            w->hxsz = 8;
            break;
        case LEFT:
            w->flip = 1;
            /* fall through */
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->yofs = FX(57);
            break;
        }
        break;
    case ewSword:
        wpn_LOADGFX(w, ewSWORD);
        w->step = FX(3);
        switch (w->dir) {
        case DOWN:
            w->flip = 2;
            /* fall through */
        case UP:
            break;
        case LEFT:
            w->flip = 1;
            /* fall through */
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->yofs = FX(57);
            break;
        }
        break;
    case wRefMagic:
    case ewMagic:
        wpn_LOADGFX(w, ewMAGIC);
        w->step = FX(3);
        switch (w->dir) {
        case DOWN:
            w->flip = 2;
            /* fall through */
        case UP:
            break;
        case LEFT:
            w->flip = 1;
            /* fall through */
        case RIGHT:
            w->tile = wpn_side_tile(w);
            w->yofs = FX(57);
            break;
        }
        if (w->id == wRefMagic)
            w->ignorecombo = ((fx_toi(w->y) & 0xF0) + (fx_toi(w->x) >> 4));
        break;
    case ewFlame:
        wpn_LOADGFX(w, ewFLAME);
        if (w->dir == 255) {
            w->step = FX(2);
            seekLink(w);
        } else {
            if (w->dir > RIGHT)
                w->step = fx_d(.707);
            else
                w->step = FX(1);
        }
        w->hxofs = w->hyofs = 1;
        w->hxsz = w->hysz = 14;
        if (G.BSZ)
            w->yofs += FX(2);
        break;
    case ewWind:
        wpn_LOADGFX(w, ewWIND);
        w->clk = 0;
        w->step = FX(3);
        break;
    case wPhantom: {
        bool nl = false;
        switch (w->type) {
        case pDINSFIREROCKET:
            wpn_LOADGFX(w, wDINSFIRE1A);
            w->step = FX(4);
            break;
        case pDINSFIREROCKETRETURN:
            wpn_LOADGFX(w, wDINSFIRE1B);
            w->step = FX(4);
            break;
        case pDINSFIREROCKETTRAIL:
            wpn_LOADGFX(w, wDINSFIRES1A);
            break;
        case pDINSFIREROCKETTRAILRETURN:
            wpn_LOADGFX(w, wDINSFIRES1B);
            break;
        case pMESSAGEMORE:
            wpn_LOADGFX(w, iwMore);
            break;
        case pNAYRUSLOVEROCKET1:
            wpn_LOADGFX(w, wNAYRUSLOVE1A);
            w->step = FX(4);
            nl = true;
            break;
        case pNAYRUSLOVEROCKETRETURN1:
            wpn_LOADGFX(w, wNAYRUSLOVE1B);
            w->step = FX(4);
            nl = true;
            break;
        case pNAYRUSLOVEROCKETTRAIL1:
            wpn_LOADGFX(w, wNAYRUSLOVES1A);
            nl = true;
            break;
        case pNAYRUSLOVEROCKETTRAILRETURN1:
            wpn_LOADGFX(w, wNAYRUSLOVES1B);
            nl = true;
            break;
        case pNAYRUSLOVEROCKET2:
            wpn_LOADGFX(w, wNAYRUSLOVE2A);
            w->step = FX(4);
            nl = true;
            break;
        case pNAYRUSLOVEROCKETRETURN2:
            wpn_LOADGFX(w, wNAYRUSLOVE2B);
            w->step = FX(4);
            nl = true;
            break;
        case pNAYRUSLOVEROCKETTRAIL2:
            wpn_LOADGFX(w, wNAYRUSLOVES2A);
            nl = true;
            break;
        case pNAYRUSLOVEROCKETTRAILRETURN2:
            wpn_LOADGFX(w, wNAYRUSLOVES2B);
            nl = true;
            break;
        }
        if (nl)
            w->drawstyle = zc_rule(Q, qr_TRANSLUCENTNAYRUSLOVEROCKET) ? 1 : 0;
        break;
    }
    default:
        w->tile = 0;
        break;
    }
}

void wpn_LOADGFX(ZcSprite *w, int wpn)
{
    w->wid = wpn;
    w->flash = wpnsbuf[w->wid].misc & 3;
    w->tile = wpnsbuf[w->wid].tile;
    w->cs = wpnsbuf[w->wid].csets & 15;
}

bool wpn_Dead(ZcSprite *w)
{
    return w->dead != -1;
}

bool wpn_clip(ZcSprite *w)
{
    int c[4];
    int d = isdungeon();
    int id = w->id, dir = w->dir;

    if (id > wEnemyWeapons && id < wHammer && id != ewBrang) {
        c[0] = d ? 32 : 16;
        c[1] = d ? 128 : 144;
        c[2] = d ? 32 : 16;
        c[3] = d ? 208 : 224;
    } else if (id == wHookshot || id == wHSChain) {
        c[0] = d ? 8 : 0;
        c[1] = d ? 152 : 160;
        c[2] = d ? 8 : 0;
        c[3] = d ? 248 : 256;
    } else {
        c[0] = d ? 18 : 2;
        c[1] = d ? 144 : 160;
        c[2] = d ? 20 : 4;
        c[3] = d ? 220 : 236;
    }

    if (id >= wSSparkle && id <= wFSparkle) {
        c[0] = 0;
        c[1] = 176;
        c[2] = 0;
        c[3] = 256;
    }

    if (id == ewFlame) {
        c[0] = d ? 32 : 16;
        c[1] = d ? 128 : 144;
        c[2] = d ? 32 : 16;
        c[3] = d ? 208 : 224;
    }

    if (id == ewWind) {
        c[0] = d ? 32 : 16;
        c[1] = d ? 128 : 144;
        c[2] = d ? 32 : 16;
        c[3] = d ? 208 : 224;
    }

    if (w->x < FX(c[2]))
        if (dir == LEFT || dir == L_UP || dir == L_DOWN)
            return true;
    if (w->x > FX(c[3]))
        if (dir == RIGHT || dir == R_UP || dir == R_DOWN)
            return true;
    if (w->y < FX(c[0]))
        if (dir == UP || dir == L_UP || dir == R_UP)
            return true;
    if (w->y > FX(c[1]))
        if (dir == DOWN || dir == L_DOWN || dir == R_DOWN)
            return true;

    if (id > wEnemyWeapons && id < wHammer) {
        if ((w->x < FX(8) && dir == LEFT)
                || (w->y < FX(8) && dir == UP)
                || (w->x > FX(232) && dir == RIGHT)
                || (w->y > FX(168) && dir == DOWN))
            return true;
    }

    if (w->x < 0 || w->y < 0 || w->x > FX(240) || w->y > FX(176))
        return true;

    return false;
}

/* The bombs' flash of the palette (weapon::animate, for wBomb and wSBomb
 * alike) */
static void bomb_palflash(const ZcSprite *w)
{
    if (!zc_rule(Q, qr_NOBOMBPALFLASH)) {
        if (w->clk == 50 || w->clk == 55) {
            memcpy(TEMPPAL, G.pal, sizeof G.pal);
            //grayscale entire screen
            if (zc_rule(Q, qr_FADE)) {
                for (int i = CSET(0); i < CSET(15); i++) {
                    int g = mini((G.pal[i][0] * 42 +
                                  G.pal[i][1] * 75 +
                                  G.pal[i][2] * 14) >> 7, 63);
                    g = (g >> 1) + 32;
                    G.pal[i][0] = G.pal[i][1] = G.pal[i][2] = (uint8_t)g;
                }
            } else {
                /* This is awkward. NES Z1 converts colors based on the global
                   NES palette. Something like RAMpal[i] =
                            NESpal( reverse_NESpal(RAMpal[i]) & 0x30 ); */
                for (int i = CSET(0); i < CSET(15); i++) {
                    int n = reverse_NESpal(G.pal[i]) & 0x30;
                    memcpy(G.pal[i], nes_pal + n * 3, 3);     /* NESpal(n) */
                }
            }
            /* (zc_sync_pal = true: G.pal is what's shown) */
        }
        if (w->clk == 54 || w->clk == 59) {
            // undo grayscale
            memcpy(G.pal, TEMPPAL, sizeof G.pal);
            /* (zc_sync_pal = true) */
        }
    }
}

/* the hookshot's head, a step: hooked on a grab combo, or stopped */
static void hookshot_check(ZcSprite *w, int dx, int dy, bool *hooked)
{
    if (Q->combos[MAPDATA(fx_toi(w->x + FX(dx)), fx_toi(w->y + FX(dy)))].type == cHSGRAB)
        *hooked = true;
    if (!*hooked && _walkflag(fx_toi(w->x + FX(dx)), fx_toi(w->y + FX(dy)), 1)
            && !isstepable(MAPDATA(fx_toi(w->x + FX(dx)), fx_toi(w->y + FX(dy))))
            && Q->combos[MAPDATA(fx_toi(w->x + FX(dx)), fx_toi(w->y + FX(dy)))].type != cHOOKSHOTONLY)
        w->dead = 1;
}

/* weapons.cpp's tests of clk against an animation's length */
static inline bool anim_done(const ZcSprite *w, int wpn)
{
    return w->clk >= ((wpnsbuf[wpn].frames * wpnsbuf[wpn].speed) - 1);
}

bool wpn_animate(ZcSprite *w, int index)
{
    (void)index;
    // do special timing stuff
    bool hooked = false;
    switch (w->id) {
    // Link's weapons
    case wBeam:
        for (int i = 0; i < current_item(itype_sword); i++) {
            if (findentrance(fx_toi(w->x), fx_toi(w->y), mfSWORDBEAM + i, true))
                w->dead = 23;
        }
        break;
    case wWhistle:
        if (w->clk)
            w->dead = 1;
        break;

    case wWind:
        if (w->type == 1 && w->dead == -1 && w->x >= FX(tmpscr->warparrivalx))
            w->dead = 2;
        break;
    case wFire:
        if ((w->type < 2) || (w->type > 2)) { //candles and Din's fire
            if (w->clk == 32) {
                w->step = 0;
                lighting(1, w->dir);
            }
            if (w->clk == 94) {
                w->dead = 1;
                findentrance(fx_toi(w->x), fx_toi(w->y), mfBCANDLE, true);
                if (w->type > 0)
                    findentrance(fx_toi(w->x), fx_toi(w->y), mfRCANDLE, true);
                if (w->type > 2) {
                    findentrance(fx_toi(w->x), fx_toi(w->y), mfWANDFIRE, true);
                    findentrance(fx_toi(w->x), fx_toi(w->y), mfDINSFIRE, true);
                }
            }
        } else { //wand fire
            if (w->clk == 1)
                lighting(1, w->dir);
            if (w->clk == 80) {
                w->dead = 1;
                findentrance(fx_toi(w->x), fx_toi(w->y), mfBCANDLE, true);
                findentrance(fx_toi(w->x), fx_toi(w->y), mfRCANDLE, true);
                findentrance(fx_toi(w->x), fx_toi(w->y), mfWANDFIRE, true);
            }
        }
        break;

    case wLitBomb:
    case wBomb:
        if (w->clk == 48) {
            w->id = wBomb;
            w->hxofs = 1000;
        }
        if (w->clk == 49) {
            sfx(SFX_BOMB, pan(fx_toi(w->x)));
            w->hxofs = w->hyofs = -8;
            w->hxsz = w->hysz = 32;
        }
        if (w->clk == 81)
            w->hxofs = 1000;
        if (w->clk == 49) {
            findentrance(fx_toi(w->x), fx_toi(w->y), mfBOMB, true);
            findentrance(fx_toi(w->x), fx_toi(w->y), mfSTRIKE, true);
        }
        bomb_palflash(w);
        if (w->clk == 80)
            bombdoor(fx_toi(w->x), fx_toi(w->y));
        if (w->clk == 84)
            w->dead = 1;
        break;

    case wArrow:
        if (findentrance(fx_toi(w->x), fx_toi(w->y), mfSTRIKE, true))
            w->dead = 4;
        if (findentrance(fx_toi(w->x), fx_toi(w->y), mfARROW, true))
            w->dead = 4;
        if (current_item(itype_arrow) > 1) {
            if (findentrance(fx_toi(w->x), fx_toi(w->y), mfSARROW, true))
                w->dead = 4;
        }
        if (current_item(itype_arrow) == 3) {
            if (findentrance(fx_toi(w->x), fx_toi(w->y), mfGARROW, true))
                w->dead = 4;
        }
        if ((zc_rule(Q, qr_SASPARKLES + w->type - 2)) && (w->type >= 2)) {
            if (!(w->clk % (16 >> w->type))) {
                G.arrow_x = fx_toi(w->x);
                G.arrow_y = fx_toi(w->y);
                G.add_asparkle = w->type - 1;
            }
        }
        break;

    case wSSparkle:
        if (anim_done(w, wSSPARKLE))
            w->dead = 1;
        break;

    case wGSparkle:
        if (anim_done(w, wGSPARKLE))
            w->dead = 1;
        break;

    case wMSparkle:
        if (anim_done(w, wMSPARKLE))
            w->dead = 1;
        break;

    case wFSparkle:
        if (anim_done(w, wFSPARKLE))
            w->dead = 1;
        break;

    case wLitSBomb:
    case wSBomb:
        if (w->clk == 48) {
            w->id = wSBomb;
            w->hxofs = 1000;
        }
        if (w->clk == 49) {
            sfx(SFX_BOMB, pan(fx_toi(w->x)));
            for (int tx = -8; tx <= 8; tx += 16) {
                for (int ty = -16; ty <= 16; ty += 32) {
                    findentrance(fx_toi(w->x + FX(tx)), fx_toi(w->y + FX(ty)), mfBOMB, true);
                    findentrance(fx_toi(w->x + FX(tx)), fx_toi(w->y + FX(ty)), mfSBOMB, true);
                    findentrance(fx_toi(w->x + FX(tx)), fx_toi(w->y + FX(ty)), mfSTRIKE, true);
                }
            }
            for (int tx = -16; tx <= 16; tx += 16) {
                findentrance(fx_toi(w->x + FX(tx)), fx_toi(w->y), mfBOMB, true);
                findentrance(fx_toi(w->x + FX(tx)), fx_toi(w->y), mfSBOMB, true);
                findentrance(fx_toi(w->x + FX(tx)), fx_toi(w->y), mfSTRIKE, true);
            }
            w->hxofs = w->hyofs = -16;
            w->hxsz = w->hysz = 48;
        }
        bomb_palflash(w);
        if (w->clk == 80)
            bombdoor(fx_toi(w->x), fx_toi(w->y));
        if (w->clk == 84)
            w->dead = 1;
        break;
    case wBait:
        if (w->clk == 16 * 2 * 24)
            w->dead = 1;
        break;

    case wBrang:
        for (int i = 0; i < current_item(itype_brang); i++) {
            if (findentrance(fx_toi(w->x), fx_toi(w->y), mfBRANG + i, true))
                w->dead = 1;
        }
        if (findentrance(fx_toi(w->x), fx_toi(w->y), mfSTRIKE, true))
            w->dead = 1;
        ++w->clk2;
        if (w->clk2 == 36)
            w->misc = 1;
        if (w->clk2 > 18 && w->clk2 < 52)
            w->step = FX(1);
        else if (w->misc)
            w->step = FX(2);
        else
            w->step = FX(3);

        if (w->clk == 0) { // delay a frame
            ++w->clk;
            sfx_loop(SFX_BRANG, pan(fx_toi(w->x)), true);
            return false;
        }

        if (w->clk == 1) { // then check directional input
            if (Up()) {
                w->dir = UP;
                if (Left())
                    w->dir = L_UP;
                if (Right())
                    w->dir = R_UP;
            } else if (Down()) {
                w->dir = DOWN;
                if (Left())
                    w->dir = L_DOWN;
                if (Right())
                    w->dir = R_DOWN;
            } else if (Left())
                w->dir = LEFT;
            else if (Right())
                w->dir = RIGHT;
        }

        if (w->dead == 1) {
            w->dead = -1;
            w->misc = 1;
        }

        if (w->misc == 1) { // returning
            if (abs(fx_toi(LinkY() - w->y)) < 7 && abs(fx_toi(LinkX() - w->x)) < 7) {
                CatchBrang();
                stop_sfx(SFX_BRANG);
                if (current_item(itype_brang) > 1) {
                    if (w->dummy_bool[0]) {
                        add_grenade(fx_toi(w->x), fx_toi(w->y), current_item(itype_brang) > 2);
                        w->dummy_bool[0] = false;
                    }
                }
                return true;
            }
            seekLink(w);
        }

        adjust_sfx(SFX_BRANG, pan(fx_toi(w->x)), true);

        if ((zc_rule(Q, qr_MBSPARKLES + w->type - 2)) && (w->type >= 2)) {
            if (!(w->clk % (16 >> w->type))) {
                G.brang_x = fx_toi(w->x - FX(3));
                G.brang_y = fx_toi(w->y - FX(3));
                G.add_bsparkle = w->type - 1;
            }
        }
        break;

    case wHookshot:
        if (w->misc == 0) {
            if (findentrance(fx_toi(w->x), fx_toi(w->y), mfSTRIKE, true))
                w->dead = 1;
            if (findentrance(fx_toi(w->x), fx_toi(w->y), mfHOOKSHOT, true))
                w->dead = 1;

            if (w->dir == UP)
                hookshot_check(w, 2, 7, &hooked);
            if (w->dir == DOWN)
                hookshot_check(w, 12, 12, &hooked);
            if (w->dir == LEFT)
                hookshot_check(w, 6, 13, &hooked);
            if (w->dir == RIGHT)
                hookshot_check(w, 9, 13, &hooked);
        }

        if (hooked == true) {
            w->misc = 1;
            G.pull_link = true;
            w->step = 0;
        }
        ++w->clk2;
        if (w->clk == 0) { // delay a frame
            ++w->clk;
            sfx_loop(SFX_HOOKSHOT, pan(fx_toi(w->x)), true);
            return false;
        }

        if (w->dead == 1) {
            w->dead = -1;
            w->misc = 1;
        }

        if (w->misc == 1) { // returning
            if (abs(fx_toi(LinkY() - w->y)) < 9 && abs(fx_toi(LinkX() - w->x)) < 9) {
                G.hookshot_used = false;
                if (G.pull_link)
                    G.hs_fix = true;
                G.pull_link = false;
                CatchBrang();
                stop_sfx(SFX_HOOKSHOT);
                if (w->dragging != -1)
                    getdraggeditem(w->dragging);
                return true;
            }
            seekLink(w);
        }

        adjust_sfx(SFX_HOOKSHOT, pan(fx_toi(w->x)), true);
        break;

    case wHSHandle:
        if (G.hookshot_used == false)
            w->dead = 0;
        break;

    case wPhantom:
        switch (w->type) {
        case pDINSFIREROCKET:   //Din's Fire Rocket
            if (!(w->clk % (4))) {
                G.df_x = fx_toi(w->x - FX(3));
                G.df_y = fx_toi(w->y - FX(3));
                G.add_df1asparkle = true;
                G.add_df1bsparkle = false;
            }
            break;
        case pDINSFIREROCKETRETURN:   //Din's Fire Rocket return
            if (!(w->clk % (4))) {
                G.df_x = fx_toi(w->x - FX(3));
                G.df_y = fx_toi(w->y - FX(3));
                G.add_df1bsparkle = true;
                G.add_df1asparkle = false;
            }
            if (w->y >= FX(G.casty)) {
                w->dead = 1;
                G.castnext = true;
            }
            break;
        case pDINSFIREROCKETTRAIL: //Din's Fire Rocket trail
            if (anim_done(w, wDINSFIRES1A))
                w->dead = 0;
            break;
        case pDINSFIREROCKETTRAILRETURN: //Din's Fire Rocket return trail
            if (anim_done(w, wDINSFIRES1B))
                w->dead = 0;
            break;
        case pNAYRUSLOVEROCKET1:   //Nayru's Love Rocket
            if (!(w->clk % (4))) {
                G.nl1_x = fx_toi(w->x - FX(3));
                G.nl1_y = fx_toi(w->y - FX(3));
                G.add_nl1asparkle = true;
                G.add_nl1bsparkle = false;
            }
            break;
        case pNAYRUSLOVEROCKETRETURN1:   //Nayru's Love Rocket return
            if (!(w->clk % (4))) {
                G.nl1_x = fx_toi(w->x - FX(3));
                G.nl1_y = fx_toi(w->y - FX(3));
                G.add_nl1bsparkle = true;
                G.add_nl1asparkle = false;
            }
            if (w->x >= FX(G.castx)) {
                w->dead = 1;
                G.castnext = true;
            }
            break;
        case pNAYRUSLOVEROCKETTRAIL1: //Nayru's Love Rocket trail
            if (anim_done(w, wNAYRUSLOVES1A))
                w->dead = 0;
            break;
        case pNAYRUSLOVEROCKETTRAILRETURN1: //Nayru's Love Rocket return trail
            if (anim_done(w, wNAYRUSLOVES1B))
                w->dead = 0;
            break;

        case pNAYRUSLOVEROCKET2:   //Nayru's Love Rocket
            if (!(w->clk % (4))) {
                G.nl2_x = fx_toi(w->x - FX(3));
                G.nl2_y = fx_toi(w->y - FX(3));
                G.add_nl2asparkle = true;
                G.add_nl2bsparkle = false;
            }
            break;
        case pNAYRUSLOVEROCKETRETURN2:   //Nayru's Love Rocket return
            if (!(w->clk % (4))) {
                G.nl2_x = fx_toi(w->x - FX(3));
                G.nl2_y = fx_toi(w->y - FX(3));
                G.add_nl2bsparkle = true;
                G.add_nl2asparkle = false;
            }
            if (w->x <= FX(G.castx)) {
                w->dead = 1;
                G.castnext = true;
            }
            break;
        case pNAYRUSLOVEROCKETTRAIL2: //Nayru's Love Rocket trail
            if (anim_done(w, wNAYRUSLOVES2A))
                w->dead = 0;
            break;
        case pNAYRUSLOVEROCKETTRAILRETURN2: //Nayru's Love Rocket return trail
            if (anim_done(w, wNAYRUSLOVES2B))
                w->dead = 0;
            break;
        }
        break;

    case wRefMagic:
    case wMagic:
    case ewMagic: {
        if ((w->id == wMagic) && (findentrance(fx_toi(w->x), fx_toi(w->y), mfWANDMAGIC, true)))
            w->dead = 0;
        if ((w->id == wRefMagic) && (findentrance(fx_toi(w->x), fx_toi(w->y), mfREFMAGIC, true)))
            w->dead = 0;
        if ((w->id != ewMagic) && (findentrance(fx_toi(w->x), fx_toi(w->y), mfSTRIKE, true)))
            w->dead = 0;
        int checkx = 0, checky = 0;
        switch (w->dir) {
        case UP:
            checkx = fx_toi(w->x);
            checky = fx_toi(w->y + FX(8));
            break;
        case DOWN:
            checkx = fx_toi(w->x);
            checky = fx_toi(w->y);
            break;
        case LEFT:
            checkx = fx_toi(w->x + FX(8));
            checky = fx_toi(w->y);
            break;
        case RIGHT:
            checkx = fx_toi(w->x);
            checky = fx_toi(w->y);
            break;
        }
        if (w->ignorecombo != ((checky & 0xF0) + (checkx >> 4))) {
            if (hitcombo(checkx, checky, cMIRROR)) {
                w->id = wRefMagic;
                w->dir ^= 1;
                if (w->dir & 2)
                    w->flip ^= 1;
                else
                    w->flip ^= 2;
                w->ignoreLink = false;
                w->ignorecombo = ((checky & 0xF0) + (checkx >> 4));
                w->y = FX(fx_toi(w->y) & 0xF0);
                w->x = FX(fx_toi(w->x) & 0xF0);
            }
            if (hitcombo(checkx, checky, cMIRRORSLASH)) {
                w->id = wRefMagic;
                w->dir = 3 - w->dir;
                if ((w->dir == 1) || (w->dir == 2))
                    w->flip ^= 3;
                w->tile = wpnsbuf[w->wid].tile;
                if (w->dir & 2) {
                    if (wpnsbuf[w->wid].frames > 1)
                        w->tile += wpnsbuf[w->wid].frames;
                    else
                        ++w->tile;
                }
                w->ignoreLink = false;
                w->ignorecombo = ((checky & 0xF0) + (checkx >> 4));
                w->y = FX(fx_toi(w->y) & 0xF0);
                w->x = FX(fx_toi(w->x) & 0xF0);
            }
            if (hitcombo(checkx, checky, cMIRRORBACKSLASH)) {
                w->id = wRefMagic;
                w->dir ^= 2;
                if (w->dir & 1)
                    w->flip ^= 2;
                else
                    w->flip ^= 1;
                w->tile = wpnsbuf[w->wid].tile;
                if (w->dir & 2) {
                    if (wpnsbuf[w->wid].frames > 1)
                        w->tile += wpnsbuf[w->wid].frames;
                    else
                        ++w->tile;
                }
                w->ignoreLink = false;
                w->ignorecombo = ((checky & 0xF0) + (checkx >> 4));
                w->y = FX(fx_toi(w->y) & 0xF0);
                w->x = FX(fx_toi(w->x) & 0xF0);
            }
            if (hitcombo(checkx, checky, cMAGICPRISM)) {
                int newx, newy;
                newy = fx_toi(w->y) & 0xF0;
                newx = fx_toi(w->x) & 0xF0;
                for (int tdir = 0; tdir < 4; tdir++) {
                    if (w->dir != (tdir ^ 1))
                        addLwpn(newx, newy, wRefMagic, 0, w->power, tdir);
                }
                w->dead = 0;
            }
            if (hitcombo(checkx, checky, cMAGICPRISM4)) {
                int newx, newy;
                newy = fx_toi(w->y) & 0xF0;
                newx = fx_toi(w->x) & 0xF0;
                for (int tdir = 0; tdir < 4; tdir++)
                    addLwpn(newx, newy, wRefMagic, 0, w->power, tdir);
                w->dead = 0;
            }
            if (hitcombo(checkx, checky, cMAGICSPONGE))
                w->dead = 0;
        }
    }
    break;

    // enemy weapons
    case wRefFireball:
    case ewFireball:
        if ((w->id == wRefFireball) && (findentrance(fx_toi(w->x), fx_toi(w->y), mfREFFIREBALL, true)))
            w->dead = 0;
        if ((w->id == wRefFireball) && (findentrance(fx_toi(w->x), fx_toi(w->y), mfSTRIKE, true)))
            w->dead = 0;
        if ((w->id == ewFireball) &&
                (!(w->clk % 8) && 0))   //homing (remove &&0 to activate)
            seekLink(w);
        else {
            switch (w->misc) {
            case UP:
                w->y -= fx_d(.5);
                break;
            case DOWN:
                w->y += fx_d(.5);
                break;
            case LEFT:
                w->x -= fx_d(.5);
                break;
            case RIGHT:
                w->x += fx_d(.5);
                break;
            }
        }
        if (w->clk < 16) {
            ++w->clk;
            if (w->dead > 0)
                --w->dead;
            return w->dead == 0;
        }
        break;

    case ewFlame:
        if (w->clk == 32) {
            w->step = 0;
            lighting(1, w->dir);
        }
        if (w->clk == 126)
            w->dead = 1;
        break;

    case ewBrang:
        if (w->clk == 0)
            w->misc2 = fx_toi((w->dir < LEFT) ? w->y : w->x); // save home position

        ++w->clk2;
        if (w->clk2 == 45) {
            w->misc = 1;
            w->dir ^= 1;
        }
        if (w->clk2 > 27 && w->clk2 < 61)
            w->step = FX(1);
        else if (w->misc)
            w->step = FX(2);
        else
            w->step = FX(3);

        if (w->dead == 1) {
            w->dead = -1;
            w->misc = 1;
            w->dir ^= 1;
        }

        if (w->misc == 1) // returning
            switch (w->dir) {
            case UP:
                if (w->y < FX(w->misc2))
                    return true;
                break;
            case DOWN:
                if (w->y > FX(w->misc2))
                    return true;
                break;
            case LEFT:
                if (w->x < FX(w->misc2))
                    return true;
                break;
            case RIGHT:
                if (w->x > FX(w->misc2))
                    return true;
                break;
            }
        break;
    }

    // move sprite, check clipping
    if (w->dead == -1 && w->clk >= 0) {
        spr_move(w, w->step);
        if (wpn_clip(w))
            wpn_onhit(w, true);
        else if (w->id == ewRock) {
            if (_walkflag(fx_toi(w->x), fx_toi(w->y), 2) || _walkflag(fx_toi(w->x), fx_toi(w->y + FX(8)), 2))
                wpn_onhit(w, true);
        }
    }

    if (w->bounce)
        switch (w->dir) {
        case UP:
            w->x -= FX(1);
            w->y += FX(2);
            break;
        case DOWN:
            w->x += FX(1);
            w->y -= FX(2);
            break;
        case LEFT:
            w->x += FX(2);
            w->y -= FX(1);
            break;
        case RIGHT:
            w->x -= FX(2);
            w->y -= FX(1);
            break;
        }

    // update clocks
    ++w->clk;
    if (w->dead > 0)
        --w->dead;
    return w->dead == 0;
}

void wpn_onhit(ZcSprite *w, bool clipped)
{
    wpn_onhit3(w, clipped, 0, -1);
}

void wpn_onhit3(ZcSprite *w, bool clipped, int special, int linkdir)
{
    if (special == 2) // hit Link's mirror shield
        switch (w->id) {
        case ewFireball:
            w->id = wRefFireball;
            switch (linkdir) {
            case UP:
                w->angle += (PI - w->angle) * 2.0;
                break;
            case DOWN:
                w->angle = -w->angle;
                break;
            case LEFT:
                w->angle += ((-PI / 2) - w->angle) * 2.0;
                break;
            case RIGHT:
                w->angle += ((PI / 2) - w->angle) * 2.0;
                break;
            }
            return;

        case ewMagic:
        case wRefMagic:
            w->id = wRefMagic;
            w->dir ^= 1;
            if (w->dir & 2)
                w->flip ^= 1;
            else
                w->flip ^= 2;
            return;

        default:
            special = 1;   // check normal shield stuff
        }

    if (special == 1) // hit Link's shield
        switch (w->id) {
        case ewMagic:
        case ewArrow:
        case ewSword:
        case ewRock:
            w->bounce = true;
            w->dead = 16;
            return;
        case ewBrang:
            if (w->misc == 0) {
                w->clk2 = 256;
                w->misc = 1;
                w->dir ^= 1;
            }
            return;
        }

    switch (w->id) {
    case wLitBomb:
        if (!clipped)
            w->dead = 1;
        /* fall through */
    case wLitSBomb:
        if (!clipped)
            w->dead = 1;
        /* fall through */
    case wWhistle:
    case wBomb:
    case wSBomb:
    case wBait:
    case wFire:
    case wHSHandle:
    case wPhantom:
        break;   // don't worry about clipping or hits with these
    case ewFlame:
        if (!clipped)
            w->dead = 1;
        break;
    case wBeam:
        w->dead = 23;
        break;
    case wArrow:
        w->dead = 4;
        break;   //findentrance(x,y,mfARROW,true); break;
    case ewArrow:
        w->dead = clipped ? 4 : 1;
        break;
    case wWind:
        if (w->x >= FX(240))
            w->dead = 2;
        break;
    case wBrang:
        if (w->misc == 0) {
            w->clk2 = 256;
            if (clipped)
                w->dead = 4;
            else
                w->misc = 1;
        }
        break;
    case wHookshot:
        if (w->misc == 0) {
            w->clk2 = 256;
            if (clipped)
                w->dead = 4;
            else
                w->misc = 1;
        }
        break;
    case ewBrang:
        if (w->misc == 0) {
            w->clk2 = 256;
            w->dead = 4;
        }
        break;
    case wMagic:
        G.wand_dead = true;
        G.wand_x = fx_toi(w->x);
        G.wand_y = fx_toi(w->y); // set some global flags
        w->dead = 1;
        break;   //remove the dead part to make the wand only die when clipped

    case ewWind:
        if (clipped) {
            if (w->misc == 999)  // in enemy wind
                G.ewind_restart = true;
            w->dead = 1;
        }
        break;
    default:
        w->dead = 1;
    }
}

// override hit detection to check for invicibility, etc
bool wpn_hit(ZcSprite *w, ZcSprite *s)
{
    if (w->id == ewBrang && w->misc)
        return false;
    return (w->dead != -1) ? false : spr_hit(w, s);
}

bool wpn_hit_rect(ZcSprite *w, int tx, int ty, int txsz, int tysz)
{
    if (w->id == ewBrang && w->misc)
        return false;
    return (w->dead != -1) ? false : spr_hit_rect(w, tx, ty, txsz, tysz);
}

void wpn_draw(ZcSprite *w, const ZcBmp *dest)
{
    const ZcItemData *wd = &wpnsbuf[w->wid];

    if (w->flash == 1) {
        if (!G.BSZ) {
            w->cs = (w->id == wBeam) ? 6 : wd->csets & 15;
            w->cs += G.frame & 3;
        } else {
            if (w->id == wBeam)
                w->cs = ((G.frame >> 2) & 1) + 7;
            else {
                w->cs = wd->csets & 15;
                if (++w->csclk >= 12)
                    w->csclk = 0;
                w->cs += w->csclk >> 2;
            }
        }
    }
    if (w->flash > 1) {
        if (++w->csclk >= (wd->speed << 1))
            w->csclk = 0;

        w->cs = wd->csets & 15;
        if (w->csclk >= wd->speed)
            w->cs = wd->csets >> 4;
    }

    if (wd->frames) {
        if (++w->clk2 >= wd->speed) {
            w->clk2 = 0;
            if (++w->aframe >= wd->frames)
                w->aframe = 0;
        }
        w->tile = wd->tile + w->aframe;
    }

    // do special case stuff
    switch (w->id) {
    case wBeam: {
        if (w->dead == -1)
            break;
        // draw the beam thingies
        int ofs = 23 - w->dead;
        int f = G.frame & 3;
        int type = wd->type;
        w->tile = wd->tile + 2;
        if (type)
            w->cs = wd->csets >> 4;
        if (type == 3 && (f & 2))
            ++w->tile;
        if (!type || f == 0 || (type > 1 && f == 3))
            overtile16(dest, w->tile, fx_toi(w->x - FX(2) - FX(ofs)), fx_toi(w->y + FX(54) - FX(ofs)), w->cs, 0);
        if (!type || f == 2 || (type > 1 && f == 1))
            overtile16(dest, w->tile, fx_toi(w->x + FX(2) + FX(ofs)), fx_toi(w->y + FX(54) - FX(ofs)), w->cs, 1);
        if (!type || f == 1 || (type > 1 && f == 2))
            overtile16(dest, w->tile, fx_toi(w->x - FX(2) - FX(ofs)), fx_toi(w->y + FX(58) + FX(ofs)), w->cs, 2);
        if (!type || f == 3 || (type > 1 && f == 0))
            overtile16(dest, w->tile, fx_toi(w->x + FX(2) + FX(ofs)), fx_toi(w->y + FX(58) + FX(ofs)), w->cs, 3);
    }
    return;  // don't draw sword

    case wBomb:
    case wSBomb: {
        if (w->clk < 48)
            break;
        // draw the explosion
        w->tile = wpnsbuf[wBOOM].tile;
        w->cs = wpnsbuf[wBOOM].csets & 15;
        /* (a commented-out palette flash was here in ZC) */
        if (w->clk > 72)
            ++w->tile;
        int odd = w->clk & 1;
        zfix x = w->x, yy = w->y + w->yofs;
#define BOOM(dx, dy) overtile16(dest, w->tile, fx_toi(x + FX(dx)), fx_toi(yy + FX(dy)), w->cs, 0)
        BOOM(odd ? 7 : -7, -13);
        overtile16(dest, w->tile, fx_toi(x), fx_toi(yy), w->cs, 0);
        BOOM(odd ? -14 : 14, 0);
        BOOM(odd ? -7 : 7, 14);
        if (w->id == wSBomb) {
            BOOM(odd ? 7 : -7, -27);
            BOOM(odd ? -21 : 21, -13);
            BOOM(odd ? -28 : 28, 0);
            BOOM(odd ? 21 : -21, 14);
            BOOM(odd ? -7 : 7, 28);
        }
#undef BOOM
        return;  // don't draw bomb
    }
    case wArrow:
    case ewArrow:
        if (w->dead > 0 && !w->bounce) {
            w->cs = 7;
            w->tile = 54;
            w->flip = 0;
        }
        break;

    case ewFlame:
    case wFire:
        if (wd->frames == 0)
            w->flip = ((w->clk & wd->misc) >> 2) & 3;
        break;

    case ewBrang:
    case wBrang:
        w->tile = wd->tile;
        w->cs = wd->csets & 15;
        if (G.BSZ)
            w->flip = bszboomflip[(w->clk >> 2) & 3];
        else {
            w->tile = boomframe[w->clk & 0xE] + wd->tile;
            w->flip = boomframe[(w->clk & 0xE) + 1];
        }
        if (w->dead > 0) {
            w->cs = 7;
            w->tile = 54;
            w->flip = 0;
        }
        break;

    case wHookshot:
        break;

    case wWind:
        if (wd->frames == 0)
            w->flip ^= (wd->misc >> 2) & 3;
        if ((w->dead != -1) && !G.BSZ)
            w->tile = wpnsbuf[wFIRE].tile;
        break;

    case ewWind:
        /*
              if(wpnsbuf[wid].frames==0)
                flip ^= (wpnsbuf[wid].misc>>2)&3;
        */
        break;

    case wPhantom:
        switch (w->type) {
        case pNAYRUSLOVEROCKET1:
        case pNAYRUSLOVEROCKETRETURN1:
        case pNAYRUSLOVEROCKETTRAIL1:
        case pNAYRUSLOVEROCKETTRAILRETURN1:
        case pNAYRUSLOVEROCKET2:
        case pNAYRUSLOVEROCKETRETURN2:
        case pNAYRUSLOVEROCKETTRAIL2:
        case pNAYRUSLOVEROCKETTRAILRETURN2:
            if ((zc_rule(Q, qr_FLICKERINGNAYRUSLOVEROCKET)) && !(G.frame & 1))
                return;
            break;
        }
        break;
    }
    // draw it
    spr_draw(w, dest);
}

void putweapon(const ZcBmp *dest, int x, int y, int weapon_id, int type, int dir,
               int *aclk, int *aframe)
{
    ZcSprite *temp = spr_new();
    wpn_init(temp, FX(x), FX(y), weapon_id, type, 0, dir);
    temp->yofs = 0;
    temp->clk2 = *aclk;
    temp->aframe = (uint16_t)*aframe;      /* (weapon::aframe is a uint16_t) */
    wpn_animate(temp, 0);
    wpn_draw(temp, dest);
    *aclk = temp->clk2;
    *aframe = temp->aframe;
    spr_free(temp);
}

/**********************************/
/**********  Item Class  **********/
/**********************************/

void addfairy(zfix x, zfix y, int id)
{
    addenemy(fx_toi(x), fx_toi(y), eITEMFAIRY, id + 0x1000);
    sfx1(SFX_SCALE);
    movefairy(&x, &y, id);      /* (x, y: addfairy's own copies) */
}

/* item::~item: for whatever deletes an item (list_del, list_clear, the end
 * of putitem's).  Does it once: it can be called again. */
void item_destroy(ZcSprite *s)
{
    if (s->id == iFairyMoving && s->misc > 0) {
        killfairy(s->misc);
        s->misc = 0;
    }
}

bool item_animate(ZcSprite *s, int index)
{
    (void)index;
    if ((++s->clk) >= 0x8000)
        s->clk = 0x7000;
    if (s->flash) {
        s->cs = itemsbuf[s->id].csets;
        if (G.frame & 8)
            s->cs >>= 4;
        else
            s->cs &= 15;
    }
    if (s->anim) {
        int spd = itemsbuf[s->id].speed;
        if (s->aframe == 0)
            spd *= itemsbuf[s->id].delay + 1;

        if (++s->aclk >= spd) {
            s->aclk = 0;
            if (++s->aframe >= itemsbuf[s->id].frames)
                s->aframe = 0;
        }
        s->tile = itemsbuf[s->id].tile + s->aframe;
    }

    if (s->id == iFairyMoving)
        movefairy(&s->x, &s->y, s->misc);

    if (G.fadeclk == 0)
        return true;
    if (s->pickup & ipTIMER)
        if (++s->clk2 == 512)
            return true;
    return false;
}

void item_draw(ZcSprite *s, const ZcBmp *dest)
{
    if (s->pickup & ipNODRAW)
        return;

    if (!(s->pickup & ipFADE) || G.fadeclk < 0 || G.fadeclk & 1)
        if (s->clk2 > 32 || (s->clk2 & 2) == 0 || s->id == iFairyMoving || s->id == iFairyStill)
            spr_draw(s, dest);
}

void item_init(ZcSprite *s, zfix X, zfix Y, int i, int p, int c)
{
    /* (s: as sprite() makes one -- spr_new) */
    s->kind = SK_ITEM;
    s->x = X;
    s->y = Y;
    s->id = i;
    s->pickup = p;
    s->clk = c;
    s->misc = s->clk2 = 0;
    s->aframe = s->aclk = 0;
    s->anim = false;
    s->flash = 0;
    s->twohand = false;

    if (s->id < 0 || s->id >= iMax)
        return;

    s->tile = itemsbuf[s->id].tile;
    s->cs = itemsbuf[s->id].csets & 15;

    if (itemsbuf[s->id].misc & 1)
        s->flash = 1;           /* (item::flash is a bool) */
    if (itemsbuf[s->id].misc & 2)
        s->twohand = true;

    s->anim = itemsbuf[s->id].frames > 0;

    if (s->pickup & ipBIGRANGE) {
        s->hxofs = -8;
        s->hxsz = 17;
        s->hyofs = -4;
        s->hysz = 20;
    } else if (s->pickup & ipBIGTRI) {
        s->hxofs = -8;
        s->hxsz = 28;
        s->hyofs = -4;
        s->hysz = 20;
    } else {
        s->hxsz = 1;
        s->hyofs = 4;
        s->hysz = 12;
    }

    if (s->id == iFairyMoving) {
        s->misc = ++FAIRY_CNT;
        addfairy(s->x, s->y, s->misc);
    }
}

// easy way to draw an item

void putitem(const ZcBmp *dest, int x, int y, int item_id)
{
    ZcSprite *temp = spr_new();
    item_init(temp, FX(x), FX(y), item_id, 0, 0);
    temp->yofs = 0;
    item_animate(temp, 0);
    item_draw(temp, dest);
    item_destroy(temp);
    spr_free(temp);
}

void putitem2(const ZcBmp *dest, int x, int y, int item_id, int *aclk, int *aframe,
              int flash)
{
    ZcSprite *temp = spr_new();
    item_init(temp, FX(x), FX(y), item_id, 0, 0);
    temp->yofs = 0;
    temp->aclk = *aclk;
    temp->aframe = *aframe;
    if (flash)
        temp->flash = 1;        /* (temp.flash = flash: a bool) */
    item_animate(temp, 0);
    item_draw(temp, dest);
    *aclk = temp->aclk;
    *aframe = temp->aframe;
    item_destroy(temp);
    spr_free(temp);
}

/***************************************/
/*******  Decoration Base Class  *******/
/***************************************/

/* The decorations' frames: the same for every one of a class (ZC filled
 * each one's ft in its constructor with these) */

/* dBushLeaves, dFlowerClippings: [leaf][frame][x/y/flip] */
static const int8_t ft_leaves[4][8][3] = {
    { {6, 6, 0}, {6, 9, 0}, {7, 11, 1}, {7, 13, 0}, {9, 15, 0}, {10, 16, 0}, {11, 18, 0}, {4, 19, 1} },
    { {-4, 3, 0}, {-1, 4, 0}, {0, 5, 0}, {1, 5, 1}, {-2, 5, 1}, {-6, 5, 0}, {-7, 4, 0}, {-9, 2, 1} },
    { {10, 2, 1}, {7, 3, 1}, {4, 5, 1}, {5, 5, 0}, {8, 9, 0}, {9, 9, 0}, {12, 9, 1}, {6, 16, 0} },
    { {4, -4, 0}, {4, -6, 0}, {2, -7, 0}, {1, -8, 3}, {0, -9, 0}, {-1, -11, 0}, {-2, -14, 0}, {-3, -16, 0} },
};

/* dGrassClippings: [leaf][frame][x/y/flip/size(0=large, 1=small)] */
static const int8_t ft_grass[3][4][4] = {
    { {1, 0, 1, 0}, {-1, 4, 1, 0}, {-5, 2, 0, 1}, {-8, 0, 0, 1} },
    { {3, -4, 0, 1}, {8, -5, 3, 1}, {8, -5, 3, 0}, {8, -5, 0, 1} },
    { {8, 1, 0, 1}, {10, 4, 1, 1}, {15, 3, 0, 0}, {16, 5, 0, 1} },
};

/* dHammerSmack: [leaf][frame][x/y/icon(0=spark, 1=star)] */
static const int8_t ft_smack[2][4][3] = {
    { {-5, -4, 0}, {-4, -3, 1}, {-5, -4, 1}, {-8, -7, 1} },
    { {3, -4, 0}, {5, -3, 1}, {6, -4, 1}, {9, -7, 1} },
};

void dec_init(ZcSprite *s, int cls, zfix X, zfix Y, int Id, int Clk)
{
    /* decoration::decoration (s: as sprite() makes one -- spr_new) */
    s->kind = SK_DECORATION;
    s->cls = (uint8_t)cls;
    s->x = X;
    s->y = Y;
    s->id = Id;
    s->clk = Clk;
    s->misc = 0;
    s->yofs = FX(54);

    switch (cls) {
    case DC_BUSHLEAVES:
    case DC_FLOWERCLIPPINGS:
    case DC_GRASSCLIPPINGS:
    case DC_HAMMERSMACK:
        s->ox = fx_toi(X);
        s->oy = fx_toi(Y);
        break;
    }
    s->id = Id;
    s->clk = Clk;
}

/* the frame of a decoration's ft: int(float(clk - 1) / 3) */
static inline int dec_frame(const ZcSprite *s)
{
    return (int)((float)(s->clk - 1) / 3);
}

static void leaves_draw(ZcSprite *s, const ZcBmp *dest, int wpn)
{
    int t = wpnsbuf[wpn].tile;
    s->cs = wpnsbuf[wpn].csets & 15;
    for (int i = 0; i < 4; ++i) {
        s->x = FX(s->ox + ft_leaves[i][dec_frame(s)][0]);
        s->y = FX(s->oy + ft_leaves[i][dec_frame(s)][1]);
        s->flip = ft_leaves[i][dec_frame(s)][2];
        s->tile = t * 4 + i;
        spr_draw8(s, dest);
    }
}

static void grass_draw(ZcSprite *s, const ZcBmp *dest)
{
    int t = wpnsbuf[iwGrassClippings].tile;
    s->cs = wpnsbuf[iwGrassClippings].csets & 15;
    for (int i = 0; i < 3; ++i) {
        s->x = FX(s->ox + ft_grass[i][dec_frame(s)][0]);
        s->y = FX(s->oy + ft_grass[i][dec_frame(s)][1]);
        s->flip = ft_grass[i][dec_frame(s)][2];
        s->tile = (t + (ft_grass[i][dec_frame(s)][3])) * 4 + i;
        spr_draw8(s, dest);
    }
}

static void smack_draw(ZcSprite *s, const ZcBmp *dest)
{
    int t = wpnsbuf[iwHammerSmack].tile;
    s->cs = wpnsbuf[iwHammerSmack].csets & 15;
    s->flip = 0;
    for (int i = 0; i < 2; ++i) {
        s->x = FX(s->ox + ft_smack[i][dec_frame(s)][0]);
        s->y = FX(s->oy + ft_smack[i][dec_frame(s)][1]);
        s->tile = t * 4 + i + (ft_smack[i][dec_frame(s)][2] * 2);
        spr_draw8(s, dest);
    }
}

static void tallgrass_draw(ZcSprite *s, const ZcBmp *dest)
{
    int t = wpnsbuf[iwTallGrass].tile * 4;
    s->cs = wpnsbuf[iwTallGrass].csets & 15;
    s->flip = 0;
    s->x = LinkX();
    s->y = LinkY() + FX(10);
    if (G.BSZ)
        s->tile = t + (anim_3_4(LinkLStep(), 7) * 2);
    else
        s->tile = t + ((LinkLStep() >= 6) ? 2 : 0);
    spr_draw8(s, dest);
    s->x += FX(8);
    ++s->tile;
    spr_draw8(s, dest);
}

static void ripples_draw(ZcSprite *s, const ZcBmp *dest)
{
    int t = wpnsbuf[iwRipples].tile * 4;
    s->cs = wpnsbuf[iwRipples].csets & 15;
    s->flip = 0;
    s->x = LinkX();
    s->y = LinkY() + FX(10);
    s->tile = t + (((s->clk / 8) % 3) * 2);
    spr_draw8(s, dest);
    s->x += FX(8);
    ++s->tile;
    spr_draw8(s, dest);
}

/* dNayrusLoveShield::realdraw: misc 0 the front (draw), 1 the back (draw2) */
static void nlshield_realdraw(ZcSprite *s, const ZcBmp *dest, int draw_what)
{
    if (s->misc != draw_what)
        return;
    int fb = (s->misc == 0 ? iwNayrusLoveShieldFront : iwNayrusLoveShieldBack);
    int t = wpnsbuf[fb].tile;
    int fr = wpnsbuf[fb].frames;
    int sp = wpnsbuf[fb].speed;
    s->cs = wpnsbuf[fb].csets & 15;
    s->flip = 0;
    if (((LinkNayrusLoveShieldClk() & 0x20) || (LinkNayrusLoveShieldClk() & 0xF00))
            && ((!zc_rule(Q, qr_FLICKERINGNAYRUSLOVESHIELD))
                || ((s->misc == 1) ? (G.frame & 1) : (!(G.frame & 1))))) {
        s->drawstyle = zc_rule(Q, qr_TRANSLUCENTNAYRUSLOVESHIELD) ? 1 : 0;
        s->x = LinkX() - FX(8);
        s->y = LinkY() - FX(8);
        s->tile = t;
        if (fr > 0 && sp > 0)
            s->tile += ((s->clk / sp) % fr);
        spr_draw(s, dest);
        s->x += FX(16);
        s->tile += fr;
        spr_draw(s, dest);
        s->x -= FX(16);
        s->y += FX(16);
        s->tile += fr;
        spr_draw(s, dest);
        s->x += FX(16);
        s->tile += fr;
        spr_draw(s, dest);
    }
}

bool dec_animate(ZcSprite *s, int index)
{
    (void)index;
    switch (s->cls) {
    case DC_BUSHLEAVES:
    case DC_FLOWERCLIPPINGS:
        return (s->clk++ >= 24);
    case DC_GRASSCLIPPINGS:
    case DC_HAMMERSMACK:
        return (s->clk++ >= 12);
    case DC_TALLGRASS:
        return ((COMBOTYPE(fx_toi(LinkX()), fx_toi(LinkY() + FX(15))) != cTALLGRASS) ||
                (COMBOTYPE(fx_toi(LinkX() + FX(15)), fx_toi(LinkY() + FX(15))) != cTALLGRASS));
    case DC_RIPPLES:
        s->clk++;
        return ((COMBOTYPE(fx_toi(LinkX()), fx_toi(LinkY() + FX(15))) != cSHALLOWWATER) ||
                (COMBOTYPE(fx_toi(LinkX() + FX(15)), fx_toi(LinkY() + FX(15))) != cSHALLOWWATER));
    case DC_NAYRUSLOVESHIELD:
        s->clk++;
        return LinkNayrusLoveShieldClk() <= 0;
    }
    return false;               /* sprite::animate */
}

void dec_draw(ZcSprite *s, const ZcBmp *dest)
{
    switch (s->cls) {
    case DC_BUSHLEAVES:
        leaves_draw(s, dest, iwBushLeaves);
        break;
    case DC_FLOWERCLIPPINGS:
        leaves_draw(s, dest, iwFlowerClippings);
        break;
    case DC_GRASSCLIPPINGS:
        grass_draw(s, dest);
        break;
    case DC_HAMMERSMACK:
        smack_draw(s, dest);
        break;
    case DC_TALLGRASS:
        tallgrass_draw(s, dest);
        break;
    case DC_RIPPLES:
        ripples_draw(s, dest);
        break;
    case DC_NAYRUSLOVESHIELD:
        nlshield_realdraw(s, dest, 0);
        break;
    default:
        spr_draw(s, dest);
        break;
    }
}

void dec_draw2(ZcSprite *s, const ZcBmp *dest)
{
    if (s->cls == DC_NAYRUSLOVESHIELD)
        nlshield_realdraw(s, dest, 1);
    /* (the others: sprite::draw2, nothing) */
}

/* ── zelda.cpp's ─────────────────────────────────────────────────────────── */

void addLwpn(int x, int y, int id, int type, int power, int dir)
{
    ZcSprite *w = spr_new();
    wpn_init(w, FX(x), FX(y), id, type, power, dir);
    list_add(&G.Lwpns, w);
}

void add_grenade(int wx, int wy, int size)
{
    ZcSprite *w = spr_new();
    if (size) {
        wpn_init(w, FX(wx), FX(wy), wSBomb, 0, 16 * DAMAGE_MULTIPLIER, LinkDir());
        list_add(&G.Lwpns, w);
        w = list_spr(&G.Lwpns, list_count(&G.Lwpns) - 1);   /* (the last: w, unless refused) */
        if (w)
            w->id = wSBomb;
    } else {
        wpn_init(w, FX(wx), FX(wy), wBomb, 0, 4 * DAMAGE_MULTIPLIER, LinkDir());
        list_add(&G.Lwpns, w);
        w = list_spr(&G.Lwpns, list_count(&G.Lwpns) - 1);
        if (w)
            w->id = wBomb;
    }
    w = list_spr(&G.Lwpns, list_count(&G.Lwpns) - 1);
    if (w)
        w->clk = 41;
}

zfix distance(int x1, int y1, int x2, int y2)
{
    double dx = x1 - x2, dy = y1 - y2;
    return fx_d(sqrt(dx * dx + dy * dy));
}
