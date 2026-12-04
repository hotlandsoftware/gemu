/*
 * Zelda Classic 2.10: the saved games and the screens around them
 * (title.cpp): the select screen (the three Links: register your name,
 * copy file, delete file, a file's details), and game over's continue,
 * save, retry.
 *
 * As ZC 2.10 for Windows has them, the name's typed (Enter ends it, the
 * arrow keys move along it, Backspace and Delete take letters out, B or
 * Escape give up), and the files are the quest's own: up to 15 of them,
 * in one file (zc210_set_save_path), GEMU's format: "GEMU ZC210 SAVES",
 * a version, the count, then each file's fields (little-endian).  Like
 * libretro's ZC, a file's written whenever one's registered, copied,
 * deleted or saved.
 */
#include "zc210_int.h"
#include <stdio.h>
#include <string.h>

#define MAXSAVES 15
#define SAVE_MAGIC "GEMU ZC210 SAVES"
#define SAVE_VERSION 1
#define csICON 12

/* A save file: gamedata */
typedef struct {
    char     name[9];
    uint8_t  quest;             /* 0: none; 0xFF: the quest (always, here) */
    int32_t  life, maxlife, drupy, rupies, deaths, keys, maxbombs, wlevel, cheat;
    uint8_t  items[IT_MAX];
    char     title[66];
    uint8_t  hasplayed, timevalid;
    uint32_t time;
    uint8_t  lvlitems[ZC_MAXLEVELS];
    int32_t  hcpieces, continue_scrn, continue_dmap, magic, maxmagic, dmagic, magicdrainrate,
             canslash;
    uint8_t  visited[ZC_MAXDMAPS];
    uint8_t  bmaps[ZC_MAXDMAPS * 64];
    uint16_t maps[255 * 128];
    uint8_t  guys[255 * 128];
    char     qstpath[80];
    uint8_t  icon[128], pal[48];
} ZcSave;

static ZcSave saves[MAXSAVES];
static int savecnt;
static char save_path[4096];
static char qst_name[80];

static const uint8_t left_arrow_str[] = { 132, 0 };
static const uint8_t right_arrow_str[] = { 133, 0 };

/* ── The file ────────────────────────────────────────────────────────────── */

void zc210_set_save_path(const char *path)
{
    snprintf(save_path, sizeof save_path, "%s", path ? path : "");
}

typedef struct {
    uint8_t *p;
    size_t   n, cap, at;
    bool     bad;
} Buf;

static void put(Buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 1 << 20;
        while (c < b->n + n)
            c *= 2;
        uint8_t *q = realloc(b->p, c);
        if (!q) {
            b->bad = true;
            return;
        }
        b->p = q;
        b->cap = c;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}

