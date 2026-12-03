#pragma once
/*
 * Zelda Classic 2.10 as a GEMU engine (hardware/engine/zc210.c, with the
 * quest reader zc210_qst.c); hardware/machine/engine/machine_zc210.c is the
 * machine.  Written from ZC 2.10's source (reference/zc210-libretro).
 *
 * For now the engine is a level viewer: it loads a quest and draws its
 * screens one at a time, the way the game would show them on arrival.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ZC210_W 256
#define ZC210_H 224
#define ZC210_PLAYFIELD_Y 56   /* the passive subscreen is above it */

/* What the viewer is showing. */
typedef struct {
    int dmap, dmaps;           /* the DMap (its map, level and palette) and how many the quest has */
    int map, maps;             /* its map (0-based) and how many the quest has */
    int screen;                /* 0x00-0x7F: row in the high nibble, column in the low */
    int level;                 /* the DMap's level number (0 = overworld) */
    int type;                  /* 0 dungeon, 1 overworld, 2 cave, 3 BS-overworld */
    bool valid;                /* the screen has been made in the editor */
    char dmap_name[22];
    char dmap_title[22];
} Zc210View;

/* The quest: its title, author and the version of ZC that saved it. */
typedef struct {
    char title[66];
    char author[66];
    int zelda_version, build;
    int start_dmap;
} Zc210Quest;

/* Load a quest (.qst); false, with a message in err, if it can't be. */
bool zc210_load(const char *qst, char *err, size_t errlen);
void zc210_unload(void);
void zc210_quest(Zc210Quest *q);

/* The viewer: show a DMap's screen; screen < 0 is the DMap's continue
 * screen (where the game starts you on it). */
void zc210_view(int dmap, int screen);
void zc210_view_info(Zc210View *v);
/* A frame: animated combos advance and the screen is drawn again. */
void zc210_view_frame(void);
/* The picture: 256x224 palette indices, and the palette as 0xAARRGGBB. */
const uint8_t *zc210_pixels(void);
void zc210_palette(uint32_t argb[256]);
