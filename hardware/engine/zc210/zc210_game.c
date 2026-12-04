/*
 * Zelda Classic 2.10's game frames: zelda.cpp's game_loop and init_game,
 * Link's animate (link.cpp), and everything of ZC's that runs frames of
 * its own: scrolling to the next screen, stepping through a door, going
 * down into a cave and out again, warping, fading, game over.
 *
 * In ZC those are loops that draw a frame and wait for the next
 * (advanceframe), from deep inside the game's frame; after them the frame
 * goes on where it left off.  Here they're tasks on a stack in G (so that
 * a savestate has them): each frame runs the top one until something
 * shows a frame (YIELD).  A task that starts another (CALL) says where
 * it'll go on from (pc); one that's done (DONE) hands the frame back to
 * the one under it, which goes on, in the same frame, as ZC's code does
 * after the loop returns.
 */
#include "zc210_int.h"
#include <math.h>
#include <string.h>

static const int lsteps[8] = { 1, 1, 2, 1, 1, 2, 1, 1 };

/* ── The tasks ─────────────────────────────────────────────────────────── */

static ZcTask *push(int type)
{
    if (G.ntask >= ZC_TASKS) {
        static ZcTask spare;                 /* (never: the stack is deep enough) */
        memset(&spare, 0, sizeof spare);
        spare.type = -1;
        return &spare;
    }
    ZcTask *t = &G.task[G.ntask++];
    memset(t, 0, sizeof *t);
    t->type = type;
    return t;
}

ZcTask *task_push(int type)
{
    return push(type);
}

/* Has t started another (from somewhere in what it ran)? */
static bool called(const ZcTask *t)
{
    return &G.task[G.ntask - 1] != t;
}

/* ── ZC's blocking calls, as tasks to be started (the caller returns CALL) */

void stepforward(int steps)
{
    push(T_STEP)->a[0] = steps;
}

void link_stepforward(int steps)
{
    stepforward(steps);
}

static void walk(int which)
{
    push(T_WALK)->a[0] = which;
}
enum { WALKDOWN, WALKUP, WALKDOWN2, WALKUP2 };
void walkdown(void)  { walk(WALKDOWN); }
void walkup(void)    { walk(WALKUP); }
void walkdown2(void) { walk(WALKDOWN2); }
void walkup2(void)   { walk(WALKUP2); }

void blackscr(int fcnt, bool showsubscr)
{
    ZcTask *t = push(T_BLACK);
    t->a[0] = fcnt;
    t->a[1] = showsubscr;
}

void fade(int level, bool blackall, bool fromblack, bool total)
{
    ZcTask *t = push(T_FADE);
    t->a[0] = level;
    t->a[1] = blackall;
    t->a[2] = fromblack;
    t->a[3] = total;
}

void openscreen(void)
{
    push(T_OPEN);
}

void scrollscr(int dir, int destscr, int destdmap)
{
    ZcTask *t = push(T_SCROLL);
    t->a[0] = dir;
    t->a[1] = destscr;
    t->a[2] = destdmap;
}

bool link_dowarp(int type)
{
    push(T_WARP)->a[0] = type;
    return true;
}

void link_exitcave(void)
{
    push(T_EXITCAVE);
}

void link_stepout(void)
{
    push(T_STEPOUT);
}

void link_gameover(void)
{
    push(T_GAMEOVER);
}

/* ── Small things of ZC's ─────────────────────────────────────────────── */

int anim_3_4(int clk, int speed)
{
    static const int f[4] = { 0, 1, 0, 2 };
    return f[(clk / speed) & 3];
}

void linkstep(void)
{
    G.L.lstep = G.L.lstep < (G.BSZ ? 27 : 11) ? G.L.lstep + 1 : 0;
}

int link_modified_x(void)
{
    return fx_toi(LinkModifiedX());
}

int link_modified_y(void)
{
    return fx_toi(LinkModifiedY());
}

/* dointro: the DMap's intro, the first time he's in it */
void dointro(void)
{
    if (G.visited_dmaps[G.dmap] != 1) {
        G.dmapmsgclk = 0;
        G.visited_dmaps[G.dmap] = 1;
        G.introclk = G.intropos = 0;
    }
}

/* putintro: the intro, a letter at a time (as putmsg) */
static void putintro(void)
{
    const char *intro = Q->dmaps[G.dmap].intro;
    if (!strcmp("                                                                        ", intro)) {
        G.introclk = G.intropos = 72;
        return;
    }
    if (G.intropos >= 72)
        return;
    if (((G.introclk++) % 6 < 5) && ((!btn(ZC210_A) && !btn(ZC210_B)) || !zc_rule(Q, qr_ALLOWFASTMSG)))
        return;
    G.dmapmsgclk = 51;
    if (G.intropos == 0)
        while (intro[G.intropos] == ' ')
            ++G.intropos;
    sfx1(SFX_MSG);
    G.anymsg = true;
    char ch[2] = { intro[G.intropos], 0 };
    textout(&msg_bmp, ch, ((G.intropos % 24) << 3) + 32, ((G.intropos / 24) << 3) + 40, 1, 0);   /* (CSET(0) + 1) */
    ++G.intropos;
    if (intro[G.intropos] == ' ' && intro[G.intropos + 1] == ' ')
        while (intro[G.intropos] == ' ')
            ++G.intropos;
    if (G.intropos >= 72)
        G.dmapmsgclk = 50;
}

/* reset_status: everything drawn again, the intro afresh */
void reset_status(void)
{
    G.L.dontdraw = false;
    G.show_subscreen_dmap_dots = G.show_subscreen_numbers = true;
    G.show_subscreen_items = G.show_subscreen_life = true;
    G.introclk = G.intropos = 0;
    reset_animations();
}

static void loadside_from_dir(void)
{
    G.loadside = G.link.dir ^ 1;
}

/* ALLOFF (zelda.cpp): everything on the screen gone */
void ALLOFF(void)
{
    clear_msgbuf();
    G.anymsg = false;
    clear_pricesbuf();
    G.anyprice = false;
    if (list_idCount(&G.items_list, iPile))
        loadlvlpal(Q->dmaps[G.dmap].color);
    list_clear(&G.items_list);
    list_clear(&G.guys);
    list_clear(&G.Lwpns);
    list_clear(&G.Ewpns);
    list_clear(&G.chainlinks);
    list_clear(&G.decorations);
    if (LinkNayrusLoveShieldClk())
        link_setNayrusLoveShieldClk(LinkNayrusLoveShieldClk());
    link_resetflags(false);
    link_reset_hookshot();
    G.linkedmsgclk = 0;
    G.add_asparkle = G.add_bsparkle = 0;
    G.add_df1asparkle = G.add_df1bsparkle = false;
    G.add_nl1asparkle = G.add_nl1bsparkle = false;
    G.add_nl2asparkle = G.add_nl2bsparkle = false;
    G.mblock2.clk = 0;
    G.msgstr = 0;
    G.fadeclk = -1;
    G.lensclk = G.lenscnt = 0;
    G.drawguys = true;
    /* (Udown ... Sdown = true: the buttons ZC's frame has seen; rbtn's) */
    if (G.watch)
        setClock(false);
    G.watch = G.freeze_guys = G.loaded_guys = G.loaded_enemies = G.wand_dead = G.blockpath = false;
    stop_sfx(SFX_BRANG);
    memset(G.guygrid, 0, sizeof G.guygrid);
    G.sle_clk = 0;
    G.blockmoving = false;
}

/* dryuplake (pal.cpp): the whistle drains the lake */
static void dryuplake(void)
{
    static const uint8_t drycolors[11] = { 0x12, 0x11, 0x22, 0x21, 0x31, 0x32, 0x33, 0x35, 0x34, 0x36, 0x37 };
    if (G.whistleclk < 0 || G.whistleclk >= 88)
        return;
    if ((++G.whistleclk) & 7)
        return;
    if (G.whistleclk < 88) {
        memcpy(G.pal[3 * 16 + 3], nes_pal + drycolors[G.whistleclk >> 3] * 3, 3);
    } else if (hiddenstair(0, true) && !G.nosecretsounds) {
        sfx(SFX_SECRET, 128);
    }
}

/* rehydratelake (pal.cpp) */
static void rehydratelake(void)
{
    if (G.whistleclk == -1)
        return;
    G.whistleclk = -1;
    loadlvlpal(Q->dmaps[G.dmap].color);
}

/* lighting (pal.cpp): 1 a candle lights the room, 2 leaving a room, 3
 * entering one, 4 a scrolling warp.  It may start a fade: returns true
 * then (the caller returns CALL) */
static bool lighting_t(int funct)
{
    const ZcDMap *d = &Q->dmaps[G.dmap];
    switch (funct) {
    case 1:
        if (G.darkroom) {
            G.darkroom = false;
            fade(d->color, false, true, false);
            return true;
        }
        break;
    case 2:
        if ((G.tmpscr0.flags & fDARK) && !G.darkroom) {
            G.darkroom = true;
            fade(d->color, false, false, false);
            return true;
        }
        break;
    case 3:
        G.currcset = d->color;
        if ((!(G.tmpscr0.flags & fDARK) && G.darkroom) || d->color != G.currcset) {
            G.darkroom = false;
            fade(d->color, false, true, false);
            return true;
        }
        break;
    case 4: {
        const ZcScreen *s = G.scr < 128 ? &G.tmpscr0 : &G.tmpscr1;
        if (((G.tmpscr0.flags & fDARK) && !G.darkroom) ||
            Q->dmaps[s->sidewarpdmap].color != G.currcset) {
            G.darkroom = true;
            fade(d->color, true, false, true);
            return true;
        }
        break;
    }
    }
    return false;
}

/* the candle's (wpn): its fade runs from the next frame */
void lighting(int funct, int dir)
{
    (void)dir;
    lighting_t(funct);
}

/* ── game_loop ───────────────────────────────────────────────────────── */

static void draw_game(void)
{
    draw_screen();
    if (G.linkedmsgclk == 1 && Q->weapons[iwMore].tile != 0)
        putweapon(&fb_bmp, Q->init.msg_more_x, Q->init.msg_more_y + 56, wPhantom, 4, UP,
                  &G.lens_hint_weapon[wPhantom][0], &G.lens_hint_weapon[wPhantom][1]);
    putintro();
    if (G.dmapmsgclk > 0) {
        LinkFreeze();
        if (G.dmapmsgclk <= 50)
            --G.dmapmsgclk;
    }
    if (G.dmapmsgclk == 1) {
        if (!(G.scr >= 128 ? G.tmpscr1.str : G.tmpscr0.str)) {
            rbtn(ZC210_A);
            rbtn(ZC210_B);
            LinkUnfreeze();
        }
        G.dmapmsgclk = 0;
        clear_msgbuf();
        G.anymsg = false;
    }
    if (!G.dmapmsgclk)
        putmsg();
    domoney();
    domagic();
    if (G.lensclk) {
        draw_lens_over();
        --G.lensclk;
    }
}

/* a: [0] Link's animate says game over, [1] the Link animating (netplay:
 * several on the screen, each in turn; zc210_net.c) */
static int t_game(ZcTask *t)
{
    int n = zc_nlinks();
    switch (t->pc) {
    case 0:
        if (G.fadeclk >= 0) {
            if (G.fadeclk == 0 && G.scr < 128)
                G.blockpath = false;
            --G.fadeclk;
        }
        animate_combos();
        mblock_animate(&G.mblock2);
        list_animate(&G.items_list);
        list_check_conveyor(&G.items_list);
        if (n > 1)
            list_animate_near(&G.guys);     /* (each after the Link nearest it) */
        else
            list_animate(&G.guys);
        if (n > 1)
            zc_link_load(0);
        roaming_item();
        dragging_item();
        if (n > 1)
            list_animate_near(&G.Ewpns);
        else
            list_animate(&G.Ewpns);
        G.checklink = true;
        t->a[1] = 0;
        t->pc = 1;
        if (called(t))
            return CALL;
        /* fall through */
    case 1:
        if (n > 1) {
            if (t->a[1] >= n)       /* (the last one left the screen: split) */
                goto links_done;
            zc_link_load(t->a[1]);
            zc_link_split_point();
            G.np_lctx = true;
        }
        t->pc = 2;
        push(T_ANIMATE);
        return CALL;
    case 2:
        G.np_lctx = false;
        if (t->a[0]) {               /* Link's animate says game over: it's begun */
            t->a[0] = 0;
            t->pc = 0;
            return YIELD;
        }
        if (n > 1 && ++t->a[1] < n) {
            t->pc = 1;
            return t_game(t);
        }
    links_done:
        t->a[1] = 0;
        G.checklink = false;
        if (n > 1) {
            /* each Link's casting, weapons and hookshot, as his */
            for (int i = 0; i < n; i++) {
                zc_link_load(i);
                G.np_lctx = true;
                do_magic_casting();
                list_animate_owned(&G.Lwpns, G.np_player);
                update_hookshot();
                G.np_lctx = false;
            }
            zc_link_load(0);
            list_animate_owned(&G.Lwpns, -1);   /* (theirs who've left) */
            list_animate(&G.decorations);
        } else {
            do_magic_casting();
            list_animate(&G.Lwpns);
            list_animate(&G.decorations);
            update_hookshot();
        }
        if (G.conveyclk <= 0)
            G.conveyclk = 3;
        --G.conveyclk;
        check_collisions();
        dryuplake();
        G.nosecretsounds = (G.tmpscr0.flags3 & fNOSECRETSOUND) != 0;
        draw_game();
        t->pc = 0;
        return YIELD;
    }
    return YIELD;
}

