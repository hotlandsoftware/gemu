/*
 * Netplay (not in ZC: GEMU's own): a game for several players, each with
 * their own Link, sharing what they find.
 *
 * Every machine runs the same game from everyone's buttons, in lockstep
 * (the machine trades only the buttons).  The engine plays one screen at a
 * time, as ZC does, so the game is a set of worlds: each a whole copy of
 * the game on one screen, with the Links of the players there.  Players
 * on the same screen share one world - its enemies, doors, items and
 * weapons - and see each other's swords and boomerangs; the engine runs
 * each Link of it in turn (zc_nlinks, zc_link_load: G's Link fields are
 * one of them's, the others' kept in the world's slots), and its enemies
 * after the Link nearest each.  A Link who leaves the screen - scrolls, a
 * cave, a warp, the subscreen, or dies - splits off into a world of his
 * own (a copy of the screen, his frame carrying on in it, while the world
 * he left goes back to before his turn and plays on without him); a world
 * that arrives on a screen another is on, both just playing, joins it (the
 * later one's Links go into the earlier one's world).
 *
 * What everyone shares is handed from world to world, in order, through
 * each frame, so nothing is counted twice, and afterwards every world gets
 * what the last left: items (not bombs: those are each player's), levels'
 * items (triforce, maps, bosses), the screens' flags (secrets, items taken,
 * doors), enemies left, rupees, keys, magic, heart containers.  Each Link
 * has his own hearts, but what heals one (hearts, fairies, potions,
 * refills) heals the others too.
 *
 * A player who's down watches the others (T_SPECTATE: the picture is the
 * watched player's) and respawns beside whichever they choose; when
 * everyone's down, each gets CONTINUE or QUIT.  The picture is the local
 * player's world's, with their own subscreen, the others' names over their
 * Links, and their dots on the maps (zc210_subscr.c), in their colours.
 */
#include "zc210_int.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── A Link's own (what zc_link_load swaps) ── */

#define NP_LINK(X) X(link) X(L) X(life) X(bwpn) X(bpos) X(awpn) X(bitem) X(aitem) \
    X(buttons) X(seen) \
    X(hookshot_used) X(hookshot_frozen) X(pull_link) X(add_chainlink) X(del_chainlink) X(hs_fix) \
    X(hs_startx) X(hs_starty) X(hs_xdist) X(hs_ydist) X(chainlink_x) X(chainlink_y) \
    X(wand_dead) X(wand_x) X(wand_y) X(arrow_x) X(arrow_y) X(brang_x) X(brang_y) \
    X(add_asparkle) X(add_bsparkle) X(add_df1asparkle) X(add_df1bsparkle) X(add_nl1asparkle) \
    X(add_nl1bsparkle) X(add_nl2asparkle) X(add_nl2bsparkle) \
    X(df_x) X(df_y) X(nl1_x) X(nl1_y) X(nl2_x) X(nl2_y) \
    X(magictype) X(magiccastclk) X(castx) X(casty) X(cast_tempx) X(cast_tempy) X(castnext) \
    X(magicdrainclk) X(refill_what) X(heart_beep_timer) X(didpit) X(pitx) X(pity) \
    X(is_on_conveyor) X(deaths) \
    X(np_player) X(np_heal) X(np_target) X(np_respawn) X(np_dead) X(np_quit)

typedef struct {
#define F(f) __typeof__(((ZcGame *)0)->f) f;
    NP_LINK(F)
#undef F
    uint8_t bombs, sbombs;      /* (items[]: each player's own) */
} Slot;

static void slot_from(Slot *s, const ZcGame *g)
{
#define F(f) memcpy(&s->f, &g->f, sizeof s->f);
    NP_LINK(F)
#undef F
    s->bombs = g->items[itype_bomb];
    s->sbombs = g->items[itype_sbomb];
}

static void slot_to(ZcGame *g, const Slot *s)
{
#define F(f) memcpy(&g->f, &s->f, sizeof s->f);
    NP_LINK(F)
#undef F
    g->items[itype_bomb] = s->bombs;
    g->items[itype_sbomb] = s->sbombs;
}

