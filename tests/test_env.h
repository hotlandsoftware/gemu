/* Environment helpers for the tests: setenv() on Windows (the C runtime has
 * only _putenv), and the config folder (NVRAM files) kept in the run
 * folder: $HOME/.gemu on POSIX, %LOCALAPPDATA%\gemu on Windows. */
#ifndef GEMU_TEST_ENV_H
#define GEMU_TEST_ENV_H
#include <stdio.h>
#include <stdlib.h>
#include "gemu/util.h"
#ifdef _WIN32
static inline int test_setenv(const char *k, const char *v, int overwrite) {
    if (!overwrite && getenv(k)) return 0;
    char buf[1024];
    snprintf(buf, sizeof buf, "%s=%s", k, v);
    return _putenv(buf);
}
#define setenv test_setenv
#endif

/* gemu_config_path() under the current folder, not the user's own */
static inline void test_config_here(void) {
    setenv("HOME", ".", 1);
#ifdef _WIN32
    setenv("LOCALAPPDATA", ".", 1);
#endif
}

/* remove FILE from the config folder */
static inline void test_config_remove(const char *file) {
    char path[512];
    gemu_config_path(path, sizeof path, file);
    remove(path);
}
#endif
