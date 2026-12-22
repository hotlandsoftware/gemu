#pragma once
/*
 * VHD disk images (Microsoft's Virtual Hard Disk, QEMU's "vpc" format):
 * fixed (the sectors, then a 512-byte footer) and dynamic (sparse: a
 * block allocation table, blocks added as they are written).  Differencing
 * images (with a parent) are refused.
 *
 * The file is reached through callbacks, so the same code serves the
 * drives (core/src/drive.c, a FILE), gemu-img (a file descriptor) and the
 * Machine Managers.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool  (*read_at)(void *ud, uint64_t off, void *buf, size_t len);
    bool  (*write_at)(void *ud, uint64_t off, const void *buf, size_t len);
    void   *ud;
} GemuVhdIo;

typedef struct GemuVhd GemuVhd;

/* The file is a VHD if it starts with the footer's copy (dynamic) or ends
 * with a footer whose checksum holds (fixed).  1: opened (*out); 0: not a
 * VHD; -1: a VHD that can't be used (err says why).  io is copied. */
int         gemu_vhd_open(const GemuVhdIo *io, uint64_t file_size, GemuVhd **out,
                          char *err, size_t err_len);
void        gemu_vhd_close(GemuVhd *v);

/* The disk's size: the footer's geometry or its size field, chosen as
 * QEMU chooses by the program that made the image. */
uint64_t    gemu_vhd_size(const GemuVhd *v);
bool        gemu_vhd_dynamic(const GemuVhd *v);
/* Bytes of the file the blocks written so far take (dynamic), for info. */
uint64_t    gemu_vhd_allocated(const GemuVhd *v);

/* In range (off + len <= size).  A write to an unwritten block of a
 * dynamic image adds the block at the end of the file (all zeros: it stays
 * unallocated). */
bool        gemu_vhd_read(GemuVhd *v, uint64_t off, void *buf, size_t len);
bool        gemu_vhd_write(GemuVhd *v, uint64_t off, const void *buf, size_t len);

/* ── Making images ───────────────────────────────────────────────────────── */

/* The size a new image of at least bytes gets, and its geometry: a whole
 * number of cylinders (the VHD specification's table), so every program
 * reading the footer's geometry or its size sees the same disk.  chs, if
 * not NULL and nonzero, is the geometry asked for (C <= 65535, H and S
 * <= 255), then the size is exactly C*H*S sectors.  False if that doesn't
 * fit a VHD footer. */
bool        gemu_vhd_plan(uint64_t bytes, const unsigned chs_in[3], uint64_t *size,
                          unsigned chs[3]);

/* Writes a new image's structures for size bytes and geometry chs (from
 * gemu_vhd_plan).  Fixed: the footer at offset size (the caller makes the
 * sectors before it).  Dynamic: the whole file, 2 MiB blocks, none
 * allocated. */
bool        gemu_vhd_format(const GemuVhdIo *io, uint64_t size, const unsigned chs[3], bool fixed);

/* A new dynamic image at path of at least bytes (stdio; overwrites). */
bool        gemu_vhd_create_dynamic(const char *path, uint64_t bytes, char *err, size_t err_len);
