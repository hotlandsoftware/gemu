/*
 * Zelda Classic 2.10's enemies, part 2 (guys.cpp from ePolsVoice to
 * eGanon, and getBigTri): Pols Voice, Like Like, the shooters (Octorok,
 * Moblin, Lynel), Goriya, Darknut, Wizzrobe, and the bosses Dodongo,
 * Aquamentus, Gohma, Digdogger and Ganon.  See zc210_spr.h for how the C++
 * became C.
 */
#include "zc210_int.h"
#include <stdlib.h>

/* NEEDED from elsewhere (not yet in the headers) */
int pan(int x);                     /* zc_sys.cpp */

/* defined here, for the headers: getBigTri's frames (see the end) */
void getBigTri_start(void);
bool getBigTri_frame(int f);
void getBigTri_end(void);
void eLikeLike_eatlink(ZcSprite *e);     /* eLikeLike::eatlink, for EatLink */

/* pal.h */
#ifndef newpoSPRITE
#define newpoSPRITE 3343            /* first sprite pal */
#endif
#ifndef pSprite
#define pSprite(x) ((x) + newpoSPRITE)
#endif
#ifndef csBOSS
#define csBOSS 14
#endif
#ifndef CSET
#define CSET(x) ((x) << 4)
#endif

/* ── what the classes share ─────────────────────────────────────────────── */

static bool newtiles(void) { return zc_rule(Q, qr_NEWENEMYTILES); }

/* the animation frame: int f2 = get_bit(quest_rules, qr_NEWENEMYTILES) ? ... */
static int enemy_f2(const ZcSprite *e)
{
    return newtiles() ? (e->clk / (e->frate / 4)) : ((e->clk >= (e->frate >> 1)) ? 1 : 0);
}

/* switch(dir) { case up: flip=0; break; case down: flip=0; tile+=4; ... } */
static void dir4_tiles(ZcSprite *e)
{
    switch (e->dir) {
    case UP:
        e->flip = 0;
        break;
    case DOWN:
        e->flip = 0;
        e->tile += 4;
        break;
    case LEFT:
        e->flip = 0;
        e->tile += 8;
        break;
    case RIGHT:
        e->flip = 0;
        e->tile += 12;
        break;
    }
}

/* Ewpns.add(new weapon(x, y, id, type, power, dir)) */
static void new_ewpn(zfix x, zfix y, int id, int type, int power, int dir)
{
    ZcSprite *w = spr_new();
    wpn_init(w, x, y, id, type, power, dir);
    list_add(&G.Ewpns, w);
}

static int xpan(const ZcSprite *e) { return pan(fx_toi(e->x)); }

/* ── ePolsVoice ─────────────────────────────────────────────────────────── */

static void ePolsVoice_polsvoice_hop(ZcSprite *e);

void ePolsVoice_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_POLSVOICE;
    e->fy = e->y;
    e->shadowdistance = 0;
    if (newtiles())
        e->dummy_int[0] = G.new_enemy_tile_start + 580;
    else
        e->dummy_int[0] = e->tile;
}

static bool ePolsVoice_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    ePolsVoice_polsvoice_hop(e);
    return en_animate(e, index);
}

static void ePolsVoice_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    int tempy = fx_toi(e->yofs);
    e->flip = 0;
    int f2 = enemy_f2(e);
    e->shadowtile = Q->weapons[iwShadow].tile;
    if (newtiles())
        e->shadowtile += f2;
    else
        e->shadowtile += f2 ? 1 : 0;
    e->yofs += FX(8);
    e->yofs -= e->shadowdistance;
    en_drawshadow(e, b, translucent);
    e->yofs = FX(tempy);
}

static void ePolsVoice_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        dir4_tiles(e);
        e->tile += f2;
        if (e->clk2 >= 0)
            e->tile += 20;
    } else
        e->tile += f2 ? 1 : 0;
    en_draw(e, b);
}

static int ePolsVoice_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->dying || e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;

    switch (wpnId) {
    case wPhantom:
        return 0;
    case wBomb:
    case wSBomb:
    case wLitBomb:
    case wLitSBomb:
    case wFire:
    case wBait:
    case wWhistle:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
        return 0;
    case wBrang:
        if (current_item(itype_brang) < 3) {
            sfx(SFX_CHINK, xpan(e));
            return 1;
        } else {
            e->stunclk = 160;
            break;
        }
    case wHookshot:
        e->stunclk = 160;
        break;
    case wMagic:
        sfx(SFX_CHINK, xpan(e));
        return 1;
    case wArrow:
        e->hp = 0;
        break;
    default:
        e->hp -= power;
    }
    e->hclk = 33;
    sfx(SFX_EHIT, xpan(e));
    return wpnId == wArrow ? 0 : 1;                 // arrow keeps going
}

static void ePolsVoice_polsvoice_hop(ZcSprite *e)
{
    if (en_slide(e))
        return;
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    zfix t = e->fy; e->fy = e->y; e->y = t;         /* swap(fy, y) */
    if (e->clk3 <= 0) {
        en_fix_coords(e);
        if (e->clk2 <= 0 || !en_canmove3(e, e->dir, FX(1), spw_floater))
            ev_newdir3(e, 4, 32, spw_floater);
        if (e->clk2 <= 0) {
            e->fy = e->y;
            if (!en_canmove3(e, e->dir, FX(2), spw_none)
                || m_walkflag(fx_toi(e->x), fx_toi(e->y), spw_none)
                || !(zc_rand() % 3))
                e->clk2 = 32;
        }
        e->clk3 = 32;
    }
    --e->clk3;
    t = e->fy; e->fy = e->y; e->y = t;              /* swap(fy, y) */
    if (e->clk3 & 1) {
        if (e->dir == UP)
            e->fy -= e->step;
        if (e->dir == DOWN)
            e->fy += e->step;
        ev_move(e, e->step);
        --e->clk2;
        if (e->clk2 > 0) {
            zfix h = fx_d((32 - e->clk2) * 0.25 - 4.0);
            if (h < fx_d(-2.5))
                h = fx_d(-2.5);
            if (h > fx_d(2.5))
                h = fx_d(2.5);
            e->y += h;
            e->shadowdistance += h;
        }
    }
}

const EnClass ec_ePolsVoice = {
    .animate = ePolsVoice_animate,
    .draw = ePolsVoice_draw,
    .drawshadow = ePolsVoice_drawshadow,
    .takehit = ePolsVoice_takehit,
};

/* ── eLikeLike ──────────────────────────────────────────────────────────── */

void eLikeLike_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_LIKELIKE;
    if (newtiles())
        e->dummy_int[0] = G.nets + 280;
    else
        e->dummy_int[0] = e->tile;
    e->haslink = false;
}

static bool eLikeLike_animate(ZcSprite *e, int index)
{
    if (e->hp <= 0 && e->haslink) {
        LinkBeatLikeLike();
        e->haslink = false;
    }
    if (e->dying)
        return ev_Dead(e, -1);

    if (e->haslink) {
        ++e->clk2;
        if (e->clk2 == 95)
            G.items[itype_shield] &= ~i_largeshield;
        if ((e->clk & 0x18) == 8)                   // stop its animation on the middle frame
            --e->clk;
    } else
        ev_constant_walk3(e, 4, 64, spw_none);
    return en_animate(e, index);
}

static void eLikeLike_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);
    if (newtiles()) {
        dir4_tiles(e);
        e->tile += f2;
        en_draw(e, b);
    } else {
        switch (e->clk & 0x18) {
        case 8:
        case 24:
            e->tile += 1;
            break;
        case 16:
            e->tile += 2;
            break;
        }
        en_draw(e, b);
    }
}

/* eLikeLike::eatlink (guys.cpp's EatLink calls it) */
void eLikeLike_eatlink(ZcSprite *e)
{
    e->haslink = true;
    if (LinkIsSwimming()) {
        LinkSetX(fx_toi(e->x));
        LinkSetY(fx_toi(e->y));
    } else {
        e->x = LinkX();
        e->y = LinkY();
    }
    e->clk2 = 0;
}

const EnClass ec_eLikeLike = {
    .animate = eLikeLike_animate,
    .draw = eLikeLike_draw,
};

