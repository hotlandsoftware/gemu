/*
 * Zelda Classic 2.10's multiple-segment enemies (guys.cpp, from eMoldorm
 * to just before addEwpn, in reference/zc210-libretro): Moldorm, Lanmola,
 * Manhandla, Gleeok and Patra (and BS Patra), each a main guy and its
 * segments.  The main guy finds its segments by their index in the guys
 * list (they follow it there), as ZC's did.
 */
#include "zc210_int.h"

/* NEEDED from elsewhere (not yet in the headers) */
int pan(int x);                  /* zc_sys.cpp: a sound's stereo position */

/* pal.h */
#ifndef csBOSS
#define csBOSS       14
#endif
#ifndef pSprite
#define pSprite(x) ((x) + 3343)  /* newpoSPRITE: the first sprite palette */
#endif

/* zdefs.h */
#ifndef PI
#define PI 3.14159265358979323846
#endif

static inline ZcSprite *gspr(int i) { return list_spr(&G.guys, i); }

static inline void swap_int(int32_t *a, int32_t *b)
{
    int32_t t = *a;
    *a = *b;
    *b = t;
}

static inline bool newtiles(void) { return zc_rule(Q, qr_NEWENEMYTILES); }

/**********************************/
/***  Multiple-Segment Enemies  ***/
/**********************************/

/* ── eMoldorm: the segment manager (tell it the segment count through clk) ── */

void eMoldorm_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_MOLDORM;
    e->x = FX(128);
    e->y = FX(48);
    e->dir = (zc_rand() & 7) + 8;
    e->superman = 1;
    e->fading = fade_invisible;
    e->hxofs = 1000;
    e->segcnt = e->clk;
    e->clk = 0;
    e->id = list_count(&G.guys);
    e->yofs = FX(56);
    if (newtiles())
        e->tile = G.nets + 1220;
    else
        e->tile = 57;
}

static bool eMoldorm_animate(ZcSprite *e, int index)
{
    if (e->clk2) {
        if (--e->clk2 == 0) {
            never_return(index);
            en_leave_item(e);
            return true;
        }
    } else {
        en_constant_walk_8(e, 1, spw_floater);
        e->misc = e->dir;

        for (int i = index + 1; i < index + e->segcnt + 1; i++) {
            ZcSprite *s = gspr(i);
            s->dummy_int[0] = e->tile;
            if ((i == index + e->segcnt) && (i != index + 1))     // tail
                s->dummy_int[1] = 2;
            else
                s->dummy_int[1] = 1;
            if (i == index + 1)                                     // head
                s->dummy_int[1] = 0;
            if (s->hp <= 0) {
                for (int j = i; j < index + e->segcnt; j++) {
                    swap_int(&gspr(j)->hp, &gspr(j + 1)->hp);
                    swap_int(&gspr(j)->hclk, &gspr(j + 1)->hclk);
                }
                s->hclk = 33;
                --e->segcnt;
            }
        }
        if (e->segcnt == 0) {
            e->clk2 = 19;
            e->x = gspr(index + 1)->x;
            e->y = gspr(index + 1)->y;
        }
    }
    return false;
}

const EnClass ec_eMoldorm = {
    .animate = eMoldorm_animate,
};

/* ── esMoldorm: a segment ─────────────────────────────────────────────── */

void esMoldorm_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SMOLDORM;
    e->x = FX(128);
    e->y = FX(48);
    e->yofs = FX(56);
    e->hyofs = 4;
    e->hxsz = e->hysz = 8;
    e->hxofs = 1000;
    e->mainguy = e->count_enemy = false;
}

static bool esMoldorm_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (e->clk >= 0) {
        e->hxofs = 4;
        if (!(e->clk & 15)) {
            e->misc = e->dir;
            e->dir = gspr(index - 1)->misc;
        }
        if (!G.watch)
            spr_move(e, e->step);
    }
    return en_animate(e, index);
}

static int esMoldorm_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    if (en_takehit(e, wpnId, power, wpnx, wpny, wpnDir))
        return (wpnId == wSBomb) ? 1 : 2;   // force it to wait a frame before checking sword attacks again
    return 0;
}

static void esMoldorm_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = newtiles() ? (e->clk / (e->frate / 4)) : ((e->clk >= (e->frate >> 1)) ? 1 : 0);

    if (newtiles()) {
        e->tile += e->dummy_int[1] * 40;
        switch (e->dir - 8) {               // directions get screwed up after 8.  *shrug*
        case UP:                            // u
            e->flip = 0;
            break;
        case L_UP:                          // d
            e->flip = 0;
            e->tile += 4;
            break;
        case L_DOWN:                        // l
            e->flip = 0;
            e->tile += 8;
            break;
        case LEFT:                          // r
            e->flip = 0;
            e->tile += 12;
            break;
        case R_DOWN:                        // ul
            e->flip = 0;
            e->tile += 20;
            break;
        case DOWN:                          // ur
            e->flip = 0;
            e->tile += 24;
            break;
        case R_UP:                          // dl
            e->flip = 0;
            e->tile += 28;
            break;
        case RIGHT:                         // dr
            e->flip = 0;
            e->tile += 32;
            break;
        }
        e->tile += f2;
    }

    if (e->clk >= 0)
        en_draw(e, b);
}

static void esMoldorm_death_sfx(ZcSprite *e)
{
    sfx(SFX_GASP, pan(fx_toi(e->x)));
}

const EnClass ec_esMoldorm = {
    .animate = esMoldorm_animate,
    .takehit = esMoldorm_takehit,
    .draw = esMoldorm_draw,
    .death_sfx = esMoldorm_death_sfx,
};

/* ── eLanmola: the segment manager (segment count through clk) ────────── */

void eLanmola_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_LANMOLA;
    e->x = FX(64);
    e->y = FX(80);
    e->dir = UP;
    e->superman = 1;
    e->fading = fade_invisible;
    e->hxofs = 1000;
    e->segcnt = e->clk;
    e->clk = 0;
    e->id = list_count(&G.guys);
    if (newtiles())
        e->dummy_int[0] = G.nets + ((e->id == eRCENT) ? 1100 : 1160);
    else
        e->dummy_int[0] = e->tile;
}

