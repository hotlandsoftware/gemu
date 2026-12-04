#pragma once
/*
 * Zelda Classic 2.10's sprites, in C: enemies (guys.cpp), Link's and the
 * enemies' weapons (weapons.cpp), items (items.cpp), decorations
 * (decorations.cpp), as zc210_int.h's game state keeps them.
 *
 * How the C++ became C:
 *
 *  - fix (Allegro's 16.16 fixed point) is zfix, a plain int32_t, with the
 *    operators spelled out below.  The C++ conversions are easy to miss:
 *    int(f) and an int parameter given a fix ROUND (fx_toi), fix(i) and
 *    f = i shift (FX), fix(d) and f = d round (fx_d); f + i, f - i, f < i,
 *    f == i ... make i a fix first (FX(i)); f * i and f / i are the raw
 *    value times or over i; f * d, f + d, f < d ... make d a fix with fx_d;
 *    f * f is fx_mul, f / f fx_div; double(f) is fx_tod.
 *
 *  - A sprite of any kind is a ZcSprite: every class's fields are in it
 *    (ZC's own names; a class uses the ones it has).  They live in a pool,
 *    G.spr, so a pointer to one stays good for as long as it's in a list
 *    (as ZC's did).  The lists (guys, items, Lwpns ...) are ZcLists in G.
 *    `guys.add(new eFoo(x, y, id, clk))` is
 *        ZcSprite *e = spr_new(); eFoo_init(e, x, y, id, clk); list_add(&G.guys, e);
 *    (spr_new never fails: when the pool is full list_add refuses it, as
 *    ZC's lists refused their 256th.)
 *
 *  - Virtual methods go through the ev_* (enemies) and sp_* (any sprite)
 *    dispatchers, which pick by kind and class; a call to a base method by
 *    name (enemy::draw(dest) in a class's draw) calls the en_* function.
 *    An enemy class is an EnClass: its overrides (NULL: the base's).
 *
 *  - Overloads get suffixes: see the prototypes.
 *
 *  - BITMAP *dest is const ZcBmp *b; the sprites draw on fb_bmp (the
 *    playfield is y 56 on, which yofs 56 already allows for).
 */
#include <stdbool.h>
#include <stdint.h>
#include <math.h>

typedef struct ZcBmp ZcBmp;      /* zc210_int.h's */

/* ── Allegro's fix ────────────────────────────────────────────────────────── */

typedef int32_t zfix;

#define FX(i) ((zfix)((uint32_t)(int32_t)(i) << 16))     /* itofix */

static inline int fx_floor(zfix x) { return x >> 16; }
static inline int fx_toi(zfix x) { return (x >> 16) + ((x & 0x8000) >> 15); }   /* fixtoi */
static inline double fx_tod(zfix x) { return (double)x / 65536.0; }
static inline zfix fx_d(double d)                                              /* ftofix */
{
    if (d > 32767.0)
        return 0x7FFFFFFF;
    if (d < -32767.0)
        return -0x7FFFFFFF;
    return (zfix)(d * 65536.0 + (d < 0 ? -0.5 : 0.5));
}
static inline zfix fx_mul(zfix x, zfix y)
{
    long long r = (long long)x * y;
    if (r > 0x7FFFFFFF0000LL)
        return 0x7FFFFFFF;
    if (r < -0x7FFFFFFF0000LL)
        return (zfix)0x80000000;
    return (zfix)(r >> 16);
}
static inline zfix fx_div(zfix x, zfix y)
{
    if (y == 0)
        return x < 0 ? -0x7FFFFFFF : 0x7FFFFFFF;
    return fx_d(fx_tod(x) / fx_tod(y));
}

/* ── The sprites ────────────────────────────────────────────────────────── */

#define SLMAX       255             /* a list's most */
#define ZC_SPRITES  1024            /* the pool */

enum { SK_NONE, SK_ENEMY, SK_WEAPON, SK_ITEM, SK_DECORATION, SK_BLOCK, SK_SPRITE };

