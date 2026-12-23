#include "gemu/video.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <termios.h>
#include <unistd.h>
#endif
#ifdef HAVE_SDL_IMAGE
#include <SDL2/SDL_image.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif

struct GemuVideoSdl {
    SDL_Window     *window;
    SDL_Renderer   *renderer;
    SDL_Texture    *texture;
    SDL_Texture    *scaled;     /* integer-upscaled copy for sharp-bilinear scaling */
    int             scaled_k;   /* its scale factor (0 = none yet) */
    bool            targets;    /* renderer supports render-to-texture */
    SDL_Rect        dst;        /* where the picture went in the last frame */
    int             width;
    int             height;
    int             aspect_w, aspect_h;   /* shape to show the picture at */
    int             zoom;       /* View > Zoom To Fit off: this many times; 0 = fit */
    bool            software;
#ifndef _WIN32
    bool            termios_active;
    struct termios  old_termios;
#endif
    int           (*top_margin)(int out_h);   /* space above the picture (menu bar) */
    void          (*overlay_cb)(void *ud, SDL_Renderer *r, int pixel_scale);
    void           *overlay_ud;
    /* a screen shown instead of the machine's (the monitor console), at
     * the top left, alt_k output pixels to its pixel */
    SDL_Texture    *alt;
    int             alt_w, alt_h, alt_k;
    bool            alt_on;
};

static void gemu_video_sdl_clear(GemuVideoSdl *v);

/* ReactOS and Wine run Direct3D on OpenGL (wined3d), so without a 3D
 * driver every frame goes through a software OpenGL (ReactOS also nags
 * about it on startup).  GDI is far faster there, so on those "auto" asks
 * OpenGL who renders and takes the software renderer unless that's a real
 * GPU.  Real Windows doesn't need this: its Direct3D doesn't sit on
 * OpenGL, and many of its drivers ship no OpenGL at all.  Returns the
 * system's name, or NULL on anything else. */
static const char *video_sdl_d3d_on_gl(void) {
#ifdef _WIN32
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (ntdll && GetProcAddress(ntdll, "wine_get_version")) return "Wine";
    HKEY key;
    char name[64] = "";
    DWORD len = sizeof(name) - 1, type = 0;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                      0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return NULL;
    bool ros = RegQueryValueExA(key, "ProductName", NULL, &type, (BYTE *)name, &len) == ERROR_SUCCESS &&
               type == REG_SZ && strstr(name, "ReactOS") != NULL;
    RegCloseKey(key);
    return ros ? "ReactOS" : NULL;
#else
    return NULL;
#endif
}

/* Fills `gl` with the OpenGL renderer's name ("" if there's no OpenGL at
 * all) and says whether it's a software one. */
static bool video_sdl_gl_is_software(char *gl, size_t len) {
    gl[0] = 0;
#ifndef _WIN32
    (void)len;
    return false;   /* only asked on ReactOS and Wine */
#else
    SDL_Window *w = SDL_CreateWindow("", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!w) return true;
    SDL_GLContext ctx = SDL_GL_CreateContext(w);
    if (ctx) {
        typedef const unsigned char *(APIENTRY *GetStringFn)(unsigned int);
        GetStringFn get = (GetStringFn)SDL_GL_GetProcAddress("glGetString");
        const unsigned char *r = get ? get(0x1F01 /* GL_RENDERER */) : NULL;
        if (r) snprintf(gl, len, "%s", (const char *)r);
        SDL_GL_DeleteContext(ctx);
    }
    SDL_DestroyWindow(w);
    static const char *const soft[] = { "GDI Generic", "llvmpipe", "softpipe", "Software Rasterizer", "swrast" };
    if (!gl[0]) return true;
    for (size_t i = 0; i < sizeof(soft) / sizeof(*soft); i++)
        if (strstr(gl, soft[i])) return true;
    return false;
#endif
}

static bool video_sdl_is_kmsdrm(void) {
    const char *driver = SDL_GetCurrentVideoDriver();
    return driver && strcmp(driver, "KMSDRM") == 0;
}

