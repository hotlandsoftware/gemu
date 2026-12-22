/*
 * Block devices: QEMU-compatible -drive parsing, the drive table, and image
 * I/O - raw, or VHD (gemu/vhd.h) - with snapshot=on copy-on-write in
 * memory.  See gemu/drive.h.
 */
/* Images bigger than 2 GiB on hosts with a 32-bit off_t (fseeko/ftello). */
#define _FILE_OFFSET_BITS 64
#include "gemu/drive.h"
#include "gemu/monitor.h"
#include "gemu/dev/state.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "gemu/dev/option.h"
#include "gemu/vhd.h"

#ifdef _WIN32
#  include "gemu/win32_file.h"
#  define gemu_fseek gemu_fseek64
#  define gemu_ftell gemu_ftell64
#else
#  define gemu_fseek fseeko
#  define gemu_ftell ftello
#endif

#define MAX_DRIVES      32
#define SNAP_CHUNK      65536u   /* copy-on-write granularity for snapshot=on */

struct GemuDrive {
    GemuDriveInterface iface;
    int            bus, unit, index;
    GemuDriveMedia media;
    bool           readonly;        /* as configured (cdrom is always read-only) */
    bool           snapshot;
    bool           medium_ro;       /* this medium: a floppy image we may not write */
    bool           claimed;
    /* No if= (or a legacy -hda..-hdd, -cdrom): the machine may move it to its own
     * default interface (gemu_drive_resolve_default_if), re-placed from
     * the bus/unit/index asked for (-1: not given). */
    bool           iface_default, named;
    int            req_bus, req_unit, req_index;
    char           name[64];        /* id= or QEMU's default (ide0-hd0, ...) */
    char           file[512];       /* current medium, "" = empty */

    FILE          *f;
    GemuVhd       *vhd;             /* a VHD image, else NULL (raw) */
    char           format[8];       /* format= given: "raw", "vpc" or "" (probe) */
    uint64_t       size;
    uint8_t      **snap;            /* snapshot=on: written chunks, else NULL */
    size_t         n_snap;

    void         (*change_cb)(void *ud, bool inserted);
    void          *change_ud;
    GemuMediaDevice *mon_dev;       /* monitor's copy, to keep its file name current */
};

static GemuDrive         *drives[MAX_DRIVES];
static int                n_drives;
static GemuDriveInterface default_if = GEMU_DRIVE_IF_IDE;
static bool               snapshot_all;
static bool               no_defaults;
static bool               own_images;

static const struct {
    const char *name;
    int         max_devs;   /* units per bus; 0 = one bus, unlimited units */
} if_info[GEMU_DRIVE_IF_COUNT] = {
    [GEMU_DRIVE_IF_NONE]   = { "none",   0 },
    [GEMU_DRIVE_IF_IDE]    = { "ide",    2 },
    [GEMU_DRIVE_IF_SCSI]   = { "scsi",   7 },
    [GEMU_DRIVE_IF_FLOPPY] = { "floppy", 0 },
    [GEMU_DRIVE_IF_PFLASH] = { "pflash", 0 },
    [GEMU_DRIVE_IF_MTD]    = { "mtd",    0 },
    [GEMU_DRIVE_IF_SD]     = { "sd",     0 },
    [GEMU_DRIVE_IF_VIRTIO] = { "virtio", 0 },
};

void gemu_drive_set_default_if(GemuDriveInterface iface) { default_if = iface; }

/* ── Image files ─────────────────────────────────────────────────────────── */

static bool file_pread(void *f, uint64_t off, void *buf, size_t len) {
    return gemu_fseek(f, (long long)off, SEEK_SET) == 0 && fread(buf, 1, len, f) == len;
}

static bool file_pwrite(void *f, uint64_t off, const void *buf, size_t len) {
    return gemu_fseek(f, (long long)off, SEEK_SET) == 0 && fwrite(buf, 1, len, f) == len;
}

static void close_medium(GemuDrive *d) {
    gemu_vhd_close(d->vhd);
    d->vhd = NULL;
    if (d->f) fclose(d->f);
    d->f = NULL;
    for (size_t i = 0; i < d->n_snap; i++) free(d->snap[i]);
    free(d->snap);
    d->snap = NULL;
    d->n_snap = 0;
    d->size = 0;
    d->file[0] = '\0';
    d->medium_ro = false;
}

