/* GEMU EFI's block devices: each device and each of its partitions (GPT,
 * MBR, or a CD's El Torito images) is a handle with BlockIo, DiskIo and a
 * device path; one with a FAT file system has SimpleFileSystem as well,
 * read-only.  Partitions are found when a boot starts. */
#include "efi_priv.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLKIO_SIZE  48u         /* EFI_BLOCK_IO_PROTOCOL */
#define MEDIA_SIZE  32u
#define DISKIO_SIZE 24u
#define SFS_SIZE    16u
#define FILE_SIZE   96u         /* EFI_FILE_PROTOCOL, rounded */

#define FAT_ATTR_DIR    0x10
#define FAT_ATTR_VOLUME 0x08
#define FAT_ATTR_LFN    0x0F

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

static bool name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return *a == *b;
}

static uint32_t dev_bs(GemuEfi *e, const EfiBlk *b) {
    uint32_t bs = e->dev[b->dev].block_size;
    return bs ? bs : 512;
}

/* ── Reading and writing ──────────────────────────────────────────────── */

static bool dev_io(GemuEfi *e, const EfiBlk *b, uint64_t lba, uint32_t n, void *buf, bool wr) {
    unsigned i = e->dev_index[b->dev];
    if (wr) return e->p.device_write && e->p.device_write(e->p.ud, i, lba, n, buf);
    return e->p.device_read && e->p.device_read(e->p.ud, i, lba, n, buf);
}

static bool blk_io(GemuEfi *e, int k, uint64_t offset, void *buf, uint64_t len, bool wr) {
    EfiBlk *b = &e->st.run.blk[k];
    uint32_t bs = dev_bs(e, b);
    uint64_t size = b->blocks * b->block_size;
    if (offset > size || len > size - offset) return false;
    uint64_t abs = b->start * bs + offset;
    uint8_t *p = buf;
    uint8_t *tmp = NULL;
    while (len) {
        uint64_t lba = abs / bs, in = abs % bs;
        if (!in && len >= bs) {         /* whole blocks straight through */
            uint64_t n = len / bs;
            if (n > 256) n = 256;
            if (!dev_io(e, b, lba, (uint32_t)n, p, wr)) break;
            abs += n * bs; p += n * bs; len -= n * bs;
            continue;
        }
        if (!tmp && !(tmp = malloc(bs))) return false;
        uint64_t n = bs - in < len ? bs - in : len;
        if (!dev_io(e, b, lba, 1, tmp, false)) break;
        if (wr) {
            memcpy(tmp + in, p, n);
            if (!dev_io(e, b, lba, 1, tmp, true)) break;
        } else {
            memcpy(p, tmp + in, n);
        }
        abs += n; p += n; len -= n;
    }
    free(tmp);
    return len == 0;
}

bool efi_blk_read(GemuEfi *e, int k, uint64_t offset, void *buf, uint64_t len) {
    return blk_io(e, k, offset, buf, len, false);
}

/* ── Device paths ─────────────────────────────────────────────────────── */

typedef struct {
    uint8_t b[160];
    size_t  n;
} Path;

static void path_node(Path *p, uint8_t type, uint8_t sub, const void *data, size_t len) {
    if (p->n + 4 + len > sizeof p->b) return;
    p->b[p->n] = type;
    p->b[p->n + 1] = sub;
    p->b[p->n + 2] = (uint8_t)(4 + len);
    p->b[p->n + 3] = (uint8_t)((4 + len) >> 8);
    memcpy(p->b + p->n + 4, data, len);
    p->n += 4 + len;
}

