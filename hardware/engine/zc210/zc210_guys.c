/*
 * Zelda Classic 2.10's enemies: the enemy base class and the guy class
 * (guys.cpp, lines 1-1633), the class table and the virtual dispatchers,
 * and guys.cpp's "misc code" (its last part: adding enemies and items,
 * loading a room's guys and enemies, shops and messages, money and
 * magic, collisions), plus zelda.cpp's GuyX ... GuyCount.
 *
 * See zc210_spr.h for how the C++ became C.  A plain `enemy` (addenemy's
 * default) has cls EC_MAX: no class, all of enemy's own methods.
 */
#include "zc210_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CSET
#define CSET(c) ((c) << 4)
#endif

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* zelda.cpp's tables */
static const int startguy[8] = {-13, -13, -13, -14, -15, -18, -21, -40};
static const uint8_t stx[4][9] =
{
    { 48, 80, 80, 96, 112, 144, 160, 160, 192},
    { 48, 80, 80, 96, 128, 144, 160, 160, 192},
    { 80, 80, 128, 128, 160, 160, 192, 192, 208},
    { 32, 48, 48, 80, 80, 112, 112, 160, 160}
};
static const uint8_t sty[4][9] =
{
    {112, 64, 128, 96, 80, 96, 64, 128, 112},
    { 48, 32, 96, 64, 80, 64, 32, 96, 48},
    { 32, 128, 64, 96, 64, 96, 48, 112, 80},
    { 80, 48, 112, 64, 96, 64, 96, 32, 128}
};
static const uint8_t ten_rupies_x[10] = {120, 112, 128, 96, 112, 128, 144, 112, 128, 120};
static const uint8_t ten_rupies_y[10] = {49, 65, 65, 81, 81, 81, 81, 97, 97, 113};

/* add a new sprite to a list (guys.add(new ...)) */
static inline void add_to(ZcList *l, ZcSprite *s) { (void)list_add(l, s); }

/**********************************/
/*******  The class table   *******/
/**********************************/

#define EN_CLASS_ENTRY(c, name) [c] = &ec_##name,
const EnClass *const en_classes[EC_MAX] = {
    [EC_GUY] = &ec_guy,
    EN_CLASSES(EN_CLASS_ENTRY)
};
#undef EN_CLASS_ENTRY

static inline const EnClass *ecls(const ZcSprite *e)
{
    return e->cls < EC_MAX ? en_classes[e->cls] : NULL;
}

/* the virtual methods: the class's, else enemy's (else sprite's) */
#define EV_CALL(m, base, ...) \
    const EnClass *c_ = ecls(e); \
    if (c_ && c_->m) \
        return c_->m(e, __VA_ARGS__); \
    return base(e, __VA_ARGS__)
#define EV_VCALL(m, base, ...) \
    const EnClass *c_ = ecls(e); \
    if (c_ && c_->m) \
        c_->m(e, __VA_ARGS__); \
    else \
        base(e, __VA_ARGS__)

bool ev_animate(ZcSprite *e, int index) { EV_CALL(animate, en_animate, index); }
void ev_draw(ZcSprite *e, const ZcBmp *b) { EV_VCALL(draw, en_draw, b); }
void ev_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{ EV_VCALL(drawshadow, en_drawshadow, b, translucent); }
void ev_move_xy(ZcSprite *e, zfix dx, zfix dy) { EV_VCALL(move_xy, en_move_xy, dx, dy); }
void ev_move(ZcSprite *e, zfix s) { EV_VCALL(move, en_move, s); }
int  ev_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{ EV_CALL(takehit, en_takehit, wpnId, power, wpnx, wpny, wpnDir); }
bool ev_Dead(ZcSprite *e, int index) { EV_CALL(Dead, en_Dead, index); }
bool ev_hit(ZcSprite *e, ZcSprite *s) { EV_CALL(hit, en_hit, s); }
bool ev_hit_rect(ZcSprite *e, int tx, int ty, int txsz, int tysz)
{ EV_CALL(hit_rect, en_hit_rect, tx, ty, txsz, tysz); }
bool ev_hit_wpn(ZcSprite *e, ZcSprite *w) { EV_CALL(hit_wpn, en_hit_wpn, w); }
bool ev_canmove7(ZcSprite *e, int ndir, zfix s, int special, int dx1, int dy1, int dx2, int dy2)
{ EV_CALL(canmove7, en_canmove7, ndir, s, special, dx1, dy1, dx2, dy2); }
void ev_newdir3(ZcSprite *e, int rate, int homing, int special)
{ EV_VCALL(newdir3, en_newdir3, rate, homing, special); }
void ev_constant_walk3(ZcSprite *e, int rate, int homing, int special)
{ EV_VCALL(constant_walk3, en_constant_walk3, rate, homing, special); }
void ev_variable_walk_8_7(ZcSprite *e, int rate, int newclk, int special,
                          int dx1, int dy1, int dx2, int dy2)
{ EV_VCALL(variable_walk_8_7, en_variable_walk_8_7, rate, newclk, special, dx1, dy1, dx2, dy2); }
void ev_newdir_8_6(ZcSprite *e, int rate, int special, int dx1, int dy1, int dx2, int dy2)
{ EV_VCALL(newdir_8_6, en_newdir_8_6, rate, special, dx1, dy1, dx2, dy2); }
void ev_floater_walk7(ZcSprite *e, int rate, int newclk, zfix ms, zfix ss, int s, int p, int g)
{ EV_VCALL(floater_walk7, en_floater_walk7, rate, newclk, ms, ss, s, p, g); }

/* no parameters but e: no __VA_ARGS__ */
void ev_death_sfx(ZcSprite *e)
{
    const EnClass *c = ecls(e);
    if (c && c->death_sfx)
        c->death_sfx(e);
    else
        en_death_sfx(e);
}

void ev_kickbucket(ZcSprite *e)
{
    const EnClass *c = ecls(e);
    if (c && c->kickbucket)
        c->kickbucket(e);
    else
        en_kickbucket(e);
}

/* enemy has no draw2 or drawcloaked2: sprite's, which draw nothing */
void ev_draw2(ZcSprite *e, const ZcBmp *b)
{
    const EnClass *c = ecls(e);
    if (c && c->draw2)
        c->draw2(e, b);
}

void ev_drawcloaked2(ZcSprite *e, const ZcBmp *b)
{
    const EnClass *c = ecls(e);
    if (c && c->drawcloaked2)
        c->drawcloaked2(e, b);
}

#undef EV_CALL
#undef EV_VCALL

/**********************************/
/*******  guys.cpp's globals  *****/
/**********************************/

bool can_do_clock(void)
{
    if (G.watch || hasBoss() || (zc_rule(Q, qr_NOCLOCKS)))
        return false;
    if (list_idFirst(&G.items_list, iClock) >= 0)
        return false;
    return true;
}

bool m_walkflag(int x, int y, int special)
{
    int yg = (special == spw_floater) ? 8 : 0;

    if (x < 16 || y < 16 - yg || x >= 240 || y >= 160)
        return true;

    if (isdungeon() || special == spw_wizzrobe) {
        if (y < 32 - yg || y >= 144)
            return true;
        if (x < 32 || x >= 224)
            if (special != spw_door)                        // walk in door way
                return true;
    }

    switch (special) {
    case spw_clipbottomright:
        if (y >= 128)
            return true;
        /* fall through */
    case spw_clipright:
        if (x >= 208)
            return true;
        break;
    case spw_wizzrobe:
    case spw_floater:
        return false;
    }

    x &= (special == spw_halfstep) ? (~7) : (~15);
    y &= (special == spw_halfstep) ? (~7) : (~15);

    if (special == spw_water)
        return water_walkflag(x, y + 8, 1) || water_walkflag(x + 8, y + 8, 1);

    return _walkflag(x, y + 8, 1) || _walkflag(x + 8, y + 8, 1) ||
           COMBOTYPE(x, y + 8) == cPIT || COMBOTYPE(x + 8, y + 8) == cPIT;
}

int link_on_wall(void)
{
    int lx = fx_toi(LinkX());
    int ly = fx_toi(LinkY());
    if (lx >= 48 && lx <= 192) {
        if (ly == 32)
            return UP + 1;
        if (ly == 128)
            return DOWN + 1;
    }
    if (ly >= 48 && ly <= 112) {
        if (lx == 32)
            return LEFT + 1;
        if (lx == 208)
            return RIGHT + 1;
    }
    return 0;
}

bool tooclose(int x, int y, int d)
{
    return (abs(fx_toi(LinkX()) - x) < d && abs(fx_toi(LinkY()) - y) < d);
}

bool isflier(int id)
{
    switch (id & 0x0FFF) {
    case ePEAHAT:
    case eKEESE1:
    case eKEESE2:
    case eKEESE3:
    case eKEESETRIB:
    case eBAT:
    case ePATRA1:
    case ePATRA2:
    case ePATRAL2:
    case ePATRAL3:
    case ePATRABS:
    case eITEMFAIRY:
        return true;
    }
    return false;
}

bool isfloater(int id)
{
    switch (id & 0x0FFF) {
    case eMANHAN:
    case eMANHAN2:
        return true;
    }
    return isflier(id);
}

/**********************************/
/*******  Enemy Base Class  *******/
/**********************************/

void en_init(ZcSprite *e, zfix X, zfix Y, int Id, int Clk)
{
    e->kind = SK_ENEMY;
    e->cls = EC_MAX;                /* a plain enemy; the classes set theirs */
    e->x = X;
    e->y = Y;
    e->id = Id;
    e->did = Id & 255;              /* d = guysbuf + (id & 255) */
    e->clk = Clk;
    e->fading = e->misc = e->clk2 = e->clk3 = e->stunclk = e->hclk = e->sclk = 0;
    e->grumble = e->movestatus = e->foobyte = 0;
    e->timer = 0;
    e->yofs = FX(54);

    const guydata *d = en_d(e);
    e->hp = d->hp;
    e->cs = d->cset;
    e->tile = d->tile;
    e->step = fx_d(d->step / 100.0);
    e->item_set = (uint8_t)d->item_set;
    e->grumble = (uint8_t)d->grumble;
    e->frate = d->frate;
    if (e->frate == 0)
        e->frate = 256;

    e->superman = (int)((d->flags & (guy_superman | guy_sbombonly)) >> 3);
    if (e->superman > 2)
        e->superman = 2;

    e->leader = e->itemguy = e->dying = e->scored = false;
    e->canfreeze = e->count_enemy = e->mainguy = true;
    e->dir = zc_rand() & 3;
}

// Supplemental animation code that all derived classes should call
// as a return value for animate().
// Handles the death animation and returns true when enemy is finished.
bool en_Dead(ZcSprite *e, int index)
{
    if (e->dying) {
        --e->clk2;
        if (e->clk2 == 12 && e->hp > -1000)                // not killed by ringleader
            ev_death_sfx(e);
        if (e->clk2 == 0) {
            if (index > -1 && (en_d(e)->flags & guy_neverret))
                never_return(index);
            if (e->leader)
                kill_em_all();
            en_leave_item(e);
            return true;
        }
    }
    return false;
}