static bool eLanmola_animate(ZcSprite *e, int index)
{
    if (e->clk2) {
        if (--e->clk2 == 0) {
            en_leave_item(e);
            return true;
        }
        return false;
    }

    en_constant_walk3(e, 8, 0, spw_none);
    e->misc = e->dir;

    for (int i = index + 1; i < index + e->segcnt + 1; i++) {
        ZcSprite *s = gspr(i);
        s->dummy_int[0] = e->dummy_int[0];
        if ((i == index + e->segcnt) && (i != index + 1))
            s->dummy_int[1] = 1;                                    // tail
        else
            s->dummy_int[1] = 0;
        if (s->hp <= 0) {
            for (int j = i; j < index + e->segcnt; j++) {
                swap_int(&gspr(j)->hp, &gspr(j + 1)->hp);
                swap_int(&gspr(j)->hclk, &gspr(j + 1)->hclk);
            }
            s->hclk = 33;
            --e->segcnt;
        }
    }
    if (e->segcnt == 0) {
        e->clk2 = 19;
        e->x = gspr(index + 1)->x;
        e->y = gspr(index + 1)->y;
        setmapflag(mTMPNORET);
    }
    return en_animate(e, index);
}

const EnClass ec_eLanmola = {
    .animate = eLanmola_animate,
};

/* ── esLanmola: a segment ─────────────────────────────────────────────── */

void esLanmola_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SLANMOLA;
    e->x = FX(64);
    e->y = FX(80);
    e->crate = (e->id & 0xFFF) == eRCENT ? 7 : 3;
    e->hxofs = 1000;
    e->hxsz = 8;
    e->mainguy = false;
    e->count_enemy = (e->id < 0x2000) ? true : false;
}

static bool esLanmola_animate(ZcSprite *e, int index)
{
    if (e->dying) {
        e->xofs = 0;
        return ev_Dead(e, -1);
    }
    if (e->clk >= 0) {
        e->hxofs = 4;
        if (!(e->clk & e->crate)) {
            e->misc = e->dir;
            e->dir = gspr(index - 1)->misc;
        }
        if (!G.watch)
            spr_move(e, e->step);
    }
    return en_animate(e, index);
}

static int esLanmola_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    if (en_takehit(e, wpnId, power, wpnx, wpny, wpnDir))
        return (wpnId == wSBomb) ? 1 : 2;   // force it to wait a frame before checking sword attacks again
    return 0;
}

static void esLanmola_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = newtiles() ? (e->clk / (e->frate / 4)) : ((e->clk >= (e->frate >> 1)) ? 1 : 0);

    if (newtiles()) {
        if (e->id >= 0x2000) {
            e->tile += 20;
            if (e->dummy_int[1] == 1)
                e->tile += 20;
        }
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
        e->tile += f2;
    } else {
        if (e->id >= 0x2000)
            e->tile += 1;
    }

    if (e->clk >= 0)
        en_draw(e, b);
}

const EnClass ec_esLanmola = {
    .animate = esLanmola_animate,
    .takehit = esLanmola_takehit,
    .draw = esLanmola_draw,
};

/* ── eManhandla ───────────────────────────────────────────────────────── */

void eManhandla_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)clk;
    en_init(e, x, y, id, 0);            // : enemy(X,Y,Id,0)
    e->cls = EC_MANHANDLA;
    e->superman = 1;
    e->dir = (zc_rand() & 7) + 8;
    e->armcnt = ((e->id == eMANHAN) ? 4 : 8);
    for (int i = 0; i < e->armcnt; i++)
        e->arm[i] = i;
    cont_sfx(SFX_VADER);
    e->fading = fade_blue_poof;
    if (newtiles()) {
        e->frate = 16;
        e->dummy_int[0] = G.nets + 4680;
        if (e->id == eMANHAN2)
            e->dummy_int[0] += 160;
    } else
        e->dummy_int[0] = e->tile;
    e->adjusted = false;
}

static bool eManhandla_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);

    // check arm status, move dead ones to end of group
    for (int i = 0; i < e->armcnt; i++) {
        if (!e->adjusted) {
            if (e->id == eMANHAN)
                gspr(index + i + 1)->dummy_int[0] = e->dummy_int[0] + 40;
            else
                gspr(index + i + 1)->dummy_int[0] = e->dummy_int[0] + 160;
        }
        if (gspr(index + i + 1)->dying) {
            for (int j = i; j < e->armcnt - 1; j++) {
                int8_t t = e->arm[j];
                e->arm[j] = e->arm[j + 1];
                e->arm[j + 1] = t;
                list_swap(&G.guys, index + j + 1, index + j + 2);
            }
            --e->armcnt;
        }
    }
    e->adjusted = true;
    // move or die
    if (e->armcnt == 0)
        e->hp = 0;
    else {
        e->step = fx_d((((e->id == eMANHAN) ? 5 : 9) - e->armcnt) * 0.5);
        int dx1 = 0, dy1 = -8, dx2 = 15, dy2 = 15;
        if (e->id == eMANHAN) {
            for (int i = 0; i < e->armcnt; i++) {
                switch (e->arm[i]) {
                case 0:
                    dy1 = -24;
                    break;
                case 1:
                    dy2 = 31;
                    break;
                case 2:
                    dx1 = -16;
                    break;
                case 3:
                    dx2 = 31;
                    break;
                }
            }
        } else {
            dx1 = -8, dy1 = -16, dx2 = 23, dy2 = 23;
            for (int i = 0; i < e->armcnt; i++) {
                switch (e->arm[i] & 3) {
                case 0:
                    dy1 = -32;
                    break;
                case 1:
                    dy2 = 39;
                    break;
                case 2:
                    dx1 = -24;
                    break;
                case 3:
                    dx2 = 39;
                    break;
                }
            }
        }
        en_variable_walk_8_7(e, 2, 16, spw_floater, dx1, dy1, dx2, dy2);
        for (int i = 0; i < e->armcnt; i++) {
            zfix dx = 0, dy = 0;
            if (e->id == eMANHAN) {
                switch (e->arm[i]) {
                case 0:
                    dy = FX(-16);
                    break;
                case 1:
                    dy = FX(16);
                    break;
                case 2:
                    dx = FX(-16);
                    break;
                case 3:
                    dx = FX(16);
                    break;
                }
            } else {
                switch (e->arm[i]) {
                case 0:
                    dy = FX(-24);
                    dx = FX(-8);
                    break;
                case 1:
                    dy = FX(24);
                    dx = FX(8);
                    break;
                case 2:
                    dx = FX(-24);
                    dy = FX(8);
                    break;
                case 3:
                    dx = FX(24);
                    dy = FX(-8);
                    break;
                case 4:
                    dy = FX(-24);
                    dx = FX(8);
                    break;
                case 5:
                    dy = FX(24);
                    dx = FX(-8);
                    break;
                case 6:
                    dx = FX(-24);
                    dy = FX(-8);
                    break;
                case 7:
                    dx = FX(24);
                    dy = FX(8);
                    break;
                }
            }
            gspr(index + i + 1)->x = e->x + dx;
            gspr(index + i + 1)->y = e->y + dy;
        }
    }
    return en_animate(e, index);
}

