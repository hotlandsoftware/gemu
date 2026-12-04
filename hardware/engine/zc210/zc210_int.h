#pragma once
/*
 * Zelda Classic 2.10 engine: what its parts share (zc210.c the screens and
 * the game's frames, zc210_link.c Link, zc210_subscr.c the passive
 * subscreen, zc210_dat.c ZC's own data files).  Not for the machine: that
 * has zc210.h.
 */
#include "zc210.h"
#include "zc210_qst.h"
#include "zc210_defs.h"
#include "zc210_spr.h"
#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>

extern ZcQuest *Q;

/* ── ZC's own data (zc210_dat.c): the font and the GUI colours ──────────── */

typedef struct {
    uint8_t w, h;
    uint8_t px[16 * 16];        /* non-zero: ink */
} ZcGlyph;

/* A sound effect (sfx.dat's SAMP): 16-bit signed, frames of 1 or 2 */
typedef struct {
    int16_t *data;
    uint32_t len, freq;         /* frames, Hz */
    bool     stereo;
} ZcSample;


enum { MUSIC_DUNGEON, MUSIC_ENDING, MUSIC_GAMEOVER, MUSIC_LEVEL9, MUSIC_OVERWORLD,
       MUSIC_TITLE, MUSIC_TRIFORCE, MUSIC_COUNT };

#define ZC_MAXMUSIC (MUSIC_COUNT + ZC_MAXMIDIS)

typedef struct {
    bool    have_font, have_gui_pal, have_sfx, have_music;
    ZcSample sfx[SFX_COUNT];    /* by SFX_ number (sfx.dat's objects; 0 its signature) */
    ZcTune  music[MUSIC_COUNT]; /* zelda.dat's MUSIC */
    ZcGlyph font[256];          /* FONT_NES (fonts.dat) */
    uint8_t gui_pal[16][3];     /* PAL_GUI (zelda.dat): colours 240-255, 6-bit */
} ZcSysData;

extern ZcSysData zc_sys;

/* Find and read fonts.dat and zelda.dat: in dir, else beside the quest,
 * else in the current directory.  What's missing is left out (and said in
 * warn). */
void zc_sys_load(const char *dir, const char *qst, char *warn, size_t warnlen);
void zc_sys_free(void);

/* ── Items (zdefs.h) ─────────────────────────────────────────────────────── */

enum {
    IT_SWORD, IT_BRANG, IT_ARROW, IT_CANDLE, IT_WHISTLE, IT_BAIT, IT_LETTER, IT_POTION,
    IT_WAND, IT_RING, IT_WALLET, IT_AMULET, IT_SHIELD, IT_BOW, IT_RAFT, IT_LADDER, IT_BOOK,
    IT_MAGICKEY, IT_BRACELET, IT_FLIPPERS, IT_BOOTS, IT_HOOKSHOT, IT_LENS, IT_HAMMER,
    IT_DINSFIRE, IT_FARORESWIND, IT_NAYRUSLOVE, IT_BOMB, IT_SBOMB, IT_CLOCK, IT_KEY,
    IT_MAGICCONTAINER, IT_TRIFORCEPIECE, IT_MAP, IT_COMPASS, IT_BOSSKEY, IT_MAX
};

enum {
    I_RUPY, I_5RUPIES, I_HEART, I_BOMBS, I_CLOCK, I_SWORD, I_WSWORD, I_MSWORD, I_SHIELD,
    I_KEY, I_BCANDLE, I_RCANDLE, I_LETTER, I_ARROW, I_SARROW, I_BOW, I_BAIT, I_BRING,
    I_RRING, I_BRACELET, I_TRIFORCE, I_MAP, I_COMPASS, I_BRANG, I_MBRANG, I_WAND, I_RAFT,
    I_LADDER, I_HEARTC, I_BPOTION, I_RPOTION, I_WHISTLE, I_BOOK, I_MKEY, I_FAIRYMOVING,
    I_FBRANG, I_XSWORD, I_MSHIELD, I_20RUPIES, I_50RUPIES, I_200RUPIES, I_WALLET500,
    I_WALLET999, I_PILE, I_BIGTRI, I_SELECT, I_MISC1, I_MISC2, I_SBOMB, I_HCPIECE,
    I_AMULET, I_FLIPPERS, I_HOOKSHOT, I_LENS, I_HAMMER, I_BOOTS, I_L2BRACELET, I_GARROW,
    I_MAGICC, I_SMAGIC, I_LMAGIC, I_GRING, I_KILLALL, I_L2AMULET, I_DINSFIRE,
    I_FARORESWIND, I_NAYRUSLOVE, I_BOSSKEY, I_BOW2, I_FAIRYSTILL, I_MAX
};