// Basic animation code that all derived classes should call.
// The one with an index is the one that is called by
// the guys sprite list; index is the enemy's index in the list.
bool en_animate(ZcSprite *e, int index)
{
    (void)index;
    // clk is incremented here
    if (++e->clk >= e->frate)
        e->clk = 0;
    // hit and death handling
    if (e->hclk > 0)
        --e->hclk;
    if (e->stunclk > 0)
        --e->stunclk;

    if (!e->dying && e->hp <= 0) {
        if (e->itemguy && G.hasitem == 2) {
            ZcSprite *it = list_spr(&G.items_list, G.itemindex);
            if (it) {
                it->x = e->x;
                it->y = e->y - FX(2);
            }
        }
        e->dying = true;
        if (e->fading == fade_flash_die)
            e->clk2 = 19 + 18 * 4;
        else {
            e->clk2 = G.BSZ ? 15 : 19;
            if (e->fading != fade_blue_poof)
                e->fading = 0;
        }
        if (e->itemguy) {
            G.hasitem = 0;
            e->item_set = 0;
        }
        if (G.scr < 128 && e->count_enemy)
            G.game_guys[(G.map << 7) + G.scr] -= 1;
    }

    e->scored = false;

    // returns true when enemy is defeated
    return ev_Dead(e, -1);
}

// to allow for different sfx on defeating enemy
void en_death_sfx(ZcSprite *e)
{
    sfx(SFX_EDEAD, pan(fx_toi(e->x)));
}

void en_move_xy(ZcSprite *e, zfix dx, zfix dy)
{
    if (!G.watch) {
        e->x += dx;
        e->y += dy;
    }
}

void en_move(ZcSprite *e, zfix s)
{
    if (!G.watch)
        spr_move(e, s);
}

void en_leave_item(ZcSprite *e)
{
    int i = -1;
    int r = zc_rand() % 100;

    if (zc_rule(Q, qr_ENABLEMAGIC) && (G.maxmagic > 0)) {
        switch (e->item_set) {
        case isDEFAULT:
            if (r < 3)       i = iFairyMoving;                          // 3%
            else if (r < 8)  i = i5Rupies;                              // 5%
            else if (r < 20) i = iHeart;                                // 12%
            else if (r < 40) i = iRupy;                                 // 20%
            break;                                                      // 60%

        case isBOMBS:
            if (r < 2)       i = iFairyMoving;                          // 2%
            else if (r < 6)  i = can_do_clock() ? iClock : -1;          // 4%
            else if (r < 16) i = iRupy;                                 // 10%
            else if (r < 20) i = i5Rupies;                              // 4%
            else if (r < 30) i = iHeart;                                // 10%
            else if (r < 42) i = iBombs;                                // 12%
            break;                                                      // 58%

        case isMAGICBOMBS:
            if (r < 2)       i = iFairyMoving;                          // 2%
            else if (r < 4)  i = iLMagic;                               // 2%
            else if (r < 8)  i = iSMagic;                               // 4%
            else if (r < 12) i = can_do_clock() ? iClock : -1;          // 4%
            else if (r < 22) i = iRupy;                                 // 10%
            else if (r < 26) i = i5Rupies;                              // 4%
            else if (r < 36) i = iHeart;                                // 10%
            else if (r < 48) i = iBombs;                                // 12%
            break;                                                      // 52%

        case isMONEY:
            if (r < 3)       i = iFairyMoving;                          // 3%
            else if (r < 8)  i = can_do_clock() ? iClock : -1;          // 5%
            else if (r < 23) i = i5Rupies;                              // 15%
            else if (r < 33) i = iHeart;                                // 10%
            else if (r < 55) i = iRupy;                                 // 22%
            break;                                                      // 45%

        case isMAGICMONEY:
            if (r < 3)       i = iFairyMoving;                          // 3%
            else if (r < 6)  i = iLMagic;                               // 3%
            else if (r < 12) i = iSMagic;                               // 6%
            else if (r < 17) i = can_do_clock() ? iClock : -1;          // 5%
            else if (r < 32) i = i5Rupies;                              // 15%
            else if (r < 42) i = iHeart;                                // 10%
            else if (r < 64) i = iRupy;                                 // 22%
            break;                                                      // 36%

        case isLIFE:
            if (r < 8)       i = iFairyMoving;                          // 8%
            else if (r < 16) i = iRupy;                                 // 8%
            else if (r < 48) i = iHeart;                                // 32%
            break;                                                      // 52%

        case isMAGICLIFE:
            if (r < 4)       i = iFairyMoving;                          // 4%
            else if (r < 8)  i = iLMagic;                               // 4%
            else if (r < 16) i = iSMagic;                               // 8%
            else if (r < 32) i = iRupy;                                 // 16%
            else if (r < 80) i = iHeart;                                // 48%
            break;                                                      // 20%

        case isMAGIC:
            if (r < 8)       i = iLMagic;                               // 8%
            else if (r < 32) i = iSMagic;                               // 16%
            break;                                                      // 76%

        case isMAGIC2:
            if (r < 25)      i = iLMagic;                               // 25%
            else             i = iSMagic;                               // 75%
            break;                                                      // 0%

        case isBOMB100:
            i = iBombs;
            break;                                                      // 100%
        case isSBOMB100:
            i = iSBomb;
            break;                                                      // 100%
        }
    } else {
        switch (e->item_set) {
        case isDEFAULT:
            if (r < 3)       i = iFairyMoving;                          // 3%
            else if (r < 8)  i = i5Rupies;                              // 5%
            else if (r < 20) i = iHeart;                                // 12%
            else if (r < 40) i = iRupy;                                 // 20%
            break;                                                      // 60%

        case isMAGICBOMBS:
        case isBOMBS:
            if (r < 2)       i = iFairyMoving;                          // 2%
            else if (r < 6)  i = can_do_clock() ? iClock : -1;          // 4%
            else if (r < 16) i = iRupy;                                 // 10%
            else if (r < 20) i = i5Rupies;                              // 4%
            else if (r < 30) i = iHeart;                                // 10%
            else if (r < 42) i = iBombs;                                // 12%
            break;                                                      // 58%

        case isMAGICMONEY:
        case isMONEY:
            if (r < 3)       i = iFairyMoving;                          // 3%
            else if (r < 8)  i = can_do_clock() ? iClock : -1;          // 5%
            else if (r < 23) i = i5Rupies;                              // 15%
            else if (r < 33) i = iHeart;                                // 10%
            else if (r < 55) i = iRupy;                                 // 22%
            break;                                                      // 45%

        case isMAGICLIFE:
        case isLIFE:
            if (r < 8)       i = iFairyMoving;                          // 8%
            else if (r < 16) i = iRupy;                                 // 8%
            else if (r < 48) i = iHeart;                                // 32%
            break;                                                      // 52%

        case isBOMB100:
            i = iBombs;
            break;                                                      // 100%
        case isSBOMB100:
            i = iSBomb;
            break;                                                      // 100%
        }
    }

    /* (i -1 too: an item of no kind, as ZC adds one) */
    if (i != iFairyMoving || !m_walkflag(fx_toi(e->x), fx_toi(e->y), 0)) {
        ZcSprite *it = spr_new();
        item_init(it, e->x, e->y, i, ipBIGRANGE + ipTIMER, 0);
        add_to(&G.items_list, it);
    }
}

// auomatically kill off enemy (for rooms with ringleaders)
void en_kickbucket(ZcSprite *e)
{
    if (!e->superman)
        e->hp = -1000;                                      // don't call death_sfx()
}

// take damage or ignore it
int en_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    if (e->dying || e->clk < 0 || e->hclk > 0)
        return 0;
    if (e->superman && !(wpnId == wSBomb && e->superman == 2)     // vulnerable to super bombs
            // fire boomerang, for nailing untouchable enemies
            && !(wpnId == wBrang && current_item(itype_brang) == 3))
        return 0;

    const guydata *d = en_d(e);
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wLitBomb:
    case wLitSBomb:
    case wBait:
    case wWhistle:
    case wWind:
    case wSSparkle:
    case wGSparkle:
    case wMSparkle:
        return 0;
    case wFSparkle:
        ev_takehit(e, wSword, DAMAGE_MULTIPLIER >> 1, wpnx, wpny, wpnDir);
        break;
    case wBrang:
        if (!(d->flags & guy_bhit)) {
            e->stunclk = 160;
            if (current_item(itype_brang) == 3)
                ev_takehit(e, wSword, 2 * DAMAGE_MULTIPLIER, wpnx, wpny, wpnDir);
            break;
        }
        /* fall through */
    case wHookshot:
        if (!(d->flags & guy_bhit)) {
            e->stunclk = 160;
            break;
        }
        /* fall through */
    case wHSHandle:
        if (!(d->flags & guy_bhit)) {
            e->stunclk = 160;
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
    // arrow keeps going
    return ((wpnId == wArrow) && (current_item(itype_arrow) > 2)) ? 0 : 1;
}

bool en_dont_draw(ZcSprite *e)
{
    const guydata *d = en_d(e);
    if (e->fading == fade_invisible || (e->fading == fade_flicker && (e->clk & 1)))
        return true;
    if (d->flags & guy_invisible)
        return true;
    if ((d->flags & lens_only) && !G.lensclk)
        return true;
    return false;
}

// base drawing function to be used by all derived classes instead of
// sprite::draw()
void en_draw(ZcSprite *e, const ZcBmp *b)
{
    if (en_dont_draw(e))
        return;

    int cshold = e->cs;
    if (e->dying) {
        if (e->clk2 >= 19) {
            if (!(e->clk2 & 2))
                spr_draw(e, b);
            return;
        }
        e->flip = 0;
        e->tile = Q->weapons[iwDeath].tile;

        if (G.BSZ)
            e->tile += imin((15 - e->clk2) / 3, 4);
        else if (e->clk2 > 6 && e->clk2 <= 12)
            ++e->tile;

        if (G.BSZ || e->fading == fade_blue_poof)
            e->cs = Q->weapons[iwDeath].csets & 15;
        else
            e->cs = (((e->clk2 + 5) >> 1) & 3) + 6;
    } else if (e->hclk > 0 && (e->hclk < 33 || e->id == eGANON))
        e->cs = (((e->hclk - 1) >> 1) & 3) + 6;
    if ((tmpscr->flags3 & fINVISROOM) && !(current_item(itype_amulet)))
        spr_drawcloaked(e, b);
    else
        spr_draw(e, b);
    e->cs = cshold;
}

static inline void swapi(int32_t *a, int32_t *b) { int32_t t = *a; *a = *b; *b = t; }

// similar to the overblock function--can do up to a 32x32 sprite
void en_drawblock(ZcSprite *e, const ZcBmp *b, int mask)
{
    int32_t thold = e->tile;
    int32_t t1 = e->tile;
    int32_t t2 = e->tile + 20;
    int32_t t3 = e->tile + 1;
    int32_t t4 = e->tile + 21;
    switch (mask) {
    case 1:
        en_draw(e, b);
        break;
    case 3:
        if (e->flip & 2)
            swapi(&t1, &t2);
        e->tile = t1;
        en_draw(e, b);
        e->tile = t2;
        e->yofs += FX(16);
        en_draw(e, b);
        e->yofs -= FX(16);
        break;
    case 5:
        t2 = e->tile + 1;
        if (e->flip & 1)
            swapi(&t1, &t2);
        e->tile = t1;
        en_draw(e, b);
        e->tile = t2;
        e->xofs += FX(16);
        en_draw(e, b);
        e->xofs -= FX(16);
        break;
    case 15:
        if (e->flip & 1) {
            swapi(&t1, &t3);
            swapi(&t2, &t4);
        }
        if (e->flip & 2) {
            swapi(&t1, &t2);
            swapi(&t3, &t4);
        }
        e->tile = t1;
        en_draw(e, b);
        e->tile = t2;
        e->yofs += FX(16);
        en_draw(e, b);
        e->yofs -= FX(16);
        e->tile = t3;
        e->xofs += FX(16);
        en_draw(e, b);
        e->tile = t4;
        e->yofs += FX(16);
        en_draw(e, b);
        e->xofs -= FX(16);
        e->yofs -= FX(16);
        break;
    }
    e->tile = thold;
}