/* ── eShooter, eOctorok, eMoblin, eLynel: the same walk ─────────────────── */

/* their animate()s, all four the same */
static bool shooter_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);

    en_halting_walk(e, en_d(e)->rate, en_d(e)->homing, 0, en_d(e)->hrate, 48);

    if (e->clk2 == 16 && e->sclk == 0 && !e->stunclk && !G.watch)
        new_ewpn(e->x, e->y, en_d(e)->weapon, 0, en_d(e)->wdp, e->dir);

    if (e->clk2 == 1 && (e->misc < en_d(e)->misc1) && !(zc_rand() & 15)) {
        ev_newdir3(e, en_d(e)->rate, en_d(e)->homing, 0);
        e->clk2 = 48;
        ++e->misc;
    }

    if (e->clk2 == 0)
        e->misc = 0;

    return en_animate(e, index);
}

void eShooter_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SHOOTER;
}

static void eShooter_draw(ZcSprite *e, const ZcBmp *b)
{
    en_update_enemy_frame(e);
    en_draw(e, b);
}

const EnClass ec_eShooter = {
    .animate = shooter_animate,
    .draw = eShooter_draw,
};

void eOctorok_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_OCTOROK;
    if (newtiles())
        e->dummy_int[0] = G.nets + 1840;
    else
        e->dummy_int[0] = e->tile;
}

static void eOctorok_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        dir4_tiles(e);
        if (e->clk2 > 0) {                          //stopped to fire
            e->tile += 20;
            if (e->clk2 < 17)                       //firing
                e->tile += 20;
        }
        switch (e->id) {
        case eROCTO1:                               //already the right tile
            break;
        case eROCTO2:
            e->tile += 60;
            break;
        case eBOCTO1:
            e->tile += 120;
            break;
        case eBOCTO2:
            e->tile += 180;
            break;
        case eCOCTO:
            e->tile += 240;
            break;
        }
        e->tile += f2;
    } else {
        switch (e->dir) {
        case UP:
            e->flip = 2;
            break;
        case DOWN:
            e->flip = 0;
            break;
        case LEFT:
            e->flip = 0;
            e->tile += 2;
            break;
        case RIGHT:
            e->flip = 1;
            e->tile += 2;
            break;
        }
        e->tile += (f2 ? 1 : 0);
    }
    en_draw(e, b);
}

const EnClass ec_eOctorok = {
    .animate = shooter_animate,
    .draw = eOctorok_draw,
};

void eMoblin_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_MOBLIN;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 2260;
        e->frate = 16;
    } else
        e->dummy_int[0] = e->tile;
}

/* eMoblin's and eLynel's old tiles */
static void moblin_old_tiles(ZcSprite *e, int f2)
{
    switch (e->dir) {
    case UP:
        e->tile += 3;
        e->flip = f2 ? 1 : 0;
        break;
    case DOWN:
        e->tile += 2;
        e->flip = f2 ? 1 : 0;
        break;
    case LEFT:
        e->flip = 1;
        e->tile += f2 ? 1 : 0;
        break;
    case RIGHT:
        e->flip = 0;
        e->tile += f2 ? 1 : 0;
        break;
    }
}

static void eMoblin_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        dir4_tiles(e);
        if (e->clk2 > 0) {                          //stopped to fire
            e->tile += 20;
            if (e->clk2 < 17)                       //firing
                e->tile += 20;
        }
        if (e->id == eBMOBLIN)
            e->tile += 60;
        e->tile += f2;
    } else
        moblin_old_tiles(e, f2);
    en_draw(e, b);
}

const EnClass ec_eMoblin = {
    .animate = shooter_animate,
    .draw = eMoblin_draw,
};

void eLynel_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_LYNEL;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 2520;
        e->frate = 16;
    } else
        e->dummy_int[0] = e->tile;
}

static void eLynel_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        dir4_tiles(e);
        if (e->clk2 > 0) {                          //stopped to fire
            e->tile += 20;
            if (e->clk2 < 17)                       //firing
                e->tile += 20;
        }
        if (e->id == eBLYNEL)
            e->tile += 60;
        e->tile += f2;
    } else
        moblin_old_tiles(e, f2);
    en_draw(e, b);
}

const EnClass ec_eLynel = {
    .animate = shooter_animate,
    .draw = eLynel_draw,
};

/* ── eGoriya ────────────────────────────────────────────────────────────── */

void eGoriya_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_GORIYA;
    if (newtiles())
        e->dummy_int[0] = G.nets + 2140;
    else
        e->dummy_int[0] = e->tile;
}

static bool eGoriya_WeaponOut(ZcSprite *e)
{
    for (int i = 0; i < list_count(&G.Ewpns); i++) {
        ZcSprite *w = list_spr(&G.Ewpns, i);
        if (w->type == e->misc && w->id == ewBrang)
            return true;
    }
    return false;
}

static void eGoriya_KillWeapon(ZcSprite *e)
{
    /* (as ZC: the one after a deleted one isn't looked at) */
    for (int i = 0; i < list_count(&G.Ewpns); i++) {
        ZcSprite *w = list_spr(&G.Ewpns, i);
        if (w->type == e->misc && w->id == ewBrang)
            list_del(&G.Ewpns, i);
    }
}

static bool eGoriya_animate(ZcSprite *e, int index)
{
    if (e->dying) {
        eGoriya_KillWeapon(e);
        return ev_Dead(e, -1);
    }
    if (!eGoriya_WeaponOut(e)) {
        en_halting_walk(e, 6, 128, 0, (e->id == eRGORIYA) ? 5 : 6, 1);
        if (e->clk2 == 1 && e->sclk == 0 && !e->stunclk && !G.watch) {
            e->misc = index + 100;
            new_ewpn(e->x, e->y, ewBrang, e->misc, en_d(e)->wdp, e->dir);
        }
    } else if (e->clk2 > 2)
        --e->clk2;
    return en_animate(e, index);
}

static void eGoriya_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        dir4_tiles(e);
        if (e->clk2 > 0) {                          //stopped to fire
            e->tile += 20;
            if (e->clk2 < 17)                       //firing
                e->tile += 20;
        }
        if (e->id == eBGORIYA)
            e->tile += 60;
        e->tile += f2;
    } else {
        switch (e->dir) {
        case UP:
            e->tile += 1;
            e->flip = f2 ? 1 : 0;
            break;
        case DOWN:
            e->flip = f2 ? 1 : 0;
            break;
        case LEFT:
            e->flip = 1;
            e->tile += f2 ? 3 : 2;
            break;
        case RIGHT:
            e->flip = 0;
            e->tile += f2 ? 3 : 2;
            break;
        }
    }
    en_draw(e, b);
}

const EnClass ec_eGoriya = {
    .animate = eGoriya_animate,
    .draw = eGoriya_draw,
};

/* ── eDarknut ───────────────────────────────────────────────────────────── */

void eDarknut_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_DARKNUT;
    e->noshield = false;
    e->fired = false;
    if (newtiles())
        e->dummy_int[0] = G.nets + 2640;
    else
        e->dummy_int[0] = e->tile;
}

static bool eDarknut_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    switch (e->id) {
    case eRDKNUT:
        ev_constant_walk3(e, 5, 144, 0);
        break;
    case eBDKNUT:
        ev_constant_walk3(e, 4, 160, 0);
        break;
    case eSDKNUT:
        ev_constant_walk3(e, 3, 200, 0);
        if (e->hp <= 0) {
            ZcSprite *k = spr_new();
            eDarknut_init(k, e->x, e->y, eBDKNUT, -25);
            list_add(&G.guys, k);
            k = spr_new();
            eDarknut_init(k, e->x, e->y, eBDKNUT, -25);
            list_add(&G.guys, k);
        }
        break;
    case eDKNIGHT:
        ev_constant_walk3(e, 2, 255, 0);
        if (e->sclk == 0 && !e->stunclk && !G.watch) {
            if (e->clk2 > 64) {
                e->clk2 = 0;
                e->fired = false;
            }
            e->clk2 += zc_rand() & 3;
            if ((e->clk2 > 24) && (e->clk2 < 52)) {
                e->tile += 20;                      //firing
                if (!e->fired && (e->clk2 >= 38)) {
                    new_ewpn(e->x, e->y, en_d(e)->weapon, 0, en_d(e)->wdp, e->dir);
                    e->fired = true;
                }
            }
        }
        break;
    }
    return en_animate(e, index);
}

