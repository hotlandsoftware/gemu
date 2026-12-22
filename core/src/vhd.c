/*
 * VHD disk images (see gemu/vhd.h), after Microsoft's "Virtual Hard Disk
 * Image Format Specification" (October 2006), read the way QEMU's vpc
 * driver (QEMU 11) reads them.
 *
 * A fixed image is the disk's sectors and a 512-byte footer.  A dynamic one
 * is a copy of the footer, a 1 KiB header, the block allocation table (one
 * big-endian sector number per block, ~0 when the block isn't there) and
 * the blocks - each a sector bitmap and block_size bytes of data - then the
 * footer.  Every number is big-endian.
 */
#include "gemu/vhd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FOOTER          512u
#define DYN_HEADER      1024u
#define BLOCK_SIZE      0x200000u        /* what new dynamic images use */
#define NO_BLOCK        0xFFFFFFFFu
#define TYPE_FIXED      2u
#define TYPE_DYNAMIC    3u
#define TYPE_DIFF       4u
#define MAX_GEOMETRY    (65535ull * 16 * 255)
#define MAX_SECTORS     0xff000000ull    /* 2040 GiB, the format's limit */
#define MAX_BAT         (1u << 24)

struct GemuVhd {
    GemuVhdIo io;
    uint8_t   footer[FOOTER];
    bool      dynamic;
    uint64_t  size;
    /* dynamic */
    uint32_t *bat, entries, block_size, bitmap;
    uint64_t  table_off, next;           /* next: where a new block goes */
};

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) << 32 | get32(p + 4); }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

/* One's complement of the byte sum, the checksum field (at at) as zero. */
static uint32_t checksum(const uint8_t *p, size_t len, size_t at) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++)
        if (i < at || i >= at + 4) sum += p[i];
    return ~sum;
}

static bool footer_ok(const uint8_t *f) {
    return !memcmp(f, "conectix", 8) && get32(f + 64) == checksum(f, FOOTER, 64);
}

static uint64_t round_up(uint64_t v, uint64_t to) { return (v + to - 1) / to * to; }

/* ── Opening ─────────────────────────────────────────────────────────────── */

