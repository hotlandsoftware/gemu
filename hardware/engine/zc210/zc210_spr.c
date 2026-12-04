/*
 * The sprites' base (sprite.cpp): what every sprite is and does, the lists
 * they're kept in, the moving block; and the virtual methods, by kind.
 */
#include "zc210_int.h"
#include <string.h>

/* What spr_new gives when the pool is full: list_add refuses it */
static ZcSprite overflow;

/* sprite::sprite() */
static void spr_defaults(ZcSprite *s)
{
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->kind = SK_SPRITE;
    s->id = -1;
    s->hxsz = s->hysz = 16;
    s->yofs = FX(56);
    s->dir = DOWN;
}

ZcSprite *spr_new(void)
{
    for (int i = 0; i < ZC_SPRITES; i++)
        if (!G.spr[i].used) {
            spr_defaults(&G.spr[i]);
            return &G.spr[i];
        }
    spr_defaults(&overflow);
    return &overflow;
}

/* sprite::sprite(X, Y, T, CS, F, Clk, Yofs) */
void spr_init(ZcSprite *s, zfix x, zfix y, int tile, int cs, int flip, int clk, int yofs)
{
    s->x = x;
    s->y = y;
    s->tile = tile;
    s->cs = cs;
    s->flip = flip;
    s->clk = clk;
    s->yofs = FX(yofs);
    s->hxsz = s->hysz = 16;
    s->hxofs = s->hyofs = 0;
    s->xofs = 0;
    s->id = -1;
    s->dir = DOWN;
    s->angular = s->canfreeze = false;
}

void spr_free(ZcSprite *s)
{
    if (s->used && s->kind == SK_ITEM)
        item_destroy(s);         /* item::~item */
    s->used = 0;
}

/* ── sprite ─────────────────────────────────────────────────────────────── */

int spr_real_x(const ZcSprite *s, zfix fx)
{
    int rx = fx >> 16;
    if ((s->dir == 9 || s->dir == 13) && (fx & 0xFFFF))
        ++rx;
    return rx;
}

int spr_real_y(const ZcSprite *s, zfix fy)
{
    (void)s;
    return fy >> 16;
}

bool spr_hit(const ZcSprite *s, const ZcSprite *o)
{
    if (s->id < 0 || o->id < 0 || s->clk < 0)
        return false;
    return sp_hit_rect((ZcSprite *)s, fx_toi(o->x + FX(o->hxofs)), fx_toi(o->y + FX(o->hyofs)),
                       o->hxsz, o->hysz);
}

bool spr_hit_rect(const ZcSprite *s, int tx, int ty, int txsz, int tysz)
{
    if (s->id < 0 || s->clk < 0)
        return false;
    return FX(tx + txsz) > s->x + FX(s->hxofs) && FX(ty + tysz) > s->y + FX(s->hyofs) &&
           FX(tx) < s->x + FX(s->hxofs + s->hxsz) && FX(ty) < s->y + FX(s->hyofs + s->hysz);
}

int spr_hitdir(const ZcSprite *s, int tx, int ty, int txsz, int tysz, int dir)
{
    int cx1 = fx_toi(s->x + FX(s->hxofs + (s->hxsz >> 1)));
    int cy1 = fx_toi(s->y + FX(s->hyofs + (s->hysz >> 1)));
    int cx2 = tx + (txsz >> 1);
    int cy2 = ty + (tysz >> 1);
    if (dir >= LEFT && abs(cy1 - cy2) <= 8)
        return cx2 - cx1 < 0 ? LEFT : RIGHT;
    return cy2 - cy1 < 0 ? UP : DOWN;
}

void spr_move_xy(ZcSprite *s, zfix dx, zfix dy)
{
    s->x += dx;
    s->y += dy;
}

void spr_move(ZcSprite *s, zfix st)
{
    if (s->angular) {
        s->x += fx_d(zc_cos(s->angle) * fx_tod(st));
        s->y += fx_d(zc_sin(s->angle) * fx_tod(st));
        return;
    }
    switch (s->dir) {
    case 8:  case UP:     s->y -= st; break;
    case 12: case DOWN:   s->y += st; break;
    case 14: case LEFT:   s->x -= st; break;
    case 10: case RIGHT:  s->x += st; break;
    case 15: case L_UP:   s->x -= st; s->y -= st; break;
    case 9:  case R_UP:   s->x += st; s->y -= st; break;
    case 13: case L_DOWN: s->x -= st; s->y += st; break;
    case 11: case R_DOWN: s->x += st; s->y += st; break;
    }
}