void en_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent)
{
    if (en_dont_draw(e))
        return;

    int cshold = e->cs;
    if (e->dying)
        return;
    if (((tmpscr->flags3 & fINVISROOM) && !(current_item(itype_amulet))) || (G.darkroom))
        return;
    else
        spr_drawshadow(e, b, translucent);
    e->cs = cshold;
}

/* create_sub_bitmap(dest, mx, my, mw, mh): its own clip, the whole of it
 * (cut at the parent's right and bottom edges) */
void en_masked_draw(ZcSprite *e, const ZcBmp *b, int mx, int my, int mw, int mh)
{
    ZcBmp sub = *b;
    sub.p = b->p + my * b->stride + mx;
    if (mx + mw > b->stride)
        mw = b->stride - mx;
    if (my + mh > b->cy1)
        mh = b->cy1 - my;
    sub.cx0 = sub.cy0 = 0;
    sub.cx1 = mw;
    sub.cy1 = mh;

    e->xofs -= FX(mx);
    e->yofs -= FX(my);
    en_draw(e, &sub);
    e->xofs += FX(mx);
    e->yofs += FX(my);
}

// override hit detection to check for invicibility, stunned, etc
bool en_hit(ZcSprite *e, ZcSprite *s)
{
    return (e->dying || e->hclk > 0) ? false : spr_hit(e, s);
}

bool en_hit_rect(ZcSprite *e, int tx, int ty, int txsz, int tysz)
{
    return (e->dying || e->hclk > 0) ? false : spr_hit_rect(e, tx, ty, txsz, tysz);
}

bool en_hit_wpn(ZcSprite *e, ZcSprite *w)
{
    return (e->dying || e->hclk > 0) ? false : spr_hit(e, w);
}

//                         --==**==--

//   Movement routines that can be used by derived classes as needed

//                         --==**==--

void en_fix_coords(ZcSprite *e)
{
    int xi = fx_toi(e->x);
    e->x = FX((xi & 0xF0) + ((xi & 8) ? 16 : 0));
    int yi = fx_toi(e->y);
    e->y = FX((yi & 0xF0) + ((yi & 8) ? 16 : 0));
}

// returns true if next step is ok, false if there is something there
bool en_canmove7(ZcSprite *e, int ndir, zfix s, int special, int dx1, int dy1, int dx2, int dy2)
{
    /* the C++'s fix sums, each made an int (rounding) as m_walkflag and
     * COMBOTYPE take them */
    int X  = fx_toi(e->x);
    int Xl = fx_toi(e->x + FX(dx1) - s);
    int Xr = fx_toi(e->x + FX(dx2) + s);
    int Yu = fx_toi(e->y + FX(dy1) - s);
    int Yd = fx_toi(e->y + FX(dy2) + s);
    int Y8 = fx_toi(e->y + FX(8));
    bool fl = special == spw_floater;
    bool ok;
    switch (ndir) {
    case 8:
    case UP:
        ok = !m_walkflag(X, Yu, (special == spw_clipbottomright) ? spw_none : special)
             && !(fl && (COMBOTYPE(X, Yu) == cNOFLYZONE));
        break;
    case 12:
    case DOWN:
        ok = !m_walkflag(X, Yd, special) && !(fl && (COMBOTYPE(X, Yd) == cNOFLYZONE));
        break;
    case 14:
    case LEFT:
        ok = !m_walkflag(Xl, Y8, (special == spw_clipbottomright
                                  || special == spw_clipright) ? spw_none : special)
             && !(fl && (COMBOTYPE(Xl, Y8) == cNOFLYZONE));
        break;
    case 10:
    case RIGHT:
        ok = !m_walkflag(Xr, Y8, special) && !(fl && (COMBOTYPE(Xr, Y8) == cNOFLYZONE));
        break;
    case 9:
    case R_UP:
        ok = !m_walkflag(X, Yu, special)
             && !m_walkflag(Xr, Y8, special)
             && !(fl && (COMBOTYPE(X, Yu) == cNOFLYZONE))
             && !(fl && (COMBOTYPE(Xr, Y8) == cNOFLYZONE));
        break;
    case 11:
    case R_DOWN:
        ok = !m_walkflag(X, Yd, special)
             && !m_walkflag(Xr, Y8, special)
             && !(fl && (COMBOTYPE(X, Yd) == cNOFLYZONE))
             && !(fl && (COMBOTYPE(Xr, Y8) == cNOFLYZONE));
        break;
    case 13:
    case L_DOWN:
        ok = !m_walkflag(X, Yd, special)
             && !m_walkflag(Xl, Y8, special)
             && !(fl && (COMBOTYPE(X, Yd) == cNOFLYZONE))
             && !(fl && (COMBOTYPE(Xl, Y8) == cNOFLYZONE));
        break;
    case 15:
    case L_UP:
        ok = !m_walkflag(X, Yu, special)
             && !m_walkflag(Xl, Y8, special)
             && !(fl && (COMBOTYPE(X, Yu) == cNOFLYZONE))
             && !(fl && (COMBOTYPE(Xl, Y8) == cNOFLYZONE));
        break;
    default:
        ok = true;              /* (and db = 99) */
    }
    return ok;
}

bool en_canmove3(ZcSprite *e, int ndir, zfix s, int special)
{
    return ev_canmove7(e, ndir, s, special, 0, -8, 15, 15);
}

bool en_canmove2(ZcSprite *e, int ndir, int special)
{
    return ev_canmove7(e, ndir, FX(1), special, 0, -8, 15, 15);
}

bool en_canmove1(ZcSprite *e, int ndir)
{
    return ev_canmove7(e, ndir, FX(1), spw_none, 0, -8, 15, 15);
}

// 8-directional
void en_newdir_8_6(ZcSprite *e, int rate, int special, int dx1, int dy1, int dx2, int dy2)
{
    int ndir = 0;
    // can move straight, check if it wants to turn
    if (ev_canmove7(e, e->dir, e->step, special, dx1, dy1, dx2, dy2)) {
        int r = zc_rand();
        if (rate > 0 && !(r % rate)) {
            ndir = ((e->dir + ((r & 64) ? -1 : 1)) & 7) + 8;
            if (ev_canmove7(e, ndir, e->step, special, dx1, dy1, dx2, dy2))
                e->dir = ndir;
            else {
                ndir = ((e->dir + ((r & 64) ? 1 : -1)) & 7) + 8;
                if (ev_canmove7(e, ndir, e->step, special, dx1, dy1, dx2, dy2))
                    e->dir = ndir;
            }
            if (e->dir == ndir) {
                e->x &= ~0xFFFF;
                e->y &= ~0xFFFF;
            }
        }
        return;
    }
    // can't move straight, must turn
    int i = 0;
    for (; i < 32; i++) {
        ndir = (zc_rand() & 7) + 8;
        if (ev_canmove7(e, ndir, e->step, special, dx1, dy1, dx2, dy2))
            break;
    }
    if (i == 32) {
        for (ndir = 8; ndir < 16; ndir++) {
            /* (ZC's: i, not ndir; 32 is no direction, so "ok") */
            if (ev_canmove7(e, i, e->step, special, dx1, dy1, dx2, dy2))
                goto ok;
        }
        ndir = -1;
    }

ok:
    e->dir = ndir;
    e->x &= ~0xFFFF;
    e->y &= ~0xFFFF;
}

void en_newdir_8(ZcSprite *e, int rate, int special)
{
    ev_newdir_8_6(e, rate, special, 0, -8, 15, 15);
}

/* slide() and fslide(): the same but for the walk flag */
static bool en_slide_sp(ZcSprite *e, int special)
{
    if (e->sclk == 0 || e->hp <= 0)
        return false;
    if ((e->sclk & 255) == 16 && !en_canmove3(e, e->sclk >> 8, FX(12), special)) {
        e->sclk = 0;
        return false;
    }
    --e->sclk;
    switch (e->sclk >> 8) {
    case UP:
        e->y -= FX(4);
        break;
    case DOWN:
        e->y += FX(4);
        break;
    case LEFT:
        e->x -= FX(4);
        break;
    case RIGHT:
        e->x += FX(4);
        break;
    }
    if (!en_canmove3(e, e->sclk >> 8, FX(0), special)) {
        switch (e->sclk >> 8) {
        case UP:
        case DOWN:
            if ((fx_toi(e->y) & 15) > 7)
                e->y = FX((fx_toi(e->y) & 0xF0) + 16);
            else
                e->y = FX(fx_toi(e->y) & 0xF0);
            break;
        case LEFT:
        case RIGHT:
            if ((fx_toi(e->x) & 15) > 7)
                e->x = FX((fx_toi(e->x) & 0xF0) + 16);
            else
                e->x = FX(fx_toi(e->x) & 0xF0);
            break;
        }
        e->sclk = 0;
        e->clk3 = 0;
    }
    if ((e->sclk & 255) == 0)
        e->sclk = 0;
    return true;
}

// makes the enemy slide backwards when hit
// sclk: first byte is clk, second byte is dir
bool en_slide(ZcSprite *e)
{
    return en_slide_sp(e, 0);
}

bool en_fslide(ZcSprite *e)
{
    return en_slide_sp(e, spw_floater);
}

// changes enemy's direction, checking restrictions
// rate:   0 = no random changes, 16 = always random change
// homing: 0 = none, 256 = always
// grumble 0 = none, 4 = strongest appetite
void en_newdir3(ZcSprite *e, int rate, int homing, int special)
{
    int ndir;
    if (e->grumble && (zc_rand() & 3) < e->grumble) {
        int w = list_idFirst(&G.Lwpns, wBait);
        if (w >= 0) {
            ZcSprite *bait = list_spr(&G.Lwpns, w);
            int bx = fx_toi(bait->x);
            int by = fx_toi(bait->y);
            if (abs(fx_toi(e->y) - by) > 14) {
                ndir = (FX(by) < e->y) ? UP : DOWN;
                if (en_canmove2(e, ndir, special)) {
                    e->dir = ndir;
                    return;
                }
            }
            ndir = (FX(bx) < e->x) ? LEFT : RIGHT;
            if (en_canmove2(e, ndir, special)) {
                e->dir = ndir;
                return;
            }
        }
    }
    if ((zc_rand() & 255) < homing) {
        ndir = en_lined_up(e, 8);
        if (ndir >= 0 && en_canmove2(e, ndir, special)) {
            e->dir = ndir;
            return;
        }
    }

    int i = 0;
    for (; i < 32; i++) {
        int r = zc_rand();
        if ((r & 15) < rate)
            ndir = (r >> 4) & 3;
        else
            ndir = e->dir;
        if (en_canmove2(e, ndir, special))
            break;
    }
    if (i == 32) {
        for (ndir = 0; ndir < 4; ndir++) {
            if (en_canmove2(e, ndir, special))
                goto ok;
        }
        ndir = -1;
    }

ok:
    e->dir = ndir;
}

void en_newdir0(ZcSprite *e)
{
    ev_newdir3(e, 4, 0, spw_none);
}

zfix en_distance_left(ZcSprite *e)
{
    int a = e->x >> 16;
    int b = e->y >> 16;

    switch (e->dir) {
    case UP:
        return FX(b & 0xF);
    case DOWN:
        return FX(16 - (b & 0xF));
    case LEFT:
        return FX(a & 0xF);
    case RIGHT:
        return FX(16 - (a & 0xF));
    }
    return FX(0);
}

/* int(d / step): a double over a fix is a fix (rounded), then an int (rounded) */
static inline int steps_in(double d, zfix step)
{
    return fx_toi(fx_d(d / fx_tod(step)));
}