#define IW_SWIM       24             /* weapon pictures */
#define IW_LINKSLASH  45
#define IW_MMETER     37

#define LI_TRIFORCE   1              /* lvlitems */
#define LI_MAP        2
#define LI_COMPASS    4
#define LI_BOSS       8
#define LI_BOSSKEY    16

#define HP_PER_HEART  16
#define MAGICPERBLOCK 32
#define ZC_MAXLEVELS  256

/* ── The game's state: all of it, so that it saves as it is ────────────── */

enum { UP, DOWN, LEFT, RIGHT };

/* Link's actions (link.h's actiontype: none, walking ...) */
enum { LA_NONE, LA_WALKING, LA_ATTACKING, LA_FREEZE, LA_HOLDING1, LA_HOLDING2,
       LA_RAFTING, LA_GOTHIT, LA_INWIND, LA_SCROLLING, LA_WON, LA_SWIMMING, LA_HOPPING,
       LA_SWIMHIT, LA_SWIMHOLD1, LA_SWIMHOLD2, LA_CASTING, LA_CLIMBCOVERTOP,
       LA_CLIMBCOVERBOTTOM, LA_DYING };

/* What the frames are doing (zc210_game.c): ZC's game_loop, and the
 * loops of its that run frames of their own (scrolling, fading, stepping
 * into a cave ...), as a stack of tasks, each where it's got to */
typedef struct {
    int32_t type, pc;
    int32_t a[10];              /* its arguments and locals */
} ZcTask;
#define ZC_TASKS 12

/* A subscreen item: a picture, animating (item: the parts it uses) */
typedef struct {
    int32_t id;                 /* 0: none */
    int32_t tile, cs, aframe, aclk, clk;
} ZcSubItem;