static void eManhandla_death_sfx(ZcSprite *e)
{
    if (list_idCount(&G.guys, e->id) < 2)                   // count self
        stop_sfx(SFX_VADER);
    sfx(SFX_GASP, pan(fx_toi(e->x)));
}

static int eManhandla_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)power; (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->dying)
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
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        break;
    default:
        sfx(SFX_EHIT, pan(fx_toi(e->x)));
    }
    return 1;
}

static void eManhandla_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = newtiles() ? (e->clk / (e->frate / 4)) : ((e->clk >= (e->frate >> 1)) ? 1 : 0);

    if (newtiles()) {
        if (e->id == eMANHAN) {
            switch (e->dir - 8) {           // directions get screwed up after 8.  *shrug*
            case UP:                        // u
                e->flip = 0;
                break;
            case L_UP:                      // d
                e->flip = 0;
                e->tile += 4;
                break;
            case L_DOWN:                    // l
                e->flip = 0;
                e->tile += 8;
                break;
            case LEFT:                      // r
                e->flip = 0;
                e->tile += 12;
                break;
            case R_DOWN:                    // ul
                e->flip = 0;
                e->tile += 20;
                break;
            case DOWN:                      // ur
                e->flip = 0;
                e->tile += 24;
                break;
            case R_UP:                      // dl
                e->flip = 0;
                e->tile += 28;
                break;
            case RIGHT:                     // dr
                e->flip = 0;
                e->tile += 32;
                break;
            }
            e->tile += f2;
            en_draw(e, b);
        } else {                            // manhandla 2, big body
            switch (e->dir - 8) {           // directions get screwed up after 8.  *shrug*
            case UP:                        // u
                e->flip = 0;
                break;
            case L_UP:                      // d
                e->flip = 0;
                e->tile += 8;
                break;
            case L_DOWN:                    // l
                e->flip = 0;
                e->tile += 40;
                break;
            case LEFT:                      // r
                e->flip = 0;
                e->tile += 48;
                break;
            case R_DOWN:                    // ul
                e->flip = 0;
                e->tile += 80;
                break;
            case DOWN:                      // ur
                e->flip = 0;
                e->tile += 88;
                break;
            case R_UP:                      // dl
                e->flip = 0;
                e->tile += 120;
                break;
            case RIGHT:                     // dr
                e->flip = 0;
                e->tile += 128;
                break;
            }
            e->tile += (f2 * 2);
            e->xofs -= FX(8);
            e->yofs -= FX(8);
            en_drawblock(e, b, 15);
            e->xofs += FX(8);
            e->yofs += FX(8);
        }
    } else {
        if (e->id == eMANHAN)
            en_draw(e, b);
        else {
            e->xofs -= FX(8);
            e->yofs -= FX(8);
            en_draw(e, b);
            e->xofs += FX(16);
            en_draw(e, b);
            e->yofs += FX(16);
            en_draw(e, b);
            e->xofs -= FX(16);
            en_draw(e, b);
            e->xofs += FX(8);
            e->yofs -= FX(8);
        }
    }
}

const EnClass ec_eManhandla = {
    .animate = eManhandla_animate,
    .death_sfx = eManhandla_death_sfx,
    .takehit = eManhandla_takehit,
    .draw = eManhandla_draw,
};

/* ── esManhandla: an arm (which one: through clk) ─────────────────────── */

void esManhandla_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SMANHANDLA;
    e->id = e->misc = e->clk;
    e->clk = 0;
    e->mainguy = e->count_enemy = false;
    e->dummy_bool[0] = false;
    e->frate = 16;
}

static bool esManhandla_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    if (--e->clk2 <= 0) {
        e->clk2 = (int)((unsigned)zc_rand() % 5 + 5);
        e->clk3 ^= 1;
    }
    if (!(zc_rand() & 127))
        addEwpn(fx_toi(e->x), fx_toi(e->y), ewFireball, 1, en_d(e)->wdp, 0);
    return en_animate(e, index);
}

static int esManhandla_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->dying || e->hclk > 0)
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
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        break;
    default:
        e->hp -= power;
        e->hclk = 33;
        sfx(SFX_EHIT, pan(fx_toi(e->x)));
        sfx(SFX_GASP, pan(fx_toi(e->x)));
    }
    return 1;
}

static void esManhandla_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    int f2 = newtiles() ? (e->clk / (e->frate / 4)) : ((e->clk >= (e->frate >> 1)) ? 1 : 0);
    if (newtiles()) {
        switch (e->misc & 3) {
        case UP:
            break;
        case DOWN:
            e->tile += 4;
            break;
        case LEFT:
            e->tile += 8;
            break;
        case RIGHT:
            e->tile += 12;
            break;
        }
        e->tile += f2;
    } else {
        switch (e->misc & 3) {
        case DOWN:
            e->flip = 2;
            /* fall through */
        case UP:
            e->tile = (e->clk3) ? 188 : 189;
            break;
        case RIGHT:
            e->flip = 1;
            /* fall through */
        case LEFT:
            e->tile = (e->clk3) ? 186 : 187;
            break;
        }
    }
    en_draw(e, b);
}

const EnClass ec_esManhandla = {
    .animate = esManhandla_animate,
    .takehit = esManhandla_takehit,
    .draw = esManhandla_draw,
};

/* ── eGleeok: the body (head count through clk) ───────────────────────── */