static void put32(Buf *b, uint32_t v)
{
    uint8_t d[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    put(b, d, 4);
}

static void get(Buf *b, void *d, size_t n)
{
    if (b->at + n > b->n) {
        b->bad = true;
        memset(d, 0, n);
        return;
    }
    memcpy(d, b->p + b->at, n);
    b->at += n;
}

static uint32_t get32(Buf *b)
{
    uint8_t d[4];
    get(b, d, 4);
    return (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
}

/* Each field, one way or the other */
static void fields(Buf *b, ZcSave *s, bool out)
{
#define B(f) (out ? put(b, (f), sizeof(f)) : get(b, (f), sizeof(f)))
#define W(f) do { if (out) put32(b, (uint32_t)(f)); else (f) = (__typeof__(f))get32(b); } while (0)
    B(s->name);
    W(s->quest);
    W(s->life); W(s->maxlife); W(s->drupy); W(s->rupies); W(s->deaths); W(s->keys);
    W(s->maxbombs); W(s->wlevel); W(s->cheat);
    B(s->items);
    B(s->title);
    W(s->hasplayed); W(s->timevalid); W(s->time);
    B(s->lvlitems);
    W(s->hcpieces); W(s->continue_scrn); W(s->continue_dmap); W(s->magic); W(s->maxmagic);
    W(s->dmagic); W(s->magicdrainrate); W(s->canslash);
    B(s->visited);
    B(s->bmaps);
    for (int i = 0; i < 255 * 128; i++)
        W(s->maps[i]);
    B(s->guys);
    B(s->qstpath);
    B(s->icon);
    B(s->pal);
#undef B
#undef W
    s->name[8] = s->title[65] = s->qstpath[79] = 0;
}

/* The quest's files (load_savedgames): none if there's no file, or it's
 * not one; a file of another quest is left out */
static void load_saves(const char *qst)
{
    memset(saves, 0, sizeof saves);
    savecnt = 0;
    const char *base = qst ? strrchr(qst, '/') : NULL;
#ifdef _WIN32
    const char *b2 = qst ? strrchr(qst, '\\') : NULL;
    if (b2 > base)
        base = b2;
#endif
    snprintf(qst_name, sizeof qst_name, "%s", base ? base + 1 : qst ? qst : "");
    if (!save_path[0])
        return;
    FILE *f = fopen(save_path, "rb");
    if (!f)
        return;
    Buf b = { 0 };
    uint8_t chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
        put(&b, chunk, n);
    fclose(f);
    char magic[16];
    get(&b, magic, 16);
    uint32_t ver = get32(&b), count = get32(&b);
    if (!b.bad && !memcmp(magic, SAVE_MAGIC, 16) && ver == SAVE_VERSION) {
        int k = 0;
        static ZcSave s;
        for (uint32_t i = 0; i < count && k < MAXSAVES; i++) {
            memset(&s, 0, sizeof s);
            fields(&b, &s, false);
            if (b.bad)
                break;
            if (s.title[0] && strcmp(s.title, Q->title))
                continue;
            saves[k++] = s;
        }
    }
    free(b.p);
    while (savecnt < MAXSAVES && saves[savecnt].quest > 0)
        ++savecnt;
}

/* save_savedgames: by way of a new file, put in place */
static void write_saves(void)
{
    if (!save_path[0])
        return;
    Buf b = { 0 };
    put(&b, SAVE_MAGIC, 16);
    put32(&b, SAVE_VERSION);
    put32(&b, MAXSAVES);
    for (int i = 0; i < MAXSAVES; i++)
        fields(&b, &saves[i], true);
    if (b.bad) {
        free(b.p);
        return;
    }
    char tmp[4200];
    snprintf(tmp, sizeof tmp, "%s.tmp", save_path);
    FILE *f = fopen(tmp, "wb");
    if (f) {
        bool ok = fwrite(b.p, 1, b.n, f) == b.n;
        ok = fclose(f) == 0 && ok;
        if (ok) {
#ifdef _WIN32
            remove(save_path);
#endif
            if (rename(tmp, save_path) != 0)
                remove(tmp);
        } else {
            remove(tmp);
        }
    }
    free(b.p);
}

void zc_saves_load(const char *qst)
{
    load_saves(qst);
}

/* ── The game and its file ───────────────────────────────────────────────── */

/* load_game_icon: Link's picture by his ring (the quest's, else tile 28),
 * and its colours */
static void load_game_icon(ZcSave *g)
{
    int i = 0;
    for (int j = 3; j > 0; j--)
        if (g->items[itype_ring] & (1 << (j - 1))) {
            i = j;
            break;
        }
    int t = Q->icons[i];
    if (t < 0 || t >= Q->tile_count)
        t = 0;
    int tile = t ? t : 28;
    if (tile < Q->tile_count)
        memcpy(g->icon, Q->tiles + (size_t)tile * ZC_TILE_BYTES, 128);
    int set = t ? i + spICON1 + 3343 : i ? i - 1 + spBLUE + 3343 : 6;
    if (set < ZC_PAL_SETS)
        memcpy(g->pal, Q->colordata + (size_t)set * 16 * 3, 48);
}

static void save_from_game(ZcSave *s)
{
    s->life = G.life; s->maxlife = G.maxlife; s->drupy = G.drupy; s->rupies = G.rupies;
    s->deaths = G.deaths; s->keys = G.keys; s->maxbombs = G.maxbombs; s->wlevel = G.wlevel;
    s->cheat = G.cheat;
    memcpy(s->items, G.items, sizeof s->items);
    s->hasplayed = G.hasplayed;
    s->time = G.time;
    s->timevalid = G.timevalid;
    memcpy(s->lvlitems, G.lvlitems, sizeof s->lvlitems);
    s->hcpieces = G.hcpieces; s->continue_scrn = G.continue_scrn; s->continue_dmap = G.continue_dmap;
    s->magic = G.magic; s->maxmagic = G.maxmagic; s->dmagic = G.dmagic;
    s->magicdrainrate = G.magicdrainrate; s->canslash = G.canslash;
    memcpy(s->visited, G.visited_dmaps, sizeof s->visited);
    memcpy(s->bmaps, G.bmaps, sizeof s->bmaps);
    memcpy(s->maps, G.maps, sizeof s->maps);
    memcpy(s->guys, G.game_guys, sizeof s->guys);
}

static void game_from_save(const ZcSave *s)
{
    G.life = s->life; G.maxlife = s->maxlife; G.drupy = s->drupy; G.rupies = s->rupies;
    G.deaths = s->deaths; G.keys = s->keys; G.maxbombs = s->maxbombs; G.wlevel = s->wlevel;
    G.cheat = s->cheat;
    memcpy(G.items, s->items, sizeof s->items);
    G.hasplayed = s->hasplayed;
    G.time = s->time;
    G.timevalid = s->timevalid;
    memcpy(G.lvlitems, s->lvlitems, sizeof s->lvlitems);
    G.hcpieces = s->hcpieces; G.continue_scrn = s->continue_scrn; G.continue_dmap = s->continue_dmap;
    G.magic = s->magic; G.maxmagic = s->maxmagic; G.dmagic = s->dmagic;
    G.magicdrainrate = s->magicdrainrate; G.canslash = s->canslash;
    memcpy(G.visited_dmaps, s->visited, sizeof s->visited);
    memcpy(G.bmaps, s->bmaps, sizeof s->bmaps);
    memcpy(G.maps, s->maps, sizeof s->maps);
    memcpy(G.game_guys, s->guys, sizeof s->guys);
}

/* game over's (and the pause menu's) save: the game into its file */
static void save_game(void)
{
    if (G.currgame < 0 || G.currgame >= MAXSAVES || !saves[G.currgame].quest)
        return;
    save_from_game(&saves[G.currgame]);
    load_game_icon(&saves[G.currgame]);
    write_saves();
}

const char *zc_save_name(void)
{
    return G.currgame >= 0 && G.currgame < savecnt ? saves[G.currgame].name : "";
}

/* zc_ending's end: he starts again from the start (saved) */
void zc_ending_save(void)
{
    G.continue_dmap = Q->init.start_dmap;
    G.continue_scrn = 0xFF;
    save_game();
}

/* The game afresh, on the select screen (titlescreen) */
void zc_to_title(void)
{
    zc_reset_game();
    memset(framebuf, 0, ZC210_W * ZC210_H);
    task_push(T_SELECT);
}

/* ── The select screen ───────────────────────────────────────────────────── */

enum { MODE_SELECT, MODE_REGISTER, MODE_COPY = 2, MODE_DELETE = 3 };

/* selectscreen, select_mode/copy_mode/delete_mode (what's lit), list_saves */
static void draw_select(int hilite)
{
    memset(framebuf, 0, ZC210_W * ZC210_H);
    sb_blueframe(&fb_bmp, 24, 48, 26, 20);
    textout(&fb_bmp, "- S E L E C T -", 64, 24, 1, 0);
    textout(&fb_bmp, " NAME ", 80, 48, 1, 0);
    textout(&fb_bmp, " LIFE ", 152, 48, 1, 0);
    textout(&fb_bmp, "REGISTER YOUR NAME", 48, 152, hilite == MODE_REGISTER ? 3 : 1, -1);
    textout(&fb_bmp, "COPY FILE", 48, 168, hilite == MODE_COPY ? 3 : 1, -1);
    textout(&fb_bmp, "DELETE FILE", 48, 184, hilite == MODE_DELETE ? 3 : 1, -1);

    if (savecnt + G.registering > 3) {
        if (G.listpos >= 3)
            textout(&fb_bmp, (const char *)left_arrow_str, 96, 60, 3, -1);
        if (G.listpos + 3 < savecnt)
            textout(&fb_bmp, (const char *)right_arrow_str, 176, 60, 3, -1);
        char s[32];
        snprintf(s, sizeof s, "%2d - %-2d", G.listpos + 1, G.listpos + 3);
        textout(&fb_bmp, s, 112, 60, 3, -1);
    }
    static const ZcSave none;
    for (int i = 0; i < 3; i++) {
        int n = G.listpos + i, ypos = i * 24 + 56;
        const ZcSave *s = n < savecnt ? &saves[n] : &none;
        if (n < savecnt) {
            sb_lifemeter(&fb_bmp, 144, ypos + 24 + (s->maxlife > 16 * HP_PER_HEART ? 8 : 0),
                         s->maxlife, s->maxlife);
            textout(&fb_bmp, s->name, 72, ypos + 16, 1, -1);
            if (s->quest) {
                char d[8];
                snprintf(d, sizeof d, "%3d", s->deaths);
                textout(&fb_bmp, d, 72, ypos + 24, 1, -1);
            }
        } else if (n == savecnt && G.registering) {
            sb_lifemeter(&fb_bmp, 144, ypos + 24, 3 * HP_PER_HEART, 3 * HP_PER_HEART);
            textout(&fb_bmp, G.regname, 72, ypos + 16, 1, -1);
        }
        draw_tile16_data(&fb_bmp, s->icon, 48, ypos + 17, (n % 3) + csICON, OVER);
        memcpy(G.pal[((n % 3) + csICON) * 16], s->pal, 48);
        textout(&fb_bmp, "-", 136, ypos + 16, 1, -1);
    }
}

static void draw_cursor(int pos)
{
    if (pos < 3)
        draw_tile8(&fb_bmp, 0, 40, pos * 24 + 77, 1, 0, OVER);
    else
        draw_tile8(&fb_bmp, 0, 40, (pos - 3) * 16 + 153, 1, 0, OVER);
}

static void delete_save_entry(int entry)
{
    for (int i = entry; i < MAXSAVES - 1; i++)
        saves[i] = saves[i + 1];
    memset(&saves[MAXSAVES - 1], 0, sizeof saves[0]);
    --savecnt;
    if (G.listpos > savecnt - 1)
        G.listpos = G.listpos - 3 > 0 ? G.listpos - 3 : 0;
}

static bool copy_file(int file)
{
    if (savecnt < MAXSAVES && file < savecnt) {
        saves[savecnt] = saves[file];
        ++savecnt;
        G.listpos = ((savecnt - 1) / 3) * 3;
        write_saves();
        sfx1(SFX_SCALE);
        return true;
    }
    return false;
}

static bool delete_file(int file)
{
    if (file < savecnt) {
        delete_save_entry(file);
        write_saves();
        sfx1(SFX_OUCH);
        return true;
    }
    return false;
}

/* a: pos, mode, what a screen it started said, done */
enum { S_POS, S_MODE, S_RESULT, S_DONE };

static void start_game(void)
{
    int n = G.currgame;
    music_stop();
    zc_reset_game();
    G.currgame = n;
    game_from_save(&saves[n]);
    zc_init_game();
}

/* select_game: a frame drawn, then what's pressed (the screens it opens
 * are tasks) */
int t_select(ZcTask *t)
{
    int *a = t->a;
    switch (t->pc) {
    case 0:
        G.is_playing = false;
        jukebox(MUSIC_TITLE);
        loadfullpal();
        a[S_MODE] = MODE_SELECT;
        {
            int p = G.currgame - G.listpos;
            a[S_POS] = savecnt == 0 ? 3 : p < 0 ? 0 : p > 3 ? 3 : p;
        }
        /* fall through */
    case 1:
        draw_select(a[S_MODE]);
        draw_cursor(a[S_POS]);
        t->pc = 2;
        return YIELD;
    case 2:
        a[S_DONE] = 0;
        if (rbtn(ZC210_START)) {
            switch (a[S_POS]) {
            case 3:
                t->pc = 3;
                task_push(T_REGISTER);
                return CALL;
            case 4:
                if (savecnt && savecnt < MAXSAVES) {
                    a[S_MODE] = MODE_COPY;
                    a[S_POS] = 0;
                }
                break;
            case 5:
                if (savecnt) {
                    a[S_MODE] = MODE_DELETE;
                    a[S_POS] = 0;
                }
                break;
            default:
                switch (a[S_MODE]) {
                case MODE_SELECT:
                    G.currgame = G.listpos + a[S_POS];
                    if (saves[G.currgame].quest)
                        a[S_DONE] = 1;
                    break;
                case MODE_COPY:
                    if (copy_file(a[S_POS] + G.listpos)) {
                        a[S_MODE] = MODE_SELECT;
                        a[S_POS] = (savecnt - 1) % 3;
                    }
                    break;
                case MODE_DELETE:
                    if (delete_file(a[S_POS] + G.listpos)) {
                        a[S_MODE] = MODE_SELECT;
                        a[S_POS] = 3;
                    }
                    break;
                }
            }
        }
        goto more;
    case 3:                         /* back from register_name */
        a[S_POS] = a[S_RESULT] ? (savecnt - 1) % 3 : 3;
    more: {
        int top = a[S_MODE] ? 2 : 5;
        if (rbtn(ZC210_UP)) {
            if (--a[S_POS] < 0)
                a[S_POS] = top;
            sfx1(SFX_CHIME);
        }
        if (rbtn(ZC210_DOWN)) {
            if (++a[S_POS] > top)
                a[S_POS] = 0;
            sfx1(SFX_CHIME);
        }
        if (rbtn(ZC210_LEFT) && G.listpos > 2) {
            G.listpos -= 3;
            sfx1(SFX_CHIME);
        }
        if (rbtn(ZC210_RIGHT) && G.listpos + 3 < savecnt) {
            G.listpos += 3;
            sfx1(SFX_CHIME);
        }
        if (rbtn(ZC210_B) && a[S_MODE]) {
            if (a[S_MODE] == MODE_COPY)
                a[S_POS] = 4;
            if (a[S_MODE] == MODE_DELETE)
                a[S_POS] = 5;
            a[S_MODE] = MODE_SELECT;
        }
        if (rbtn(ZC210_A) && !a[S_MODE] && a[S_POS] < 3 && !a[S_DONE]) {
            t->pc = 4;
            task_push(T_DETAILS)->a[0] = a[S_POS] + G.listpos;
            return CALL;
        }
        break;
    }
    case 4:                         /* back from game_details */
        if (a[S_RESULT]) {
            G.currgame = G.listpos + a[S_POS];
            if (saves[G.currgame].quest)
                a[S_DONE] = 1;
        }
        break;
    }
    if (a[S_DONE]) {
        start_game();
        return CALL;
    }
    t->pc = 1;
    draw_select(a[S_MODE]);
    draw_cursor(a[S_POS]);
    t->pc = 2;
    return YIELD;
}

/* register_name: typed, in the new file's row.  a: the file, where the
 * letter goes, started */
int t_register(ZcTask *t)
{
    int *a = t->a;
    ZcTask *parent = &G.task[G.ntask - 2];
    if (savecnt >= MAXSAVES) {
        G.registering = false;
        parent->a[S_RESULT] = 0;
        return DONE;
    }
    int s = savecnt, pos = s % 3, y = pos * 24 + 72;
    if (t->pc == 0) {
        memset(G.regname, 0, sizeof G.regname);
        G.registering = true;
        G.listpos = (s / 3) * 3;
        a[1] = 0;
        G.nkeys = 0;
        t->pc = 1;
    }
    char *name = G.regname;
    bool done = false, cancel = false;

    /* a key: what's typed, else an arrow, Enter (Start), B or Escape */
    uint32_t k = 0;
    if (G.nkeys > 0) {
        k = G.keybuf[0];
        memmove(G.keybuf, G.keybuf + 1, (size_t)(G.nkeys - 1) * sizeof G.keybuf[0]);
        G.nkeys--;
    }
    bool typed = k >= 0x20 && k < 0x7f;
    bool bpress = rbtn(ZC210_B);        /* (the B key may be a letter too) */
    if (typed) {
        name[a[1] < 7 ? a[1] : 7] = (char)k;
        if (a[1] < 8)
            ++a[1];
        sfx1(SFX_PLACE);
    } else if (k == '\b') {
        if (a[1] > 0) {
            --a[1];
            for (int i = a[1] < 7 ? a[1] : 7; i < 8; i++)
                name[i] = name[i + 1];
            sfx1(SFX_OUCH);
        }
    } else if (k == 0x7f) {
        for (int i = a[1] < 7 ? a[1] : 7; i < 8; i++)
            name[i] = name[i + 1];
        sfx1(SFX_OUCH);
    } else if (k == 0x1b) {
        cancel = true;
    } else if (rbtn(ZC210_LEFT)) {
        if (a[1] > 0) {
            if (a[1] == 8)
                a[1] = 6;
            else
                --a[1];
            sfx1(SFX_CHIME);
        }
    } else if (rbtn(ZC210_RIGHT)) {
        if (a[1] < 8 && name[a[1] < 7 ? a[1] : 7]) {
            ++a[1];
            sfx1(SFX_CHIME);
        }
    } else if (rbtn(ZC210_START)) {
        int ltrs = 0;
        for (int i = 0; i < 8; i++)
            if (name[i] != ' ' && name[i] != 0)
                ++ltrs;
        if (ltrs)
            done = true;
    } else if (bpress && G.nkeys == 0) {
        cancel = true;
    }

    if (done) {
        ZcSave *g = &saves[s];
        memset(g, 0, sizeof *g);
        memcpy(g->name, G.regname, sizeof g->name);
        g->maxlife = 3 * HP_PER_HEART;
        g->maxbombs = 8;
        g->continue_dmap = 0;
        g->continue_scrn = 0xFF;
        ++savecnt;
        g->quest = 0xFF;
        snprintf(g->qstpath, sizeof g->qstpath, "%s", qst_name);
        snprintf(g->title, sizeof g->title, "%s", Q->title);
        g->maxlife = Q->init.hc * HP_PER_HEART;
        g->items[itype_ring] = 0;
        if (Q->init.ring)
            g->items[itype_ring] = (uint8_t)(1 << ((Q->init.ring < 3 ? Q->init.ring : 3) - 1));
        g->maxbombs = Q->init.max_bombs;
        load_game_icon(g);
        g->timevalid = 1;
        write_saves();
    }
    if (done || cancel) {
        G.registering = false;
        if (cancel && G.listpos > 0 && G.listpos > savecnt - 1)
            G.listpos -= 3;
        eat_buttons();
        G.nkeys = 0;
        parent->a[S_RESULT] = done;
        return DONE;
    }

    draw_select(MODE_REGISTER);
    if (G.frame & 8) {
        int tx = ((a[1] < 7 ? a[1] : 7) << 3) + 72;
        for (int dy = 0; dy < 8; dy++)
            for (int dx = 0; dx < 8; dx++) {
                uint8_t *p = &framebuf[(y + dy) * ZC210_W + tx + dx];
                if (*p != 1)
                    *p = 3;
            }
    }
    draw_cursor(pos);
    return YIELD;
}

/* game_details: the file's row slides up, and what it is; Start plays it,
 * B goes back.  a: the file, where the row is */
static void draw_details(int file, int i, bool text)
{
    int pos = file % 3;
    /* the row as it was (the select screen, the cursor on it) */
    draw_select(MODE_SELECT);
    draw_cursor(pos);
    static uint8_t info[168 * 32];
    memset(info, 0, sizeof info);
    for (int y = 0; y < 26; y++)
        memcpy(info + y * 168, framebuf + (pos * 24 + 70 + y) * ZC210_W + 40, 168);
    for (int y = 0; y < 2; y++)
        memset(info + y * 168 + 40, 0, 128);
    for (int y = 24; y < 26; y++)
        memset(info + y * 168, 0, 40);
    for (int y = 0; y < 16; y++)
        memset(info + y * 168, 0, 8);
    rectfill(&fb_bmp, 40, 70, 216, 192, 0);
    rectfill(&fb_bmp, 96, 60, 183, 67, 0);
    for (int y = 0; y < 32 && i + y < ZC210_H; y++)
        memcpy(framebuf + (i + y) * ZC210_W + 40, info + y * 168, 168);
    if (!text)
        return;
    const ZcSave *s = &saves[file];
    textout(&fb_bmp, "GAME TYPE", 40, 104, 3, 0);
    textout(&fb_bmp, "QUEST", 40, 112, 3, 0);
    textout(&fb_bmp, "STATUS", 40, 120, 3, 0);
    textout(&fb_bmp, "Custom Quest", 120, 104, 1, 0);
    char q[17];
    snprintf(q, sizeof q, "%s", s->qstpath);
    textout(&fb_bmp, q, 120, 112, 1, 0);
    if (!s->hasplayed)
        textout(&fb_bmp, "Empty Game", 120, 120, 1, 0);
    else if (!s->timevalid)
        textout(&fb_bmp, "Time Unknown", 120, 120, 1, 0);
    else
        textout(&fb_bmp, time_str(s->time), 120, 120, 1, 0);
    if (s->cheat)
        textout(&fb_bmp, "Used Cheats", 120, 128, 1, 0);
    textout(&fb_bmp, "START: PLAY GAME", 56, 152, 1, 0);
    textout(&fb_bmp, "    B: CANCEL", 56, 168, 1, 0);
}

int t_details(ZcTask *t)
{
    int *a = t->a;
    ZcTask *parent = &G.task[G.ntask - 2];
    int file = a[0], pos = file % 3;
    switch (t->pc) {
    case 0:
        if (file < 0 || file >= MAXSAVES || saves[file].quest == 0) {
            parent->a[S_RESULT] = 0;
            return DONE;
        }
        a[1] = pos * 24 + 70;
        t->pc = 1;
        /* fall through */
    case 1:                         /* the row slides up */
        draw_details(file, a[1], false);
        if (pos && a[1] - (pos + pos) >= 70)
            a[1] -= pos + pos;
        else
            t->pc = 2;
        return YIELD;
    case 2:
        draw_details(file, a[1], true);
        t->pc = 3;
        return YIELD;
    case 3:
        if (rbtn(ZC210_B)) {
            parent->a[S_RESULT] = 0;
            return DONE;
        }
        if (rbtn(ZC210_START)) {
            parent->a[S_RESULT] = 1;
            return DONE;
        }
        draw_details(file, a[1], true);
        return YIELD;
    }
    return DONE;
}

/* ── Game over: continue, save, retry ────────────────────────────────────── */

static const char *const gameover_options[3] = { "CONTINUE", "SAVE", "RETRY" };
static const char *const np_gameover_options[2] = { "CONTINUE", "QUIT" };

/* a: pos, f (-1: choosing; then the choice flashing to 65).  Netplay (when
 * everyone's down): CONTINUE or QUIT (the machine leaves the game) */
int t_gomenu(ZcTask *t)
{
    int *a = t->a;
    const ZcColors *col = &Q->colors;
    int n = G.np_players ? 2 : 3;
    const char *const *opt = G.np_players ? np_gameover_options : gameover_options;
    switch (t->pc) {
    case 0:
        kill_sfx();
        music_stop();
        jukebox(MUSIC_GAMEOVER);
        loadfullpal();
        a[0] = 0;
        a[1] = -1;
        t->pc = 1;
        /* fall through */
    case 1: {
        bool done = false;
        if (a[1] == -1) {
            if (rbtn(ZC210_UP)) {
                sfx1(SFX_CHINK);
                a[0] = a[0] == 0 ? n - 1 : a[0] - 1;
            }
            if (rbtn(ZC210_DOWN)) {
                sfx1(SFX_CHINK);
                a[0] = (a[0] + 1) % n;
            }
            if (rbtn(ZC210_START))
                ++a[1];
        }
        if (a[1] >= 0 && ++a[1] == 65)
            done = true;
        memset(framebuf, 0, ZC210_W * ZC210_H);
        for (int i = 0; i < n; i++) {
            int c = col->text;
            /* (the choice: redrawn every 4th frame, lit and not) */
            if (i == a[0] && a[1] >= 4)
                c = (a[1] & ~3 & 4) ? col->text : col->caption;
            textout(&fb_bmp, opt[i], 88, 72 + i * 24, c, -1);
        }
        rectfill(&fb_bmp, 72, 72, 79, 127, 0);
        draw_tile8(&fb_bmp, 2, 72, a[0] * 24 + 72, 1, 0, PUT);
        if (done)
            t->pc = 2;
        return YIELD;
    }
    case 2:                         /* reset_status; a frame of black */
        reset_status();
        memset(framebuf, 0, ZC210_W * ZC210_H);
        t->pc = 3;
        return YIELD;
    case 3:
        if (a[0] == 0) {
            cont_game();
            return DONE;
        }
        if (G.np_players) {
            G.np_quit = true;
            t->pc = 4;
            return YIELD;
        }
        if (a[0] == 1)
            save_game();
        zc_to_title();
        return CALL;
    case 4:                         /* netplay: quit (till the machine leaves) */
        memset(framebuf, 0, ZC210_W * ZC210_H);
        return YIELD;
    }
    return DONE;
}