/* The cloud an enemy appears in, while clk < 0 */
static void draw_spawn(const ZcSprite *s, const ZcBmp *b, int sy)
{
    int t = Q->weapons[iwSpawn].tile;
    int cs = Q->weapons[iwSpawn].csets & 15;
    if (G.BSZ) {
        if (s->clk >= -10) ++t;
        if (s->clk >= -5) ++t;
    } else {
        if (s->clk >= -12) ++t;
        if (s->clk >= -6) ++t;
    }
    overtile16(b, t, fx_toi(s->x), sy, cs, 0);
}

void spr_draw(ZcSprite *s, const ZcBmp *b)
{
    int sx = spr_real_x(s, s->x + s->xofs);
    int sy = spr_real_y(s, s->y + s->yofs);
    if (s->id < 0)
        return;
    if (s->clk >= 0) {
        switch (s->drawstyle) {
        case 0: overtile16(b, s->tile, sx, sy, s->cs, s->flip); break;
        case 1: overtiletranslucent16(b, s->tile, sx, sy, s->cs, s->flip, 128); break;
        case 2: overtilecloaked16(b, s->tile, sx, sy, s->flip); break;
        }
    } else {
        draw_spawn(s, b, sy);
    }
}

void spr_draw8(ZcSprite *s, const ZcBmp *b)
{
    int sx = spr_real_x(s, s->x + s->xofs);
    int sy = spr_real_y(s, s->y + s->yofs);
    if (s->id < 0)
        return;
    if (s->clk >= 0) {
        switch (s->drawstyle) {
        case 0: overtile8(b, s->tile, sx, sy, s->cs, s->flip); break;
        case 1: overtiletranslucent8(b, s->tile, sx, sy, s->cs, s->flip, 128); break;
        }
    }
}

void spr_drawcloaked(ZcSprite *s, const ZcBmp *b)
{
    int sx = spr_real_x(s, s->x + s->xofs);
    int sy = spr_real_y(s, s->y + s->yofs);
    if (s->id < 0)
        return;
    if (s->clk >= 0)
        overtilecloaked16(b, s->tile, sx, sy, s->flip);
    else
        draw_spawn(s, b, sy);
}

void spr_drawshadow(ZcSprite *s, const ZcBmp *b, bool translucent)
{
    if (s->shadowtile == 0)
        return;
    int sx = spr_real_x(s, s->x + s->xofs);
    int sy = spr_real_y(s, s->y + s->yofs);
    if (s->id < 0)
        return;
    if (s->clk >= 0) {
        if (translucent)
            overtiletranslucent16(b, s->shadowtile, sx, sy, s->cs, s->flip, 128);
        else
            overtile16(b, s->shadowtile, sx, sy, s->cs, s->flip);
    }
}

void spr_check_conveyor(ZcSprite *s)
{
    if (G.conveyclk > 0)
        return;
    int ctype = Q->combos[MAPDATA(fx_toi(s->x + FX(8)), fx_toi(s->y + FX(8)))].type;
    if (ctype < cCVUP || ctype > cCVRIGHT)
        return;
    switch (ctype - cCVUP) {
    case UP:
        if (!_walkflag(fx_toi(s->x), fx_toi(s->y + FX(8 - 2)), 2))
            s->y -= FX(2);
        break;
    case DOWN:
        if (!_walkflag(fx_toi(s->x), fx_toi(s->y + FX(15 + 2)), 2))
            s->y += FX(2);
        break;
    case LEFT:
        if (!_walkflag(fx_toi(s->x - FX(2)), fx_toi(s->y + FX(8)), 1))
            s->x -= FX(2);
        break;
    case RIGHT:
        if (!_walkflag(fx_toi(s->x + FX(15 + 2)), fx_toi(s->y + FX(8)), 1))
            s->x += FX(2);
        break;
    }
}

