#pragma once
/*
 * Zelda Classic 2.10 quests (.qst): what the engine keeps of one, and the
 * loader (zc210_qst.c).  Only what the engine uses is kept; the format is
 * ZC 2.10's (qst.cpp in reference/zc210-libretro), from 1.93 on, when
 * quests became a list of tagged sections.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ZC_VERSION        0x0210     /* the newest quest version 2.10 plays */
#define ZC_MAPSCRS        136        /* screens per map: 128 and 8 for warp rooms etc. */
#define ZC_MAXDMAPS       256
#define ZC_MAXCOMBOS      65280
#define ZC_MAXTILES       65520
#define ZC_MAXDOORSETS    256
#define ZC_TILE_BYTES     128        /* 16x16, 4 bits a pixel */
#define ZC_PAL_SETS       3373       /* colour data: csets of 16 RGB (6-bit) colours */
#define ZC_RULES_BYTES    20
#define ZC_MAXITEMS       256
#define ZC_MAXWPNS        256

/* Palette layout (pal.h) */
#define ZC_PAL_LEVEL      15         /* the first level's palette */
#define ZC_PAL_LEVEL_SETS 13         /* csets per level (its own and its fades) */

/* DMap types (the low 7 bits of type) */
enum { ZC_DM_DUNGEON, ZC_DM_OVERWORLD, ZC_DM_CAVE, ZC_DM_BSOVERWORLD };

/* Door kinds on a screen (door[4]: up, down, left, right) */
enum {
    ZC_D_WALL, ZC_D_OPEN, ZC_D_LOCKED, ZC_D_UNLOCKED, ZC_D_SHUTTER, ZC_D_5,
    ZC_D_BOMB, ZC_D_BOMBED, ZC_D_WALK, ZC_D_9, ZC_D_BOSS, ZC_D_OPENBOSS,
    ZC_D_OPENSHUTTER, ZC_D_13, ZC_D_1WAYSHUTTER,
};
/* ... and the door combo set's pictures of them */
enum { ZC_DT_PASS, ZC_DT_LOCK, ZC_DT_SHUT, ZC_DT_BOSS, ZC_DT_OLCK, ZC_DT_OSHT,
       ZC_DT_OBOS, ZC_DT_WALL, ZC_DT_BOMB, ZC_DT_WALK, ZC_DT_MAX };

/* Combo types and screen flags the drawing cares about */
#define ZC_C_OVERHEAD     43
#define ZC_C_EYEBALL_A    52
#define ZC_C_EYEBALL_B    53
#define ZC_MF_PUSHUD      1
#define ZC_MF_PUSH4       2
#define ZC_MF_PUSHLR      47
#define ZC_MF_PUSHRINS    65
#define ZC_MF_PUSHED      92

/* More combo types */
#define ZC_C_WATER        3
#define ZC_C_WALKSLOW     13
#define ZC_C_SWIMWARP     18
#define ZC_C_DIVEWARP     19

/* Quest rules (bit numbers) */
#define ZC_QR_BSZELDA     4
#define ZC_QR_FASTDNGN    7
#define ZC_QR_NOLEVEL3FIX 8
#define ZC_QR_FREEFORM    17
#define ZC_QR_CONTFULL    20
#define ZC_QR_LINKDUNGEONPOSFIX 23
#define ZC_QR_ENABLEMAGIC 48
#define ZC_QR_FULLLTM     67
#define ZC_QR_LINKFLICKER 69

/* Screen flags (flags, flags2, flags3) */
#define ZC_F_LADDER       0x20       /* flags */
#define ZC_F_MAZE         0x40
#define ZC_WF_UP          1          /* flags2: side warps */
#define ZC_WF_DOWN        2
#define ZC_WF_LEFT        4
#define ZC_WF_RIGHT       8
#define ZC_F_INVISLINK    8          /* flags3 */
#define ZC_F_NOSUBSCR     16

typedef struct {
    uint16_t tile;
    uint8_t  flip;               /* 1 horizontal, 2 vertical, 4 rotated */
    uint8_t  walk, type;
    uint8_t  csets;              /* high nibble: quarters with cset + low nibble (signed) */
    uint8_t  frames, speed;      /* animation: tiles and frames per tile */
    uint16_t nextcombo;          /* what it becomes after its animation */
    uint8_t  nextcset;
} ZcCombo;