// keeps walking around
void en_constant_walk3(ZcSprite *e, int rate, int homing, int special)
{
    if (en_slide(e))
        return;
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (e->clk3 <= 0) {
        en_fix_coords(e);
        ev_newdir3(e, rate, homing, special);
        e->clk3 = steps_in(16.0, e->step);
    } else if (e->scored) {
        e->dir ^= 1;
        e->clk3 = steps_in(16.0, e->step) - e->clk3;
    }
    --e->clk3;
    ev_move(e, e->step);
}

void en_constant_walk0(ZcSprite *e)
{
    ev_constant_walk3(e, 4, 0, spw_none);
}

int en_pos(ZcSprite *e, int x, int y)
{
    (void)e;
    return (y << 8) + x;
}

// for variable step rates
void en_variable_walk(ZcSprite *e, int rate, int homing, int special)
{
    if (en_slide(e))
        return;
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if ((fx_toi(e->x) & 15) == 0 && (fx_toi(e->y) & 15) == 0
            && e->clk3 != en_pos(e, fx_toi(e->x), fx_toi(e->y))) {
        en_fix_coords(e);
        ev_newdir3(e, rate, homing, special);
        e->clk3 = en_pos(e, fx_toi(e->x), fx_toi(e->y));
    }
    ev_move(e, e->step);
}