int gemu_vhd_open(const GemuVhdIo *io, uint64_t file_size, GemuVhd **out, char *err, size_t err_len) {
    *out = NULL;
    if (file_size < FOOTER) return 0;
    uint8_t f[FOOTER];
    /* a dynamic image starts with its footer; a fixed one only ends with it
     * (and then the checksum must hold: a raw disk could end with anything) */
    if (!io->read_at(io->ud, 0, f, FOOTER)) return 0;
    bool head = !memcmp(f, "conectix", 8) && get64(f + 16) != ~0ull;
    if (!head && (!io->read_at(io->ud, file_size - FOOTER, f, FOOTER) || !footer_ok(f)))
        return 0;

    uint32_t type = get32(f + 60);
    if (type == TYPE_DIFF) {
        snprintf(err, err_len, "differencing VHD images (with a parent image) aren't supported");
        return -1;
    }
    if (type != TYPE_FIXED && type != TYPE_DYNAMIC) {
        snprintf(err, err_len, "unknown VHD disk type %u", (unsigned)type);
        return -1;
    }
    /* The disk's size, as QEMU takes it: images Virtual PC made (and QEMU
     * before it wrote "qem2") by the geometry, unless that's the largest
     * there is; every other program's - Hyper-V, VirtualBox, Disk2vhd,
     * GEMU - by the size field */
    uint64_t chs = (uint64_t)(f[56] << 8 | f[57]) * f[58] * f[59];
    bool use_chs = !memcmp(f + 28, "vpc ", 4) || !memcmp(f + 28, "qemu", 4);
    uint64_t size = use_chs && chs != MAX_GEOMETRY ? chs * 512 : get64(f + 48);
    if (size / 512 > MAX_SECTORS) {
        snprintf(err, err_len, "VHD images hold at most 2040 GiB");
        return -1;
    }

    GemuVhd *v = calloc(1, sizeof *v);
    if (!v) {
        snprintf(err, err_len, "out of memory");
        return -1;
    }
    v->io = *io;
    memcpy(v->footer, f, FOOTER);
    v->size = size;
    if (type == TYPE_FIXED) {
        if (size > file_size - FOOTER) {
            snprintf(err, err_len, "the VHD image is truncated (%llu bytes of a %llu-byte disk)",
                     (unsigned long long)(file_size - FOOTER), (unsigned long long)size);
            free(v);
            return -1;
        }
        *out = v;
        return 1;
    }

    uint8_t h[DYN_HEADER];
    uint64_t hoff = get64(f + 16);
    const char *bad = NULL;
    if (hoff > file_size || file_size - hoff < DYN_HEADER || !io->read_at(io->ud, hoff, h, DYN_HEADER) ||
        memcmp(h, "cxsparse", 8))
        bad = "its dynamic disk header is missing";
    else {
        v->dynamic = true;
        v->table_off = get64(h + 16);
        v->entries = get32(h + 28);
        v->block_size = get32(h + 32);
        uint32_t bs = v->block_size;
        if (bs < 512 || (bs & (bs - 1)) || bs > (1u << 30))
            bad = "its block size is invalid";
        else if (v->entries > MAX_BAT || (uint64_t)v->entries * bs < size)
            bad = "its block table doesn't fit the disk";
        else if (v->table_off > file_size || file_size - v->table_off < (uint64_t)v->entries * 4)
            bad = "its block table is past the end of the file";
    }
    if (!bad) {
        v->bitmap = (uint32_t)round_up((v->block_size / 512 + 7) / 8, 512);
        v->bat = malloc((v->entries ? v->entries : 1) * sizeof *v->bat);
        uint8_t *raw = malloc((v->entries ? v->entries : 1) * 4u);
        if (!v->bat || !raw || (v->entries && !io->read_at(io->ud, v->table_off, raw, v->entries * 4u))) {
            bad = "its block table can't be read";
        } else {
            /* new blocks go after the table and every block there is */
            v->next = round_up(v->table_off + (uint64_t)v->entries * 4, 512);
            for (uint32_t i = 0; i < v->entries; i++) {
                v->bat[i] = get32(raw + 4 * i);
                if (v->bat[i] == NO_BLOCK) continue;
                uint64_t end = (uint64_t)v->bat[i] * 512 + v->bitmap + v->block_size;
                if (end > v->next) v->next = end;
            }
        }
        free(raw);
    }
    if (bad) {
        snprintf(err, err_len, "not a usable VHD image: %s", bad);
        gemu_vhd_close(v);
        return -1;
    }
    *out = v;
    return 1;
}

void gemu_vhd_close(GemuVhd *v) {
    if (!v) return;
    free(v->bat);
    free(v);
}

uint64_t gemu_vhd_size(const GemuVhd *v)    { return v ? v->size : 0; }
bool     gemu_vhd_dynamic(const GemuVhd *v) { return v && v->dynamic; }

uint64_t gemu_vhd_allocated(const GemuVhd *v) {
    if (!v || !v->dynamic) return v ? v->size : 0;
    uint64_t n = 0;
    for (uint32_t i = 0; i < v->entries; i++)
        if (v->bat[i] != NO_BLOCK) n += v->block_size;
    return n;
}

/* ── Sectors ─────────────────────────────────────────────────────────────── */

bool gemu_vhd_read(GemuVhd *v, uint64_t off, void *buf, size_t len) {
    if (off > v->size || len > v->size - off) return false;
    if (!v->dynamic) return v->io.read_at(v->io.ud, off, buf, len);
    uint8_t *p = buf;
    while (len) {
        uint32_t blk = (uint32_t)(off / v->block_size), in = (uint32_t)(off % v->block_size);
        size_t n = v->block_size - in < len ? v->block_size - in : len;
        /* an unwritten block reads as zeros; a written one as written (its
         * sector bitmap is all ones: blocks are added whole, as QEMU does) */
        if (v->bat[blk] == NO_BLOCK) memset(p, 0, n);
        else if (!v->io.read_at(v->io.ud, (uint64_t)v->bat[blk] * 512 + v->bitmap + in, p, n))
            return false;
        p += n; off += n; len -= n;
    }
    return true;
}

static bool all_zero(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (p[i]) return false;
    return true;
}