/* The enemy classes (guys.h), in its order */
enum {
    EC_GUY, EC_FIRE, EC_ARMOS, EC_GHINI, EC_TEKTITE, EC_ITEMFAIRY, EC_PEAHAT, EC_LEEVER,
    EC_GEL, EC_ZOL, EC_GELTRIB, EC_ZOLTRIB, EC_WALLM, EC_TRAP, EC_TRAP2, EC_ROCK, EC_FBALL,
    EC_TRIGGER, EC_NPC, EC_ZORA, EC_STALFOS, EC_GIBDO, EC_BUBBLE, EC_ROPE, EC_KEESE,
    EC_VIRE, EC_KEESETRIB, EC_VIRETRIB, EC_POLSVOICE, EC_LIKELIKE, EC_SHOOTER, EC_OCTOROK,
    EC_MOBLIN, EC_LYNEL, EC_GORIYA, EC_DARKNUT, EC_WIZZROBE, EC_DODONGO, EC_DODONGO2,
    EC_AQUAMENTUS, EC_GOHMA, EC_LILDIG, EC_BIGDIG, EC_GANON, EC_MOLDORM, EC_SMOLDORM,
    EC_LANMOLA, EC_SLANMOLA, EC_MANHANDLA, EC_SMANHANDLA, EC_GLEEOK, EC_SGLEEOK, EC_PATRA,
    EC_SPATRA, EC_PATRABS, EC_SPATRABS, EC_MAX
};

/* The decoration classes (decorations.h) */
enum { DC_BUSHLEAVES, DC_FLOWERCLIPPINGS, DC_GRASSCLIPPINGS, DC_HAMMERSMACK, DC_TALLGRASS,
       DC_RIPPLES, DC_NAYRUSLOVESHIELD, DC_MAX };

typedef struct ZcSprite {
    uint8_t used, kind, cls;
    uint8_t owner;              /* Lwpns: the player whose (netplay; 0 alone) */

    /* sprite */
    zfix    x, y;
    int32_t tile, shadowtile, cs, flip, clk, misc;
    zfix    xofs, yofs;
    int32_t hxofs, hyofs, hxsz, hysz;
    int32_t id, dir;
    bool    angular, canfreeze;
    uint8_t pad2_[2];
    double  angle;
    int32_t lasthit, lasthitclk;
    int32_t dummy_int[10];
    bool    dummy_bool[10];
    uint8_t pad3_[2];
    int32_t drawstyle;          /* 0 normal, 1 translucent, 2 cloaked */

    /* enemy (d is guysbuf + did: en_d(e); did is id & 255 when made, as
     * ZC's d is set once, and some change id after) */
    int32_t did;
    int32_t clk2, clk3, stunclk, hclk, sclk, timer;
    int32_t hp, fading, superman, frate;
    uint8_t movestatus, item_set, grumble, foobyte;
    bool    mainguy, leader, itemguy, count_enemy, dying, scored;
    uint8_t pad4_[2];
    zfix    step;               /* (weapons' too) */

    /* the enemy classes' own (each uses its own few) */
    int32_t ox, oy, c, clk2start, cstart, moving_superman, clk4, fclk, previous_dir, fbx;
    int32_t Stunclk, segcnt, crate, armcnt, flameclk, flamehead, necktile, headtile,
            flyingheadtile, flycnt, flycnt2, loopcnt, lookat;
    int32_t nx[4], ny[4];
    int8_t  arm[8];
    bool    fromstatue, temprule, haslink, doubleshot, charging, noshield, fired, firing,
            adjusted;
    uint8_t pad5_[3];
    zfix    fy, shadowdistance;
    double  circle_x, circle_y, temp_x, temp_y;

    /* weapon (clk2, step: the enemy's) */
    int32_t power, type, dead, misc2, ignorecombo, dragging;
    bool    bounce, ignoreLink;
    uint8_t pad6_[2];
    int32_t flash, wid, aframe, csclk;     /* (flash, aframe: the item's too) */

    /* item (clk2, flash, aframe: as above) */
    int32_t pickup, aclk;
    bool    twohand, anim;
    uint8_t pad7_[2];

    /* the moving block (decorations use ox, oy) */
    int32_t bcombo, oldflag, endx, endy, undercset;
    bool    trigger;
    uint8_t pad8_[3];
} ZcSprite;