static void eDarknut_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        dir4_tiles(e);
        switch (e->id) {
        case eRDKNUT:
            break;
        case eBDKNUT:
            e->tile += 20;
            break;
        case eSDKNUT:
            e->tile += 40;
            break;
        case eDKNIGHT:
            e->tile += 60;
            break;
        }
        if (zc_rule(Q, qr_BRKNSHLDTILES) && e->noshield)
            e->tile += 120;
        e->tile += f2;
    } else {
        if (zc_rule(Q, qr_BRKNSHLDTILES) && e->noshield)
            e->tile = 860;

        switch (e->dir) {
        case UP:
            e->tile += 2;
            e->flip = f2 ? 1 : 0;
            break;
        case DOWN:
            e->flip = 0;
            e->tile += f2 ? 0 : 1;
            break;
        case LEFT:
            e->flip = 1;
            e->tile += f2 ? 3 : 4;
            break;
        case RIGHT:
            e->flip = 0;
            e->tile += f2 ? 3 : 4;
            break;
        }
    }

    en_draw(e, b);
}

static int eDarknut_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    if (e->dying || e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;

    switch (wpnId) {
    case wLitBomb:
    case wLitSBomb:
    case wBait:
    case wWhistle:
    case wFire:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
    case wFSparkle:
    case wPhantom:
        return 0;
    case wBomb:
    case wSBomb:
    case wRefMagic:
    case wHookshot:
    case wHammer:
        goto skip1;
    }

    if ((wpnDir == (e->dir ^ 1)) && !e->noshield) {
        sfx(SFX_CHINK, xpan(e));
        return 1;
    }

skip1:

    switch (wpnId) {
    case wBrang:
        if ((current_item(itype_brang) < 3) || ((e->dir == UP) && (FX(wpny) < e->y))
            || ((e->dir == DOWN) && (FX(wpny) > e->y))
            || ((e->dir == LEFT) && (FX(wpnx) < e->x)) || ((e->dir == RIGHT) && (FX(wpnx) > e->x))) {
            sfx(SFX_CHINK, xpan(e));
            return 1;
        } else {
            e->stunclk = 160;
            break;
        }

    case wHookshot:
        if ((((e->dir == UP) && (FX(wpny) < e->y)) || ((e->dir == DOWN) && (FX(wpny) > e->y))
             || ((e->dir == LEFT) && (FX(wpnx) < e->x)) || ((e->dir == RIGHT) && (FX(wpnx) > e->x)))
            && (!e->noshield)) {
            sfx(SFX_CHINK, xpan(e));
            return 1;
        } else {
            e->stunclk = 160;
            break;
        }

    case wArrow:
    case wMagic:
        sfx(SFX_CHINK, xpan(e));
        return 1;
    case wBomb:
    case wSBomb:
        if ((wpnDir == (e->dir ^ 1)) && !e->noshield)
            break;
        /* fall through */
    case wHammer:
        if (wpnDir == (e->dir ^ 1) && zc_rule(Q, qr_BRKBLSHLDS))
            e->noshield = true;
        /* fall through */
    default:
        e->hp -= power;
    }

    e->hclk = 33;
    if ((e->dir & 2) == (wpnDir & 2))
        e->sclk = (wpnDir << 8) + 16;
    sfx(SFX_EHIT, xpan(e));
    return 1;
}

const EnClass ec_eDarknut = {
    .animate = eDarknut_animate,
    .draw = eDarknut_draw,
    .takehit = eDarknut_takehit,
};

/* ── eWizzrobe ──────────────────────────────────────────────────────────── */

static void eWizzrobe_wizzrobe_attack(ZcSprite *e);

void eWizzrobe_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_WIZZROBE;
    switch (en_d(e)->misc1) {
    case 0:
        e->hxofs = 1000;
        e->fading = fade_invisible;
        e->clk += 220 + 14;
        break;
    default:
        e->dir = (G.loadside == RIGHT) ? RIGHT : LEFT;
        e->misc = -3;
        break;
    }
    if (newtiles())
        e->dummy_int[0] = G.new_enemy_tile_start + 2880;
    else
        e->dummy_int[0] = e->tile;
    e->charging = false;
    e->firing = false;
    e->fclk = 0;
}

static bool eWizzrobe_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);

    if (en_d(e)->misc1)                             //walking wizzrobe
        eWizzrobe_wizzrobe_attack(e);
    else {
        if (G.watch) {
            e->fading = 0;
            e->hxofs = 0;
        } else switch (e->clk) {
        case 0:
            if (e->id == eRWIZ)
                en_place_on_axis(e, true);
            else {
                int t = 0;
                bool placed = false;
                while (!placed && t < 160) {
                    if (isdungeon()) {
                        e->x = FX(((zc_rand() % 12) + 2) * 16);
                        e->y = FX(((zc_rand() % 7) + 2) * 16);
                    } else {
                        e->x = FX(((zc_rand() % 14) + 1) * 16);
                        e->y = FX(((zc_rand() % 9) + 1) * 16);
                    }
                    if ((!m_walkflag(fx_toi(e->x), fx_toi(e->y), 1))
                        && ((abs(fx_toi(e->x - LinkX())) >= 32)
                            || (abs(fx_toi(e->y - LinkY())) >= 32))) {
                        placed = true;
                    }
                    ++t;
                }
                if (abs(fx_toi(e->x - LinkX())) < abs(fx_toi(e->y - LinkY()))) {
                    if (e->y < LinkY())
                        e->dir = DOWN;
                    else
                        e->dir = UP;
                } else {
                    if (e->x < LinkX())
                        e->dir = RIGHT;
                    else
                        e->dir = LEFT;
                }

                if (!placed)                        // can't place him, he's gone
                    return true;
            }
            e->fading = fade_flicker;
            e->hxofs = 0;
            break;
        case 64:
            e->fading = 0;
            e->charging = true;
            break;
        case 73:
            e->charging = false;
            e->firing = true;                       /* (firing = 40) */
            break;
        case 83:
            if (e->id == eRWIZ) {
                addEwpn(fx_toi(e->x), fx_toi(e->y), ewMagic, 0, en_d(e)->wdp, e->dir);
                sfx(SFX_WAND, xpan(e));
            } else if (e->id == eWWIZ) {
                addEwpn(fx_toi(e->x), fx_toi(e->y), ewWind, 0, en_d(e)->wdp, e->dir);
                sfx(SFX_WAND, xpan(e));
            } else {
                int bc = 0;
                for (int gc = 0; gc < list_count(&G.guys); gc++) {
                    if (list_spr(&G.guys, gc)->id == eBAT)
                        ++bc;
                }
                if (bc <= 40) {
                    int kids = list_count(&G.guys);
                    int bats = (zc_rand() % 3) + 1;
                    for (int i = 0; i < bats; i++) {
                        ZcSprite *k = spr_new();
                        eKeese_init(k, e->x, e->y, eBAT, -10);
                        list_add(&G.guys, k);
                        /* (ZC: guys.spr(kids + i), NULL when the list was full) */
                        ZcSprite *kk = list_spr(&G.guys, kids + i);
                        if (kk)
                            kk->count_enemy = false;
                        sfx(SFX_FIRE, xpan(e));
                    }
                }
            }
            break;
        case 119:
            e->firing = false;
            e->charging = true;
            break;
        case 128:
            e->fading = fade_flicker;
            e->charging = false;
            break;
        case 146:
            e->fading = fade_invisible;
            e->hxofs = 1000;
            break;
        case 220:
            e->clk = -1;
            break;
        }
    }
    return en_animate(e, index);
}