typedef struct {
    uint8_t  valid;
    uint8_t  guy, room, item;
    uint16_t str;
    uint8_t  warpreturnx, warpreturny, stairx, stairy, itemx, itemy, color, enemyflags;
    uint16_t enemy[10];
    uint8_t  pattern;
    uint16_t undercombo;
    uint8_t  undercset;
    uint16_t catchall;
    uint16_t secretcombo[128];
    uint8_t  secretcset[128], secretflag[128];
    uint8_t  tilewarptype, tilewarpdmap, tilewarpscr;
    uint8_t  sidewarptype, sidewarpdmap, sidewarpscr;
    uint8_t  warparrivalx, warparrivaly;
    uint8_t  exitdir, path[4];   /* a maze's way out */
    uint8_t  flags, flags2, flags3;
    uint16_t timedwarptics;
    uint8_t  door[4];
    uint16_t door_combo_set;
    uint8_t  layermap[6];        /* 1-based map, 0 = no layer */
    uint8_t  layerscreen[6];
    uint8_t  layeropacity[6];    /* 255 opaque, otherwise translucent */
    uint16_t data[176];          /* combos, 16 by 11 */
    uint8_t  sflag[176];
    uint8_t  cset[176];
} ZcScreen;

typedef struct {
    uint8_t map, level, xoff, compass, color, midi, cont, type;
    uint8_t grid[8];
    char    name[22], title[22];
    char    intro[73];           /* shown the first time he's in the DMap */
    uint16_t minimap_tile[2];    /* the subscreen's map: without, with the level's map */
    uint8_t  minimap_cset[2];
    uint16_t largemap_tile[2];   /* the active subscreen's map of a level: the same */
    uint8_t  largemap_cset[2];
    bool    used;                /* anything set (ZC's count_dmaps) */
} ZcDMap;

/* An item's or weapon's picture (itemdata, wpndata) */
typedef struct {
    uint16_t tile;
    uint8_t  misc;               /* items: 1 flashes, 2 two-handed */
    uint8_t  csets;              /* low nibble; flashing: high nibble too */
    uint8_t  frames, speed, delay;
    uint8_t  type;               /* weapons */
    int32_t  ltm;                /* items: what having it adds to Link's tiles */
} ZcItemData;

/* The subscreen's colours and pictures (zcolors) */
typedef struct {
    uint8_t  text, caption, overw_bg, dngn_bg, dngn_fg, cave_fg, bs_dk, bs_goal;
    uint8_t  compass_lt, compass_dk, subscr_bg, triframe_color, link_dot;
    uint8_t  bmap_bg, bmap_fg;
    uint8_t  triforce_cset, triframe_cset, overworld_map_cset, dungeon_map_cset,
             blueframe_cset;
    uint16_t triforce_tile, triframe_tile, overworld_map_tile, dungeon_map_tile,
             blueframe_tile, hcpieces_tile;
    uint8_t  hcpieces_cset;
} ZcColors;

/* A tune: as a standard MIDI file (from Allegro's MIDI), and how ZC plays
 * it (zelda.cpp's music: start, loop points in beats, volume 0-255) */
typedef struct {
    uint8_t *smf;               /* NULL: none */
    size_t   smf_len;
    char     title[21];
    int32_t  start, loop_start, loop_end;
    bool     loop;
    int32_t  volume;
} ZcTune;
#define ZC_MAXMIDIS 252

/* Allegro's MIDI (divisions, 32 tracks each a length and its data, big
 * endian) as a standard MIDI file (malloc'd); NULL if it isn't one.  *used:
 * the bytes it took. */
uint8_t *zc_allegro_midi_to_smf(const uint8_t *d, size_t n, size_t *smf_len, size_t *used);