/* Open file as d's medium.  On failure leaves d empty and fills err. */
static bool open_medium(GemuDrive *d, const char *file, char *err, size_t err_len) {
    close_medium(d);
    bool ro = d->readonly || d->snapshot;
    FILE *f = fopen(file, ro ? "rb" : "r+b");
    /* A floppy image without write permission is a write-protected
     * diskette: writes fail as the drive reports them. */
    if (!f && !ro && d->iface == GEMU_DRIVE_IF_FLOPPY &&
        (errno == EACCES || errno == EPERM || errno == EROFS)) {
        f = fopen(file, "rb");
        if (f) {
            d->medium_ro = true;
            fprintf(stderr, "gemu: %s: '%s' is read-only, inserted write-protected\n", d->name, file);
        }
    }
    if (!f) {
        snprintf(err, err_len, "Could not open '%s': %s", file, strerror(errno));
        return false;
    }
    char magic[4] = {0};
    if (fread(magic, 1, 4, f) == 4 && memcmp(magic, "QFI\xfb", 4) == 0 && strcmp(d->format, "raw")) {
        fclose(f);
        snprintf(err, err_len, "'%s' is a qcow2 image; only raw and VHD images are supported "
                               "(convert with: qemu-img convert -O vpc)", file);
        return false;
    }
    if (gemu_fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        snprintf(err, err_len, "Could not determine the size of '%s'", file);
        return false;
    }
    d->size = (uint64_t)gemu_ftell(f);
    d->f = f;
    /* format=raw takes the file as it is; else a VHD is found by its footer */
    if (strcmp(d->format, "raw")) {
        GemuVhdIo io = { file_pread, file_pwrite, f };
        char why[256];
        int r = gemu_vhd_open(&io, d->size, &d->vhd, why, sizeof why);
        if (r < 0 || (r == 0 && !strcmp(d->format, "vpc"))) {
            d->f = NULL;
            fclose(f);
            if (r < 0) snprintf(err, err_len, "'%s': %s", file, why);
            else snprintf(err, err_len, "'%s' is not a VHD image (format=vpc)", file);
            return false;
        }
        if (d->vhd) d->size = gemu_vhd_size(d->vhd);
    }
    snprintf(d->file, sizeof(d->file), "%s", file);
    if (d->snapshot) {
        d->n_snap = (size_t)((d->size + SNAP_CHUNK - 1) / SNAP_CHUNK);
        d->snap = calloc(d->n_snap ? d->n_snap : 1, sizeof(*d->snap));
        if (!d->snap) {
            close_medium(d);
            snprintf(err, err_len, "out of memory");
            return false;
        }
    }
    return true;
}

static bool file_read(GemuDrive *d, uint64_t off, void *buf, size_t len) {
    if (d->vhd) return gemu_vhd_read(d->vhd, off, buf, len);
    return file_pread(d->f, off, buf, len);
}

bool gemu_drive_read(GemuDrive *d, uint64_t off, void *buf, size_t len) {
    if (!d || !d->f || off > d->size || len > d->size - off) return false;
    if (!d->snap) return file_read(d, off, buf, len);
    uint8_t *out = buf;
    while (len) {
        size_t ci = (size_t)(off / SNAP_CHUNK), co = (size_t)(off % SNAP_CHUNK);
        size_t n = SNAP_CHUNK - co < len ? SNAP_CHUNK - co : len;
        if (d->snap[ci]) memcpy(out, d->snap[ci] + co, n);
        else if (!file_read(d, off, out, n)) return false;
        out += n; off += n; len -= n;
    }
    return true;
}