typedef struct {
    int32_t frame;              /* ZC's frame counter */
    bool    viewer;             /* the level viewer: no Link, no subscreen, no play */
    bool    started;
    uint8_t pad_[2];

    /* where */
    int32_t dmap, map, level, scr, homescr;
    ZcScreen tmpscr0;           /* the screen */
    ZcScreen layer[6], oldlayer[6];     /* its layers (tmpscr2); the old screen's when scrolling (tmpscr3) */

    /* the game (gamedata) */
    uint8_t items[IT_MAX];      /* bits by level; bombs a count */
    uint8_t lvlitems[ZC_MAXLEVELS];
    int32_t keys, rupies, maxlife, life, maxmagic, magic, magicdrainrate, canslash;
    int32_t maxbombs, hcpieces;
    int32_t bwpn, bpos, awpn;
    ZcSubItem bitem, aitem;

    /* Link: LinkClass's own (his sprite's are G.link) */
    struct {
        int32_t drunkclk, NayrusLoveShieldClk;
        bool    autostep, superman, refilling, inlikelike, inwallm, dontdraw;
        uint8_t pad_[2];
        int32_t attackclk, ladderx, laddery, pushing, fairyclk, refillclk, hclk;
        int32_t warpx, warpy, holdclk, holditem, attack, swordclk, didstuff, blowcnt;
        int32_t skipstep, lstep, hopclk, diveclk, whirlwind;   /* (bytes in ZC) */
        int32_t hitdir, ladderdir, lastdir[4];
        int32_t action;                                       /* LA_* */
        int32_t hshandle_id, hshead_id, itemclk;
        int32_t conveyor_flags;
        zfix    climb_cover_x, climb_cover_y;
    } L;

    /* the room */
    int32_t newscr_clk, opendoors;
    bool    loaded_guys, loaded_enemies;
    uint8_t pad2_[2];

    /* the frames: the task stack */
    ZcTask  task[ZC_TASKS];
    int32_t ntask;

    /* buttons: as pressed, and as ZC's rButton has seen them */
    uint32_t buttons, seen;

    /* the palette (6-bit RGB), and as it was for the translucency */
    uint8_t pal[256][3], trans_pal[256][3];

    /* combo animation: each combo's tile now, the animated ones' clocks */
    uint16_t combo_tile[ZC_MAXCOMBOS];
    uint16_t anim_clock[ZC_MAXCOMBOS + 1];

    /* ── the sprites ── */
    ZcSprite spr[ZC_SPRITES];   /* the pool (used: in a list, or mblock2/link) */
    ZcList  guys, items_list, Ewpns, Lwpns, Sitems, chainlinks, decorations;   /* (items: the game's) */
    ZcSprite mblock2;           /* the moving block */
    ZcSprite link;              /* Link, as a sprite: x, y, dir, tile ... */
    ZcScreen tmpscr1;           /* ZC's tmpscr[1]: the screen a cave was entered from */
    uint32_t rand_seed;         /* zc_rand's */

    /* ── gamedata (game.*) beyond the above ── */
    int32_t drupy, dmagic;
    uint16_t maps[255 * 128];   /* game.maps: mSECRET, mITEM ... by map << 7 | screen */
    uint8_t  game_guys[255 * 128];  /* game.guys: enemies left */
    uint8_t  visited_dmaps[ZC_MAXDMAPS];

    /* ── ZC's globals (zelda.cpp, guys.cpp, link.cpp), by their names ──
     * (currscr is scr, currmap map, currdmap dmap, dlevel level; game.X is
     * X: life, maxlife, rupies, keys, items, lvlitems, magic ...;
     * game.guys is game_guys) */
    bool    watch, freeze_guys, drawguys, blockpath, wand_dead, blockmoving, anymsg, anyprice;
    bool    hookshot_used, hookshot_frozen, pull_link, add_chainlink, del_chainlink, hs_fix;
    bool    checklink, ewind_restart, didpit, castnext, nosecretsounds, darkroom, fixed_door;
    bool    BSZ, is_on_conveyor, activated_timed_warp;
    bool    add_df1asparkle, add_df1bsparkle, add_nl1asparkle, add_nl1bsparkle,
            add_nl2asparkle, add_nl2bsparkle;
    bool    repaircharge, adjustmagic, learnslash, did_secret, COOLSCROLL, is_playing;
    bool    hasplayed, screenscrolling;
    bool    show_subscreen_dmap_dots, show_subscreen_numbers, show_subscreen_items,
            show_subscreen_life;
    uint8_t pad3_[2];
    int32_t continue_scrn, continue_dmap, currcset, swordhearts[4];
    int32_t fadeclk, conveyclk, lastentrance, lastentrance_dmap, loadside;
    int32_t prices[3][2];
    int32_t wand_x, wand_y, hasitem, whistleclk, arrow_x, arrow_y, brang_x, brang_y;
    int32_t chainlink_x, chainlink_y, hs_startx, hs_starty, hs_xdist, hs_ydist;
    int32_t clockclk, clock_zoras, pitx, pity, refill_what, heart_beep_timer;
    int32_t new_enemy_tile_start, nets, magictype, magiccastclk, castx, casty;
    int32_t df_x, df_y, nl1_x, nl1_y, nl2_x, nl2_y, add_asparkle, add_bsparkle;
    int32_t msgclk, msgstr, msgpos, msg_count, linkedmsgclk, dmapmsgclk;
    int32_t lensclk, lenscnt, warpscr, worldscr;
    int32_t itemindex, wallm_load_clk, sle_x, sle_y, sle_cnt, sle_clk, vhead, guyindex;
    int32_t magicdrainclk, fairy_cnt, cast_tempx, cast_tempy;
    int32_t lens_hint_item[ZC_MAXITEMS][2];
    int32_t lens_hint_weapon[256][5];   /* MAXWPNS: aclk, aframe, dir, x, y offsets (zc210_lens.c) */
    int32_t strike_hint, strike_hint_counter, strike_hint_timer;
    int32_t curtain;            /* getTriforce's: draw_screen_clip_rect_x1 (x2 = 255 - it) */
    uint8_t screengrid[22];
    uint8_t pad5_[2];
    int16_t visited[6];
    uint8_t guygrid[176];
    uint8_t pad4_[2];

    /* sounds: a voice for each SFX_ (Allegro's: playing, looping, where);
     * the music: what (jukebox's sel_music) and where (the sequencer's
     * player, as bytes) */
    struct {
        uint8_t  on, loop, pan, paused;
        uint32_t pos, frac;     /* source frame, 16-bit fraction */
    } voice[SFX_COUNT];
    int32_t  sel_music;
    uint8_t  music_on, pad6_[3];
    uint64_t music_player[32];   /* (SmfPlayer: 8-aligned) */

    /* msgdisplaybuf and pricesdisplaybuf: 256 x 168, drawn over the
     * playfield where not 0 */
    uint8_t msgbuf[256 * 168], pricesbuf[256 * 168];
    uint8_t temppal[256][3];    /* (wpn's tempal: the palette the lens/ice flash saves) */
    uint8_t deadsub[ZC210_W * 56];  /* the subscreen as it was at game over */

    /* the active subscreen (dosubscr): its items (Sitems), the cursor, and
     * the playfield as it was when it opened; game.bmaps: the rooms of
     * each level's map he's been in (bit 7) and the doors (bits 0-3) */
    struct {
        ZcSubItem it;
        int32_t   x, y;
    } sitems[32];
    int32_t   nsitems;
    ZcSubItem sel;
    uint8_t   subpf[ZC210_W * 168];
    uint8_t   bmaps[ZC_MAXDMAPS * 64];

    /* gamedata's rest (saved with the game), and the save it's from */
    int32_t  deaths, wlevel, cheat;
    uint32_t time;              /* frames played */
    bool     timevalid;
    uint8_t  pad7_[3];
    int32_t  currgame, listpos; /* the save file (-1: none), the select screen's page */
    /* what's been typed this frame (the name being registered) */
    uint32_t keybuf[16];
    int32_t  nkeys;
    /* the name being registered (the new file isn't a save until it's done,
     * so a savestate taken before can't leave a half-made one) */
    char     regname[9];
    bool     registering;
    uint8_t  pad8_[6];
    /* the ending's and the zap/wave warps' pictures: the screen as it was
     * (zapout's scrollbuf), the credits' scroll (232 rows), the ending's
     * subscreen and its 32 x 32 piece; kept here so savestates have them */
    uint8_t  fxbuf[256 * 240];
    uint8_t  endsub[256 * 56];
    uint8_t  endtmp[32 * 32];
    int32_t  wavepal;           /* wavyout/wavyin's palette: how white (0: none) */
    int32_t  introclk, intropos; /* putintro: the DMap's intro */
    bool     curtain_guys;      /* draw_screen_clip_rect_show_guys */
    bool     nolinkdot;         /* the ending's QMisc.colors.link_dot = 255 */
    uint8_t  pad9_[2];
    /* netplay (zc210_net.c): this copy's player, and what it did this
     * frame that the others share; set and read between the copies' frames */
    int32_t  np_player;         /* 0-based */
    int32_t  np_players;        /* 0: not netplay */
    uint32_t np_alive;          /* the players alive (bits), as of the frame before */
    int32_t  np_heal;           /* life it gained this frame (pickups, refills) */
    int32_t  np_target;         /* dead: the player watched */
    int32_t  np_respawn;        /* dead: respawn by this player (-1: not yet) */
    bool     np_dead;           /* down: watching the others */
    bool     np_money_done;     /* domoney's/domagic's step taken this frame (by any copy) */
    bool     np_magic_done;
    bool     np_quit;           /* chose QUIT after everyone was down */
    int32_t  music_start;       /* the frame the tune started (netplay: whether it's still on) */
    bool     np_lctx;           /* a Link's own code running (several on the screen) */
    uint8_t  pad11_[3];
} ZcGame;