/* ── Link's animate ──────────────────────────────────────────────────── */

/* The door he walks through (bombed, or a fake wall he's pushed) */
static bool door_walk(void)
{
    int x = fx_toi(G.link.x), y = fx_toi(G.link.y);
    int dtype = G.L.pushing >= 24 ? ZC_D_WALK : ZC_D_BOMBED;
    bool bombed = dtype == ZC_D_BOMBED, walk = false;
    if (!isdungeon() || G.L.action == LA_FREEZE || !G.loaded_guys || G.L.inlikelike)
        return false;
    const uint8_t *door = G.tmpscr0.door;
    if ((bombed ? btn(ZC210_UP) : G.link.dir == UP) && G.link.x == FX(120) && y <= 32 && door[0] == dtype) {
        walk = true;
        G.link.dir = UP;
    }
    if ((bombed ? btn(ZC210_DOWN) : G.link.dir == DOWN) && G.link.x == FX(120) && y >= 128 && door[1] == dtype) {
        walk = true;
        G.link.dir = DOWN;
    }
    if ((bombed ? btn(ZC210_LEFT) : G.link.dir == LEFT) && x <= 32 && G.link.y == FX(80) && door[2] == dtype) {
        walk = true;
        G.link.dir = LEFT;
    }
    if ((bombed ? btn(ZC210_RIGHT) : G.link.dir == RIGHT) && x >= 208 && G.link.y == FX(80) && door[3] == dtype) {
        walk = true;
        G.link.dir = RIGHT;
    }
    if (walk) {
        G.L.hclk = 0;
        G.drawguys = false;
        if (dtype == ZC_D_WALK && !G.nosecretsounds)
            sfx1(SFX_SECRET);
    }
    return walk;
}

static void add_sparkle(zfix x, zfix y, int id, int type)
{
    ZcSprite *w = spr_new();
    wpn_init(w, x, y, id, type, 0, 0);
    list_add(&G.Lwpns, w);
}

static int t_animate(ZcTask *t)
{
    ZcSprite *L = &G.link;
    switch (t->pc) {
    case 0: {
        if (G.L.action != LA_CLIMBCOVERTOP && G.L.action != LA_CLIMBCOVERBOTTOM) {
            G.L.climb_cover_x = FX(-1000);
            G.L.climb_cover_y = FX(-1000);
        }
        int x = fx_toi(L->x), y = fx_toi(L->y);
        if (COMBOTYPE(x, y + 15) == cTALLGRASS && COMBOTYPE(x + 15, y + 15) == cTALLGRASS &&
            list_idCount(&G.decorations, dTALLGRASS) == 0) {
            ZcSprite *d = spr_new();
            dec_init(d, DC_TALLGRASS, L->x, L->y, dTALLGRASS, 0);
            list_add(&G.decorations, d);
        }
        if (COMBOTYPE(x, y + 15) == cSHALLOWWATER && COMBOTYPE(x + 15, y + 15) == cSHALLOWWATER &&
            list_idCount(&G.decorations, dRIPPLES) == 0) {
            ZcSprite *d = spr_new();
            dec_init(d, DC_RIPPLES, L->x, L->y, dRIPPLES, 0);
            list_add(&G.decorations, d);
        }
        if (G.L.drunkclk)
            --G.L.drunkclk;
        if (!G.is_on_conveyor) {
            if (L->dir == UP || L->dir == DOWN)
                L->x = FX((fx_toi(L->x) + 4) & 0xFFF8);
            else if (L->dir == LEFT || L->dir == RIGHT)
                L->y = FX((fx_toi(L->y) + 4) & 0xFFF8);
        }
        if (G.watch && zc_rule(Q, qr_TEMPCLOCKS) && ++G.clockclk == 256) {
            setClock(false);
            G.watch = false;
            for (int z = 0; z < G.clock_zoras; z++)
                addenemy(0, 0, eZORA, 0);
        }
        if (G.hookshot_frozen) {
            if (G.hookshot_used) {
                G.L.action = LA_FREEZE;
                if (G.pull_link) {
                    int i;
                    for (i = 0; i < G.Lwpns.count && list_spr(&G.Lwpns, i)->id != wHSHandle; i++)
                        ;
                    ZcSprite *h = list_spr(&G.Lwpns, i);
                    for (i = 0; i < G.Lwpns.count; i++) {
                        ZcSprite *s = list_spr(&G.Lwpns, i);
                        if (s->id != wHookshot)
                            continue;
                        bool handle = list_idFirst(&G.Lwpns, wHSHandle) != -1 && h;
                        if (s->y > L->y) { L->y += FX(4); if (handle) h->y += FX(4); G.hs_starty += 4; }
                        if (s->y < L->y) { L->y -= FX(4); if (handle) h->y -= FX(4); G.hs_starty -= 4; }
                        if (s->x > L->x) { L->x += FX(4); if (handle) h->x += FX(4); G.hs_startx += 4; }
                        if (s->x < L->x) { L->x -= FX(4); if (handle) h->x -= FX(4); G.hs_startx -= 4; }
                    }
                }
            } else {
                list_del(&G.Lwpns, list_idFirst(&G.Lwpns, wHSHandle));
                link_reset_hookshot();
            }
            if (G.hs_fix) {
                if (L->dir == UP || L->dir == DOWN)
                    L->y = FX(fx_toi(L->y + FX(7)) & 0xF0);
                else
                    L->x = FX(fx_toi(L->x + FX(7)) & 0xF0);
                G.hs_fix = false;
            }
        }
        /* the wand's flames */
        if (G.wand_dead) {
            G.wand_dead = false;
            if (can_use_item(itype_book, i_book) && list_idCount(&G.Lwpns, wFire) < 2) {
                ZcSprite *w = spr_new();
                wpn_init(w, FX(G.wand_x), FX(G.wand_y), wFire, 2, 1 * DAMAGE_MULTIPLIER, 0);
                list_add(&G.Lwpns, w);
                sfx(SFX_FIRE, pan(G.wand_x));
            }
        }
        if (G.add_asparkle) {
            if (current_item(itype_arrow) >= 2)
                add_sparkle(FX(G.arrow_x + zc_rand() % 7), FX(G.arrow_y + zc_rand() % 7),
                            wSSparkle + G.add_asparkle - 1, 0);
            G.add_asparkle = 0;
        }
        if (G.add_bsparkle) {
            if (current_item(itype_brang) >= 2)
                add_sparkle(FX(G.brang_x + zc_rand() % 7), FX(G.brang_y + zc_rand() % 7),
                            wMSparkle + G.add_bsparkle - 1, 0);
            G.add_bsparkle = 0;
        }
        if (G.add_df1asparkle) {
            add_sparkle(FX(G.df_x + zc_rand() % 7), FX(G.df_y + zc_rand() % 7), wPhantom, pDINSFIREROCKETTRAIL);
            G.add_df1asparkle = false;
        }
        if (G.add_df1bsparkle) {
            add_sparkle(FX(G.df_x + zc_rand() % 7), FX(G.df_y + zc_rand() % 7), wPhantom, pDINSFIREROCKETTRAILRETURN);
            G.add_df1bsparkle = false;
        }
        if (G.add_nl1asparkle) {
            add_sparkle(FX(G.nl1_x + zc_rand() % 7), FX(G.nl1_y + zc_rand() % 7), wPhantom, pNAYRUSLOVEROCKETTRAIL1);
            G.add_nl1asparkle = false;
        }
        if (G.add_nl1bsparkle) {
            add_sparkle(FX(G.nl1_x + zc_rand() % 7), FX(G.nl1_y + zc_rand() % 7), wPhantom, pNAYRUSLOVEROCKETTRAILRETURN1);
            G.add_nl1bsparkle = false;
        }
        if (G.add_nl2asparkle) {
            add_sparkle(FX(G.nl2_x + zc_rand() % 7), FX(G.nl2_y + zc_rand() % 7), wPhantom, pNAYRUSLOVEROCKETTRAIL2);
            G.add_nl2asparkle = false;
        }
        if (G.add_nl2bsparkle) {
            add_sparkle(FX(G.nl2_x + zc_rand() % 7), FX(G.nl2_y + zc_rand() % 7), wPhantom, pNAYRUSLOVEROCKETTRAILRETURN2);
            G.add_nl2bsparkle = false;
        }

        link_checkhit();
        if (G.life <= 0) {
            G.L.drunkclk = 0;
            G.task[G.ntask - 2].a[0] = 1;       /* (T_GAME's: game over) */
            t->pc = 99;
            link_gameover();
            return CALL;
        }
        if (G.L.swordclk > 0)
            --G.L.swordclk;
        if (G.L.itemclk > 0)
            --G.L.itemclk;
        if (G.L.inwallm) {
            G.L.attackclk = 0;
            linkstep();
            if (!CarryLink()) {
                t->pc = 99;
                restart_level();
                return CALL;
            }
            return DONE;
        }
        if (G.ewind_restart) {
            G.L.attackclk = 0;
            t->pc = 98;
            restart_level();
            return CALL;
        }
        if (G.L.hopclk)
            G.L.action = LA_HOPPING;

        if (zc_link_cur() == 0)
            G.freeze_guys = false;  /* set again if holding (by any of them) */
        switch (G.L.action) {
        case LA_GOTHIT:
            if (G.L.attackclk && !link_doattack())
                G.L.attackclk = 0;
            /* fall through */
        case LA_SWIMHIT:
        case LA_FREEZE:
        case LA_SCROLLING:
            break;
        case LA_CASTING:
            if (G.magictype == mgc_none)
                G.L.action = LA_NONE;
            break;
        case LA_HOLDING1:
        case LA_HOLDING2:
            if (--G.L.holdclk == 0)
                G.L.action = LA_NONE;
            else
                G.freeze_guys = true;
            break;
        case LA_SWIMHOLD1:
        case LA_SWIMHOLD2:
            G.L.diveclk = 0;
            if (--G.L.holdclk == 0)
                G.L.action = LA_SWIMMING;
            else
                G.freeze_guys = true;
            break;
        case LA_HOPPING:
            link_do_hopping();
            break;
        case LA_INWIND: {
            int i = list_idFirst(&G.Lwpns, wWind);
            if (i < 0) {
                if (G.L.whirlwind == 255) {
                    G.L.action = LA_NONE;
                    L->xofs = 0;
                    G.L.whirlwind = 0;
                    L->dir = RIGHT;
                    G.L.lstep = 0;
                } else {
                    L->x = FX(241);
                }
            } else {
                L->x = list_spr(&G.Lwpns, i)->x;
                L->y = list_spr(&G.Lwpns, i)->y;
            }
            break;
        }
        case LA_SWIMMING:
            if (G.frame & 1)
                linkstep();
            /* fall through */
        default:
            link_movelink();
        }
        /* the ladder, left behind */
        if (abs(G.L.laddery - fx_toi(L->y)) >= 16 || abs(G.L.ladderx - fx_toi(L->x)) >= 16)
            G.L.ladderx = G.L.laddery = 0;
        t->pc = 10;
        if (called(t))              /* (the whistle, a potion: their frames first) */
            return CALL;
    }
        /* fall through */
    case 10:
        t->pc = 1;
        push(T_CHECKSCROLL);
        return CALL;
    case 1:
        if (G.L.action != LA_INWIND) {
            link_checkitems();
            link_checklocked();
            link_checklockblock();
            link_checkbosslockblock();
            link_checkpushblock();
            t->pc = 2;
            if (called(t))
                return CALL;
            if (!G.hookshot_frozen && link_checkspecial())
                return CALL;
        }
        /* fall through */
    case 2:
        if (G.L.action == LA_WON) {            /* (zc_state = ZC_WON: the ending) */
            G.task[G.ntask - 2].a[0] = 1;
            t->pc = 99;
            push(T_ENDING);
            return CALL;
        }
        if (!G.loaded_guys && G.frame - G.newscr_clk >= 1) {
            if (G.tmpscr0.room == rGANON) {     /* ganon_intro */
                G.loaded_guys = true;
                if (!(G.lvlitems[G.level] & liBOSS)) {
                    t->pc = 20;
                    push(T_GANON);
                    return CALL;
                }
            } else {
                loadguys();
            }
        }
        /* fall through */
    case 20:
        if (!G.loaded_enemies && G.frame - G.newscr_clk >= 2)
            loadenemies();
        t->pc = 3;
        if (!G.activated_timed_warp && G.tmpscr0.timedwarptics > 0 &&
            G.frame - G.newscr_clk >= G.tmpscr0.timedwarptics) {
            G.activated_timed_warp = true;
            link_dowarp(1);
            return CALL;
        }
        /* fall through */
    case 3:
        t->pc = 4;
        if (door_walk()) {
            stepforward(29);
            return CALL;
        }
        t->pc = 5;
        /* fall through */
    case 4:
        if (t->pc == 4) {
            G.L.action = LA_SCROLLING;
            G.L.pushing = 0;
        }
        /* fall through */
    case 5:
        if (G.life > HP_PER_HEART)
            G.heart_beep_timer = -1;
        /* the buttons: Start the subscreen (the pause menu and the map
         * aren't here yet); L and R choose the B item */
        if (rbtn(ZC210_START)) {
            G.conveyclk = 3;
            if (!(G.tmpscr0.flags3 & ZC_F_NOSUBSCR)) {
                push(T_SUBSCR);
                t->pc = 6;
                return CALL;
            }
        } else if (rbtn(ZC210_SELECT) || rbtn(ZC210_MAP)) {
        } else if (rbtn(ZC210_L)) {
            select_bwpn(-1, 0);
        } else if (rbtn(ZC210_R)) {
            select_bwpn(1, 0);
        }
        /* fall through */
    case 6:
        link_checkstab();
        link_check_conveyor();
        return DONE;
    case 98:                        /* back from ewind's restart_level */
        L->xofs = 0;
        G.L.action = LA_NONE;
        G.ewind_restart = false;
        return DONE;
    case 99:
    default:
        return DONE;
    }
}