/* How a new game starts (zinitdata) */
typedef struct {
    /* items: levels (sword etc. as bits of the levels had) */
    uint8_t raft, ladder, book, key, flippers, boots, ring, sword, shield, wallet,
            bracelet, amulet, bow, candle, boomerang, arrow, potion, whistle, bombs,
            super_bombs, wand, letter, lens, hookshot, bait, hammer, dins_fire,
            farores_wind, nayrus_love, cloak;
    uint8_t hc, start_heart, cont_heart, hcp, max_bombs, keys;
    uint16_t rupies;
    uint8_t triforce;
    uint8_t map[32], compass[32], boss_key[32];   /* bits by level */
    uint8_t misc[16];
    uint8_t sword_hearts[4];
    uint8_t last_map, last_screen, max_magic, magic;
    uint8_t beam_hearts[4], beam_percent, beam_power[4], hookshot_links;
    uint8_t msg_more_x, msg_more_y;  /* the "more..." arrow */
    uint8_t subscreen;           /* 0 original, 1 new, 2 revision 2 */
    uint8_t start_dmap, linkwalkstyle;
} ZcInit;


typedef struct {
    uint16_t combo_u[9][4], combo_d[9][4], combo_l[9][6], combo_r[9][6];
    uint8_t  cset_u[9][4], cset_d[9][4], cset_l[9][6], cset_r[9][6];
    uint16_t bomb_u[2], bomb_d[2], bomb_l[3], bomb_r[3];
    uint8_t  bombcset_u[2], bombcset_d[2], bombcset_l[3], bombcset_r[3];
} ZcDoorSet;

/* Shops, info rooms (miscQdata) */
typedef struct {
    uint8_t  item[3];
    uint16_t price[3];
} ZcShop;

typedef struct {
    uint16_t str[3];
    uint16_t price[3];
} ZcInfo;

typedef struct {
    uint8_t dmap[8], scr[8], size;
} ZcWarpRing;

/* A message (MsgStr) */
typedef struct {
    char     s[74];              /* 73 and a 0 */
    uint16_t nextstring;
} ZcMsg;

typedef struct {
    char     title[66], author[66];
    int      version, build;      /* of the ZC that saved it */
    uint8_t  rules[ZC_RULES_BYTES];
    int      start_dmap;
    ZcInit   init;
    ZcColors colors;
    ZcItemData items[ZC_MAXITEMS], weapons[ZC_MAXWPNS];
    ZcShop   shops[16];
    ZcInfo   infos[16];
    ZcWarpRing warprings[8];
    uint8_t  windwarp[9][2];     /* dmap, screen */
    uint8_t  triforce[8];
    uint16_t icons[4];           /* the save files' Link, by ring */
    uint16_t endstring;
    ZcTune   tunes[ZC_MAXMIDIS];     /* the quest's MIDIs (DMap music 4 on) */
    ZcMsg    *msgs;              /* msg_count of them; 0 is "(None)" */
    int      msg_count;

    ZcDMap   dmaps[ZC_MAXDMAPS];
    int      map_count;
    ZcScreen *screens;           /* map_count * ZC_MAPSCRS */
    ZcCombo  *combos;            /* ZC_MAXCOMBOS */
    ZcDoorSet *doorsets;         /* ZC_MAXDOORSETS */
    uint8_t  *tiles;             /* tile_count * ZC_TILE_BYTES */
    int      tile_count;
    uint8_t  colordata[ZC_PAL_SETS * 16 * 3];
} ZcQuest;

/* Read a quest; NULL, with why in err, if it can't be. */
ZcQuest *zc_quest_load(const char *path, char *err, size_t errlen);
void zc_quest_free(ZcQuest *q);

static inline bool zc_bit(const uint8_t *bits, int bit)
{
    return (bits[bit >> 3] >> (bit & 7)) & 1;
}

static inline bool zc_rule(const ZcQuest *q, int bit)
{
    return zc_bit(q->rules, bit);
}

/* Allegro's packfiles (used by the quests and ZC's own data files): the
 * contents of one read whole, password "longtan".  in is changed. */
bool zc_unpack(uint8_t *in, size_t n, uint8_t **out, size_t *outn);
bool zc_lzss(const uint8_t *in, size_t n, uint8_t **out, size_t *outn);
uint8_t *zc_read_file(const char *path, size_t *n);
