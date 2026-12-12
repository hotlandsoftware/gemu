/* ROMs in archives: see gemu/archive.h. */
#include "gemu/archive.h"
#include "../third_party/lzma/7z.h"
#include "../third_party/lzma/7zAlloc.h"
#include "../third_party/lzma/7zCrc.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifdef HAVE_LIBZIP
#include <zip.h>
#endif

/* No ROM comes near this; a member bigger isn't read (romdb.c's limit). */
#define MAX_ROM_SIZE (64u << 20)

static bool ends_with(const char *s, const char *ext) {
    size_t a = strlen(s), b = strlen(ext);
    return a >= b && strcasecmp(s + a - b, ext) == 0;
}

static bool is_7z(const char *path)  { return ends_with(path, ".7z"); }
static bool is_zip(const char *path) {
#ifdef HAVE_LIBZIP
    return ends_with(path, ".zip");
#else
    (void)path;
    return false;
#endif
}

bool gemu_archive_is_archive(const char *path) {
    return path && (is_7z(path) || is_zip(path));
}

static bool is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool gemu_archive_split(const char *path, char *archive, size_t len, const char **member) {
    if (!path || is_file(path)) return false;
    /* the first '#' whose part before is an archive: a name in the
     * archive may hold '#' itself, and so may the archive's folders */
    for (const char *h = strchr(path, '#'); h; h = strchr(h + 1, '#')) {
        size_t n = (size_t)(h - path);
        if (n >= len) return false;
        memcpy(archive, path, n);
        archive[n] = '\0';
        if (gemu_archive_is_archive(archive) && is_file(archive)) {
            *member = h + 1;
            return true;
        }
    }
    return false;
}

void gemu_archive_names_free(char **names, int n) {
    for (int i = 0; names && i < n; i++) free(names[i]);
    free(names);
}

/* ── 7z ──────────────────────────────────────────────────────────────────── */

typedef struct {
    ISeekInStream vt;     /* first: the SDK hands back &vt */
    FILE         *f;
} FileStream;

static SRes fs_read(ISeekInStreamPtr p, void *buf, size_t *size) {
    FileStream *s = (FileStream *)(void *)(uintptr_t)p;
    if (!*size) return SZ_OK;
    *size = fread(buf, 1, *size, s->f);
    return ferror(s->f) ? SZ_ERROR_READ : SZ_OK;
}

static SRes fs_seek(ISeekInStreamPtr p, Int64 *pos, ESzSeek origin) {
    FileStream *s = (FileStream *)(void *)(uintptr_t)p;
    int whence = origin == SZ_SEEK_SET ? SEEK_SET : origin == SZ_SEEK_CUR ? SEEK_CUR : SEEK_END;
    if (fseek(s->f, (long)*pos, whence) != 0) return SZ_ERROR_READ;
    long at = ftell(s->f);
    if (at < 0) return SZ_ERROR_READ;
    *pos = at;
    return SZ_OK;
}

static const ISzAlloc sz_alloc = { SzAlloc, SzFree };
#define LOOK_BUF_SIZE ((size_t)1 << 16)

typedef struct {
    FileStream   file;
    CLookToRead2 look;
    CSzArEx      db;
} SevenZip;

static bool sz_open(SevenZip *z, const char *path) {
    static bool crc_ready;
    if (!crc_ready) { CrcGenerateTable(); crc_ready = true; }
    memset(z, 0, sizeof(*z));
    z->file.f = fopen(path, "rb");
    if (!z->file.f) { fprintf(stderr, "gemu: cannot open '%s'\n", path); return false; }
    z->file.vt.Read = fs_read;
    z->file.vt.Seek = fs_seek;
    LookToRead2_CreateVTable(&z->look, 0);
    z->look.buf = malloc(LOOK_BUF_SIZE);
    z->look.bufSize = LOOK_BUF_SIZE;
    z->look.realStream = &z->file.vt;
    LookToRead2_INIT(&z->look);
    SzArEx_Init(&z->db);
    if (!z->look.buf || SzArEx_Open(&z->db, &z->look.vt, &sz_alloc, &sz_alloc) != SZ_OK) {
        fprintf(stderr, "gemu: '%s' is not a 7z archive this build can read\n", path);
        SzArEx_Free(&z->db, &sz_alloc);
        free(z->look.buf);
        fclose(z->file.f);
        return false;
    }
    return true;
}