static void eWizzrobe_wizzrobe_attack(ZcSprite *e)
{
    if (en_slide(e))
        return;
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (e->clk3 <= 0 || ((e->clk3 & 31) == 0 && !en_canmove3(e, e->dir, FX(1), spw_door)
                         && !e->misc)) {
        en_fix_coords(e);
        switch (e->misc) {
        case 1:                                     //walking
            if (!m_walkflag(fx_toi(e->x), fx_toi(e->y), spw_door))
                e->misc = 0;
            else {
                e->clk3 = 16;
                if (!en_canmove3(e, e->dir, FX(1), spw_wizzrobe))
                    ev_newdir3(e, 4, 0, spw_wizzrobe);
            }
            break;

        case 2: {                                   //phasing
            int jx = fx_toi(e->x);
            int jy = fx_toi(e->y);
            int jdir = -1;
            switch (zc_rand() & 7) {
            case 0:
                jx -= 32;
                jy -= 32;
                jdir = 15;
                break;
            case 1:
                jx += 32;
                jy -= 32;
                jdir = 9;
                break;
            case 2:
                jx += 32;
                jy += 32;
                jdir = 11;
                break;
            case 3:
                jx -= 32;
                jy += 32;
                jdir = 13;
                break;
            }
            if (jdir > 0 && jx >= 32 && jx <= 208 && jy >= 32 && jy <= 128) {
                e->misc = 3;
                e->clk3 = 32;
                e->dir = jdir;
                break;
            }
        }
            /* fall through */
        case 3:
            e->dir &= 3;
            e->misc = 0;
            /* fall through */
        case 0:
            ev_newdir3(e, 4, 64, spw_wizzrobe);
            /* fall through */
        default:
            if (!en_canmove3(e, e->dir, FX(1), spw_door)) {
                if (en_canmove3(e, e->dir, FX(15), spw_wizzrobe)) {
                    e->misc = 1;
                    e->clk3 = 16;
                } else {
                    ev_newdir3(e, 4, 64, spw_wizzrobe);
                    e->misc = 0;
                    e->clk3 = 32;
                }
            } else
                e->clk3 = 32;
            break;
        }
        if (e->misc < 0)
            ++e->misc;
    }
    --e->clk3;
    switch (e->misc) {
    case 1:
    case 3:
        e->step = fx_d(1.0);
        break;
    case 2:
        e->step = 0;
        break;
    default:
        e->step = fx_d(0.5);
        break;
    }

    ev_move(e, e->step);
    if (en_d(e)->misc1 && e->misc <= 0 && e->clk3 == 28) {
        if ((e->id == eBWIZ) || (e->id == eMWIZ)) {
            if (en_lined_up(e, 8) == e->dir) {
                addEwpn(fx_toi(e->x), fx_toi(e->y), ewMagic, 0, en_d(e)->wdp, e->dir);
                sfx(SFX_WAND, xpan(e));
                e->fclk = 30;
            }
        } else {
            if ((zc_rand() % 500) >= 400) {
                int x = fx_toi(e->x), y = fx_toi(e->y), wdp = en_d(e)->wdp;
                addEwpn(x, y, ewFlame, 0, wdp, UP);
                addEwpn(x, y, ewFlame, 0, wdp, DOWN);
                addEwpn(x, y, ewFlame, 0, wdp, LEFT);
                addEwpn(x, y, ewFlame, 0, wdp, RIGHT);
                addEwpn(x, y, ewFlame, 0, wdp, L_UP);
                addEwpn(x, y, ewFlame, 0, wdp, R_UP);
                addEwpn(x, y, ewFlame, 0, wdp, L_DOWN);
                addEwpn(x, y, ewFlame, 0, wdp, R_DOWN);

                sfx(SFX_FIRE, xpan(e));
                e->fclk = 30;
            }
        }
    }
    if (e->misc == 0 && (zc_rand() & 127) == 0)
        e->misc = 2;
    if (e->misc == 2 && e->clk3 == 4)
        en_fix_coords(e);
}

static void eWizzrobe_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (en_d(e)->misc1 && (e->misc == 1 || e->misc == 3) && (e->clk3 & 1)
        && e->hp > 0 && !G.watch && !e->stunclk)    // phasing
        return;

    if (newtiles()) {
        switch (e->dir) {
        case UP:
            e->flip = 0;
            break;
        case DOWN:
            e->flip = 0;
            e->tile += 4;
            break;
        case LEFT:
            e->flip = 0;
            e->tile += 8;
            break;
        case RIGHT:
            e->flip = 0;
            e->tile += 12;
            break;
        case 15:
            e->flip = 0;
            e->tile += 20;
            break;
        case 9:
            e->flip = 0;
            e->tile += 24;
            break;
        case 13:
            e->flip = 0;
            e->tile += 28;
            break;
        case 11:
            e->flip = 0;
            e->tile += 32;
            break;
        }
        if (en_d(e)->misc1) {                       //walking wizzrobe
            if (e->clk & 8)
                e->tile += 2;
            if (e->clk & 4)
                e->tile += 1;
            if (!(e->charging || e->firing)) {      //should never be charging or firing for these wizzrobes
                if (e->fclk > 0) {
                    e->tile += 40;
                    --e->fclk;
                }
            }
        } else {
            if (e->charging || e->firing) {
                e->tile += 20;
                if (e->firing)
                    e->tile += 20;
            }

            if (G.frame & 4)
                e->tile += 2;
            if (G.frame & 2)
                e->tile += 1;
        }

        switch (e->id) {
        case eBWIZ:
            break;
        case eFWIZ:
            e->tile += 80;
            break;
        case eMWIZ:
            e->tile += 160;
            break;
        case eRWIZ:
            e->tile += 240;
            break;
        case eWWIZ:
            e->tile += 300;
            break;
        case eBATROBE:
            e->tile += 360;
            break;
        }
    } else {
        if (en_d(e)->misc1) {
            if (e->clk & 8)
                ++e->tile;
        } else {
            if (G.frame & 4)
                ++e->tile;
        }

        switch (e->dir) {
        case 9:
        case 15:
        case UP:
            e->tile += 2;
            break;
        case DOWN:
            break;
        case 13:
        case LEFT:
            e->flip = 1;
            break;
        default:
            e->flip = 0;
            break;
        }
    }
    en_draw(e, b);
}

static int eWizzrobe_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->dying || e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;

    switch (wpnId) {
    case wPhantom:
        return 0;
    case wFire:
    case wArrow:
    case wWand:
    case wLitBomb:
    case wLitSBomb:
    case wBait:
    case wWhistle:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
    case wFSparkle:
        return 0;
    case wBrang:
        if (e->id == eMWIZ)
            return 0;

        if (current_item(itype_brang) < 3) {
            sfx(SFX_CHINK, xpan(e));
            return 1;
        } else {
            e->stunclk = 160;
            break;
        }
    case wHookshot:
        if (e->id == eMWIZ)
            return 0;
        e->stunclk = 160;
        break;
    case wMagic:
        sfx(SFX_CHINK, xpan(e));
        return 1;
    default:
        if ((e->id == eMWIZ) && (wpnId != wRefMagic))
            return 0;
        e->hp -= power;
    }
    e->hclk = 33;
    sfx(SFX_EHIT, xpan(e));
    return 1;
}

const EnClass ec_eWizzrobe = {
    .animate = eWizzrobe_animate,
    .draw = eWizzrobe_draw,
    .takehit = eWizzrobe_takehit,
};

/*********************************/
/**********   Bosses   ***********/
/*********************************/

/* ── eDodongo, eDodongo2 ────────────────────────────────────────────────── */

void eDodongo_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_DODONGO;
    if (zc_rule(Q, qr_DODONGOCOLORFIX)) {
        loadpalset(csBOSS, pSprite(spDIG));
        e->cs = csBOSS;
    }
    e->fading = fade_flash_die;
    cont_sfx(SFX_DODONGO);
    if (newtiles())
        e->dummy_int[0] = G.nets + 5120;
    else
        e->dummy_int[0] = e->tile;

    if (e->dir == DOWN && e->y >= FX(128))
        e->dir = UP;
    if (e->dir == RIGHT && e->x >= FX(208))
        e->dir = LEFT;
}

