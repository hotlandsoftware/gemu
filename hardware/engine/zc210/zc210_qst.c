/*
 * Reading a Zelda Classic 2.10 quest (.qst).  See zc210_qst.h.
 *
 * A quest file is three wrappings of a list of sections:
 *  - "007" encryption (zc_sys.cpp, decode_file_007): a header string, a
 *    32-bit key, the data scrambled with a generator seeded from it, and
 *    two checksums.  Each ZC version since 1.92 has its own generator
 *    constants; 2.11 beta 9 and 2.50's are known too, so a quest saved by
 *    those can be recognised (and refused).
 *  - an Allegro 4 packfile with the password "longtan": the bytes XORed
 *    with the password, then LZSS-compressed (packfile.cpp, lzss.cpp).
 *  - the quest: an ID string, then sections - a 4-character tag, a
 *    version, a size and that much data (qst.cpp, loadquest).
 */
#include "zc210_qst.h"
#include "zc210_defs.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fail(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (err && errlen)
        vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

/* ── 007 ─────────────────────────────────────────────────────────────────── */

static const char ENC_STR[] = "Zelda Classic Quest File";

/* The generators: 1.92 b104, b105, b185 (2.10's own), 2.11 b9, b18 (2.50) */
static const uint32_t enc_mask[5] = { 0x4C358938, 0x91B2A2D1, 0x4A7C1B87, 0xF93941E6, 0xFD095E94 };
static const uint16_t enc_p[5]    = { 0x62E9, 0x7D14, 0x1A82, 0x02BB, 0xE09C };
static const uint16_t enc_q[5]    = { 0x3619, 0xA26B, 0xF03C, 0x7B12, 0x4E8F };

/* rand_007, which works in 16- and 8-bit signed registers (an x86 original) */
static uint32_t rand_007(uint32_t *seed, int m)
{
    uint32_t s = *seed;
    int16_t bx = (int16_t)(s >> 8);
    int16_t cx = (int16_t)((s & 0xFF) << 8);
    int8_t al = (int8_t)(s >> 24);
    int8_t c = (int8_t)(al >> 7);
    int8_t d = (int8_t)(bx >> 15);
    bx = (int16_t)((bx << 1) | c);
    cx = (int16_t)((cx << 1) | d);
    cx = (int16_t)(cx + (int)(s & 0xFFFF));
    bx = (int16_t)(bx + (int)(s >> 16) + c);
    cx = (int16_t)(cx + enc_p[m]);
    bx = (int16_t)(bx + enc_q[m] + d);
    *seed = ((uint32_t)(int32_t)bx << 16) + (uint32_t)(int32_t)cx;
    return ((uint32_t)(int32_t)cx << 16) + (uint32_t)(int32_t)bx;
}

/* Decrypt with generator m into out (n - 8 - header bytes).  0 if it
 * checks out, -1 if the file hasn't the 007 header, -2 if the checksums
 * are wrong (another generator's). */
static int decode_007(const uint8_t *in, size_t n, int m, uint8_t *out, size_t *outn)
{
    size_t hl = sizeof ENC_STR - 1;
    if (n < hl + 8 || memcmp(in, ENC_STR, hl) != 0)
        return -1;
    const uint8_t *p = in + hl;
    size_t size = n - hl - 8;
    uint32_t seed = ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]) ^ enc_mask[m];
    p += 4;
    int16_t c1 = 0, c2 = 0;
    uint32_t r = 0;
    for (size_t i = 0; i < size; i++) {
        int c = p[i];
        if (i & 1)
            c -= (int)r;
        else
            c ^= (int)(r = rand_007(&seed, m));
        c &= 255;
        c1 = (int16_t)(c1 + c);
        c2 = (int16_t)((c2 << 4) + (c2 >> 12) + c);
        out[i] = (uint8_t)c;
    }
    p += size;
    r = rand_007(&seed, m);
    uint16_t check1 = (uint16_t)(((p[0] << 8) | p[1]) ^ r);
    uint16_t check2 = (uint16_t)(((p[2] << 8) | p[3]) - r);
    if (check1 != (uint16_t)c1 || check2 != (uint16_t)c2)
        return -2;
    *outn = size;
    return 0;
}

/* ── The packfile ────────────────────────────────────────────────────────── */