/* ── checkscroll: off the edge of the screen ─────────────────────────── */

/* (nextcombo_wf: swimming on into what isn't water) */
static bool nextcombo_wf(void)
{
    if (G.L.action != LA_SWIMMING || G.L.hopclk == 0)
        return false;
    int ns = nextscr(G.link.dir);
    ns = (ns & 127) + (ns >> 7) * ZC_MAPSCRS;
    int cx = fx_toi(G.link.x), cy = fx_toi(G.link.y);
    switch (G.link.dir) {
    case UP:    cy = 160; break;
    case DOWN:  cy = 0; break;
    case LEFT:  cx = 240; break;
    case RIGHT: cx = 0; break;
    }
    cy += 8;
    int cmb = (cy & 0xF0) + (cx >> 4);
    if (cmb > 175 || ns < 0 || ns >= Q->map_count * ZC_MAPSCRS)
        return true;
    const ZcScreen *s = &Q->screens[ns];
    const ZcCombo *c = &Q->combos[s->data[cmb] < ZC_MAXCOMBOS ? s->data[cmb] : 0];
    bool dried = iswater_type(c->type) && G.whistleclk >= 88;
    bool swim = iswater_type(c->type) && current_item(itype_flippers);
    int b = 1;
    if (cx & 8) b <<= 2;
    if (cy & 8) b <<= 1;
    if ((c->walk & b) && !dried && !swim)
        return true;
    if (!(cx & 8)) {
        b <<= 2;
    } else {
        if (++cmb > 175)
            return false;
        c = &Q->combos[s->data[cmb] < ZC_MAXCOMBOS ? s->data[cmb] : 0];
        dried = iswater_type(c->type) && G.whistleclk >= 88;
        swim = iswater_type(c->type) && current_item(itype_flippers);
        b = 1;
        if (cy & 8) b <<= 1;
    }
    return (c->walk & b) ? !dried && !swim : false;
}

static bool edge_of_dmap(int side)
{
    const ZcDMap *d = &Q->dmaps[G.dmap];
    switch (side) {
    case UP:   return G.scr < 16;
    case DOWN: return G.scr >= 112;
    case LEFT:
        if ((G.scr & 15) == 0)
            return true;
        if ((d->type & dmfTYPE) != ZC_DM_OVERWORLD)
            return (G.scr & 15) - d->xoff <= 0;
        break;
    case RIGHT:
        if ((G.scr & 15) == 15)
            return true;
        if ((d->type & dmfTYPE) != ZC_DM_OVERWORLD)
            return (G.scr & 15) - d->xoff >= 7;
        break;
    }
    return false;
}

static int t_checkscroll(ZcTask *t)
{
    ZcSprite *L = &G.link;
    switch (t->pc) {
    case 0:
        t->pc = 1;
        if (L->y < 0) {
            L->y = 0;
            if (!nextcombo_wf()) {
                if (G.scr >= 128)
                    link_stepout();
                else if (G.tmpscr0.flags2 & wfUP)
                    link_dowarp(1);
                else if (!edge_of_dmap(UP))
                    scrollscr(UP, -1, -1);
                if (called(t))
                    return CALL;
            }
        }
        /* fall through */
    case 1:
        t->pc = 2;
        if (L->y > FX(160)) {
            L->y = FX(160);
            if (!nextcombo_wf()) {
                if (G.scr >= 128)
                    link_exitcave();
                else if (G.tmpscr0.flags2 & wfDOWN)
                    link_dowarp(1);
                else if (!edge_of_dmap(DOWN))
                    scrollscr(DOWN, -1, -1);
                if (called(t))
                    return CALL;
            }
        }
        /* fall through */
    case 2:
        t->pc = 3;
        if (L->x < 0) {
            L->x = 0;
            if (!nextcombo_wf()) {
                if (G.tmpscr0.flags2 & wfLEFT)
                    link_dowarp(1);
                else if (!edge_of_dmap(LEFT))
                    scrollscr(LEFT, -1, -1);
                if (called(t))
                    return CALL;
            }
        }
        /* fall through */
    case 3:
        t->pc = 4;
        if (L->x > FX(240)) {
            L->x = FX(240);
            if (!nextcombo_wf()) {
                if (G.L.action == LA_INWIND)
                    link_dowarp(2);
                else if (G.tmpscr0.flags2 & wfRIGHT)
                    link_dowarp(1);
                else if (!edge_of_dmap(RIGHT))
                    scrollscr(RIGHT, -1, -1);
                if (called(t))
                    return CALL;
            }
        }
        /* fall through */
    default:
        return DONE;
    }
}

/* ── scrollscr ───────────────────────────────────────────────────────── */

static bool checkmaze(const ZcScreen *s)
{
    if (!(s->flags & fMAZE))
        return true;
    if (G.L.lastdir[3] == s->exitdir)
        return true;
    for (int i = 0; i < 4; i++)
        if (G.L.lastdir[i] != s->path[i])
            return false;
    if (!G.nosecretsounds)
        sfx1(SFX_SECRET);
    return true;
}

/* What's at Link's place on the next screen (lookahead, lookaheadflag) */
static int lookahead(int destscr, bool flag)
{
    int s = G.scr, cx = fx_toi(G.link.x), cy = fx_toi(G.link.y) + 8;
    switch (G.link.dir) {
    case UP:    s -= 16; cy = 160; break;
    case DOWN:  s += 16; cy = 0; break;
    case LEFT:  --s; cx = 240; break;
    case RIGHT: ++s; cx = 0; break;
    }
    if (destscr != -1)
        s = destscr;
    int combo = (cy & 0xF0) + (cx >> 4);
    if (combo > 175 || s < 0 || G.map * ZC_MAPSCRS + s >= Q->map_count * ZC_MAPSCRS)
        return 0;
    const ZcScreen *sc = &Q->screens[G.map * ZC_MAPSCRS + s];
    return flag ? sc->sflag[combo] : sc->data[combo];
}

/* The two screens' pictures, side by side in the scroll buffer, for the
 * frames of the scroll (and again after loading a state) */
static void scroll_buffer(int dir)
{
    /* the old screen at 0,0; then moved aside and the new one put */
    put_screen(&G.tmpscr1, 0, 0);
    switch (dir) {
    case UP:    sb_shift(UP); put_screen(&G.tmpscr0, 0, 0); break;
    case DOWN:  put_screen(&G.tmpscr0, 0, 176); break;
    case LEFT:  sb_shift(LEFT); put_screen(&G.tmpscr0, 0, 0); break;
    default:    put_screen(&G.tmpscr0, 256, 0); break;
    }
}

/* a: dir, destscr, destdmap; cx, step, scx, sx, sy */
enum { S_DIR, S_DEST, S_DDMAP, S_CX, S_STEP, S_SCX, S_SX, S_SY };

static int t_scroll(ZcTask *t)
{
    int *a = t->a;
    int dir = a[S_DIR];
    ZcSprite *L = &G.link;
    switch (t->pc) {
    case 0: {
        G.screenscrolling = true;
        G.tmpscr1 = G.tmpscr0;
        memcpy(G.oldlayer, G.layer, sizeof G.layer);
        a[S_STEP] = isdungeon() && !zc_rule(Q, qr_FASTDNGN) ? 2 : 4;
        a[S_SCX] = zc_rule(Q, qr_FASTDNGN) ? 30 : 0;
        for (int i = 0; i < 3; i++)
            G.L.lastdir[i] = G.L.lastdir[i + 1];
        G.L.lastdir[3] = G.tmpscr1.flags & fMAZE ? dir : -1;
        int lastaction = G.L.action;
        ALLOFF();
        int ahead = lookahead(a[S_DEST], false), aheadflag = lookahead(a[S_DEST], true);
        if (lastaction != LA_INWIND) {
            if (lastaction == LA_RAFTING && aheadflag == mfRAFT) {
                G.L.action = LA_RAFTING;
            } else if (iswater(ahead) && current_item(itype_flippers)) {
                if (lastaction == LA_SWIMMING) {
                    G.L.action = LA_SWIMMING;
                    G.L.hopclk = 0xFF;
                } else {
                    G.L.action = LA_HOPPING;
                    G.L.hopclk = 16;
                }
            }
        }
        G.L.lstep = (G.L.lstep + 6) % 12;
        a[S_CX] = a[S_SCX];
        t->pc = 1;
    }
        /* fall through */
    case 1:                         /* the screen stays a moment */
        draw_screen();
        if (a[S_CX] == a[S_SCX])
            rehydratelake();
        if (++a[S_CX] < 32)
            return YIELD;
        t->pc = 2;
        return YIELD;
    case 2: {                       /* the next screen */
        if ((Q->dmaps[G.dmap].type & dmfTYPE) == ZC_DM_CAVE)
            markBmap(dir);
        if (G.fixed_door)
            unsetmapflag(mSECRET);
        int step = a[S_STEP];
        if (a[S_DEST] != -1)
            G.scr = a[S_DEST];
        else if (checkmaze(&G.tmpscr1))
            G.scr += dir == UP ? -16 : dir == DOWN ? 16 : dir == LEFT ? -1 : 1;
        loadscr(0, G.scr, dir);
        scroll_buffer(dir);
        a[S_SX] = dir == LEFT ? 256 : 0;
        a[S_SY] = dir == UP ? 176 : 0;
        a[S_CX] = (dir < LEFT ? 176 : 256) / step;
        G.fixed_door = false;
        t->pc = 3;
        if (lighting_t(2))
            return CALL;
    }
        /* fall through */
    case 3:                         /* the old screen's sounds that the new hasn't stop looping */
        if (!(G.tmpscr0.flags & fSEA))
            adjust_sfx(SFX_SEA, 128, false);
        if (!(G.tmpscr0.flags & fROAR)) {
            adjust_sfx(SFX_ROAR, 128, false);
            adjust_sfx(SFX_VADER, 128, false);
            adjust_sfx(SFX_DODONGO, 128, false);
        }
        t->pc = 4;
        /* fall through */
    case 4: {                       /* a frame of the screens moving */
        if (a[S_CX] <= 0) {
            t->pc = 5;
            goto end;
        }
        int step = a[S_STEP];
        switch (dir) {
        case UP:    a[S_SY] -= step; break;
        case DOWN:  a[S_SY] += step; break;
        case LEFT:  a[S_SX] -= step; break;
        default:    a[S_SX] += step; break;
        }
        int sx = a[S_SX], sy = a[S_SY];
        if (G.L.ladderx + G.L.laddery) {
            G.L.ladderx = fx_toi(L->x);
            G.L.laddery = fx_toi(L->y);
        }
        sb_to_frame(sx, sy);
        switch (dir) {
        case UP:    if (L->y < FX(160)) L->y += FX(step); break;
        case DOWN:  if (L->y > 0) L->y -= FX(step); break;
        case LEFT:  if (L->x < FX(240)) L->x += FX(step); break;
        default:    if (L->x > 0) L->x -= FX(step); break;
        }
        int tx = sx - (dir == RIGHT ? 256 : 0), ty = sy - (dir == DOWN ? 176 : 0);
        int tx2 = sx - (dir == LEFT ? 256 : 0), ty2 = sy - (dir == UP ? 176 : 0);
        const int Y = ZC210_PLAYFIELD_Y;
        draw_layer(&fb_bmp, 0, &G.tmpscr1, G.oldlayer, tx2, ty2, Y);
        draw_layer(&fb_bmp, 1, &G.tmpscr1, G.oldlayer, tx2, ty2, Y);
        draw_layer(&fb_bmp, 0, &G.tmpscr0, G.layer, tx, ty, Y);
        draw_layer(&fb_bmp, 1, &G.tmpscr0, G.layer, tx, ty, Y);
        draw_layer(&fb_bmp, -2, &G.tmpscr1, G.oldlayer, tx2, ty2, Y);
        draw_layer(&fb_bmp, -2, &G.tmpscr0, G.layer, tx, ty, Y);
        linkstep();
        if (!isdungeon() || zc_rule(Q, qr_FREEFORM)) {
            link_draw_under(&fb_bmp);
            link_draw(&fb_bmp);
        }
        static const int upper[] = { 2, 3, -1, 4, 5 };
        for (int i = 0; i < 5; i++)
            draw_layer(&fb_bmp, upper[i], &G.tmpscr1, G.oldlayer, tx2, ty2, Y);
        for (int i = 0; i < 5; i++)
            draw_layer(&fb_bmp, upper[i], &G.tmpscr0, G.layer, tx, ty, Y);
        putsubscr();
        --a[S_CX];
        return YIELD;
    }
    end:
    case 5:
        G.screenscrolling = false;
        if (a[S_DDMAP] != -1)
            G.dmap = a[S_DDMAP];
        t->pc = 6;
        if (lighting_t(3))
            return CALL;
        /* fall through */
    case 6:
        G.homescr = G.scr;
        put_screen(&G.tmpscr0, 0, 0);
        if (MAPFLAG(fx_toi(L->x), fx_toi(L->y)) == mfRAFT && G.L.action != LA_RAFTING &&
            G.L.hopclk == 0) {
            if (!G.nosecretsounds)
                sfx1(SFX_SECRET);
            G.L.action = LA_RAFTING;
        }
        G.opendoors = 0;
        markBmap(-1);
        t->pc = 8;
        if (isdungeon()) {
            switch (G.tmpscr0.door[dir ^ 1]) {
            case ZC_D_OPEN:
            case ZC_D_UNLOCKED:
            case ZC_D_OPENBOSS:
                stepforward(12);
                break;
            case ZC_D_SHUTTER:
            case ZC_D_1WAYSHUTTER:
                stepforward(24);
                t->pc = 7;
                break;
            default:
                stepforward(24);
            }
            return CALL;
        }
        goto finish;
    case 7:                         /* the shutter shuts behind him */
        putdoor(0, dir ^ 1, G.tmpscr0.door[dir ^ 1]);
        G.opendoors = -4;
        sfx1(SFX_DOOR);
        /* fall through */
    case 8:
    finish:
        if (G.L.action == LA_SCROLLING)
            G.L.action = LA_NONE;
        map_bkgsfx();
        if (G.tmpscr0.flags2 & fSECRET)
            sfx1(SFX_SECRET);
        G.newscr_clk = G.frame;
        G.activated_timed_warp = false;
        G.loadside = dir ^ 1;
        return DONE;
    }
    return DONE;
}