/* eDodongo's and eDodongo2's animate(), but for the walk's special */
static bool dodongo_animate(ZcSprite *e, int index, int special)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->clk2) {                                  // ate a bomb
        if (--e->clk2 == 0)
            e->hp -= e->misc;                       // store bomb's power in misc
    } else
        ev_constant_walk3(e, 4, 64, special);
    e->hxsz = (e->dir <= DOWN) ? 16 : 32;
    return en_animate(e, index);
}

static bool eDodongo_animate(ZcSprite *e, int index)
{
    return dodongo_animate(e, index, spw_clipright);
}

static void eDodongo_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (e->clk < 0) {
        en_draw(e, b);
        return;
    }

    int fr = e->stunclk > 0 ? 16 : 8;
    int fr4 = 0;

    if (newtiles()) {
        if (!e->dying && e->clk2 > 0 && e->clk2 <= 64) {
            // bloated
            if (e->clk2 >= 0)
                fr4 = 3;
            if (e->clk2 >= 16)
                fr4 = 2;
            if (e->clk2 >= 32)
                fr4 = 1;
            if (e->clk2 >= 48)
                fr4 = 0;
            switch (e->dir) {
            case UP:
                e->tile += 8 + fr4;
                break;
            case DOWN:
                e->tile += 12 + fr4;
                break;
            case LEFT:
                e->tile += 29 + (2 * fr4);
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                --e->tile;
                break;
            case RIGHT:
                e->tile += 49 + (2 * fr4);
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                --e->tile;
                break;
            }
        } else if (!e->dying || e->clk2 > 19) {
            // normal
            switch (e->dir) {
            case UP:
                e->tile += ((e->clk & 12) >> 2);
                break;
            case DOWN:
                e->tile += 4 + ((e->clk & 12) >> 2);
                break;
            case LEFT:
                e->tile += 21 + ((e->clk & 12) >> 1);
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                --e->tile;
                break;
            case RIGHT:
                e->flip = 0;
                e->tile += 41 + ((e->clk & 12) >> 1);
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                --e->tile;
                break;
            }
        }
        en_draw(e, b);
    } else {
        if (!e->dying && e->clk2 > 0 && e->clk2 <= 64) {
            // bloated
            switch (e->dir) {
            case UP:
                e->tile += 9;
                e->flip = 0;
                break;
            case DOWN:
                e->tile += 7;
                e->flip = 0;
                break;
            case LEFT:
                e->flip = 1;
                e->tile += 4;
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                ++e->tile;
                break;
            case RIGHT:
                e->flip = 0;
                e->tile += 5;
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                --e->tile;
                break;
            }
        } else if (!e->dying || e->clk2 > 19) {
            // normal
            switch (e->dir) {
            case UP:
                e->tile += 8;
                e->flip = (e->clk & fr) ? 1 : 0;
                break;
            case DOWN:
                e->tile += 6;
                e->flip = (e->clk & fr) ? 1 : 0;
                break;
            case LEFT:
                e->flip = 1;
                e->tile += (e->clk & fr) ? 2 : 0;
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                ++e->tile;
                break;
            case RIGHT:
                e->flip = 0;
                e->tile += (e->clk & fr) ? 3 : 1;
                e->xofs = FX(16);
                en_draw(e, b);
                e->xofs = 0;
                --e->tile;
                break;
            }
        }
        en_draw(e, b);
    }
}

/* eDodongo's and eDodongo2's takehit(), the same */
static int dodongo_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnDir;
    if (e->dying || e->clk < 0 || e->clk2 > 0 || e->superman)
        return 0;

    switch (wpnId) {
    case wPhantom:
        return 0;
    case wFire:
    case wBait:
    case wWhistle:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
    case wFSparkle:
        return 0;
    case wLitBomb:
    case wLitSBomb:
        if (abs(fx_toi(FX(wpnx) - ((e->dir == RIGHT) ? e->x + FX(16) : e->x))) > 7
            || abs(fx_toi(FX(wpny) - e->y)) > 7)
            return 0;
        e->clk2 = 96;
        e->misc = power;
        if (wpnId == wLitSBomb)
            e->item_set = isSBOMB100;
        return 1;
    case wBomb:
    case wSBomb:
        if (abs(fx_toi(FX(wpnx) - ((e->dir == RIGHT) ? e->x + FX(16) : e->x))) > 8
            || abs(fx_toi(FX(wpny) - e->y)) > 8)
            return 0;
        e->stunclk = 160;
        e->misc = wpnId;                            // store wpnId
        return 1;
    case wSword:
    case wBeam:
        if (e->stunclk) {
            sfx(SFX_EHIT, xpan(e));
            e->hp = 0;
            e->item_set = (e->misc == wSBomb) ? isSBOMB100 : isBOMB100;
            e->fading = 0;                          // don't flash
            return 1;
        }
        /* fall through */
    default:
        sfx(SFX_CHINK, xpan(e));
    }
    return 1;
}

/* eDodongo's, eDodongo2's, eGohma's death_sfx() */
static void dodongo_death_sfx(ZcSprite *e)
{
    if (list_idCount(&G.guys, e->id) < 2)           // count self
        stop_sfx(SFX_DODONGO);
    sfx(SFX_GASP, xpan(e));
}

const EnClass ec_eDodongo = {
    .animate = eDodongo_animate,
    .draw = eDodongo_draw,
    .takehit = dodongo_takehit,
    .death_sfx = dodongo_death_sfx,
};

void eDodongo2_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_DODONGO2;
    loadpalset(csBOSS, pSprite(spDIG));
    e->cs = csBOSS;
    e->fading = fade_flash_die;
    cont_sfx(SFX_DODONGO);
    e->dummy_int[0] = G.nets + 5180;
    if (e->id == eDODONGOF)
        e->dummy_int[0] += 80;
    e->previous_dir = -1;

    if (e->dir == DOWN && e->y >= FX(128))
        e->dir = UP;
    if (e->dir == RIGHT && e->x >= FX(208))
        e->dir = LEFT;
}

static bool eDodongo2_animate(ZcSprite *e, int index)
{
    return dodongo_animate(e, index, spw_clipbottomright);
}

static void eDodongo2_draw(ZcSprite *e, const ZcBmp *b)
{
    int fr4 = 0;
    e->tile = e->dummy_int[0];
    if (e->clk < 0) {
        en_draw(e, b);
        return;
    }

    if (!e->dying && e->clk2 > 0 && e->clk2 <= 64) {
        // bloated
        if (e->clk2 >= 0)
            fr4 = 3;
        if (e->clk2 >= 16)
            fr4 = 2;
        if (e->clk2 >= 32)
            fr4 = 1;
        if (e->clk2 >= 48)
            fr4 = 0;
        switch (e->dir) {
        case UP:
            e->tile += 28 + fr4;
            e->yofs += FX(16);
            en_draw(e, b);
            e->yofs -= FX(16);
            e->tile -= 20;
            en_draw(e, b);
            break;
        case DOWN:
            e->tile += 12 + fr4;
            e->yofs -= FX(16);
            en_draw(e, b);
            e->yofs += FX(16);
            e->tile += 20;
            en_draw(e, b);
            break;
        case LEFT:
            e->tile += 49 + (2 * fr4);
            e->xofs = FX(16);
            en_draw(e, b);
            e->xofs = 0;
            --e->tile;
            en_draw(e, b);
            break;
        case RIGHT:
            e->tile += 69 + (2 * fr4);
            e->xofs = FX(16);
            en_draw(e, b);
            e->xofs = 0;
            --e->tile;
            en_draw(e, b);
            break;
        }
    } else if (!e->dying || e->clk2 > 19) {
        // normal
        switch (e->dir) {
        case UP:
            if (e->previous_dir == DOWN)
                e->y -= FX(16);
            e->tile += 20 + ((e->clk & 24) >> 3);
            e->yofs += FX(16);
            en_draw(e, b);
            e->yofs -= FX(16);
            e->tile -= 20;
            en_draw(e, b);
            break;
        case DOWN:
            if (e->previous_dir != DOWN)
                e->y += FX(16);
            e->tile += 4 + ((e->clk & 24) >> 3);
            e->yofs -= FX(16);
            en_draw(e, b);
            e->yofs += FX(16);
            e->tile += 20;
            en_draw(e, b);
            break;
        case LEFT:
            e->tile += 40 + ((e->clk & 24) >> 2);
            en_draw(e, b);
            e->xofs = FX(16);
            ++e->tile;
            en_draw(e, b);
            e->xofs = 0;
            break;
        case RIGHT:
            e->tile += 61 + ((e->clk & 24) >> 2);
            e->xofs = FX(16);
            en_draw(e, b);
            e->xofs = 0;
            --e->tile;
            en_draw(e, b);
            break;
        }
    }
    e->previous_dir = e->dir;
}