bool gemu_drive_write(GemuDrive *d, uint64_t off, const void *buf, size_t len) {
    if (!d || !d->f || d->readonly || d->medium_ro || off > d->size || len > d->size - off) return false;
    if (!d->snap) {
        bool ok = d->vhd ? gemu_vhd_write(d->vhd, off, buf, len) : file_pwrite(d->f, off, buf, len);
        return ok && fflush(d->f) == 0;
    }
    const uint8_t *in = buf;
    while (len) {
        size_t ci = (size_t)(off / SNAP_CHUNK), co = (size_t)(off % SNAP_CHUNK);
        size_t n = SNAP_CHUNK - co < len ? SNAP_CHUNK - co : len;
        if (!d->snap[ci]) {                 /* first write: copy the chunk */
            uint64_t base = (uint64_t)ci * SNAP_CHUNK;
            size_t have = d->size - base < SNAP_CHUNK ? (size_t)(d->size - base) : SNAP_CHUNK;
            d->snap[ci] = calloc(1, SNAP_CHUNK);
            if (!d->snap[ci] || !file_read(d, base, d->snap[ci], have)) return false;
        }
        memcpy(d->snap[ci] + co, in, n);
        in += n; off += n; len -= n;
    }
    return true;
}

/* ── Machine snapshots ───────────────────────────────────────────────────── */

/* A saved machine state refers to the disk contents of its moment.  The image
 * file's size and modification time identify those contents, and with
 * snapshot=on the in-memory overlay is part of them: without it a restored
 * guest would find its own writes gone. */
#define DRIVE_STATE_MAGIC 0x31455441545344ull   /* "DSTATE1" */

static int64_t medium_mtime(const GemuDrive *d) {
    struct stat st;
    return d->file[0] && stat(d->file, &st) == 0 ? (int64_t)st.st_mtime : -1;
}

/* Where the bytes go: a FILE (the i2000's savevm) or a core save state. */
typedef struct {
    bool (*put)(void *ud, const void *p, size_t n);
    bool (*get)(void *ud, void *p, size_t n);
    void  *ud;
} StateIo;

typedef struct { uint64_t size, n; int64_t mtime; uint8_t overlay; } StateHead;

static bool file_put(void *ud, const void *p, size_t n) { return fwrite(p, 1, n, ud) == n; }
static bool file_get(void *ud, void *p, size_t n) { return fread(p, 1, n, ud) == n; }

static bool state_save(GemuDrive *d, const StateIo *io) {
    uint64_t magic = DRIVE_STATE_MAGIC, size = d && d->f ? d->size : 0, n = 0;
    uint8_t overlay = d && d->snap;
    if (d && d->f && !d->snap) fflush(d->f);
    int64_t mtime = d && d->f ? medium_mtime(d) : -1;
    for (size_t i = 0; overlay && i < d->n_snap; i++) n += d->snap[i] != NULL;
    bool ok = io->put(io->ud, &magic, 8) && io->put(io->ud, &size, 8) &&
              io->put(io->ud, &mtime, 8) && io->put(io->ud, &overlay, 1) &&
              io->put(io->ud, &n, 8);
    for (size_t i = 0; ok && overlay && i < d->n_snap; i++) {
        if (!d->snap[i]) continue;
        uint64_t idx = i;
        ok = io->put(io->ud, &idx, 8) && io->put(io->ud, d->snap[i], SNAP_CHUNK);
    }
    return ok;
}

static bool read_head(const StateIo *io, StateHead *h) {
    uint64_t magic = 0;
    return io->get(io->ud, &magic, 8) && magic == DRIVE_STATE_MAGIC &&
           io->get(io->ud, &h->size, 8) && io->get(io->ud, &h->mtime, 8) &&
           io->get(io->ud, &h->overlay, 1) && io->get(io->ud, &h->n, 8);
}

/* strict (a core save state): the medium is known to be the saved one's
 * size (state_check), and failing to switch to snapshot mode fails. */
