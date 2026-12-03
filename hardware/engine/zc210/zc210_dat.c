/*
 * Zelda Classic's own data: what the game draws with that isn't in the
 * quest.  The subscreen's font is FONT_NES in fonts.dat, and colours
 * 240-255 are PAL_GUI in zelda.dat (loadfullpal).  Both are Allegro 4
 * datafiles, packed as the quests are (zc210_qst.c): "ALL.", a count of
 * objects, each a type, its sizes (negative: packed on its own) and its
 * data, after properties ("prop", a type, a size, the value) such as its
 * NAME.
 */
#include "zc210_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

ZcSysData zc_sys;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* The datafile's object of this type and name: its data, unpacked
 * (to be freed), or NULL */
static uint8_t *dat_object(const uint8_t *d, size_t n, const char *type, const char *name, size_t *len)
{
    if (n < 8 || memcmp(d, "ALL.", 4) != 0)
        return NULL;
    uint32_t count = be32(d + 4);
    size_t pos = 8;
    char cur[64] = "";
    for (uint32_t i = 0; i < count && pos + 12 <= n;) {
        const uint8_t *t = d + pos;
        if (memcmp(t, "prop", 4) == 0) {
            uint32_t sz = be32(t + 8);
            if (pos + 12 + sz > n)
                return NULL;
            if (memcmp(t + 4, "NAME", 4) == 0)
                snprintf(cur, sizeof cur, "%.*s", (int)(sz < 63 ? sz : 63), (const char *)t + 12);
            pos += 12 + sz;
            continue;
        }
        int32_t ds = (int32_t)be32(t + 8);
        size_t sz = ds < 0 ? (size_t)-(int64_t)ds : (size_t)ds;
        pos += 12;
        if (pos + sz > n)
            return NULL;
        if (memcmp(t, type, 4) == 0 && strcmp(cur, name) == 0) {
            uint8_t *out = NULL;
            if (ds < 0) {
                /* packed on its own: LZSS (the password's XOR is the
                 * file's, already undone) */
                bool ok = zc_lzss(d + pos, sz, &out, len);
                return ok ? out : NULL;
            }
            if ((out = malloc(sz ? sz : 1))) {
                memcpy(out, d + pos, sz);
                *len = sz;
            }
            return out;
        }
        pos += sz;
        cur[0] = 0;
        i++;
    }
    return NULL;
}

/* Each object of a datafile (nested: a FILE object's data, which starts
 * at its count) in turn: its type, name, number and data (unpacked; the
 * callback's to keep, else freed).  Stops when the callback says. */
typedef bool (*DatEach)(void *ud, const char *type, const char *name, int index,
                        uint8_t *data, size_t len, bool *keep);

static void dat_each(const uint8_t *d, size_t n, bool nested, DatEach cb, void *ud)
{
    size_t pos = nested ? 4 : 8;
    if (n < pos || (!nested && memcmp(d, "ALL.", 4) != 0))
        return;
    uint32_t count = be32(d + pos - 4);
    char cur[64] = "";
    for (uint32_t i = 0; i < count && pos + 12 <= n;) {
        const uint8_t *t = d + pos;
        if (memcmp(t, "prop", 4) == 0) {
            uint32_t sz = be32(t + 8);
            if (pos + 12 + sz > n)
                return;
            if (memcmp(t + 4, "NAME", 4) == 0)
                snprintf(cur, sizeof cur, "%.*s", (int)(sz < 63 ? sz : 63), (const char *)t + 12);
            pos += 12 + sz;
            continue;
        }
        int32_t ds = (int32_t)be32(t + 8);
        size_t sz = ds < 0 ? (size_t)-(int64_t)ds : (size_t)ds, len = 0;
        pos += 12;
        if (pos + sz > n)
            return;
        uint8_t *out = NULL;
        if (ds < 0) {
            if (!zc_lzss(d + pos, sz, &out, &len))
                out = NULL;
        } else if ((out = malloc(sz ? sz : 1))) {
            memcpy(out, d + pos, sz);
            len = sz;
        }
        char type[5];
        memcpy(type, t, 4);
        type[4] = 0;
        bool keep = false, go_on = !out || cb(ud, type, cur, (int)i, out, len, &keep);
        if (!keep)
            free(out);
        if (!go_on)
            return;
        pos += sz;
        cur[0] = 0;
        i++;
    }
}