static void video_sdl_mute_console_echo(GemuVideoSdl *v) {
#ifndef _WIN32
    if (!v || !isatty(STDIN_FILENO)) return;
    struct termios tio;
    if (tcgetattr(STDIN_FILENO, &v->old_termios) != 0) return;
    tio = v->old_termios;
    tio.c_lflag &= (tcflag_t)~ECHO;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &tio) == 0)
        v->termios_active = true;
#else
    (void)v;
#endif
}

static void video_sdl_restore_console(GemuVideoSdl *v) {
#ifndef _WIN32
    if (v && v->termios_active)
        tcsetattr(STDIN_FILENO, TCSANOW, &v->old_termios);
#else
    (void)v;
#endif
}

static void video_sdl_free(GemuVideoSdl *v) {
    if (!v) return;
    video_sdl_restore_console(v);
    if (v->scaled)   SDL_DestroyTexture(v->scaled);
    if (v->texture)  SDL_DestroyTexture(v->texture);
    if (v->alt)      SDL_DestroyTexture(v->alt);
    if (v->renderer) SDL_DestroyRenderer(v->renderer);
    if (v->window)   SDL_DestroyWindow(v->window);
    free(v);
}

GemuVideoSdl *gemu_video_sdl_create(const GemuVideoSdlSpec *spec) {
    if (!spec || spec->width <= 0 || spec->height <= 0) return NULL;
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0) return NULL;

    GemuVideoSdl *v = calloc(1, sizeof(*v));
    if (!v) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return NULL;
    }

    v->width    = spec->width;
    v->height   = spec->height;
    v->aspect_w = spec->aspect_w > 0 && spec->aspect_h > 0 ? spec->aspect_w : spec->width;
    v->aspect_h = spec->aspect_w > 0 && spec->aspect_h > 0 ? spec->aspect_h : spec->height;

    /* Every window can be resized freely by dragging its edges; the picture
     * is scaled to fit, keeping its aspect ratio (see present_argb()). */
    int ww = spec->window_width  > 0 ? spec->window_width  : spec->width;
    int wh = spec->window_height > 0 ? spec->window_height : spec->height;
    Uint32 win_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
    bool kmsdrm = video_sdl_is_kmsdrm();
    int window_pos = kmsdrm ? SDL_WINDOWPOS_CENTERED_DISPLAY(0)
                            : SDL_WINDOWPOS_CENTERED;
    v->window = SDL_CreateWindow(
        spec->title ? spec->title : "GEMU",
        window_pos, window_pos,
        ww, wh, win_flags);
    if (!v->window) goto fail;
    SDL_SetWindowMinimumSize(v->window, v->width < 160 ? v->width : 160,
                                        v->height < 100 ? v->height : 100);
    if (kmsdrm) {
        video_sdl_mute_console_echo(v);
        SDL_RaiseWindow(v->window);
        SDL_SetWindowGrab(v->window, SDL_TRUE);
#if SDL_VERSION_ATLEAST(2, 0, 16)
        SDL_SetWindowKeyboardGrab(v->window, SDL_TRUE);
#endif
#if SDL_VERSION_ATLEAST(2, 0, 5)
        SDL_SetWindowInputFocus(v->window);
#endif
    }

#ifdef HAVE_SDL_IMAGE
    /* Best-effort: gemu.png lives at the repo root, same as every other
     * relative path this project uses (ROMs, gemu.ini via $HOME aside).
     * Missing/unreadable icon is not fatal - just falls back to the
     * platform default window icon. */
    SDL_Surface *icon = IMG_Load("gemu.png");
    if (icon) {
        SDL_SetWindowIcon(v->window, icon);
        SDL_FreeSurface(icon);
    }