/* ── The virtual methods, by kind ───────────────────────────────────────── */

bool sp_animate(ZcSprite *s, int index)
{
    switch (s->kind) {
    case SK_ENEMY:      return ev_animate(s, index);
    case SK_WEAPON:     return wpn_animate(s, index);
    case SK_ITEM:       return item_animate(s, index);
    case SK_DECORATION: return dec_animate(s, index);
    case SK_BLOCK:      return mblock_animate(s);
    default:            return false;
    }
}

void sp_draw(ZcSprite *s, const ZcBmp *b)
{
    switch (s->kind) {
    case SK_ENEMY:      ev_draw(s, b); break;
    case SK_WEAPON:     wpn_draw(s, b); break;
    case SK_ITEM:       item_draw(s, b); break;
    case SK_DECORATION: dec_draw(s, b); break;
    case SK_BLOCK:      mblock_draw(s, b); break;
    default:            spr_draw(s, b); break;
    }
}

void sp_drawshadow(ZcSprite *s, const ZcBmp *b, bool translucent)
{
    if (s->kind == SK_ENEMY)
        ev_drawshadow(s, b, translucent);
    else
        spr_drawshadow(s, b, translucent);
}

void sp_draw2(ZcSprite *s, const ZcBmp *b)
{
    if (s->kind == SK_ENEMY)
        ev_draw2(s, b);
    else if (s->kind == SK_DECORATION)
        dec_draw2(s, b);
}

void sp_drawcloaked2(ZcSprite *s, const ZcBmp *b)
{
    if (s->kind == SK_ENEMY)
        ev_drawcloaked2(s, b);
}

bool sp_hit(ZcSprite *s, ZcSprite *o)
{
    switch (s->kind) {
    case SK_ENEMY:  return ev_hit(s, o);
    case SK_WEAPON: return wpn_hit(s, o);
    default:        return spr_hit(s, o);
    }
}

bool sp_hit_rect(ZcSprite *s, int tx, int ty, int txsz, int tysz)
{
    switch (s->kind) {
    case SK_ENEMY:  return ev_hit_rect(s, tx, ty, txsz, tysz);
    case SK_WEAPON: return wpn_hit_rect(s, tx, ty, txsz, tysz);
    default:        return spr_hit_rect(s, tx, ty, txsz, tysz);
    }
}

void sp_move_xy(ZcSprite *s, zfix dx, zfix dy)
{
    if (s->kind == SK_ENEMY)
        ev_move_xy(s, dx, dy);
    else
        spr_move_xy(s, dx, dy);
}

void sp_move(ZcSprite *s, zfix st)
{
    if (s->kind == SK_ENEMY)
        ev_move(s, st);
    else
        spr_move(s, st);
}

void sp_check_conveyor(ZcSprite *s)
{
    spr_check_conveyor(s);
}

/* ── sprite_list ────────────────────────────────────────────────────────── */

ZcSprite *list_spr(const ZcList *l, int i)
{
    if (i < 0 || i >= l->count)
        return NULL;
    return &G.spr[l->s[i]];
}

bool list_add(ZcList *l, ZcSprite *s)
{
    if (s == &overflow)
        return false;
    if (l->count >= SLMAX) {
        spr_free(s);
        return false;
    }
    if (l == &G.Lwpns)
        s->owner = (uint8_t)G.np_player;
    l->s[l->count++] = (uint16_t)(s - G.spr);
    return true;
}

bool list_remove(ZcList *l, ZcSprite *s)
{
    for (int j = 0; j < l->count; j++)
        if (&G.spr[l->s[j]] == s) {
            memmove(&l->s[j], &l->s[j + 1], (size_t)(l->count - j - 1) * sizeof l->s[0]);
            --l->count;
            return true;
        }
    return false;
}

bool list_del(ZcList *l, int j)
{
    if (j < 0 || j >= l->count)
        return false;
    spr_free(&G.spr[l->s[j]]);
    memmove(&l->s[j], &l->s[j + 1], (size_t)(l->count - j - 1) * sizeof l->s[0]);
    --l->count;
    return true;
}

void list_clear(ZcList *l)
{
    while (l->count > 0)
        list_del(l, 0);
}