typedef struct {
    int32_t  count;
    uint16_t s[SLMAX];          /* pool indices */
    uint16_t pad_;
} ZcList;

/* ── Sprites, and lists of them (zc210_spr.c) ──────────────────────────── */

ZcSprite *spr_new(void);                  /* zeroed, as sprite() makes one */
void spr_init(ZcSprite *s, zfix x, zfix y, int tile, int cs, int flip, int clk, int yofs);
void spr_free(ZcSprite *s);

ZcSprite *list_spr(const ZcList *l, int i);                 /* NULL out of range */
bool list_add(ZcList *l, ZcSprite *s);                      /* false: full, s freed */
/* netplay, several Links on the screen: animate each by the Link nearest
 * it (enemies, their weapons); a player's weapons only (owner -1: those
 * whose player isn't here) */
void list_animate_near(ZcList *l);
void list_animate_owned(ZcList *l, int owner);
bool list_remove(ZcList *l, ZcSprite *s);                   /* out, not freed */
bool list_del(ZcList *l, int i);                            /* out and freed */
void list_clear(ZcList *l);
bool list_swap(ZcList *l, int a, int b);
zfix list_getX(const ZcList *l, int j);                     /* 1000000 out of range */
zfix list_getY(const ZcList *l, int j);
int  list_getID(const ZcList *l, int j);                    /* -1 */
int  list_getMisc(const ZcList *l, int j);
void list_draw(const ZcList *l, const ZcBmp *b, bool lowfirst);
void list_drawshadow(const ZcList *l, const ZcBmp *b, bool translucent, bool lowfirst);
void list_draw2(const ZcList *l, const ZcBmp *b, bool lowfirst);
void list_drawcloaked2(const ZcList *l, const ZcBmp *b, bool lowfirst);
void list_animate(ZcList *l);
void list_check_conveyor(ZcList *l);
int  list_hit(const ZcList *l, ZcSprite *s);
int  list_hit_rect(const ZcList *l, int x, int y, int xsize, int ysize);
int  list_idCount_m(const ZcList *l, int id, int mask);
int  list_idFirst_m(const ZcList *l, int id, int mask);
int  list_idLast_m(const ZcList *l, int id, int mask);
static inline int list_idCount(const ZcList *l, int id) { return list_idCount_m(l, id, 0xFFFF); }
static inline int list_idFirst(const ZcList *l, int id) { return list_idFirst_m(l, id, 0xFFFF); }
static inline int list_idLast(const ZcList *l, int id) { return list_idLast_m(l, id, 0xFFFF); }
static inline int list_count(const ZcList *l) { return l->count; }

/* sprite's own methods (the base class's) */
int  spr_real_x(const ZcSprite *s, zfix fx);
int  spr_real_y(const ZcSprite *s, zfix fy);
bool spr_hit(const ZcSprite *s, const ZcSprite *o);
bool spr_hit_rect(const ZcSprite *s, int tx, int ty, int txsz, int tysz);
int  spr_hitdir(const ZcSprite *s, int tx, int ty, int txsz, int tysz, int dir);
void spr_move_xy(ZcSprite *s, zfix dx, zfix dy);
void spr_move(ZcSprite *s, zfix step);
void spr_draw(ZcSprite *s, const ZcBmp *b);
void spr_draw8(ZcSprite *s, const ZcBmp *b);
void spr_drawcloaked(ZcSprite *s, const ZcBmp *b);
void spr_drawshadow(ZcSprite *s, const ZcBmp *b, bool translucent);
void spr_check_conveyor(ZcSprite *s);