#endif

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");

    char gl[128] = "";
    const char *d3d_on_gl = spec->renderer == GEMU_RENDERER_AUTO ? video_sdl_d3d_on_gl() : NULL;
    bool force_sw = spec->renderer == GEMU_RENDERER_SOFTWARE ||
                    (d3d_on_gl && video_sdl_gl_is_software(gl, sizeof(gl)));
    if (force_sw)
        v->renderer = SDL_CreateRenderer(v->window, -1, SDL_RENDERER_SOFTWARE);
    else
        v->renderer = SDL_CreateRenderer(v->window, -1, SDL_RENDERER_ACCELERATED);
    if (!v->renderer && spec->renderer == GEMU_RENDERER_AUTO)
        v->renderer = SDL_CreateRenderer(v->window, -1, SDL_RENDERER_SOFTWARE);
    if (!v->renderer) goto fail;

    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(v->renderer, &info) == 0) {
        v->software = (info.flags & SDL_RENDERER_SOFTWARE) != 0;
        if (v->software) {
            const char *who = spec->log_prefix ? spec->log_prefix : "gemu";
            if (spec->renderer == GEMU_RENDERER_SOFTWARE)
                fprintf(stderr, "%s: using SDL software renderer (forced)\n", who);
            else if (force_sw)
                fprintf(stderr, "%s: using SDL software renderer (%s without 3D acceleration, OpenGL: %s)\n",
                        who, d3d_on_gl, gl[0] ? gl : "none");
            else
                fprintf(stderr, "%s: using SDL software renderer (auto-detected: %s)\n",
                        who, info.name ? info.name : "unknown");
            /* Tool windows opened after this (Game Genie, hex editor,
             * netplay...) ask for SDL's default renderer: make that the
             * software one too, so they don't bring up Direct3D/OpenGL. */
            SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
        }
    }

    v->targets = SDL_RenderTargetSupported(v->renderer);

    v->texture = SDL_CreateTexture(v->renderer, SDL_PIXELFORMAT_ARGB8888,
                                   SDL_TEXTUREACCESS_STREAMING,
                                   v->width, v->height);
    if (!v->texture) goto fail;

    gemu_video_sdl_clear(v);
    return v;

fail:
    video_sdl_free(v);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return NULL;
}