void eGleeok_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)x; (void)y;
    en_init(e, FX(120), FX(48), id, clk);   // : enemy((fix)120,(fix)48,Id,Clk)
    e->cls = EC_GLEEOK;
    e->flameclk = 0;
    e->misc = e->clk;                       // total head count
    e->clk3 = e->clk;                       // live head count
    e->clk = 0;
    e->clk2 = 60;                           // fire ball clock
    e->hp = (guysbuf[e->id].misc2) * (e->misc) * DAMAGE_MULTIPLIER + guysbuf[e->id].hp;
    e->cs = csBOSS;
    if (e->id >= eGLEEOK1F)
        loadpalset(csBOSS, pSprite(spGLEEOKF));
    else
        loadpalset(csBOSS, pSprite(spGLEEOK));
    e->hxofs = 4;
    e->hxsz = 8;
    cont_sfx(SFX_ROAR);
    e->fading = fade_blue_poof;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 5420;
        e->necktile = e->dummy_int[0] + 8;
        if (e->id >= eGLEEOK1F) {
            e->dummy_int[0] += 12;
            e->necktile += 20;
        }
    } else
        e->dummy_int[0] = e->tile;
}

static bool eGleeok_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);

    // fix for the "kill all enemies" item
    if (e->hp == -1000) {
        for (int i = 0; i < e->clk3; ++i) {
            ZcSprite *h = gspr(index + i + 1);
            h->hp = 1;                              // re-animate each head,
            h->misc = -1;                           // disconnect it,
            ev_animate(h, index + i + 1);           // let it animate one frame,
            h->hp = -1000;                          // and kill it for good
        }
        e->clk3 = 0;
        for (int i = 0; i < e->misc; i++)
            gspr(index + i + 1)->misc = -2;         // give the signal to disappear
    }

    for (int i = 0; i < e->clk3; i++) {
        ZcSprite *head = gspr(index + i + 1);
        head->dummy_int[1] = e->necktile;
        if (e->id >= eGLEEOK1F)
            head->dummy_bool[0] = true;
        if (head->hclk) {
            if (e->hclk == 0) {
                e->hp -= 1000 - head->hp;
                e->hclk = 33;
                sfx1(SFX_GASP);
                sfx(SFX_EHIT, pan(fx_toi(head->x)));
            }
            head->hp = 1000;
            head->hclk = 0;
        }
    }

    if (e->hp <= (guysbuf[e->id].misc2) * (e->clk3 - 1) * DAMAGE_MULTIPLIER) {
        gspr(index + e->clk3)->misc = -1;           // give signal to fly off
        e->hp = (guysbuf[e->id].misc2) * (--e->clk3) * DAMAGE_MULTIPLIER;
    }

    if (e->id < eGLEEOK1F) {
        if (++e->clk2 > 72 && !(zc_rand() & 3)) {
            int i = zc_rand() % e->misc;
            ZcSprite *head = gspr(index + i + 1);
            addEwpn(fx_toi(head->x), fx_toi(head->y), ewFireball, 1, en_d(e)->wdp, 0);
            e->clk2 = 0;
        }
    } else {
        if (++e->clk2 > 100 && !(zc_rand() & 3)) {
            ZcSprite *head = gspr(zc_rand() % e->misc + index + 1);
            head->timer = zc_rand() % 50 + 50;
            e->clk2 = 0;
        }
    }

    if (e->hp <= 0) {
        for (int i = 0; i < e->misc; i++)
            gspr(index + i + 1)->misc = -2;         // give the signal to disappear
        never_return(index);
    }
    return en_animate(e, index);
}

static int eGleeok_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)e; (void)wpnId; (void)power; (void)wpnx; (void)wpny; (void)wpnDir;
    return 0;
}

static void eGleeok_death_sfx(ZcSprite *e)
{
    if (list_idCount(&G.guys, e->id) < 2)                   // count self
        stop_sfx(SFX_ROAR);
    sfx(SFX_GASP, pan(fx_toi(e->x)));
}

static void eGleeok_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];

    if (e->dying) {
        en_draw(e, b);
        return;
    }

    int f = e->clk / 17;

    if (newtiles()) {
        // body
        e->xofs = FX(-8);
        e->yofs = FX(32);
        switch (f) {
        case 0:
            e->tile += 0;
            break;
        case 1:
            e->tile += 2;
            break;
        case 2:
            e->tile += 4;
            break;
        default:
            e->tile += 6;
            break;
        }
    } else {
        // body
        e->xofs = FX(-8);
        e->yofs = FX(32);
        switch (f) {
        case 0:
            e->tile += 0;
            break;
        case 2:
            e->tile += 4;
            break;
        default:
            e->tile += 2;
            break;
        }
    }
    en_drawblock(e, b, 15);
}

static void eGleeok_draw2(ZcSprite *e, const ZcBmp *b)
{
    // the neck stub
    e->tile = e->necktile;
    e->xofs = 0;
    e->yofs = FX(56);
    if (newtiles())
        e->tile += ((e->clk & 24) >> 3);
    else
        e->tile = 145;
    if (e->hp > 0 && !en_dont_draw(e)) {
        if ((tmpscr->flags3 & fINVISROOM) && !(current_item(itype_amulet)))
            spr_drawcloaked(e, b);
        else
            spr_draw(e, b);
    }
}

const EnClass ec_eGleeok = {
    .animate = eGleeok_animate,
    .takehit = eGleeok_takehit,
    .death_sfx = eGleeok_death_sfx,
    .draw = eGleeok_draw,
    .draw2 = eGleeok_draw2,
};

/* ── esGleeok: a head ─────────────────────────────────────────────────── */

void esGleeok_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SGLEEOK;
    e->dummy_bool[0] = false;
    e->timer = 0;
    e->hp = 1000;
    e->cs = csBOSS;
    e->step = FX(1);
    e->item_set = 0;
    e->x = FX(120);
    e->y = FX(70);
    e->hxofs = 4;
    e->hxsz = 8;
    e->yofs = FX(56);
    e->clk2 = e->clk;                       // how long to wait before moving first time
    e->clk = 0;
    e->mainguy = e->count_enemy = false;
    e->dir = zc_rand();
    e->clk3 = ((e->dir & 2) >> 1) + 2;      // left or right
    e->dir &= 1;                            // up or down
    for (int i = 0; i < 4; i++) {
        e->nx[i] = 124;
        e->ny[i] = i * 6 + 48;
    }
}