/* Allegro's MIDI as a standard MIDI file */
uint8_t *zc_allegro_midi_to_smf(const uint8_t *d, size_t n, size_t *smf_len, size_t *used)
{
    if (n < 2)
        return NULL;
    size_t p = 2, total = 14;
    int tracks = 0;
    for (int t = 0; t < 32; t++) {
        if (p + 4 > n)
            return NULL;
        uint32_t len = be32(d + p);
        if (len > n - p - 4)
            return NULL;
        if (len) {
            total += 8 + len;
            tracks++;
        }
        p += 4 + len;
    }
    uint8_t *o = malloc(total), *w = o;
    if (!o)
        return NULL;
    memcpy(w, "MThd\0\0\0\6\0\1", 10);
    w[10] = (uint8_t)(tracks >> 8);
    w[11] = (uint8_t)tracks;
    w[12] = d[0];               /* divisions */
    w[13] = d[1];
    w += 14;
    p = 2;
    for (int t = 0; t < 32; t++) {
        uint32_t len = be32(d + p);
        if (len) {
            memcpy(w, "MTrk", 4);
            memcpy(w + 4, d + p, 4);
            memcpy(w + 8, d + p + 4, len);
            w += 8 + len;
        }
        p += 4 + len;
    }
    *smf_len = total;
    if (used)
        *used = p;
    return o;
}

/* sfx.dat's samples: (Allegro's SAMP) bits (negative: stereo), Hz and
 * length, big endian; then 8-bit or (little endian) 16-bit unsigned data */
static bool sfx_one(void *ud, const char *type, const char *name, int index, uint8_t *f,
                    size_t n, bool *keep)
{
    (void)ud; (void)name; (void)keep;
    if (strcmp(type, "SAMP") != 0 || index <= 0 || index >= SFX_COUNT || n < 8)
        return true;
    int bits = (int16_t)be16(f);
    bool stereo = bits < 0;
    if (stereo)
        bits = -bits;
    uint32_t freq = be16(f + 2), len = be32(f + 4);
    size_t ch = stereo ? 2 : 1, bytes = bits == 16 ? 2 : 1;
    if ((bits != 8 && bits != 16) || freq == 0 || len > (n - 8) / (ch * bytes))
        return true;
    int16_t *s = malloc(len * ch * sizeof *s + 1);
    if (!s)
        return true;
    for (size_t i = 0; i < len * ch; i++)
        s[i] = bits == 8 ? (int16_t)((f[8 + i] - 128) << 8)
                         : (int16_t)((f[8 + 2 * i] | f[9 + 2 * i] << 8) ^ 0x8000);
    ZcSample *z = &zc_sys.sfx[index];
    free(z->data);
    z->data = s;
    z->len = len;
    z->freq = freq;
    z->stereo = stereo;
    zc_sys.have_sfx = true;
    return true;
}

/* zelda.dat's MUSIC: its tunes, by name; zelda.cpp's tunes[] for the rest */
static const struct {
    const char *name, *title;
    int start, loop_start, loop_end;
    bool loop;
    int volume;
} default_tunes[MUSIC_COUNT] = {
    { "DUNGEON",   "Zelda 1 - Dungeon",   0, -1, -1, true, 176 },
    { "ENDING",    "Zelda 1 - Ending",    0, 129, 225, true, 160 },
    { "GAMEOVER",  "Zelda 1 - Game Over", 0, -1, -1, true, 224 },
    { "LEVEL9",    "Zelda 1 - Level 9",   0, -1, -1, true, 255 },
    { "OVERWORLD", "Zelda 1 - Overworld", 0, 17, -1, true, 208 },
    { "TITLE",     "Zelda 1 - Title",     0, -1, -1, false, 168 },
    { "TRIFORCE",  "Zelda 1 - Triforce",  0, -1, -1, false, 168 },
};

static bool music_one(void *ud, const char *type, const char *name, int index, uint8_t *f,
                      size_t n, bool *keep)
{
    (void)ud; (void)index; (void)keep;
    if (strcmp(type, "MIDI") != 0)
        return true;
    for (int i = 0; i < MUSIC_COUNT; i++)
        if (strcmp(name, default_tunes[i].name) == 0) {
            ZcTune *t = &zc_sys.music[i];
            free(t->smf);
            if ((t->smf = zc_allegro_midi_to_smf(f, n, &t->smf_len, NULL)))
                zc_sys.have_music = true;
        }
    return true;
}

static bool zelda_dat_one(void *ud, const char *type, const char *name, int index, uint8_t *f,
                          size_t n, bool *keep)
{
    (void)ud; (void)index; (void)keep;
    if (strcmp(type, "FILE") == 0 && strcmp(name, "MUSIC") == 0)
        dat_each(f, n, true, music_one, NULL);
    return true;
}

/* A font: (Allegro 4's datafile fonts) a 16-bit 0, a count of ranges; each
 * a mono flag, its first and last character, then each glyph's width,
 * height and pixels (mono: rows of bits; else a byte a pixel) */