void gemu_video_sdl_destroy(GemuVideoSdl *v) {
    video_sdl_free(v);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

/* Largest rectangle with the display's aspect ratio (the framebuffer's,
 * unless the machine asked for another) that fits the window's output,
 * centered (letterboxed or pillarboxed). */
static SDL_Rect fit_rect(const GemuVideoSdl *v, int ow, int oh) {
    SDL_Rect r;
    int want = 0;
    if (v->zoom > 0) {
        /* zoom is in window units; the output can have more (HiDPI) */
        int ww = 0, wh = 0, fw = ow, fh = oh;
        SDL_GetWindowSize(v->window, &ww, &wh);
        SDL_GetRendererOutputSize(v->renderer, &fw, &fh);
        want = v->width * v->zoom;
        if (ww > 0) want = (int)((long long)want * fw / ww);
    }
    gemu_zoom_rect(ow, oh, v->aspect_w, v->aspect_h, want, &r.x, &r.y, &r.w, &r.h);
    return r;
}

void gemu_video_sdl_set_zoom(GemuVideoSdl *v, int zoom) {
    if (!v) return;
    v->zoom = zoom > 0 ? zoom : 0;
    gemu_video_sdl_redraw(v);
}

static void set_scale_mode(SDL_Texture *t, bool linear) {
#if SDL_VERSION_ATLEAST(2, 0, 12)
    SDL_SetTextureScaleMode(t, linear ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
#else
    (void)t; (void)linear;
#endif
}

/* Draw the frame texture into dst.  Exact integer multiples are drawn with
 * nearest-neighbour scaling.  Anything else uses "sharp bilinear": scale up
 * by the next integer factor with nearest-neighbour, then filter that down
 * to dst - pixels stay crisp, without the uneven rows and columns that
 * plain nearest-neighbour gives at fractional sizes. */
static void draw_scaled(GemuVideoSdl *v, const SDL_Rect *dst) {
    bool exact = dst->w % v->width == 0 && dst->h % v->height == 0 &&
                 dst->w / v->width == dst->h / v->height;
    int kx = (dst->w + v->width - 1) / v->width, ky = (dst->h + v->height - 1) / v->height;
    int k = kx > ky ? kx : ky;
    if (exact || !v->targets || k < 1 || k > 16) {
        set_scale_mode(v->texture, !exact);
        SDL_RenderCopy(v->renderer, v->texture, NULL, dst);
        return;
    }
    if (k == 1) {                           /* shrinking: filter directly */
        set_scale_mode(v->texture, true);
        SDL_RenderCopy(v->renderer, v->texture, NULL, dst);
        return;
    }
    if (v->scaled_k != k) {
        if (v->scaled) SDL_DestroyTexture(v->scaled);
        v->scaled = SDL_CreateTexture(v->renderer, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_TARGET,
                                      v->width * k, v->height * k);
        v->scaled_k = v->scaled ? k : 0;
        if (!v->scaled) { v->targets = false; draw_scaled(v, dst); return; }
        set_scale_mode(v->scaled, true);
    }
    set_scale_mode(v->texture, false);
    SDL_SetRenderTarget(v->renderer, v->scaled);
    SDL_RenderCopy(v->renderer, v->texture, NULL, NULL);
    SDL_SetRenderTarget(v->renderer, NULL);
    SDL_RenderCopy(v->renderer, v->scaled, NULL, dst);
}

void gemu_video_sdl_present_argb(GemuVideoSdl *v, const uint32_t *pixels,
                                 int w, int h) {
    if (!v || !pixels || w != v->width || h != v->height) return;
    SDL_UpdateTexture(v->texture, NULL, pixels, w * (int)sizeof(uint32_t));
    gemu_video_sdl_redraw(v);
}

/* A frame of palette indices (pixel i is pal[px[i] & mask]), converted
 * straight into the texture. */
void gemu_video_sdl_present_indexed(GemuVideoSdl *v, const uint8_t *px, const uint32_t *pal,
                                    unsigned mask, int w, int h) {
    if (!v || !px || !pal || w != v->width || h != v->height) return;
    void *tex;
    int pitch;
    if (SDL_LockTexture(v->texture, NULL, &tex, &pitch) != 0) return;
    uint8_t m = (uint8_t)mask;
    for (int y = 0; y < h; y++) {
        uint32_t *o = (uint32_t *)((uint8_t *)tex + (size_t)y * (size_t)pitch);
        const uint8_t *in = px + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) o[x] = pal[in[x] & m];
    }
    SDL_UnlockTexture(v->texture);
    gemu_video_sdl_redraw(v);
}

/* Draw the last frame again (window resized, menus changed, VM paused). */
void gemu_video_sdl_redraw(GemuVideoSdl *v) {
    if (!v) return;
    SDL_SetRenderDrawColor(v->renderer, 0, 0, 0, 255);
    SDL_RenderClear(v->renderer);
    int ow = v->width, oh = v->height;
    SDL_GetRendererOutputSize(v->renderer, &ow, &oh);
    int top = v->top_margin ? v->top_margin(oh) : 0;
    if (top > oh - 1) top = oh - 1;
    v->dst = fit_rect(v, ow, oh - top);
    v->dst.y += top;
    if (v->alt_on && v->alt) {
        SDL_Rect a = { 0, top, v->alt_w * v->alt_k, v->alt_h * v->alt_k };
        set_scale_mode(v->alt, false);
        SDL_RenderCopy(v->renderer, v->alt, NULL, &a);
    } else {
        draw_scaled(v, &v->dst);
    }
    if (v->overlay_cb) {
        /* Draw overlay at native window pixels, not logical (fb) pixels.
         * Compute integer scale so the menu can size fonts/boxes proportionally. */
        int scale = v->dst.w / v->width;
        if (scale < 1) scale = 1;
        /* Cap independent of the emulated framebuffer's pixel scale - low-res
         * cores (e.g. CHIP-8 at scale 10) would otherwise blow the menu font
         * up to the point of being unreadable/comically oversized. */
        if (scale > 4) scale = 4;
        v->overlay_cb(v->overlay_ud, v->renderer, scale);
    }
    SDL_RenderPresent(v->renderer);
}

static void gemu_video_sdl_clear(GemuVideoSdl *v) {
    if (!v) return;
    SDL_SetRenderDrawColor(v->renderer, 0, 0, 0, 255);
    SDL_RenderClear(v->renderer);
    SDL_RenderPresent(v->renderer);
}


void gemu_video_sdl_mouse_logical(GemuVideoSdl *v, int *x, int *y) {
    if (!v || v->dst.w <= 0 || v->dst.h <= 0) { if (x) *x = -1; if (y) *y = -1; return; }
    int wx, wy, winw, winh, ow, oh;
    SDL_GetMouseState(&wx, &wy);
    SDL_GetWindowSize(v->window, &winw, &winh);
    SDL_GetRendererOutputSize(v->renderer, &ow, &oh);
    /* window coordinates -> output pixels (differ on HiDPI) -> framebuffer */
    double px = winw > 0 ? (double)wx * ow / winw : wx;
    double py = winh > 0 ? (double)wy * oh / winh : wy;
    if (x) *x = (int)((px - v->dst.x) * v->width  / v->dst.w);
    if (y) *y = (int)((py - v->dst.y) * v->height / v->dst.h);
}

void gemu_video_sdl_set_overlay(GemuVideoSdl *v,
                                void (*cb)(void *ud, SDL_Renderer *r, int pixel_scale),
                                void *ud) {
    if (!v) return;
    v->overlay_cb = cb;
    v->overlay_ud = ud;
}

void gemu_video_sdl_show_alt(GemuVideoSdl *v, const uint32_t *argb, int w, int h, int k) {
    if (!v) return;
    if (!argb || w <= 0 || h <= 0) {
        v->alt_on = false;
        gemu_video_sdl_redraw(v);
        return;
    }
    if (!v->alt || w != v->alt_w || h != v->alt_h) {
        if (v->alt) SDL_DestroyTexture(v->alt);
        v->alt = SDL_CreateTexture(v->renderer, SDL_PIXELFORMAT_ARGB8888,
                                   SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!v->alt) { v->alt_on = false; return; }
        v->alt_w = w;
        v->alt_h = h;
    }
    SDL_UpdateTexture(v->alt, NULL, argb, w * (int)sizeof(uint32_t));
    v->alt_k = k > 0 ? k : 1;
    v->alt_on = true;
    gemu_video_sdl_redraw(v);
}

void gemu_video_sdl_set_top_margin(GemuVideoSdl *v, int (*fn)(int out_h)) {
    if (v) v->top_margin = fn;
}

SDL_Renderer *gemu_video_sdl_get_renderer(const GemuVideoSdl *v) {
    return v ? v->renderer : NULL;
}

int gemu_video_sdl_width(const GemuVideoSdl *v)  { return v ? v->width : 0; }

/* Displayed picture height for a picture width, honouring the aspect. */
int gemu_video_sdl_shown_height(const GemuVideoSdl *v, int w) {
    return v ? (int)((long)w * v->aspect_h / v->aspect_w) : 0;
}

bool gemu_video_sdl_set_geometry(GemuVideoSdl *v, int w, int h, int aspect_w, int aspect_h) {
    if (!v || w <= 0 || h <= 0) return false;
    int aw = aspect_w > 0 && aspect_h > 0 ? aspect_w : w;
    int ah = aspect_w > 0 && aspect_h > 0 ? aspect_h : h;
    if (w == v->width && h == v->height && aw == v->aspect_w && ah == v->aspect_h)
        return true;
    SDL_Texture *t = SDL_CreateTexture(v->renderer, SDL_PIXELFORMAT_ARGB8888,
                                       SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!t) return false;
    SDL_DestroyTexture(v->texture);
    v->texture = t;
    if (v->scaled) { SDL_DestroyTexture(v->scaled); v->scaled = NULL; }
    v->scaled_k = 0;
    v->width = w;
    v->height = h;
    v->aspect_w = aw;
    v->aspect_h = ah;
    SDL_SetWindowMinimumSize(v->window, w < 160 ? w : 160, h < 100 ? h : 100);
    return true;
}

SDL_Window *gemu_video_sdl_get_window(const GemuVideoSdl *v) {
    return v ? v->window : NULL;
}