static const char PASSWORD[] = "longtan";
#define F_PACK_MAGIC   0x736C6821u
#define F_NOPACK_MAGIC 0x736C682Eu

/* A magic number as Allegro writes it with a password (encrypt_id) */
static uint32_t encrypt_id(uint32_t x, bool new_format)
{
    uint32_t mask = 0;
    int pos = 0;
    for (int i = 0; PASSWORD[i]; i++)
        mask ^= (uint32_t)(uint8_t)PASSWORD[i] << ((i & 3) * 8);
    for (int i = 0; i < 4; i++) {
        mask ^= (uint32_t)(uint8_t)PASSWORD[pos++] << (24 - i * 8);
        if (!PASSWORD[pos])
            pos = 0;
    }
    if (new_format)
        mask ^= 42;
    return x ^ mask;
}

typedef struct {
    uint8_t *p;
    size_t n, cap;
} Buf;

static bool buf_put(Buf *b, uint8_t c)
{
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1 << 20;
        uint8_t *p = realloc(b->p, cap);
        if (!p)
            return false;
        b->p = p;
        b->cap = cap;
    }
    b->p[b->n++] = c;
    return true;
}

/* Allegro's LZSS: a flag byte says which of the next 8 items are literal
 * bytes and which are (12-bit position, 4-bit length) references into the
 * last 4K.  Old-style encryption XORs just the flag bytes with the
 * password. */
static bool lzss_unpack(const uint8_t *in, size_t n, bool old_crypt, Buf *out)
{
    enum { N = 4096, F = 18, THRESHOLD = 2 };
    uint8_t text[N];
    memset(text, 0, sizeof text);
    int r = N - F;
    unsigned flags = 0;
    size_t i = 0;
    int pw = 0;
    for (;;) {
        if (((flags >>= 1) & 256) == 0) {
            if (i >= n)
                break;
            unsigned c = in[i++];
            if (old_crypt) {
                c ^= (uint8_t)PASSWORD[pw++];
                if (!PASSWORD[pw])
                    pw = 0;
            }
            flags = c | 0xFF00;
        }
        if (flags & 1) {
            if (i >= n)
                break;
            uint8_t c = in[i++];
            text[r++] = c;
            r &= N - 1;
            if (!buf_put(out, c))
                return false;
        } else {
            if (i + 2 > n)
                break;
            int pos = in[i] | ((in[i + 1] & 0xF0) << 4);
            int len = (in[i + 1] & 0x0F) + THRESHOLD;
            i += 2;
            for (int k = 0; k <= len; k++) {
                uint8_t c = text[(pos + k) & (N - 1)];
                text[r++] = c;
                r &= N - 1;
                if (!buf_put(out, c))
                    return false;
            }
        }
    }
    return true;
}

/* The packfile's contents, into out.  in is changed (unXORed). */
static bool unpack(uint8_t *in, size_t n, Buf *out)
{
    if (n < 4)
        return false;
    uint32_t raw = (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3];
    if (raw == F_PACK_MAGIC)                  /* no password (sfx.dat) */
        return lzss_unpack(in + 4, n - 4, false, out);
    if (raw == F_NOPACK_MAGIC) {
        for (size_t i = 4; i < n; i++)
            if (!buf_put(out, in[i]))
                return false;
        return true;
    }
    uint8_t x[4];
    for (int i = 0; i < 4; i++)
        x[i] = in[i] ^ (uint8_t)PASSWORD[i % (sizeof PASSWORD - 1)];
    uint32_t magic = (uint32_t)x[0] << 24 | (uint32_t)x[1] << 16 | (uint32_t)x[2] << 8 | x[3];
    if (magic == encrypt_id(F_PACK_MAGIC, true) || magic == encrypt_id(F_NOPACK_MAGIC, true)) {
        /* every byte XORed with the password, from the magic number on */
        for (size_t i = 0, pw = 0; i < n; i++) {
            in[i] ^= (uint8_t)PASSWORD[pw++];
            if (!PASSWORD[pw])
                pw = 0;
        }
        if (magic == encrypt_id(F_PACK_MAGIC, true))
            return lzss_unpack(in + 4, n - 4, false, out);
    } else if (magic == encrypt_id(F_PACK_MAGIC, false)) {
        return lzss_unpack(in + 4, n - 4, true, out);
    } else if (magic != encrypt_id(F_NOPACK_MAGIC, false)) {
        return false;
    }
    for (size_t i = 4; i < n; i++)
        if (!buf_put(out, in[i]))
            return false;
    return true;
}