/* A block at the end of the file: its bitmap, then (with the footer moved
 * past it) zeros, then its table entry - an interrupted write leaves at
 * most an unused block. */
static bool add_block(GemuVhd *v, uint32_t blk) {
    uint64_t at = v->next;
    if (at / 512 >= NO_BLOCK) return false;
    uint8_t ones[512];
    memset(ones, 0xFF, sizeof ones);
    for (uint32_t done = 0; done < v->bitmap; done += sizeof ones)
        if (!v->io.write_at(v->io.ud, at + done, ones, sizeof ones)) return false;
    if (!v->io.write_at(v->io.ud, at + v->bitmap + v->block_size, v->footer, FOOTER)) return false;
    uint8_t e[4];
    put32(e, (uint32_t)(at / 512));
    if (!v->io.write_at(v->io.ud, v->table_off + 4ull * blk, e, 4)) return false;
    v->bat[blk] = (uint32_t)(at / 512);
    v->next = at + v->bitmap + v->block_size;
    return true;
}

bool gemu_vhd_write(GemuVhd *v, uint64_t off, const void *buf, size_t len) {
    if (off > v->size || len > v->size - off) return false;
    if (!v->dynamic) return v->io.write_at(v->io.ud, off, buf, len);
    const uint8_t *p = buf;
    while (len) {
        uint32_t blk = (uint32_t)(off / v->block_size), in = (uint32_t)(off % v->block_size);
        size_t n = v->block_size - in < len ? v->block_size - in : len;
        if (v->bat[blk] == NO_BLOCK) {
            if (all_zero(p, n)) goto next;      /* reads as zeros already */
            if (!add_block(v, blk)) return false;
        }
        if (!v->io.write_at(v->io.ud, (uint64_t)v->bat[blk] * 512 + v->bitmap + in, p, n))
            return false;
    next:
        p += n; off += n; len -= n;
    }
    return true;
}

/* ── Making images ───────────────────────────────────────────────────────── */

/* The specification's geometry for a disk of sectors sectors (its
 * appendix, "CHS Calculation"). */
static void geometry(uint64_t sectors, unsigned chs[3]) {
    uint64_t spt, heads, cth;
    if (sectors > MAX_GEOMETRY) sectors = MAX_GEOMETRY;
    if (sectors >= 65535ull * 16 * 63) {
        spt = 255; heads = 16; cth = sectors / spt;
    } else {
        spt = 17; cth = sectors / spt;
        heads = (cth + 1023) / 1024;
        if (heads < 4) heads = 4;
        if (cth >= heads * 1024 || heads > 16) { spt = 31; heads = 16; cth = sectors / spt; }
        if (cth >= heads * 1024)               { spt = 63; heads = 16; cth = sectors / spt; }
    }
    chs[0] = (unsigned)(cth / heads); chs[1] = (unsigned)heads; chs[2] = (unsigned)spt;
}

bool gemu_vhd_plan(uint64_t bytes, const unsigned chs_in[3], uint64_t *size, unsigned chs[3]) {
    if (chs_in && chs_in[0]) {
        if (chs_in[0] > 65535 || !chs_in[1] || chs_in[1] > 255 || !chs_in[2] || chs_in[2] > 255)
            return false;
        memcpy(chs, chs_in, 3 * sizeof *chs);
        *size = (uint64_t)chs[0] * chs[1] * chs[2] * 512;
        return *size / 512 <= MAX_SECTORS;
    }
    uint64_t sectors = bytes / 512 + (bytes % 512 != 0);
    if (sectors > MAX_SECTORS) return false;
    if (sectors >= MAX_GEOMETRY) {
        /* past what a geometry can say: the size field counts */
        chs[0] = 65535; chs[1] = 16; chs[2] = 255;
        *size = sectors * 512;
        return true;
    }
    /* whole cylinders, rounded up: the geometry and the size agree */
    geometry(sectors, chs);
    if ((uint64_t)chs[0] * chs[1] * chs[2] < sectors) chs[0]++;
    *size = (uint64_t)chs[0] * chs[1] * chs[2] * 512;
    return true;
}

