/*
 * gemu-img: disk image utility, after qemu-img.
 *
 *   gemu-img create [-f FMT] FILE SIZE
 *   gemu-img create [-f FMT] FILE [-ss BYTES] -chs C,H,S
 *   gemu-img create [-f FMT] FILE -type N
 *   gemu-img info FILE
 *
 * SIZE is read as qemu-img reads it - bytes, or with a K M G T P E suffix
 * (powers of 1024, either case; a decimal fraction is allowed with one),
 * or 0x hex - and the image is a whole number of sectors: SIZE rounded up
 * to the sector size, as qemu-img rounds to 512. Or, as MAME's chdman,
 * the geometry: C x H x S sectors of -ss bytes (default 512). Or an IBM
 * AT/PS/2 BIOS fixed disk type's geometry (-type 1 is 306,4,17).
 *
 * Formats:
 *   raw   all the space allocated on the disk now (no holes): writes can't
 *         fail later for want of space
 *   file  a plain file of that size, sparse where the file system can
 *         (space is taken as the guest writes)
 *   vpc   a VHD image (Virtual PC, Hyper-V; QEMU's name for it, "vhd" is
 *         taken too): -o subformat=dynamic (the default: blocks added as
 *         they're written) or subformat=fixed (the sectors, allocated, and a
 *         footer).  Its size is whole cylinders of the VHD geometry, so a
 *         SIZE is rounded up to one.
 * raw and file are the bare sectors, nothing else; any machine's -hda/-drive
 * takes all three. Like qemu-img, an existing FILE is overwritten.
 */
#define _FILE_OFFSET_BITS 64
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "gemu/gemu.h"
#include "gemu/vhd.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <winioctl.h>
#else
#include <unistd.h>
#endif

static const char *prog = "gemu-img";

static void usage(FILE *f) {
    fprintf(f,
        "gemu-img version " GEMU_VERSION_STR "\n"
        "usage: gemu-img COMMAND [ARGS]\n"
        "\n"
        "Commands:\n"
        "  create [-f FMT] FILE SIZE\n"
        "  create [-f FMT] FILE [-ss BYTES] -chs C,H,S\n"
        "  create [-f FMT] FILE -type N\n"
        "  create -f vpc [-o subformat=dynamic|fixed] FILE SIZE|-chs C,H,S|-type N\n"
        "      Make a disk image of SIZE bytes (K, M, G, T, P, E suffixes: powers\n"
        "      of 1024), rounded up to whole sectors, as qemu-img does; or of\n"
        "      C x H x S sectors of BYTES each (default 512), as MAME's chdman;\n"
        "      or of IBM AT/PS/2 BIOS fixed disk type N (1-33; -type ? lists them).\n"
        "      An existing FILE is overwritten.\n"
        "  info FILE\n"
        "      The image's format and size.\n"
        "\n"
        "Formats (-f, default raw):\n"
        "  raw   the bare sectors, all the space allocated on the disk now\n"
        "  file  the bare sectors as a plain file, sparse where the file system\n"
        "        allows (space is taken as it is written)\n"
        "  vpc   a VHD image (also -f vhd), as Virtual PC, Hyper-V and QEMU make:\n"
        "        subformat=dynamic (default) grows as it is written, fixed is\n"
        "        allocated now; the size is rounded up to whole cylinders\n"
        "\n"
        "Examples:\n"
        "  gemu-img create -f raw a.img 10G\n"
        "  gemu-img create -f raw a.img -ss 512 -chs 1024,16,63\n"
        "  gemu-img create -f raw a.img -type 1      (306 cylinders, 4 heads, 17 sectors)\n"
        "  gemu-img create -f vpc a.vhd 10G\n"
        "  gemu-img create -f vpc -o subformat=fixed a.vhd -type 20\n");
}

/* ── Sizes, as qemu-img's qemu_strtosz() reads them ─────────────────────── */

/* Bytes in *out; false (with a message) if it isn't a size or is out of
 * range. As strtod reads a number: optional spaces and '+', then digits
 * with an optional fraction ("1." and ".5" too), or 0x hex; then an
 * optional suffix. A fraction that isn't zero needs a suffix bigger than
 * bytes ("1.5" and "1.5b" are not sizes; "1.0" is). Hex takes no suffix. */