const EnClass ec_eDodongo2 = {
    .animate = eDodongo2_animate,
    .draw = eDodongo2_draw,
    .takehit = dodongo_takehit,
    .death_sfx = dodongo_death_sfx,
};

/* ── eAquamentus ────────────────────────────────────────────────────────── */

void eAquamentus_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)x; (void)y;
    en_init(e, FX(176), FX(64), id, clk);
    e->cls = EC_AQUAMENTUS;
    if (e->id == eLAQUAM)
        e->x = FX(64);
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 5940;
        if (e->id == eRAQUAM)
            e->dummy_int[0] += 8;
    } else {
        e->dummy_int[0] = e->tile;
        if (e->id == eLAQUAM)
            e->flip = 1;
    }

    loadpalset(csBOSS, pSprite(spAQUA));
    e->yofs = FX(57);
    e->clk3 = 32;
    e->clk2 = 0;
    e->dir = LEFT;
    cont_sfx(SFX_ROAR);
}

static bool eAquamentus_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);
    e->fbx = fx_toi(e->x);
    if (--e->clk3 == 0) {
        addEwpn(e->fbx, fx_toi(e->y), ewFireball, 0, en_d(e)->wdp, UP + 1);
        addEwpn(e->fbx, fx_toi(e->y), ewFireball, 0, en_d(e)->wdp, 0);
        addEwpn(e->fbx, fx_toi(e->y), ewFireball, 0, en_d(e)->wdp, DOWN + 1);
    }
    if (e->clk3 < -80 && !(zc_rand() & 63))
        e->clk3 = 32;
    if (!((e->clk + 1) & 63)) {
        int d = (zc_rand() % 3) + 1;
        if (d >= LEFT)
            e->dir = d;
        if (e->id == eLAQUAM) {
            if (e->x <= FX(40))
                e->dir = RIGHT;
            if (e->x >= FX(104))
                e->dir = LEFT;
        } else {
            if (e->x <= FX(136))
                e->dir = RIGHT;
            if (e->x >= FX(200))
                e->dir = LEFT;
        }
    }
    if (e->clk >= -1 && !((e->clk + 1) & 7)) {
        if (e->dir == LEFT)
            e->x -= FX(1);
        else
            e->x += FX(1);
    }
    return en_animate(e, index);
}

static void eAquamentus_draw(ZcSprite *e, const ZcBmp *b)
{
    if (newtiles()) {
        e->xofs = FX(e->id == eLAQUAM ? -16 : 0);
        e->tile = e->dummy_int[0] + ((e->clk & 24) >> 2)
                  + (e->clk3 > -32 ? (e->clk3 > 0 ? 40 : 80) : 0);
        if (e->dying) {
            e->xofs = 0;
            en_draw(e, b);
        } else
            en_drawblock(e, b, 15);
    } else {
        int xblockofs = ((e->id == eLAQUAM) ? -16 : 16);
        e->xofs = 0;
        if (e->clk < 0 || e->dying) {
            en_draw(e, b);
            return;
        }
        // face (0=firing, 2=resting)
        e->tile = e->dummy_int[0] + ((e->clk3 > 0) ? 0 : 2);
        en_draw(e, b);
        // tail
        e->tile = e->dummy_int[0] + ((e->clk & 16) ? 1 : 3);
        e->xofs = FX(xblockofs);
        en_draw(e, b);
        // body
        e->yofs += FX(16);
        e->xofs = 0;
        e->tile = e->dummy_int[0] + ((e->clk & 16) ? 20 : 22);
        en_draw(e, b);
        e->xofs = FX(xblockofs);
        e->tile = e->dummy_int[0] + ((e->clk & 16) ? 21 : 23);
        en_draw(e, b);
        e->yofs -= FX(16);
    }
}

static bool eAquamentus_hit_wpn(ZcSprite *e, ZcSprite *w)
{
    switch (w->id) {
    case wBeam:
    case wMagic:
        e->hysz = 32;
    }
    bool ret = (e->dying || e->hclk > 0) ? false : spr_hit(e, w);
    e->hysz = 16;
    return ret;
}

static int eAquamentus_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->dying || e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wFire:
    case wLitBomb:
    case wLitSBomb:
    case wBait:
    case wWhistle:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
    case wFSparkle:
        return 0;
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, xpan(e));
        return 1;
    default:
        e->hp -= power;
        e->hclk = 33;
    }
    sfx(SFX_EHIT, xpan(e));
    sfx(SFX_GASP, xpan(e));
    return 1;
}

static void eAquamentus_death_sfx(ZcSprite *e)
{
    if (list_idCount(&G.guys, e->id) < 2)           // count self
        stop_sfx(SFX_ROAR);
    sfx(SFX_GASP, xpan(e));
}

const EnClass ec_eAquamentus = {
    .animate = eAquamentus_animate,
    .draw = eAquamentus_draw,
    .hit_wpn = eAquamentus_hit_wpn,
    .takehit = eAquamentus_takehit,
    .death_sfx = eAquamentus_death_sfx,
};

/* ── eGohma ─────────────────────────────────────────────────────────────── */

void eGohma_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)x; (void)y; (void)clk;
    en_init(e, FX(128), FX(48), id, 0);
    e->cls = EC_GOHMA;
    e->hxofs = -16;
    e->hxsz = 48;
    e->yofs = FX(57);
    cont_sfx(SFX_DODONGO);

    if (newtiles()) {
        e->dummy_int[0] = G.nets + 5340;
        switch (e->id) {
        case eBGOHMA:
            e->dummy_int[0] += 20;
            break;
        case eGOHMA3:
            e->dummy_int[0] += 40;
            break;
        case eGOHMA4:
            e->dummy_int[0] += 60;
            break;
        }
    } else
        e->dummy_int[0] = 180;
}

static bool eGohma_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);
    if ((e->clk & 63) == 0) {
        if (e->clk & 64)
            e->dir ^= 1;
        else
            e->dir = zc_rand() % 3 + 1;
    }
    if ((e->clk & 63) == 3) {
        int x = fx_toi(e->x), y2 = fx_toi(e->y + FX(2));
        switch (e->id) {
        case eRGOHMA:
        case eBGOHMA:
            addEwpn(x, y2, ewFireball, 1, en_d(e)->wdp, 0);
            break;
        case eGOHMA3:
            addEwpn(x, y2, ewFireball, 1, en_d(e)->wdp, LEFT + 1);
            addEwpn(x, y2, ewFireball, 1, en_d(e)->wdp, 0);
            addEwpn(x, y2, ewFireball, 1, en_d(e)->wdp, RIGHT + 1);
            break;
        }
    }
    if ((e->id == eGOHMA4) && e->clk3 >= 16 && e->clk3 < 116) {
        if (!(e->clk3 % 8)) {
            addEwpn(fx_toi(e->x), fx_toi(e->y + FX(4)), ewFlame, 0, 4 * DAMAGE_MULTIPLIER, 255);
            sfx(SFX_FIRE, xpan(e));

            int i = list_count(&G.Ewpns) - 1;
            ZcSprite *ew = list_spr(&G.Ewpns, i);
            if (Q->weapons[ewFLAME].frames > 1 && ew)
                ew->aframe = zc_rand() % Q->weapons[ewFLAME].frames;
            for (int j = list_count(&G.Ewpns) - 1; j > 0; j--)
                list_swap(&G.Ewpns, j, j - 1);
        }
    }
    if (e->clk & 1)
        ev_move(e, FX(1));
    if (++e->clk3 >= 400)
        e->clk3 = 0;
    return en_animate(e, index);
}