/* virtual methods, for any sprite: by its kind (and class) */
bool sp_animate(ZcSprite *s, int index);
void sp_draw(ZcSprite *s, const ZcBmp *b);
void sp_drawshadow(ZcSprite *s, const ZcBmp *b, bool translucent);
void sp_draw2(ZcSprite *s, const ZcBmp *b);
void sp_drawcloaked2(ZcSprite *s, const ZcBmp *b);
bool sp_hit(ZcSprite *s, ZcSprite *o);                       /* s->hit(o) */
bool sp_hit_rect(ZcSprite *s, int tx, int ty, int txsz, int tysz);
void sp_move_xy(ZcSprite *s, zfix dx, zfix dy);
void sp_move(ZcSprite *s, zfix step);
void sp_check_conveyor(ZcSprite *s);

/* the moving block (mblock2, G.mblock2) */
void mblock_push(ZcSprite *m, zfix bx, zfix by, int d, int f);
bool mblock_animate(ZcSprite *m);
void mblock_draw(ZcSprite *m, const ZcBmp *b);

/* ── Enemies ────────────────────────────────────────────────────────────── */

/* A class's overrides of enemy's virtual methods (NULL: enemy's own) */
typedef struct {
    bool (*animate)(ZcSprite *e, int index);
    void (*draw)(ZcSprite *e, const ZcBmp *b);
    void (*drawshadow)(ZcSprite *e, const ZcBmp *b, bool translucent);
    void (*draw2)(ZcSprite *e, const ZcBmp *b);
    void (*drawcloaked2)(ZcSprite *e, const ZcBmp *b);
    void (*death_sfx)(ZcSprite *e);
    void (*move_xy)(ZcSprite *e, zfix dx, zfix dy);
    void (*move)(ZcSprite *e, zfix s);
    void (*kickbucket)(ZcSprite *e);
    int  (*takehit)(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir);
    bool (*Dead)(ZcSprite *e, int index);
    bool (*hit)(ZcSprite *e, ZcSprite *s);                   /* hit(sprite *) */
    bool (*hit_rect)(ZcSprite *e, int tx, int ty, int txsz, int tysz);
    bool (*hit_wpn)(ZcSprite *e, ZcSprite *w);               /* hit(weapon *) */
    bool (*canmove7)(ZcSprite *e, int ndir, zfix s, int special, int dx1, int dy1, int dx2, int dy2);
    void (*newdir3)(ZcSprite *e, int rate, int homing, int special);
    void (*constant_walk3)(ZcSprite *e, int rate, int homing, int special);
    void (*variable_walk_8_7)(ZcSprite *e, int rate, int newclk, int special,
                              int dx1, int dy1, int dx2, int dy2);
    void (*newdir_8_6)(ZcSprite *e, int rate, int special, int dx1, int dy1, int dx2, int dy2);
    void (*floater_walk7)(ZcSprite *e, int rate, int newclk, zfix ms, zfix ss, int s, int p, int g);
} EnClass;

extern const EnClass *const en_classes[EC_MAX];    /* zc210_guys.c */

/* the classes (en_classes' entries; and each one's constructor, which
 * sets kind and cls) -- zc210_en1.c, zc210_en2.c, zc210_en3.c */
