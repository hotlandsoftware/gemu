/*
 * Debug > Hex Editor: the implementation for the display in use (see
 * hex_editor.h) behind the one API the machines call.
 */
#include "hex_editor.h"
#include "gemu/module.h"
#include <stdlib.h>

struct HexEditor {
    void  *impl;
    void (*destroy)(void *);
    void (*show)(void *);
    void (*hide)(void *);
    bool (*is_visible)(const void *);
    void (*refresh)(void *);
    void (*set_region)(void *, int, uint8_t *, size_t, bool);
};

/* An implementation's function: GTK's is in the "gtk-mos" module with
 * --enable-modules, SDL's in "sdl-mos" (Linux; gemu/module.h); only called
 * once its create worked. */
#define HE_FN_gtk(f)   GEMU_MODULE_FN("gtk-mos", f)
#define HE_FN_qt6(f)   GEMU_MODULE_FN("qt6-mos", f)
#define HE_FN_win32(f) (&f)
#define HE_FN_sdl(f)   GEMU_SDL_FN("sdl-mos", f)
#define HE_FN(prefix, f) HE_FN_##prefix(f)

/* typed wrappers, so no function pointer is called through the wrong type */
#define WRAP(prefix, Type)                                                                 \
    static void prefix##_destroy(void *p)  { HE_FN(prefix, hex_editor_##prefix##_destroy)(p); } \
    static void prefix##_show(void *p)     { HE_FN(prefix, hex_editor_##prefix##_show)(p); }    \
    static void prefix##_hide(void *p)     { HE_FN(prefix, hex_editor_##prefix##_hide)(p); }    \
    static bool prefix##_is_visible(const void *p)                                         \
        { return HE_FN(prefix, hex_editor_##prefix##_is_visible)(p); }                      \
    static void prefix##_refresh(void *p)  { HE_FN(prefix, hex_editor_##prefix##_refresh)(p); } \
    static void prefix##_set_region(void *p, int i, uint8_t *d, size_t n, bool ro)          \
        { HE_FN(prefix, hex_editor_##prefix##_set_region)(p, i, d, n, ro); }

#define BIND(he, prefix) do {                                  \
        (he)->destroy = prefix##_destroy; (he)->show = prefix##_show;   \
        (he)->hide = prefix##_hide; (he)->is_visible = prefix##_is_visible; \
        (he)->refresh = prefix##_refresh;                          \
        (he)->set_region = prefix##_set_region;                    \
    } while (0)

#ifdef GEMU_GTK
WRAP(gtk, HexEditorGtk)
#endif
#ifdef GEMU_QT6
WRAP(qt6, HexEditorQt6)
#endif
#ifdef _WIN32
WRAP(win32, HexEditorWin32)
#else
WRAP(sdl, HexEditorSdl)
#endif

HexEditor *hex_editor_create(GemuDisplayType display, const HexRegion *regions, int n_regions) {
    HexEditor *he = calloc(1, sizeof(*he));
    if (!he) return NULL;
#ifdef GEMU_GTK
    if (display == GEMU_DISPLAY_GTK) {
        HexEditorGtk *(*create)(const HexRegion *, int) = HE_FN(gtk, hex_editor_gtk_create);
        he->impl = create ? create(regions, n_regions) : NULL;
        BIND(he, gtk);
    }
#endif
#ifdef GEMU_QT6
    if (display == GEMU_DISPLAY_QT6) {
        HexEditorQt6 *(*create)(const HexRegion *, int) = HE_FN(qt6, hex_editor_qt6_create);
        he->impl = create ? create(regions, n_regions) : NULL;
        BIND(he, qt6);
    }
#endif
    if (gemu_display_is_sdl(display) || display == GEMU_DISPLAY_WIN32) {
#ifdef _WIN32
        he->impl = hex_editor_win32_create(regions, n_regions);
        BIND(he, win32);
#else
        HexEditorSdl *(*create)(const HexRegion *, int) = HE_FN(sdl, hex_editor_sdl_create);
        he->impl = create ? create(regions, n_regions) : NULL;
        BIND(he, sdl);
#endif
    }
    if (!he->impl) { free(he); return NULL; }
    return he;
}

void hex_editor_destroy(HexEditor *he) {
    if (!he) return;
    he->destroy(he->impl);
    free(he);
}

void hex_editor_show(HexEditor *he)             { if (he) he->show(he->impl); }
void hex_editor_hide(HexEditor *he)             { if (he) he->hide(he->impl); }
bool hex_editor_is_visible(const HexEditor *he) { return he && he->is_visible(he->impl); }
void hex_editor_refresh(HexEditor *he)          { if (he) he->refresh(he->impl); }
void hex_editor_set_region(HexEditor *he, int index, uint8_t *data, size_t size, bool read_only) {
    if (he) he->set_region(he->impl, index, data, size, read_only);
}
