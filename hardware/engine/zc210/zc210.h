#pragma once
/*
 * Zelda Classic 2.10 as a GEMU engine: the quest reader (zc210_qst.c), the
 * screens (zc210.c), the game's frames (zc210_game.c), Link
 * (zc210_link2.c), enemies, weapons and items, the subscreens
 * (zc210_subscr.c), the select screen and the save files (zc210_title.c),
 * the sound (zc210_sound.c) and ZC's own data files (zc210_dat.c);
 * hardware/machine/engine/machine_zc210.c is the machine.  Written from ZC
 * 2.10's source (reference/zc210-libretro, reference/ZQuestClassic).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ZC210_W 256
#define ZC210_H 224
#define ZC210_PLAYFIELD_Y 56   /* the passive subscreen is above it */

/* The buttons (ZC's controls) */
enum {
    ZC210_UP = 1, ZC210_DOWN = 2, ZC210_LEFT = 4, ZC210_RIGHT = 8,
    ZC210_A = 16, ZC210_B = 32, ZC210_START = 64, ZC210_SELECT = 128,
    ZC210_L = 256, ZC210_R = 512, ZC210_MAP = 1024,
};

/* Where the game is. */
typedef struct {
    int dmap, dmaps;           /* the DMap (its map, level and palette) and how many the quest has */
    int map, maps;             /* its map (0-based) and how many the quest has */
    int screen;                /* 0x00-0x7F: row in the high nibble, column in the low */
    int level;                 /* the DMap's level number (0 = overworld) */
    int type;                  /* 0 dungeon, 1 overworld, 2 cave, 3 BS-overworld */
    bool valid;                /* the screen has been made in the editor */
    bool scrolling;            /* (or stepping through a door) */
    int link_x, link_y, link_dir;   /* dir: 0 up, 1 down, 2 left, 3 right */
    int life, maxlife;         /* in 16ths of a heart */
    char dmap_name[22];
    char dmap_title[22];
} Zc210View;

/* The quest: its title, author and the version of ZC that saved it. */
typedef struct {
    char title[66];
    char author[66];
    int zelda_version, build;
    int start_dmap;
    int dmaps, maps;
} Zc210Quest;

/* Load a quest (.qst) and start a game; false, with a message in err, if it
 * can't be.  sysdir: where ZC's fonts.dat and zelda.dat are (NULL: beside
 * the quest, or in the current directory); without them, a warning. */
bool zc210_load(const char *qst, const char *sysdir, char *err, size_t errlen);
const char *zc210_warning(void);
void zc210_unload(void);
void zc210_quest(Zc210Quest *q);

/* The game: a new one at once (no save file), or the select screen (the
 * save files: register, copy, delete, play); a frame of it with these
 * buttons held, and what's been typed for it (the name being registered:
 * characters, '\b' Backspace, 0x7F Delete, 0x1B Escape). */
void zc210_new_game(void);
void zc210_title(void);
void zc210_typed(uint32_t ch);
void zc210_frame(uint32_t buttons);
/* The quest's save files: this file (before zc210_load; NULL or "": none
 * kept) */
void zc210_set_save_path(const char *path);
void zc210_info(Zc210View *v);
/* Link to a DMap's screen (screen < 0: where the DMap starts you). */
void zc210_warp(int dmap, int screen);

/* All of the game's state, to save and load (as bytes); after loading it,
 * zc210_post_load. */
void *zc210_state(size_t *n);
void zc210_post_load(void);

/* The sound: stereo at rate Hz (default 48000), n frames of it as the game
 * now is (call it before each frame for the time since the last).  Music
 * needs a SoundFont: sf2/default.sf2 in sysdir or beside the quest. */
void zc210_audio_rate(int rate);
void zc210_set_soundfont(const char *path);     /* before zc210_load; NULL: look for one */
void zc210_audio(float *left, float *right, unsigned n);

/* The picture: 256x224 palette indices, and the palette as 0xAARRGGBB. */
const uint8_t *zc210_pixels(void);
void zc210_palette(uint32_t argb[256]);

/* The level viewer, for tests: a screen as on arrival, alone (no Link, no
 * subscreen); then frames of it, combos animating. */
void zc210_view(int dmap, int screen);
void zc210_view_frame(void);
#define zc210_view_info zc210_info

/* Netplay (zc210_net.c; not in ZC): a game for up to ZC210_NP_MAX players,
 * each with their own Link and sharing what they find.  Every machine runs
 * every player's copy of the game, in lockstep, from everyone's buttons
 * (zc210_np_frame instead of zc210_frame); the picture and sound are this
 * machine's player's (local, 0-based), or whoever they watch while down.
 * The player's own game is left as it was, and back after zc210_np_end. */
#define ZC210_NP_MAX 8
bool zc210_np_begin(int players, int local);    /* a new game of the quest for everyone */
void zc210_np_frame(const uint32_t *buttons);   /* each player's, [players] */
void zc210_np_end(void);
bool zc210_np_active(void);
void zc210_np_set_name(int player, const char *name);   /* shown over their Link */
bool zc210_np_quit(void);       /* this machine's player chose QUIT (leave the game) */
uint32_t zc210_np_hash(void);   /* every copy's state, for desync checks */