/* The game being run: ZC's globals.  A pointer, so netplay can run a copy
 * of the game for each player (zc_select) */
extern ZcGame *zc_g;
#define G (*zc_g)

static inline bool btn(uint32_t b) { return (G.buttons & b) != 0; }
bool rbtn(uint32_t b);           /* pressed since last seen (rButton) */
void eat_buttons(void);

/* ── Drawing (zc210.c) ───────────────────────────────────────────────────── */

typedef struct ZcBmp {
    uint8_t *p;
    int stride;
    int cx0, cy0, cx1, cy1;     /* the clip: drawn where cx0 <= x < cx1 ... */
} ZcBmp;

enum { PUT, OVER, TRANS };       /* opaque; colour 0 transparent; and translucent */

extern uint8_t *framebuf;       /* (ZC210_W * ZC210_H, the game's being run: zc_select) */
extern ZcBmp fb_bmp;             /* framebuf, all of it */
#define ZC_SB_SIZE (512 * 352)    /* scrollbuf's */
/* Run another game (netplay's copies): its G, picture and scroll buffer */
void zc_select(ZcGame *g, uint8_t *fb, uint8_t *sb);
/* zc210_math.c: the same on every machine, for netplay */
double zc_sin(double x);
double zc_cos(double x);
double zc_atan2(double y, double x);