// pauses for a while after it makes a complete move (to a new square)
void en_halting_walk(ZcSprite *e, int rate, int homing, int special, int hrate, int haltcnt)
{
    if (e->sclk && e->clk2)
        e->clk3 = 0;
    if (en_slide(e) || e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (e->clk2 > 0) {
        --e->clk2;
        return;
    }
    if (e->clk3 <= 0) {
        en_fix_coords(e);
        ev_newdir3(e, rate, homing, special);
        e->clk3 = steps_in(16.0, e->step);
        if (e->clk2 < 0)
            e->clk2 = 0;
        else if ((zc_rand() & 15) < hrate) {
            e->clk2 = haltcnt;
            return;
        }
    } else if (e->scored) {
        e->dir ^= 1;
        e->clk3 = steps_in(16.0, e->step) - e->clk3;
    }
    --e->clk3;
    ev_move(e, e->step);
}

// 8-directional movement, aligns to 8 pixels
void en_constant_walk_8(ZcSprite *e, int rate, int special)
{
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (e->clk3 <= 0) {
        en_newdir_8(e, rate, special);
        e->clk3 = steps_in(8.0, e->step);
    }
    --e->clk3;
    ev_move(e, e->step);
}

// 8-directional movement, no alignment
void en_variable_walk_8(ZcSprite *e, int rate, int newclk, int special)
{
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (!en_canmove3(e, e->dir, e->step, special))
        e->clk3 = 0;
    if (e->clk3 <= 0) {
        en_newdir_8(e, rate, special);
        e->clk3 = newclk;
    }
    --e->clk3;
    ev_move(e, e->step);
}

// same as above but with variable enemy size
void en_variable_walk_8_7(ZcSprite *e, int rate, int newclk, int special,
                          int dx1, int dy1, int dx2, int dy2)
{
    if (e->clk < 0 || e->dying || e->stunclk || G.watch)
        return;
    if (!ev_canmove7(e, e->dir, e->step, special, dx1, dy1, dx2, dy2))
        e->clk3 = 0;
    if (e->clk3 <= 0) {
        ev_newdir_8_6(e, rate, special, dx1, dy1, dx2, dy2);
        e->clk3 = newclk;
    }
    --e->clk3;
    ev_move(e, e->step);
}

// the variable speed floater movement
// ms is max speed
// ss is step speed
// s is step count
// p is pause count
// g is graduality :)
void en_floater_walk7(ZcSprite *e, int rate, int newclk, zfix ms, zfix ss, int s, int p, int g)
{
    ++e->clk2;
    switch (e->movestatus) {
    case 0:                                                 // paused
        if (e->clk2 >= p) {
            e->movestatus = 1;
            e->clk2 = 0;
        }
        break;

    case 1:                                                 // speeding up
        if (e->clk2 < g * s) {
            if (!((e->clk2 - 1) % g))
                e->step += ss;
        } else {
            e->movestatus = 2;
            e->clk2 = 0;
        }
        break;

    case 2:                                                 // normal
        e->step = ms;
        if (e->clk2 > 48 && !(zc_rand() % 768)) {
            e->step = ss * s;                               /* fix * int: the raw value */
            e->movestatus = 3;
            e->clk2 = 0;
        }
        break;

    case 3:                                                 // slowing down
        if (e->clk2 <= g * s) {
            if (!(e->clk2 % g))
                e->step -= ss;
        } else {
            e->movestatus = 0;
            e->clk2 = 0;
        }
        break;
    }
    en_variable_walk_8(e, e->movestatus == 2 ? rate : 0, newclk, spw_floater);
}

void en_floater_walk3(ZcSprite *e, int rate, int newclk, zfix s)
{
    ev_floater_walk7(e, rate, newclk, s, fx_d(0.125), 3, 80, 32);
}

// Checks if enemy is lined up with Link. If so, returns direction Link is
// at as compared to enemy. Returns -1 if not lined up. Range is inclusive.
int en_lined_up(ZcSprite *e, int range)
{
    int lx = fx_toi(LinkX());
    int ly = fx_toi(LinkY());
    if (abs(lx - fx_toi(e->x)) <= range) {
        if (FX(ly) < e->y)
            return UP;
        return DOWN;
    }
    if (abs(ly - fx_toi(e->y)) <= range) {
        if (FX(lx) < e->x)
            return LEFT;
        return RIGHT;
    }
    return -1;
}

// returns true if Link is within 'range' pixels of the enemy
bool en_LinkInRange(ZcSprite *e, int range)
{
    int lx = fx_toi(LinkX());
    int ly = fx_toi(LinkY());
    return abs(lx - fx_toi(e->x)) <= range && abs(ly - fx_toi(e->y)) <= range;
}

// place the enemy in line with Link (red wizzrobes)
void en_place_on_axis(ZcSprite *e, bool floater)
{
    int lx = imin(imax(fx_toi(LinkX()) & 0xF0, 32), 208);
    int ly = imin(imax(fx_toi(LinkY()) & 0xF0, 32), 128);
    int pos = zc_rand() % 23;
    int tried = 0;
    bool last_resort, placed = false;

    do {
        if (pos < 14) {
            e->x = FX((pos << 4) + 16);
            e->y = FX(ly);
        } else {
            e->x = FX(lx);
            e->y = FX(((pos - 14) << 4) + 16);
        }

        if (e->x < FX(32) || e->y < FX(32) || e->x >= FX(224) || e->y >= FX(144))
            last_resort = false;
        else
            last_resort = true;

        if (abs(lx - fx_toi(e->x)) > 16 || abs(ly - fx_toi(e->y)) > 16) {
            if (!m_walkflag(fx_toi(e->x), fx_toi(e->y), 1))
                placed = true;
            else if (floater && last_resort && !iswater(MAPDATA(fx_toi(e->x), fx_toi(e->y))))
                placed = true;
        }

        if (!placed && tried >= 22 && last_resort)
            placed = true;
        ++tried;
        pos = (pos + 3) % 23;
    } while (!placed);

    if (e->y == FX(ly))
        e->dir = (e->x < FX(lx)) ? RIGHT : LEFT;
    else
        e->dir = (e->y < FX(ly)) ? DOWN : UP;
    e->clk2 = tried;
}

void en_update_enemy_frame(ZcSprite *e)
{
    const guydata *d = en_d(e);
    bool f2 = (e->clk >= (e->frate >> 1));                  // second frame of 2 frame animations

    e->tile = d->tile;

    switch (d->anim) {
    case aFLIP:
        e->flip = f2 ? 1 : 0;
        break;
    case a2FRM:
        e->tile += f2 ? 0 : 1;
        break;

    case aOCTO:
        switch (e->dir) {
        case UP:
            e->flip = 2;
            e->tile += f2 ? 1 : 0;
            break;
        case DOWN:
            e->flip = 0;
            e->tile += f2 ? 1 : 0;
            break;
        case LEFT:
            e->flip = 0;
            e->tile += f2 ? 3 : 2;
            break;
        case RIGHT:
            e->flip = 1;
            e->tile += f2 ? 3 : 2;
            break;
        }
        break;

    case aWALK:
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
        break;

    case aTEK:
        if (e->misc == 0)
            e->tile += f2 ? 1 : 0;
        else if (e->misc != 1)
            ++e->tile;
        break;

    case aARMOS:
        if (e->misc) {
            e->tile += f2 ? 1 : 0;
            if (e->dir == UP)
                e->tile += 2;
        }
        break;

    case aGHINI:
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
        break;
    }                                                       // switch(d->anim)

    // flashing
    if (d->cset > 14)
        e->cs = (G.frame & 3) + 6;
}

/********************************/
/*********  Guy Class  **********/
/********************************/

// good guys, fires, fairy, and other non-enemies
// based on enemy class b/c guys in dungeons act sort of like enemies
// also easier to manage all the guys this way
void guy_init(ZcSprite *e, zfix X, zfix Y, int Id, int Clk, bool mg)
{
    en_init(e, X, Y, Id, Clk);
    e->cls = EC_GUY;
    e->mainguy = mg;
    e->canfreeze = false;
    e->dir = DOWN;
    e->yofs = FX(56);
    e->hxofs = 2;
    e->hxsz = 12;
    e->hysz = 17;
    if (!e->superman && !isdungeon())
        e->superman = 1;
}

static bool guy_animate(ZcSprite *e, int index)
{
    if (e->mainguy && e->clk == 0 && e->misc == 0) {
        setupscreen();
        e->misc = 1;
    }
    if (e->mainguy && G.fadeclk == 0)
        return true;
    e->hp = 256;                                            // good guys never die...
    if (e->hclk && !e->clk2) {
        // but if they get hit...
        ++e->clk2;                                          // only do this once
        if (!zc_rule(Q, qr_NOGUYFIRES)) {
            addenemy(G.BSZ ? 64 : 72, 68, eFBALL, 0);
            addenemy(G.BSZ ? 176 : 168, 68, eFBALL, 0);
        }
    }
    return en_animate(e, index);
}

static void guy_draw(ZcSprite *e, const ZcBmp *b)
{
    en_update_enemy_frame(e);
    if (!e->mainguy || G.fadeclk < 0 || (G.fadeclk & 1))
        en_draw(e, b);
}

const EnClass ec_guy = {
    .animate = guy_animate,
    .draw = guy_draw,
};

/**********************************/
/**********  Misc Code  ***********/
/**********************************/

void addEwpn(int x, int y, int id, int type, int power, int dir)
{
    ZcSprite *w = spr_new();
    wpn_init(w, FX(x), FX(y), id, type, power, dir);
    add_to(&G.Ewpns, w);
}

int enemy_dp(int index)
{
    return en_d(list_spr(&G.guys, index))->dp << 2;
}

int ewpn_dp(int index)
{
    return list_spr(&G.Ewpns, index)->power << 2;
}

int lwpn_dp(int index)
{
    return list_spr(&G.Lwpns, index)->power << 2;
}

int hit_enemy(int index, int wpnId, int power, int wpnx, int wpny, int dir)
{
    return ev_takehit(list_spr(&G.guys, index), wpnId, power, wpnx, wpny, dir);
}

void enemy_scored(int index)
{
    list_spr(&G.guys, index)->scored = true;
}

void addguy(int x, int y, int id, int clk, bool mainguy)
{
    ZcSprite *e = spr_new();
    guy_init(e, FX(x), FX(y + (isdungeon() ? 1 : 0)), id, clk, mainguy);
    add_to(&G.guys, e);
}

void additem(int x, int y, int id, int pickup)
{
    ZcSprite *s = spr_new();
    item_init(s, FX(x), FX(y), id, pickup, 0);
    add_to(&G.items_list, s);
}

void additem_clk(int x, int y, int id, int pickup, int clk)
{
    ZcSprite *s = spr_new();
    item_init(s, FX(x), FX(y), id, pickup, clk);
    add_to(&G.items_list, s);
}

void kill_em_all(void)
{
    for (int i = 0; i < list_count(&G.guys); i++)
        ev_kickbucket(list_spr(&G.guys, i));
}

// For Link's hit detection. Don't count them if they are stunned or are guys.
int GuyHit(int tx, int ty, int txsz, int tysz)
{
    for (int i = 0; i < list_count(&G.guys); i++) {
        ZcSprite *e = list_spr(&G.guys, i);
        if (ev_hit_rect(e, tx, ty, txsz, tysz))
            if (e->stunclk == 0 && (en_d(e)->family != eeGUY || en_d(e)->misc1))
                return i;
    }
    return -1;
}

// For Link's hit detection. Count them if they are dying.
int GuyHit_i(int index, int tx, int ty, int txsz, int tysz)
{
    ZcSprite *e = list_spr(&G.guys, index);
    if (e->hp > 0)
        return -1;

    bool d = e->dying;
    int hc = e->hclk;
    e->dying = false;
    e->hclk = 0;
    bool hit = ev_hit_rect(e, tx, ty, txsz, tysz);
    e->dying = d;
    e->hclk = hc;

    return hit ? index : -1;
}

bool hasMainGuy(void)
{
    for (int i = 0; i < list_count(&G.guys); i++)
        if (list_spr(&G.guys, i)->mainguy)
            return true;
    return false;
}

void EatLink(int index)
{
    eLikeLike_eatlink(list_spr(&G.guys, index));
}

void GrabLink(int index)
{
    eWallM_grablink(list_spr(&G.guys, index));
}

bool CarryLink(void)
{
    for (int i = 0; i < list_count(&G.guys); i++) {
        ZcSprite *e = list_spr(&G.guys, i);
        if (e->id == eWALLM)
            if (e->haslink) {
                G.link.x = e->x;
                G.link.y = e->y;
                return e->misc > 0;
            }
    }
    return false;
}

void movefairy(zfix *x, zfix *y, int misc)
{
    int i = list_idFirst(&G.guys, eITEMFAIRY + 0x1000 + misc);
    ZcSprite *f = list_spr(&G.guys, i);
    if (!f)                     /* (ZC: a null pointer) */
        return;
    *x = f->x;
    *y = f->y;
}

void killfairy(int misc)
{
    int i = list_idFirst(&G.guys, eITEMFAIRY + 0x1000 + misc);
    list_del(&G.guys, i);
}

void addenemy(int x, int y, int id, int clk)
{
    ZcSprite *e = spr_new();
    zfix fx = FX(x), fy = FX(y);
    switch (id) {
    case eROCTO1:
    case eROCTO2:
    case eBOCTO1:
    case eBOCTO2:
    case eCOCTO:
        eOctorok_init(e, fx, fy, id, clk);
        break;
    case eRMOBLIN:
    case eBMOBLIN:
        eMoblin_init(e, fx, fy, id, clk);
        break;
    case eRLYNEL:
    case eBLYNEL:
        eLynel_init(e, fx, fy, id, clk);
        break;
    case eRLEV:
    case eBLEV:
        eLeever_init(e, fx, fy, id, clk);
        break;
    case eRTEK:
    case eBTEK:
        eTektite_init(e, fx, fy, id, clk);
        break;
    case ePEAHAT:
        ePeahat_init(e, fx, fy, id, clk);
        break;
    case eZORA:
        eZora_init(e, fx, fy, id, clk);
        break;
    case eROCK:
        eRock_init(e, fx, fy, id, clk);
        break;
    case eARMOS:
        eArmos_init(e, fx, fy, id, clk);
        break;
    case eGHINI1:
    case eGHINI2:
        eGhini_init(e, fx, fy, id, clk);
        break;
    case eBAT:
    case eKEESE1:
    case eKEESE2:
    case eKEESE3:
        eKeese_init(e, fx, fy, id, clk);
        break;
    case eTRAP:
    case eTRAP_H:
    case eTRAP_V:
        eTrap_init(e, fx, fy, id, clk);
        break;
    case eSTALFOS:
    case eSTALFOS2:
    case eSTALFOS3:
        eStalfos_init(e, fx, fy, id, clk);
        break;
    case eGEL:
        eGel_init(e, fx, fy, id, clk);
        break;
    case eZOL:
        eZol_init(e, fx, fy, id, clk);
        break;
    case eROPE:
    case eROPE2:
        eRope_init(e, fx, fy, id, clk);
        break;
    case eVIRE:
        eVire_init(e, fx, fy, id, clk);
        break;
    case eIBUBBLE:
    case eBIBUBBLE:
    case eRIBUBBLE:
    case eBBUBBLE:
    case eRBUBBLE:
    case eBUBBLE:
        eBubble_init(e, fx, fy, id, clk);
        break;
    case eLIKE:
        eLikeLike_init(e, fx, fy, id, clk);
        break;
    case eGIBDO:
        eGibdo_init(e, fx, fy, id, clk);
        break;
    case ePOLSV:
        ePolsVoice_init(e, fx, fy, id, clk);
        break;
    case eRGORIYA:
    case eBGORIYA:
        eGoriya_init(e, fx, fy, id, clk);
        break;
    case eSDKNUT:
    case eDKNIGHT:
    case eRDKNUT:
    case eBDKNUT:
        eDarknut_init(e, fx, fy, id, clk);
        break;
    case eMWIZ:
    case eBATROBE:
    case eFWIZ:
    case eWWIZ:
    case eRWIZ:
    case eBWIZ:
        eWizzrobe_init(e, fx, fy, id, clk);
        break;
    case eFBALL:
        eFBall_init(e, fx, fy, id, clk);
        break;
    case eWALLM:
        eWallM_init(e, fx, fy, id, clk);
        break;
    case eDODONGO:
        eDodongo_init(e, fx, fy, id, clk);
        break;
    case eDODONGOBS:
    case eDODONGOF:
        eDodongo2_init(e, fx, fy, id, clk);
        break;
    case eLAQUAM:
    case eRAQUAM:
        eAquamentus_init(e, fx, fy, id, clk);
        break;
    case eMOLDORM:
        eMoldorm_init(e, fx, fy, id, 5);
        break;
    case eMANHAN:
    case eMANHAN2:
        eManhandla_init(e, fx, fy, id, clk);
        break;
    case eGLEEOK1F:
    case eGLEEOK1:
        eGleeok_init(e, fx, fy, id, 1);
        break;
    case eGLEEOK2F:
    case eGLEEOK2:
        eGleeok_init(e, fx, fy, id, 2);
        break;
    case eGLEEOK3F:
    case eGLEEOK3:
        eGleeok_init(e, fx, fy, id, 3);
        break;
    case eGLEEOK4F:
    case eGLEEOK4:
        eGleeok_init(e, fx, fy, id, 4);
        break;
    case eDIGPUP1:
    case eDIGPUP2:
    case eDIGPUP3:
    case eDIGPUP4:
        eLilDig_init(e, fx, fy, id, clk);
        break;
    case eDIG1:
    case eDIG3:
        eBigDig_init(e, fx, fy, id, clk);
        break;
    case eRGOHMA:
    case eBGOHMA:
    case eGOHMA3:
    case eGOHMA4:
        eGohma_init(e, fx, fy, id, clk);
        break;
    case eRCENT:
    case eBCENT:
        eLanmola_init(e, fx, fy, id, 5);
        break;
    case ePATRABS:
        ePatraBS_init(e, fx, fy, id, clk);
        break;
    case ePATRAL2:
    case ePATRAL3:
    case ePATRA1:
    case ePATRA2:
        ePatra_init(e, fx, fy, id, clk);
        break;
    case eGANON:
        eGanon_init(e, fx, fy, id, clk);
        break;
    case eITEMFAIRY:
        eItemFairy_init(e, fx, fy, id + clk, 0);
        break;
    case eFIRE:
        eFire_init(e, fx, fy, id, clk);
        break;
    case eKEESETRIB:
        eKeeseTrib_init(e, fx, fy, id, clk);
        break;
    case eVIRETRIB:
        eVireTrib_init(e, fx, fy, id, clk);
        break;
    case eGELTRIB:
        eGelTrib_init(e, fx, fy, id, clk);
        break;
    case eZOLTRIB:
        eZolTrib_init(e, fx, fy, id, clk);
        break;
    case eTRAP_LR:
    case eTRAP_UD:
        eTrap2_init(e, fx, fy, id, clk);
        break;
    case eTRIGGER:
        eTrigger_init(e, fx, fy, id, clk);
        break;
    case eNPCSTAND1:
    case eNPCSTAND2:
    case eNPCSTAND3:
    case eNPCSTAND4:
    case eNPCSTAND5:
    case eNPCWALK1:
    case eNPCWALK2:
    case eNPCWALK3:
    case eNPCWALK4:
    case eNPCWALK5:
        eNPC_init(e, fx, fy, id, clk);
        break;
    default:
        en_init(e, fx, fy, -1, clk);
        break;
    }
    add_to(&G.guys, e);

    // add segments of segmented enemies
    int c = 0;
    ZcSprite *s;
    switch (id) {
    case eMOLDORM:
        for (int i = 0; i < 5; i++) {
            s = spr_new();
            esMoldorm_init(s, fx, fy, id + 0x1000, -(i << 4));
            add_to(&G.guys, s);
        }
        break;

    case eRCENT:
    case eBCENT: {
        int shft = (id == eRCENT) ? 3 : 2;
        s = spr_new();
        esLanmola_init(s, fx, fy, id + 0x1000, 0);
        add_to(&G.guys, s);
        for (int i = 1; i < 5; i++) {
            s = spr_new();
            esLanmola_init(s, fx, fy, id + 0x2000, -(i << shft));
            add_to(&G.guys, s);
        }
    }
    break;

    case eMANHAN:
    case eMANHAN2:
        for (int i = 0; i < ((id == eMANHAN) ? 4 : 8); i++) {
            s = spr_new();
            esManhandla_init(s, fx, fy, id + 0x1000, i);
            add_to(&G.guys, s);
        }
        break;

    case eGLEEOK4F:
    case eGLEEOK4:
        s = spr_new();
        esGleeok_init(s, fx, fy, id + 0x1000, c);
        add_to(&G.guys, s);
        c -= 48;
        /* fall through */
    case eGLEEOK3F:
    case eGLEEOK3:
        s = spr_new();
        esGleeok_init(s, fx, fy, id + 0x1000, c);
        add_to(&G.guys, s);
        c -= 48;
        /* fall through */
    case eGLEEOK2F:
    case eGLEEOK2:
        s = spr_new();
        esGleeok_init(s, fx, fy, id + 0x1000, c);
        add_to(&G.guys, s);
        c -= 48;
        /* fall through */
    case eGLEEOK1F:
    case eGLEEOK1:
        s = spr_new();
        esGleeok_init(s, fx, fy, id + 0x1000, c);
        add_to(&G.guys, s);
        c -= 48;
        break;

    case ePATRAL2:
    case ePATRAL3:
        for (int i = 0; i < 8; i++) {
            s = spr_new();
            esPatra_init(s, fx, fy, id + 0x1000, i);
            add_to(&G.guys, s);
        }
        /* fall through */
    case ePATRA1:
    case ePATRA2:
        for (int i = 0; i < 8; i++) {
            s = spr_new();
            esPatra_init(s, fx, fy, id + 0x1000, i);
            add_to(&G.guys, s);
        }
        break;
    case ePATRABS:
        for (int i = 0; i < 6; i++) {
            s = spr_new();
            esPatraBS_init(s, fx, fy, id + 0x1000, i);
            add_to(&G.guys, s);
        }
        break;
    }
}

bool checkpos(int id)
{
    switch (id) {
    case eRTEK:
    case eBTEK:
        return false;
    }
    return true;
}

bool isjumper(int id)
{
    switch (id) {
    case eRTEK:
    case eBTEK:
        return true;
    }
    return false;
}

void addfires(void)
{
    if (!zc_rule(Q, qr_NOGUYFIRES)) {
        int bs = zc_rule(Q, qr_BSZELDA);
        addguy(bs ? 64 : 72, 64, gFIRE, -17, false);
        addguy(bs ? 176 : 168, 64, gFIRE, -18, false);
    }
}

void loadguys(void)
{
    if (G.loaded_guys)
        return;

    G.loaded_guys = true;

    uint8_t Guy = 0, Item = 0;
    G.repaircharge = false;
    G.adjustmagic = false;
    G.learnslash = false;
    G.itemindex = -1;
    G.hasitem = 0;

    if (G.scr >= 128) {
        if (!isdungeon())
            Guy = G.tmpscr1.guy;
    } else {
        Guy = tmpscr->guy;
        if (Guy == gFAIRY) {
            sfx1(SFX_SCALE);
            addguy(120, 62, gFAIRY, -14, false);
            G.maps[(G.map << 7) + G.scr] |= mVISITED;           // mark as visited
            return;
        }
        if (G.level == 0) {
            G.maps[(G.map << 7) + G.scr] |= mVISITED;           // mark as visited
            Guy = 0;
        }
    }

    if (tmpscr->room == rZELDA) {
        addguy(120, 72, Guy, -15, true);
        ZcSprite *z = list_spr(&G.guys, 0);
        if (z)
            z->hxofs = 1000;
        addenemy(128, 96, eFIRE, -15);
        addenemy(112, 96, eFIRE, -15);
        addenemy(96, 120, eFIRE, -15);
        addenemy(144, 120, eFIRE, -15);
        return;
    }

    if (Guy) {
        addfires();
        if (G.scr >= 128)
            if (getmapflag0())
                Guy = 0;
        switch (tmpscr->room) {
        case rSP_ITEM:
        case rGRUMBLE:
        case rBOMBS:
        case rSWINDLE:
        case rMUPGRADE:
        case rLEARNSLASH:
            if (getmapflag0())
                Guy = 0;
            break;
        case rTRIFORCE: {
            int tc = TriforceCount();
            if (zc_rule(Q, qr_4TRI)) {
                if ((zc_rule(Q, qr_3TRI) && tc >= 3) || tc >= 4)
                    Guy = 0;
            } else {
                if ((zc_rule(Q, qr_3TRI) && tc >= 6) || tc >= 8)
                    Guy = 0;
            }
        }
        break;
        }
        if (Guy) {
            G.blockpath = true;

            if (G.scr < 128)
                sfx1(SFX_SCALE);
            addguy(120, 64, Guy, (G.level || G.BSZ) ? -15 : startguy[zc_rand() & 7], true);
            LinkFreeze();
        }
    }

    if (G.scr < 128) {
        Item = tmpscr->item;
        if (getmapflag0())
            Item = 0;
        if (Item) {
            if (tmpscr->flags & fITEM)
                G.hasitem = 1;
            else if (tmpscr->enemyflags & efCARRYITEM)
                G.hasitem = 2;
            else
                additem(tmpscr->itemx, tmpscr->itemy + 1, Item, ipONETIME | ipBIGRANGE
                        | ((Item == iTriforce) ? ipHOLDUP : 0)
                        | ((tmpscr->flags3 & fHOLDITEM) ? ipHOLDUP : 0));
        }
    } else if (G.level) {
        Item = (uint8_t)G.tmpscr1.catchall;
        if (getmapflag0())
            Item = 0;
        if (Item)
            additem(tmpscr->itemx, tmpscr->itemy + 1, Item, ipBIGRANGE | ipONETIME | ipHOLDUP);
    }

    if (tmpscr->room == r10RUPIES && !getmapflag0()) {
        setmapflag0();
        for (int i = 0; i < 10; i++)
            additem_clk(ten_rupies_x[i], ten_rupies_y[i], 0, ipBIGRANGE, -14);
    }
}

void never_return(int index)
{
    if (!zc_rule(Q, qr_KILLALL))
        goto doit;

    for (int i = 0; i < list_count(&G.guys); i++)
        if ((en_d(list_spr(&G.guys, i))->flags & guy_neverret) && i != index)
            goto dontdoit;

doit:
    setmapflag(mNEVERRET);

dontdoit:
    return;
}

bool hasBoss(void)
{
    for (int i = 0; i < list_count(&G.guys); i++) {
        switch (list_spr(&G.guys, i)->id) {
        case eLAQUAM:
        case eRAQUAM:
        case eGLEEOK1:
        case eGLEEOK2:
        case eGLEEOK3:
        case eGLEEOK4:
        case eGLEEOK1F:
        case eGLEEOK2F:
        case eGLEEOK3F:
        case eGLEEOK4F:
        case eRGOHMA:
        case eBGOHMA:
        case eGOHMA3:
        case eGOHMA4:
        case eMOLDORM:
        case eMANHAN:
        case eMANHAN2:
        case eRCENT:
        case eBCENT:
        case ePATRA1:
        case ePATRA2:
        case ePATRAL2:
        case ePATRAL3:
        case ePATRABS:
        case eDIG1:
        case eDIG3:
            return true;
        }
    }
    return false;
}

bool slowguy(int id)
{
    switch (id) {
    case eROCTO1:
    case eBOCTO1:
    case eROCTO2:
    case eBOCTO2:
    case eRLEV:
    case eBLEV:
    case eROCK:
        return true;
    }
    return false;
}

bool countguy(int id)
{
    switch (id) {
    case eFBALL:
    case eROCK:
    case eZORA:
    case eTRAP:
        return false;
    case eBUBBLE:
    case eRBUBBLE:
    case eBBUBBLE:
        return G.level != 0;
    }
    return true;
}

bool ok2add(int id)
{
    switch (id) {
    case eGANON:
    case eTRAP:
        return false;
    case eLAQUAM:
    case eRAQUAM:
    case eGLEEOK1:
    case eGLEEOK2:
    case eGLEEOK3:
    case eGLEEOK4:
    case eGLEEOK1F:
    case eGLEEOK2F:
    case eGLEEOK3F:
    case eGLEEOK4F:
    case eRGOHMA:
    case eBGOHMA:
    case eMOLDORM:
    case eMANHAN:
    case eMANHAN2:
    case eRCENT:
    case eBCENT:
    case eDIG1:
    case eDIG3:
    case ePATRA1:
    case ePATRA2:
    case ePATRAL2:
    case ePATRAL3:
    case ePATRABS:
        return !getmapflag(mNEVERRET);
    }

    if (!zc_rule(Q, qr_NOTMPNORET))
        return !getmapflag(mTMPNORET);
    return true;
}

/* the last guy added (guys.spr(guys.Count() - 1)) */
static ZcSprite *last_guy(void)
{
    return list_spr(&G.guys, list_count(&G.guys) - 1);
}

void load_default_enemies(void)
{
    G.wallm_load_clk = G.frame - 80;

    if (tmpscr->enemyflags & efZORA)
        addenemy(-16, -16, eZORA, 0);

    if (tmpscr->enemyflags & efTRAP4) {
        addenemy(32, 32, eTRAP, -14);
        addenemy(208, 32, eTRAP, -14);
        addenemy(32, 128, eTRAP, -14);
        addenemy(208, 128, eTRAP, -14);
    }

    for (int y = 0; y < 176; y += 16) {
        for (int x = 0; x < 256; x += 16) {
            int ctype = Q->combos[MAPDATA(x, y)].type;
            int cflag = MAPFLAG(x, y);
            if ((ctype == cTRAP_H) || (cflag == mfTRAP_H))
                addenemy(x, y, eTRAP_H, -14);
            if ((ctype == cTRAP_V) || (cflag == mfTRAP_V))
                addenemy(x, y, eTRAP_V, -14);
            if ((ctype == cTRAP_4) || (cflag == mfTRAP_4)) {
                addenemy(x, y, eTRAP, -14);
                ZcSprite *t = last_guy();
                if (t)
                    t->dummy_int[1] = 2;
            }
            if ((ctype == cTRAP_LR) || (cflag == mfTRAP_LR))
                addenemy(x, y, eTRAP_LR, -14);
            if ((ctype == cTRAP_UD) || (cflag == mfTRAP_UD))
                addenemy(x, y, eTRAP_UD, -14);
        }
    }
    if (tmpscr->enemyflags & efTRAP2) {
        ZcSprite *t;
        addenemy(64, 80, eTRAP, -14);
        if ((t = last_guy()))
            t->dummy_int[1] = 1;
        addenemy(176, 80, eTRAP, -14);
        if ((t = last_guy()))
            t->dummy_int[1] = 1;
    }

    if (tmpscr->enemyflags & efROCKS) {
        addenemy(0, 0, eROCK, -14);
        addenemy(0, 0, eROCK, -14);
        addenemy(0, 0, eROCK, -14);
    }

    if (tmpscr->enemyflags & efFIREBALLS)
        for (int y = 0; y < 176; y += 16)
            for (int x = 0; x < 256; x += 16) {
                int ctype = Q->combos[MAPDATA(x, y)].type;
                if (ctype == cL_STATUE)
                    addenemy(x + 4, y + 7, eFBALL, 24);
                if (ctype == cR_STATUE)
                    addenemy(x - 8, y - 1, eFBALL, 24);
                if (ctype == cC_STATUE)
                    addenemy(x, y, eFBALL, 24);
            }
}

// moves sle_x and sle_y to the next position
void nsp(void)
{
    if (G.sle_x == 0) {
        if (G.sle_y < 160)
            G.sle_y += 16;
        else
            G.sle_x += 16;
    } else if (G.sle_y == 160) {
        if (G.sle_x < 240)
            G.sle_x += 16;
        else
            G.sle_y -= 16;
    } else if (G.sle_x == 240) {
        if (G.sle_y > 0)
            G.sle_y -= 16;
        else
            G.sle_x -= 16;
    } else if (G.sle_y == 0) {
        if (G.sle_x > 0)
            G.sle_x -= 16;
        else
            G.sle_y += 16;
    }
}

// moves sle_x and sle_y to the next available position
// returns the direction the enemy should face
int next_side_pos(void)
{
    bool blocked;
    int c = 0;
    do {
        nsp();
        blocked = _walkflag(G.sle_x, G.sle_y, 2) || _walkflag(G.sle_x, G.sle_y + 8, 2);
        if (++c > 50)
            return -1;
    } while (blocked);

    int dir = 0;
    if (G.sle_x == 0)
        dir = RIGHT;
    if (G.sle_y == 0)
        dir = DOWN;
    if (G.sle_x == 240)
        dir = LEFT;
    if (G.sle_y == 168)
        dir = UP;
    return dir;
}

bool can_side_load(int id)
{
    switch (id & 0x0FFF) {
    case eRTEK:
    case eBTEK:
    case eRLEV:
    case eBLEV:
    case eRAQUAM:
    case eDODONGO:
    case eMANHAN:
    case eGLEEOK1:
    case eGLEEOK2:
    case eGLEEOK3:
    case eGLEEOK4:
    case eDIG1:
    case eDIG3:
    case eRGOHMA:
    case eBGOHMA:
    case eRCENT:
    case eBCENT:
    case ePATRA1:
    case ePATRA2:
    case eGANON:
    case eLAQUAM:
    case eMANHAN2:
    case eCEILINGM:
    case eFLOORM:
    case ePATRABS:
    case ePATRAL2:
    case ePATRAL3:
    case eGLEEOK1F:
    case eGLEEOK2F:
    case eGLEEOK3F:
    case eGLEEOK4F:
    case eDODONGOBS:
    case eDODONGOF:
    case eGOHMA3:
    case eGOHMA4:
        return false;
    }
    return true;
}

void side_load_enemies(void)
{
    if (G.sle_clk == 0) {
        G.sle_cnt = 0;
        int guycnt = 0;
        int16_t s = (int16_t)((G.map << 7) + G.scr);
        bool beenhere = false;
        bool reload = true;

        load_default_enemies();

        for (int i = 0; i < 6; i++)
            if (G.visited[i] == s)
                beenhere = true;

        if (!beenhere) {
            G.visited[G.vhead] = s;
            G.vhead = (G.vhead + 1) % 6;
        } else if (G.game_guys[s] == 0) {
            G.sle_cnt = 0;
            reload = false;
        }

        if (reload) {
            G.sle_cnt = G.game_guys[s];
            if (G.sle_cnt == 0) {
                while (G.sle_cnt < 10 && tmpscr->enemy[G.sle_cnt] != 0)
                    ++G.sle_cnt;
            }
        }

        if ((zc_rule(Q, qr_ALWAYSRET)) || (tmpscr->flags3 & fENEMIESRETURN)) {
            G.sle_cnt = 0;
            while (G.sle_cnt < 10 && tmpscr->enemy[G.sle_cnt] != 0)
                ++G.sle_cnt;
        }

        for (int i = 0; !countguy(tmpscr->enemy[i]) && G.sle_cnt < 10; i++)
            ++G.sle_cnt;

        for (int i = 0; i < G.sle_cnt; i++)
            if (countguy(tmpscr->enemy[i]))
                ++guycnt;

        G.game_guys[s] = (uint8_t)guycnt;
    }

    if ((++G.sle_clk + 8) % 24 == 0) {
        int dir = next_side_pos();
        if (dir == -1 || tooclose(G.sle_x, G.sle_y, 32))
            return;
        int enemy_slot = list_count(&G.guys);
        addenemy(G.sle_x, G.sle_y, tmpscr->enemy[--G.sle_cnt], 0);
        ZcSprite *e = list_spr(&G.guys, enemy_slot);
        if (e)
            e->dir = dir;
    }

    if (G.sle_cnt <= 0)
        G.loaded_enemies = true;
}

/* tmpscr->enemy[i], and past the end of it what ZC's mapscr has there
 * (loadenemies can go that far when it skips some it can't add) */
static int scr_enemy(int i)
{
    const ZcScreen *s = tmpscr;
    switch (i) {
    case 10: return s->pattern | (s->sidewarptype << 8);
    case 11: return s->warparrivalx | (s->warparrivaly << 8);
    case 12: return s->path[0] | (s->path[1] << 8);
    case 13: return s->path[2] | (s->path[3] << 8);
    case 14: return s->sidewarpscr | (s->sidewarpdmap << 8);
    case 15: return s->undercombo;
    }
    return i < 10 ? s->enemy[i] : 0;
}

void loadenemies(void)
{
    if (G.loaded_enemies)
        return;

    if (tmpscr->pattern == pSIDES) {            // enemies enter from sides
        side_load_enemies();
        return;
    }

    G.loaded_enemies = true;

    // do enemies that are always loaded
    load_default_enemies();

    // dungeon basements

    static const uint8_t dngn_enemy_x[4] = {32, 96, 144, 208};

    if (G.scr >= 128) {
        if (G.level == 0)
            return;
        for (int i = 0; i < 4; i++)
            addenemy(dngn_enemy_x[i], 96,
                     tmpscr->enemy[i] ? tmpscr->enemy[i] : eKEESE1, -14 - i);
        return;
    }

    // check if it's been long enough to reload all enemies

    int loadcnt = 10;
    int16_t s = (int16_t)((G.map << 7) + G.scr);
    bool beenhere = false;
    bool reload = true;

    for (int i = 0; i < 6; i++)
        if (G.visited[i] == s)
            beenhere = true;

    if (!beenhere) {
        G.visited[G.vhead] = s;
        G.vhead = (G.vhead + 1) % 6;
    } else if (G.game_guys[s] == 0) {
        loadcnt = 0;
        reload = false;
    }

    if (reload) {
        loadcnt = G.game_guys[s];
        if (loadcnt == 0)
            loadcnt = 10;
    }

    if (zc_rule(Q, qr_ALWAYSRET))
        loadcnt = 10;

    for (int i = 0; !countguy(tmpscr->enemy[i]) && loadcnt < 10; i++)
        ++loadcnt;

    // check if it's the dungeon boss and it has been beaten before
    if ((tmpscr->enemyflags & efBOSS) && (G.lvlitems[G.level] & liBOSS))
        return;

    // load enemies

    if (tmpscr->pattern == pRANDOM) {           // enemies appear at random places
        int pos = zc_rand() % 9;
        int clk = -15, x, y, fastguys = 0;
        int i = 0, guycnt = 0;

        for (; i < loadcnt && scr_enemy(i) > 0; i++) {         /* i=0 */
            int en = scr_enemy(i);
            bool placed = false;
            int t = 0;
            for (int sy = 0; sy < 176; sy += 16) {
                for (int sx = 0; sx < 256; sx += 16) {
                    int cflag = MAPFLAG(sx, sy);
                    if ((cflag == mfENEMY0 + i) && (!placed)) {
                        if (!ok2add(en))
                            ++loadcnt;
                        else {
                            addenemy(sx, sy, en, -15);
                            if (countguy(en))
                                ++guycnt;

                            placed = true;
                            goto placed_enemy;
                        }
                    }
                }
            }
            do {
                if (pos >= 9)
                    pos -= 9;
                x = stx[G.loadside][pos];
                y = sty[G.loadside][pos];
                ++pos;
                ++t;
            } while (t < 20 &&
                     (((isflier(en) &&
                        ((COMBOTYPE(x + 8, y + 8) == cNOFLYZONE) ||
                         (_walkflag(x, y + 8, 2) && !zc_rule(Q, qr_WALLFLIERS)))) ||
                       (isjumper(en) && COMBOTYPE(x + 8, y + 8) == cNOJUMPZONE) ||
                       ((!isflier(en) && !isjumper(en) &&
                         (_walkflag(x, y + 8, 2) || COMBOTYPE(x + 8, y + 8) == cPIT)) &&
                        en != eZORA)) ||
                      (tooclose(x, y, 40) && t < 11)));

            if (t < 20) {
                int c = 0;
                c = clk;
                if (!slowguy(en))
                    ++fastguys;
                else if (fastguys > 0)
                    c = -15 * (i - fastguys + 2);
                else
                    c = -15 * (i + 1);

                if (G.BSZ)
                    c = -15;

                if (!ok2add(en))
                    ++loadcnt;
                else {
                    addenemy(x, y, en, c);
                    if (countguy(en))
                        ++guycnt;
                }

                if (i == 0 && (tmpscr->enemyflags & efLEADER)) {
                    int index = list_idFirst_m(&G.guys, en, 0xFFF);
                    if (index != -1)
                        list_spr(&G.guys, index)->leader = true;
                }
                if (i == 0 && G.hasitem == 2) {
                    int index = list_idFirst_m(&G.guys, en, 0xFFF);
                    if (index != -1)
                        list_spr(&G.guys, index)->itemguy = true;
                }
            }   // if(t < 20)
placed_enemy:
            if (placed) {
                if (i == 0 && (tmpscr->enemyflags & efLEADER)) {
                    int index = list_idFirst_m(&G.guys, en, 0xFFF);
                    if (index != -1)
                        list_spr(&G.guys, index)->leader = true;
                }
                if (i == 0 && G.hasitem == 2) {
                    int index = list_idFirst_m(&G.guys, en, 0xFFF);
                    if (index != -1)
                        list_spr(&G.guys, index)->itemguy = true;
                }
            }
            --clk;
        }   // for
        G.game_guys[s] = (uint8_t)guycnt;
    }
}

void moneysign(void)
{
    additem(48, 108, iRupy, ipDUMMY);
    G.anyprice = true;
    textout(&prices_bmp, "X", 64, 112, CSET(0) + 1, 0);
}

void putprices(bool sign)
{
    rectfill(&prices_bmp, 72, 112, 256 - 1, 168 - 1, 0);
    int step = 32;
    int x = 80;
    if (G.prices[2][0] == 0 && G.prices[2][1] == 0) {
        step <<= 1;
        if (G.prices[1][0] == 0 && G.prices[1][1] == 0)
            x = 112;
    }
    for (int i = 0; i < 3; i++) {
        if (G.prices[i][0]) {
            char buf[16];
            snprintf(buf, sizeof buf, sign ? "%+3d" : "%3d", G.prices[i][0]);

            int l = (int)strlen(buf);
            G.anyprice = true;
            textout(&prices_bmp, buf, x - (l > 3 ? (l - 3) << 3 : 0), 112, CSET(0) + 1, 0);
        }
        x += step;
    }
}

/* QMisc.shop[i], QMisc.info[i]: ZC's arrays are 16 long too (past them,
 * nothing) */
static const ZcShop *shop_of(int i)
{
    static const ZcShop none;
    return i >= 0 && i < 16 ? &Q->shops[i] : &none;
}

static const ZcInfo *info_of(int i)
{
    static const ZcInfo none;
    return i >= 0 && i < 16 ? &Q->infos[i] : &none;
}

void setupscreen(void)
{
    const ZcScreen *ts = G.scr < 128 ? tmpscr : &G.tmpscr1;     /* tmpscr[t] */
    uint16_t str = ts->str;

    for (int i = 0; i < 3; i++) {
        G.prices[i][0] = 0;
        G.prices[i][1] = 0;
    }

    switch (ts->room) {
    case rSP_ITEM:          // special item
        additem(120, 89, ts->catchall, ipONETIME + ipHOLDUP + ipCHECK);
        break;

    case rINFO: {           // pay for info
        int count = 0;
        int base  = 88;
        int step  = 5;
        const ZcInfo *info = info_of(ts->catchall);

        moneysign();
        for (int i = 0; i < 3; i++) {
            if (info->str[i])
                ++count;
            else
                break;
        }
        if (count) {
            if (count == 1)
                base = 88 + 32;
            if (count == 2)
                step = 6;

            for (int i = 0; i < count; i++) {
                additem((i << step) + base, 89, iRupy, ipMONEY + ipDUMMY);
                G.prices[i][0] = -(info->price[i]);
            }
        }
        break;
    }

    case rMONEY:            // secret money
        additem(120, 89, iRupy, ipONETIME + ipDUMMY + ipMONEY);
        break;

    case rGAMBLE:           // gambling
        G.prices[0][0] = G.prices[1][0] = G.prices[2][0] = -10;
        moneysign();
        additem(88, 89, iRupy, ipMONEY + ipDUMMY);
        additem(120, 89, iRupy, ipMONEY + ipDUMMY);
        additem(152, 89, iRupy, ipMONEY + ipDUMMY);
        break;

    case rREPAIR:           // door repair
        setmapflag0();
        G.repaircharge = true;
        break;

    case rMUPGRADE:         // upgrade magic
        G.adjustmagic = true;
        break;

    case rLEARNSLASH:       // learn slash attack
        G.learnslash = true;
        break;

    case rRP_HC:            // heart container or red potion
        additem(88, 89, iRPotion, ipONETIME + ipHOLDUP + ipFADE);
        additem(152, 89, iHeartC, ipONETIME + ipHOLDUP + ipFADE);
        break;

    case rP_SHOP:           // potion shop
        if (!(G.items[itype_letter] & i_letter_used)) {
            str = 0;
            break;
        }
        /* fall through */

    case rSHOP: {           // shop
        int count = 0;
        int base  = 88;
        int step  = 5;
        const ZcShop *shop = shop_of(ts->catchall);

        moneysign();
        //count and align the stuff
        for (int i = 0; i < 3; ++i) {
            if (shop->item[count])
                ++count;
            else
                break;
        }

        if (count == 1)
            base = 88 + 32;
        if (count == 2)
            step = 6;

        for (int i = 0; i < count; i++) {
            additem((i << step) + base, 89, shop->item[i], ipHOLDUP + ipCHECK + ipFADE);
            G.prices[i][0] = shop->price[i];
        }
    }
    break;

    case rBOMBS:            // more bombs
        additem(120, 89, iRupy, ipDUMMY + ipMONEY);
        G.prices[0][0] = -ts->catchall;
        break;

    case rSWINDLE:          // leave heart container or money
        additem(88, 89, iHeartC, ipDUMMY + ipMONEY);
        additem(152, 89, iRupy, ipDUMMY + ipMONEY);
        G.prices[0][0] = -1;
        G.prices[1][0] = -ts->catchall;
        break;
    }

    putprices(false);

    if (str) {
        G.msgstr = str;
        G.msgclk = G.msgpos = 0;
    } else
        LinkUnfreeze();
}

/* MsgStrings[i]: ZC's is MAXMSGS long, empty past the quest's */
static const ZcMsg *msg_of(int i)
{
    static const ZcMsg none;
    return i >= 0 && i < Q->msg_count ? &Q->msgs[i] : &none;
}

void putmsg(void)
{
    if (G.linkedmsgclk > 0) {
        if (G.linkedmsgclk == 1) {
            if (btn(ZC210_A) || btn(ZC210_B)) {             /* cAbtn() || cBbtn() */
                G.linkedmsgclk = 0;
                G.msgpos = 0;
                G.msgstr = msg_of(G.msgstr)->nextstring;
                clear_msgbuf();
                G.anymsg = false;
                putprices(false);
            }
        } else
            --G.linkedmsgclk;
    }
    if (!G.msgstr || G.msgpos >= 72)
        return;

    if (((G.msgclk++) % 6 < 5) && ((!btn(ZC210_A) && !btn(ZC210_B))
                                   || (!zc_rule(Q, qr_ALLOWFASTMSG))))
        return;

    const ZcMsg *m = msg_of(G.msgstr);
    if (G.msgpos == 0) {
        while (m->s[G.msgpos] == ' ')
            ++G.msgpos;
    }

    sfx1(SFX_MSG);

    // set the msg flag to indicate we have messages to show
    G.anymsg = true;
    char ch[2] = { m->s[G.msgpos], 0 };
    textout(&msg_bmp, ch, ((G.msgpos % 24) << 3) + 32, ((G.msgpos / 24) << 3) + 40,
            CSET(0) + 1, 0);

    ++G.msgpos;

    if (m->s[G.msgpos] == ' ' && m->s[G.msgpos + 1] == ' ')
        while (m->s[G.msgpos] == ' ')
            ++G.msgpos;

    if (G.msgpos >= 72) {
        if (m->nextstring != 0)
            G.linkedmsgclk = 51;
        else {
            //these are to cancel out any keys that Link may
            //be pressing so he doesn't attack at the end of
            //a message if he was scrolling through it quickly.
            rbtn(ZC210_A);
            rbtn(ZC210_B);

            LinkUnfreeze();
            if (G.repaircharge)
                G.drupy -= G.tmpscr1.catchall;

            if (G.adjustmagic) {
                G.magicdrainrate = 1;
                sfx1(SFX_SCALE);
                setmapflag0();
            }
            if (G.learnslash) {
                G.canslash = 1;
                sfx1(SFX_SCALE);
                setmapflag0();
            }
        }
    }
}

void domoney(void)
{
    static bool sfxon = false;      /* (only for the sound) */

    if (G.drupy == 0) {
        sfxon = false;
        return;
    }

    /* (netplay: the rupies are everyone's, so only one copy a frame counts them) */
    if ((G.frame & 1) && G.np_money_done)
        sfxon = true;
    else if (G.frame & 1) {
        sfxon = true;
        if (G.np_players)
            G.np_money_done = true;
        if (G.drupy > 0) {
            int max = 255;
            if (current_item(itype_wallet) == 1)
                max = 500;
            if (zc_rule(Q, qr_999R) || current_item(itype_wallet) == 2)
                max = 999;
            if (G.rupies < max) {
                ++G.rupies;
                --G.drupy;
            } else
                G.drupy = 0;
        } else {
            if (G.rupies > 0) {
                --G.rupies;
                ++G.drupy;
            } else
                G.drupy = 0;
        }
    }

    if (sfxon && !G.lensclk)
        sfx1(SFX_MSG);
}

void domagic(void)      //basically a copy of domoney()
{
    if (G.magicdrainclk == 32767)
        G.magicdrainclk = -1;
    ++G.magicdrainclk;

    static bool sfxon = false;      /* (only for the sound) */

    if (G.dmagic == 0) {
        sfxon = false;
        return;
    }

    /* (netplay: as domoney's) */
    bool step = (G.frame & 1) && !G.np_magic_done;
    if ((G.frame & 1) && G.np_players)
        G.np_magic_done = true;
    if (G.dmagic > 0) {
        if (G.frame & 1)
            sfxon = true;
        if (step) {
            if (G.magic < G.maxmagic) {
                G.magic += MAGICPERBLOCK / 4;
                G.dmagic -= MAGICPERBLOCK / 4;
            } else {
                G.dmagic = 0;
                G.magic = G.maxmagic;
            }
        }
        if (sfxon && !G.lensclk)
            sfx1(SFX_MSG);
    } else {
        if (G.frame & 1)
            sfxon = true;
        if (step) {
            if (G.magic > 0) {
                G.magic -= 2 * G.magicdrainrate;
                G.dmagic += 2 * G.magicdrainrate;
            } else {
                G.dmagic = 0;
                G.magic = 0;
            }
        }
    }
}

/***  Collision detection & handling  ***/

void check_collisions(void)
{
    for (int i = 0; i < list_count(&G.Lwpns); i++) {
        ZcSprite *w = list_spr(&G.Lwpns, i);
        if (!(wpn_Dead(w))) {
            for (int j = 0; j < list_count(&G.guys); j++) {
                ZcSprite *e = list_spr(&G.guys, j);
                if (ev_hit_wpn(e, w)) {
                    int h = ev_takehit(e, w->id, w->power, fx_toi(w->x), fx_toi(w->y), w->dir);
                    if (h)
                        wpn_onhit(w, false);
                    if (h == 2)
                        break;
                }
                if (wpn_Dead(w))
                    break;
            }
            if (zc_rule(Q, qr_Z3BRANG_HSHOT)) {
                if (w->id == wBrang || w->id == wHookshot) {
                    for (int j = 0; j < list_count(&G.items_list); j++) {
                        ZcSprite *it = list_spr(&G.items_list, j);
                        if (sp_hit(it, w)) {
                            if (it->pickup & ipTIMER) {
                                if (it->clk2 >= 32) {
                                    if (w->dragging == -1) {
                                        w->dead = 1;
                                        if (w->id == wBrang && w->dummy_bool[0] && (w->misc == 1)
                                                && current_item(itype_brang) > 1) {
                                            add_grenade(fx_toi(w->x), fx_toi(w->y),
                                                        current_item(itype_brang) > 2);
                                            w->dummy_bool[0] = false;
                                        }
                                        it->clk2 = 256;
                                        w->dragging = j;
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                if (w->id == wBrang || w->id == wArrow || w->id == wHookshot) {
                    for (int j = 0; j < list_count(&G.items_list); j++) {
                        ZcSprite *it = list_spr(&G.items_list, j);
                        if (sp_hit(it, w)) {
                            if (it->pickup & ipTIMER) {
                                if (it->clk2 >= 32) {
                                    getitem(it->id);
                                    list_del(&G.items_list, j);
                                    --j;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

// messy code to do the enemy-carrying-the-item thing

void dragging_item(void)
{
    if (zc_rule(Q, qr_Z3BRANG_HSHOT)) {
        for (int i = 0; i < list_count(&G.Lwpns); i++) {
            ZcSprite *w = list_spr(&G.Lwpns, i);
            if (w->id == wBrang || w->id == wHookshot) {
                if (w->dragging >= 0 && w->dragging < list_count(&G.items_list)) {
                    ZcSprite *it = list_spr(&G.items_list, w->dragging);
                    it->x = w->x;
                    it->y = w->y;
                }
            }
        }
    }
}

void roaming_item(void)
{
    if (G.hasitem != 2 || !G.loaded_enemies)
        return;

    if (list_count(&G.guys) == 0)   // Only case is when you clear all the guys and
        return;                     // leave w/out getting item, then return to room.
                                    // We'll let LinkClass::checkspecial() handle it.
    if (G.itemindex == -1) {
        G.guyindex = -1;
        for (int i = 0; i < list_count(&G.guys); i++) {
            if (list_spr(&G.guys, i)->itemguy)
                G.guyindex = i;
        }
        if (G.guyindex == -1)       //This happens when "default enemies" such as
            return;                 //eFBALL are alive but enemies from the list
                                    //are not. Defer to LinkClass::checkspecial().

        int Item = tmpscr->item;
        if (getmapflag0())
            Item = 0;
        if (Item) {
            G.itemindex = list_count(&G.items_list);
            additem(0, 0, Item, ipENEMY + ipONETIME + ipBIGRANGE
                    + (((tmpscr->flags3 & fHOLDITEM) || (Item == iTriforce)) ? ipHOLDUP : 0));
        } else {
            G.hasitem = 0;
            return;
        }
    }
    ZcSprite *it = list_spr(&G.items_list, G.itemindex);
    if (!it)                        /* (ZC: a null pointer) */
        return;
    if (zc_rule(Q, qr_HIDECARRIEDITEMS)) {
        it->x = FX(-1000);
        it->y = FX(-1000);
    } else {
        ZcSprite *g = list_spr(&G.guys, G.guyindex);
        if (!g)
            return;
        it->x = g->x;
        it->y = g->y - FX(2);
    }
}

/**********************************/
/*****  zelda.cpp's Guy* ones  ****/
/**********************************/

zfix GuyX(int j)
{
    return list_getX(&G.guys, j);
}

zfix GuyY(int j)
{
    return list_getY(&G.guys, j);
}

int GuyID(int j)
{
    return list_getID(&G.guys, j);
}

int GuyMisc(int j)
{
    return list_getMisc(&G.guys, j);
}

bool GuySuperman(int j)
{
    if ((j >= list_count(&G.guys)) || (j < 0))
        return true;
    return list_spr(&G.guys, j)->superman != 0;
}

int GuyCount(void)
{
    return list_count(&G.guys);
}

void StunGuy(int j)
{
    list_spr(&G.guys, j)->stunclk = 160;
}
