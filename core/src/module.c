/* Run-time modules: see gemu/module.h. */
#include "gemu/module.h"
#include <stddef.h>

#ifndef GEMU_MODULES

bool  gemu_module_load(const char *module, bool tell) { (void)module; (void)tell; return false; }
void *gemu_module_sym(const char *module, const char *name) { (void)module; (void)name; return NULL; }

#else

#include "gemu/cores.h"
#include "generated/module_stamp.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_MODULES 8

static struct {
    char  name[32];
    void *handle;       /* NULL: not available, */
    char  why[512];     /* this said why */
    bool  told;         /* (once) */
} loaded[MAX_MODULES];
static int n_loaded;

/* dir + "gemu-module-NAME.so" if the file is there (malloc'd), else NULL */
static char *candidate(const char *dir, const char *sub, const char *module) {
    if (!dir || !*dir) return NULL;
    size_t n = strlen(dir) + strlen(sub) + strlen(module) + sizeof "/gemu-module-.so";
    char *p = malloc(n);
    if (!p) return NULL;
    size_t dl = strlen(dir);
    snprintf(p, n, "%s%s%sgemu-module-%s.so", dir, dir[dl - 1] == '/' ? "" : "/", sub, module);
    if (access(p, R_OK) == 0) return p;
    free(p);
    return NULL;
}

static char *find_module(const char *module) {
    char *p = candidate(getenv("GEMU_MODULE_DIR"), "", module);
    if (p) return p;
    char *self = gemu_self_dir();
    if (self) {
        p = candidate(self, "modules/", module);         /* the release archives, the build */
        if (!p) p = candidate(self, "", module);
        if (!p) p = candidate(self, "../lib/gemu/", module);
        free(self);
    }
    if (!p) p = candidate(GEMU_MODULE_INSTALL_DIR, "", module);   /* configure --prefix */
    return p;
}

/* The module, or NULL with why[] saying why not. */
static void *open_module(const char *module, char *why, size_t why_len) {
    char *path = find_module(module);
    if (!path) {
        snprintf(why, why_len, "module %s isn't installed (gemu-module-%s.so)", module, module);
        return NULL;
    }
    /* RTLD_GLOBAL: "gtk-X" modules use the "gtk" module's functions, "sdl-X" "sdl"'s */
    void *h = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        snprintf(why, why_len, "can't load %s: %s", path, dlerror());
        free(path);
        return NULL;
    }
    const char *stamp = dlsym(h, "gemu_module_stamp");
    if (!stamp || strcmp(stamp, GEMU_MODULE_STAMP) != 0) {
        snprintf(why, why_len, "%s is from another GEMU build (%s, this is %s); not using it",
                 path, stamp ? stamp : "no stamp", GEMU_MODULE_STAMP);
        dlclose(h);
        free(path);
        return NULL;
    }
    free(path);
    return h;
}

static void *module_handle(const char *module, bool tell) {
    int i = 0;
    while (i < n_loaded && strcmp(loaded[i].name, module) != 0) i++;
    if (i == n_loaded) {
        if (n_loaded == MAX_MODULES || strlen(module) >= sizeof loaded[0].name)
            return NULL;
        /* a family's or the manager's windows ("gtk-mos") build on their
         * toolkit's module ("gtk") */
        const char *dash = strchr(module, '-');
        if (dash) {
            char base[sizeof loaded[0].name];
            snprintf(base, sizeof base, "%.*s", (int)(dash - module), module);
            if (!module_handle(base, tell)) return NULL;
        }
        if (n_loaded == MAX_MODULES)
            return NULL;
        i = n_loaded++;             /* (after the base module took its own slot) */
        snprintf(loaded[i].name, sizeof loaded[i].name, "%s", module);
        loaded[i].handle = open_module(module, loaded[i].why, sizeof loaded[i].why);
    }
    if (!loaded[i].handle && tell && !loaded[i].told) {
        fprintf(stderr, "gemu: %s\n", loaded[i].why);
        loaded[i].told = true;
    }
    return loaded[i].handle;
}

bool gemu_module_load(const char *module, bool tell) {
    return module_handle(module, tell) != NULL;
}

void *gemu_module_sym(const char *module, const char *name) {
    void *h = module_handle(module, true);
    return h ? dlsym(h, name) : NULL;
}

#endif