void draw_tile16(const ZcBmp *b, int tile, int x, int y, int cset, int flip, int mode);
void draw_tile8(const ZcBmp *b, int qtile, int x, int y, int cset, int flip, int mode);
void rectfill(const ZcBmp *b, int x0, int y0, int x1, int y1, int c);
void textout(const ZcBmp *b, const char *s, int x, int y, int fg, int bg);
int  text_length(const char *s);

bool is_dungeon(void);
int  mapdata(int x, int y);      /* MAPDATA: the combo at a pixel of the screen */
bool walkflag_at(int x, int y, int cnt);   /* _walkflag */
void loadpalset(int cset, int dataset);

/* the game's frames, as draw_screen draws them */
void draw_screen(void);
void draw_view(void);
void animate_combos(void);
void reset_animations(void);
void loadfullpal(void);
void loadfadepal(int dataset);
extern const uint8_t nes_pal[64 * 3];
int  reverse_NESpal(const uint8_t c[3]);
void loadscr(int tmp, int scr, int ldir);
void put_screen(const ZcScreen *s, int x, int y);
void sb_shift(int dir);
void sb_to_frame(int sx, int sy);
void draw_layer(const ZcBmp *b, int type, const ZcScreen *s, const ZcScreen *lay, int x, int y, int yofs);
void putdoor(int tmp, int side, int door);
void openshutters(void);
extern ZcBmp sb_bmp;

/* tiles.cpp's: draw_tile16/8 by another name */
static inline void overtile16(const ZcBmp *b, int t, int x, int y, int cs, int f) { draw_tile16(b, t, x, y, cs, f, OVER); }
static inline void puttile16(const ZcBmp *b, int t, int x, int y, int cs, int f) { draw_tile16(b, t, x, y, cs, f, PUT); }
static inline void overtile8(const ZcBmp *b, int t, int x, int y, int cs, int f) { draw_tile8(b, t, x, y, cs, f, OVER); }
static inline void puttile8(const ZcBmp *b, int t, int x, int y, int cs, int f) { draw_tile8(b, t, x, y, cs, f, PUT); }
static inline void overtiletranslucent16(const ZcBmp *b, int t, int x, int y, int cs, int f, int opacity)
{ (void)opacity; draw_tile16(b, t, x, y, cs, f, TRANS); }
static inline void overtiletranslucent8(const ZcBmp *b, int t, int x, int y, int cs, int f, int opacity)
{ (void)opacity; draw_tile8(b, t, x, y, cs, f, TRANS); }
void overtilecloaked16(const ZcBmp *b, int tile, int x, int y, int flip);
void overcombo(const ZcBmp *b, int x, int y, int cmb, int cset);
void putcombo(const ZcBmp *b, int x, int y, int cmb, int cset);
void draw_lens_under(void);           /* the Lens of Truth (zc210_lens.c): what's hidden, */
void draw_lens_over(void);            /* and the dark round it */
extern ZcBmp msg_bmp, prices_bmp;     /* msgdisplaybuf, pricesdisplaybuf: G.msgbuf, G.pricesbuf */
void clear_msgbuf(void);              /* clear_bitmap(msgdisplaybuf) */
void clear_pricesbuf(void);