static bool state_load(GemuDrive *d, const StateIo *io, bool strict) {
    StateHead h;
    if (!read_head(io, &h))
        return false;
    const char *name = d ? d->name : "drive";
    bool usable = d && d->f && d->size == h.size;
    if (h.size && !usable)
        fprintf(stderr, "gemu: loadvm: %s: the saved state had a %" PRIu64
                "-byte medium; this one differs - its contents won't match\n", name, h.size);
    else if (usable && h.mtime != medium_mtime(d))
        fprintf(stderr, "gemu: loadvm: warning: %s: '%s' changed since this state was saved;"
                " the guest may find a disk it doesn't expect\n", name, d->file);
    if (usable && h.n && !d->snap) {
        /* The saved writes must not land in the image: run this drive in
         * snapshot mode from here on. */
        char file[sizeof(d->file)], err[600];
        snprintf(file, sizeof(file), "%s", d->file);
        d->snapshot = true;
        if (!open_medium(d, file, err, sizeof(err))) {
            fprintf(stderr, "gemu: loadvm: %s: %s\n", name, err);
            if (strict) return false;
            usable = false;
        } else
            fprintf(stderr, "gemu: loadvm: %s: the saved state has snapshot-mode writes;"
                    " '%s' is now in snapshot mode for this run\n", name, file);
    }
    if (usable && d->snap)                      /* the saved overlay replaces ours */
        for (size_t i = 0; i < d->n_snap; i++) { free(d->snap[i]); d->snap[i] = NULL; }
    uint8_t *chunk = malloc(SNAP_CHUNK);
    bool ok = chunk != NULL;
    for (uint64_t k = 0; ok && k < h.n; k++) {
        uint64_t idx;
        ok = io->get(io->ud, &idx, 8) && io->get(io->ud, chunk, SNAP_CHUNK);
        if (ok && usable && idx < d->n_snap) {
            free(d->snap[idx]);
            d->snap[idx] = chunk;
            chunk = malloc(SNAP_CHUNK);
            ok = chunk != NULL;
        }
    }
    free(chunk);
    return ok;
}

bool gemu_drive_save_state(GemuDrive *d, FILE *f) {
    return state_save(d, &(StateIo){ file_put, NULL, f });
}

bool gemu_drive_load_state(GemuDrive *d, FILE *f) {
    return state_load(d, &(StateIo){ NULL, file_get, f }, false);
}

/* ── ... as a core save state item ── */

static bool w_put(void *ud, const void *p, size_t n) { gemu_state_write(ud, p, n); return true; }
static bool r_get(void *ud, void *p, size_t n) { return gemu_state_read(ud, p, n); }

/* The item: the file's name, then the drive's state as above. */
static void media_save(void *ud, GemuStateWriter *w) {
    GemuDrive *d = *(GemuDrive **)ud;
    const char *file = d && d->f ? d->file : "";
    uint32_t n = (uint32_t)strlen(file);
    gemu_state_write_u32(w, n);
    gemu_state_write(w, file, n);
    state_save(d, &(StateIo){ w_put, NULL, w });
}

static bool media_file(GemuStateReader *r, char file[512]) {
    uint32_t n;
    if (!gemu_state_read_u32(r, &n) || n >= 512 || !gemu_state_read(r, file, n))
        return false;
    file[n] = 0;
    return true;
}

/* All or nothing: a different disk (by its size) or none where the state
 * had one refuses the load; an empty drive in the state takes anything. */
static bool media_check(void *ud, GemuStateReader *r) {
    GemuDrive *d = *(GemuDrive **)ud;
    const char *name = d ? d->name : "the drive";
    char file[512];
    StateHead h;
    StateIo io = { NULL, r_get, r };
    if (!media_file(r, file) || !read_head(&io, &h)) {
        gemu_state_refuse(r, "%s: damaged drive state", name);
        return false;
    }
    uint64_t have = d && d->f ? d->size : 0, chunks = (h.size + SNAP_CHUNK - 1) / SNAP_CHUNK;
    if (h.size && have != h.size) {
        if (!have)
            gemu_state_refuse(r, "%s: the state has '%s' (%" PRIu64 " bytes) in it; this "
                              "drive is %s", name, file, h.size, d ? "empty" : "not here");
        else
            gemu_state_refuse(r, "%s: '%s' is %" PRIu64 " bytes; the state's disk ('%s') "
                              "was %" PRIu64, name, d->file, have, file, h.size);
        return false;
    }
    if (h.n > chunks || gemu_state_left(r) != h.n * (8 + (uint64_t)SNAP_CHUNK)) {
        gemu_state_refuse(r, "%s: damaged drive state", name);
        return false;
    }
    for (uint64_t k = 0; k < h.n; k++) {
        uint64_t idx;
        uint8_t skip[SNAP_CHUNK / 64];
        bool ok = gemu_state_read(r, &idx, 8) && idx < chunks;
        for (unsigned j = 0; ok && j < 64; j++) ok = gemu_state_read(r, skip, sizeof skip);
        if (!ok) {
            gemu_state_refuse(r, "%s: damaged drive state", name);
            return false;
        }
    }
    return true;
}