/* ── Worlds ── */

typedef struct {
    ZcGame  *g;
    uint8_t *fb, *sb;
    int      n, cur;            /* its Links; the one in G (its slot is stale) */
    Slot     slot[ZC210_NP_MAX];
    int32_t  born;              /* the frame it was made (a split's is later) */
} World;

static World  *wl[ZC210_NP_MAX];
static int     nw;
static World  *cw;              /* selected: G is its */
static int     np_n, np_local, np_view_player;
static char    np_names[ZC210_NP_MAX][24];
static uint8_t disp[ZC210_W * ZC210_H];  /* the picture shown */
static int32_t np_frame_no;

/* where to go back to, should the Link about to animate leave (one world
 * at a time runs, so one will do) */
static World  *snap_w;
static ZcGame *snap_g;
static Slot    snap_slot[ZC210_NP_MAX];
static int     snap_n, snap_cur;

static ZcGame  *hud_g;          /* (the local player's subscreen, drawn on a copy) */
static uint8_t *hud_sb;

static const uint32_t np_rgb[ZC210_NP_MAX] = {
    0x40E040, 0x4090FF, 0xFF5050, 0xFFD040, 0xFF60FF, 0x40FFFF, 0xFF9020, 0xFFFFFF,
};

bool zc210_np_active(void) { return np_n > 0; }

static void select_world(World *w)
{
    cw = w;
    zc_select(w->g, w->fb, w->sb);
}

static World *world_new(void)
{
    World *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->g = malloc(sizeof(ZcGame));
    w->fb = calloc(1, ZC210_W * ZC210_H);
    w->sb = calloc(1, ZC_SB_SIZE);
    if (!w->g || !w->fb || !w->sb) {
        free(w->g); free(w->fb); free(w->sb); free(w);
        return NULL;
    }
    memset(w->g, 0, sizeof(ZcGame));
    return w;
}

static void world_free(World *w)
{
    if (!w)
        return;
    free(w->g);
    free(w->fb);
    free(w->sb);
    free(w);
}

/* the Link of slot i as it is now (G's, if it's the current one) */
static const Slot *slot_now(World *w, int i, Slot *tmp)
{
    if (i != w->cur)
        return &w->slot[i];
    slot_from(tmp, w->g);
    return tmp;
}

static int slot_player(const World *w, int i)
{
    return i == w->cur ? w->g->np_player : w->slot[i].np_player;
}

/* the world and slot of a player's Link */
static World *find_player(int p, int *slot)
{
    for (int k = 0; k < nw; k++)
        for (int i = 0; i < wl[k]->n; i++)
            if (slot_player(wl[k], i) == p) {
                if (slot)
                    *slot = i;
                return wl[k];
            }
    return NULL;
}

/* ── The engine's hooks (zc210_int.h) ── */

int zc_nlinks(void)    { return cw ? cw->n : 1; }
int zc_link_cur(void)  { return cw ? cw->cur : 0; }

void zc_link_load(int i)
{
    if (!cw || i == cw->cur || i < 0 || i >= cw->n)
        return;
    slot_from(&cw->slot[cw->cur], &G);
    slot_to(&G, &cw->slot[i]);
    cw->cur = i;
    /* (what's shared may have changed while he was aside: a used-up B item) */
    select_bwpn(0, 0);
    select_awpn();
}

void zc_link_split_point(void)
{
    if (!cw || cw->n < 2)
        return;
    snap_w = cw;
    memcpy(snap_g, &G, sizeof(ZcGame));
    memcpy(snap_slot, cw->slot, sizeof snap_slot);
    snap_n = cw->n;
    snap_cur = cw->cur;
}

static bool slot_alive(const Slot *s)
{
    return !s->np_dead && !s->np_quit && s->life > 0;
}