static bool parse_size(const char *s, uint64_t *out) {
    const char *p = s;
    uint64_t v = 0;   /* overflow-checked: no 128-bit type on 32-bit builds */
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '+') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!isxdigit((unsigned char)*p)) goto invalid;
        for (; isxdigit((unsigned char)*p); p++) {
            unsigned d = (unsigned)(isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10));
            if (__builtin_mul_overflow(v, 16u, &v) || __builtin_add_overflow(v, d, &v)) goto range;
        }
        if (*p) goto invalid;
        *out = v;
        goto check;
    }
    bool digits = false;
    for (; isdigit((unsigned char)*p); p++) {
        digits = true;
        if (__builtin_mul_overflow(v, 10u, &v) || __builtin_add_overflow(v, (unsigned)(*p - '0'), &v))
            goto range;
    }
    /* the fraction's digits as a numerator over 10^n (up to 18 digits) */
    uint64_t frac = 0, den = 1;
    if (*p == '.') {
        p++;
        for (; isdigit((unsigned char)*p); p++) {
            digits = true;
            if (den < UINT64_C(1000000000000000000)) { frac = frac * 10 + (uint64_t)(*p - '0'); den *= 10; }
        }
    }
    if (!digits) goto invalid;
    unsigned shift = 0;
    if (*p) {
        const char *units = "bkmgtpe";
        const char *u = strchr(units, tolower((unsigned char)*p));
        if (!u || p[1]) goto invalid;
        shift = 10u * (unsigned)(u - units);
    }
    if (frac && shift == 0) goto invalid;
    if (shift && v > (UINT64_MAX >> shift)) goto range;
    v <<= shift;
    /* the fraction's bytes, truncated (qemu-img's 1.0001k is 1024):
     * floor(frac * 2^shift / den), a bit at a time - the remainder stays
     * under den (< 10^18), so nothing overflows */
    uint64_t fbytes = 0, rem = frac;
    for (unsigned i = 0; i < shift; i++) {
        rem <<= 1;
        fbytes <<= 1;
        if (rem >= den) { rem -= den; fbytes |= 1; }
    }
    if (__builtin_add_overflow(v, fbytes, &v)) goto range;
    *out = v;
check:
    if (*out > INT64_MAX) goto range;
    return true;
invalid:
    fprintf(stderr, "%s: Invalid image size specified: '%s'\n", prog, s);
    return false;
range:
    fprintf(stderr, "%s: Invalid image size specified. Must be between 0 and %" PRId64 ".\n",
            prog, INT64_MAX);
    return false;
}

/* "C,H,S", each a positive count. */
static bool parse_chs(const char *s, uint64_t chs[3]) {
    const char *p = s;
    for (int i = 0; i < 3; i++) {
        char *end;
        if (!isdigit((unsigned char)*p)) goto bad;
        errno = 0;
        unsigned long long n = strtoull(p, &end, 10);
        if (errno || n == 0 || n > UINT32_MAX) goto bad;
        chs[i] = n;
        p = end;
        if (i < 2) { if (*p != ',') goto bad; p++; }
    }
    if (*p == '\0') return true;
bad:
    fprintf(stderr, "%s: -chs takes cylinders,heads,sectors (each 1 or more), not '%s'\n", prog, s);
    return false;
}

/* ── Writing the file ────────────────────────────────────────────────────── */

typedef enum { FMT_RAW, FMT_FILE } Format;

#ifndef _WIN32
/* Makes every byte of [0, len) allocated, by writing zeros (where the file
 * system has no faster way). */
static bool write_zeros(int fd, uint64_t len) {
    static char zero[1 << 20];
    if (lseek(fd, 0, SEEK_SET) < 0) return false;
    while (len) {
        size_t n = len < sizeof zero ? (size_t)len : sizeof zero;
        ssize_t w = write(fd, zero, n);
        if (w <= 0) return false;
        len -= (uint64_t)w;
    }
    return true;
}
#endif

