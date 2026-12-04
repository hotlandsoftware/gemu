/*
 * Ganon's room and the end of the game: link.cpp's ganon_intro and
 * ending.cpp's zc_ending, as tasks (T_GANON, T_ENDING).
 *
 * ZC draws the ending a frame at a time over what's already on framebuf;
 * here framebuf is kept in G.fxbuf between frames (and the 32 x 32 piece
 * and the subscreen it puts back in G.endtmp, G.endsub), so a savestate
 * in the middle of it has everything.  The credits scroll in G.fxbuf too
 * (ZC's scrollbuf, 232 rows).
 */
#include "zc210_int.h"
#include "zc210_spr.h"
#include <stdio.h>
#include <string.h>

#define WHITE   254
#define CSET(c) ((c) << 4)
#define csBOSS  14
#define pSprite(x) ((x) + 3343)

/* ── ganon_intro ───────────────────────────────────────────────────────── */

/*
 * -25 DOT updates, -24 LINK in
 *   0 TRIFORCE overhead - code begins at this point (f == 0)
 *  47 GANON in
 *  58, 68, 78 LIGHT steps
 * 255 TRIFORCE out, 256 TRIFORCE in, 270 TRIFORCE out
 * 271 GANON out, LINK face up
 * a: f, the frame the subscreen opened
 */
int t_ganon(ZcTask *t)
{
    int *a = t->a;
    switch (t->pc) {
    case 0:
        G.link.dir = DOWN;
        G.L.action = LA_HOLDING2;
        G.L.holditem = iTriforce;
        a[0] = 0;
        /* fall through */
    case 1:
    body:
        if (a[0] == 47) {
            music_stop();
            stop_sfx(SFX_ROAR);
            sfx1(SFX_GASP);
            sfx1(SFX_GANON);
            if (current_item(itype_ring))
                addenemy(160, 96, eGANON, 0);
            else
                addenemy(80, 32, eGANON, 0);
        }
        if (a[0] == 48) {
            int n = G.ntask;
            a[0] += 30;
            lighting(1, G.link.dir);
            if (G.ntask > n) {
                t->pc = 2;
                return CALL;
            }
        }
        /* fall through */
    case 2:
        /* NES Z1: the triforce vanishes for one frame in two cases while
         * Link still holds his hands up */
        if (a[0] == 255 || a[0] == 270)
            G.L.holditem = -1;
        if (a[0] == 256)
            G.L.holditem = iTriforce;
        draw_screen();
        t->pc = 3;
        return YIELD;
    case 3:
        if (rbtn(ZC210_START)) {    /* the subscreen (ZC: newscr_clk moved on by it) */
            G.conveyclk = 3;
            task_push(T_SUBSCR);
            t->pc = 4;
            return CALL;
        }
        /* fall through */
    case 4:
        if (++a[0] < 271) {
            t->pc = 1;
            goto body;
        }
        break;
    }
    G.L.action = LA_NONE;
    G.link.dir = UP;
    if (!getmapflag0() && zc_has_tune(ZC_MAXMUSIC - 1))
        jukebox(ZC_MAXMUSIC - 1);
    else
        play_DmapMusic();
    G.currcset = Q->dmaps[G.dmap].color;
    dointro();
    cont_sfx(SFX_ROAR);
    return DONE;
}

/* ── zc_ending ─────────────────────────────────────────────────────────── */

static void put_triforce(void)
{
    if (zc_rule(Q, qr_HOLDITEMANIMATION)) {
        putitem2(&fb_bmp, 120, 113, iTriforce, &G.lens_hint_item[iTriforce][0],
                 &G.lens_hint_item[iTriforce][1], 0);
        putitem2(&fb_bmp, 136, 113, iTriforce, &G.lens_hint_item[iTriforce][0],
                 &G.lens_hint_item[iTriforce][1], 0);
    } else {
        putitem(&fb_bmp, 120, 113, iTriforce);
        putitem(&fb_bmp, 136, 113, iTriforce);
    }
}

/* the boss cset as the ending has it (endingpal) */
static void endingpal(void)
{
    static const uint8_t pal[7 * 3] = {
        0, 0, 0,                /* clear */
        63, 63, 63,             /* white */
        31, 31, 31,             /* gray */
        0, 0, 0,                /* black */
        63, 14, 0,              /* red */
        26, 34, 63,             /* blue */
        22, 54, 21              /* green */
    };
    memset(G.pal[CSET(csBOSS)], 0, 16 * 3);
    memcpy(G.pal[CSET(csBOSS)], pal, sizeof pal);
}

