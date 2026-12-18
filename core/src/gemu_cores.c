/*
 * gemu_cores.c - where the cores are (gemu/cores.h): beside the program
 * asking, then in each PATH directory, by either name a core can have.
 */
#include "gemu/cores.h"
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define PATH_SEP ';'
#else
#include <limits.h>
#include <unistd.h>
#define PATH_SEP ':'
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static const char *argv0;

void gemu_cores_init(const char *a) { argv0 = a; }

static bool is_sep(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static bool runnable(const char *path) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    return access(path, X_OK) == 0;
#endif
}

/* This program's own path (malloc'd), or NULL. */
static char *self_path(void) {
    char buf[4096];
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof buf);
    if (n > 0 && n < sizeof buf) return strdup(buf);
#else
#  ifdef __APPLE__
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) return strdup(buf);
#  else
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = '\0';
        if (!strstr(buf, " (deleted)")) return strdup(buf);
    }
#  endif
#endif
    if (argv0 && strpbrk(argv0, "/\\")) return strdup(argv0);
    return NULL;        /* found on PATH: the PATH search below finds the cores too */
}

char *gemu_self_dir(void) {
    char *self = self_path();
    if (!self) return NULL;
    char *end = self + strlen(self);
    while (end > self && !is_sep(end[-1])) end--;
    if (end == self) { free(self); return NULL; }
    *end = '\0';
    return self;
}

/* dir/name if it can be run (malloc'd), else NULL */
static char *try_in(const char *dir, size_t dlen, const char *name) {
    size_t nlen = strlen(name);
    char *p = malloc(dlen + 1 + nlen + 1);
    if (!p) return NULL;
    memcpy(p, dir, dlen);
    size_t at = dlen;
    if (dlen && !is_sep(dir[dlen - 1])) p[at++] = '/';
    memcpy(p + at, name, nlen + 1);
    if (runnable(p)) return p;
    free(p);
    return NULL;
}

/* either name of family's core in dir */
static char *find_in(const char *dir, size_t dlen, const char *family) {
    char name[64];
#ifdef _WIN32
    snprintf(name, sizeof name, "gemu-core-%s.exe", family);
#else
    snprintf(name, sizeof name, "gemu-core-%s", family);
#endif
    char *p = try_in(dir, dlen, name);
#ifdef _WIN32
    if (!p) {
        snprintf(name, sizeof name, "gc%s.exe", family);
        p = try_in(dir, dlen, name);
    }
#endif
    return p;
}

char *gemu_core_path(const char *family) {
    if (!family || !*family || strpbrk(family, "/\\.")) return NULL;
    char *self = self_path();
    if (self) {
        char *end = self + strlen(self);
        while (end > self && !is_sep(end[-1])) end--;
        char *p = find_in(self, (size_t)(end - self), family);
        free(self);
        if (p) return p;
    }
    const char *path = getenv("PATH");
    while (path && *path) {
        const char *end = strchr(path, PATH_SEP);
        size_t len = end ? (size_t)(end - path) : strlen(path);
        if (len) {
            char *p = find_in(path, len, family);
            if (p) return p;
        }
        if (!end) break;
        path = end + 1;
    }
    return NULL;
}

const char *gemu_core_name(const char *family, char *buf, size_t len) {
#ifdef _WIN32
    /* the name of the one installed; else the crtdll build's are 8.3 */
#  ifdef GEMU_CRTDLL
    bool short_name = true;
#  else
    bool short_name = false;
#  endif
    char *p = gemu_core_path(family);
    if (p) {
        const char *base = p + strlen(p);
        while (base > p && !is_sep(base[-1])) base--;
        short_name = tolower((unsigned char)base[0]) == 'g' && tolower((unsigned char)base[1]) == 'c';
        free(p);
    }
    if (short_name) {
        snprintf(buf, len, "GC%s.EXE", family);
        for (char *c = buf; *c; c++) *c = (char)toupper((unsigned char)*c);
        return buf;
    }
#endif
    snprintf(buf, len, "gemu-core-%s", family);
    return buf;
}
