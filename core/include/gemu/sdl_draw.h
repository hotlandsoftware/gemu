#pragma once
/*
 * The plain "Windows 3.1" drawing GEMU's SDL tool windows (hex editor, Game
 * Genie, netplay) and the SDL menu bar share (core/src/sdl_draw.c): filled
 * and outlined rectangles, the VGA 8x16 font (vga/multi/vgafont16.c) as a
 * texture, text in it, and a push button.  Colours are 0xRRGGBB.
 */
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#define GEMU_SDL_GLYPH_W 8
#define GEMU_SDL_GLYPH_H 16

void gemu_sdl_fill(SDL_Renderer *r, int x, int y, int w, int h, uint32_t rgb);
/* rc's outline, t pixels thick, inside it. */
void gemu_sdl_frame(SDL_Renderer *r, SDL_Rect rc, uint32_t rgb, int t);

/* The font's 256 glyphs, 16 to a row, white on transparent (tinted by
 * gemu_sdl_text), for r; NULL on failure.  The caller destroys it. */
SDL_Texture *gemu_sdl_font(SDL_Renderer *r);
/* s from (x, y), each glyph `scale` times its size; at most max characters
 * (0: all of them).  Nothing without a font. */
void gemu_sdl_text(SDL_Renderer *r, SDL_Texture *font, int x, int y, const char *s,
                   int max, int scale, uint32_t rgb);

/* A push button with its label centred: the default one's border doubled,
 * the label greyed when it isn't enabled. */
void gemu_sdl_button(SDL_Renderer *r, SDL_Texture *font, SDL_Rect rc, const char *label,
                     bool dflt, bool enabled);