static void eGohma_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (e->clk < 0 || e->dying) {
        en_draw(e, b);
        return;
    }

    if (newtiles()) {
        // left side
        e->xofs = FX(-16);
        e->flip = 0;
        e->tile += (3 * ((e->clk & 48) >> 4));
        en_draw(e, b);

        // right side
        e->xofs = FX(16);
        e->tile = e->dummy_int[0];
        e->tile += (3 * ((e->clk & 48) >> 4)) + 2;
        en_draw(e, b);

        // body
        e->xofs = 0;
        e->tile = e->dummy_int[0];
        if (e->clk3 < 16)
            e->tile += 7;
        else if (e->clk3 < 116)
            e->tile += 10;
        else if (e->clk3 < 132)
            e->tile += 7;
        else
            e->tile += ((e->clk3 - 132) & 8) ? 4 : 1;
        en_draw(e, b);
    } else {
        // left side
        e->xofs = FX(-16);
        e->flip = 0;
        if (!(e->clk & 16)) {
            e->tile += 2;
            e->flip = 1;
        }
        en_draw(e, b);

        // right side
        e->tile = e->dummy_int[0];
        e->xofs = FX(16);
        if ((e->clk & 16))
            e->tile += 2;
        en_draw(e, b);

        // body
        e->tile = e->dummy_int[0];
        e->xofs = 0;
        if (e->clk3 < 16)
            e->tile += 4;
        else if (e->clk3 < 116)
            e->tile += 5;
        else if (e->clk3 < 132)
            e->tile += 4;
        else
            e->tile += ((e->clk3 - 132) & 8) ? 3 : 1;
        en_draw(e, b);
    }
}

static int eGohma_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpny;
    if (e->dying || e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wFire:
    case wLitBomb:
    case wBomb:
    case wLitSBomb:
    case wSBomb:
    case wBait:
    case wWhistle:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
    case wFSparkle:
    case wPhantom:
        return 0;
    case wArrow:
        if (wpnDir == UP && abs(fx_toi(e->x) - wpnx) <= 8 && e->clk3 >= 16 && e->clk3 < 116) {
            if ((e->id < eGOHMA3) ||
                ((e->id == eGOHMA3) && (current_item(itype_arrow) >= 2)) ||
                ((e->id == eGOHMA4) && (current_item(itype_arrow) == 3))) {
                e->hp -= power;
                e->hclk = 33;
                break;
            }
        }
        /* fall through */
    default:
        sfx(SFX_CHINK, xpan(e));
        return 1;
    }
    sfx(SFX_EHIT, xpan(e));
    sfx(SFX_GASP, xpan(e));
    return 1;
}

const EnClass ec_eGohma = {
    .animate = eGohma_animate,
    .draw = eGohma_draw,
    .takehit = eGohma_takehit,
    .death_sfx = dodongo_death_sfx,     /* (eGohma's own: the same) */
};

/* ── eLilDig ────────────────────────────────────────────────────────────── */

void eLilDig_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_LILDIG;
    loadpalset(csBOSS, pSprite(spDIG));
    e->count_enemy = (e->id == (e->id & 0xFF));
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 4360 + (((e->id & 0xFF) - eDIGPUP2) * 40);
        if ((e->id & 0xFF) == eDIGPUP1)
            e->dummy_int[0] -= 160;
        e->frate = 16;
    } else
        e->dummy_int[0] = 160;
}

static bool eLilDig_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);

    if (e->misc <= 128) {
        if (!(++e->misc & 31))
            e->step += fx_d(0.25);
    }
    en_variable_walk_8(e, 2, 16, spw_floater);
    return en_animate(e, index);
}

static void eLilDig_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        switch (e->dir - 8) {                       //directions get screwed up after 8.  *shrug*
        case UP:                                    //u
            e->flip = 0;
            break;
        case L_UP:                                  //d
            e->flip = 0;
            e->tile += 4;
            break;
        case L_DOWN:                                //l
            e->flip = 0;
            e->tile += 8;
            break;
        case LEFT:                                  //r
            e->flip = 0;
            e->tile += 12;
            break;
        case R_DOWN:                                //ul
            e->flip = 0;
            e->tile += 20;
            break;
        case DOWN:                                  //ur
            e->flip = 0;
            e->tile += 24;
            break;
        case R_UP:                                  //dl
            e->flip = 0;
            e->tile += 28;
            break;
        case RIGHT:                                 //dr
            e->flip = 0;
            e->tile += 32;
            break;
        }
        e->tile += f2;
    } else
        e->tile += (e->clk >= 6) ? 1 : 0;
    en_draw(e, b);
}

const EnClass ec_eLilDig = {
    .animate = eLilDig_animate,
    .draw = eLilDig_draw,
};

/* ── eBigDig ────────────────────────────────────────────────────────────── */

void eBigDig_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_BIGDIG;
    e->superman = 1;
    e->hxofs = e->hyofs = -8;
    e->hxsz = e->hysz = 32;
    loadpalset(csBOSS, pSprite(spDIG));
    cont_sfx(SFX_VADER);
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 4000;
        e->frate = 8;
        if (e->id == eDIG3)
            e->dummy_int[0] += 200;
    } else
        e->dummy_int[0] = e->tile;
}

static bool eBigDig_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    switch (e->misc) {
    case 0:
        ev_variable_walk_8_7(e, 2, 16, spw_floater, -8, -16, 23, 23);
        break;
    case 1:
        ++e->misc;
        break;
    case 2: {
        ZcSprite *k;
        if (e->id == eDIG3) {
            k = spr_new();
            eLilDig_init(k, e->x, e->y, eDIGPUP2 + 0x1000, -15);
            list_add(&G.guys, k);
            k = spr_new();
            eLilDig_init(k, e->x, e->y, eDIGPUP3 + 0x1000, -15);
            list_add(&G.guys, k);
            k = spr_new();
            eLilDig_init(k, e->x, e->y, eDIGPUP4 + 0x1000, -15);
            list_add(&G.guys, k);
        } else {
            k = spr_new();
            eLilDig_init(k, e->x, e->y, eDIGPUP1 + 0x1000, -15);
            list_add(&G.guys, k);
        }

        stop_sfx(SFX_VADER);
        sfx(SFX_GASP, xpan(e));
        return true;
    }
    }
    return en_animate(e, index);
}

static void eBigDig_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = enemy_f2(e);

    if (newtiles()) {
        switch (e->dir - 8) {                       //directions get screwed up after 8.  *shrug*
        case UP:                                    //u
            e->flip = 0;
            break;
        case L_UP:                                  //d
            e->flip = 0;
            e->tile += 8;
            break;
        case L_DOWN:                                //l
            e->flip = 0;
            e->tile += 40;
            break;
        case LEFT:                                  //r
            e->flip = 0;
            e->tile += 48;
            break;
        case R_DOWN:                                //ul
            e->flip = 0;
            e->tile += 80;
            break;
        case DOWN:                                  //ur
            e->flip = 0;
            e->tile += 88;
            break;
        case R_UP:                                  //dl
            e->flip = 0;
            e->tile += 120;
            break;
        case RIGHT:                                 //dr
            e->flip = 0;
            e->tile += 128;
            break;
        }
        e->tile += (f2 * 2);
    } else {
        e->tile += (f2) ? 0 : 2;
        e->flip = (e->clk & 1) ? 1 : 0;
    }
    e->xofs -= FX(8);
    e->yofs -= FX(8);
    en_drawblock(e, b, 15);
    e->xofs += FX(8);
    e->yofs += FX(8);
}

static int eBigDig_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)power; (void)wpnx; (void)wpny; (void)wpnDir;
    if (wpnId == wWhistle && e->misc == 0)
        e->misc = 1;
    return 0;
}

const EnClass ec_eBigDig = {
    .animate = eBigDig_animate,
    .draw = eBigDig_draw,
    .takehit = eBigDig_takehit,
};

/* ── eGanon ─────────────────────────────────────────────────────────────── */

void eGanon_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_GANON;
    loadpalset(csBOSS, pSprite(spGANON));
    e->hxofs = e->hyofs = 8;

    e->clk2 = 70;
    e->misc = -1;
    e->mainguy = !getmapflag0();
}