static bool read_font(const uint8_t *f, size_t n)
{
    if (n < 4)
        return false;
    int ranges = be16(f + 2);
    size_t p = 4;
    for (int r = 0; r < ranges; r++) {
        if (p + 9 > n)
            return false;
        bool mono = f[p] != 0;
        uint32_t first = be32(f + p + 1), last = be32(f + p + 5);
        p += 9;
        for (uint32_t ch = first; ch <= last; ch++) {
            if (p + 4 > n)
                return false;
            int w = be16(f + p), h = be16(f + p + 2);
            p += 4;
            size_t sz = mono ? (size_t)((w + 7) / 8) * h : (size_t)w * h;
            if (p + sz > n)
                return false;
            if (ch < 256 && w <= 16 && h <= 16) {
                ZcGlyph *g = &zc_sys.font[ch];
                g->w = (uint8_t)w;
                g->h = (uint8_t)h;
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++)
                        g->px[y * 16 + x] = mono ? (f[p + y * ((w + 7) / 8) + x / 8] >> (7 - x % 8)) & 1
                                                 : f[p + y * w + x] != 0;
            }
            p += sz;
        }
    }
    return true;
}

/* A datafile, unpacked whole (to be freed), from the first place it's in */
static uint8_t *read_dat(const char *dir, const char *qst, const char *file, size_t *n)
{
    char path[4096];
    const char *dirs[3] = { dir, NULL, "." };
    char qdir[4096] = "";
    if (qst) {
        snprintf(qdir, sizeof qdir, "%s", qst);
        char *s = strrchr(qdir, '/');
#ifdef _WIN32
        char *b = strrchr(qdir, '\\');
        if (!s || (b && b > s))
            s = b;
#endif
        if (s) {
            *s = 0;
            dirs[1] = qdir;
        }
    }
    for (int i = 0; i < 3; i++) {
        if (!dirs[i])
            continue;
        snprintf(path, sizeof path, "%s/%s", dirs[i], file);
        size_t len = 0;
        uint8_t *raw = zc_read_file(path, &len);
        if (!raw)
            continue;
        uint8_t *out = NULL;
        bool ok = zc_unpack(raw, len, &out, n);
        free(raw);
        if (ok)
            return out;
        free(out);
    }
    return NULL;
}

void zc_sys_free(void)
{
    for (int i = 0; i < SFX_COUNT; i++)
        free(zc_sys.sfx[i].data);
    for (int i = 0; i < MUSIC_COUNT; i++)
        free(zc_sys.music[i].smf);
    memset(&zc_sys, 0, sizeof zc_sys);
}

void zc_sys_load(const char *dir, const char *qst, char *warn, size_t warnlen)
{
    zc_sys_free();
    size_t n = 0, len = 0;
    uint8_t *d = read_dat(dir, qst, "fonts.dat", &n);
    if (d) {
        uint8_t *f = dat_object(d, n, "FONT", "FONT_NES", &len);
        zc_sys.have_font = f && read_font(f, len);
        free(f);
        free(d);
    }
    if ((d = read_dat(dir, qst, "zelda.dat", &n))) {
        uint8_t *p = dat_object(d, n, "PAL ", "PAL_GUI", &len);
        if (p && len >= 256 * 4) {
            for (int i = 0; i < 16; i++)
                memcpy(zc_sys.gui_pal[i], p + (240 + i) * 4, 3);
            zc_sys.have_gui_pal = true;
        }
        free(p);
        dat_each(d, n, false, zelda_dat_one, NULL);
        free(d);
    }
    for (int i = 0; i < MUSIC_COUNT; i++) {
        ZcTune *t = &zc_sys.music[i];
        snprintf(t->title, sizeof t->title, "%s", default_tunes[i].title);
        t->start = default_tunes[i].start;
        t->loop_start = default_tunes[i].loop_start;
        t->loop_end = default_tunes[i].loop_end;
        t->loop = default_tunes[i].loop;
        t->volume = default_tunes[i].volume;
    }
    if ((d = read_dat(dir, qst, "sfx.dat", &n))) {
        dat_each(d, n, false, sfx_one, NULL);
        free(d);
    }
    if (warn && warnlen) {
        warn[0] = 0;
        if (!zc_sys.have_font || !zc_sys.have_gui_pal)
            snprintf(warn, warnlen, "%s%s%s from Zelda Classic not found (-L DIR: where they are); "
                     "the subscreen will be without %s",
                     zc_sys.have_font ? "" : "fonts.dat",
                     !zc_sys.have_font && !zc_sys.have_gui_pal ? " and " : "",
                     zc_sys.have_gui_pal ? "" : "zelda.dat",
                     !zc_sys.have_font ? "its text" : "the GUI colours");
    }
}