int zc_link_nearest(zfix x, zfix y)
{
    if (!cw || cw->n < 2)
        return 0;
    int best = cw->cur;
    int64_t bd = -1;
    for (int i = 0; i < cw->n; i++) {
        Slot tmp;
        const Slot *s = slot_now(cw, i, &tmp);
        if (!slot_alive(s))
            continue;
        int64_t dx = fx_toi(s->link.x) - fx_toi(x), dy = fx_toi(s->link.y) - fx_toi(y);
        int64_t d = dx * dx + dy * dy;
        if (bd < 0 || d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

int zc_link_of(int player)
{
    if (!cw)
        return player == G.np_player ? 0 : -1;
    for (int i = 0; i < cw->n; i++)
        if (slot_player(cw, i) == player)
            return i;
    return -1;
}

ZcGame *zc_np_copy(int player)
{
    int i;
    World *w = find_player(player, &i);
    if (!w)
        return NULL;
    World *was = cw;
    select_world(w);
    zc_link_load(i);
    if (was)
        select_world(was);
    return w->g;
}

static void compose(void);

int zc_np_worlds(void) { return nw; }

static void show_view(void);

void zc_np_test_local(int player)
{
    np_local = player;
    show_view();
}

void zc_np_select(int player)
{
    int i;
    World *w = find_player(player < 0 ? np_view_player : player, &i);
    if (!w)
        return;
    select_world(w);
    zc_link_load(i);
}

/* a player's world, for the map's dots: alive, and not the current Link */
const ZcGame *zc_np_peer(int player)
{
    if (!np_n || player == G.np_player)
        return NULL;
    int i;
    World *w = find_player(player, &i);
    if (!w)
        return NULL;
    Slot tmp;
    return slot_alive(slot_now(w, i, &tmp)) ? w->g : NULL;
}

/* ── What's shared ── */

#define SHARED(X) X(items) X(lvlitems) X(maps) X(game_guys) X(visited_dmaps) X(bmaps) \
    X(rupies) X(drupy) X(keys) X(maxlife) X(hcpieces) X(magic) X(maxmagic) X(dmagic) \
    X(maxbombs) X(wlevel) X(canslash) X(magicdrainrate) X(continue_scrn) X(continue_dmap) \
    X(timevalid) X(hasplayed) X(cheat) X(np_money_done) X(np_magic_done)

/* the selected world gets what `from` left */
static void hand(const ZcGame *from)
{
    bool had = G.started && getmapflag0();
    uint8_t bombs = G.items[itype_bomb], sbombs = G.items[itype_sbomb];
    G.items[itype_bomb] = from->items[itype_bomb];
    G.items[itype_sbomb] = from->items[itype_sbomb];
    bool items = memcmp(G.items, from->items, sizeof G.items) != 0;
#define C(f) memcpy(&G.f, &from->f, sizeof G.f);
    SHARED(C)
#undef C
    G.items[itype_bomb] = bombs;
    G.items[itype_sbomb] = sbombs;
    if (items) {
        select_bwpn(0, 0);
        select_awpn();
    }
    /* the room's item, taken by someone in another world on this screen */
    if (G.started && !had && getmapflag0())
        for (int i = G.items_list.count - 1; i >= 0; i--)
            if (list_spr(&G.items_list, i)->pickup & ipONETIME)
                list_del(&G.items_list, i);
}

/* ── Splitting and joining ── */

/* just playing (not scrolling, warping, on the subscreen, down ...) */
static bool plain(const ZcGame *g)
{
    return g->ntask == 1 && g->task[0].type == T_GAME && g->task[0].pc == 0;
}

static bool top_is(const ZcGame *g, int type)
{
    return g->ntask > 0 && g->task[g->ntask - 1].type == type;
}

static bool same_screen(const ZcGame *a, const ZcGame *b)
{
    return a->dmap == b->dmap && a->map == b->map && a->scr == b->scr && a->homescr == b->homescr;
}

/* Link i out of the world (selected; it keeps at least one) */
static void remove_link(World *w, int i)
{
    if (i == w->cur)
        zc_link_load(i == 0 ? 1 : 0);
    memmove(&w->slot[i], &w->slot[i + 1], (size_t)(w->n - i - 1) * sizeof w->slot[0]);
    w->n--;
    if (w->cur > i)
        w->cur--;
}

/* The current Link of the world that's just run left the screen (his
 * animate started something that runs frames: a scroll, a cave, game
 * over ...): a world of his own carries on from here; the world goes back
 * to before his turn, without him, and finishes its frame */
static World *split(World *w)
{
    World *nw2 = world_new();
    if (!nw2)
        return NULL;
    memcpy(nw2->g, w->g, sizeof(ZcGame));
    memcpy(nw2->fb, w->fb, ZC210_W * ZC210_H);
    memcpy(nw2->sb, w->sb, ZC_SB_SIZE);
    nw2->n = 1;
    nw2->cur = 0;
    nw2->born = np_frame_no;
    int li = w->cur;
    int p = w->g->np_player;
    /* his weapons go with him; the others' stay */
    select_world(nw2);
    for (int i = G.Lwpns.count - 1; i >= 0; i--)
        if (list_spr(&G.Lwpns, i)->owner != p)
            list_del(&G.Lwpns, i);
    memcpy(w->g, snap_g, sizeof(ZcGame));
    memcpy(w->slot, snap_slot, sizeof w->slot);
    w->n = snap_n;
    w->cur = snap_cur;
    snap_w = NULL;
    select_world(w);
    remove_link(w, li);
    for (int i = G.Lwpns.count - 1; i >= 0; i--)
        if (list_spr(&G.Lwpns, i)->owner == p)
            list_del(&G.Lwpns, i);
    G.task[0].pc = 1;               /* (t_game: the next Link's turn, a[1] = li) */
    return nw2;
}

/* b's Links join a (b goes) */
static void join(World *a, World *b)
{
    select_world(b);
    slot_from(&b->slot[b->cur], b->g);
    for (int i = 0; i < b->n && a->n < ZC210_NP_MAX; i++)
        a->slot[a->n++] = b->slot[i];
    world_free(b);
}

static bool newer(const World *a, const World *b)
{
    if (a->g->newscr_clk != b->g->newscr_clk)
        return a->g->newscr_clk > b->g->newscr_clk;
    return a->born > b->born;
}

static void join_worlds(void)
{
    for (int i = 0; i < nw; i++)
        for (int j = i + 1; j < nw; j++) {
            World *a = wl[i], *b = wl[j];
            if (!plain(a->g) || !plain(b->g) || !same_screen(a->g, b->g))
                continue;
            int keep = newer(b, a) ? i : j, go = keep == i ? j : i;
            join(wl[keep], wl[go]);
            memmove(&wl[go], &wl[go + 1], (size_t)(nw - go - 1) * sizeof wl[0]);
            nw--;
            i = -1;                 /* (again from the start) */
            break;
        }
}

/* ── The picture ── */

static void name_tag(const ZcBmp *b, int p, int x, int y)
{
    char buf[24];
    snprintf(buf, sizeof buf, "%.23s", np_names[p][0] ? np_names[p] : "?");
    int w = text_length(buf);
    while (w > 96 && strlen(buf) > 1) {
        buf[strlen(buf) - 1] = 0;
        w = text_length(buf);
    }
    int tx = x + 8 - w / 2, ty = y - 10;
    if (tx < 0) tx = 0;
    if (tx + w > ZC210_W) tx = ZC210_W - w;
    if (ty < 56) ty = y + 18;
    textout(b, buf, tx + 1, ty + 1, NP_BLACK, -1);
    textout(b, buf, tx, ty, NP_COLOR(p), -1);
}

static void compose(void)
{
    int vi;
    World *v = find_player(np_view_player, &vi);
    if (!v)
        return;
    memcpy(disp, v->fb, sizeof disp);
    ZcGame *g = v->g;
    ZcBmp pf = { disp, ZC210_W, 0, 56, ZC210_W, ZC210_H };
    if (v->n > 1) {
        /* the subscreen: the watched (or own) Link's - life, bombs, the B
         * item - drawn on a copy of the world, so it's left as it was */
        Slot tmp;
        memcpy(hud_g, g, sizeof(ZcGame));
        slot_to(hud_g, slot_now(v, vi, &tmp));
        zc_select(hud_g, disp, hud_sb);
        if (!(hud_g->tmpscr0.flags3 & ZC_F_NOSUBSCR) && hud_g->ntask >= 1 && hud_g->task[0].type == T_GAME)
            putsubscr();
        select_world(v);
        /* the others' names */
        if (plain(g) && !(g->tmpscr0.flags3 & fINVISLINK))
            for (int i = 0; i < v->n; i++) {
                const Slot *s = slot_now(v, i, &tmp);
                if (s->np_player == np_view_player || !slot_alive(s) || s->L.dontdraw)
                    continue;
                name_tag(&pf, s->np_player, fx_toi(s->link.x), fx_toi(s->link.y) + 56);
            }
    }
    if (np_view_player != np_local || find_player(np_local, NULL) == v) {
        ZcBmp all = { disp, ZC210_W, 0, 0, ZC210_W, ZC210_H };
        int li;
        World *me = find_player(np_local, &li);
        Slot tmp;
        const Slot *ms = me ? slot_now(me, li, &tmp) : NULL;
        if (np_view_player != np_local) {
            char s[48];
            snprintf(s, sizeof s, "WATCHING %.12s", np_names[np_view_player][0] ? np_names[np_view_player] : "?");
            rectfill(&all, 0, 0, 255, 9, NP_BLACK);
            textout(&all, s, 8, 1, NP_COLOR(np_view_player), -1);
            textout(&all, "< > A:JOIN", 256 - 8 - text_length("< > A:JOIN"), 1, 1, -1);
        } else if (me && top_is(me->g, T_SPECTATE) && ms && ms->np_dead) {
            textout(&all, "WAITING...", 128 - text_length("WAITING...") / 2, 136, 1, -1);
        }
    }
}

const uint8_t *zc_np_pixels(void)
{
    World *v = find_player(np_view_player, NULL);
    if (v && v->g->started && !v->g->viewer && (v->g->tmpscr0.flags3 & ZC_F_NOSUBSCR)) {
        static uint8_t out[ZC210_W * ZC210_H];
        memset(out, 0, sizeof out);
        memcpy(out + 28 * ZC210_W, disp + 56 * ZC210_W, (size_t)ZC210_W * 168);
        memcpy(out, disp, (size_t)ZC210_W * 10);     /* (the banner) */
        return out;
    }
    return disp;
}

void zc_np_palette(uint32_t argb[256])
{
    for (int p = 0; p < ZC210_NP_MAX; p++)
        argb[NP_COLOR(p)] = 0xFF000000u | np_rgb[p];
    argb[NP_BLACK] = 0xFF000000u;
}

/* ── The game ── */

void zc210_np_end(void)
{
    if (!np_n)
        return;
    for (int k = 0; k < nw; k++)
        world_free(wl[k]);
    nw = 0;
    np_n = 0;
    cw = NULL;
    snap_w = NULL;
    free(snap_g);
    free(hud_g);
    free(hud_sb);
    snap_g = hud_g = NULL;
    hud_sb = NULL;
    zc_select(NULL, NULL, NULL);
    zc_sound_set_audible(NULL);
}

bool zc210_np_begin(int players, int local)
{
    zc210_np_end();
    if (!Q || players < 1 || players > ZC210_NP_MAX || local < 0 || local >= players)
        return false;
    snap_g = malloc(sizeof(ZcGame));
    hud_g = malloc(sizeof(ZcGame));
    hud_sb = calloc(1, ZC_SB_SIZE);
    World *w = world_new();
    if (!snap_g || !hud_g || !hud_sb || !w) {
        free(snap_g); free(hud_g); free(hud_sb);
        snap_g = hud_g = NULL;
        hud_sb = NULL;
        world_free(w);
        return false;
    }
    np_n = players;
    np_local = np_view_player = local;
    np_frame_no = 0;
    /* everyone in one world, at the quest's start */
    wl[0] = w;
    nw = 1;
    w->n = 1;
    select_world(w);
    zc210_new_game();
    G.np_players = players;
    G.np_player = 0;
    G.np_target = G.np_respawn = -1;
    for (int p = 1; p < players; p++) {
        slot_from(&w->slot[p], &G);
        w->slot[p].np_player = p;
        w->n++;
    }
    zc_sound_set_audible(w->g);
    compose();
    return true;
}

void zc210_np_set_name(int player, const char *name)
{
    if (player >= 0 && player < ZC210_NP_MAX)
        snprintf(np_names[player], sizeof np_names[player], "%s", name ? name : "");
}

bool zc210_np_quit(void)
{
    int i;
    World *w = find_player(np_local, &i);
    Slot tmp;
    return w && slot_now(w, i, &tmp)->np_quit;
}

/* where a player stands is somewhere to arrive: not stairs, a cave, a
 * pit, a warp, water or what hurts (they may just have come out of a cave) */
static bool safe_spot(const ZcGame *g, const Slot *s)
{
    int x = fx_toi(s->link.x), y = fx_toi(s->link.y);
    static const int pts[4][2] = { { 1, 1 }, { 14, 1 }, { 1, 14 }, { 14, 14 } };
    for (int k = 0; k < 4; k++) {
        int px = x + pts[k][0], py = y + pts[k][1];
        if (px < 0 || py < 0 || px >= 256 || py >= 176)
            return false;
        int i = (py & 0xF0) | (px >> 4);
        switch (Q->combos[g->tmpscr0.data[i]].type) {
        case cSTAIR: case cCAVE: case cCAVE2: case cPIT: case cSWIMWARP: case cDIVEWARP:
        case cWATER: case cDAMAGE1: case cDAMAGE2: case cDAMAGE3: case cDAMAGE4:
            return false;
        }
    }
    return true;
}

/* Before the frames: respawns (the dead have a world each), and the menu
 * when everyone's down */
static void deaths(void)
{
    for (int k = 0; k < nw; k++) {
        World *w = wl[k];
        if (w->n != 1 || !top_is(w->g, T_SPECTATE))
            continue;
        ZcGame *g = w->g;
        int t = g->np_respawn;
        if (t < 0)
            continue;
        int ti;
        World *tw = find_player(t, &ti);
        Slot tmp;
        const Slot *ts = tw ? slot_now(tw, ti, &tmp) : NULL;
        if (!ts || !slot_alive(ts)) {
            g->np_respawn = -1;
            continue;
        }
        if (!plain(tw->g) || tw->g->scr >= 0x80 || !safe_spot(tw->g, ts))
            continue;                   /* (once they're just playing, out of caves) */
        int dmap = tw->g->dmap, scr = tw->g->scr, x = fx_toi(ts->link.x), y = fx_toi(ts->link.y);
        select_world(w);
        zc_np_respawn(dmap, scr, x, y); /* (then it joins theirs) */
    }
    bool all_down = true, watching = false;
    for (int k = 0; k < nw; k++)
        for (int i = 0; i < wl[k]->n; i++) {
            Slot tmp;
            const Slot *s = slot_now(wl[k], i, &tmp);
            if (s->np_quit)
                continue;
            if (wl[k]->n == 1 && top_is(wl[k]->g, T_SPECTATE))
                watching = true;
            else
                all_down = false;
        }
    if (all_down && watching)
        for (int k = 0; k < nw; k++) {
            ZcGame *g = wl[k]->g;
            if (!top_is(g, T_SPECTATE))
                continue;
            ZcTask *t = &g->task[g->ntask - 1];
            memset(t, 0, sizeof *t);
            t->type = T_GOMENU;
        }
}

void zc210_np_frame(const uint32_t *buttons)
{
    if (!np_n)
        return;
    deaths();
    uint32_t alive_bits = 0;
    for (int k = 0; k < nw; k++)
        for (int i = 0; i < wl[k]->n; i++) {
            Slot tmp;
            const Slot *s = slot_now(wl[k], i, &tmp);
            if (slot_alive(s))
                alive_bits |= 1u << s->np_player;
        }
    int32_t heal[ZC210_NP_MAX] = { 0 };

    int n0 = nw;
    for (int k = 0; k < n0; k++) {
        World *w = wl[k];
        select_world(w);
        if (k > 0)
            hand(wl[k - 1]->g);
        else
            G.np_money_done = G.np_magic_done = false;
        G.np_players = np_n;
        G.np_alive = alive_bits;
        for (int i = 0; i < w->n; i++) {
            Slot *s = &w->slot[i];
            if (i == w->cur) {
                G.buttons = buttons[G.np_player];
                G.np_heal = 0;
            } else {
                s->buttons = buttons[s->np_player];
                s->np_heal = 0;
            }
        }
        int before = nw;
        snap_w = NULL;
        zc_game_frame();
        /* a Link who left: his own world (he took his turn there) */
        while (w->n > 1 && G.ntask > 1 && G.task[1].type == T_ANIMATE && snap_w == w && nw < ZC210_NP_MAX) {
            World *s = split(w);
            if (!s)
                break;
            wl[nw++] = s;
            zc_game_frame();        /* (the rest of the frame, without him) */
        }
        for (int j = before - 1; j < nw; j++) {     /* (it, and what split off it) */
            World *x = j == before - 1 ? w : wl[j];
            select_world(x);
            if (G.is_playing && G.time < 21405240u)     /* (MAXTIME) */
                ++G.time;
            G.nkeys = 0;
            G.frame++;
        }
    }
    np_frame_no++;
    for (int k = 0; k < nw; k++) {
        World *w = wl[k];
        for (int i = 0; i < w->n; i++) {
            Slot tmp;
            const Slot *s = slot_now(w, i, &tmp);
            heal[s->np_player] += s->np_heal;
        }
    }
    /* everyone gets what the last left (the end of the chain: what split
     * off has what was then); the heals */
    const ZcGame *last = wl[n0 - 1]->g;
    for (int k = 0; k < nw; k++) {
        if (k == n0 - 1)
            continue;
        select_world(wl[k]);
        hand(last);
    }
    for (int k = 0; k < nw; k++) {
        World *w = wl[k];
        select_world(w);
        for (int i = 0; i < w->n; i++) {
            zc_link_load(i);
            if (G.np_dead || G.np_quit || G.life <= 0)
                continue;
            int32_t h = 0;
            for (int p = 0; p < np_n; p++)
                if (p != G.np_player)
                    h += heal[p];
            if (h > 0)
                G.life = G.life + h < G.maxlife ? G.life + h : G.maxlife;
        }
        zc_link_load(0);
    }
    join_worlds();

    show_view();
}

/* What this machine shows and plays: its player's world, or the watched
 * player's */
static void show_view(void)
{
    int li;
    World *me = find_player(np_local, &li);
    np_view_player = np_local;
    if (me && me->n == 1 && top_is(me->g, T_SPECTATE)) {
        int t = me->g->np_target;
        int ti;
        World *tw = t >= 0 ? find_player(t, &ti) : NULL;
        Slot tmp;
        if (tw && slot_alive(slot_now(tw, ti, &tmp)))
            np_view_player = t;
    }
    World *v = find_player(np_view_player, NULL);
    select_world(v);
    zc_sound_set_audible(v->g);
    compose();
}

/* For desync checks: every world, its Links, but the sound (which the
 * local mixer moves) */
uint32_t zc210_np_hash(void)
{
    uint32_t h = 2166136261u;
    const size_t v0 = offsetof(ZcGame, voice), v1 = offsetof(ZcGame, msgbuf);
    for (int k = 0; k < nw; k++) {
        const World *w = wl[k];
        const uint8_t *b = (const uint8_t *)w->g;
        for (size_t i = 0; i < sizeof(ZcGame); i++) {
            if (i == v0)
                i = v1;
            h = (h ^ b[i]) * 16777619u;
        }
        for (int i = 0; i < w->n; i++) {
            if (i == w->cur)
                continue;
            const Slot *sl = &w->slot[i];
            /* (field by field: not the padding between them) */
#define F(f) for (size_t j = 0; j < sizeof sl->f; j++) h = (h ^ ((const uint8_t *)&sl->f)[j]) * 16777619u;
            NP_LINK(F)
#undef F
            h = (h ^ sl->bombs) * 16777619u;
            h = (h ^ sl->sbombs) * 16777619u;
        }
        h = (h ^ (uint32_t)(w->n * 16 + w->cur)) * 16777619u;
    }
    return h;
}
