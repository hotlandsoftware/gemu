#define _POSIX_C_SOURCE 200809L
#include "romdb.h"
#include "gemu/crc32.h"
#include "gemu/sha256.h"
#include <dirent.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#ifdef HAVE_LIBZIP
#include "gemu/archive.h"
#include "gemu/util.h"
#endif

static const RomDbEntry rom_db[] = {
#include "generated/romdb.inc"
    { NULL, 0, NULL, NULL, NULL, 0, 0 }
};

/* CRC-32 (IEEE 802.3, the zip one) of a small file. */
static bool file_crc32(const char *path, uint32_t *crc_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[4096];
    uint32_t crc = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) crc = gemu_crc32(crc, buf, n);
    fclose(f);
    *crc_out = crc;
    return true;
}

const RomDbEntry *romdb_lookup(const char *sha256_hex) {
    for (int i = 0; rom_db[i].sha256; i++)
        if (strcmp(rom_db[i].sha256, sha256_hex) == 0)
            return &rom_db[i];
    return NULL;
}

void romdb_print_needed(const char *machine_alias) {
    fprintf(stderr, "gemu: no ROMs provided for '%s'\n", machine_alias);
    fprintf(stderr, "  Known ROMs (identified by SHA-256, or CRC-32 and size; order doesn't matter):\n");
    bool found = false;
    for (int i = 0; rom_db[i].sha256; i++) {
        if (strcmp(rom_db[i].machine, machine_alias) != 0) continue;
        if (rom_db[i].sha256[0])
            fprintf(stderr, "    %-32s  %-8s  0x%04X  sha256=%s\n",
                    rom_db[i].label, rom_db[i].region ? rom_db[i].region : "",
                    (unsigned)rom_db[i].addr, rom_db[i].sha256);
        else
            fprintf(stderr, "    %-32s  %-8s  0x%04X  crc32=%08x, %u bytes\n",
                    rom_db[i].label, rom_db[i].region ? rom_db[i].region : "",
                    (unsigned)rom_db[i].addr, (unsigned)rom_db[i].crc32,
                    (unsigned)rom_db[i].size);
        found = true;
    }
    if (!found)
        fprintf(stderr, "    (no entries in database - use -rom ADDR:FILE)\n");
    fprintf(stderr, "  Or point at a directory:  -rom /path/to/roms/\n");
#ifdef HAVE_LIBZIP
    fprintf(stderr, "  Or a zip file:            -rom /path/to/roms.zip\n");
#endif
}

#ifdef HAVE_LIBZIP
/* -rom FILE.zip: the archive's files go to a folder of their own in the
 * temporary directory, removed at exit - the paths have to outlive this
 * (the machine's create() reads them after the matching).  Flat: folders
 * in the archive are dropped, which also keeps a name like "../x" from
 * writing outside the folder. */
#define ROMDB_MAX_EXTRACTED 8
static char *extracted[ROMDB_MAX_EXTRACTED];
static int n_extracted;

static void remove_extracted(void) {
    for (int i = 0; i < n_extracted; i++) {
        DIR *d = opendir(extracted[i]);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                if (ent->d_name[0] == '.') continue;
                char path[4096];
                snprintf(path, sizeof(path), "%s/%s", extracted[i], ent->d_name);
                remove(path);
            }
            closedir(d);
        }
        rmdir(extracted[i]);
        free(extracted[i]);
    }
    n_extracted = 0;
}

/* The folder archive's files were put in, or NULL, having said why. */
static const char *extract_archive(const char *archive) {
    if (n_extracted == ROMDB_MAX_EXTRACTED) {
        fprintf(stderr, "gemu: too many ROM archives (max %d)\n", ROMDB_MAX_EXTRACTED);
        return NULL;
    }
    char **names;
    int n = gemu_archive_list(archive, &names);
    if (n < 0) return NULL;
    char *dir = gemu_make_temp_dir("gemu-rom-");
    if (!dir) {
        fprintf(stderr, "gemu: cannot create temp dir for '%s'\n", archive);
        gemu_archive_names_free(names, n);
        return NULL;
    }
    if (n_extracted == 0) atexit(remove_extracted);
    extracted[n_extracted++] = dir;
    for (int i = 0; i < n; i++) {
        const char *base = gemu_path_base(names[i]);
        if (!*base || base[0] == '.') continue;
        size_t len;
        uint8_t *data = gemu_archive_read_index(archive, i, &len);
        if (!data) continue;
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", dir, base);
        FILE *out = fopen(path, "wb");
        bool ok = out && fwrite(data, 1, len, out) == len;
        if (out && fclose(out) != 0) ok = false;
        if (!ok) fprintf(stderr, "gemu: cannot write '%s'\n", path);
        free(data);
    }
    gemu_archive_names_free(names, n);
    return dir;
}
#endif

bool romdb_is_zip(const char *path) {
#ifdef HAVE_LIBZIP
    size_t len = strlen(path);
    return len > 4 && strcasecmp(path + len - 4, ".zip") == 0;
#else
    (void)path;
    return false;
#endif
}

/* No ROM in the database comes near this (the largest is the i2000's 4 MiB
 * flash); anything bigger - a disk image or an ISO sharing the folder - is
 * skipped without being read, which is what kept a ROM folder holding a
 * 4 GiB disk image hashing for half a minute. */
#define ROMDB_MAX_ROM_SIZE (64u << 20)

int romdb_load_dir(const char *dir, const char *machine, RomDbAddFn fn, void *ud) {
#ifdef HAVE_LIBZIP
    if (romdb_is_zip(dir)) {
        const char *folder = extract_archive(dir);
        if (!folder) return -1;
        dir = folder;
    }
#endif
    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "gemu: cannot open rom dir '%s'\n", dir);
        return -1;
    }

    int loaded = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.')
            continue;

        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);

        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if ((uint64_t)st.st_size > ROMDB_MAX_ROM_SIZE)
            continue;

        uint8_t digest[GEMU_SHA256_DIGEST_LEN];
        if (!gemu_sha256_file(path, digest)) {
            fprintf(stderr, "gemu: cannot read '%s'\n", path);
            continue;
        }
        char hex[65];
        gemu_sha256_hex(digest, hex);

        const RomDbEntry *e = NULL;
        for (int j = 0; rom_db[j].sha256; j++) {
            if (strcmp(rom_db[j].sha256, hex) == 0 &&
                strcmp(rom_db[j].machine, machine) == 0) {
                e = &rom_db[j];
                break;
            }
        }
        uint32_t crc;
        bool have_crc = false;   /* read once, for the first entry it could match */
        for (int j = 0; !e && rom_db[j].sha256; j++) {
            if (rom_db[j].sha256[0] || rom_db[j].size != (uint64_t)st.st_size ||
                strcmp(rom_db[j].machine, machine) != 0)
                continue;
            if (!have_crc && !(have_crc = file_crc32(path, &crc)))
                break;
            if (crc == rom_db[j].crc32)
                e = &rom_db[j];
        }
        if (!e) {
            if (!romdb_lookup(hex))
                fprintf(stderr, "gemu: unknown ROM '%s' (sha256=%s)\n", ent->d_name, hex);
            continue;
        }

        printf("gemu: romdb matched %s (%s) -> %s:0x%04X\n",
               ent->d_name, e->label, e->region ? e->region : "",
               (unsigned)e->addr);
        if (!fn(path, e->region, e->addr, ud))
            break;
        loaded++;
    }
    closedir(d);
    return loaded;
}