#define EN_CLASS(c, name) extern const EnClass ec_##name;
#define EN_CLASSES(X) \
    X(EC_FIRE, eFire) X(EC_ARMOS, eArmos) X(EC_GHINI, eGhini) X(EC_TEKTITE, eTektite) \
    X(EC_ITEMFAIRY, eItemFairy) X(EC_PEAHAT, ePeahat) X(EC_LEEVER, eLeever) X(EC_GEL, eGel) \
    X(EC_ZOL, eZol) X(EC_GELTRIB, eGelTrib) X(EC_ZOLTRIB, eZolTrib) X(EC_WALLM, eWallM) \
    X(EC_TRAP, eTrap) X(EC_TRAP2, eTrap2) X(EC_ROCK, eRock) X(EC_FBALL, eFBall) \
    X(EC_TRIGGER, eTrigger) X(EC_NPC, eNPC) X(EC_ZORA, eZora) X(EC_STALFOS, eStalfos) \
    X(EC_GIBDO, eGibdo) X(EC_BUBBLE, eBubble) X(EC_ROPE, eRope) X(EC_KEESE, eKeese) \
    X(EC_VIRE, eVire) X(EC_KEESETRIB, eKeeseTrib) X(EC_VIRETRIB, eVireTrib) \
    X(EC_POLSVOICE, ePolsVoice) X(EC_LIKELIKE, eLikeLike) X(EC_SHOOTER, eShooter) \
    X(EC_OCTOROK, eOctorok) X(EC_MOBLIN, eMoblin) X(EC_LYNEL, eLynel) X(EC_GORIYA, eGoriya) \
    X(EC_DARKNUT, eDarknut) X(EC_WIZZROBE, eWizzrobe) X(EC_DODONGO, eDodongo) \
    X(EC_DODONGO2, eDodongo2) X(EC_AQUAMENTUS, eAquamentus) X(EC_GOHMA, eGohma) \
    X(EC_LILDIG, eLilDig) X(EC_BIGDIG, eBigDig) X(EC_GANON, eGanon) X(EC_MOLDORM, eMoldorm) \
    X(EC_SMOLDORM, esMoldorm) X(EC_LANMOLA, eLanmola) X(EC_SLANMOLA, esLanmola) \
    X(EC_MANHANDLA, eManhandla) X(EC_SMANHANDLA, esManhandla) X(EC_GLEEOK, eGleeok) \
    X(EC_SGLEEOK, esGleeok) X(EC_PATRA, ePatra) X(EC_SPATRA, esPatra) X(EC_PATRABS, ePatraBS) \
    X(EC_SPATRABS, esPatraBS)
EN_CLASSES(EN_CLASS)
extern const EnClass ec_guy;
#undef EN_CLASS

/* constructors: as the C++ ones' parameters */
void guy_init(ZcSprite *e, zfix x, zfix y, int id, int clk, bool mg);
void eFire_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eArmos_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGhini_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eTektite_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eItemFairy_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void ePeahat_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eLeever_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGel_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eZol_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGelTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eZolTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eWallM_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eTrap_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eTrap2_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eRock_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eFBall_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eTrigger_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eNPC_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eZora_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eStalfos_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGibdo_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eBubble_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eRope_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eKeese_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eVire_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eKeeseTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eVireTrib_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void ePolsVoice_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eLikeLike_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eShooter_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eOctorok_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eMoblin_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eLynel_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGoriya_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eDarknut_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eWizzrobe_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eDodongo_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eDodongo2_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eAquamentus_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGohma_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eLilDig_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eBigDig_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGanon_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eMoldorm_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void esMoldorm_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eLanmola_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void esLanmola_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eManhandla_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void esManhandla_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void eGleeok_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void esGleeok_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void ePatra_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void esPatra_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void ePatraBS_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
void esPatraBS_init(ZcSprite *e, zfix x, zfix y, int id, int clk);
/* (constructors with other parameters in guys.cpp keep theirs, after e) */

