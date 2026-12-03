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

/* Quest rules (bit numbers) */
#define ZC_QR_NOLEVEL3FIX 8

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
    bool    used;                /* anything set (ZC's count_dmaps) */
} ZcDMap;

typedef struct {
    uint16_t combo_u[9][4], combo_d[9][4], combo_l[9][6], combo_r[9][6];
    uint8_t  cset_u[9][4], cset_d[9][4], cset_l[9][6], cset_r[9][6];
    uint16_t bomb_u[2], bomb_d[2], bomb_l[3], bomb_r[3];
    uint8_t  bombcset_u[2], bombcset_d[2], bombcset_l[3], bombcset_r[3];
} ZcDoorSet;

typedef struct {
    char     title[66], author[66];
    int      version, build;      /* of the ZC that saved it */
    uint8_t  rules[ZC_RULES_BYTES];
    int      start_dmap;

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

static inline bool zc_rule(const ZcQuest *q, int bit)
{
    return (q->rules[bit >> 3] >> (bit & 7)) & 1;
}