static bool media_load(void *ud, GemuStateReader *r) {
    GemuDrive *d = *(GemuDrive **)ud;
    char file[512];
    if (!media_file(r, file))
        return false;
    if (d && d->f && file[0] && strcmp(file, d->file))
        fprintf(stderr, "gemu: loadvm: warning: %s: the state was saved with '%s' in it; "
                "'%s' is the same size\n", d->name, file, d->file);
    return state_load(d, &(StateIo){ NULL, r_get, r }, true);
}

bool gemu_drive_add_state(GemuDevice *dev, const char *name, GemuDrive **slot) {
    return gemu_state_add_custom(dev, name, media_save, media_check, media_load, slot);
}

/* ── Accessors ───────────────────────────────────────────────────────────── */

const char *gemu_drive_name(const GemuDrive *d)     { return d ? d->name : ""; }
const char *gemu_drive_filename(const GemuDrive *d) { return d ? d->file : ""; }
GemuDriveMedia gemu_drive_media(const GemuDrive *d) { return d ? d->media : GEMU_DRIVE_MEDIA_DISK; }
bool gemu_drive_inserted(const GemuDrive *d)        { return d && d->f; }
bool gemu_drive_readonly(const GemuDrive *d)        { return d && (d->readonly || d->medium_ro); }
bool gemu_drive_snapshot(const GemuDrive *d)        { return d && d->snapshot; }
uint64_t gemu_drive_size(const GemuDrive *d)        { return d && d->f ? d->size : 0; }

static bool removable(const GemuDrive *d) {
    return d->media == GEMU_DRIVE_MEDIA_CDROM || d->iface == GEMU_DRIVE_IF_FLOPPY;
}

static void notify(GemuDrive *d) {
    if (d->mon_dev) snprintf(d->mon_dev->file, sizeof(d->mon_dev->file), "%s", d->file);
    if (d->change_cb) d->change_cb(d->change_ud, d->f != NULL);
}

bool gemu_drive_insert(GemuDrive *d, const char *file, char *err, size_t err_len) {
    if (!removable(d)) {
        snprintf(err, err_len, "Device '%s' is not removable", d->name);
        return false;
    }
    bool ok = open_medium(d, file, err, err_len);
    notify(d);
    return ok;
}

bool gemu_drive_eject(GemuDrive *d, char *err, size_t err_len) {
    if (!removable(d)) {
        snprintf(err, err_len, "Device '%s' is not removable", d->name);
        return false;
    }
    close_medium(d);
    notify(d);
    return true;
}

void gemu_drive_set_change_cb(GemuDrive *d, void (*cb)(void *ud, bool inserted), void *ud) {
    if (!d) return;
    d->change_cb = cb;
    d->change_ud = ud;
}

/* ── Monitor ─────────────────────────────────────────────────────────────── */

static GemuMediaResult mon_change(void *ud, const char *arg, char *err, size_t err_len) {
    return gemu_drive_insert(ud, arg, err, err_len) ? GEMU_MEDIA_OK : GEMU_MEDIA_ERR;
}

static GemuMediaResult mon_eject(void *ud, char *err, size_t err_len) {
    return gemu_drive_eject(ud, err, err_len) ? GEMU_MEDIA_OK : GEMU_MEDIA_ERR;
}

static void mon_status(void *ud, char *buf, size_t len) {
    GemuDrive *d = ud;
    if (!d->f)
        snprintf(buf, len, "[not inserted]");
    else
        snprintf(buf, len, "%s (%s%s%s)", d->file, d->vhd ? "vpc" : "raw", d->readonly || d->medium_ro ? ", read-only" : "",
                 d->snapshot ? ", snapshot" : "");
}

