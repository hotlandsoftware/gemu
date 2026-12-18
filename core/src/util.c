#include "gemu/util.h"
#include "gemu/dev/scheduler.h"
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#  include <direct.h>
#  define gemu_mkdir(p) _mkdir(p)
#else
#  include <sys/stat.h>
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