static bool esGleeok_animate(ZcSprite *e, int index)
{
    //  set up the head tiles
    e->headtile = G.nets + 5588;            // 5580, actually.  must adjust for direction later on
    if (e->dummy_bool[0])                   // if this is a flame gleeok
        e->headtile += 180;
    e->flyingheadtile = e->headtile + 60;

    //  set up the neck tiles
    if (newtiles())
        e->necktile = e->dummy_int[1] + ((e->clk & 24) >> 3);
    else
        e->necktile = 145;

    switch (e->misc) {
    case 0:                                 // live head
        //  set up the attached head tiles
        if (newtiles()) {
            e->tile = e->headtile;
            e->tile += ((e->clk & 24) >> 3);
        } else
            e->tile = 146;
        if (++e->clk2 >= 0 && !(e->clk2 & 3)) {
            if (e->y <= FX(56))
                e->dir = DOWN;
            if (e->y >= FX(80))
                e->dir = UP;
            if (e->y <= FX(58) && !(zc_rand() & 31))    // y jig
                e->dir ^= 1;
            spr_move(e, e->step);
            if (e->clk2 >= 4) {
                e->clk3 ^= 1;
                e->clk2 = -4;
            } else {
                if (e->x <= FX(96))
                    e->clk3 = RIGHT;
                if (e->x >= FX(144))
                    e->clk3 = LEFT;
                if (e->y <= FX(72) && !(zc_rand() & 15)) {
                    e->clk3 ^= 1;                           // x jig
                } else {
                    if (e->y <= FX(64) && !(zc_rand() & 31))
                        e->clk3 ^= 1;                       // x switch back
                    e->clk2 = -4;
                }
            }
            swap_int(&e->dir, &e->clk3);
            spr_move(e, e->step);
            swap_int(&e->dir, &e->clk3);

            for (int i = 1; i < 4; i++) {
                /* fix arithmetic: i * x is raw times i; the ints are made fixes;
                 * >> 2 shifts the raw value; the int nx rounds */
                zfix t = (zfix)(i * e->x) + FX((4 - i) * 120);
                e->nx[i] = fx_toi((t >> 2) + FX(zc_rand() % 3) + FX(3));
                t = (zfix)(i * e->y) + FX((4 - i) * 48);
                e->ny[i] = fx_toi((t >> 2) + FX(zc_rand() % 3));
            }
        }
        break;
    case 1:                                 // flying head
        if (e->clk >= 0)
            en_variable_walk_8(e, 2, 9, spw_floater);
        break;
    // the following are messages sent from the main guy...
    case -1:                                // got chopped off
        e->misc = 1;
        e->superman = 1;
        e->xofs = 0;
        e->hxofs = 0;
        e->hxsz = 16;
        e->cs = 8;
        e->clk = -24;
        e->clk2 = 40;
        e->dir = (zc_rand() & 7) + 8;
        e->step = fx_d(8.0 / 9.0);
        break;
    case -2:                                // the big guy is dead
        return true;
    }

    if (e->timer) {
        if (!(e->timer % 8)) {
            addEwpn(fx_toi(e->x), fx_toi(e->y + FX(4)), ewFlame, 0, 4 * DAMAGE_MULTIPLIER, 255);
            sfx(SFX_FIRE, pan(fx_toi(e->x)));

            int i = list_count(&G.Ewpns) - 1;
            ZcSprite *ew = list_spr(&G.Ewpns, i);
            if (Q->weapons[ewFLAME].frames > 1 && ew)
                ew->aframe = zc_rand() % Q->weapons[ewFLAME].frames;
            for (int j = list_count(&G.Ewpns) - 1; j > 0; j--)
                list_swap(&G.Ewpns, j, j - 1);
        }
        --e->timer;
    }

    return en_animate(e, index);
}

static int esGleeok_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wArrow:
    case wMagic:
    case wRefMagic:
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        return 1;
    case wWand:
    case wBeam:
    case wHammer:
    case wSword:
        e->hp -= power;
        e->hclk = 33;
        return 2;                           // force it to wait a frame before checking sword attacks again
    }
    return 0;
}

static void esGleeok_draw(ZcSprite *e, const ZcBmp *b)
{
    switch (e->misc) {
    case 0:                                 // neck
        if (!en_dont_draw(e)) {
            for (int i = 1; i < 4; i++) {   // draw the neck
                if (newtiles()) {
                    if ((tmpscr->flags3 & fINVISROOM) && !(current_item(itype_amulet)))
                        overtilecloaked16(b, e->necktile + (i * 40), e->nx[i] - 4, e->ny[i] + 56, 0);
                    else
                        overtile16(b, e->necktile + (i * 40), e->nx[i] - 4, e->ny[i] + 56, e->cs, 0);
                } else {
                    if ((tmpscr->flags3 & fINVISROOM) && !(current_item(itype_amulet)))
                        overtilecloaked16(b, e->necktile, e->nx[i] - 4, e->ny[i] + 56, 0);
                    else
                        overtile16(b, e->necktile, e->nx[i] - 4, e->ny[i] + 56, e->cs, 0);
                }
            }
        }
        break;

    case 1:                                 // flying head
        if (newtiles()) {
            e->tile = e->flyingheadtile;
            e->tile += ((e->clk & 24) >> 3);
            break;
        } else {
            e->tile = (e->clk & 1) ? 147 : 148;
            break;
        }
    }
}

static void esGleeok_draw2(ZcSprite *e, const ZcBmp *b)
{
    en_draw(e, b);
}

const EnClass ec_esGleeok = {
    .animate = esGleeok_animate,
    .takehit = esGleeok_takehit,
    .draw = esGleeok_draw,
    .draw2 = esGleeok_draw2,
};

/* ── Patra: the direction a ring segment faces, by its angle from the
 * centre; and which way the eye looks, by Link's ───────────────────────── */

static int patra_segdir(double ddir)
{
    if ((ddir <= (((-5) * PI) / 8)) && (ddir > (((-7) * PI) / 8)))
        return L_DOWN;
    else if ((ddir <= (((-3) * PI) / 8)) && (ddir > (((-5) * PI) / 8)))
        return LEFT;
    else if ((ddir <= (((-1) * PI) / 8)) && (ddir > (((-3) * PI) / 8)))
        return L_UP;
    else if ((ddir <= (((1) * PI) / 8)) && (ddir > (((-1) * PI) / 8)))
        return UP;
    else if ((ddir <= (((3) * PI) / 8)) && (ddir > (((1) * PI) / 8)))
        return R_UP;
    else if ((ddir <= (((5) * PI) / 8)) && (ddir > (((3) * PI) / 8)))
        return RIGHT;
    else if ((ddir <= (((7) * PI) / 8)) && (ddir > (((5) * PI) / 8)))
        return R_DOWN;
    else
        return DOWN;
}