/* Sounds and music (zc210_sound.c; zc_sys.cpp's) */
void sfx_loop(int id, int pan, bool loop);      /* sfx(index, pan, loop) */
static inline void sfx(int id, int pan) { sfx_loop(id, pan, false); }
static inline void sfx1(int id) { sfx_loop(id, 128, false); }     /* sfx(id) */
void stop_sfx(int id);
void pause_sfx(int id);
void resume_sfx(int id);
void cont_sfx(int id);
void adjust_sfx(int id, int pan, bool loop);
void kill_sfx(void);
int  pan(int x);
void music_stop(void);
void jukebox(int index);
void play_DmapMusic(void);
void map_bkgsfx(void);           /* (maps.cpp's) */
bool zc_music_playing(void);     /* midi_isplaying */
/* The copy heard (netplay; NULL: whichever runs): only it drives the synth */
extern ZcGame *zc_audible;
void zc_sound_set_audible(ZcGame *g);
void zc_sound_load(const char *sf2, const char *dir, const char *qst, char *warn, size_t wl);
void zc_sound_unload(void);
void zc_sound_post_load(void);

/* rand(): ZC's, but the game's own, so that it saves (0 .. 0x7FFFFFFF) */
int zc_rand(void);

/* ── The map (maps.cpp; zc210.c) ─────────────────────────────────────────── */

#define tmpscr (&G.tmpscr0)       /* ZC's tmpscr, tmpscr[0] (and tmpscr[1]: G.tmpscr1) */
static inline int isdungeon(void) { return is_dungeon(); }
static inline int MAPDATA(int x, int y) { return mapdata(x, y); }
int  MAPCSET(int x, int y);
int  MAPFLAG(int x, int y);
int  COMBOTYPE(int x, int y);
static inline bool _walkflag(int x, int y, int cnt) { return walkflag_at(x, y, cnt); }
bool water_walkflag(int x, int y, int cnt);
bool hit_walkflag(int x, int y, int cnt);
bool iswater(int combo);
bool iswater_type(int type);
bool isstepable(int combo);
bool hiddenstair(int tmp, bool redraw);
bool remove_lockblocks(int tmp, bool redraw);
bool remove_bosslockblocks(int tmp, bool redraw);
void hidden_entrance(int tmp, bool refresh, bool high16only);
bool findentrance(int x, int y, int flag, bool setflag);
bool hitcombo(int x, int y, int combotype);
bool hitflag(int x, int y, int flagtype);
int  nextscr(int dir);
void bombdoor(int x, int y);
void setmapflag(int flag);
void unsetmapflag(int flag);
bool getmapflag(int flag);
void setmapflag0(void);          /* setmapflag(): mITEM, or mBELOW in a cave */
void unsetmapflag0(void);
bool getmapflag0(void);
void loadlvlpal(int level);
void lighting(int funct, int dir);   /* 1: a candle lights a dark room (zc210_game.c) */
int  TriforceCount(void);

/* ── Link (zc210_link.c) ─────────────────────────────────────────────────── */

/* what of Link the rest asks of him (zelda.cpp's LinkX ... and Link.foo) */
zfix LinkX(void);                /* Link.getX(), Link.x: G.link.x */
zfix LinkY(void);
int  LinkDir(void);
int  LinkLStep(void);
int  LinkHClk(void);
zfix LinkModifiedX(void);
zfix LinkModifiedY(void);
int  LinkNayrusLoveShieldClk(void);
int  LinkAction(void);           /* LA_* */
bool LinkIsSwimming(void);       /* Link.isSwimming() */
void LinkFreeze(void);           /* Link.Freeze() */
void LinkUnfreeze(void);
void LinkBeatLikeLike(void);
void LinkSetX(int x);
void LinkSetY(int y);
bool getClock(void);
void setClock(bool state);
void CatchBrang(void);           /* Link.Catch() */
void getitem(int id);
void getdraggeditem(int j);
bool canget(int id);
void dospecialmoney(int index);

/* link.cpp's LinkClass (zc210_link2.c): link_ and the method's name */
void link_init(void);
void link_draw(const ZcBmp *b);
void link_draw_under(const ZcBmp *b);
void link_masked_draw(const ZcBmp *b);
void link_checkstab(void);
void link_checkhit(void);
void link_hitlink(int i);
bool link_doattack(void);
bool link_can_attack(void);
void link_movelink(void);
void link_movedir(int d);
void link_checkpushblock(void);
void link_checklocked(void);
void link_checklockblock(void);
void link_checkbosslockblock(void);
void link_checkitems(void);
void link_checktouchblk(void);
void link_fairycircle(void);
int  link_nextcombo(int cx, int cy, int cdir);
int  link_nextflag(int cx, int cy, int cdir);
void link_do_hopping(void);
void link_do_rafting(void);
void link_resetflags(bool all);
void link_reset_hookshot(void);
void link_reset_ladder(void);
void link_check_conveyor(void);
void link_setNayrusLoveShieldClk(int c);
bool isRaftFlag(int flag);
void setuplinktiles(int style);
void do_magic_casting(void);
void update_hookshot(void);
bool CarryLink(void);            /* guys.cpp: the wall master carries him off */