static void put_le(uint8_t *p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* PciRoot(0)/Pci(dev,fn)/Scsi(target,lun) or /Ata(channel,drive,lun) */
static void path_device(const GemuEfiDevice *d, Path *p) {
    uint8_t acpi[8], pci[2], node[4];
    put_le(acpi, 0x0A0341D0u, 4);               /* EISA PNP0A03 */
    put_le(acpi + 4, 0, 4);
    path_node(p, 2, 1, acpi, 8);
    pci[0] = d->pci_fn;
    pci[1] = d->pci_dev;
    path_node(p, 1, 1, pci, 2);
    if (d->atapi) {
        node[0] = (uint8_t)(d->target >> 1);    /* primary/secondary */
        node[1] = (uint8_t)(d->target & 1);     /* master/slave */
        put_le(node + 2, d->lun, 2);
        path_node(p, 3, 1, node, 4);
    } else {
        put_le(node, d->target, 2);
        put_le(node + 2, d->lun, 2);
        path_node(p, 3, 2, node, 4);
    }
}

static uint64_t path_store(GemuEfi *e, Path *p) {
    static const uint8_t end[] = { 0x7F, 0xFF, 4, 0 };
    uint64_t a = efi_alloc_fw(e, p->n + 4, EfiBootServicesData);
    uint8_t *m = a ? efi_mem(e, a, p->n + 4) : NULL;
    if (!m) return 0;
    memcpy(m, p->b, p->n);
    memcpy(m + p->n, end, 4);
    return a;
}

static void path_of(GemuEfi *e, int k, Path *p) {
    EfiBlk *b = &e->st.run.blk[k];
    p->n = 0;
    path_device(&e->dev[b->dev], p);
    if (b->kind == EFI_BLK_WHOLE) return;
    uint8_t node[38];
    if (b->kind == EFI_BLK_ELTORITO) {
        put_le(node, b->part_no - 1, 4);        /* boot entry */
        put_le(node + 4, b->start * dev_bs(e, b) / 512, 8);
        put_le(node + 12, b->blocks * b->block_size / 512, 8);
        path_node(p, 4, 2, node, 20);
        return;
    }
    put_le(node, b->part_no, 4);
    put_le(node + 4, b->start, 8);
    put_le(node + 12, b->blocks, 8);
    memcpy(node + 20, b->sig, 16);
    node[36] = b->mbr_type;
    node[37] = b->sig_type;
    path_node(p, 4, 1, node, 38);
}

uint64_t efi_blk_path(GemuEfi *e, int k) {
    return e->st.run.blk[k].dp;
}

/* The device path's node at `off`: type, subtype, length (0 at the end or
 * if malformed). */
static unsigned node_len(const uint8_t *dp, size_t len, size_t off) {
    if (off + 4 > len) return 0;
    unsigned n = le16(dp + off + 2);
    if (n < 4 || off + n > len || dp[off] == 0x7F) return 0;
    return n;
}

int efi_blk_from_path(GemuEfi *e, const uint8_t *dp, size_t len, size_t *rest) {
    EfiRun *r = &e->st.run;
    /* A short-form path, starting at its hard drive node: the partition
     * with that signature. */
    unsigned n = node_len(dp, len, 0);
    if (n >= 42 && dp[0] == 4 && dp[1] == 1) {
        for (int k = 0; k < EFI_MAX_BLK; k++) {
            EfiBlk *b = &r->blk[k];
            if (!b->live || b->kind == EFI_BLK_WHOLE || b->sig_type != dp[41]) continue;
            bool same = b->sig_type == 2 ? !memcmp(b->sig, dp + 24, 16)
                                         : !memcmp(b->sig, dp + 24, 4) &&
                                           b->part_no == le32(dp + 4);
            if (same) {
                *rest = n;
                return k;
            }
        }
        return -1;
    }
    int best = -1;
    size_t best_n = 0;
    for (int k = 0; k < EFI_MAX_BLK; k++) {
        EfiBlk *b = &r->blk[k];
        if (!b->live) continue;
        Path p;
        path_of(e, k, &p);
        if (p.n <= len && !memcmp(p.b, dp, p.n) && p.n > best_n) {
            best = k;
            best_n = p.n;
        }
    }
    *rest = best_n;
    return best;
}

/* ── FAT ──────────────────────────────────────────────────────────────── */

static void fat_mount(GemuEfi *e, int k) {
    EfiBlk *b = &e->st.run.blk[k];
    uint8_t s[512];
    if (b->blocks * b->block_size < 4096 || !efi_blk_read(e, k, 0, s, 512)) return;
    if (s[510] != 0x55 || s[511] != 0xAA) return;
    uint32_t bps = le16(s + 11), spc = s[13], res = le16(s + 14), nfat = s[16];
    uint32_t root_ent = le16(s + 17), total = le16(s + 19), fatsz = le16(s + 22);
    if (!total) total = le32(s + 32);
    if (!fatsz) fatsz = le32(s + 36);
    if (bps < 512 || bps > 4096 || (bps & (bps - 1)) || !spc || (spc & (spc - 1)) ||
        !nfat || !res || !fatsz || !total)
        return;
    uint32_t root_sec = (root_ent * 32 + bps - 1) / bps;
    uint64_t meta = (uint64_t)res + (uint64_t)nfat * fatsz + root_sec;
    if (meta >= total) return;
    uint32_t clusters = (uint32_t)((total - meta) / spc);
    b->fat = clusters < 4085 ? 12 : clusters < 65525 ? 16 : 32;
    b->fat_sec = bps;
    b->fat_clus = bps * spc;
    b->root_entries = root_ent;
    b->root_clus = b->fat == 32 ? le32(s + 44) : 0;
    b->clusters = clusters;
    b->fat_off = (uint64_t)res * bps;
    b->root_off = b->fat_off + (uint64_t)nfat * fatsz * bps;
    b->data_off = b->root_off + (uint64_t)root_sec * bps;
    /* An El Torito image's real size is the file system's. */
    if (b->kind == EFI_BLK_ELTORITO) {
        uint64_t bytes = (uint64_t)total * bps;
        uint64_t dev_left = (e->dev[b->dev].blocks - b->start) * b->block_size;
        b->blocks = ((bytes < dev_left ? bytes : dev_left) + b->block_size - 1) / b->block_size;
    }
}

static uint32_t fat_next(GemuEfi *e, int k, uint32_t c) {
    EfiBlk *b = &e->st.run.blk[k];
    uint8_t v[4] = { 0 };
    if (b->fat == 12) {
        if (!efi_blk_read(e, k, b->fat_off + c + c / 2, v, 2)) return 0x0FFFFFFF;
        uint32_t x = le16(v);
        x = c & 1 ? x >> 4 : x & 0xFFF;
        return x >= 0xFF8 ? 0x0FFFFFFF : x;
    }
    if (b->fat == 16) {
        if (!efi_blk_read(e, k, b->fat_off + (uint64_t)c * 2, v, 2)) return 0x0FFFFFFF;
        uint32_t x = le16(v);
        return x >= 0xFFF8 ? 0x0FFFFFFF : x;
    }
    if (!efi_blk_read(e, k, b->fat_off + (uint64_t)c * 4, v, 4)) return 0x0FFFFFFF;
    uint32_t x = le32(v) & 0x0FFFFFFF;
    return x >= 0x0FFFFFF8 ? 0x0FFFFFFF : x;
}

static bool clus_ok(const EfiBlk *b, uint32_t c) {
    return c >= 2 && c < b->clusters + 2;
}

static uint64_t clus_off(const EfiBlk *b, uint32_t c) {
    return b->data_off + (uint64_t)(c - 2) * b->fat_clus;
}

/* A directory entry, with its long name. */
typedef struct {
    char     name[256];
    uint8_t  attr;
    uint32_t clus, size;
    uint16_t time, date;
} FatEnt;

/* Byte `off` of a directory (cluster 0: FAT12/16's root) - false past its end. */
static bool dir_read(GemuEfi *e, int k, uint32_t clus, uint64_t off, uint8_t out[32]) {
    EfiBlk *b = &e->st.run.blk[k];
    if (!clus) {
        if (b->fat == 32) clus = b->root_clus;
        else return off + 32 <= (uint64_t)b->root_entries * 32 &&
                    efi_blk_read(e, k, b->root_off + off, out, 32);
    }
    for (uint64_t skip = off / b->fat_clus; skip; skip--) {
        clus = fat_next(e, k, clus);
        if (!clus_ok(b, clus)) return false;
    }
    return clus_ok(b, clus) &&
           efi_blk_read(e, k, clus_off(b, clus) + off % b->fat_clus, out, 32);
}

/* The entry at or after *pos (bytes into the directory): false at the end. */
static bool dir_next(GemuEfi *e, int k, uint32_t clus, uint64_t *pos, FatEnt *out) {
    char lfn[256] = "";
    bool have_lfn = false;
    uint8_t d[32];
    while (dir_read(e, k, clus, *pos, d)) {
        *pos += 32;
        if (d[0] == 0) return false;
        if (d[0] == 0xE5) { have_lfn = false; continue; }
        if (d[11] == FAT_ATTR_LFN) {
            unsigned seq = (d[0] & 0x1F);
            if (!seq || seq > 20) continue;
            if (d[0] & 0x40) { memset(lfn, 0, sizeof lfn); have_lfn = true; }
            static const uint8_t at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (unsigned i = 0; i < 13; i++) {
                unsigned idx = (seq - 1) * 13 + i;
                uint16_t c = le16(d + at[i]);
                if (idx < sizeof lfn - 1 && c != 0xFFFF)
                    lfn[idx] = c == 0 ? '\0' : c < 0x80 ? (char)c : '?';
            }
            continue;
        }
        if (d[11] & FAT_ATTR_VOLUME) { have_lfn = false; continue; }
        if (have_lfn && lfn[0]) {
            snprintf(out->name, sizeof out->name, "%s", lfn);
        } else {
            char base[9], ext[4];
            memcpy(base, d, 8); base[8] = '\0';
            memcpy(ext, d + 8, 3); ext[3] = '\0';
            for (int i = 7; i >= 0 && base[i] == ' '; i--) base[i] = '\0';
            for (int i = 2; i >= 0 && ext[i] == ' '; i--) ext[i] = '\0';
            if (base[0] == 0x05) base[0] = (char)0xE5;
            snprintf(out->name, sizeof out->name, ext[0] ? "%s.%s" : "%s", base, ext);
        }
        out->attr = d[11];
        out->clus = le16(d + 26) | (e->st.run.blk[k].fat == 32 ? (uint32_t)le16(d + 20) << 16 : 0);
        out->size = le32(d + 28);
        out->time = le16(d + 22);
        out->date = le16(d + 24);
        return true;
    }
    return false;
}

/* Walk `path` from the root; the final entry (the root itself for "" or
 * "\\": a directory at cluster 0). */
static bool fat_lookup(GemuEfi *e, int k, const char *path, FatEnt *out) {
    memset(out, 0, sizeof *out);
    out->attr = FAT_ATTR_DIR;
    char part[256];
    const char *p = path;
    for (;;) {
        while (*p == '\\' || *p == '/') p++;
        if (!*p) return true;
        size_t n = 0;
        while (*p && *p != '\\' && *p != '/' && n + 1 < sizeof part) part[n++] = *p++;
        part[n] = '\0';
        if (!strcmp(part, ".")) continue;
        if (!(out->attr & FAT_ATTR_DIR)) return false;
        uint32_t dir = out->clus;
        uint64_t pos = 0;
        FatEnt ent;
        bool found = false;
        while (dir_next(e, k, dir, &pos, &ent)) {
            if (name_eq(ent.name, part)) {
                found = true;
                break;
            }
        }
        if (!found) return false;
        if (ent.clus == 0 && (ent.attr & FAT_ATTR_DIR)) ent.clus = 0;  /* ".." to root */
        *out = ent;
    }
}

/* Read from a file chain; cur_clus and cur_idx remember where the last read
 * ended so reading through a file doesn't walk its chain from the start. */
static uint64_t fat_read(GemuEfi *e, int k, uint32_t first, uint64_t size, uint64_t pos,
                         uint8_t *buf, uint64_t len, uint32_t *cur_clus, uint32_t *cur_idx) {
    EfiBlk *b = &e->st.run.blk[k];
    if (pos >= size) return 0;
    if (len > size - pos) len = size - pos;
    uint32_t idx = (uint32_t)(pos / b->fat_clus), c = first, i = 0;
    if (cur_clus && *cur_clus && *cur_idx <= idx) {
        c = *cur_clus;
        i = *cur_idx;
    }
    for (; i < idx; i++) {
        c = fat_next(e, k, c);
        if (!clus_ok(b, c)) return 0;
    }
    uint64_t done = 0;
    while (done < len && clus_ok(b, c)) {
        uint64_t in = (pos + done) % b->fat_clus;
        uint64_t n = b->fat_clus - in;
        if (n > len - done) n = len - done;
        if (!efi_blk_read(e, k, clus_off(b, c) + in, buf + done, n)) break;
        done += n;
        if (in + n == b->fat_clus && done < len) {
            c = fat_next(e, k, c);
            idx++;
        }
    }
    if (cur_clus) {
        *cur_clus = c;
        *cur_idx = idx;
    }
    return done;
}

bool efi_fat_load(GemuEfi *e, int k, const char *path, uint8_t **data, uint64_t *size) {
    FatEnt ent;
    if (k < 0 || !e->st.run.blk[k].fat || !fat_lookup(e, k, path, &ent) ||
        (ent.attr & FAT_ATTR_DIR))
        return false;
    *size = ent.size;
    if (!data) return true;
    *data = malloc(ent.size ? ent.size : 1);
    if (!*data) return false;
    if (fat_read(e, k, ent.clus, ent.size, 0, *data, ent.size, NULL, NULL) != ent.size) {
        free(*data);
        *data = NULL;
        return false;
    }
    return true;
}

void efi_fat_list(GemuEfi *e, int k, const char *dir,
                  void (*fn)(GemuEfi *, int, const char *, bool, uint64_t, void *), void *ctx) {
    FatEnt d, ent;
    if (k < 0 || !e->st.run.blk[k].fat || !fat_lookup(e, k, dir, &d) ||
        !(d.attr & FAT_ATTR_DIR))
        return;
    uint64_t pos = 0;
    while (dir_next(e, k, d.clus, &pos, &ent)) {
        if (!strcmp(ent.name, ".") || !strcmp(ent.name, "..")) continue;
        char path[512];
        snprintf(path, sizeof path, "%s\\%s", dir, ent.name);
        fn(e, k, path, (ent.attr & FAT_ATTR_DIR) != 0, ent.size, ctx);
    }
}

/* ── Finding the partitions ───────────────────────────────────────────── */

static int blk_new(GemuEfi *e, unsigned dev, uint8_t kind, uint32_t part, uint64_t start,
                   uint64_t blocks, uint32_t block_size) {
    EfiRun *r = &e->st.run;
    for (int k = 0; k < EFI_MAX_BLK; k++) {
        EfiBlk *b = &r->blk[k];
        if (b->live) continue;
        memset(b, 0, sizeof *b);
        b->live = 1;
        b->dev = (uint8_t)dev;
        b->kind = kind;
        b->part_no = part;
        b->start = start;
        b->blocks = blocks;
        b->block_size = block_size;
        return k;
    }
    return -1;
}

static void scan_gpt(GemuEfi *e, int whole, const uint8_t *mbr_unused) {
    (void)mbr_unused;
    EfiBlk *w = &e->st.run.blk[whole];
    uint32_t bs = w->block_size;
    uint8_t *h = malloc(bs);
    if (!h || !efi_blk_read(e, whole, bs, h, bs) || memcmp(h, "EFI PART", 8)) {
        free(h);
        return;
    }
    uint64_t lba = le64(h + 72);
    uint32_t n = le32(h + 80), sz = le32(h + 84);
    free(h);
    if (sz < 128 || sz > 1024 || n > 1024) return;
    uint8_t ent[1024];
    for (uint32_t i = 0; i < n; i++) {
        if (!efi_blk_read(e, whole, lba * bs + (uint64_t)i * sz, ent, sz)) break;
        static const uint8_t zero[16];
        if (!memcmp(ent, zero, 16)) continue;
        uint64_t first = le64(ent + 32), last = le64(ent + 40);
        if (last < first || last >= w->blocks) continue;
        int k = blk_new(e, w->dev, EFI_BLK_GPT, i + 1, first, last - first + 1, bs);
        if (k < 0) return;
        EfiBlk *b = &e->st.run.blk[k];
        memcpy(b->sig, ent + 16, 16);
        b->sig_type = 2;
        b->mbr_type = 2;
    }
}

static void scan_mbr(GemuEfi *e, int whole, const uint8_t *mbr) {
    EfiBlk *w = &e->st.run.blk[whole];
    for (unsigned i = 0; i < 4; i++) {
        const uint8_t *p = mbr + 446 + i * 16;
        uint8_t type = p[4];
        uint32_t start = le32(p + 8), count = le32(p + 12);
        if (!type || type == 0x05 || type == 0x0F || type == 0x85 || !count ||
            start + (uint64_t)count > w->blocks)
            continue;
        int k = blk_new(e, w->dev, EFI_BLK_MBR, i + 1, start, count, w->block_size);
        if (k < 0) return;
        EfiBlk *b = &e->st.run.blk[k];
        memcpy(b->sig, mbr + 440, 4);
        b->sig_type = 1;
        b->mbr_type = 1;
    }
}

/* A CD's El Torito boot images: the EFI ones (platform 0xEF), else all. */
static void scan_eltorito(GemuEfi *e, int whole) {
    EfiBlk *w = &e->st.run.blk[whole];
    uint8_t vd[2048], cat[2048];
    if (w->block_size != 2048 || !efi_blk_read(e, whole, 17 * 2048, vd, 2048) ||
        vd[0] != 0 || memcmp(vd + 1, "CD001", 5) ||
        memcmp(vd + 7, "EL TORITO SPECIFICATION", 23))
        return;
    uint32_t lba = le32(vd + 0x47);
    if (!efi_blk_read(e, whole, (uint64_t)lba * 2048, cat, 2048) || cat[0] != 1 ||
        cat[30] != 0x55 || cat[31] != 0xAA)
        return;
    uint8_t platform = cat[1];
    unsigned found = 0;
    for (unsigned pass = 0; pass < 2 && !found; pass++) {
        uint8_t plat = platform;
        unsigned entry = 0;
        for (unsigned off = 32; off + 32 <= sizeof cat; off += 32) {
            const uint8_t *c = cat + off;
            if (c[0] == 0x90 || c[0] == 0x91) {         /* section header */
                plat = c[1];
                continue;
            }
            if (c[0] == 0) {
                if (off == 32) continue;
                break;
            }
            if (c[0] != 0x88) continue;                 /* not bootable */
            entry++;
            if (pass == 0 && plat != 0xEF) continue;
            uint32_t rba = le32(c + 8);
            uint64_t bytes = (uint64_t)le16(c + 6) * 512;
            if (bytes < 2048) bytes = 2048;             /* fat_mount sizes it */
            if (rba >= w->blocks) continue;
            uint64_t blocks = (bytes + 2047) / 2048;
            if (rba + blocks > w->blocks) blocks = w->blocks - rba;
            int k = blk_new(e, w->dev, EFI_BLK_ELTORITO, entry, rba, blocks, 2048);
            if (k < 0) return;
            /* Size for the FAT probe: up to the end of the disc. */
            e->st.run.blk[k].blocks = w->blocks - rba;
            found++;
        }
    }
}

static void blk_objects(GemuEfi *e, int k);

void efi_disk_init(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    memset(r->blk, 0, sizeof r->blk);
    for (unsigned d = 0; d < e->n_dev; d++) {
        const GemuEfiDevice *dev = &e->dev[d];
        uint32_t bs = dev->block_size ? dev->block_size : 512;
        int whole = blk_new(e, d, EFI_BLK_WHOLE, 0, 0, dev->present ? dev->blocks : 0, bs);
        if (whole < 0) break;
        r->blk[whole].media_id = 1;
        if (!dev->present || !dev->blocks) continue;
        int first_part = whole + 1;
        if (dev->media == GEMU_EFI_CDROM) {
            scan_eltorito(e, whole);
        } else {
            uint8_t *mbr = malloc(bs);
            if (mbr && efi_blk_read(e, whole, 0, mbr, bs) && mbr[510] == 0x55 && mbr[511] == 0xAA) {
                bool gpt = false;
                for (unsigned i = 0; i < 4; i++)
                    gpt |= mbr[446 + i * 16 + 4] == 0xEE;
                if (gpt) scan_gpt(e, whole, mbr);
                else scan_mbr(e, whole, mbr);
            }
            free(mbr);
        }
        /* FAT in each partition; on the whole device if it has none. */
        bool parts = false;
        for (int k = first_part; k < EFI_MAX_BLK; k++)
            if (r->blk[k].live && r->blk[k].dev == d) {
                parts = true;
                fat_mount(e, k);
                if (r->blk[k].kind == EFI_BLK_ELTORITO && !r->blk[k].fat)
                    r->blk[k].blocks = 1;
            }
        if (!parts) fat_mount(e, whole);
    }
    for (int k = 0; k < EFI_MAX_BLK; k++)
        if (r->blk[k].live) blk_objects(e, k);
}

int efi_blk_of_dev(GemuEfi *e, unsigned dev) {
    for (int k = 0; k < EFI_MAX_BLK; k++)
        if (e->st.run.blk[k].live && e->st.run.blk[k].dev == dev &&
            e->st.run.blk[k].kind == EFI_BLK_WHOLE)
            return k;
    return -1;
}

/* The handle and its protocols in guest memory. */
static void blk_objects(GemuEfi *e, int k) {
    EfiBlk *b = &e->st.run.blk[k];
    const GemuEfiDevice *d = &e->dev[b->dev];
    uint64_t a = efi_alloc_fw(e, BLKIO_SIZE + MEDIA_SIZE + DISKIO_SIZE + SFS_SIZE,
                              EfiBootServicesData);
    if (!a) return;
    b->blockio = a;
    uint64_t media = a + BLKIO_SIZE;
    b->diskio = media + MEDIA_SIZE;
    b->sfs = b->diskio + DISKIO_SIZE;
    efi_wr(e, b->blockio, 0x00010000, 8);
    efi_wr(e, b->blockio + 8, media, 8);
    efi_wr(e, b->blockio + 16, efi_fn(e, EFI_SVC_BlockIoReset), 8);
    efi_wr(e, b->blockio + 24, efi_fn(e, EFI_SVC_BlockIoReadBlocks), 8);
    efi_wr(e, b->blockio + 32, efi_fn(e, EFI_SVC_BlockIoWriteBlocks), 8);
    efi_wr(e, b->blockio + 40, efi_fn(e, EFI_SVC_BlockIoFlushBlocks), 8);
    bool cd = d->media == GEMU_EFI_CDROM;
    efi_wr(e, media, b->media_id, 4);
    efi_wr(e, media + 4, cd || d->media == GEMU_EFI_FLOPPY, 1);     /* removable */
    efi_wr(e, media + 5, d->present, 1);
    efi_wr(e, media + 6, b->kind != EFI_BLK_WHOLE, 1);               /* a partition */
    efi_wr(e, media + 7, cd || !e->p.device_write, 1);               /* read-only */
    efi_wr(e, media + 8, 0, 1);
    efi_wr(e, media + 12, b->block_size, 4);
    efi_wr(e, media + 16, 0, 4);                                     /* IoAlign */
    efi_wr(e, media + 24, b->blocks ? b->blocks - 1 : 0, 8);
    efi_wr(e, b->diskio, 0x00010000, 8);
    efi_wr(e, b->diskio + 8, efi_fn(e, EFI_SVC_DiskIoReadDisk), 8);
    efi_wr(e, b->diskio + 16, efi_fn(e, EFI_SVC_DiskIoWriteDisk), 8);
    efi_wr(e, b->sfs, 0x00010000, 8);
    efi_wr(e, b->sfs + 8, efi_fn(e, EFI_SVC_OpenVolume), 8);
    Path p;
    path_of(e, k, &p);
    b->dp = path_store(e, &p);
    b->handle = efi_new_handle(e);
    if (!b->handle) return;
    efi_install(e, b->handle, efi_guid_device_path, b->dp);
    efi_install(e, b->handle, efi_guid_block_io, b->blockio);
    efi_install(e, b->handle, efi_guid_disk_io, b->diskio);
    if (b->fat) efi_install(e, b->handle, efi_guid_sfs, b->sfs);
}

/* ── BlockIo, DiskIo ──────────────────────────────────────────────────── */

static int blk_by(GemuEfi *e, uint64_t addr, int which) {
    addr = EFI_PHYS(addr);
    for (int k = 0; k < EFI_MAX_BLK; k++) {
        EfiBlk *b = &e->st.run.blk[k];
        if (b->live && (which == 0 ? b->blockio : which == 1 ? b->diskio : b->sfs) == addr)
            return k;
    }
    return -1;
}

static void block_io(GemuEfi *e, EfiCall *c, bool wr) {
    int k = blk_by(e, c->a[0], 0);
    if (k < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiBlk *b = &e->st.run.blk[k];
    uint64_t lba = c->a[2], size = c->a[3];
    if (!e->dev[b->dev].present) { c->status = EFI_NO_MEDIA; return; }
    if (wr && (e->dev[b->dev].media == GEMU_EFI_CDROM || !e->p.device_write)) {
        c->status = EFI_WRITE_PROTECTED;
        return;
    }
    if (size % b->block_size) { c->status = EFI_BAD_BUFFER_SIZE; return; }
    if (lba > b->blocks || size / b->block_size > b->blocks - lba) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    uint8_t *buf = efi_mem(e, c->a[4], size);
    if (!buf) { c->status = EFI_INVALID_PARAMETER; return; }
    c->status = blk_io(e, k, lba * b->block_size, buf, size, wr) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

void blk_read_blocks(GemuEfi *e, EfiCall *c) { block_io(e, c, false); }
void blk_write_blocks(GemuEfi *e, EfiCall *c) { block_io(e, c, true); }

static void disk_io(GemuEfi *e, EfiCall *c, bool wr) {
    int k = blk_by(e, c->a[0], 1);
    if (k < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiBlk *b = &e->st.run.blk[k];
    if (!e->dev[b->dev].present) { c->status = EFI_NO_MEDIA; return; }
    if (wr && (e->dev[b->dev].media == GEMU_EFI_CDROM || !e->p.device_write)) {
        c->status = EFI_WRITE_PROTECTED;
        return;
    }
    uint8_t *buf = efi_mem(e, c->a[4], c->a[3]);
    if (!buf && c->a[3]) { c->status = EFI_INVALID_PARAMETER; return; }
    c->status = blk_io(e, k, c->a[2], buf, c->a[3], wr) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

void disk_read(GemuEfi *e, EfiCall *c) { disk_io(e, c, false); }
void disk_write(GemuEfi *e, EfiCall *c) { disk_io(e, c, true); }

/* ── Files ────────────────────────────────────────────────────────────── */

static int file_by(GemuEfi *e, uint64_t addr) {
    addr = EFI_PHYS(addr);
    for (int i = 0; i < EFI_MAX_FILES; i++)
        if (e->st.run.file[i].live && e->st.run.file[i].addr == addr) return i;
    return -1;
}

/* A file slot for `path` on blk k, or -1. */
static int file_new(GemuEfi *e, int k, const char *path, const FatEnt *ent) {
    EfiRun *r = &e->st.run;
    for (int i = 0; i < EFI_MAX_FILES; i++) {
        EfiFile *f = &r->file[i];
        if (f->live) continue;
        uint64_t addr = f->addr;
        if (!addr) {
            addr = efi_alloc_fw(e, FILE_SIZE, EfiBootServicesData);
            if (!addr) return -1;
            static const unsigned fns[] = {
                EFI_SVC_FileOpen, EFI_SVC_FileClose, EFI_SVC_FileDelete, EFI_SVC_FileRead,
                EFI_SVC_FileWrite, EFI_SVC_FileGetPosition, EFI_SVC_FileSetPosition,
                EFI_SVC_FileGetInfo, EFI_SVC_FileSetInfo, EFI_SVC_FileFlush,
            };
            efi_wr(e, addr, 0x00010000, 8);
            for (unsigned j = 0; j < sizeof fns / sizeof fns[0]; j++)
                efi_wr(e, addr + 8 + 8 * j, efi_fn(e, fns[j]), 8);
        }
        memset(f, 0, sizeof *f);
        f->addr = addr;
        f->live = 1;
        f->blk = (uint8_t)k;
        f->dir = (ent->attr & FAT_ATTR_DIR) != 0;
        f->first_clus = ent->clus;
        f->attr = ent->attr;
        f->size = f->dir ? 0 : ent->size;
        f->date = ent->date;
        f->time = ent->time;
        snprintf(f->path, sizeof f->path, "%s", path);
        return i;
    }
    return -1;
}

void fs_open_volume(GemuEfi *e, EfiCall *c) {
    int k = blk_by(e, c->a[0], 2);
    FatEnt root;
    if (k < 0 || !e->st.run.blk[k].fat || !fat_lookup(e, k, "", &root)) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    int f = file_new(e, k, "", &root);
    if (f < 0) { c->status = EFI_OUT_OF_RESOURCES; return; }
    c->status = efi_wr(e, c->a[1], e->st.run.file[f].addr, 8) ? EFI_SUCCESS
                                                               : EFI_INVALID_PARAMETER;
}

/* `base` + "\\" + `name`, with "." and ".." resolved; name may be absolute. */
static void path_join(const char *base, const char *name, char *out, size_t len) {
    char tmp[512];
    if (name[0] == '\\' || name[0] == '/') snprintf(tmp, sizeof tmp, "%s", name);
    else snprintf(tmp, sizeof tmp, "%s\\%s", base, name);
    char *parts[64];
    unsigned n = 0;
    for (char *t = strtok(tmp, "\\/"); t && n < 64; t = strtok(NULL, "\\/")) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (n) n--; continue; }
        parts[n++] = t;
    }
    size_t o = 0;
    out[0] = '\0';
    for (unsigned i = 0; i < n && o < len; i++)
        o += (size_t)snprintf(out + o, len - o, "\\%s", parts[i]);
}

#define EFI_FILE_MODE_WRITE  UINT64_C(0x2)
#define EFI_FILE_MODE_CREATE UINT64_C(0x8000000000000000)

void file_open(GemuEfi *e, EfiCall *c) {
    int f = file_by(e, c->a[0]);
    char name[256], path[256];
    if (f < 0 || !efi_rd_str16(e, c->a[2], name, sizeof name)) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    EfiFile *base = &e->st.run.file[f];
    path_join(base->path, name, path, sizeof path);
    FatEnt ent;
    int k = base->blk;
    if (!fat_lookup(e, k, path, &ent)) {
        c->status = c->a[3] & EFI_FILE_MODE_CREATE ? EFI_WRITE_PROTECTED : EFI_NOT_FOUND;
        return;
    }
    int n = file_new(e, k, path, &ent);
    if (n < 0) { c->status = EFI_OUT_OF_RESOURCES; return; }
    c->status = efi_wr(e, c->a[1], e->st.run.file[n].addr, 8) ? EFI_SUCCESS
                                                               : EFI_INVALID_PARAMETER;
}

void file_close(GemuEfi *e, EfiCall *c) {
    int f = file_by(e, c->a[0]);
    if (f >= 0) e->st.run.file[f].live = 0;
    c->status = EFI_SUCCESS;
}

void file_delete(GemuEfi *e, EfiCall *c) {
    file_close(e, c);
    c->status = 2;                      /* EFI_WARN_DELETE_FAILURE */
}

static void efi_time_of(uint16_t date, uint16_t time, uint8_t out[16]) {
    memset(out, 0, 16);
    put_le(out, 1980 + (date >> 9), 2);
    out[2] = (uint8_t)((date >> 5) & 15);
    out[3] = (uint8_t)(date & 31);
    out[4] = (uint8_t)(time >> 11);
    out[5] = (uint8_t)((time >> 5) & 63);
    out[6] = (uint8_t)((time & 31) * 2);
    put_le(out + 12, 0x7FF, 2);         /* EFI_UNSPECIFIED_TIMEZONE */
}

/* An EFI_FILE_INFO for an entry, into guest memory at buf (*size in, the
 * size needed out). */
static uint64_t put_file_info(GemuEfi *e, int k, const char *name, uint8_t attr, uint64_t size,
                              uint16_t date, uint16_t time, uint64_t buf, uint64_t size_ptr) {
    size_t nl = strlen(name);
    uint64_t need = 80 + (nl + 1) * 2;
    uint64_t have = efi_rd(e, size_ptr, 8);
    efi_wr(e, size_ptr, need, 8);
    if (have < need) return EFI_BUFFER_TOO_SMALL;
    uint8_t *p = efi_mem(e, buf, need);
    if (!p) return EFI_INVALID_PARAMETER;
    memset(p, 0, need);
    uint64_t clus = e->st.run.blk[k].fat_clus;
    put_le(p, need, 8);
    put_le(p + 8, size, 8);
    put_le(p + 16, (size + clus - 1) / clus * clus, 8);
    uint8_t t[16];
    efi_time_of(date, time, t);
    memcpy(p + 24, t, 16);
    memcpy(p + 40, t, 16);
    memcpy(p + 56, t, 16);
    put_le(p + 72, (attr & 0x37) | (attr & FAT_ATTR_DIR), 8);
    for (size_t i = 0; i < nl; i++) put_le(p + 80 + 2 * i, (uint8_t)name[i], 2);
    return EFI_SUCCESS;
}

void file_read(GemuEfi *e, EfiCall *c) {
    int i = file_by(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiFile *f = &e->st.run.file[i];
    if (f->dir) {
        FatEnt ent;
        uint64_t pos = f->pos;
        bool more;
        do more = dir_next(e, f->blk, f->first_clus, &pos, &ent);
        while (more && (!strcmp(ent.name, ".") || !strcmp(ent.name, "..")));
        if (!more) {
            efi_wr(e, c->a[1], 0, 8);
            c->status = EFI_SUCCESS;
            return;
        }
        c->status = put_file_info(e, f->blk, ent.name, ent.attr, ent.size, ent.date, ent.time,
                                  c->a[2], c->a[1]);
        if (c->status == EFI_SUCCESS) f->pos = pos;
        return;
    }
    uint64_t len = efi_rd(e, c->a[1], 8);
    if (f->pos >= f->size) len = 0;
    else if (len > f->size - f->pos) len = f->size - f->pos;
    uint8_t *buf = efi_mem(e, c->a[2], len);
    if (!buf && len) { c->status = EFI_INVALID_PARAMETER; return; }
    uint64_t got = len ? fat_read(e, f->blk, f->first_clus, f->size, f->pos, buf, len,
                                  &f->cur_clus, &f->cur_idx) : 0;
    f->pos += got;
    efi_wr(e, c->a[1], got, 8);
    c->status = got == len ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

void file_write(GemuEfi *e, EfiCall *c) {
    (void)e;
    c->status = EFI_WRITE_PROTECTED;
}

void file_get_position(GemuEfi *e, EfiCall *c) {
    int i = file_by(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    if (e->st.run.file[i].dir) { c->status = EFI_UNSUPPORTED; return; }
    c->status = efi_wr(e, c->a[1], e->st.run.file[i].pos, 8) ? EFI_SUCCESS
                                                             : EFI_INVALID_PARAMETER;
}

void file_set_position(GemuEfi *e, EfiCall *c) {
    int i = file_by(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiFile *f = &e->st.run.file[i];
    if (f->dir) {
        if (c->a[1]) { c->status = EFI_UNSUPPORTED; return; }
        f->pos = 0;
    } else {
        f->pos = c->a[1] == UINT64_MAX ? f->size : c->a[1];
    }
    f->cur_clus = f->cur_idx = 0;
    c->status = EFI_SUCCESS;
}

void file_get_info(GemuEfi *e, EfiCall *c) {
    int i = file_by(e, c->a[0]);
    uint8_t guid[16];
    if (i < 0 || !efi_read_guid(e, c->a[1], guid)) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiFile *f = &e->st.run.file[i];
    EfiBlk *b = &e->st.run.blk[f->blk];
    if (efi_guid_eq(guid, efi_guid_file_info)) {
        const char *name = strrchr(f->path, '\\');
        name = name ? name + 1 : "";
        c->status = put_file_info(e, f->blk, name, (uint8_t)f->attr, f->size, f->date,
                                  f->time, c->a[3], c->a[2]);
    } else if (efi_guid_eq(guid, efi_guid_fs_info) || efi_guid_eq(guid, efi_guid_fs_label)) {
        bool info = efi_guid_eq(guid, efi_guid_fs_info);
        uint64_t need = info ? 36 + 2 : 2;   /* EFI_FILE_SYSTEM_INFO, empty label */
        uint64_t have = efi_rd(e, c->a[2], 8);
        efi_wr(e, c->a[2], need, 8);
        if (have < need) { c->status = EFI_BUFFER_TOO_SMALL; return; }
        uint8_t *p = efi_mem(e, c->a[3], need);
        if (!p) { c->status = EFI_INVALID_PARAMETER; return; }
        memset(p, 0, need);
        if (info) {
            put_le(p, need, 8);
            p[8] = 1;                                    /* read-only */
            put_le(p + 16, (uint64_t)b->clusters * b->fat_clus, 8);
            put_le(p + 24, 0, 8);
            put_le(p + 32, b->fat_clus, 4);
        }
        c->status = EFI_SUCCESS;
    } else {
        c->status = EFI_UNSUPPORTED;
    }
}

void file_set_info(GemuEfi *e, EfiCall *c) {
    (void)e;
    c->status = EFI_WRITE_PROTECTED;
}