static int patra_lookat(double ddir)
{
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

/* ── ePatra ───────────────────────────────────────────────────────────── */

void ePatra_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)x; (void)y;
    en_init(e, FX(128), FX(48), id, clk);   // : enemy((fix)128,(fix)48,Id,Clk)
    e->cls = EC_PATRA;
    e->adjusted = false;
    e->dir = (zc_rand() & 7) + 8;
    e->step = fx_d(0.25);
    cont_sfx(SFX_VADER);
    e->flycnt = 8;
    e->flycnt2 = 0;
    if ((e->id == ePATRAL2) || (e->id == ePATRAL3)) {
        e->flycnt2 = 8;
        e->hp = 22 * DAMAGE_MULTIPLIER;
    }
    e->loopcnt = 0;
    if (newtiles()) {
        e->dummy_int[0] = G.nets + 3440;
        switch (e->id) {
        case ePATRA1:
            break;
        case ePATRA2:
            e->dummy_int[0] += 80;
            break;
        case ePATRAL2:
            e->dummy_int[0] += 160;
            break;
        case ePATRAL3:
            e->dummy_int[0] += 360;
            break;
        }
    } else
        e->dummy_int[0] = e->tile;
}

static bool ePatra_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);
    en_variable_walk_8(e, 3, 8, spw_floater);
    if (++e->clk2 > 84) {
        e->clk2 = 0;
        if (e->loopcnt)
            --e->loopcnt;
        else {
            if (e->id == ePATRA1 || e->id == ePATRAL2 || e->id == ePATRAL3) {
                if ((e->misc % 6) == 0)
                    e->loopcnt = 3;
            } else {
                if ((e->misc & 7) == 0)
                    e->loopcnt = 4;
            }
        }
        ++e->misc;
    }
    double size = 1;
    for (int i = index + 1; i < index + e->flycnt + 1; i++) {
        // outside ring
        ZcSprite *s = gspr(i);
        if (!e->adjusted) {
            if (newtiles()) {
                switch (e->id) {
                case ePATRA1:
                    s->dummy_int[0] = e->dummy_int[0] + 40;
                    break;
                case ePATRA2:
                    s->dummy_int[0] = e->dummy_int[0] + 40;
                    break;
                case ePATRAL2:
                    s->dummy_int[0] = e->dummy_int[0] + 160;
                    break;
                case ePATRAL3:
                    s->dummy_int[0] = e->dummy_int[0] + 160;
                    break;
                }
            } else
                s->dummy_int[0] = e->dummy_int[0] + 1;
            if (e->id == ePATRAL2 || e->id == ePATRAL3)
                s->hp = 9 * DAMAGE_MULTIPLIER;
            else
                s->hp = 6 * DAMAGE_MULTIPLIER;
        }
        if (s->hp <= 0) {
            for (int j = i; j < index + e->flycnt + e->flycnt2; j++)
                list_swap(&G.guys, j, j + 1);
            --e->flycnt;
        } else {
            int pos = s->misc;
            double a = (e->clk2 - pos * 10.5) * PI / 42;

            if (e->id == ePATRA1 || e->id == ePATRAL2 || e->id == ePATRAL3) {
                if (e->loopcnt > 0) {
                    s->x = fx_d(zc_cos(a + PI / 2) * 56 * size - zc_sin(pos * PI / 4) * 28 * size);
                    s->y = fx_d(-zc_sin(a + PI / 2) * 56 * size + zc_cos(pos * PI / 4) * 28 * size);
                } else {
                    s->x = fx_d(zc_cos(a + PI / 2) * 28 * size);
                    s->y = fx_d(-zc_sin(a + PI / 2) * 28 * size);
                }
                e->temp_x = fx_tod(s->x);
                e->temp_y = fx_tod(s->y);
            } else {
                e->circle_x = zc_cos(a + PI / 2) * 42;
                e->circle_y = -zc_sin(a + PI / 2) * 42;

                if (e->loopcnt > 0) {
                    s->x = fx_d(zc_cos(a + PI / 2) * 42);
                    s->y = fx_d((-zc_sin(a + PI / 2) - zc_cos(pos * PI / 4)) * 21);
                } else {
                    s->x = fx_d(e->circle_x);
                    s->y = fx_d(e->circle_y);
                }
                e->temp_x = e->circle_x;
                e->temp_y = e->circle_y;
            }
            double ddir = zc_atan2(e->temp_y, e->temp_x);
            s->dir = patra_segdir(ddir);
            s->x += e->x;
            s->y += e->y;
        }
    }

    size = .5;

    if ((e->id == ePATRAL2) || (e->id == ePATRAL3)) {
        if (e->id == ePATRAL2) {
            if (!(zc_rand() & 127))
                addEwpn(fx_toi(e->x), fx_toi(e->y), ewFireball, 1, en_d(e)->wdp, 0);
        }
        for (int i = index + e->flycnt + 1; i < index + e->flycnt + e->flycnt2 + 1; i++) {   // inner ring
            ZcSprite *s = gspr(i);
            if (!e->adjusted) {
                s->hp = 12 * DAMAGE_MULTIPLIER;
                if (newtiles()) {
                    switch (e->id) {
                    case ePATRAL2:
                        s->dummy_int[0] = e->dummy_int[0] + 120;
                        break;
                    case ePATRAL3:
                        s->dummy_int[0] = e->dummy_int[0] + 40;
                        break;
                    }
                } else
                    s->dummy_int[0] = e->dummy_int[0] + 1;
            }
            if (e->flycnt > 0)
                s->superman = true;
            else
                s->superman = false;
            if (s->hp <= 0) {
                for (int j = i; j < index + e->flycnt + e->flycnt2; j++)
                    list_swap(&G.guys, j, j + 1);
                --e->flycnt2;
            } else {
                if (e->id == ePATRAL3) {
                    if (!(zc_rand() & 127))
                        addEwpn(fx_toi(s->x), fx_toi(s->y), ewFireball, 1, en_d(e)->wdp, 0);
                }
                int pos = s->misc;
                double a = ((e->clk2 - pos * 10.5) * PI / (42));

                if (e->loopcnt > 0) {
                    s->x = fx_d(zc_cos(a + PI / 2) * 56 * size - zc_sin(pos * PI / 4) * 28 * size);
                    s->y = fx_d(-zc_sin(a + PI / 2) * 56 * size + zc_cos(pos * PI / 4) * 28 * size);
                } else {
                    s->x = fx_d(zc_cos(a + PI / 2) * 28 * size);
                    s->y = fx_d(-zc_sin(a + PI / 2) * 28 * size);
                }

                e->temp_x = fx_tod(s->x);
                e->temp_y = fx_tod(s->y);

                double ddir = zc_atan2(e->temp_y, e->temp_x);
                s->dir = patra_segdir(ddir);
                s->x += e->x;
                s->y = e->y - s->y;
            }
        }
    }
    e->adjusted = true;
    return en_animate(e, index);
}