/* (more of zc210_link2.c) */
void linktile(int *tile, int *flip, int state, int dir, int style);
int  link_DrunkClock(void);
zfix link_getXOfs(void);
zfix link_getYOfs(void);
void link_setXOfs(int newxofs);
void link_setYOfs(int newyofs);
int  link_getHXOfs(void);
int  link_getHYOfs(void);
int  link_getHXSz(void);
int  link_getHYSz(void);
zfix link_getClimbCoverX(void);
zfix link_getClimbCoverY(void);
void link_setClimbCoverX(int new_x);
void link_setClimbCoverY(int new_y);
int  link_getClk(void);
int  link_getPushing(void);
bool link_isDiving(void);
bool link_isSwimming(void);
void link_setDontDraw(bool new_dontdraw);
void link_setHClk(int newhclk);
void link_Catch(void);
void link_check_slash_block(int bx, int by);
void link_check_wand_block(int bx, int by);
void link_check_pound_block(int bx, int by);
int  link_EwpnHit(void);
int  link_LwpnHit(void);
bool link_startwpn(int wpn);
void link_whistle_after(void);
void do_lens(void);
bool link_walkflag(int wx, int wy, int cnt, int d);
bool usekey(void);
int  touchcombo(int x, int y);
void link_StartRefill(int refill_why);
bool link_refill(void);
void link_getTriforce(int id);
void link_mode_potion(void);
void link_mode_whistle(void);

/* ZC's loops that run frames of their own (zc210_game.c): they start a
 * task, which runs once the caller has returned */
void stepforward(int steps);
void link_stepforward(int steps);
void walkdown(void);
void walkup(void);
void walkdown2(void);
void walkup2(void);
void blackscr(int fcnt, bool showsubscr);
void fade(int level, bool blackall, bool fromblack, bool total);
void openscreen(void);
void scrollscr(int dir, int destscr, int destdmap);
bool link_dowarp(int type);
void link_exitcave(void);
void link_stepout(void);
void link_gameover(void);
bool link_checkspecial(void);
void restart_level(void);
void getBigTri(void);
void ALLOFF(void);
int  warpcode(int dmap, int scr, int dw);
int  anim_3_4(int clk, int speed);
void linkstep(void);
int  link_modified_x(void);
int  link_modified_y(void);
/* The tasks (zc210_game.c runs them): what each returns, and what they are */
enum { YIELD, DONE, CALL };

enum {
    T_GAME,         /* game_loop, a frame at a time */
    T_ANIMATE,      /* LinkClass::animate */
    T_CHECKSCROLL,  /* LinkClass::checkscroll */
    T_SCROLL,       /* scrollscr(dir, destscr, destdmap) */
    T_STEP,         /* stepforward(steps) */
    T_WALK,         /* walkdown, walkup, walkdown2, walkup2 */
    T_BLACK,        /* blackscr(frames, show subscreen) */
    T_FADE,         /* fade(level, blackall, fromblack, total) */
    T_OPEN,         /* openscreen */
    T_SPECIAL,      /* checkspecial's going into a cave or warp */
    T_WARP,         /* dowarp(type) */
    T_EXITCAVE,     /* exitcave */
    T_STEPOUT,      /* stepout */
    T_GAMEOVER,     /* gameover, then cont_game */
    T_START,        /* init_game's and cont_game's and restart_level's ends */
    T_BIGTRI,       /* getBigTri */
    T_WAIT,         /* frames of nothing (the whistle's), then what's after */
    T_POTION,       /* a potion's refill */
    T_TRIFORCE,     /* getTriforce */
    T_SUBSCR,       /* dosubscr */
    T_SELECT,       /* titlescreen: select_game, then init_game (zc210_title.c) */
    T_REGISTER,     /* register_name */
    T_DETAILS,      /* game_details */
    T_GOMENU,       /* game_over: continue, save, retry */
    T_GANON,        /* ganon_intro */
    T_ENDING,       /* saved_Zelda's ending (zc_ending) */
    T_ZAP,          /* zapout (a[0] 0) and zapin (1) */
    T_WAVY,         /* wavyout (0) and wavyin (1) */
    T_SPECTATE,     /* netplay: down, watching the others till respawned */
    T_MAX
};