static bool eGanon_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);

    switch (e->misc) {
    case -1:
        e->misc = 0;
        /* fall through */
    case 0:
        if (++e->clk2 > 72 && !(zc_rand() & 3)) {
            addEwpn(fx_toi(e->x), fx_toi(e->y), ewFireball, 1, en_d(e)->wdp, 0);
            e->clk2 = 0;
        }
        e->Stunclk = 0;
        ev_constant_walk3(e, 5, 72, spw_none);
        break;

    case 1:
    case 2:
        if (--e->Stunclk <= 0) {
            int r = zc_rand();
            if (r & 1) {
                e->y = FX(96);
                if (r & 2)
                    e->x = FX(160);
                else
                    e->x = FX(48);
                if (tooclose(fx_toi(e->x), fx_toi(e->y), 48))
                    e->x = FX(208) - e->x;
            }
            loadpalset(csBOSS, pSprite(spGANON));
            e->misc = 0;
        }
        break;
    case 3: {
        if (e->hclk > 0)
            break;
        e->misc = 4;
        e->clk = 0;
        e->hxofs = 1000;
        loadpalset(9, pSprite(spPILE));
        music_stop();
        stop_sfx(SFX_ROAR);
        sfx(SFX_GASP, xpan(e));
        sfx1(SFX_GANON);
        ZcSprite *it = spr_new();
        item_init(it, e->x + FX(8), e->y + FX(8), iPile, ipDUMMY, 0);
        list_add(&G.items_list, it);
        break;
    }

    case 4:
        if (e->clk >= 80) {
            e->misc = 5;
            if (getmapflag0()) {
                G.lvlitems[G.level] |= liBOSS;
                play_DmapMusic();
                return true;
            }
            sfx1(SFX_CLEARED);
            ZcSprite *it = spr_new();
            item_init(it, e->x + FX(8), e->y + FX(8), iBigTri, ipBIGTRI, 0);
            list_add(&G.items_list, it);
        }
        break;
    }
    return en_animate(e, index);
}

static int eGanon_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    switch (e->misc) {
    case 0:
        if (wpnId != wSword)
            return 0;
        e->hp -= power;
        if (e->hp > 0) {
            e->misc = 1;
            e->Stunclk = 64;
        } else {
            loadpalset(csBOSS, pSprite(spBROWN));
            e->misc = 2;
            e->Stunclk = 284;
            e->hp = guysbuf[eGANON].hp;             //16*DAMAGE_MULTIPLIER;
        }
        sfx(SFX_EHIT, xpan(e));
        sfx(SFX_GASP, xpan(e));
        return 1;

    case 2:
        if (wpnId != wArrow || current_item(itype_arrow) < 2)
            return 0;
        e->misc = 3;
        e->hclk = 81;
        loadpalset(9, pSprite(spBROWN));
        return 1;
    }
    return 0;
}

static void eGanon_draw_guts(ZcSprite *e, const ZcBmp *b)
{
    int c = (e->clk >> 3) < 8 ? (e->clk >> 3) : 8;      /* min(clk >> 3, 8) */
    e->tile = e->clk < 24 ? 74 : 75;
    zfix x = e->x, y = e->y;
    overtile16(b, e->tile, fx_toi(x + FX(8)), fx_toi(y + FX(c) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(8)), fx_toi(y + FX(16) - FX(c) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(c)), fx_toi(y + FX(8) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(16) - FX(c)), fx_toi(y + FX(8) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(c)), fx_toi(y + FX(c) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(16) - FX(c)), fx_toi(y + FX(c) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(c)), fx_toi(y + FX(16) - FX(c) + FX(56)), 9, 0);
    overtile16(b, e->tile, fx_toi(x + FX(16) - FX(c)), fx_toi(y + FX(16) - FX(c) + FX(56)), 9, 0);
}

static void eGanon_draw_flash(ZcSprite *e, const ZcBmp *b)
{
    int clk = e->clk;
    int c = clk - (clk >> 2);
    zfix x = e->x, y = e->y;
    e->cs = (G.frame & 3) + 6;
    int cs = e->cs;
    overtile16(b, 194, fx_toi(x + FX(8)), fx_toi(y + FX(8) - FX(clk) + FX(56)), cs, 0);
    overtile16(b, 194, fx_toi(x + FX(8)), fx_toi(y + FX(8) + FX(clk) + FX(56)), cs, 2);
    overtile16(b, 195, fx_toi(x + FX(8) - FX(clk)), fx_toi(y + FX(8) + FX(56)), cs, 0);
    overtile16(b, 195, fx_toi(x + FX(8) + FX(clk)), fx_toi(y + FX(8) + FX(56)), cs, 1);
    overtile16(b, 196, fx_toi(x + FX(8) - FX(c)), fx_toi(y + FX(8) - FX(c) + FX(56)), cs, 0);
    overtile16(b, 196, fx_toi(x + FX(8) + FX(c)), fx_toi(y + FX(8) - FX(c) + FX(56)), cs, 1);
    overtile16(b, 196, fx_toi(x + FX(8) - FX(c)), fx_toi(y + FX(8) + FX(c) + FX(56)), cs, 2);
    overtile16(b, 196, fx_toi(x + FX(8) + FX(c)), fx_toi(y + FX(8) + FX(c) + FX(56)), cs, 3);
}

static void eGanon_draw(ZcSprite *e, const ZcBmp *b)
{
    switch (e->misc) {
    case 0:
        if ((e->clk & 3) == 3)
            e->tile = (zc_rand() % 5) * 2 + 260;
        /* if (db != 999): ZC's debug variable, never 999 */
        break;
    case 2:
        if (e->Stunclk < 64 && (e->Stunclk & 1))
            break;
        /* fall through */
    case -1:
    case 1:
    case 3:
        en_drawblock(e, b, 15);
        break;
    case 4:
        eGanon_draw_guts(e, b);
        eGanon_draw_flash(e, b);
        break;
    }
}

const EnClass ec_eGanon = {
    .animate = eGanon_animate,
    .takehit = eGanon_takehit,
    .draw = eGanon_draw,
};

/* ── getBigTri ──────────────────────────────────────────────────────────── */

/*
 * ZC's getBigTri runs 24*8 frames of its own:
 *
 *   sfx(SFX_CLEARED); guys.clear(); draw_screen(tmpscr, 0, 0);
 *   for (f = 0; f < 24*8 && !zc_state; f++) { ...; advanceframe(); }
 *   play_DmapMusic(); game.lvlitems[dlevel] |= liBOSS; setmapflag();
 *
 * Here, in three parts for a mode of the game's frames to drive:
 * getBigTri_start(), then getBigTri_frame(f) for f = 0, 1 ... each frame
 * (before it's shown) until it returns false, then getBigTri_end().
 *
 *     0 BIGTRI out, WHITE flash in
 *     4 WHITE flash out, PILE cset white
 *     8 WHITE in
 *   ...
 *   188 WHITE out
 *   191 PILE cset red
 *   200 top SHUTTER opens
 *   209 bottom SHUTTER opens
 */
void getBigTri_start(void)
{
    sfx1(SFX_CLEARED);
    list_clear(&G.guys);
    draw_screen();
}

/* the loop's body for frame f; false: f is past the end */
bool getBigTri_frame(int f)
{
    if (f >= 24 * 8)
        return false;
    if (f == 4) {
        for (int i = 1; i < 16; i++)
            G.pal[CSET(9) + i][0] = G.pal[CSET(9) + i][1] = G.pal[CSET(9) + i][2] = 63;
    }
    if ((f & 7) == 0) {
        for (int cs = 2; cs < 5; cs++) {
            for (int i = 1; i < 16; i++)
                G.pal[CSET(cs) + i][0] = G.pal[CSET(cs) + i][1] = G.pal[CSET(cs) + i][2] = 63;
        }
        /* (zc_sync_pal = true) */
    }
    if ((f & 7) == 4)
        loadlvlpal(Q->dmaps[G.dmap].color);
    if (f == 191)
        loadpalset(9, pSprite(spPILE));
    return true;
}

void getBigTri_end(void)
{
    play_DmapMusic();
    G.lvlitems[G.level] |= liBOSS;
    setmapflag0();
}
