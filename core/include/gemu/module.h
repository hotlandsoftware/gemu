#pragma once
/*
 * module.h - optional parts loaded at run time (configure --enable-modules,
 * Linux and macOS).  A module is a shared object, gemu-module-NAME.so, built
 * from the same tree as the program loading it: the GTK user interface
 * ("gtk": the window, menus and dialogs every core shows; "gtk-manager": the
 * launcher's Machine Manager; "gtk-FAMILY": a family's own tool windows)
 * and, on Linux and the BSDs, the SDL one ("sdl": the window, its menus and
 * dialogs; "sdl-FAMILY": a family's tool windows); "curses", libcaca's
 * terminal display (-display curses itself is built in).  Without the
 * module installed, what it provides is simply not available (-display gtk
 * or sdl falls back to another display), as in a build without it;
 * installing it later turns it on, no rebuild.
 *
 * Looked for in $GEMU_MODULE_DIR, in modules/ beside the program (as the
 * build and the release archives have them), beside it, in ../lib/gemu/
 * from it, then where configure says they're installed (--moduledir,
 * default PREFIX/lib/gemu).  A module carries its build's stamp and is refused
 * by any other build: modules use the program's own functions and structs,
 * so they only fit the build they came from.  Loading "gtk-X" loads "gtk"
 * first.
 *
 * Without --enable-modules (and on Windows) the same code is linked in and
 * GEMU_MODULE_FN() is just the function.  GEMU_SDL_FN() is for the SDL
 * modules' functions: they're a module only where the program doesn't link
 * SDL (GEMU_SDL_MODULE, core/src/sdl_shim.c) - macOS links it, its window
 * is SDL's.
 */
#include <stdbool.h>

/* (through a function, so a test of the pointer isn't "always true") */
typedef void (*GemuModuleAnyFn)(void);
static inline GemuModuleAnyFn gemu_module_direct(GemuModuleAnyFn f) { return f; }
#define GEMU_LINKED_FN(fn) ((__typeof__(&fn))gemu_module_direct((GemuModuleAnyFn)&fn))

#ifdef GEMU_MODULES
/* The function `fn` of module `module` (typed as fn), loading the module on
 * first use; NULL when the module isn't installed or doesn't fit. */
#  define GEMU_MODULE_FN(module, fn) ((__typeof__(&fn))gemu_module_sym((module), #fn))
#else
#  define GEMU_MODULE_FN(module, fn) GEMU_LINKED_FN(fn)
#endif

#ifdef GEMU_SDL_MODULE
#  define GEMU_SDL_FN(module, fn) GEMU_MODULE_FN(module, fn)
#else
#  define GEMU_SDL_FN(module, fn) GEMU_LINKED_FN(fn)
#endif

/* Load `module` (once; a failure is remembered and reported once on
 * stderr when `tell`).  Without module support: false. */
bool  gemu_module_load(const char *module, bool tell);
/* Symbol `name` of `module`, loading it; NULL if either isn't there. */
void *gemu_module_sym(const char *module, const char *name);