ZcTask *task_push(int type);
int t_select(ZcTask *t);
int t_register(ZcTask *t);
int t_details(ZcTask *t);
int t_gomenu(ZcTask *t);
void cont_game(void);
void zc_np_respawn(int dmap, int scr, int x, int y);   /* netplay: back, beside another */
/* zc210_net.c: another player's copy (not this one's), alive: where */
const ZcGame *zc_np_peer(int player);
ZcGame *zc_np_copy(int player);         /* (tests) */
/* The Links on this screen (zc210_net.c): one, unless netplay's players
 * share it.  G's Link fields (link, L, life, the B item, bombs, the
 * hookshot's, magic's ...) are one of them's, the current one; load
 * another (the others' are kept aside); before each one's animate, where
 * to go back to should it leave the screen (a split); the alive one
 * nearest a place; which of them is a player's (-1: not here) */
int  zc_nlinks(void);
int  zc_link_cur(void);
void zc_link_load(int i);
void zc_link_split_point(void);
int  zc_link_nearest(zfix x, zfix y);
int  zc_link_of(int player);
void link_draw_all(const ZcBmp *b);       /* every Link's (link_draw) */
void link_draw_under_all(const ZcBmp *b);
void zc_np_select(int player);          /* (tests: -1 the shown one) */
int  zc_np_worlds(void);                /* (tests) */
void zc_np_test_local(int player);      /* (tests: be this player's machine) */   /* NULL: this one's, or down, or none */
#define NP_COLOR(p) (241 + (p))   /* the players' colours (the GUI palette's, in netplay) */
#define NP_BLACK    249
const uint8_t *zc_np_pixels(void);       /* the picture, with the others on it */
void zc_np_palette(uint32_t argb[256]);  /* the players' colours */
void reset_status(void);
void dointro(void);
int t_ganon(ZcTask *t);         /* zc210_ending.c */
int t_ending(ZcTask *t);
const char *zc_save_name(void); /* the game's save file's name (zc210_title.c) */
void zc_ending_save(void);      /* the end of the game: saved, to start again */
bool zc_has_tune(int index);    /* (zc210_sound.c: tunes[index].midi) */

void zc_init_game(void);
void zc_reset_game(void);       /* G afresh (zc210.c: the frame, the save file, the buttons kept) */
void zc_saves_load(const char *qst);
void zc_to_title(void);
void zc_play_at(int dmap, int scr);
void zc_game_frame(void);
bool zc_scrolling(void);
void zc_game_post_load(void);

/* the triforce and the like-like and wall master (en2.c) */
void getBigTri_start(void);
bool getBigTri_frame(int f);
void getBigTri_end(void);
void eLikeLike_eatlink(ZcSprite *e);
void eWallM_grablink(ZcSprite *e);

/* item::~item (zc210_wpn.c) */
void item_destroy(ZcSprite *s);

/* ── Items and the subscreen (zc210_subscr.c) ────────────────────────────── */

int  current_item(int type);
bool can_use_item(int type, int it);
void select_bwpn(int xstep, int ystep);
void select_awpn(void);
int  item_tile_mod(void);
void ringcolor(void);
void putsubscr(void);
void markBmap(int dir);
void sb_lifemeter(const ZcBmp *b, int x, int y, int life, int maxlife);
void sb_blueframe(const ZcBmp *b, int x, int y, int xsize, int ysize);
const char *time_str(uint32_t t);
int TriforceCount(void);
/* A 16x16 tile's 128 bytes (a save's icon) */
void draw_tile16_data(const ZcBmp *b, const uint8_t *data, int x, int y, int cset, int mode);
void load_sitems(void);
/* The active subscreen as it is y lines into its scroll (0 or 6: open),
 * with the cursor or not, onto framebuf */
void draw_active_subscr(int y, bool cool, bool cursor);