bool list_swap(ZcList *l, int a, int b)
{
    if (a < 0 || a >= l->count || b < 0 || b >= l->count)
        return false;
    uint16_t c = l->s[a];
    l->s[a] = l->s[b];
    l->s[b] = c;
    return true;
}

zfix list_getX(const ZcList *l, int j)
{
    return j < 0 || j >= l->count ? FX(1000000) : G.spr[l->s[j]].x;
}

zfix list_getY(const ZcList *l, int j)
{
    return j < 0 || j >= l->count ? FX(1000000) : G.spr[l->s[j]].y;
}

int list_getID(const ZcList *l, int j)
{
    return j < 0 || j >= l->count ? -1 : G.spr[l->s[j]].id;
}

int list_getMisc(const ZcList *l, int j)
{
    return j < 0 || j >= l->count ? -1 : G.spr[l->s[j]].misc;
}

void list_draw(const ZcList *l, const ZcBmp *b, bool lowfirst)
{
    if (lowfirst)
        for (int i = 0; i < l->count; i++)
            sp_draw(&G.spr[l->s[i]], b);
    else
        for (int i = l->count - 1; i >= 0; i--)
            sp_draw(&G.spr[l->s[i]], b);
}

void list_drawshadow(const ZcList *l, const ZcBmp *b, bool translucent, bool lowfirst)
{
    if (lowfirst)
        for (int i = 0; i < l->count; i++)
            sp_drawshadow(&G.spr[l->s[i]], b, translucent);
    else
        for (int i = l->count - 1; i >= 0; i--)
            sp_drawshadow(&G.spr[l->s[i]], b, translucent);
}

void list_draw2(const ZcList *l, const ZcBmp *b, bool lowfirst)
{
    if (lowfirst)
        for (int i = 0; i < l->count; i++)
            sp_draw2(&G.spr[l->s[i]], b);
    else
        for (int i = l->count - 1; i >= 0; i--)
            sp_draw2(&G.spr[l->s[i]], b);
}

void list_drawcloaked2(const ZcList *l, const ZcBmp *b, bool lowfirst)
{
    if (lowfirst)
        for (int i = 0; i < l->count; i++)
            sp_drawcloaked2(&G.spr[l->s[i]], b);
    else
        for (int i = l->count - 1; i >= 0; i--)
            sp_drawcloaked2(&G.spr[l->s[i]], b);
}

void list_animate(ZcList *l)
{
    for (int i = 0; i < l->count; i++) {
        ZcSprite *s = &G.spr[l->s[i]];
        if (!(G.freeze_guys && s->canfreeze) && sp_animate(s, i)) {
            list_del(l, i);
            --i;
        }
    }
}

void list_animate_near(ZcList *l)
{
    for (int i = 0; i < l->count; i++) {
        ZcSprite *s = &G.spr[l->s[i]];
        if (G.freeze_guys && s->canfreeze)
            continue;
        zc_link_load(zc_link_nearest(s->x, s->y));
        if (sp_animate(s, i)) {
            list_del(l, i);
            --i;
        }
    }
}

void list_animate_owned(ZcList *l, int owner)
{
    for (int i = 0; i < l->count; i++) {
        ZcSprite *s = &G.spr[l->s[i]];
        if (owner >= 0 ? s->owner != owner : zc_link_of(s->owner) >= 0)
            continue;
        if (!(G.freeze_guys && s->canfreeze) && sp_animate(s, i)) {
            list_del(l, i);
            --i;
        }
    }
}

/* (a Link's own code, with others on the screen, counts its own weapons:
 * one boomerang, one sword beam ... each) */
static inline bool mine(const ZcList *l, const ZcSprite *s)
{
    return l != &G.Lwpns || !G.np_lctx || s->owner == G.np_player;
}

void list_check_conveyor(ZcList *l)
{
    for (int i = 0; i < l->count; i++)
        sp_check_conveyor(&G.spr[l->s[i]]);
}

int list_hit(const ZcList *l, ZcSprite *s)
{
    for (int i = 0; i < l->count; i++)
        if (sp_hit(&G.spr[l->s[i]], s))
            return i;
    return -1;
}