/* ── stepforward ─────────────────────────────────────────────────────── */

static int t_step(ZcTask *t)
{
    ZcSprite *L = &G.link;
    if (t->pc == 0) {
        int tx = fx_toi(L->x), ty = fx_toi(L->y), s = 0;
        for (int i = t->a[0]; i > 0; --i) {
            int st = lsteps[(L->dir < LEFT ? ty : tx) & 7];
            switch (L->dir) {
            case UP:    ty -= st; break;
            case DOWN:  ty += st; break;
            case LEFT:  tx -= st; break;
            case RIGHT: tx += st; break;
            }
            s += st;
        }
        t->a[1] = s;
        t->pc = 1;
    }
    if (t->a[1] >= 0) {
        t->a[1] -= lsteps[fx_toi(L->dir < LEFT ? L->y : L->x) & 7];
        link_movedir(L->dir);
        draw_screen();
        return YIELD;
    }
    draw_screen();
    eat_buttons();
    return DONE;
}

/* ── walkdown, walkup ... (into a cave and out) ──────────────────────── */

static int t_walk(ZcTask *t)
{
    ZcSprite *L = &G.link;
    int which = t->a[0];
    if (t->pc == 0) {
        G.L.hclk = 0;
        stop_sfx(SFX_BRANG);
        sfx(SFX_STAIRS, pan(fx_toi(L->x)));
        if (which == WALKUP)
            L->dir = DOWN;
        if (which == WALKUP2)
            L->dir = UP;
        L->clk = 0;
        G.L.action = which == WALKDOWN || which == WALKUP ? LA_CLIMBCOVERBOTTOM : LA_CLIMBCOVERTOP;
        int cx = fx_toi(L->x) & 0xF0, cy = fx_toi(L->y) & 0xF0;
        G.L.climb_cover_x = FX(cx);
        G.L.climb_cover_y = FX(which == WALKDOWN ? cy + 16 : which == WALKUP2 ? cy - 16 : cy);
        list_clear(&G.guys);
        list_clear(&G.chainlinks);
        list_clear(&G.Lwpns);
        list_clear(&G.Ewpns);
        list_clear(&G.items_list);
        t->pc = 1;
        t->a[1] = 0;
    }
    if (t->a[1] < 64) {
        int i = t->a[1]++;
        linkstep();
        if (which == WALKDOWN || which == WALKDOWN2) {
            if ((i & 3) == 3)
                L->y += FX(1);
        } else if ((i & 3) == 0) {
            L->y -= FX(1);
        }
        draw_screen();
        return YIELD;
    }
    if (which == WALKUP || which == WALKUP2) {
        map_bkgsfx();
        loadside_from_dir();
    }
    G.L.action = LA_NONE;
    return DONE;
}

/* ── blackscr, fade, openscreen ──────────────────────────────────────── */

static int t_black(ZcTask *t)
{
    if (t->a[0] <= 0)
        return DONE;
    memset(framebuf, 0, ZC210_W * ZC210_H);
    if (t->a[1])
        putsubscr();
    --t->a[0];
    return YIELD;
}

static void fade_to_black(int pos, int from, int to)
{
    /* fade_interpolate(RAMpal, black_palette, RAMpal, pos, from, to) */
    for (int c = from; c <= to; c++)
        for (int k = 0; k < 3; k++)
            G.pal[c][k] = (uint8_t)(G.pal[c][k] * (63 - pos) / 64);
}

/* a: level, blackall, fromblack, total; i, cx */
static int t_fade(ZcTask *t)
{
    int *a = t->a;
    int level = a[0];
    bool blackall = a[1], fromblack = a[2];
    bool qfade = zc_rule(Q, qr_FADE);
    if (t->pc == 0) {
        a[4] = 0;
        a[5] = fromblack ? 30 : 0;
        t->pc = 1;
    }
    if (a[4] > 30)
        return DONE;
    int cx = a[5];
    if (qfade) {
        int dpos = (cx << 6) / 30;
        int lpos = dpos < (blackall ? 64 : 32) ? dpos : (blackall ? 64 : 32);
        int last = 5 * 16 - 1;
        if (zc_rule(Q, qr_FADECS5)) {
            last += 16;
            loadpalset(5, 5);
        }
        loadlvlpal(level);
        const uint8_t *si = Q->colordata + (size_t)(level * 13 + 15 + 4) * 16 * 3;
        for (int i = 0; i < 16; i++) {
            int light = si[0] + si[1] + si[2];
            si += 3;
            fade_to_black(light ? lpos : dpos, 2 * 16 + i, 2 * 16 + i);
        }
        fade_to_black(dpos, 3 * 16, last);
    } else {
        switch (cx) {
        case 0:  loadlvlpal(level); break;
        case 10: loadfadepal(level * 13 + 15 + 4); break;
        case 20: loadfadepal(level * 13 + 15 + 7); break;
        case 30:
            if (blackall)
                memset(G.pal[2 * 16], 0, 3 * 16 * 3);
            else
                loadfadepal(level * 13 + 15 + 10);
            break;
        }
    }
    if (!zc_rule(Q, qr_NOLEVEL3FIX) && level == 3)
        memcpy(G.pal[6 * 16 + 2], nes_pal + 0x37 * 3, 3);
    putsubscr();
    a[4] += qfade ? 2 : 1;
    a[5] += fromblack ? -1 : 1;
    if (qfade)
        a[5] += fromblack ? -1 : 1;
    return YIELD;
}

/* draw_fuzzy: the screen kept (zapout's right half of scrollbuf: G.fxbuf)
 * in blocks of fuzz pixels */
static void draw_fuzzy(int fuzz)
{
    if (fuzz < 1)
        fuzz = 1;
    int xstep = 128 % fuzz;
    if (xstep > 0)
        xstep = fuzz - xstep;
    int ystep = 112 % fuzz;
    if (ystep > 0)
        ystep = fuzz - ystep;
    bool firsty = true;
    for (int y = 0; y < 224;) {
        const uint8_t *start = &G.fxbuf[y * 256];
        for (int dy = 0; dy < ystep && dy + y < 224; dy++) {
            const uint8_t *si = start;
            uint8_t *di = &framebuf[(y + dy) * ZC210_W];
            int i = xstep;
            bool firstx = true;
            for (int dx = 0; dx < 256; dx++) {
                *(di++) = si < G.fxbuf + 256 * 224 ? *si : 0;
                if (++i >= fuzz) {
                    if (!firstx) {
                        si += fuzz;
                    } else {
                        si += fuzz - xstep;
                        firstx = false;
                    }
                    i = 0;
                }
            }
        }
        if (!firsty) {
            y += fuzz;
        } else {
            y += ystep;
            ystep = fuzz;
            firsty = false;
        }
    }
}

/* zapout (a[0] 0: the screen as it is, fuzzier) and zapin (1: the new
 * screen, less fuzzy).  a[1]: the step */
static int t_zap(ZcTask *t)
{
    int *a = t->a;
    if (t->pc == 0) {
        if (a[0]) {
            draw_screen();
            putsubscr();
        }
        memcpy(G.fxbuf, framebuf, 256 * 224);
        a[1] = a[0] ? 24 : 1;
        t->pc = 1;
    }
    if (a[0] ? a[1] < 1 : a[1] > 24)
        return DONE;
    draw_fuzzy(a[1]);
    a[1] += a[0] ? -1 : 1;
    return YIELD;
}

/* wavyout (a[0] 0) and wavyin (1): the playfield's rows waved, the
 * colours whiter (out) or less white (in).  a[1]: i */
static int t_wavy(ZcTask *t)
{
    int *a = t->a;
    if (t->pc == 0) {
        draw_screen();
        putsubscr();
        memcpy(G.fxbuf, framebuf, 256 * 224);
        if (a[0]) {
            loadfullpal();
            loadlvlpal(Q->dmaps[G.dmap].color);
            ringcolor();
        }
        a[1] = 0;
        t->pc = 1;
    }
    int i = a[1];
    if (i >= 168) {
        G.wavepal = 0;
        return DONE;
    }
    /* palpos: 0, 4, ... out; 168, 164, ... in */
    G.wavepal = a[0] ? 168 - i : i;
    memcpy(framebuf, G.fxbuf, 256 * 224);
    for (int j = 0; j < 168; j++) {
        int ofs = 0;
        if ((a[0] ? j < 167 - i : j < i) && (j & 1))
            ofs = (int)(zc_sin((double)(i + j) * 2 * 3.14159265358979323846 / 168.0) * 8);
        uint8_t *d = &framebuf[(j + 56) * ZC210_W];
        const uint8_t *src = &G.fxbuf[(j + 56) * 256];
        for (int k = 0; k < 256; k++) {
            int sx = k + ofs;
            d[k] = sx >= 0 && sx < 256 ? src[sx] : 0;
        }
    }
    a[1] += 4;
    return YIELD;
}

static int t_open(ZcTask *t)
{
    if (t->pc == 0) {
        /* (COOLSCROLL's round opening: drawn as the plain one) */
        G.L.dontdraw = true;
        G.show_subscreen_dmap_dots = G.show_subscreen_numbers = false;
        G.show_subscreen_items = G.show_subscreen_life = false;
        t->a[0] = 0;
        t->pc = 1;
    }
    if (t->a[0] < 80) {
        int i = t->a[0]++;
        draw_screen();
        putsubscr();
        int x = 128 - (((i * 128 / 80) / 8) * 8);
        if (x > 0) {
            rectfill(&fb_bmp, 0, 56, x, 223, 0);
            rectfill(&fb_bmp, 256 - x, 56, 255, 223, 0);
        }
        return YIELD;
    }
    G.L.dontdraw = false;
    G.show_subscreen_items = G.show_subscreen_dmap_dots = true;
    return DONE;
}

/* ── checkspecial ───────────────────────────────────────────────────── */

/* LinkClass::checkspecial: true if it's started going somewhere (the
 * caller returns CALL) */