/* enemy's own methods (guys.cpp; zc210_guys.c) */
extern guydata guysbuf[MAXGUYS];  /* default_guys, the rest 0 (zc210_guydata.c) */
void init_guys(void);
#define en_d(e) (&guysbuf[(e)->did])
void en_init(ZcSprite *e, zfix x, zfix y, int id, int clk);  /* enemy::enemy; sets kind, and did = id & 255 */
bool en_Dead(ZcSprite *e, int index);
bool en_animate(ZcSprite *e, int index);
void en_death_sfx(ZcSprite *e);
void en_move_xy(ZcSprite *e, zfix dx, zfix dy);
void en_move(ZcSprite *e, zfix s);
void en_leave_item(ZcSprite *e);
void en_kickbucket(ZcSprite *e);
int  en_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir);
bool en_dont_draw(ZcSprite *e);
void en_draw(ZcSprite *e, const ZcBmp *b);
void en_drawblock(ZcSprite *e, const ZcBmp *b, int mask);
void en_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent);
void en_masked_draw(ZcSprite *e, const ZcBmp *b, int mx, int my, int mw, int mh);
bool en_hit(ZcSprite *e, ZcSprite *s);
bool en_hit_rect(ZcSprite *e, int tx, int ty, int txsz, int tysz);
bool en_hit_wpn(ZcSprite *e, ZcSprite *w);
void en_fix_coords(ZcSprite *e);
bool en_canmove7(ZcSprite *e, int ndir, zfix s, int special, int dx1, int dy1, int dx2, int dy2);
bool en_canmove3(ZcSprite *e, int ndir, zfix s, int special);
bool en_canmove2(ZcSprite *e, int ndir, int special);
bool en_canmove1(ZcSprite *e, int ndir);
void en_newdir_8_6(ZcSprite *e, int rate, int special, int dx1, int dy1, int dx2, int dy2);
void en_newdir_8(ZcSprite *e, int rate, int special);
bool en_slide(ZcSprite *e);
bool en_fslide(ZcSprite *e);
void en_newdir3(ZcSprite *e, int rate, int homing, int special);
void en_newdir0(ZcSprite *e);
zfix en_distance_left(ZcSprite *e);
void en_constant_walk3(ZcSprite *e, int rate, int homing, int special);
void en_constant_walk0(ZcSprite *e);
int  en_pos(ZcSprite *e, int x, int y);
void en_variable_walk(ZcSprite *e, int rate, int homing, int special);
void en_halting_walk(ZcSprite *e, int rate, int homing, int special, int hrate, int haltcnt);
void en_constant_walk_8(ZcSprite *e, int rate, int special);
void en_variable_walk_8(ZcSprite *e, int rate, int newclk, int special);
void en_variable_walk_8_7(ZcSprite *e, int rate, int newclk, int special, int dx1, int dy1, int dx2, int dy2);
void en_floater_walk7(ZcSprite *e, int rate, int newclk, zfix ms, zfix ss, int s, int p, int g);
void en_floater_walk3(ZcSprite *e, int rate, int newclk, zfix s);
int  en_lined_up(ZcSprite *e, int range);
bool en_LinkInRange(ZcSprite *e, int range);
void en_place_on_axis(ZcSprite *e, bool floater);
void en_update_enemy_frame(ZcSprite *e);

/* the virtual ones, through the class (zc210_guys.c): what a call
 * this->foo(...) inside enemy code, or e->foo(...) on any enemy, is */
bool ev_animate(ZcSprite *e, int index);
void ev_draw(ZcSprite *e, const ZcBmp *b);
void ev_drawshadow(ZcSprite *e, const ZcBmp *b, bool translucent);
void ev_draw2(ZcSprite *e, const ZcBmp *b);
void ev_drawcloaked2(ZcSprite *e, const ZcBmp *b);
void ev_death_sfx(ZcSprite *e);
void ev_move_xy(ZcSprite *e, zfix dx, zfix dy);
void ev_move(ZcSprite *e, zfix s);
void ev_kickbucket(ZcSprite *e);
int  ev_takehit(ZcSprite *e, int wpnId, int power, int wpnx, int wpny, int wpnDir);
bool ev_Dead(ZcSprite *e, int index);
bool ev_hit(ZcSprite *e, ZcSprite *s);
bool ev_hit_rect(ZcSprite *e, int tx, int ty, int txsz, int tysz);
bool ev_hit_wpn(ZcSprite *e, ZcSprite *w);
bool ev_canmove7(ZcSprite *e, int ndir, zfix s, int special, int dx1, int dy1, int dx2, int dy2);
void ev_newdir3(ZcSprite *e, int rate, int homing, int special);
void ev_constant_walk3(ZcSprite *e, int rate, int homing, int special);
void ev_variable_walk_8_7(ZcSprite *e, int rate, int newclk, int special, int dx1, int dy1, int dx2, int dy2);
void ev_newdir_8_6(ZcSprite *e, int rate, int special, int dx1, int dy1, int dx2, int dy2);
void ev_floater_walk7(ZcSprite *e, int rate, int newclk, zfix ms, zfix ss, int s, int p, int g);

