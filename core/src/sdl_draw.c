/* sdl_draw.c - gemu/sdl_draw.h: the SDL tool windows' and menu bar's drawing. */
#include "gemu/sdl_draw.h"
#include "vgafont16.h"
#include <string.h>

#define GW GEMU_SDL_GLYPH_W
#define GH GEMU_SDL_GLYPH_H

/* a push button's colours */
#define C_TEXT  0x000000
#define C_DIM   0x808080
#define C_FACE  0xC0C0C0
#define C_LIGHT 0xFFFFFF
#define C_DARK  0x808080

void gemu_sdl_fill(SDL_Renderer *r, int x, int y, int w, int h, uint32_t rgb) {
    SDL_SetRenderDrawColor(r, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255);
    SDL_RenderFillRect(r, &(SDL_Rect){ x, y, w, h });
}

void gemu_sdl_frame(SDL_Renderer *r, SDL_Rect rc, uint32_t rgb, int t) {
    gemu_sdl_fill(r, rc.x, rc.y, rc.w, t, rgb);
    gemu_sdl_fill(r, rc.x, rc.y + rc.h - t, rc.w, t, rgb);
    gemu_sdl_fill(r, rc.x, rc.y, t, rc.h, rgb);
    gemu_sdl_fill(r, rc.x + rc.w - t, rc.y, t, rc.h, rgb);
}

SDL_Texture *gemu_sdl_font(SDL_Renderer *r) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 16 * GW, 16 * GH, 32,
                                                    SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    uint32_t *px = s->pixels;
    int pitch = s->pitch / 4;
    for (int ch = 0; ch < 256; ch++)
        for (int y = 0; y < GH; y++)
            for (int x = 0; x < GW; x++)
                px[((ch / 16) * GH + y) * pitch + (ch % 16) * GW + x] =
                    (vgafont16[ch * 16 + y] & (0x80 >> x)) ? 0xFFFFFFFFu : 0;
    SDL_Texture *font = SDL_CreateTextureFromSurface(r, s);
    SDL_FreeSurface(s);
    if (font) {
        SDL_SetTextureBlendMode(font, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(font, SDL_ScaleModeNearest);   /* crisp when scaled */
    }
    return font;
}

void gemu_sdl_text(SDL_Renderer *r, SDL_Texture *font, int x, int y, const char *s,
                   int max, int scale, uint32_t rgb) {
    if (!font) return;
    SDL_SetTextureColorMod(font, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb);
    for (int i = 0; *s && (!max || i < max); s++, i++, x += GW * scale) {
        unsigned ch = (unsigned char)*s;
        SDL_Rect src = { (int)(ch % 16) * GW, (int)(ch / 16) * GH, GW, GH };
        SDL_RenderCopy(r, font, &src, &(SDL_Rect){ x, y, GW * scale, GH * scale });
    }
}

void gemu_sdl_button(SDL_Renderer *r, SDL_Texture *font, SDL_Rect rc, const char *label,
                     bool dflt, bool enabled) {
    int b = dflt ? 2 : 1;
    gemu_sdl_fill(r, rc.x + 1, rc.y, rc.w - 2, b, C_TEXT);           /* rounded black border */
    gemu_sdl_fill(r, rc.x + 1, rc.y + rc.h - b, rc.w - 2, b, C_TEXT);
    gemu_sdl_fill(r, rc.x, rc.y + 1, b, rc.h - 2, C_TEXT);
    gemu_sdl_fill(r, rc.x + rc.w - b, rc.y + 1, b, rc.h - 2, C_TEXT);
    SDL_Rect in = { rc.x + b, rc.y + b, rc.w - 2 * b, rc.h - 2 * b };
    gemu_sdl_fill(r, in.x, in.y, in.w, in.h, C_FACE);                /* raised face */
    gemu_sdl_fill(r, in.x, in.y, in.w - 1, 2, C_LIGHT);
    gemu_sdl_fill(r, in.x, in.y, 2, in.h - 1, C_LIGHT);
    gemu_sdl_fill(r, in.x + 1, in.y + in.h - 2, in.w - 1, 2, C_DARK);
    gemu_sdl_fill(r, in.x + in.w - 2, in.y + 1, 2, in.h - 1, C_DARK);
    int tw = (int)strlen(label) * GW;
    gemu_sdl_text(r, font, rc.x + (rc.w - tw) / 2, rc.y + (rc.h - GH) / 2, label, 0, 1,
                  enabled ? C_TEXT : C_DIM);
}