/* The messages: set 0 the first (after the curtain), 1 the second; a line
 * of it, where, how fast, whether the triforce is drawn with it */
static const char *end_line(int set, int line, int *x, int *y, int *speed, bool *tri)
{
    static char buf[25];
    static const struct { const char *s; int x, y; } def[2][3] = {
        { { "THANKS LINK,YOU'RE", 32, 96 }, { "THE HERO OF HYRULE.", 32, 112 }, { NULL, 0, 0 } },
        { { "FINALLY,", 96, 160 }, { "PEACE RETURNS TO HYRULE.", 32, 176 }, { "THIS ENDS THE STORY.", 48, 200 } },
    };
    static const int ys[2][3] = { { 80, 96, 112 }, { 160, 176, 200 } };
    if (line >= 3)
        return NULL;
    if (Q->endstring == 0) {
        if (!def[set][line].s)
            return NULL;
        *x = def[set][line].x;
        *y = def[set][line].y;
        *speed = set ? 8 : 6;
        *tri = set == 1;
        return def[set][line].s;
    }
    int m = Q->endstring + set;
    const char *s = m < Q->msg_count ? Q->msgs[m].s : "";
    snprintf(buf, sizeof buf, "%.24s", strlen(s) > (size_t)(24 * line) ? s + 24 * line : "");
    *x = 32;
    *y = ys[set][line];
    *speed = 6;
    *tri = false;
    return buf;
}

/* brick: the boss cset's tile 3's corner (ZC's scrollbuf at 256, 0) */
static void brick(int x, int y)
{
    uint8_t b[16 * 16];
    ZcBmp bmp = { b, 16, 0, 0, 16, 16 };
    draw_tile16(&bmp, 3, 0, 0, csBOSS, 0, PUT);
    for (int dy = 0; dy < 8; dy++)
        memcpy(&G.fxbuf[(y + dy) * 256 + x], &b[dy * 16], 8);
}

static void credit(const char *s, int x, int y, int c)
{
    ZcBmp bmp = { G.fxbuf, 256, 0, 0, 256, 240 };
    textout(&bmp, s, x, y, c, 0);
}

static void credit_centre(const char *s, int y, int c)
{
    credit(s, 128 - (int)strlen(s) * 4, y, c);
}

/* the credits' lines, at y (the scroll's) */
static void credits_at(int y)
{
    const int white = WHITE, red = CSET(csBOSS) + 4, blue = CSET(csBOSS) + 5, green = CSET(csBOSS) + 6;
    char s[40];
    switch (y) {
    case 240: credit(" STAFF ", 104, 224, white); break;
    case 272: credit("EXECUTIVE", 40, 224, blue); break;
    case 280: credit("PRODUCER... H.YAMAUCHI", 40, 224, blue); break;
    case 320: credit("PRODUCER.... S.MIYAHON", 40, 224, green); break;
    case 360: credit("DIRECTOR.... S.MIYAHON", 40, 224, red); break;
    case 384: credit("        ...... TEN TEN", 40, 224, red); break;
    case 424: credit("DESIGNER...... TEN TEN", 40, 224, blue); break;
    case 464: credit("PROGRAMMER.. T.NAKAZOO", 40, 224, green); break;
    case 488: credit("          ..... YACHAN", 40, 224, green); break;
    case 512: credit("          ... MARUMARU", 40, 224, green); break;
    case 552: credit("SOUND", 40, 224, red); break;
    case 560: credit("COMPOSER...... KONCHAN", 40, 224, red); break;
    /* the last message, for all the quests */
    case 768: credit_centre("Congratulations!", 224, white); break;
    case 784:
        snprintf(s, sizeof s, "%-8s -%3d", zc_save_name(), G.deaths);
        credit(s, 72, 224, red);
        break;
    case 800:
        if (G.timevalid && !G.cheat)
            credit_centre(time_str(G.time), 224, blue);
        break;
    case 816: credit_centre("You beat a", 224, white); break;
    case 832: credit_centre("ZC Quest.", 224, white); break;
    case 880: credit_centre("ZELDA CLASSIC", 224, white); break;
    case 896: credit_centre("1999-2007", 224, white); break;
    case 912: credit_centre("Armageddon Games", 224, blue); break;
    }
}