void gemu_drive_attach_monitor(GemuDrive *d, GemuMonitor *mon) {
    if (!d || !mon) return;
    GemuMediaDevice dev = {
        .name   = d->name,
        .kind   = d->media == GEMU_DRIVE_MEDIA_CDROM ? "cdrom"
                : d->iface == GEMU_DRIVE_IF_FLOPPY   ? "floppy" : "disk",
        .ud     = d,
        .change = removable(d) ? mon_change : NULL,
        .eject  = removable(d) ? mon_eject : NULL,
        .status = mon_status,
    };
    snprintf(dev.file, sizeof(dev.file), "%s", d->file);
    if (gemu_monitor_register_media(mon, &dev))
        d->mon_dev = gemu_monitor_find_media(mon, d->name);
}

/* ── Drive table ─────────────────────────────────────────────────────────── */

static GemuDrive *find(GemuDriveInterface iface, int bus, int unit) {
    for (int i = 0; i < n_drives; i++)
        if (drives[i]->iface == iface && drives[i]->bus == bus && drives[i]->unit == unit)
            return drives[i];
    return NULL;
}

GemuDrive *gemu_drive_get(GemuDriveInterface iface, int bus, int unit) {
    GemuDrive *d = find(iface, bus, unit);
    if (d) d->claimed = true;
    return d;
}

bool gemu_drive_check_unclaimed(const char *machine) {
    bool ok = true;
    for (int i = 0; i < n_drives; i++) {
        GemuDrive *d = drives[i];
        if (d->claimed) continue;
        fprintf(stderr, "gemu: -drive %s: machine type '%s' does not support "
                        "if=%s,bus=%d,unit=%d\n",
                d->file[0] ? d->file : d->name, machine ? machine : "?",
                if_info[d->iface].name, d->bus, d->unit);
        ok = false;
    }
    return ok;
}

void gemu_drive_set_own_images(void)  { own_images = true; }
void gemu_drive_set_nodefaults(void) { no_defaults = true; }
bool gemu_drive_defaults(void)        { return !no_defaults; }

GemuDrive *gemu_drive_add_default(GemuDriveInterface iface, int unit) {
    if (no_defaults || find(iface, 0, unit)) return NULL;
    char opts[64];
    snprintf(opts, sizeof(opts), "if=%s,index=%d", if_info[iface].name, unit);
    if (!gemu_drive_add(opts)) return NULL;
    return gemu_drive_get(iface, 0, unit);
}

void gemu_drive_snapshot_all(void) {
    snapshot_all = true;
    /* Applies to drives given before -snapshot too: reopen them read-only
     * with a write overlay. */
    for (int i = 0; i < n_drives; i++) {
        GemuDrive *d = drives[i];
        if (d->snapshot) continue;
        d->snapshot = true;
        if (d->f) {
            char file[sizeof(d->file)], err[600];
            snprintf(file, sizeof(file), "%s", d->file);
            if (!open_medium(d, file, err, sizeof(err)))
                fprintf(stderr, "gemu: -snapshot: %s\n", err);
        }
    }
}

static void default_name(GemuDrive *d) {
    const char *ifn = if_info[d->iface].name;
    bool cd = d->media == GEMU_DRIVE_MEDIA_CDROM;
    if (if_info[d->iface].max_devs)
        snprintf(d->name, sizeof(d->name), "%s%d-%s%d", ifn, d->bus, cd ? "cd" : "hd", d->unit);
    else
        snprintf(d->name, sizeof(d->name), "%s%d", ifn, d->unit);
}

static bool parse_int(const char *v, int *out) {
    char *end;
    long n = strtol(v, &end, 10);
    if (!*v || *end || n < 0 || n > 1000) return false;
    *out = (int)n;
    return true;
}

/* A bare key ("snapshot") is on. */
static bool parse_bool(const char *v, bool *out) {
    if (!v) { *out = true; return true; }
    return gemu_parse_bool(v, out);
}

/* bus / unit from what was asked for (req_*), as QEMU's drive_new()
 * resolves them, on d->iface; false with a message if it can't go there. */