bool link_checkspecial(void)
{
    ZcSprite *L = &G.link;
    link_checktouchblk();
    bool hasmainguy = hasMainGuy();
    if (!(G.loaded_enemies && !hasmainguy)) {
        G.did_secret = false;
    } else {
        /* the enemies beaten */
        if (list_idCount(&G.guys, eTRAP))
            setmapflag(mTMPNORET);
        if (G.hasitem) {
            int item = G.tmpscr0.item;
            if (getmapflag0())
                item = 0;
            if (item) {
                if (G.hasitem == 1)
                    sfx1(SFX_CLEARED);
                additem(G.tmpscr0.itemx, G.tmpscr0.itemy + 1, item,
                        ipONETIME + ipBIGRANGE +
                        ((item == iTriforce || (G.tmpscr0.flags3 & fHOLDITEM)) ? ipHOLDUP : 0));
            }
            G.hasitem = 0;
        }
        if (!G.did_secret && (G.tmpscr0.flags2 & fCLEARSECRET)) {
            hidden_entrance(0, true, true);
            if (!G.nosecretsounds)
                sfx1(SFX_SECRET);
            G.did_secret = true;
        }
    }
    /* the doors */
    bool has_shutters = false;
    for (int i = 0; i < 4; i++)
        if (G.tmpscr0.door[i] == ZC_D_SHUTTER)
            has_shutters = true;
    if (has_shutters) {
        if (G.opendoors == 0 && G.loaded_enemies) {
            if (!(G.tmpscr0.flags & fSHUTTERS) && !hasmainguy)
                G.opendoors = 12;
        } else if (G.opendoors < 0) {
            ++G.opendoors;
        } else if (--G.opendoors == 0) {
            openshutters();
        }
    }
    if (G.loaded_enemies && (G.tmpscr0.enemyflags & efBOSS) && !hasmainguy) {
        G.lvlitems[G.level] |= liBOSS;
        stop_sfx(SFX_ROAR);
        stop_sfx(SFX_VADER);
        stop_sfx(SFX_DODONGO);
    }
    /* standing on the warp he came out of */
    int x = fx_toi(L->x), y = fx_toi(L->y);
    if ((y & 0xF8) == G.L.warpy && L->x == FX(G.L.warpx))
        return false;
    G.L.warpy = 255;
    if ((y & 7) || (x & 7))
        return false;
    int flag = MAPFLAG(x, y), type = COMBOTYPE(x, y);
    if (flag == mfFAIRY) {
        link_fairycircle();
        return false;
    }
    if (flag == mfZELDA) {          /* saved_Zelda */
        G.is_playing = false;
        G.L.action = LA_WON;
        G.L.hclk = 0;
        L->x = FX(136);
        L->y = FX(isdungeon() && G.scr < 128 ? 75 : 73);
        L->dir = LEFT;
        return false;
    }
    if (x & 15) {
        if (COMBOTYPE(x, y) != COMBOTYPE(x + 8, y) && COMBOTYPE(x, y) != cPIT &&
            COMBOTYPE(x + 8, y) != cPIT)
            return false;
        if (COMBOTYPE(x + 8, y + 8) == cPIT)
            type = cPIT;
    }
    if (y & 15) {
        if (COMBOTYPE(x, y) != COMBOTYPE(x, y + 8) && COMBOTYPE(x, y + 8) != cPIT)
            return false;
        if (COMBOTYPE(x, y + 8) == cPIT)
            type = cPIT;
    }
    if (type == cTRIGNOFLAG || type == cTRIGFLAG) {
        if (type == cTRIGFLAG && !isdungeon()) {
            setmapflag(mSECRET);
            hidden_entrance(0, true, false);
        } else {
            hidden_entrance(0, true, true);
        }
    }
    if (type != cCAVE && type != cCAVE2 && type != cSTAIR && type != cPIT && type != cSWIMWARP &&
        !(type == cDIVEWARP && G.L.diveclk > 30)) {
        switch (flag) {
        case mfDIVE_ITEM:
            if (G.L.diveclk > 30 && !getmapflag0()) {
                additem(x, y, G.tmpscr0.catchall, ipONETIME + ipBIGRANGE + ipHOLDUP + ipNODRAW);
                if (!G.nosecretsounds)
                    sfx1(SFX_SECRET);
            }
            return false;
        case mfRAFT:
        case mfRAFT_BRANCH:
            if (current_item(itype_raft) >= i_raft && G.L.action != LA_RAFTING &&
                G.L.action != LA_SWIMHIT && G.L.action != LA_GOTHIT && type == cDOCK &&
                isRaftFlag(link_nextflag(x, y, L->dir))) {
                G.L.action = LA_RAFTING;
                if (!G.nosecretsounds)
                    sfx1(SFX_SECRET);
            }
            return false;
        default:
            return false;
        }
    }
    push(T_SPECIAL)->a[0] = type;
    return true;
}

/* The rest of checkspecial: a frame, then down the stairs, then the warp */
static int t_special(ZcTask *t)
{
    int type = t->a[0];
    ZcSprite *L = &G.link;
    switch (t->pc) {
    case 0:
        draw_screen();
        t->pc = 1;
        return YIELD;
    case 1:
        t->pc = 2;
        if (type == cCAVE) {
            music_stop();
            walkdown();
            return CALL;
        }
        if (type == cCAVE2) {
            music_stop();
            walkup2();
            return CALL;
        }
        /* fall through */
    case 2:
        if (type == cPIT) {
            G.didpit = true;
            G.pitx = fx_toi(L->x);
            G.pity = fx_toi(L->y);
        }
        t->pc = 3;
        if (G.level == 0 && G.scr == 129 && type == cSTAIR) {
            /* "take any road you want" */
            int x = fx_toi(L->x);
            int dw = x < 112 ? 1 : x > 136 ? 3 : 2;
            int code = warpcode(G.dmap, G.homescr, dw);
            if (code != -1) {
                G.dmap = code >> 8;
                G.level = Q->dmaps[G.dmap].level;
                G.map = Q->dmaps[G.dmap].map;
                G.homescr = (code & 0xFF) + Q->dmaps[G.dmap].xoff;
                if (!isdungeon())
                    setmapflag(mSECRET);
            }
            link_exitcave();
            return CALL;
        }
        link_dowarp(0);
        return CALL;
    default:
        return DONE;
    }
}