static void sz_close(SevenZip *z) {
    SzArEx_Free(&z->db, &sz_alloc);
    free(z->look.buf);
    fclose(z->file.f);
}

/* File i's name in UTF-8 (malloc'd). */
static char *sz_name(const SevenZip *z, UInt32 i) {
    size_t n = SzArEx_GetFileNameUtf16(&z->db, i, NULL);   /* with the 0 */
    UInt16 *w = malloc(n * sizeof(*w));
    char *out = malloc(n * 3 + 1);
    if (!w || !out) { free(w); free(out); return NULL; }
    SzArEx_GetFileNameUtf16(&z->db, i, w);
    size_t o = 0;
    for (size_t k = 0; k < n && w[k]; k++) {
        uint32_t c = w[k];
        if (c >= 0xD800 && c < 0xDC00 && k + 1 < n && w[k + 1] >= 0xDC00 && w[k + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (w[++k] - 0xDC00u);
        if (c < 0x80)       out[o++] = (char)c;
        else if (c < 0x800) { out[o++] = (char)(0xC0 | c >> 6); out[o++] = (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) {
            out[o++] = (char)(0xE0 | c >> 12);
            out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[o++] = (char)(0xF0 | c >> 18);
            out[o++] = (char)(0x80 | ((c >> 12) & 0x3F));
            out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[o] = '\0';
    free(w);
    return out;
}

/* The files (not folders): names[] and, in idx[], their numbers in db. */
static int sz_files(const SevenZip *z, char ***names, UInt32 **idx) {
    UInt32 total = z->db.NumFiles;
    *names = calloc(total ? total : 1, sizeof(char *));
    *idx = calloc(total ? total : 1, sizeof(UInt32));
    if (!*names || !*idx) { free(*names); free(*idx); return -1; }
    int n = 0;
    for (UInt32 i = 0; i < total; i++) {
        if (SzArEx_IsDir(&z->db, i)) continue;
        char *name = sz_name(z, i);
        if (!name) continue;
        (*names)[n] = name;
        (*idx)[n++] = i;
    }
    return n;
}

static int list_7z(const char *path, char ***names) {
    SevenZip z;
    if (!sz_open(&z, path)) return -1;
    UInt32 *idx;
    int n = sz_files(&z, names, &idx);
    free(idx);
    sz_close(&z);
    return n;
}

/* Member `want` (an index among the files) of a 7z archive. */
static uint8_t *read_7z(const char *path, int want, size_t *len) {
    SevenZip z;
    if (!sz_open(&z, path)) return NULL;
    char **names;
    UInt32 *idx;
    int n = sz_files(&z, &names, &idx);
    uint8_t *data = NULL;
    if (want >= 0 && want < n) {
        UInt32 i = idx[want];
        if (SzArEx_GetFileSize(&z.db, i) > MAX_ROM_SIZE) {
            fprintf(stderr, "gemu: '%s' in '%s' is too big for a ROM\n", names[want], path);
        } else {
            UInt32 block = 0xFFFFFFFF;
            Byte *out = NULL;
            size_t out_size = 0, offset = 0, got = 0;
            SRes r = SzArEx_Extract(&z.db, &z.look.vt, i, &block, &out, &out_size,
                                    &offset, &got, &sz_alloc, &sz_alloc);
            if (r == SZ_OK && (data = malloc(got ? got : 1))) {
                memcpy(data, out + offset, got);
                *len = got;
            } else {
                fprintf(stderr, "gemu: cannot unpack '%s' from '%s' (7z error %d)\n",
                        names[want], path, (int)r);
            }
            ISzAlloc_Free(&sz_alloc, out);
        }
    }
    free(idx);
    gemu_archive_names_free(names, n);
    sz_close(&z);
    return data;
}

/* ── zip ─────────────────────────────────────────────────────────────────── */

#ifdef HAVE_LIBZIP
static zip_t *zip_open_ro(const char *path) {
    int err = 0;
    zip_t *za = zip_open(path, ZIP_RDONLY, &err);
    if (!za) fprintf(stderr, "gemu: cannot open zip '%s'\n", path);
    return za;
}

static bool zip_is_file(zip_t *za, zip_int64_t i) {
    const char *name = zip_get_name(za, (zip_uint64_t)i, 0);
    return name && *name && name[strlen(name) - 1] != '/';
}

static int list_zip(const char *path, char ***names) {
    zip_t *za = zip_open_ro(path);
    if (!za) return -1;
    zip_int64_t total = zip_get_num_entries(za, 0);
    *names = calloc(total > 0 ? (size_t)total : 1, sizeof(char *));
    int n = 0;
    for (zip_int64_t i = 0; *names && i < total; i++)
        if (zip_is_file(za, i)) {
            char *copy = strdup(zip_get_name(za, (zip_uint64_t)i, 0));
            if (copy) (*names)[n++] = copy;
        }
    zip_close(za);
    return *names ? n : -1;
}

static uint8_t *read_zip(const char *path, int want, size_t *len) {
    zip_t *za = zip_open_ro(path);
    if (!za) return NULL;
    zip_int64_t total = zip_get_num_entries(za, 0), i = 0;
    for (int k = -1; i < total; i++)          /* the want'th file */
        if (zip_is_file(za, i) && ++k == want) break;
    uint8_t *buf = NULL;
    zip_stat_t st;
    zip_file_t *zf = NULL;
    if (i < total && zip_stat_index(za, (zip_uint64_t)i, 0, &st) == 0 &&
        (st.valid & ZIP_STAT_SIZE) && st.size <= MAX_ROM_SIZE &&
        (buf = malloc(st.size ? st.size : 1)) && (zf = zip_fopen_index(za, (zip_uint64_t)i, 0)) &&
        zip_fread(zf, buf, st.size) == (zip_int64_t)st.size) {
        *len = (size_t)st.size;
    } else {
        fprintf(stderr, "gemu: cannot read file %d of '%s'\n", want, path);
        free(buf);
        buf = NULL;
    }
    if (zf) zip_fclose(zf);
    zip_close(za);
    return buf;
}
#endif

int gemu_archive_list(const char *archive, char ***names) {
    *names = NULL;
    if (is_7z(archive)) return list_7z(archive, names);
#ifdef HAVE_LIBZIP
    if (is_zip(archive)) return list_zip(archive, names);
#endif
    fprintf(stderr, "gemu: '%s' is not an archive this build can open\n", archive);
    return -1;
}

static uint8_t *read_member(const char *archive, int want, size_t *len) {
    if (is_7z(archive)) return read_7z(archive, want, len);
#ifdef HAVE_LIBZIP
    if (is_zip(archive)) return read_zip(archive, want, len);
#endif
    return NULL;
}

/* ── The best guess ──────────────────────────────────────────────────────────
 * GoodTools names: "Title (Region) [flags].ext".  [!] is a verified good
 * dump (counted only with no other flag: "[p1][!]" is a good dump of a
 * pirate cartridge); [b] bad, [o] overdump, [h] hack, [t] trainer, [T+]/[T-]
 * translation, [p] pirate, [a] alternate, [f] fix and the rest are less
 * wanted.  (Region): U/USA first, then W/World and the two-region JU/UE,
 * E/Europe, J/Japan; a (Hack), (PD), (Beta)... is passed over. */

static bool word_in(const char *tag, const char *const *words) {
    for (int i = 0; words[i]; i++)
        if (strcasecmp(tag, words[i]) == 0) return true;
    return false;
}

static int score_name(const char *name) {
    static const char *const best[]   = { "U", "USA", "UE", "JU", "JUE", "W", "World", NULL };
    static const char *const europe[] = { "E", "Europe", "EU", NULL };
    static const char *const japan[]  = { "J", "Japan", NULL };
    static const char *const bad[]    = { "Hack", "PD", "Beta", "Proto", "Prototype", "Sample",
                                          "Demo", "Unl", "Pirate", "Aftermarket", NULL };
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    int score = 0;
    bool verified = false, flagged = false;
    for (const char *p = base; *p; p++) {
        char close = *p == '(' ? ')' : *p == '[' ? ']' : 0;
        if (!close) continue;
        const char *end = strchr(p + 1, close);
        if (!end) break;
        char tag[64];
        size_t n = (size_t)(end - p - 1) < sizeof(tag) - 1 ? (size_t)(end - p - 1) : sizeof(tag) - 1;
        memcpy(tag, p + 1, n);
        tag[n] = '\0';
        if (close == ']') {
            if (!strcmp(tag, "!")) verified = true;
            else { flagged = true; score -= 300; }   /* [b1] [o2] [h1C] [p1] [T+Fre]... */
        } else {
            if (word_in(tag, best))        score += 60;
            else if (word_in(tag, europe)) score += 40;
            else if (word_in(tag, japan))  score += 20;
            else {
                bool hack = false;
                for (int i = 0; bad[i]; i++) hack |= strstr(tag, bad[i]) != NULL;
                if (hack) score -= 200;
            }
        }
        p = end;
    }
    /* [!] is a verified dump - of a pirate, a hack... too when flagged so */
    return verified && !flagged ? score + 1000 : score;
}

int gemu_archive_best(char *const *names, int n, const char *ext) {
    int pick = -1, pick_score = 0;
    for (int i = 0; i < n; i++) {
        if (ext && !ends_with(names[i], ext)) continue;
        int s = score_name(names[i]);
        if (pick < 0 || s > pick_score) { pick = i; pick_score = s; }
    }
    return pick;
}

/* ── Reading a ROM ───────────────────────────────────────────────────────── */

static uint8_t *read_plain(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "gemu: cannot open '%s'\n", path); return NULL; }
    uint8_t *buf = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (n == cap) {
            cap = cap ? cap * 2 : 1u << 16;
            uint8_t *p = realloc(buf, cap);
            if (!p) { free(buf); fclose(f); return NULL; }
            buf = p;
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        if (!got) break;
        n += got;
    }
    fclose(f);
    *len = n;
    return buf;
}

uint8_t *gemu_archive_read(const char *path, const char *ext, size_t *len,
                           char *chosen, size_t chosen_len) {
    if (chosen && chosen_len) chosen[0] = '\0';
    char archive[1024];
    const char *member = NULL;
    bool split = gemu_archive_split(path, archive, sizeof(archive), &member);
    if (!split) {
        if (!gemu_archive_is_archive(path) || !is_file(path)) return read_plain(path, len);
        snprintf(archive, sizeof(archive), "%s", path);
    }
    char **names;
    int n = gemu_archive_list(archive, &names);
    if (n < 0) return NULL;
    int want = -1;
    if (split) {
        for (int i = 0; i < n && want < 0; i++)
            if (strcmp(names[i], member) == 0) want = i;
        if (want < 0)
            fprintf(stderr, "gemu: no '%s' in '%s'\n", member, archive);
    } else {
        want = gemu_archive_best(names, n, ext);
        if (want < 0) want = n ? 0 : -1;          /* nothing like a ROM: the first file */
        if (want < 0) fprintf(stderr, "gemu: '%s' is empty\n", archive);
    }
    uint8_t *data = want >= 0 ? read_member(archive, want, len) : NULL;
    if (data && chosen && chosen_len) snprintf(chosen, chosen_len, "%s", names[want]);
    gemu_archive_names_free(names, n);
    return data;
}