static bool place(GemuDrive *d, char *err, size_t err_len) {
    int max = if_info[d->iface].max_devs;
    int bus = d->req_bus, unit = d->req_unit, index = d->req_index;
    if (index >= 0) {
        bus  = max ? index / max : 0;
        unit = max ? index % max : index;
    }
    if (bus < 0) bus = 0;
    if (unit < 0) {
        unit = 0;
        while (find(d->iface, bus, unit)) {
            unit++;
            if (max && unit >= max) { unit -= max; bus++; }
        }
    }
    if (max && unit >= max) {
        snprintf(err, err_len, "unit %d too big (max is %d)", unit, max - 1);
        return false;
    }
    if (find(d->iface, bus, unit)) {
        snprintf(err, err_len, "drive with bus=%d, unit=%d (index=%d) exists", bus, unit,
                 max ? bus * max + unit : unit);
        return false;
    }
    d->bus = bus;
    d->unit = unit;
    d->index = max ? bus * max + unit : unit;
    return true;
}

bool gemu_drive_resolve_default_if(GemuDriveInterface iface) {
    /* Off the table while moving, so a drive doesn't collide with itself
     * and later ones see where earlier ones went. */
    for (int i = 0; i < n_drives; i++) {
        GemuDrive *d = drives[i];
        if (!d->iface_default || d->iface == iface) continue;
        d->iface = GEMU_DRIVE_IF_COUNT;          /* matches nothing in find() */
    }
    for (int i = 0; i < n_drives; i++) {
        GemuDrive *d = drives[i];
        if (d->iface != GEMU_DRIVE_IF_COUNT) continue;
        d->iface = iface;
        d->bus = d->unit = -1;                  /* not where it would collide with itself */
        char err[128];
        if (!place(d, err, sizeof err)) {
            fprintf(stderr, "gemu: %s: %s\n", d->file[0] ? d->file : d->name, err);
            return false;
        }
        if (!d->named) default_name(d);
    }
    return true;
}

#define DRIVE_ERR(...) do { fprintf(stderr, "gemu: -drive %s: ", opts); \
                            fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); \
                            free(d); return false; } while (0)

