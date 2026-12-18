/* util_file.c - gemu/util.h's file and path helpers: C stdio only, so
 * device code and its unit tests can link them without the rest of core. */
#include "gemu/util.h"
#include <stdio.h>
#include <stdlib.h>

const char *gemu_path_base(const char *path) {
    const char *base = path;
    for (const char *p = path; *p; p++) {
#ifdef _WIN32
        if (*p == '\\') base = p + 1;
#endif
        if (*p == '/') base = p + 1;
    }
    return base;
}

uint8_t *gemu_read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    /* read until EOF rather than asking ftell: no 2 GiB limit, and pipes work */
    uint8_t *buf = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (cap - n < 2) {                       /* room for a byte and the NUL */
            cap = cap ? cap * 2 : 1u << 16;
            uint8_t *p = realloc(buf, cap);
            if (!p) { free(buf); fclose(f); return NULL; }
            buf = p;
        }
        size_t got = fread(buf + n, 1, cap - n - 1, f);
        if (!got) break;
        n += got;
    }
    bool failed = ferror(f) != 0;
    fclose(f);
    if (failed) { free(buf); return NULL; }
    buf[n] = '\0';
    *len = n;
    return buf;
}

bool gemu_replace_file(const char *tmp, const char *path) {
    if (rename(tmp, path) == 0) return true;
#ifdef _WIN32
    /* Windows' rename won't replace a file (and MoveFileEx's
     * MOVEFILE_REPLACE_EXISTING isn't there on 9x or Win32s) */
    remove(path);
    if (rename(tmp, path) == 0) return true;
#endif
    remove(tmp);
    return false;
}