static void make_footer(uint8_t *f, uint64_t size, const unsigned chs[3], uint32_t type, uint64_t data_off) {
    memset(f, 0, FOOTER);
    memcpy(f, "conectix", 8);
    put32(f + 8, 2);                    /* features: "reserved", always set */
    put32(f + 12, 0x00010000);
    put64(f + 16, data_off);
    time_t now = time(NULL);
    put32(f + 24, (uint32_t)(now - 946684800));     /* seconds since 2000 */
    memcpy(f + 28, "gemu", 4);
    put32(f + 32, 0x00000002);
    memcpy(f + 36, "Wi2k", 4);
    put64(f + 40, size);
    put64(f + 48, size);
    f[56] = (uint8_t)(chs[0] >> 8); f[57] = (uint8_t)chs[0];
    f[58] = (uint8_t)chs[1]; f[59] = (uint8_t)chs[2];
    put32(f + 60, type);
    /* a random (version 4) UUID */
    uint64_t x = (uint64_t)now ^ (uint64_t)clock() << 20 ^ (uint64_t)(uintptr_t)f ^ size;
    for (int i = 0; i < 16; i++) {
        x += 0x9E3779B97F4A7C15ull;
        uint64_t z = x;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        f[68 + i] = (uint8_t)(z ^ (z >> 31));
    }
    f[68 + 6] = (uint8_t)((f[68 + 6] & 0x0F) | 0x40);
    f[68 + 8] = (uint8_t)((f[68 + 8] & 0x3F) | 0x80);
    put32(f + 64, checksum(f, FOOTER, 64));
}

bool gemu_vhd_format(const GemuVhdIo *io, uint64_t size, const unsigned chs[3], bool fixed) {
    uint8_t f[FOOTER];
    if (fixed) {
        make_footer(f, size, chs, TYPE_FIXED, ~0ull);
        return io->write_at(io->ud, size, f, FOOTER);
    }
    uint64_t entries = (size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    uint64_t table = FOOTER + DYN_HEADER, bat = round_up(entries * 4, 512);
    make_footer(f, size, chs, TYPE_DYNAMIC, FOOTER);
    uint8_t h[DYN_HEADER];
    memset(h, 0, sizeof h);
    memcpy(h, "cxsparse", 8);
    put64(h + 8, ~0ull);
    put64(h + 16, table);
    put32(h + 24, 0x00010000);
    put32(h + 28, (uint32_t)entries);
    put32(h + 32, BLOCK_SIZE);
    put32(h + 36, checksum(h, DYN_HEADER, 36));
    if (!io->write_at(io->ud, 0, f, FOOTER) || !io->write_at(io->ud, FOOTER, h, DYN_HEADER))
        return false;
    uint8_t ones[4096];
    memset(ones, 0xFF, sizeof ones);
    for (uint64_t done = 0; done < bat; ) {
        size_t n = bat - done < sizeof ones ? (size_t)(bat - done) : sizeof ones;
        if (!io->write_at(io->ud, table + done, ones, n)) return false;
        done += n;
    }
    return io->write_at(io->ud, table + bat, f, FOOTER);
}

/* A dynamic image is written front to back: plain stdio will do. */
typedef struct { FILE *f; uint64_t pos; } SeqFile;

static bool seq_write(void *ud, uint64_t off, const void *buf, size_t len) {
    SeqFile *s = ud;
    if (off != s->pos || fwrite(buf, 1, len, s->f) != len) return false;
    s->pos += len;
    return true;
}

bool gemu_vhd_create_dynamic(const char *path, uint64_t bytes, char *err, size_t err_len) {
    uint64_t size;
    unsigned chs[3];
    if (!gemu_vhd_plan(bytes, NULL, &size, chs)) {
        snprintf(err, err_len, "a VHD image holds at most 2040 GiB");
        return false;
    }
    SeqFile s = { fopen(path, "wb"), 0 };
    if (!s.f) {
        snprintf(err, err_len, "Could not create '%s'", path);
        return false;
    }
    GemuVhdIo io = { NULL, seq_write, &s };
    bool ok = gemu_vhd_format(&io, size, chs, false);
    if (fclose(s.f) != 0) ok = false;
    if (!ok) {
        snprintf(err, err_len, "Could not write '%s'", path);
        remove(path);
    }
    return ok;
}