/* guys.cpp's functions (zc210_guys.c) */
bool can_do_clock(void);
bool m_walkflag(int x, int y, int special);
int  link_on_wall(void);
bool tooclose(int x, int y, int d);
bool isflier(int id);
bool isfloater(int id);
void removearmos(int ax, int ay);
void getBigTri(void);
void addEwpn(int x, int y, int id, int type, int power, int dir);
int  enemy_dp(int index);
int  ewpn_dp(int index);
int  lwpn_dp(int index);
int  hit_enemy(int index, int wpnId, int power, int wpnx, int wpny, int dir);
void enemy_scored(int index);
void addguy(int x, int y, int id, int clk, bool mainguy);
void additem(int x, int y, int id, int pickup);
void additem_clk(int x, int y, int id, int pickup, int clk);
void kill_em_all(void);
int  GuyHit(int tx, int ty, int txsz, int tysz);
int  GuyHit_i(int index, int tx, int ty, int txsz, int tysz);
bool hasMainGuy(void);
void EatLink(int index);
void GrabLink(int index);
bool CarryLink(void);
void movefairy(zfix *x, zfix *y, int misc);
void killfairy(int misc);
void addenemy(int x, int y, int id, int clk);
bool checkpos(int id);
bool isjumper(int id);
void addfires(void);
void loadguys(void);
void never_return(int index);
bool hasBoss(void);
bool slowguy(int id);
bool countguy(int id);
bool ok2add(int id);
void load_default_enemies(void);
void nsp(void);
int  next_side_pos(void);
bool can_side_load(int id);
void side_load_enemies(void);
void loadenemies(void);
void moneysign(void);
void putprices(bool sign);
void setupscreen(void);
void putmsg(void);
void domoney(void);
void domagic(void);
void check_collisions(void);
void dragging_item(void);
void roaming_item(void);
zfix GuyX(int j);
zfix GuyY(int j);
int  GuyID(int j);
int  GuyMisc(int j);
void StunGuy(int j);
bool GuySuperman(int j);
int  GuyCount(void);

/* ── Weapons, items, decorations (zc210_wpn.c) ────────────────────────── */

void wpn_init(ZcSprite *w, zfix x, zfix y, int id, int type, int pow, int dir);   /* weapon::weapon */
void wpn_LOADGFX(ZcSprite *w, int wpn);
bool wpn_Dead(ZcSprite *w);
bool wpn_clip(ZcSprite *w);
bool wpn_animate(ZcSprite *w, int index);
void wpn_onhit(ZcSprite *w, bool clipped);
void wpn_onhit3(ZcSprite *w, bool clipped, int special, int linkdir);
bool wpn_hit(ZcSprite *w, ZcSprite *s);
bool wpn_hit_rect(ZcSprite *w, int tx, int ty, int txsz, int tysz);
void wpn_draw(ZcSprite *w, const ZcBmp *b);
void putweapon(const ZcBmp *b, int x, int y, int weapon_id, int type, int dir, int *aclk, int *aframe);
extern const uint8_t boomframe[16];
extern const uint8_t bszboomflip[4];

void item_init(ZcSprite *s, zfix x, zfix y, int i, int p, int c);                 /* item::item */
bool item_animate(ZcSprite *s, int index);
void item_draw(ZcSprite *s, const ZcBmp *b);
void putitem(const ZcBmp *b, int x, int y, int item_id);
void putitem2(const ZcBmp *b, int x, int y, int item_id, int *aclk, int *aframe, int flash);
void addfairy(zfix x, zfix y, int misc);

void dec_init(ZcSprite *s, int cls, zfix x, zfix y, int id, int clk);   /* new dBushLeaves(...) etc. */
bool dec_animate(ZcSprite *s, int index);
void dec_draw(ZcSprite *s, const ZcBmp *b);
void dec_draw2(ZcSprite *s, const ZcBmp *b);

/* zelda.cpp's */
void addLwpn(int x, int y, int id, int type, int power, int dir);
void add_grenade(int wx, int wy, int size);
zfix distance(int x1, int y1, int x2, int y2);