static bool set_length(int fd, uint64_t len) {
#if defined(GEMU_CRTDLL)
    /* crtdll.dll (gemu-img-crtdll.exe) has only _chsize, which takes a long:
     * 2 GB at most.  Windows' own calls take 64 bits, from NT 3.1 on. */
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    LONG hi = (LONG)(len >> 32);
    if ((SetFilePointer(h, (LONG)(DWORD)len, &hi, FILE_BEGIN) == INVALID_SET_FILE_POINTER &&
         GetLastError() != NO_ERROR) || !SetEndOfFile(h)) {
        DWORD e = GetLastError();
        errno = e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL ? ENOSPC
              : e == ERROR_ACCESS_DENIED ? EACCES : EINVAL;
        return false;
    }
    return true;
#elif defined(_WIN32)
    return _chsize_s(fd, (__int64)len) == 0;
#else
    return ftruncate(fd, (off_t)len) == 0;
#endif
}

static bool make_image(const char *path, Format fmt, uint64_t len) {
#ifdef _WIN32
    int fd = _open(path, _O_RDWR | _O_CREAT | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
#endif
    if (fd < 0) {
        fprintf(stderr, "%s: %s: Could not create '%s': %s\n", prog, path, path, strerror(errno));
        return false;
    }
    bool ok;
    const char *what = "resize";
    if (fmt == FMT_FILE) {
#ifdef _WIN32
        /* NTFS files are allocated as they grow unless marked sparse. */
        DWORD got;
        DeviceIoControl((HANDLE)_get_osfhandle(fd), FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &got, NULL);
#endif
        ok = set_length(fd, len);
    } else {
        what = "allocate";
#if defined(__linux__)
        /* The file system reserves the blocks without writing them. */
        int e = len ? posix_fallocate(fd, 0, (off_t)len) : 0;
        ok = e == 0;
        if (e == EOPNOTSUPP || e == EINVAL)
            ok = write_zeros(fd, len);
        else if (e)
            errno = e;
#elif defined(_WIN32)
        /* Growing a (non-sparse) NTFS file allocates its clusters. */
        ok = set_length(fd, len);
#else
        ok = write_zeros(fd, len);
#endif
        ok = ok && set_length(fd, len);
    }
#ifdef _WIN32
    if (_close(fd) != 0) ok = false;
#else
    if (fsync(fd) != 0 && ok && fmt == FMT_RAW) ok = false;
    if (close(fd) != 0) ok = false;
#endif
    if (!ok) {
        int e = errno;
        fprintf(stderr, "%s: %s: Could not %s file: %s\n", prog, path, what, strerror(e));
        remove(path);   /* not the image that was asked for */
        return false;
    }
    return true;
}

/* ── VHD images ──────────────────────────────────────────────────────────────
 * Through the file descriptor, at 64-bit offsets (crtdll.dll's lseek has 32:
 * Windows' own calls instead, as set_length uses). */
static bool fd_io(int fd, uint64_t off, void *rbuf, const void *wbuf, size_t len) {
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    LONG hi = (LONG)(off >> 32);
    if (SetFilePointer(h, (LONG)(DWORD)off, &hi, FILE_BEGIN) == INVALID_SET_FILE_POINTER &&
        GetLastError() != NO_ERROR)
        return false;
    DWORD n = 0;
    bool ok = rbuf ? ReadFile(h, rbuf, (DWORD)len, &n, NULL) : WriteFile(h, wbuf, (DWORD)len, &n, NULL);
    return ok && n == len;
#else
    ssize_t n = rbuf ? pread(fd, rbuf, len, (off_t)off) : pwrite(fd, wbuf, len, (off_t)off);
    return n == (ssize_t)len;
#endif
}

static bool fd_read_at(void *ud, uint64_t off, void *buf, size_t len) {
    return fd_io(*(int *)ud, off, buf, NULL, len);
}

static bool fd_write_at(void *ud, uint64_t off, const void *buf, size_t len) {
    return fd_io(*(int *)ud, off, NULL, buf, len);
}

static int open_fd(const char *path, bool write) {
#ifdef _WIN32
    return _open(path, (write ? _O_RDWR : _O_RDONLY) | _O_BINARY);
#else
    return open(path, write ? O_RDWR : O_RDONLY);
#endif
}

static void close_fd(int fd) {
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
}

static uint64_t fd_length(int fd) {
#if defined(_WIN32)
    DWORD hi = 0, lo = GetFileSize((HANDLE)_get_osfhandle(fd), &hi);
    return lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR ? 0 : (uint64_t)hi << 32 | lo;
#else
    struct stat st;
    return fstat(fd, &st) == 0 ? (uint64_t)st.st_size : 0;
#endif
}

/* A fixed image is a raw one (allocated as raw is) with a footer after
 * it; a dynamic one is just its tables. */
static bool make_vhd(const char *path, uint64_t size, const unsigned chs[3], bool fixed) {
    if (fixed ? !make_image(path, FMT_RAW, size + 512) : !make_image(path, FMT_FILE, 0))
        return false;
    int fd = open_fd(path, true);
    bool ok = fd >= 0;
    if (ok) {
        GemuVhdIo io = { fd_read_at, fd_write_at, &fd };
        ok = gemu_vhd_format(&io, size, chs, fixed);
#ifndef _WIN32
        if (fsync(fd) != 0) ok = false;
#endif
        close_fd(fd);
    }
    if (!ok) {
        fprintf(stderr, "%s: %s: Could not write the VHD image: %s\n", prog, path, strerror(errno));
        remove(path);
    }
    return ok;
}

/* "10 GiB", as qemu-img says sizes */
static void human_size(uint64_t n, char *buf, size_t len) {
    static const char *const unit[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB" };
    int u = 0;
    double v = (double)n;
    while (v >= 1024 && u < 6) { v /= 1024; u++; }
    if (u == 0) snprintf(buf, len, "%" PRIu64 " B", n);
    else if (v == (double)(uint64_t)v) snprintf(buf, len, "%.0f %s", v, unit[u]);
    else snprintf(buf, len, "%.3g %s", v, unit[u]);
}

static int cmd_info(int argc, char **argv) {
    if (argc != 1 || argv[0][0] == '-') {
        fprintf(stderr, "%s: info takes one image file\n"
                "Try 'gemu-img --help' for more information\n", prog);
        return 1;
    }
    const char *file = argv[0];
    int fd = open_fd(file, false);
    if (fd < 0) {
        fprintf(stderr, "%s: Could not open '%s': %s\n", prog, file, strerror(errno));
        return 1;
    }
    uint64_t len = fd_length(fd);
    GemuVhdIo io = { fd_read_at, NULL, &fd };
    GemuVhd *v;
    char err[256], hs[32];
    int r = gemu_vhd_open(&io, len, &v, err, sizeof err);
    if (r < 0) {
        fprintf(stderr, "%s: %s: %s\n", prog, file, err);
        close_fd(fd);
        return 1;
    }
    uint64_t size = r ? gemu_vhd_size(v) : len;
    human_size(size, hs, sizeof hs);
    printf("image: %s\nfile format: %s\nvirtual size: %s (%" PRIu64 " bytes)\n",
           file, r ? "vpc" : "raw", hs, size);
    human_size(len, hs, sizeof hs);
    printf("file length: %s\n", hs);
    if (r) {
        printf("Format specific information:\n    subformat: %s\n",
               gemu_vhd_dynamic(v) ? "dynamic" : "fixed");
        if (gemu_vhd_dynamic(v)) {
            human_size(gemu_vhd_allocated(v), hs, sizeof hs);
            printf("    blocks written: %s\n", hs);
        }
    }
    gemu_vhd_close(v);
    close_fd(fd);
    return 0;
}

/* ── IBM AT / PS/2 BIOS fixed disk types ──────────────────────────────────────
 * The drive types in IBM's BIOS ROM, the number CMOS byte 12h (19h/1Ah for
 * types above 15) holds for each drive: from IBM's PS/2 and PC BIOS
 * Interface Technical Reference, "ROM Tables", figure 4-2 (September 1991).
 * All are MFM drives of 17 sectors a track, 512 bytes a sector. Type 15 is
 * reserved: in CMOS it means "the type is in the extended byte". Which
 * machine has which: AT BIOS 1/10/84 types 1-14; 6/10/85 1-22, 11/15/85 1-23;
 * XT Model 286 1-24; PS/2 Model 30 1-26; other PS/2s (but the Model 25)
 * 1-32; 33 is in the table. wpc: first cylinder written with
 * precompensation (0 = all, 0xFFFF = none); lz: the landing zone. */
typedef struct { uint16_t cyls, heads, wpc, lz; const char *bios; } DiskType;

#define NONE 0xFFFFu
static const DiskType disk_types[] = {
    [1]  = {  306,  4,  128,  305, "AT 1/84" },
    [2]  = {  615,  4,  300,  615, "AT 1/84" },
    [3]  = {  615,  6,  300,  615, "AT 1/84" },
    [4]  = {  940,  8,  512,  940, "AT 1/84" },
    [5]  = {  940,  6,  512,  940, "AT 1/84" },
    [6]  = {  615,  4, NONE,  615, "AT 1/84" },
    [7]  = {  462,  8,  256,  511, "AT 1/84" },
    [8]  = {  733,  5, NONE,  733, "AT 1/84" },
    [9]  = {  900, 15, NONE,  901, "AT 1/84" },
    [10] = {  820,  3, NONE,  820, "AT 1/84" },
    [11] = {  855,  5, NONE,  855, "AT 1/84" },
    [12] = {  855,  7, NONE,  855, "AT 1/84" },
    [13] = {  306,  8,  128,  319, "AT 1/84" },
    [14] = {  733,  7, NONE,  733, "AT 1/84" },
    [16] = {  612,  4,    0,  663, "AT 6/85" },
    [17] = {  977,  5,  300,  977, "AT 6/85" },
    [18] = {  977,  7, NONE,  977, "AT 6/85" },
    [19] = { 1024,  7,  512, 1023, "AT 6/85" },
    [20] = {  733,  5,  300,  732, "AT 6/85" },
    [21] = {  733,  7,  300,  732, "AT 6/85" },
    [22] = {  733,  5,  300,  733, "AT 6/85" },
    [23] = {  306,  4,    0,  336, "AT 11/85" },
    [24] = {  612,  4,  305,  663, "XT 286" },
    [25] = {  306,  4, NONE,  340, "PS/2 30" },
    [26] = {  612,  4, NONE,  670, "PS/2 30" },
    [27] = {  698,  7,  300,  732, "PS/2" },
    [28] = {  976,  5,  488,  977, "PS/2" },
    [29] = {  306,  4,    0,  340, "PS/2" },
    [30] = {  611,  4,  306,  663, "PS/2" },
    [31] = {  732,  7,  300,  732, "PS/2" },
    [32] = { 1023,  5, NONE, 1023, "PS/2" },
    [33] = {  614,  4, NONE,  663, "PS/2" },
};
#define N_DISK_TYPES (int)(sizeof disk_types / sizeof *disk_types)
#define TYPE_SECTORS 17

static void list_types(void) {
    printf("IBM AT / PS/2 BIOS fixed disk types (17 sectors a track, 512-byte sectors):\n\n"
           "  Type  Cyls  Heads   Precomp  Landing      Size  First BIOS\n");
    for (int i = 1; i < N_DISK_TYPES; i++) {
        const DiskType *d = &disk_types[i];
        if (!d->cyls) { printf("  %4d  (reserved: CMOS's \"see the extended type byte\")\n", i); continue; }
        char wpc[8];
        if (d->wpc == NONE) snprintf(wpc, sizeof wpc, "none");
        else if (d->wpc == 0) snprintf(wpc, sizeof wpc, "all");
        else snprintf(wpc, sizeof wpc, "%u", d->wpc);
        uint64_t bytes = (uint64_t)d->cyls * d->heads * TYPE_SECTORS * 512;
        printf("  %4d  %4u  %5u  %8s  %7u  %8.1fM  %s\n", i, d->cyls, d->heads, wpc, d->lz,
               bytes / 1048576.0, d->bios);
    }
}

/* ── create ──────────────────────────────────────────────────────────────── */

static int cmd_create(int argc, char **argv) {
    const char *fmt_name = "raw", *file = NULL, *size_arg = NULL, *chs_arg = NULL, *ss_arg = NULL,
               *type_arg = NULL, *opt_arg = NULL;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        bool takes = !strcmp(a, "-f") || !strcmp(a, "-ss") || !strcmp(a, "-chs") || !strcmp(a, "-type") ||
                     !strcmp(a, "-o");
        if (takes) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: option %s needs an argument\n"
                        "Try 'gemu-img --help' for more information\n", prog, a);
                return 1;
            }
            const char *v = argv[++i];
            if (!strcmp(a, "-f")) fmt_name = v;
            else if (!strcmp(a, "-ss")) ss_arg = v;
            else if (!strcmp(a, "-type")) type_arg = v;
            else if (!strcmp(a, "-o")) opt_arg = v;
            else chs_arg = v;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else if (a[0] == '-' && a[1] && !isdigit((unsigned char)a[1])) {
            fprintf(stderr, "%s create: invalid option '%s'\n"
                    "Try 'gemu-img --help' for more information\n", prog, a);
            return 1;
        } else if (!file) {
            file = a;
        } else if (!size_arg) {
            size_arg = a;
        } else {
            fprintf(stderr, "%s: Unexpected argument: %s\n"
                    "Try 'gemu-img --help' for more information\n", prog, a);
            return 1;
        }
    }
    if (type_arg && (!strcmp(type_arg, "?") || !strcmp(type_arg, "list") || !strcmp(type_arg, "help"))) {
        list_types();
        return 0;
    }
    if (!file) {
        fprintf(stderr, "%s: Expecting image file name\n"
                "Try 'gemu-img --help' for more information\n", prog);
        return 1;
    }
    Format fmt = FMT_RAW;
    bool vhd = false, fixed = false;
    if (!strcmp(fmt_name, "raw")) fmt = FMT_RAW;
    else if (!strcmp(fmt_name, "file")) fmt = FMT_FILE;
    else if (!strcmp(fmt_name, "vpc") || !strcmp(fmt_name, "vhd")) vhd = true;
    else {
        fprintf(stderr, "%s: %s: Unknown file format '%s' (raw, file or vpc)\n", prog, file, fmt_name);
        return 1;
    }
    /* -o, as qemu-img's: KEY=VALUE,...; the VHD's subformat */
    if (opt_arg) {
        char opts[128];
        snprintf(opts, sizeof opts, "%s", opt_arg);
        for (char *o = strtok(opts, ","); o; o = strtok(NULL, ",")) {
            if (vhd && !strcmp(o, "subformat=dynamic")) fixed = false;
            else if (vhd && !strcmp(o, "subformat=fixed")) fixed = true;
            else {
                fprintf(stderr, "%s: %s: Invalid option '%s' for format '%s'%s\n", prog, file, o, fmt_name,
                        vhd ? " (subformat=dynamic or subformat=fixed)" : "");
                return 1;
            }
        }
    }
    if (vhd && ss_arg && strcmp(ss_arg, "512")) {
        fprintf(stderr, "%s: VHD images have 512-byte sectors (not -ss %s)\n", prog, ss_arg);
        return 1;
    }

    uint64_t ss = 512;
    if (ss_arg) {
        char *end;
        errno = 0;
        unsigned long long n = strtoull(ss_arg, &end, 10);
        if (errno || *end || n < 128 || n > 65536 || (n & (n - 1))) {
            fprintf(stderr, "%s: -ss takes the sector size in bytes, a power of two "
                    "from 128 to 65536, not '%s'\n", prog, ss_arg);
            return 1;
        }
        ss = n;
    }

    /* -type N: that BIOS type's geometry, as -chs */
    char type_chs[32];
    long type_no = 0;
    if (type_arg) {
        char *end;
        type_no = strtol(type_arg, &end, 10);
        if (*end || end == type_arg || type_no < 1 || type_no >= N_DISK_TYPES || !disk_types[type_no].cyls) {
            fprintf(stderr, "%s: -type takes an IBM AT/PS/2 BIOS drive type, 1-%d but 15, not '%s' "
                    "(-type ? lists them)\n", prog, N_DISK_TYPES - 1, type_arg);
            return 1;
        }
        if (chs_arg) {
            fprintf(stderr, "%s: -type and -chs both give the geometry; give one\n", prog);
            return 1;
        }
        if (ss != 512) {
            fprintf(stderr, "%s: BIOS drive types have 512-byte sectors (not -ss %" PRIu64 ")\n", prog, ss);
            return 1;
        }
        snprintf(type_chs, sizeof type_chs, "%u,%u,%d", disk_types[type_no].cyls,
                 disk_types[type_no].heads, TYPE_SECTORS);
        chs_arg = type_chs;
    }

    uint64_t size = 0, sectors;
    bool have_size = size_arg != NULL;
    if (have_size && !parse_size(size_arg, &size)) return 1;
    uint64_t chs[3] = { 0, 0, 0 };
    if (chs_arg) {
        if (!parse_chs(chs_arg, chs)) return 1;
        uint64_t n, bytes;
        if (__builtin_mul_overflow(chs[0] * chs[1], chs[2], &n) ||   /* C, H < 2^32 */
            __builtin_mul_overflow(n, ss, &bytes) || bytes > INT64_MAX) {
            fprintf(stderr, "%s: -chs %s with %" PRIu64 "-byte sectors is too big\n", prog, chs_arg, ss);
            return 1;
        }
        sectors = n;
        if (have_size && (size + ss - 1) / ss != sectors) {
            fprintf(stderr, "%s: the size %s and %s %s (%" PRIu64 " bytes) disagree; give one\n",
                    prog, size_arg, type_arg ? "-type" : "-chs", type_arg ? type_arg : chs_arg, sectors * ss);
            return 1;
        }
        if (!have_size) size = sectors * ss;
    } else if (have_size) {
        /* whole sectors, as qemu-img rounds to 512 */
        if (size > INT64_MAX - (ss - 1)) {
            fprintf(stderr, "%s: Invalid image size specified. Must be between 0 and %" PRId64 ".\n",
                    prog, INT64_MAX - (int64_t)(ss - 1));
            return 1;
        }
        sectors = (size + ss - 1) / ss;
    } else {
        fprintf(stderr, "%s: %s: Image creation needs a size parameter (or -chs C,H,S, or -type N)\n", prog, file);
        return 1;
    }

    unsigned vchs[3];
    if (vhd) {
        unsigned want[3] = { (unsigned)chs[0], (unsigned)chs[1], (unsigned)chs[2] };
        if (chs[0] > 65535 || chs[1] > 255 || chs[2] > 255 ||
            !gemu_vhd_plan(size, chs[0] ? want : NULL, &size, vchs)) {
            fprintf(stderr, "%s: %s: too big for a VHD image (2040 GiB at most, and C,H,S at "
                    "most 65535,255,255)\n", prog, file);
            return 1;
        }
        printf("Formatting '%s', fmt=vpc size=%" PRIu64 " subformat=%s chs=%u,%u,%u\n", file, size,
               fixed ? "fixed" : "dynamic", vchs[0], vchs[1], vchs[2]);
        fflush(stdout);
        return make_vhd(file, size, vchs, fixed) ? 0 : 1;
    }
    printf("Formatting '%s', fmt=%s size=%" PRIu64, file, fmt_name, size);
    if (type_arg) printf(" type=%ld", type_no);
    if (chs_arg) printf(" chs=%" PRIu64 ",%" PRIu64 ",%" PRIu64, chs[0], chs[1], chs[2]);
    if (ss_arg || chs_arg) printf(" ss=%" PRIu64, ss);
    printf("\n");
    fflush(stdout);
    return make_image(file, fmt, sectors * ss) ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "%s: Not enough arguments\n"
                "Try 'gemu-img --help' for more information\n", prog);
        return 1;
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "-h") || !strcmp(cmd, "--help") || !strcmp(cmd, "help")) {
        usage(stdout);
        return 0;
    }
    if (!strcmp(cmd, "-V") || !strcmp(cmd, "--version")) {
        printf("gemu-img version " GEMU_VERSION_STR "\n");
        return 0;
    }
    if (!strcmp(cmd, "create")) return cmd_create(argc - 2, argv + 2);
    if (!strcmp(cmd, "info")) return cmd_info(argc - 2, argv + 2);
    fprintf(stderr, "%s: Command not found: %s\n", prog, cmd);
    return 1;
}
