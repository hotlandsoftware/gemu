#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L   /* mkdtemp */
#  ifdef __APPLE__
#    define _DARWIN_C_SOURCE        /* macOS declares mkdtemp only in its full namespace */
#  endif
#endif
#include "gemu/util.h"
#include "gemu/dev/scheduler.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <direct.h>
#  include <process.h>
#  define gemu_mkdir(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  include <unistd.h>
#  define gemu_mkdir(p) mkdir((p), 0755)
#endif

void gemu_sleep_ms(unsigned ms) {
    gemu_sleep_ns((uint64_t)ms * 1000000u);
}

void gemu_config_path(char *out, size_t len, const char *file) {
#ifdef _WIN32
    const char *base = getenv("LOCALAPPDATA");
    if (!base || !base[0]) base = getenv("APPDATA");
    if (!base || !base[0]) base = "C:\\Users\\Default\\AppData\\Local";
    snprintf(out, len, "%s\\gemu\\%s", base, file);
#else
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/tmp";
    snprintf(out, len, "%s/.gemu/%s", home, file);
#endif
}

void gemu_ensure_parent_dir(const char *path) {
    size_t dir_len = (size_t)(gemu_path_base(path) - path);
    if (!dir_len) return;
    char dir[512];
    snprintf(dir, sizeof(dir), "%.*s", (int)(dir_len - 1), path);
    gemu_mkdir(dir);
}

char *gemu_make_temp_dir(const char *prefix) {
#ifdef _WIN32
    const char *base = getenv("TEMP");
    if (!base || !base[0]) base = getenv("TMP");
    if (!base || !base[0]) base = ".";
    size_t n = strlen(base) + strlen(prefix) + 32;
    char *path = malloc(n);
    if (!path) return NULL;
    static unsigned seq;
    for (int tries = 0; tries < 1000; tries++) {
        snprintf(path, n, "%s\\%s%u-%u", base, prefix, (unsigned)_getpid(), seq++);
        if (gemu_mkdir(path) == 0) return path;
        if (errno != EEXIST) break;
    }
    free(path);
    return NULL;
#else
    const char *base = getenv("TMPDIR");
    if (!base || !base[0]) base = "/tmp";
    size_t n = strlen(base) + strlen(prefix) + sizeof "/XXXXXX";
    char *path = malloc(n);
    if (!path) return NULL;
    snprintf(path, n, "%s/%sXXXXXX", base, prefix);
    if (mkdtemp(path)) return path;
    free(path);
    return NULL;
#endif
}