/* WARPCODE (maps.cpp): a warp room's way out, dmap << 8 | screen, or -1 */
int warpcode(int dmap, int scr, int dw)
{
    const ZcDMap *d = &Q->dmaps[dmap];
    if (d->map >= Q->map_count || scr < 0 || scr >= ZC_MAPSCRS)
        return -1;
    const ZcScreen *s = &Q->screens[d->map * ZC_MAPSCRS + scr];
    if (s->room != rWARP)
        return -1;
    int ring = s->catchall;
    int size = Q->warprings[ring & 7].size;
    int index = -1;
    for (int i = 0; i < size; i++)
        if (dmap == Q->warprings[ring & 7].dmap[i] &&
            scr == Q->warprings[ring & 7].scr[i] + ((Q->dmaps[dmap].type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : Q->dmaps[dmap].xoff)) {
            index = i;
            break;
        }
    if (index == -1)
        return -1;
    index = (index + dw) % size;
    return (Q->warprings[ring & 7].dmap[index] << 8) + Q->warprings[ring & 7].scr[index];
}

/* ── dowarp ──────────────────────────────────────────────────────────── */

/* where he is, if he came down a pit */
static void from_pit(void)
{
    if (G.didpit) {
        G.didpit = false;
        G.link.x = FX(G.pitx);
        G.link.y = FX(G.pity);
    }
}

/* facing in, from the edge he's at */
static void face_in(void)
{
    ZcSprite *L = &G.link;
    if (L->x == 0) L->dir = RIGHT;
    if (L->x == FX(240)) L->dir = LEFT;
    if (L->y == 0) L->dir = DOWN;
    if (L->y == FX(160)) L->dir = UP;
}

static bool cave_above(void)
{
    int x = fx_toi(G.link.x), y = fx_toi(G.link.y);
    int t = Q->combos[MAPDATA(x, y - 16)].type;
    return t == cCAVE || t == cCAVE2;
}

/* a: type; wtype, wdmap, wscr, intradmap */
/* selectWlevel: the whistle's next level with a triforce piece (d: which
 * way; 0: this one, if it has) */
static int select_wlevel(int d)
{
    if (TriforceCount() == 0)
        return 0;
    int l = G.wlevel & 7;
    do {
        if (d == 0 && (G.lvlitems[l + 1] & liTRIFORCE))
            break;
        else if (d < 0)
            l = l == 0 ? 7 : l - 1;
        else
            l = l == 7 ? 0 : l + 1;
    } while (!(G.lvlitems[l + 1] & liTRIFORCE));
    G.wlevel = l;
    return l;
}

enum { W_TYPE, W_WTYPE, W_DMAP, W_SCR, W_INTRA, W_C };

static int t_warp(ZcTask *t)
{
    int *a = t->a;
    ZcSprite *L = &G.link;
    const ZcDMap *D;
    switch (t->pc) {
    case 0: {
        const ZcScreen *s = G.scr < 128 ? &G.tmpscr0 : &G.tmpscr1;
        switch (a[W_TYPE]) {
        case 0:  a[W_WTYPE] = s->tilewarptype; a[W_DMAP] = s->tilewarpdmap; a[W_SCR] = s->tilewarpscr; break;
        case 1:  a[W_WTYPE] = s->sidewarptype; a[W_DMAP] = s->sidewarpdmap; a[W_SCR] = s->sidewarpscr; break;
        default: {                  /* the whistle */
            a[W_WTYPE] = wtWHISTLE;
            int level = 0;
            if (G.L.blowcnt == 0)
                level = select_wlevel(0);
            else
                for (int i = 0; i < abs(G.L.blowcnt); i++)
                    level = select_wlevel(G.L.blowcnt);
            a[W_DMAP] = Q->windwarp[level][0];
            a[W_SCR] = Q->windwarp[level][1];
        }
        }
        a[W_INTRA] = a[W_DMAP] == G.dmap;
        switch (a[W_WTYPE]) {
        case wtCAVE:
            ALLOFF();
            G.homescr = G.scr;
            G.scr = 0x80;
            if (G.level == 0) {     /* a cave */
                music_stop();
                kill_sfx();
                if (G.tmpscr0.room == rWARP)
                    G.scr = 0x81;
                loadlvlpal(10);
                t->pc = 10;
                blackscr(30, G.COOLSCROLL && cave_above() ? false : true);
                return CALL;
            }
            /* an item room */
            stop_sfx(SFX_ROAR);
            stop_sfx(SFX_VADER);
            stop_sfx(SFX_DODONGO);
            draw_screen();
            t->pc = 20;
            fade(Q->dmaps[G.dmap].color, true, false, false);
            return CALL;
        case wtPASS:
            stop_sfx(SFX_ROAR);
            stop_sfx(SFX_VADER);
            stop_sfx(SFX_DODONGO);
            ALLOFF();
            G.homescr = G.scr;
            G.scr = 0x81;
            draw_screen();
            t->pc = 30;
            fade(Q->dmaps[G.dmap].color, true, false, false);
            return CALL;
        case wtEXIT:
            ALLOFF();
            music_stop();
            kill_sfx();
            t->pc = 40;
            blackscr(30, false);
            return CALL;
        case wtSCROLL:
            a[W_C] = Q->dmaps[G.dmap].color;
            G.map = Q->dmaps[a[W_DMAP]].map;
            t->pc = 50;
            if (lighting_t(4))
                return CALL;
            goto scroll;
        case wtWHISTLE:
            G.map = Q->dmaps[a[W_DMAP]].map;
            t->pc = 60;
            scrollscr(RIGHT, a[W_SCR] + Q->dmaps[a[W_DMAP]].xoff, a[W_DMAP]);
            return CALL;
        case wtIWARP:
        case wtIWARPBLK:
        case wtIWARPOPEN:
        case wtIWARPZAP:
        case wtIWARPWAVE:
            if (!(G.tmpscr0.flags3 & fIWARPFULLSCREEN)) {
                ALLOFF();
                kill_sfx();
            }
            t->pc = 70;
            if (a[W_WTYPE] == wtIWARPZAP) {
                push(T_ZAP)->a[0] = 0;          /* zapout */
                return CALL;
            }
            if (a[W_WTYPE] == wtIWARPWAVE) {
                push(T_WAVY)->a[0] = 0;         /* wavyout */
                return CALL;
            }
            if (a[W_WTYPE] != wtIWARP) {
                blackscr(30, G.COOLSCROLL && cave_above() ? false : true);
                return CALL;
            }
            goto iwarp;
        default:
            return DONE;            /* wtNOWARP */
        }
    }

    /* the cave */
    case 10:
        loadscr(0, G.scr, UP);
        loadscr(1, G.homescr, UP);
        put_screen(&G.tmpscr0, 0, 0);
        L->dir = UP;
        L->x = FX(112);
        L->y = FX(160);
        from_pit();
        link_reset_hookshot();
        t->pc = 90;
        stepforward(6);
        return CALL;

    /* the item room */
    case 20:
        t->pc = 21;
        blackscr(30, true);
        return CALL;
    case 21:
        loadscr(0, G.scr, DOWN);
        loadscr(1, G.homescr, -1);
        G.L.dontdraw = true;
        draw_screen();
        t->pc = 22;
        fade(11, true, true, false);
        return CALL;
    case 22:
        L->dir = DOWN;
        L->x = FX(48);
        L->y = 0;
        from_pit();
        link_reset_hookshot();
        G.L.dontdraw = false;
        t->pc = 90;
        stepforward(18);
        return CALL;

    /* the passageway */
    case 30:
        t->pc = 31;
        blackscr(30, true);
        return CALL;
    case 31:
        loadscr(0, G.scr, DOWN);
        loadscr(1, G.homescr, -1);
        G.L.dontdraw = true;
        draw_screen();
        t->pc = 32;
        fade(11, true, true, false);
        return CALL;
    case 32: {
        int warpscr = a[W_SCR] + Q->dmaps[G.dmap].xoff;
        L->dir = DOWN;
        L->x = FX(48);
        if ((G.homescr & 15) > (warpscr & 15))
            L->x = FX(192);
        if ((G.homescr & 15) == (warpscr & 15) && (G.scr >> 4) > (warpscr >> 4))
            L->x = FX(192);
        from_pit();
        G.L.warpx = fx_toi(L->x);
        L->y = 0;
        link_reset_hookshot();
        G.L.dontdraw = false;
        t->pc = 33;
        stepforward(18);
        return CALL;
    }
    case 33:
        G.newscr_clk = G.frame;
        G.activated_timed_warp = false;
        goto tail;

    /* the way in or out of a dungeon */
    case 40: {
        G.dmap = a[W_DMAP];
        D = &Q->dmaps[G.dmap];
        G.level = D->level;
        G.map = D->map;
        loadfullpal();
        ringcolor();
        loadlvlpal(D->color);
        G.lastentrance_dmap = G.dmap;
        G.homescr = G.scr = a[W_SCR] + ((D->type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : D->xoff);
        if (G.level)
            G.lastentrance = G.scr;
        else
            G.lastentrance = D->cont + ((D->type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : D->xoff);
        loadscr(0, G.scr, -1);
        if (G.level) {
            L->x = FX(G.tmpscr0.warparrivalx);
            L->y = FX(G.tmpscr0.warparrivaly);
        } else {
            L->x = FX(G.tmpscr0.warpreturnx);
            L->y = FX(G.tmpscr0.warpreturny);
        }
        from_pit();
        L->dir = DOWN;
        face_in();
        if (G.level)
            for (int i = 0; i < 128; i++) {     /* the enemies killed: back */
                G.game_guys[(G.map << 7) + i] = 0;
                G.maps[(G.map << 7) + i] &= (uint16_t)~mTMPNORET;
            }
        markBmap(L->dir ^ 1);
        link_reset_hookshot();
        if (isdungeon()) {
            t->pc = 41;
            openscreen();
            return CALL;
        }
        t->pc = 42;
        if (!G.COOLSCROLL) {
            openscreen();
            return CALL;
        }
    }
        /* fall through */
    case 42: {
        int x = fx_toi(L->x), y = fx_toi(L->y);
        t->pc = 44;
        if (Q->combos[MAPDATA(x, y - 16)].type == cCAVE) {
            put_screen(&G.tmpscr0, 0, 0);
            walkup();
            return CALL;
        }
        if (Q->combos[MAPDATA(x, y + 16)].type == cCAVE2) {
            put_screen(&G.tmpscr0, 0, 0);
            walkdown2();
            return CALL;
        }
        if (G.COOLSCROLL) {
            openscreen();
            return CALL;
        }
        goto exit_tail;
    }
    case 41:
        t->pc = 44;
        stepforward(12);
        return CALL;
    case 44:
    exit_tail:
        G.show_subscreen_life = G.show_subscreen_numbers = true;
        play_DmapMusic();
        G.currcset = Q->dmaps[G.dmap].color;
        dointro();
        G.L.warpx = fx_toi(L->x);
        G.L.warpy = fx_toi(L->y);
        for (int i = 0; i < 6; i++)
            G.visited[i] = -1;
        goto tail;

    /* a scrolling warp */
    case 50:
    scroll:
        t->pc = 51;
        scrollscr(L->dir, a[W_SCR] + Q->dmaps[a[W_DMAP]].xoff, a[W_DMAP]);
        return CALL;
    case 51:
        link_reset_hookshot();
        G.dmap = a[W_DMAP];
        D = &Q->dmaps[G.dmap];
        G.level = D->level;
        G.homescr = G.scr = a[W_SCR] + ((D->type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : D->xoff);
        if (!a[W_INTRA] && !zc_rule(Q, qr_NOSCROLLCONTINUE)) {
            if (G.level)
                G.lastentrance = G.scr;
            else
                G.lastentrance = D->cont + ((D->type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : D->xoff);
            G.lastentrance_dmap = a[W_DMAP];
        }
        if (D->color != a[W_C])
            loadlvlpal(D->color);
        play_DmapMusic();
        G.currcset = D->color;
        dointro();
        goto tail;

    /* the whistle's whirlwind */
    case 60: {
        link_reset_hookshot();
        G.dmap = a[W_DMAP];
        G.level = Q->dmaps[G.dmap].level;
        loadlvlpal(Q->dmaps[G.dmap].color);
        play_DmapMusic();
        G.currcset = Q->dmaps[G.dmap].color;
        dointro();
        G.L.action = LA_INWIND;
        ZcSprite *w = spr_new();
        wpn_init(w, 0, FX(G.tmpscr0.warparrivaly), wWind, 1, 0, RIGHT);
        list_add(&G.Lwpns, w);
        G.L.whirlwind = 255;
        goto tail;
    }

    /* insta-warps */
    case 70:
    iwarp: {
        int c = Q->dmaps[G.dmap].color;
        G.dmap = a[W_DMAP];
        D = &Q->dmaps[G.dmap];
        G.level = D->level;
        G.map = D->map;
        ringcolor();
        if (D->color != c)
            loadlvlpal(D->color);
        G.homescr = G.scr = a[W_SCR] + D->xoff;
        loadscr(0, G.scr, -1);
        put_screen(&G.tmpscr0, 0, 0);
        L->x = FX(G.tmpscr0.warpreturnx);
        L->y = FX(G.tmpscr0.warpreturny);
        from_pit();
        face_in();
        markBmap(L->dir ^ 1);
        t->pc = 72;
        if (a[W_WTYPE] == wtIWARPZAP) {
            push(T_ZAP)->a[0] = 1;              /* zapin */
            return CALL;
        }
        if (a[W_WTYPE] == wtIWARPWAVE) {
            push(T_WAVY)->a[0] = 1;             /* wavyin */
            return CALL;
        }
    }
        /* fall through */
    case 72: {
        int x = fx_toi(L->x), y = fx_toi(L->y);
        t->pc = 71;
        if (Q->combos[MAPDATA(x, y - 16)].type == cCAVE) {
            put_screen(&G.tmpscr0, 0, 0);
            walkup();
            return CALL;
        }
        if (Q->combos[MAPDATA(x, y + 16)].type == cCAVE2) {
            put_screen(&G.tmpscr0, 0, 0);
            walkdown2();
            return CALL;
        }
        if (a[W_WTYPE] == wtIWARPOPEN) {
            openscreen();
            return CALL;
        }
    }
        /* fall through */
    case 71:
        G.show_subscreen_life = G.show_subscreen_numbers = true;
        play_DmapMusic();
        G.currcset = Q->dmaps[G.dmap].color;
        dointro();
        G.L.warpx = fx_toi(L->x);
        G.L.warpy = fx_toi(L->y);
        goto tail;

    case 90:                        /* (after the cave's and item room's steps) */
    tail: {
        if (G.L.action != LA_RAFTING && iswater(MAPDATA(fx_toi(L->x), fx_toi(L->y) + 8)) &&
            current_item(itype_flippers) && G.L.action != LA_INWIND) {
            G.L.hopclk = 0xFF;
            G.L.action = LA_SWIMMING;
        }
        G.newscr_clk = G.frame;
        G.activated_timed_warp = false;
        eat_buttons();
        G.L.attackclk = 0;
        G.L.didstuff = 0;
        map_bkgsfx();
        loadside_from_dir();
        G.whistleclk = -1;
        D = &Q->dmaps[G.dmap];
        int wtype = a[W_WTYPE];
        if ((D->type & dmfCONTINUE) || G.dmap == 0) {
            int cont = D->cont + ((D->type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : D->xoff);
            if (G.level) {
                if (wtype == wtEXIT || (wtype == wtSCROLL && !a[W_INTRA])) {
                    if (wtype != wtSCROLL || !zc_rule(Q, qr_NOSCROLLCONTINUE))
                        G.continue_scrn = G.homescr;
                } else if (G.dmap != G.continue_dmap) {
                    G.continue_scrn = cont;
                }
            } else {
                G.continue_scrn = cont;
            }
            G.continue_dmap = G.dmap;
            G.lastentrance_dmap = G.dmap;
            G.lastentrance = G.continue_scrn;
        }
        return DONE;
    }
    }
    return DONE;
}

/* ── exitcave, stepout ───────────────────────────────────────────────── */

static int t_exitcave(ZcTask *t)
{
    ZcSprite *L = &G.link;
    switch (t->pc) {
    case 0:
        G.scr = G.homescr;
        loadscr(0, G.scr, 255);
        L->x = FX(G.tmpscr0.warpreturnx);
        L->y = FX(G.tmpscr0.warpreturny);
        from_pit();
        if (L->x + L->y == 0)
            L->x = L->y = FX(80);
        t->pc = 1;
        blackscr(30, G.COOLSCROLL && cave_above() ? false : true);
        return CALL;
    case 1:
        ringcolor();
        loadlvlpal(Q->dmaps[G.dmap].color);
        t->pc = 2;
        if (lighting_t(2))
            return CALL;
        /* fall through */
    case 2: {
        music_stop();
        kill_sfx();
        ALLOFF();
        put_screen(&G.tmpscr0, 0, 0);
        int x = fx_toi(L->x), y = fx_toi(L->y);
        t->pc = 3;
        if (Q->combos[MAPDATA(x, y - 16)].type == cCAVE) {
            walkup();
            return CALL;
        }
        if (Q->combos[MAPDATA(x, y + 16)].type == cCAVE2) {
            walkdown2();
            return CALL;
        }
    }
        /* fall through */
    case 3:
        G.show_subscreen_life = G.show_subscreen_numbers = true;
        play_DmapMusic();
        G.currcset = Q->dmaps[G.dmap].color;
        dointro();
        G.newscr_clk = G.frame;
        G.activated_timed_warp = false;
        L->dir = DOWN;
        G.L.warpx = fx_toi(L->x);
        G.L.warpy = fx_toi(L->y);
        eat_buttons();
        G.L.didstuff = 0;
        map_bkgsfx();
        loadside_from_dir();
        return DONE;
    }
    return DONE;
}

static int t_stepout(ZcTask *t)
{
    ZcSprite *L = &G.link;
    switch (t->pc) {
    case 0:
        ALLOFF();
        draw_screen();
        t->pc = 1;
        fade(11, true, false, false);
        return CALL;
    case 1:
        t->pc = 2;
        blackscr(30, true);
        return CALL;
    case 2:
        ringcolor();
        if (G.scr == 129 && L->x != FX(G.L.warpx)) {
            G.dmap = G.tmpscr1.tilewarpdmap;
            G.map = Q->dmaps[G.dmap].map;
            G.level = Q->dmaps[G.dmap].level;
            G.homescr = G.tmpscr1.tilewarpscr + Q->dmaps[G.dmap].xoff;
        }
        G.scr = G.homescr;
        loadscr(0, G.scr, 255);
        draw_screen();
        t->pc = 3;
        fade(Q->dmaps[G.dmap].color, true, true, false);
        return CALL;
    case 3:
        L->x = FX(G.tmpscr0.warpreturnx);
        L->y = FX(G.tmpscr0.warpreturny);
        from_pit();
        if (L->x + L->y == 0)
            L->x = L->y = FX(80);
        L->dir = DOWN;
        G.newscr_clk = G.frame;
        G.activated_timed_warp = false;
        G.L.didstuff = 0;
        G.L.warpx = G.L.warpy = 0;
        eat_buttons();
        markBmap(-1);
        map_bkgsfx();
        loadside_from_dir();
        return DONE;
    }
    return DONE;
}

/* ── Starting: init_game, cont_game, restart_level ───────────────────── */

/* their common start: the screen, Link, the palette */
static void start_screen(void)
{
    for (int i = 0; i < 6; i++)
        G.visited[i] = -1;
    ALLOFF();
    G.whistleclk = -1;
    G.currcset = Q->dmaps[G.dmap].color;
    G.darkroom = false;
    loadscr(0, G.scr, UP);
    put_screen(&G.tmpscr0, 0, 0);
}

static void reset_some(void)
{
    G.didpit = false;
    LinkUnfreeze();
    link_reset_hookshot();
    link_reset_ladder();
    G.linkedmsgclk = 0;
    G.blockmoving = false;
    G.add_asparkle = G.add_bsparkle = 0;
    G.add_df1asparkle = G.add_df1bsparkle = false;
    G.add_nl1asparkle = G.add_nl1bsparkle = false;
    G.add_nl2asparkle = G.add_nl2bsparkle = false;
}

/* T_START: a: 0 init_game, 1 cont_game, 2 restart_level, 3 netplay's
 * respawn (beside another player: no step forward into the room) */
static int t_start(ZcTask *t)
{
    switch (t->pc) {
    case 0:
        t->pc = 1;
        if (lighting_t(2))
            return CALL;
        /* fall through */
    case 1:
        map_bkgsfx();
        t->pc = 2;
        openscreen();
        return CALL;
    case 2:
        G.show_subscreen_numbers = G.show_subscreen_life = true;
        dointro();
        loadguys();
        t->pc = 3;
        if (isdungeon() && t->a[0] != 3 && (t->a[0] != 0 || G.dmap > 0)) {
            stepforward(12);
            return CALL;
        }
        /* fall through */
    case 3:
        play_DmapMusic();
        if (t->a[0] != 0) {
            G.newscr_clk = G.frame;
            G.activated_timed_warp = false;
        }
        return DONE;
    }
    return DONE;
}

static void set_life_on_continue(void)
{
    const ZcInit *z = &Q->init;
    if (zc_bit(z->misc, idM_CONTPERCENT))
        G.life = ((G.maxlife * z->cont_heart / 100) / HP_PER_HEART) * HP_PER_HEART;
    else
        G.life = z->cont_heart * HP_PER_HEART;
}

/* cont_game: after game over, at the last entrance */
void cont_game(void)
{
    reset_some();
    G.np_dead = false;
    G.np_respawn = -1;
    G.dmap = G.lastentrance_dmap;
    G.homescr = G.scr = G.lastentrance;
    G.map = Q->dmaps[G.dmap].map;
    G.level = Q->dmaps[G.dmap].level;
    if (G.level == 0)
        G.lvlitems[9] &= ~liBOSS;
    start_screen();
    loadfullpal();
    ringcolor();
    loadlvlpal(Q->dmaps[G.dmap].color);
    link_init();
    set_life_on_continue();
    if (zc_rule(Q, qr_CONTFULL))
        G.life = G.maxlife;
    G.is_playing = true;
    push(T_START)->a[0] = 1;
}

/* restart_level: back to the level's entrance (a wall master, the
 * whirlwind's enemy kind) */
void restart_level(void)
{
    ZcTask *t = push(T_START);
    t->a[0] = 2;
    t->pc = 10;                     /* the black screen first */
}

static int t_restart(ZcTask *t)
{
    switch (t->pc) {
    case 10:
        t->pc = 11;
        blackscr(16, true);
        return CALL;
    case 11: {
        const ZcDMap *D;
        if (G.level) {
            G.dmap = G.lastentrance_dmap;
            G.homescr = G.scr = G.lastentrance;
        } else {
            D = &Q->dmaps[G.dmap];
            G.homescr = G.scr = D->cont + ((D->type & dmfTYPE) == ZC_DM_OVERWORLD ? 0 : D->xoff);
        }
        G.map = Q->dmaps[G.dmap].map;
        G.level = Q->dmaps[G.dmap].level;
        start_screen();
        loadfullpal();
        ringcolor();
        loadlvlpal(Q->dmaps[G.dmap].color);
        link_init();
        t->pc = 0;
        return t_start(t);
    }
    }
    return t_start(t);
}

/* ── Game over ───────────────────────────────────────────────────────── */

static void red_shift(void)
{
    const int tnum = 176;
    for (int i = 2 * 16; i < 4 * 16; i++) {
        int r = (i - 2 * 16) << 1;
        G.pal[i + tnum][0] = (uint8_t)r;
        G.pal[i + tnum][1] = (uint8_t)(r >> 3);
        G.pal[i + tnum][2] = (uint8_t)(r >> 4);
    }
    for (int y = 0; y < 168; y++)
        for (int x = 0; x < 256; x++) {
            uint8_t *p = &framebuf[(y + 56) * ZC210_W + x];
            int c = *p;
            int r = (int)(G.pal[c][0] * 0.4 + G.pal[c][1] * 0.6 + G.pal[c][2] * 0.4) >> 1;
            if (r > 31)
                r = 31;
            *p = (uint8_t)(c ? r + tnum + 2 * 16 : 0);
        }
}

static void slide_in_color(int color)
{
    for (int i = 1; i < 16; i += 3) {
        memcpy(G.pal[2 * 16 + i + 2], G.pal[2 * 16 + i + 1], 3);
        memcpy(G.pal[2 * 16 + i + 1], G.pal[2 * 16 + i], 3);
        memcpy(G.pal[2 * 16 + i], nes_pal + color * 3, 3);
    }
}

/* the subscreen as it was when he died (ZC keeps it on the scroll buffer) */
static void gameover_subscr(void)
{
    memcpy(framebuf, G.deadsub, sizeof G.deadsub);
}

static int t_gameover(ZcTask *t)
{
    ZcSprite *L = &G.link;
    int f = t->a[0];
    if (t->pc == 0) {
        G.L.action = LA_NONE;
        G.is_playing = false;
        G.deaths = G.deaths + 1 < 999 ? G.deaths + 1 : 999;
        L->dir = DOWN;
        music_stop();
        kill_sfx();
        G.L.attackclk = G.L.hclk = 0;
        G.L.superman = false;
        list_clear(&G.guys);
        list_clear(&G.items_list);
        list_clear(&G.Ewpns);
        list_clear(&G.Lwpns);
        list_clear(&G.Sitems);
        list_clear(&G.chainlinks);
        list_clear(&G.decorations);
        /* the subscreen, without Link's dot on the map */
        uint8_t dot = Q->colors.link_dot;
        Q->colors.link_dot = 255;
        putsubscr();
        Q->colors.link_dot = dot;
        memcpy(G.deadsub, framebuf, sizeof G.deadsub);
        t->pc = 1;
        f = 0;
    }
    if (f >= 353) {
        G.L.action = LA_NONE;
        G.L.dontdraw = false;
        if (t->pc == 1) {           /* (game_over: the menu) */
            t->pc = 2;
            /* netplay: watch the others till respawned (or they're all
             * down too: then the menu, zc210_net.c) */
            task_push(G.np_players ? T_SPECTATE : T_GOMENU);
            return CALL;
        }
        return DONE;
    }
    if (f < 254) {
        if (f <= 32)
            G.L.hclk = 32 - f;
        if (f >= 62 && f < 138) {
            switch ((f - 62) % 20) {
            case 0:  L->dir = RIGHT; break;
            case 5:  L->dir = UP; break;
            case 10: L->dir = LEFT; break;
            case 15: L->dir = DOWN; break;
            }
            linkstep();
        }
        if (f >= 194 && f < 208) {
            if (f == 194)
                G.L.action = LA_DYING;
            L->cs = Q->weapons[iwDeath].csets & 15;
            L->tile = Q->weapons[iwDeath].tile;
            if (G.BSZ)
                L->tile += (f - 194) / 3;
            else if (f >= 204)
                ++L->tile;
        }
        if (f == 208)
            G.L.dontdraw = true;
        if (zc_rule(Q, qr_FADE)) {
            if (f < 170) {
                if (f < 60) {
                    draw_screen();
                    gameover_subscr();
                }
                if (f == 60)
                    red_shift();
                if (f >= 60 && f <= 169) {
                    draw_screen();
                    gameover_subscr();
                    red_shift();
                }
                if (f >= 139 && f <= 169)
                    fade_to_black((f - 138) << 1, 224, 255);
            } else {
                if (f == 170) {
                    fade_to_black(64, 224, 255);
                    for (int i = 6 * 16; i < 7 * 16; i++) {
                        uint8_t g = (uint8_t)((G.pal[i][0] + G.pal[i][1] + G.pal[i][2]) / 3);
                        G.pal[i][0] = G.pal[i][1] = G.pal[i][2] = g;
                    }
                }
                rectfill(&fb_bmp, 0, 56, 255, 223, 0);
                link_draw(&fb_bmp);
                gameover_subscr();
            }
        } else {
            if (f == 58 || f == 59 || f == 60) {
                int from = f == 59 ? 96 : 0, to = f == 58 ? 96 : 176, cs = f == 60 ? 2 : 3;
                for (int i = from; i < to; i++)
                    G.tmpscr0.cset[i] = (uint8_t)cs;
                for (int j = 0; j < 6; j++)
                    if (G.tmpscr0.layermap[j] > 0)
                        for (int i = from; i < to; i++)
                            G.layer[j].cset[i] = (uint8_t)cs;
            }
            if (f == 60)
                for (int i = 1; i < 16; i += 3) {
                    memcpy(G.pal[2 * 16 + i], nes_pal + 0x17 * 3, 3);
                    memcpy(G.pal[2 * 16 + i + 1], nes_pal + 0x16 * 3, 3);
                    memcpy(G.pal[2 * 16 + i + 2], nes_pal + 0x26 * 3, 3);
                }
            if (f == 139) slide_in_color(0x06);
            if (f == 149) slide_in_color(0x07);
            if (f == 159) slide_in_color(0x0F);
            if (f == 169) {
                slide_in_color(0x0F);
                slide_in_color(0x0F);
            }
            if (f == 170)
                for (int i = 1; i < 16; i += 3) {
                    memcpy(G.pal[6 * 16 + i], nes_pal + 0x10 * 3, 3);
                    memcpy(G.pal[6 * 16 + i + 1], nes_pal + 0x30 * 3, 3);
                    memcpy(G.pal[6 * 16 + i + 2], nes_pal + 0x00 * 3, 3);
                }
            if (f < 169) {
                draw_screen();
                gameover_subscr();
            } else {
                rectfill(&fb_bmp, 0, 56, 255, 223, 0);
                link_draw(&fb_bmp);
                gameover_subscr();
            }
        }
    } else if (f < 350) {
        memset(framebuf, 0, ZC210_W * ZC210_H);
        gameover_subscr();
        textout(&fb_bmp, "GAME OVER", 96, 136, 1, -1);
    } else {
        memset(framebuf, 0, ZC210_W * ZC210_H);
    }
    switch (f) {
    case 0:   sfx(SFX_OUCH, pan(fx_toi(L->x))); break;
    case 60:  sfx1(SFX_SPIRAL); break;
    case 194: sfx1(SFX_MSG); break;
    }
    t->a[0] = f + 1;
    return YIELD;
}

/* ── getBigTri: Ganon's triforce ─────────────────────────────────────── */

void getBigTri(void)
{
    getBigTri_start();
    push(T_BIGTRI);
}

static int t_bigtri(ZcTask *t)
{
    if (getBigTri_frame(t->a[0])) {
        t->a[0]++;
        return YIELD;
    }
    getBigTri_end();
    return DONE;
}

/* ── startwpn's loops: the whistle, a potion ─────────────────────────── */

void link_mode_whistle(void)
{
    ZcTask *t = push(T_WAIT);
    t->a[0] = 150;
    t->a[1] = 1;                    /* then link_whistle_after */
}

static int t_wait(ZcTask *t)
{
    if (t->a[0] > 0) {
        --t->a[0];
        return YIELD;
    }
    if (t->a[1] == 1)
        link_whistle_after();
    return DONE;
}

void link_mode_potion(void)
{
    push(T_POTION);
}

static int t_potion(ZcTask *t)
{
    (void)t;
    if (link_refill()) {
        putsubscr();
        return YIELD;
    }
    select_bwpn(0, 0);
    return DONE;
}

/* ── getTriforce ─────────────────────────────────────────────────────── */

void link_getTriforce(int id)
{
    list_clear(&G.guys);
    list_clear(&G.items_list);
    list_clear(&G.Ewpns);
    list_clear(&G.Lwpns);
    list_clear(&G.Sitems);
    list_clear(&G.chainlinks);
    list_clear(&G.decorations);
    sfx1(SFX_SCALE);
    jukebox(MUSIC_TRIFORCE);
    if (id == iTriforce)
        G.lvlitems[G.level] |= liTRIFORCE;
    ZcTask *t = push(T_TRIFORCE);
    t->a[0] = id;
}

/* a: id; f, x, c */
/* dosubscr: the subscreen scrolls down (3 lines a frame), the B item's
 * chosen until Start, it scrolls back up; the money and a refill go on.
 * a: y, miny (0, or 6 with the cool scroll), the frame it opened */
static int t_subscr(ZcTask *t)
{
    int *a = t->a;
    bool cool = G.COOLSCROLL;
    switch (t->pc) {
    case 0:
        load_sitems();
        pause_sfx(SFX_BRANG);
        adjust_sfx(SFX_ER, 128, false);
        adjust_sfx(SFX_MSG, 128, false);
        memcpy(G.subpf, framebuf + ZC210_PLAYFIELD_Y * ZC210_W, sizeof G.subpf);
        a[1] = cool ? 6 : 0;
        a[0] = 174;
        a[2] = G.frame;
        t->pc = 1;
        /* fall through */
    case 1:                         /* down */
        domoney();
        link_refill();
        draw_active_subscr(a[0], cool, false);
        a[0] -= 3;
        if (a[0] < a[1])
            t->pc = 2;
        return YIELD;
    case 3:                         /* (after a frame of choosing) */
        if (rbtn(ZC210_START)) {
            a[0] = a[1];
            t->pc = 4;
            goto up;
        }
        /* fall through */
    case 2: {                       /* choosing */
        int pos = G.bpos;
        if (rbtn(ZC210_UP))
            select_bwpn(0, -1);
        else if (rbtn(ZC210_DOWN))
            select_bwpn(0, 1);
        else if (rbtn(ZC210_LEFT))
            select_bwpn(-1, 0);
        else if (rbtn(ZC210_RIGHT))
            select_bwpn(1, 0);
        else if (rbtn(ZC210_L))
            select_bwpn(-1, 0);
        else if (rbtn(ZC210_R))
            select_bwpn(1, 0);
        if (pos != G.bpos)
            sfx1(SFX_CHIME);
        domoney();
        link_refill();
        draw_active_subscr(a[1], cool, true);
        t->pc = 3;
        return YIELD;
    }
    case 4:                         /* up */
    up:
        if (a[0] > 174) {
            G.nsitems = 0;
            resume_sfx(SFX_BRANG);
            G.newscr_clk += G.frame - a[2];
            return DONE;
        }
        domoney();
        link_refill();
        draw_active_subscr(a[0], cool, false);
        a[0] += 3;
        return YIELD;
    }
    return DONE;
}

static int t_triforce(ZcTask *t)
{
    int *a = t->a;
    int id = a[0];
    if (t->pc == 1)
        return DONE;
    int f = a[1];
    if (f >= 408 && !zc_music_playing()) {
        G.L.action = LA_NONE;
        G.curtain = 0;
        t->pc = 1;
        link_dowarp(1);
        return CALL;
    }
    if (f == 40) {
        ALLOFF();
        G.L.action = LA_HOLDING2;
    }
    if (f >= 40 && f < 88) {
        uint8_t flash[3] = { 63, 63, (uint8_t)(zc_rule(Q, qr_FADE) ? 0 : 63) };
        int lvl = G.scr < 128 ? Q->dmaps[G.dmap].color : 0xB;
        if (zc_rule(Q, qr_FADE)) {
            if ((f & 3) == 0)
                for (int i = 0; i < 6 * 16; i++)
                    for (int k = 0; k < 3; k++)
                        G.pal[i][k] = (uint8_t)((G.pal[i][k] * (63 - 42) + flash[k] * 42) / 64);
            if ((f & 3) == 2) {
                loadpalset(0, 0);
                loadpalset(1, 1);
                loadpalset(5, 5);
                loadlvlpal(lvl);
            }
        } else {
            if ((f & 7) == 0)
                for (int cs = 2; cs < 5; cs++)
                    for (int i = 1; i < 16; i++)
                        memcpy(G.pal[cs * 16 + i], flash, 3);
            if ((f & 7) == 4) {
                loadlvlpal(lvl);
                loadpalset(5, 5);
            }
        }
    }
    if (id == iTriforce) {
        if (f == 88) {
            G.refill_what = REFILL_ALL;
            link_StartRefill(REFILL_TRIFORCE);
            link_refill();
        }
        if (f == 89 && link_refill())
            --f;
    }
    if (f >= 208 && f < 288) {
        ++a[2];
        switch (++a[3]) {
        case 5:
            a[3] = 0;
            /* fall through */
        case 0:
        case 2:
        case 3:
            ++a[2];
            break;
        }
    }
    domoney();
    if (f < 288)
        G.curtain = a[2] & 0xF8;
    draw_screen();
    a[1] = f + 1;
    return YIELD;
}

/* ── init_game ───────────────────────────────────────────────────────── */

/* zelda.cpp's init_game: the game in G's gamedata (a save's, or a new
 * one's) - from the quest's start with its init data if it's not been
 * played, else where it continues */
void zc_init_game(void)
{
    const ZcInit *z = &Q->init;
    reset_some();
    G.BSZ = zc_rule(Q, qr_BSZELDA);
    setuplinktiles(z->linkwalkstyle);
    G.COOLSCROLL = zc_rule(Q, qr_COOLSCROLL);
    if (!G.hasplayed)
        G.continue_dmap = z->start_dmap;
    if (G.continue_dmap < 0 || G.continue_dmap >= ZC_MAXDMAPS)
        G.continue_dmap = 0;
    G.dmap = G.warpscr = G.worldscr = G.continue_dmap;
    const ZcDMap *D = &Q->dmaps[G.dmap];
    if (G.continue_scrn >= 0x80)
        G.homescr = G.scr = (D->type & dmfTYPE) == ZC_DM_OVERWORLD ? D->cont : D->cont + D->xoff;
    else
        G.homescr = G.scr = G.continue_scrn;
    G.lastentrance = G.scr;
    G.lastentrance_dmap = G.dmap;
    G.map = D->map;
    G.level = D->level;
    G.sle_x = G.sle_y = G.newscr_clk = G.opendoors = G.bwpn = G.bpos = 0;
    G.activated_timed_warp = false;
    G.fadeclk = -1;
    G.maps[((G.map << 7) + G.scr) & 0x7FFF] |= mVISITED;
    G.lvlitems[9] &= ~liBOSS;
    start_screen();
    link_init();
    link_resetflags(true);
    loadfullpal();
    ringcolor();
    loadlvlpal(D->color);

    if (!G.hasplayed) {
        G.maxlife = z->hc * HP_PER_HEART;
        if (z->sword > 0) G.items[itype_sword] = z->sword;
        if (z->boomerang > 0) G.items[itype_brang] = z->boomerang;
        G.items[itype_bomb] = z->bombs;
        if (z->arrow > 0) G.items[itype_arrow] = z->arrow;
        if (z->candle > 0) G.items[itype_candle] = z->candle;
        if (z->whistle > 0) G.items[itype_whistle] = z->whistle;
        if (z->potion > 0) G.items[itype_potion] = z->potion;
        if (z->ring > 0) {
            G.items[itype_ring] = z->ring;
            ringcolor();
        }
        G.keys = z->keys;
        G.maxbombs = z->max_bombs;
        G.items[itype_wallet] = z->wallet;
        G.items[itype_sbomb] = z->super_bombs;
        G.hcpieces = z->hcp;
        G.rupies = z->rupies;
        if (z->letter > 0) G.items[itype_letter] = z->letter;
        if (z->bait) G.items[itype_bait] = z->bait;
        if (z->wand) G.items[itype_wand] = z->wand;
        if (z->dins_fire) G.items[itype_dinsfire] = i_dinsfire;
        if (z->farores_wind) G.items[itype_faroreswind] = i_faroreswind;
        if (z->nayrus_love) G.items[itype_nayruslove] = i_nayruslove;
        if (z->bracelet > 0) G.items[itype_bracelet] = z->bracelet;
        if (z->bow > 0) G.items[itype_bow] = z->bow;
        if (z->shield > 0) G.items[itype_shield] = z->shield;
        if (z->raft > 0) G.items[itype_raft] = z->raft;
        if (z->ladder > 0) G.items[itype_ladder] = z->ladder;
        if (z->book > 0) G.items[itype_book] = z->book;
        if (z->key > 0) G.items[itype_magickey] = z->key;
        if (z->amulet > 0) G.items[itype_amulet] = z->amulet;
        if (z->flippers > 0) G.items[itype_flippers] = z->flippers;
        if (z->boots > 0) G.items[itype_boots] = z->boots;
        if (z->hookshot > 0) G.items[itype_hookshot] = z->hookshot;
        if (z->lens > 0) G.items[itype_lens] = z->lens;
        if (z->hammer > 0) G.items[itype_hammer] = z->hammer;
        for (int i = 0; i < ZC_MAXLEVELS; i++)
            G.lvlitems[i] = (zc_bit(z->map, i) ? liMAP : 0) | (zc_bit(z->compass, i) ? liCOMPASS : 0) |
                            (zc_bit(z->boss_key, i) ? liBOSSKEY : 0);
        G.maxmagic = z->max_magic * MAGICPERBLOCK;
        G.magic = z->magic * MAGICPERBLOCK;
        G.magicdrainrate = zc_bit(z->misc, idM_DOUBLEMAGIC) ? 1 : 2;
        G.canslash = zc_bit(z->misc, idM_CANSLASH) ? 1 : 0;
    }
    for (int x = 0; x < 4; x++)
        G.swordhearts[x] = z->sword_hearts[x];
    if (!G.hasplayed)
        G.life = z->start_heart * HP_PER_HEART;
    else if (zc_bit(z->misc, idM_CONTPERCENT))
        G.life = ((G.maxlife * z->cont_heart / 100) / HP_PER_HEART) * HP_PER_HEART;
    else
        G.life = z->cont_heart * HP_PER_HEART;
    G.hasplayed = true;
    if (zc_rule(Q, qr_CONTFULL))
        G.life = G.maxlife;
    select_bwpn(0, 0);
    select_awpn();
    G.L.dontdraw = false;
    G.show_subscreen_dmap_dots = G.show_subscreen_items = true;
    G.show_subscreen_numbers = G.show_subscreen_life = true;
    G.is_playing = true;

    G.ntask = 0;
    push(T_GAME);
    push(T_START)->a[0] = 0;
}

/* ── Netplay: down, watching; back beside another player ─────────────── */

/* the next player alive after from (step 1) or before it (-1), not this one */
static int next_alive(int from, int step)
{
    int n = G.np_players;
    if (from < 0)
        from = G.np_player;
    for (int k = 1; k <= n; k++) {
        int p = ((from + step * k) % n + n) % n;
        if (p != G.np_player && (G.np_alive >> p & 1))
            return p;
    }
    return -1;
}

/* T_SPECTATE: the machine shows the watched player's picture (np_target);
 * Left/Right another, A respawns beside them (zc210_net.c, between the
 * copies' frames, with zc_np_respawn) */
static int t_spectate(ZcTask *t)
{
    if (t->pc == 0) {
        G.np_dead = true;
        G.np_respawn = -1;
        G.np_target = next_alive(G.np_player, 1);
        G.L.dontdraw = true;
        eat_buttons();
        t->pc = 1;
    }
    if (G.np_target < 0 || !(G.np_alive >> G.np_target & 1))
        G.np_target = next_alive(G.np_target, 1);
    if (rbtn(ZC210_LEFT))
        G.np_target = next_alive(G.np_target, -1);
    if (rbtn(ZC210_RIGHT))
        G.np_target = next_alive(G.np_target, 1);
    if (G.np_target >= 0 && (rbtn(ZC210_A) || rbtn(ZC210_START)))
        G.np_respawn = G.np_target;
    memset(framebuf, 0, ZC210_W * ZC210_H);
    gameover_subscr();
    return YIELD;
}

/* Back in, on dmap's screen at x, y (x < 0: where the screen puts him),
 * with cont_game's life */
void zc_np_respawn(int dmap, int scr, int x, int y)
{
    const ZcDMap *D = &Q->dmaps[dmap];
    reset_some();
    G.np_dead = false;
    G.np_respawn = -1;
    G.dmap = dmap;
    G.map = D->map;
    G.level = D->level;
    G.homescr = G.scr = scr;
    for (int i = 0; i < 4; i++)
        G.L.lastdir[i] = -1;
    start_screen();
    loadfullpal();
    ringcolor();
    loadlvlpal(D->color);
    link_init();
    if (x >= 0) {
        G.link.x = FX(x);
        G.link.y = FX(y);
    } else if (G.link.x == 0 && G.link.y == 0) {
        G.link.x = FX(120);
        G.link.y = FX(80);
        G.link.dir = UP;
    }
    set_life_on_continue();
    if (zc_rule(Q, qr_CONTFULL))
        G.life = G.maxlife;
    G.L.dontdraw = false;
    G.L.action = LA_NONE;
    G.is_playing = true;
    G.ntask = 0;
    push(T_GAME);
    push(T_START)->a[0] = 3;
}

/* Straight onto a screen, playing (the monitor's warp) */
void zc_play_at(int dmap, int scr)
{
    const ZcDMap *D = &Q->dmaps[dmap];
    G.dmap = dmap;
    G.map = D->map;
    G.level = D->level;
    G.homescr = G.scr = scr;
    G.newscr_clk = G.frame;
    G.opendoors = 0;
    for (int i = 0; i < 4; i++)
        G.L.lastdir[i] = -1;
    start_screen();
    link_init();
    if (G.link.x == 0 && G.link.y == 0) {
        /* a screen with nowhere to arrive: the middle */
        G.link.x = FX(120);
        G.link.y = FX(80);
        G.link.dir = UP;
    }
    loadfullpal();
    ringcolor();
    loadlvlpal(D->color);
    kill_sfx();
    play_DmapMusic();
    G.ntask = 0;
    push(T_GAME);
}

/* ── The frame ───────────────────────────────────────────────────────── */

static int (*const task_fn[T_MAX])(ZcTask *) = {
    [T_GAME] = t_game, [T_ANIMATE] = t_animate, [T_CHECKSCROLL] = t_checkscroll,
    [T_SCROLL] = t_scroll, [T_STEP] = t_step, [T_WALK] = t_walk, [T_BLACK] = t_black,
    [T_FADE] = t_fade, [T_OPEN] = t_open, [T_SPECIAL] = t_special, [T_WARP] = t_warp,
    [T_EXITCAVE] = t_exitcave, [T_STEPOUT] = t_stepout, [T_GAMEOVER] = t_gameover, [T_ZAP] = t_zap, [T_WAVY] = t_wavy,
    [T_GANON] = t_ganon, [T_ENDING] = t_ending,
    [T_START] = t_restart, [T_BIGTRI] = t_bigtri, [T_WAIT] = t_wait,
    [T_POTION] = t_potion, [T_TRIFORCE] = t_triforce, [T_SUBSCR] = t_subscr,
    [T_SELECT] = t_select, [T_REGISTER] = t_register, [T_DETAILS] = t_details,
    [T_GOMENU] = t_gomenu, [T_SPECTATE] = t_spectate,
};

/* A frame of the game: the tasks run till one shows it */
void zc_game_frame(void)
{
    if (G.ntask <= 0) {
        G.ntask = 0;
        push(T_GAME);
    }
    for (int guard = 0; guard < 4096; guard++) {
        ZcTask *t = &G.task[G.ntask - 1];
        int n = G.ntask;
        if (t->type < 0 || t->type >= T_MAX) {
            G.ntask--;
            continue;
        }
        int r = task_fn[t->type](t);
        if (r == YIELD)
            return;
        if (r == DONE) {
            /* (anything it started is left to run after it: put it
             * under?  No - tasks finish only once what they started has) */
            if (G.ntask == n) {
                G.ntask--;
            } else {
                /* it started something and said it's done: that runs on
                 * in its place */
                memmove(&G.task[n - 1], &G.task[n], (size_t)(G.ntask - n) * sizeof G.task[0]);
                G.ntask--;
            }
            if (G.ntask == 0)
                push(T_GAME);
        }
    }
}

/* Is the game scrolling (for Link's modified x, y)? */
bool zc_scrolling(void)
{
    for (int i = 0; i < G.ntask; i++)
        if (G.task[i].type == T_SCROLL && G.task[i].pc >= 1 && G.task[i].pc <= 4)
            return true;
    return false;
}

/* After loading a state: the scroll buffer, as it was */
void zc_game_post_load(void)
{
    for (int i = G.ntask - 1; i >= 0; i--)
        if (G.task[i].type == T_SCROLL) {
            if (G.task[i].pc >= 3 && G.task[i].pc <= 4) {
                scroll_buffer(G.task[i].a[S_DIR]);
                return;
            }
            break;
        }
    put_screen(&G.tmpscr0, 0, 0);
}

/* zc_sys.cpp's: the triforce pieces he has */
int TriforceCount(void)
{
    int c = 0;
    for (int i = 1; i <= 8; i++)
        if (G.lvlitems[i] & liTRIFORCE)
            ++c;
    return c;
}