static void ePatra_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (newtiles()) {
        double ddir = zc_atan2(fx_tod(e->y - G.link.y), fx_tod(G.link.x - e->x));
        e->lookat = patra_lookat(ddir);
        switch (e->lookat) {                // directions get screwed up after 8.  *shrug*
        case UP:                            // u
            e->flip = 0;
            break;
        case DOWN:                          // d
            e->flip = 0;
            e->tile += 4;
            break;
        case LEFT:                          // l
            e->flip = 0;
            e->tile += 8;
            break;
        case RIGHT:                         // r
            e->flip = 0;
            e->tile += 12;
            break;
        case L_UP:                          // ul
            e->flip = 0;
            e->tile += 20;
            break;
        case R_UP:                          // ur
            e->flip = 0;
            e->tile += 24;
            break;
        case L_DOWN:                        // dl
            e->flip = 0;
            e->tile += 28;
            break;
        case R_DOWN:                        // dr
            e->flip = 0;
            e->tile += 32;
            break;
        }
        e->tile += ((e->clk & 3));
    } else
        e->flip = (e->clk & 2) >> 1;
    en_draw(e, b);
}

static int ePatra_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wArrow:
    case wMagic:
    case wRefMagic:
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        return 1;
    case wWand:
    case wBeam:
    case wHammer:
    case wSword:
        if (e->flycnt || e->flycnt2)
            return 0;
        e->hp -= power;
        e->hclk = 33;
        sfx(SFX_EHIT, pan(fx_toi(e->x)));
        sfx(SFX_GASP, pan(fx_toi(e->x)));
        return 1;
    }
    return 0;
}

static void ePatra_death_sfx(ZcSprite *e)
{
    if (list_idCount(&G.guys, e->id) < 2)                   // count self
        stop_sfx(SFX_VADER);
    sfx(SFX_GASP, pan(fx_toi(e->x)));
}

const EnClass ec_ePatra = {
    .animate = ePatra_animate,
    .draw = ePatra_draw,
    .takehit = ePatra_takehit,
    .death_sfx = ePatra_death_sfx,
};

/* ── esPatra: a ring segment (its position through clk) ───────────────── */

void esPatra_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SPATRA;
    e->cs = 8;
    e->item_set = 0;
    e->misc = e->clk;
    e->clk = -((e->misc * 21) >> 1) - 1;
    e->yofs = FX(56);
    e->hyofs = 2;
    e->hxsz = e->hysz = 12;
    e->hxofs = 1000;
    e->mainguy = e->count_enemy = false;
    e->dummy_int[0] = 0;
}

static bool esPatra_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    e->hxofs = 4;
    return en_animate(e, index);
}

static int esPatra_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wArrow:
    case wMagic:
    case wRefMagic:
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        return 1;
    case wWand:
    case wBeam:
    case wHammer:
    case wSword:
        e->hp -= power;
        e->hclk = 33;
        sfx(SFX_EHIT, pan(fx_toi(e->x)));
        return 1;
    }
    return 0;
}

static void esPatra_draw(ZcSprite *e, const ZcBmp *b)
{
    if (newtiles()) {
        e->tile = e->dummy_int[0] + (e->clk & 3);
        switch (e->dir) {                   // directions get screwed up after 8.  *shrug*
        case UP:                            // u
            e->flip = 0;
            break;
        case DOWN:                          // d
            e->flip = 0;
            e->tile += 4;
            break;
        case LEFT:                          // l
            e->flip = 0;
            e->tile += 8;
            break;
        case RIGHT:                         // r
            e->flip = 0;
            e->tile += 12;
            break;
        case L_UP:                          // ul
            e->flip = 0;
            e->tile += 20;
            break;
        case R_UP:                          // ur
            e->flip = 0;
            e->tile += 24;
            break;
        case L_DOWN:                        // dl
            e->flip = 0;
            e->tile += 28;
            break;
        case R_DOWN:                        // dr
            e->flip = 0;
            e->tile += 32;
            break;
        }
    } else
        e->tile = e->dummy_int[0] + ((e->clk & 2) >> 1);
    if (e->clk >= 0)
        en_draw(e, b);
}

const EnClass ec_esPatra = {
    .animate = esPatra_animate,
    .takehit = esPatra_takehit,
    .draw = esPatra_draw,
};

/* ── ePatraBS: BS Zelda's Patra ───────────────────────────────────────── */

void ePatraBS_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    (void)x; (void)y;
    en_init(e, FX(128), FX(48), id, clk);   // : enemy((fix)128,(fix)48,Id,Clk)
    e->cls = EC_PATRABS;
    e->adjusted = false;
    e->dir = (zc_rand() & 7) + 8;
    e->step = fx_d(0.25);
    cont_sfx(SFX_VADER);
    e->flycnt = 6;
    e->flycnt2 = 0;
    e->loopcnt = 0;
    e->hxsz = 32;
    loadpalset(csBOSS, pSprite(spDIG));
    e->cs = csBOSS;
    if (newtiles())
        e->dummy_int[0] = G.nets + 4480;
    else
        e->dummy_int[0] = e->tile;
}

