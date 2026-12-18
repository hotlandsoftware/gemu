#pragma once
/*
 * ROMs in archives: .7z (the bundled 7-Zip decoder, core/third_party/lzma)
 * and .zip (with libzip).  A path can name one file in an archive:
 *
 *     roms/GoodNES/1942.7z#1942 (JU) [!].nes
 *
 * the archive's path, '#', and the file's name as the archive stores it.
 * A path that is itself a file is always that file, '#' or not.
 *
 * Without a '#', the archive's best guess is used (gemu_archive_best):
 * GoodTools-style names say which file is the good dump.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* True if path names an archive this build can open: .7z, or .zip with
 * libzip (by its extension). */
bool gemu_archive_is_archive(const char *path);

/* "archive#member": true if path isn't itself a file but its part before
 * a '#' is an archive; that part into archive[len], and *member pointing
 * into path, after the '#'. */
bool gemu_archive_split(const char *path, char *archive, size_t len, const char **member);

/* The files in an archive (no folders), in its order: their count, the
 * names (UTF-8, with any folders they're in) in *names; -1, having said
 * why on stderr, if it can't be read.  Free them with
 * gemu_archive_names_free. */
int  gemu_archive_list(const char *archive, char ***names);
void gemu_archive_names_free(char **names, int n);

/* The best guess among names[n] for the ROM to load: one ending in ext
 * (".nes"; case ignored; NULL: any), preferring a verified dump ([!]) and
 * USA, World, Europe, then Japan releases, and passing over bad dumps,
 * overdumps, hacks, trainers, translations and the like.  -1 if none ends
 * in ext. */
int  gemu_archive_best(char *const *names, int n, const char *ext);

/* The i'th file of gemu_archive_list's names, malloc'd, its size in *len;
 * NULL, having said why on stderr, if it can't be read. */
uint8_t *gemu_archive_read_index(const char *archive, int i, size_t *len);

/* A ROM file's bytes, malloc'd, the size in *len:
 *   - path itself, if it's a file;
 *   - "archive#member": that member;
 *   - an archive: its best guess for ext, else its first file.
 * The member read is copied to chosen[chosen_len] ("" for a plain file;
 * chosen may be NULL).  NULL, having said why on stderr, on failure. */
uint8_t *gemu_archive_read(const char *path, const char *ext, size_t *len,
                           char *chosen, size_t chosen_len);