bool gemu_drive_add(const char *opts) {
    GemuDrive *d = calloc(1, sizeof(*d));
    if (!d) return false;
    d->iface = default_if;
    d->media = GEMU_DRIVE_MEDIA_DISK;
    d->snapshot = snapshot_all;
    int bus = -1, unit = -1, index = -1;
    bool have_file = false, readonly_set = false, if_given = false;
    char file[512] = "", id[64] = "";

    char buf[1024];
    if (snprintf(buf, sizeof(buf), "%s", opts) >= (int)sizeof(buf)) DRIVE_ERR("options too long");
    char *p = buf, *val;
    for (char *key; (key = gemu_opt_next(&p, &val)) != NULL; ) {
        if (!*key) continue;
        if (!strcmp(key, "file")) {
            snprintf(file, sizeof(file), "%s", val ? val : "");
            have_file = val && *val;
        } else if (!strcmp(key, "if")) {
            int i;
            for (i = 0; i < GEMU_DRIVE_IF_COUNT && (!val || strcmp(val, if_info[i].name)); i++) {}
            if (i == GEMU_DRIVE_IF_COUNT) DRIVE_ERR("unsupported interface name: '%s'", val ? val : "");
            d->iface = (GemuDriveInterface)i;
            if_given = true;
        } else if (!strcmp(key, "bus")) {
            if (!val || !parse_int(val, &bus)) DRIVE_ERR("invalid bus '%s'", val ? val : "");
        } else if (!strcmp(key, "unit")) {
            if (!val || !parse_int(val, &unit)) DRIVE_ERR("invalid unit '%s'", val ? val : "");
        } else if (!strcmp(key, "index")) {
            if (!val || !parse_int(val, &index)) DRIVE_ERR("invalid index '%s'", val ? val : "");
        } else if (!strcmp(key, "media")) {
            if      (val && !strcmp(val, "disk"))  d->media = GEMU_DRIVE_MEDIA_DISK;
            else if (val && !strcmp(val, "cdrom")) d->media = GEMU_DRIVE_MEDIA_CDROM;
            else DRIVE_ERR("'%s' invalid media", val ? val : "");
        } else if (!strcmp(key, "readonly")) {
            if (!parse_bool(val, &d->readonly)) DRIVE_ERR("readonly must be on or off");
            readonly_set = true;
        } else if (!strcmp(key, "snapshot")) {
            if (!parse_bool(val, &d->snapshot)) DRIVE_ERR("snapshot must be on or off");
        } else if (!strcmp(key, "format")) {
            /* QEMU calls VHD "vpc" (Virtual PC); "vhd" is taken too */
            if (val && (!strcmp(val, "vpc") || !strcmp(val, "vhd")))
                snprintf(d->format, sizeof d->format, "vpc");
            else if (val && !strcmp(val, "raw"))
                snprintf(d->format, sizeof d->format, "raw");
            else if (!own_images)
                DRIVE_ERR("unsupported format '%s' (raw and vpc/vhd images are supported)",
                          val ? val : "");
        } else if (!strcmp(key, "id")) {
            snprintf(id, sizeof(id), "%s", val ? val : "");
        } else if (!strcmp(key, "cache") || !strcmp(key, "aio") || !strcmp(key, "discard") ||
                   !strcmp(key, "detect-zeroes") || !strcmp(key, "werror") ||
                   !strcmp(key, "rerror") || !strcmp(key, "copy-on-read") ||
                   !strcmp(key, "serial") || !strcmp(key, "addr") ||
                   !strcmp(key, "auto-read-only") || !strcmp(key, "throttling.iops-total") ||
                   !strcmp(key, "throttling.bps-total")) {
            /* accepted for QEMU compatibility; no effect */
        } else {
            DRIVE_ERR("Invalid parameter '%s'", key);
        }
    }

    if (d->media == GEMU_DRIVE_MEDIA_CDROM) {
        if (d->iface == GEMU_DRIVE_IF_FLOPPY) DRIVE_ERR("floppy drives can't hold media=cdrom");
        if (readonly_set && !d->readonly) DRIVE_ERR("CD-ROM media is read-only");
        d->readonly = true;
    }
    if (!have_file && !removable(d))
        DRIVE_ERR("a %s drive needs file= (only removable drives can be empty)",
                  if_info[d->iface].name);

    if (index >= 0 && (bus >= 0 || unit >= 0)) DRIVE_ERR("index cannot be used with bus and unit");
    d->iface_default = !if_given;
    d->req_bus = bus;
    d->req_unit = unit;
    d->req_index = index;
    char perr[128];
    if (!place(d, perr, sizeof perr)) DRIVE_ERR("%s", perr);
    if (n_drives == MAX_DRIVES) DRIVE_ERR("too many drives");

    d->named = id[0] != 0;
    if (id[0]) {
        for (int i = 0; i < n_drives; i++)
            if (!strcmp(drives[i]->name, id)) DRIVE_ERR("Duplicate ID '%s' for drive", id);
        snprintf(d->name, sizeof(d->name), "%s", id);
    } else {
        default_name(d);
    }

    if (have_file && own_images) {
        snprintf(d->file, sizeof(d->file), "%s", file);   /* the machine opens it */
    } else if (have_file) {
        char err[600];
        if (!open_medium(d, file, err, sizeof(err))) DRIVE_ERR("%s", err);
    }
    drives[n_drives++] = d;
    return true;
}

bool gemu_drive_add_legacy(GemuDriveInterface iface, int index,
                           GemuDriveMedia media, const char *file) {
    /* Build the -drive string QEMU's drive_add() builds, escaping commas. */
    char esc[1100];
    size_t o = 0;
    for (const char *s = file; *s && o + 2 < sizeof(esc); s++) {
        if (*s == ',') esc[o++] = ',';
        esc[o++] = *s;
    }
    esc[o] = '\0';
    char opts[1200];
    snprintf(opts, sizeof(opts), "file=%s,if=%s,index=%d,media=%s", esc,
             if_info[iface].name, index, media == GEMU_DRIVE_MEDIA_CDROM ? "cdrom" : "disk");
    if (!gemu_drive_add(opts)) return false;
    /* QEMU gives -hda..-hdd and -cdrom the machine's default interface:
     * IDE here unless the machine resolves it otherwise. */
    if (iface == GEMU_DRIVE_IF_IDE)
        drives[n_drives - 1]->iface_default = true;
    return true;
}