/*
 *    0  LINK at ZELDA's side
 *  288  begin WIPE (8px per side per step, each 5 frames)
 *  363  WIPE complete, DOT out, A/B items out
 *  365  first MESSAGE character in ... 407 last character in
 *  668  LINK out, ZELDA out
 *  669  LINK in (TRIFORCE overhead), ZELDA in (TRIFORCE overhead)
 *  733  BLUE flash bg, 734 RED, 735 GREEN, 736 BLACK ...
 *  860  BLACK, LINK out, ZELDA out
 *  861  LINK in, ZELDA in
 *  927  first MSG character in ... 1335 last character in
 * 1461  LINK out, ZELDA out
 * 1493  begin SCROLL
 * a: f, the message set, its line, the line's frame; (at the end) drawn
 */
enum { E_F, E_SET, E_LINE, E_LF, E_DRAWN };

int t_ending(ZcTask *t)
{
    int *a = t->a;
    switch (t->pc) {
    case 0:                         /* (the frame the game loop ended in) */
        t->pc = 1;
        return YIELD;
    case 1:
        /* get rid of all the sprites but Link and Zelda */
        list_clear(&G.items_list);
        list_clear(&G.Ewpns);
        list_clear(&G.Lwpns);
        list_clear(&G.Sitems);
        list_clear(&G.chainlinks);
        list_clear(&G.decorations);
        G.tmpscr0.flags3 = 0;       /* (the main loop's tmpscr->flags3 = 0) */
        music_stop();
        kill_sfx();
        sfx1(SFX_ZELDA);
        G.curtain = 0;
        G.curtain_guys = false;
        a[E_F] = 0;
        t->pc = 2;
        /* fall through */
    case 2: {
        int f = a[E_F];
        if (f == 363) {
            G.nolinkdot = true;
            G.show_subscreen_items = false;
            for (int i = G.guys.count - 1; i >= 0; i--)
                if (list_spr(&G.guys, i)->id > gDABEI)
                    list_del(&G.guys, i);
        }
        if (f >= 288 && (f - 288) % 5 == 0) {
            G.curtain += 8;
            G.curtain_guys = true;
        }
        draw_screen();
        if (++a[E_F] >= 365) {
            G.curtain = 0;
            G.curtain_guys = false;
            memcpy(G.fxbuf, framebuf, 256 * 224);
            a[E_SET] = a[E_LINE] = a[E_LF] = 0;
            t->pc = 3;
        }
        return YIELD;
    }
    case 3:                         /* putendmsg, a frame */
    msg: {
        int x, y, speed;
        bool tri;
        const char *s = end_line(a[E_SET], a[E_LINE], &x, &y, &speed, &tri);
        if (!s) {
            if (a[E_SET] == 0) {
                a[E_F] = 408;
                t->pc = 4;
                goto frames1;
            }
            a[E_F] = 1336;
            t->pc = 5;
            goto frames2;
        }
        int len = (int)strlen(s), f = a[E_LF];
        if (f >= len * speed) {
            a[E_LINE]++;
            a[E_LF] = 0;
            goto msg;
        }
        memcpy(framebuf, G.fxbuf, 256 * 224);
        if (f % speed == 0) {
            int i = f / speed;
            char ch[2] = { s[i], 0 };
            if (s[i] != ' ')
                sfx1(SFX_MSG);
            textout(&fb_bmp, ch, x + (i << 3), y, WHITE, 0);
        }
        if (tri)
            put_triforce();
        memcpy(G.fxbuf, framebuf, 256 * 224);
        a[E_LF]++;
        return YIELD;
    }
    case 4:                         /* 408 - 926 */
    frames1: {
        int f = a[E_F];
        if (f >= 927) {
            a[E_SET] = 1;
            a[E_LINE] = a[E_LF] = 0;
            t->pc = 3;
            goto msg;
        }
        memcpy(framebuf, G.fxbuf, 256 * 224);
        if (f == 668) {
            rectfill(&fb_bmp, 120, 127, 152, 144, 0);
            for (int y = 0; y < 32; y++)
                memcpy(&G.endtmp[y * 32], &framebuf[(113 + y) * ZC210_W + 120], 32);
        }
        if (f == 860)
            for (int y = 0; y < 32; y++)
                memcpy(&framebuf[(113 + y) * ZC210_W + 120], &G.endtmp[y * 32], 32);
        if (f == 669 || f == 861) {
            draw_tile16(&fb_bmp, 36, 120, 129, 6, 0, OVER);                /* Zelda, two-handed overhead */
            draw_tile16(&fb_bmp, G.BSZ ? 32 : 29, 136, 129, 6, 0, OVER);   /* Link, two-handed overhead */
        }
        if (f == 733) {
            memcpy(G.endsub, framebuf, 256 * 56);
            for (int i = 0; i < 256 * 224; i++)
                if (!(framebuf[i] & 15))
                    framebuf[i] = 16;
        }
        if (f >= 733 && f < 861) {
            static const uint8_t flash[4] = { 0x12, 0x16, 0x2A, 0x0F };
            memcpy(G.pal[16], nes_pal + flash[(f - 733) & 3] * 3, 3);
        }
        if (f == 861) {
            memcpy(framebuf, G.endsub, 256 * 56);
            jukebox(MUSIC_ENDING);
            for (int i = 0; i < 256 * 224; i++)
                if (framebuf[i] == 16)
                    framebuf[i] = 0;
        }
        if (f > 668 && f != 860)
            put_triforce();
        memcpy(G.fxbuf, framebuf, 256 * 224);
        a[E_F]++;
        return YIELD;
    }
    case 5:                         /* 1336 - 1491 */
    frames2: {
        int f = a[E_F];
        if (f >= 1492) {
            /* the credits: framebuf scrolls up (on scrollbuf, 232 rows) */
            memset(G.fxbuf, 0, sizeof G.fxbuf);
            memcpy(G.fxbuf, framebuf, 256 * 224);
            endingpal();
            a[E_F] = 0;
            t->pc = 6;
            goto credits;
        }
        memcpy(framebuf, G.fxbuf, 256 * 224);
        if (f < 1461)
            put_triforce();
        if (f == 1461)
            for (int y = 0; y < 32; y++)
                memcpy(&framebuf[(113 + y) * ZC210_W + 120], &G.endtmp[y * 32], 32);
        memcpy(G.fxbuf, framebuf, 256 * 224);
        a[E_F]++;
        return YIELD;
    }
    case 6:
    credits: {
        int f = a[E_F];
        if (f >= 720 * 2) {
            a[E_DRAWN] = 0;
            t->pc = 7;
            goto last;
        }
        if (!(f & 15)) {
            int y = (f >> 1) + 224;
            if (y > 240 && y < 584) {
                brick(24, 224);
                brick(224, 224);
            }
            if (y == 240 || y == 584)
                for (int x = 24; x <= 224; x += 8)
                    brick(x, 224);
            credits_at(y);
        }
        if (f == 112) {             /* after the subscreen has scrolled away */
            loadfullpal();
            loadpalset(9, pSprite(spPILE));
            endingpal();
        }
        if (f & 1)
            memmove(G.fxbuf, G.fxbuf + 256, 256 * 232);
        memcpy(framebuf, G.fxbuf, 256 * 224);
        rbtn(ZC210_START);
        a[E_F]++;
        return YIELD;
    }
    case 7:                         /* the triforce, till Start */
    last:
        if (a[E_DRAWN] && rbtn(ZC210_START))
            break;
        memcpy(framebuf, G.fxbuf, 256 * 224);
        if (G.frame & 1)
            draw_tile16(&fb_bmp, 176, 120, 129, 9, 0, OVER);
        draw_tile16(&fb_bmp, 175, 120, 129, ((G.frame & 8) >> 3) + 7, 0, OVER);
        if (!(G.frame & 1))
            draw_tile16(&fb_bmp, 176, 120, 129, 9, 0, OVER);
        a[E_DRAWN] = 1;
        return YIELD;
    }
    /* skip_ending: saved, then the select screen */
    reset_status();
    ringcolor();
    kill_sfx();
    music_stop();
    if (G.np_players) {
        /* netplay: no save file, no select screen - on from the start,
         * as the save would */
        G.continue_dmap = Q->init.start_dmap;
        G.continue_scrn = 0xFF;
        zc_init_game();
        return CALL;
    }
    zc_ending_save();
    zc_to_title();
    return CALL;
}