/* ── Reading the data ────────────────────────────────────────────────────── */

typedef struct {
    const uint8_t *p;
    size_t n, pos;
    bool short_;               /* read past the end */
} Rd;

static const uint8_t *rd_take(Rd *r, size_t k)
{
    static const uint8_t zero[512];
    if (r->pos + k > r->n) {
        r->short_ = true;
        r->pos = r->n;
        return zero;            /* (k is never more than this) */
    }
    const uint8_t *p = r->p + r->pos;
    r->pos += k;
    return p;
}

static uint8_t  rd8(Rd *r)  { return *rd_take(r, 1); }
static uint16_t rd16(Rd *r) { const uint8_t *p = rd_take(r, 2); return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(Rd *r) { const uint8_t *p = rd_take(r, 4); return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd32be(Rd *r) { const uint8_t *p = rd_take(r, 4); return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void rd_skip(Rd *r, size_t k) { while (k) { size_t c = k > 512 ? 512 : k; rd_take(r, c); k -= c; } }
static void rd_str(Rd *r, char *dst, size_t k)   /* k bytes, kept NUL-terminated */
{
    memcpy(dst, rd_take(r, k), k);
    dst[k] = 0;
}

#define ID(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static const char QH_IDSTR[]    = "AG Zelda Classic Quest File\n ";
static const char QH_NEWIDSTR[] = "AG ZC Enhanced Quest File\n   ";

/* The header (readheader), tag and all: the version first, so that a
 * newer quest's can be told apart from damage */
typedef struct {
    bool own_tiles;             /* else qst.dat's */
    bool cheats;                /* the cheats section has the codes */
} HeaderFlags;

static void read_header(Rd *r, ZcQuest *q, HeaderFlags *hf)
{
    rd_skip(r, 4 + 2 + 2 + 4);    /* tag, versions, size */
    q->version = rd16(r);
    if (q->version > ZC_VERSION)
        return;
    q->build = rd8(r);
    rd_skip(r, 30 + 2 + 2 + 1);   /* password, its key, internal, quest number */
    rd_skip(r, 9 + 9);            /* version and minimum version strings */
    rd_str(r, q->title, 65);
    rd_str(r, q->author, 65);
    rd_skip(r, 1);                /* use_keyfile */
    hf->own_tiles = rd8(r) != 0;
    rd_skip(r, 4);
    hf->cheats = rd8(r) != 0;
    rd_skip(r, 14 + 280 + 1);     /* template path, map count */
}

static void read_dmaps(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    for (int i = 0; i < n && i < ZC_MAXDMAPS && !r->short_; i++) {
        ZcDMap *d = &q->dmaps[i];
        d->map = rd8(r); d->level = rd8(r); d->xoff = rd8(r); d->compass = rd8(r);
        d->color = rd8(r); d->midi = rd8(r); d->cont = rd8(r); d->type = rd8(r);
        for (int j = 0; j < 8; j++)
            d->grid[j] = rd8(r);
        rd_str(r, d->name, 21);
        rd_str(r, d->title, 21);
        const uint8_t *intro = rd_take(r, 73);
        memcpy(d->intro, intro, 72);
        d->intro[72] = 0;
        bool used = intro[0] || d->name[0] || d->title[0] || d->map || d->level || d->xoff ||
                    d->compass || d->color || d->midi || d->cont || d->type;
        for (int j = 0; j < 8; j++)
            used |= d->grid[j] != 0;
        const uint8_t *maps = rd_take(r, 4 * 3);  /* the map tiles and csets */
        for (int j = 0; j < 12; j++)
            used |= maps[j] != 0;
        for (int j = 0; j < 2; j++) {             /* the minimaps, then the large maps */
            d->minimap_tile[j] = (uint16_t)(maps[j * 3] | maps[j * 3 + 1] << 8);
            d->minimap_cset[j] = maps[j * 3 + 2];
            d->largemap_tile[j] = (uint16_t)(maps[6 + j * 3] | maps[6 + j * 3 + 1] << 8);
            d->largemap_cset[j] = maps[6 + j * 3 + 2];
        }
        used |= *rd_take(r, 56) != 0;             /* title music */
        d->used = used;
    }
}

static void read_screen(Rd *r, ZcScreen *s)
{
    s->valid = rd8(r);
    s->guy = rd8(r);
    s->str = rd16(r);
    s->room = rd8(r);
    s->item = rd8(r);
    s->tilewarptype = rd8(r);
    s->door_combo_set = rd16(r);
    s->warpreturnx = rd8(r);
    s->warpreturny = rd8(r);
    s->stairx = rd8(r);
    s->stairy = rd8(r);
    s->itemx = rd8(r);
    s->itemy = rd8(r);
    s->color = rd8(r);
    s->enemyflags = rd8(r);
    for (int k = 0; k < 4; k++)
        s->door[k] = rd8(r);
    s->tilewarpdmap = rd8(r);
    s->tilewarpscr = rd8(r);
    s->exitdir = rd8(r);
    for (int k = 0; k < 10; k++)
        s->enemy[k] = rd16(r);
    s->pattern = rd8(r);
    s->sidewarptype = rd8(r);
    s->warparrivalx = rd8(r);
    s->warparrivaly = rd8(r);
    for (int k = 0; k < 4; k++)
        s->path[k] = rd8(r);
    s->sidewarpscr = rd8(r);
    s->sidewarpdmap = rd8(r);
    s->undercombo = rd16(r);
    s->undercset = rd8(r);
    s->catchall = rd16(r);
    s->flags = rd8(r);
    s->flags2 = rd8(r);
    s->flags3 = rd8(r);
    for (int k = 0; k < 6; k++)
        s->layermap[k] = rd8(r);
    for (int k = 0; k < 6; k++)
        s->layerscreen[k] = rd8(r);
    for (int k = 0; k < 6; k++)
        s->layeropacity[k] = rd8(r);
    s->timedwarptics = rd16(r);
    for (int k = 0; k < 128; k++)
        s->secretcombo[k] = rd16(r);
    for (int k = 0; k < 128; k++)
        s->secretcset[k] = rd8(r);
    for (int k = 0; k < 128; k++)
        s->secretflag[k] = rd8(r);
    for (int k = 0; k < 176; k++)
        s->data[k] = rd16(r);
    for (int k = 0; k < 176; k++)
        s->sflag[k] = rd8(r);
    for (int k = 0; k < 176; k++)
        s->cset[k] = rd8(r);
}

static bool read_maps(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    if (n > 255)
        n = 255;
    free(q->screens);
    q->screens = calloc((size_t)(n ? n : 1) * ZC_MAPSCRS, sizeof *q->screens);
    if (!q->screens)
        return false;
    q->map_count = n;
    for (int i = 0; i < n * ZC_MAPSCRS && !r->short_; i++)
        read_screen(r, &q->screens[i]);
    return true;
}

static void read_combos(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    for (int i = 0; i < n && i < ZC_MAXCOMBOS && !r->short_; i++) {
        ZcCombo *c = &q->combos[i];
        c->tile = rd16(r);
        c->flip = rd8(r); c->walk = rd8(r); c->type = rd8(r); c->csets = rd8(r);
        c->frames = rd8(r); c->speed = rd8(r);
        c->nextcombo = rd16(r);
        c->nextcset = rd8(r);
    }
}

static void read_colors(Rd *r, ZcQuest *q)
{
    for (size_t i = 0; i < sizeof q->colordata; i += 48)
        memcpy(q->colordata + i, rd_take(r, 48), 48);
    /* then the level palettes' names and the palette cycles: unused */
}

static bool read_tiles(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    if (n > ZC_MAXTILES)
        n = ZC_MAXTILES;
    free(q->tiles);
    q->tiles = calloc((size_t)(n ? n : 1), ZC_TILE_BYTES);
    if (!q->tiles)
        return false;
    q->tile_count = n;
    for (int i = 0; i < n && !r->short_; i++)
        memcpy(q->tiles + (size_t)i * ZC_TILE_BYTES, rd_take(r, ZC_TILE_BYTES), ZC_TILE_BYTES);
    return true;
}

static void read_door_side(Rd *r, uint16_t *combo, uint8_t *cset, int n)
{
    for (int i = 0; i < n; i++)
        combo[i] = rd16(r);
    for (int i = 0; i < n; i++)
        cset[i] = rd8(r);
}

static void read_doors(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    for (int i = 0; i < n && i < ZC_MAXDOORSETS && !r->short_; i++) {
        ZcDoorSet *d = &q->doorsets[i];
        rd_skip(r, 21);                       /* name */
        read_door_side(r, &d->combo_u[0][0], &d->cset_u[0][0], 9 * 4);
        read_door_side(r, &d->combo_d[0][0], &d->cset_d[0][0], 9 * 4);
        read_door_side(r, &d->combo_l[0][0], &d->cset_l[0][0], 9 * 6);
        read_door_side(r, &d->combo_r[0][0], &d->cset_r[0][0], 9 * 6);
        read_door_side(r, d->bomb_u, d->bombcset_u, 2);
        read_door_side(r, d->bomb_d, d->bombcset_d, 2);
        read_door_side(r, d->bomb_l, d->bombcset_l, 3);
        read_door_side(r, d->bomb_r, d->bombcset_r, 3);
        rd_skip(r, 4 * 2 + 4 + 2);            /* walk-through combos, csets, flags */
    }
}

/* The messages: each 73 characters and the one it goes on to */
static bool read_strings(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    free(q->msgs);
    q->msgs = calloc((size_t)(n > 0 ? n : 1), sizeof *q->msgs);
    if (!q->msgs)
        return false;
    q->msg_count = n;
    for (int i = 0; i < n && !r->short_; i++) {
        memcpy(q->msgs[i].s, rd_take(r, 73), 73);
        q->msgs[i].nextstring = rd16(r);
    }
    if (n > 0)
        strcpy(q->msgs[0].s, "(None)");
    return true;
}

/* Sections read only to pass them: MIDIs and cheats.  (The enemies section is empty: 2.10 uses its own.) */

static void read_misc(Rd *r, ZcQuest *q)
{
    int n = rd16(r);
    for (int i = 0; i < n; i++) {                     /* shops */
        ZcShop s;
        for (int k = 0; k < 3; k++)
            s.item[k] = rd8(r);
        for (int k = 0; k < 3; k++)
            s.price[k] = rd16(r);
        if (i < 16)
            q->shops[i] = s;
    }
    n = rd16(r);
    for (int i = 0; i < n; i++) {                     /* info rooms */
        ZcInfo f;
        for (int k = 0; k < 3; k++)
            f.str[k] = rd16(r);
        for (int k = 0; k < 3; k++)
            f.price[k] = rd16(r);
        if (i < 16)
            q->infos[i] = f;
    }
    n = rd16(r);
    for (int i = 0; i < n; i++) {                     /* warp rings */
        ZcWarpRing w;
        memcpy(w.dmap, rd_take(r, 8), 8);
        memcpy(w.scr, rd_take(r, 8), 8);
        w.size = rd8(r);
        if (i < 8)
            q->warprings[i] = w;
    }
    n = rd16(r);
    for (int i = 0; i < n; i++) {                     /* whistle warps */
        uint8_t d = rd8(r), sc = rd8(r);
        if (i < 9) {
            q->windwarp[i][0] = d;
            q->windwarp[i][1] = sc;
        }
    }
    memcpy(q->triforce, rd_take(r, 8), 8);            /* triforce pieces */
    ZcColors *c = &q->colors;                         /* the subscreen's colours and tiles */
    uint8_t *b[20] = { &c->text, &c->caption, &c->overw_bg, &c->dngn_bg, &c->dngn_fg,
        &c->cave_fg, &c->bs_dk, &c->bs_goal, &c->compass_lt, &c->compass_dk, &c->subscr_bg,
        &c->triframe_color, &c->link_dot, &c->bmap_bg, &c->bmap_fg, &c->triforce_cset,
        &c->triframe_cset, &c->overworld_map_cset, &c->dungeon_map_cset, &c->blueframe_cset };
    for (int i = 0; i < 20; i++)
        *b[i] = rd8(r);
    uint16_t *w[6] = { &c->triforce_tile, &c->triframe_tile, &c->overworld_map_tile,
        &c->dungeon_map_tile, &c->blueframe_tile, &c->hcpieces_tile };
    for (int i = 0; i < 6; i++)
        *w[i] = rd16(r);
    c->hcpieces_cset = rd8(r);
    for (int i = 0; i < 4; i++)                       /* the save files' icons */
        q->icons[i] = rd16(r);
    q->endstring = rd16(r);
}

static void read_items(Rd *r, ZcItemData *it, int max, bool items)
{
    int n = rd16(r);
    for (int i = 0; i < n && !r->short_; i++) {
        ZcItemData d = { 0 };
        d.tile = rd16(r);
        d.misc = rd8(r); d.csets = rd8(r); d.frames = rd8(r); d.speed = rd8(r);
        if (items) {
            d.delay = rd8(r);
            d.ltm = (int32_t)(rd16(r) | (uint32_t)rd16(r) << 16);
        } else {
            d.type = rd8(r);
        }
        if (i < max)
            it[i] = d;
    }
}

static void read_init(Rd *r, ZcInit *z)
{
    uint8_t *items[30] = { &z->raft, &z->ladder, &z->book, &z->key, &z->flippers, &z->boots,
        &z->ring, &z->sword, &z->shield, &z->wallet, &z->bracelet, &z->amulet, &z->bow,
        &z->candle, &z->boomerang, &z->arrow, &z->potion, &z->whistle, &z->bombs,
        &z->super_bombs, &z->wand, &z->letter, &z->lens, &z->hookshot, &z->bait, &z->hammer,
        &z->dins_fire, &z->farores_wind, &z->nayrus_love, &z->cloak };
    for (int i = 0; i < 30; i++)
        *items[i] = rd8(r);
    z->hc = rd8(r); z->start_heart = rd8(r); z->cont_heart = rd8(r); z->hcp = rd8(r);
    z->max_bombs = rd8(r); z->keys = rd8(r);
    z->rupies = rd16(r);
    z->triforce = rd8(r);
    memcpy(z->map, rd_take(r, 32), 32);
    memcpy(z->compass, rd_take(r, 32), 32);
    memcpy(z->boss_key, rd_take(r, 32), 32);
    memcpy(z->misc, rd_take(r, 16), 16);
    memcpy(z->sword_hearts, rd_take(r, 4), 4);
    z->last_map = rd8(r); z->last_screen = rd8(r);
    z->max_magic = rd8(r); z->magic = rd8(r);
    memcpy(z->beam_hearts, rd_take(r, 4), 4);
    z->beam_percent = rd8(r);
    memcpy(z->beam_power, rd_take(r, 4), 4);
    z->hookshot_links = rd8(r);
    z->msg_more_x = rd8(r);
    z->msg_more_y = rd8(r);
    z->subscreen = rd8(r);
    z->start_dmap = rd8(r);
    z->linkwalkstyle = rd8(r);
}

/* The quest's MIDIs: which there are (bits), then each one's title,
 * start, loop points, loop and volume, and Allegro's MIDI */
static void read_midis(Rd *r, ZcQuest *q)
{
    uint8_t flags[32];
    memcpy(flags, rd_take(r, 32), 32);
    for (int i = 0; i < ZC_MAXMIDIS && !r->short_; i++) {
        if (!(flags[i >> 3] >> (i & 7) & 1))
            continue;
        ZcTune *t = &q->tunes[i];
        memcpy(t->title, rd_take(r, 20), 20);
        t->title[20] = 0;
        t->start = (int32_t)rd32(r);
        t->loop_start = (int32_t)rd32(r);
        t->loop_end = (int32_t)rd32(r);
        t->loop = rd16(r) != 0;
        t->volume = rd16(r);
        size_t start = r->pos;
        rd_skip(r, 2);                                /* Allegro's MIDI: divisions, */
        for (int k = 0; k < 32 && !r->short_; k++) {  /* 32 tracks */
            int32_t len = (int32_t)rd32be(r);
            if (len > 0)
                rd_skip(r, (size_t)len);
        }
        if (!r->short_) {
            free(t->smf);
            t->smf = zc_allegro_midi_to_smf(r->p + start, r->pos - start, &t->smf_len, NULL);
        }
    }
}

/* A section's versions and size (which the readers don't go by) */
#define SECTION_HEAD (2 + 2 + 4)

/* The sections, after the ID string, as loadquest reads them: each by what
 * it holds (their sizes aren't to be trusted); after a tag it doesn't know,
 * a byte at a time until one it does */
static bool read_sections(Rd *r, ZcQuest *q, const char *path, char *err, size_t errlen)
{
    HeaderFlags hf = { 0 };
    read_header(r, q, &hf);
    if (r->short_) {
        fail(err, errlen, "%s: not a Zelda Classic quest", path);
        return false;
    }
    if (q->version > ZC_VERSION) {
        fail(err, errlen, "%s: saved by Zelda Classic %d.%02X; this engine plays "
             "quests made with 2.10 or earlier", path, q->version >> 8, q->version & 0xFF);
        return false;
    }
    bool have_tiles = false, searching = false;
    uint32_t id = rd32be(r);
    while (!r->short_) {
        bool known = true, ok = true;
        switch (id) {
        case ID('R', 'U', 'L', 'E'):
            rd_skip(r, SECTION_HEAD);
            memcpy(q->rules, rd_take(r, ZC_RULES_BYTES), ZC_RULES_BYTES);
            break;
        case ID('T', 'I', 'L', 'E'):
            if (hf.own_tiles) {               /* (else nothing is read, not even the size) */
                rd_skip(r, SECTION_HEAD);
                ok = read_tiles(r, q);
                have_tiles = true;
            }
            break;
        case ID('C', 'M', 'B', 'O'): rd_skip(r, SECTION_HEAD); read_combos(r, q); break;
        case ID('C', 'S', 'E', 'T'): rd_skip(r, SECTION_HEAD); read_colors(r, q); break;
        case ID('M', 'A', 'P', ' '): rd_skip(r, SECTION_HEAD); ok = read_maps(r, q); break;
        case ID('D', 'M', 'A', 'P'): rd_skip(r, SECTION_HEAD); read_dmaps(r, q); break;
        case ID('D', 'O', 'O', 'R'): rd_skip(r, SECTION_HEAD); read_doors(r, q); break;
        case ID('I', 'N', 'I', 'T'):
            rd_skip(r, SECTION_HEAD);
            read_init(r, &q->init);
            q->start_dmap = q->init.start_dmap;
            if (q->version < 0x192 || (q->version == 0x192 && q->build < 129)) {
                /* before the beams were set: by the rules they were */
                ZcInit *z = &q->init;
                memset(z->beam_hearts, 100, 4);
                z->beam_percent = 0;
                for (int i = 0; i < idBP_MAX; i++) {
                    int b = qr_LENSHINTS + i;
                    if (!(q->rules[b >> 3] >> (b & 7) & 1))
                        z->beam_percent |= (uint8_t)(1 << i);
                    q->rules[b >> 3] &= (uint8_t)~(1 << (b & 7));
                }
                memset(z->beam_power, zc_rule(q, qr_HIDECARRIEDITEMS) ? 50 : 100, 4);
                q->rules[qr_HIDECARRIEDITEMS >> 3] &= (uint8_t)~(1 << (qr_HIDECARRIEDITEMS & 7));
                z->hookshot_links = 100;
            }
            break;
        case ID('S', 'T', 'R', ' '): rd_skip(r, SECTION_HEAD); ok = read_strings(r, q); break;
        case ID('M', 'I', 'S', 'C'): rd_skip(r, SECTION_HEAD); read_misc(r, q); break;
        case ID('I', 'T', 'E', 'M'): rd_skip(r, SECTION_HEAD); read_items(r, q->items, ZC_MAXITEMS, true); break;
        case ID('W', 'P', 'N', ' '): rd_skip(r, SECTION_HEAD); read_items(r, q->weapons, ZC_MAXWPNS, false); break;
        case ID('M', 'I', 'D', 'I'): rd_skip(r, SECTION_HEAD); read_midis(r, q); break;
        case ID('C', 'H', 'T', ' '):
            rd_skip(r, SECTION_HEAD + 1);
            if (hf.cheats)
                rd_skip(r, 4 + 4 * 41);
            break;
        case ID('G', 'U', 'Y', ' '): rd_skip(r, SECTION_HEAD); break;   /* 2.10 has its own */
        case ID('C', 'L', 'R', ' '):                                    /* (nothing read) */
        case ID('I', 'C', 'O', 'N'):
            break;
        default:
            known = false;
            break;
        }
        if (!ok) {
            fail(err, errlen, "%s: out of memory", path);
            return false;
        }
        searching = !known;                   /* ("Bad token!  Searching...") */
        if (r->pos >= r->n)
            break;
        id = searching ? id << 8 | rd8(r) : rd32be(r);
    }
    if (r->short_ || !q->screens) {
        fail(err, errlen, "%s: damaged (it ends too soon)", path);
        return false;
    }
    if (!hf.own_tiles || !have_tiles) {
        fail(err, errlen, "%s: uses ZC's default tiles (qst.dat), which this engine hasn't", path);
        return false;
    }
    return true;
}

static uint8_t *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *p = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long len = ftell(f);
        if (len > 0 && fseek(f, 0, SEEK_SET) == 0 && (p = malloc((size_t)len))) {
            if (fread(p, 1, (size_t)len, f) != (size_t)len) {
                free(p);
                p = NULL;
            } else {
                *n = (size_t)len;
            }
        }
    }
    fclose(f);
    return p;
}

bool zc_lzss(const uint8_t *in, size_t n, uint8_t **out, size_t *outn)
{
    Buf b = { 0 };
    if (!lzss_unpack(in, n, false, &b)) {
        free(b.p);
        return false;
    }
    *out = b.p;
    *outn = b.n;
    return true;
}

bool zc_unpack(uint8_t *in, size_t n, uint8_t **out, size_t *outn)
{
    Buf b = { 0 };
    if (!unpack(in, n, &b)) {
        free(b.p);
        return false;
    }
    *out = b.p;
    *outn = b.n;
    return true;
}

uint8_t *zc_read_file(const char *path, size_t *n)
{
    return read_file(path, n);
}

ZcQuest *zc_quest_load(const char *path, char *err, size_t errlen)
{
    size_t n = 0;
    uint8_t *file = read_file(path, &n);
    if (!file) {
        fail(err, errlen, "%s: can't read it", path);
        return NULL;
    }

    /* 007: 2.10's generator, the older ones, then the newer */
    uint8_t *dec = malloc(n);
    size_t decn = 0;
    int rc = -1;
    if (dec) {
        static const int order[] = { 2, 1, 0, 4, 3 };
        for (int i = 0; i < 5; i++)
            if ((rc = decode_007(file, n, order[i], dec, &decn)) != -2)
                break;
    }
    if (rc != 0) {                            /* not encrypted (or damaged) */
        free(dec);
        dec = file;
        decn = n;
        file = NULL;
    }
    Buf qst = { 0 };
    bool ok = unpack(dec, decn, &qst);
    free(dec);
    free(file);
    if (!ok) {
        free(qst.p);
        fail(err, errlen, "%s: not a Zelda Classic quest", path);
        return NULL;
    }

    ZcQuest *q = calloc(1, sizeof *q);
    if (q) {
        q->combos = calloc(ZC_MAXCOMBOS, sizeof *q->combos);
        q->doorsets = calloc(ZC_MAXDOORSETS, sizeof *q->doorsets);
    }
    if (!q || !q->combos || !q->doorsets) {
        zc_quest_free(q);
        free(qst.p);
        fail(err, errlen, "%s: out of memory", path);
        return NULL;
    }
    for (int i = 0; i < ZC_MAXDMAPS; i++) {   /* as readdmaps leaves those not in the file */
        memset(q->dmaps[i].title, ' ', 20);
        q->dmaps[i].used = true;
    }

    Rd r = { qst.p, qst.n, 0, false };
    const uint8_t *id = rd_take(&r, 31);  /* with its NUL */
    ok = false;
    if (!r.short_ && memcmp(id, QH_NEWIDSTR, sizeof QH_NEWIDSTR) == 0) {
        ok = read_sections(&r, q, path, err, errlen);
    } else if (!r.short_ && memcmp(id, QH_IDSTR, sizeof QH_IDSTR) == 0) {
        fail(err, errlen, "%s: made with a Zelda Classic before 1.93, which this engine "
             "can't read yet", path);
    } else {
        fail(err, errlen, "%s: not a Zelda Classic quest", path);
    }
    free(qst.p);
    if (!ok) {
        zc_quest_free(q);
        return NULL;
    }
    return q;
}

void zc_quest_free(ZcQuest *q)
{
    if (!q)
        return;
    free(q->screens);
    free(q->combos);
    free(q->doorsets);
    free(q->tiles);
    free(q->msgs);
    for (int i = 0; i < ZC_MAXMIDIS; i++)
        free(q->tunes[i].smf);
    free(q);
}