int list_hit_rect(const ZcList *l, int x, int y, int xsize, int ysize)
{
    for (int i = 0; i < l->count; i++)
        if (sp_hit_rect(&G.spr[l->s[i]], x, y, xsize, ysize))
            return i;
    return -1;
}

int list_idCount_m(const ZcList *l, int id, int mask)
{
    int c = 0;
    for (int i = 0; i < l->count; i++)
        if ((G.spr[l->s[i]].id & mask) == (id & mask) && mine(l, &G.spr[l->s[i]]))
            ++c;
    return c;
}

int list_idFirst_m(const ZcList *l, int id, int mask)
{
    for (int i = 0; i < l->count; i++)
        if ((G.spr[l->s[i]].id & mask) == (id & mask) && mine(l, &G.spr[l->s[i]]))
            return i;
    return -1;
}

int list_idLast_m(const ZcList *l, int id, int mask)
{
    for (int i = l->count - 1; i >= 0; i--)
        if ((G.spr[l->s[i]].id & mask) == (id & mask) && mine(l, &G.spr[l->s[i]]))
            return i;
    return -1;
}

/* ── The moving block (movingblock) ─────────────────────────────────────── */

void mblock_draw(ZcSprite *m, const ZcBmp *b)
{
    if (m->clk)
        overcombo(b, spr_real_x(m, m->x + m->xofs), spr_real_y(m, m->y + m->yofs), m->bcombo, m->cs);
}

void mblock_push(ZcSprite *m, zfix bx, zfix by, int d, int f)
{
    m->trigger = false;
    m->endx = fx_toi(m->x = bx);
    m->endy = fx_toi(m->y = by);
    m->dir = d;
    m->oldflag = f;
    int pos = (fx_toi(m->y) & 0xF0) + (fx_toi(m->x) >> 4);
    m->bcombo = tmpscr->data[pos];
    m->cs = tmpscr->cset[pos];
    m->tile = Q->combos[m->bcombo].tile;
    m->flip = Q->combos[m->bcombo].flip;
    tmpscr->data[pos] = tmpscr->undercombo;
    tmpscr->cset[pos] = tmpscr->undercset;
    m->clk = 32;
    G.blockmoving = true;
}

bool mblock_animate(ZcSprite *m)
{
    if (m->clk <= 0)
        return false;
    spr_move(m, fx_d(0.5));
    if (--m->clk == 0) {
        int pos = (fx_toi(m->y) & 0xF0) + (fx_toi(m->x) >> 4);
        G.blockmoving = false;
        tmpscr->data[pos] = (uint16_t)m->bcombo;
        tmpscr->cset[pos] = (uint8_t)m->cs;
        if (tmpscr->sflag[pos] == mfBLOCKTRIGGER)
            m->trigger = true;
        tmpscr->sflag[pos] = mfPUSHED;
        if (m->oldflag >= mfPUSHUDINS && !m->trigger)
            tmpscr->sflag[pos] = (uint8_t)m->oldflag;
        for (int i = 0; i < 176; i++)
            if (tmpscr->sflag[i] == mfBLOCKTRIGGER)
                m->trigger = false;
        if (m->oldflag < mfPUSHUDNS || m->trigger) {            /* triggers a secret */
            int t = Q->combos[m->bcombo].type;
            if (hiddenstair(0, true)) {
                if (!G.nosecretsounds)
                    sfx(SFX_SECRET, 128);
            } else {
                hidden_entrance(0, true, true);
                if ((t == cPUSH_WAIT || t == cPUSH_HW || t == cPUSH_HW2 || m->trigger) &&
                    !G.nosecretsounds)
                    sfx(SFX_SECRET, 128);
            }
            if (isdungeon() && (tmpscr->flags & fSHUTTERS))
                G.opendoors = 8;
            if (!isdungeon() && (t == cPUSH_HEAVY || t == cPUSH_HW || t == cPUSH_HEAVY2 ||
                                 t == cPUSH_HW2))
                setmapflag(mSECRET);
        }
    }
    return false;
}

/* ── rand() ─────────────────────────────────────────────────────────────── */

int zc_rand(void)
{
    /* xorshift32, 31 bits of it */
    uint32_t x = G.rand_seed ? G.rand_seed : 0x2545F491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    G.rand_seed = x;
    return (int)(x >> 1);
}