static bool ePatraBS_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, index);
    en_variable_walk_8(e, 3, 8, spw_floater);
    if (++e->clk2 > 90) {
        e->clk2 = 0;

        if (e->loopcnt)
            --e->loopcnt;
        else {
            if ((e->misc & 7) == 0)
                e->loopcnt = 4;
        }
        ++e->misc;
    }
    for (int i = index + 1; i < index + e->flycnt + 1; i++) {
        ZcSprite *s = gspr(i);
        if (!e->adjusted) {
            s->hp = 6 * DAMAGE_MULTIPLIER;
            if (newtiles())
                s->dummy_int[0] = e->dummy_int[0] + 160;
            else
                s->dummy_int[0] = e->dummy_int[0] + 1;
        }
        if (s->hp <= 0) {
            for (int j = i; j < index + e->flycnt + e->flycnt2; j++)
                list_swap(&G.guys, j, j + 1);
            --e->flycnt;
        } else {
            int pos = s->misc;
            double a = (e->clk2 - pos * 15) * PI / 45;
            e->temp_x = zc_cos(a + PI / 2) * 45;
            e->temp_y = -zc_sin(a + PI / 2) * 45;

            if (e->loopcnt > 0) {
                s->x = fx_d(zc_cos(a + PI / 2) * 45);
                s->y = fx_d((-zc_sin(a + PI / 2) - zc_cos(pos * PI / 3)) * 22.5);
            } else {
                s->x = fx_d(e->temp_x);
                s->y = fx_d(e->temp_y);
            }
            double ddir = zc_atan2(e->temp_y, e->temp_x);
            s->dir = patra_segdir(ddir);
            s->x += e->x;
            s->y += e->y;
        }
    }

    e->adjusted = true;
    return en_animate(e, index);
}

static void ePatraBS_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (newtiles()) {
        double ddir = zc_atan2(fx_tod(e->y - G.link.y), fx_tod(G.link.x - e->x));
        e->lookat = patra_lookat(ddir);
        switch (e->lookat) {                // directions get screwed up after 8.  *shrug*
        case UP:                            // u
            e->flip = 0;
            break;
        case DOWN:                          // d
            e->flip = 0;
            e->tile += 8;
            break;
        case LEFT:                          // l
            e->flip = 0;
            e->tile += 40;
            break;
        case RIGHT:                         // r
            e->flip = 0;
            e->tile += 48;
            break;
        case L_UP:                          // ul
            e->flip = 0;
            e->tile += 80;
            break;
        case R_UP:                          // ur
            e->flip = 0;
            e->tile += 88;
            break;
        case L_DOWN:                        // dl
            e->flip = 0;
            e->tile += 120;
            break;
        case R_DOWN:                        // dr
            e->flip = 0;
            e->tile += 128;
            break;
        }
        e->tile += (2 * (e->clk & 3));
        e->xofs -= FX(8);
        e->yofs -= FX(8);
        en_drawblock(e, b, 15);
        e->xofs += FX(8);
        e->yofs += FX(8);
    } else {
        e->flip = (e->clk & 1);
        e->xofs -= FX(8);
        e->yofs -= FX(8);
        en_draw(e, b);
        e->xofs += FX(16);
        en_draw(e, b);
        e->yofs += FX(16);
        en_draw(e, b);
        e->xofs -= FX(16);
        en_draw(e, b);
        e->xofs += FX(8);
        e->yofs -= FX(8);
    }
}

static int ePatraBS_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wArrow:
    case wMagic:
    case wRefMagic:
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        return 1;
    case wWand:
    case wBeam:
    case wHammer:
    case wSword:
        if (e->flycnt || e->flycnt2)
            return 0;
        e->hp -= power;
        e->hclk = 33;
        sfx(SFX_EHIT, pan(fx_toi(e->x)));
        sfx(SFX_GASP, pan(fx_toi(e->x)));
        return 1;
    }
    return 0;
}

static void ePatraBS_death_sfx(ZcSprite *e)
{
    if (list_idCount(&G.guys, e->id) < 2)                   // count self
        stop_sfx(SFX_VADER);
    sfx(SFX_GASP, pan(fx_toi(e->x)));
}

const EnClass ec_ePatraBS = {
    .animate = ePatraBS_animate,
    .draw = ePatraBS_draw,
    .takehit = ePatraBS_takehit,
    .death_sfx = ePatraBS_death_sfx,
};

/* ── esPatraBS: a ring segment (its position through clk) ─────────────── */

void esPatraBS_init(ZcSprite *e, zfix x, zfix y, int id, int clk)
{
    en_init(e, x, y, id, clk);
    e->cls = EC_SPATRABS;
    e->cs = csBOSS;
    e->item_set = 0;
    e->misc = e->clk;
    e->clk = -((e->misc * 21) >> 1) - 1;
    e->yofs = FX(56);
    e->hyofs = 2;
    e->hxsz = e->hysz = 16;
    e->hxofs = 1000;
    e->mainguy = e->count_enemy = false;
}

static bool esPatraBS_animate(ZcSprite *e, int index)
{
    if (e->dying)
        return ev_Dead(e, -1);
    e->hxofs = 4;
    return en_animate(e, index);
}

static int esPatraBS_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir)
{
    (void)wpnx; (void)wpny; (void)wpnDir;
    if (e->clk < 0 || e->hclk > 0 || e->superman)
        return 0;
    switch (wpnId) {
    case wPhantom:
        return 0;
    case wArrow:
    case wMagic:
    case wRefMagic:
    case wHookshot:
    case wBrang:
        sfx(SFX_CHINK, pan(fx_toi(e->x)));
        return 1;
    case wWand:
    case wBeam:
    case wHammer:
    case wSword:
        e->hp -= power;
        e->hclk = 33;
        sfx(SFX_EHIT, pan(fx_toi(e->x)));
        return 1;
    }
    return 0;
}

static void esPatraBS_draw(ZcSprite *e, const ZcBmp *b)
{
    e->tile = e->dummy_int[0];
    if (newtiles()) {
        switch (e->dir) {                   // directions get screwed up after 8.  *shrug*
        case UP:                            // u
            e->flip = 0;
            break;
        case DOWN:                          // d
            e->flip = 0;
            e->tile += 4;
            break;
        case LEFT:                          // l
            e->flip = 0;
            e->tile += 8;
            break;
        case RIGHT:                         // r
            e->flip = 0;
            e->tile += 12;
            break;
        case L_UP:                          // ul
            e->flip = 0;
            e->tile += 20;
            break;
        case R_UP:                          // ur
            e->flip = 0;
            e->tile += 24;
            break;
        case L_DOWN:                        // dl
            e->flip = 0;
            e->tile += 28;
            break;
        case R_DOWN:                        // dr
            e->flip = 0;
            e->tile += 32;
            break;
        }
        e->tile += ((e->clk & 6) >> 1);
    } else
        e->tile += (e->clk & 4) ? 1 : 0;
    if (e->clk >= 0)
        en_draw(e, b);
}

const EnClass ec_esPatraBS = {
    .animate = esPatraBS_animate,
    .takehit = esPatraBS_takehit,
    .draw = esPatraBS_draw,
};
