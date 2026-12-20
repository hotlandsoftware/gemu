#pragma once
#include <stdint.h>
#include <stdbool.h>

/*
 * ANTIC + GTIA - Atari 400/800 display pair, modelled as one unit.
 *
 * ANTIC is a display-list processor: a program in guest RAM (the display
 * list) tells it, row by row, which of 14 character/map modes to fetch and
 * where the screen data lives.  GTIA turns ANTIC's playfield stream into
 * colors (128-color hue/luma palette) and adds player/missile overlays.
 *
 * Scope: frame-based renderer (one full walk of the display list per
 * frame), all 14 playfield modes, narrow/standard/wide playfield widths,
 * character inversion/blank via CHACTL, and the VBI/DLI status plumbing
 * (NMIEN/NMIST/VCOUNT).  Not modelled: player/missile graphics, GTIA
 * modes (PRIOR>>6), horizontal/vertical fine scrolling, mid-frame register
 * changes (DLIs render with frame-start colors), light pen.
 *
 * References: ANTIC (C012296) and GTIA (C014805) data sheets; De Re Atari.
 */

#define ANTIC_FB_W 320
#define ANTIC_FB_H 240

#define ANTIC_LINES_NTSC        262
#define ANTIC_LINES_PAL         312
#define ANTIC_CYCLES_PER_LINE   114
#define ANTIC_FIRST_VISIBLE     8     /* framebuffer y0 == scanline 8 */
#define ANTIC_VBI_LINE          248   /* vertical blank NMI scanline */

/* NMIEN / NMIST bits */
#define ANTIC_NMI_DLI 0x80
#define ANTIC_NMI_VBI 0x40
#define ANTIC_NMI_RST 0x20   /* Reset key on the 400/800 console */

typedef uint8_t (*AnticMemRead)(uint16_t addr, void *ud);

typedef struct Antic {
    /* ANTIC registers */
    uint8_t  dmactl, chactl, hscrol, vscrol, pmbase, chbase;
    uint8_t  nmien, nmist;
    uint16_t dlist;
    int      scanline;      /* the beam: 0..lines_total-1 (antic_line_end()) */
    int      lines_total;   /* 262 NTSC / 312 PAL */
    bool     line_begun;    /* antic_line_begin() done for scanline */
    bool     wsync;         /* WSYNC written: the CPU waits for the line's end */
    bool     pal;

    /* GTIA registers */
    uint8_t colpm[4], colpf[4], colbk;
    uint8_t prior, gractl, consol_w;
    uint8_t hposp[4], hposm[4], sizep[4], sizem;
    uint8_t grafp[4], grafm;

    AnticMemRead mem;
    void        *mem_ud;

    uint8_t  pixels[ANTIC_FB_W * ANTIC_FB_H];       /* GTIA color codes */
    uint32_t pixels_argb[ANTIC_FB_W * ANTIC_FB_H];
    /* pixels only: pixels_argb isn't written (it is antic_palette_rgb[pixel]
     * wherever it's wanted).  Set by a front end that draws from pixels;
     * antic_refresh_argb() makes pixels_argb whole again. */
    bool     no_argb;
    /* Optional reads without a call: a page whose entry is set is the host
     * memory there, and mem isn't called for it.  The machine keeps it
     * true to what mem would give, for pages whose reads do nothing else. */
    const uint8_t *const *fast_rd;

    uint16_t warned_modes;  /* bitmask of modes already warned about */
} Antic;

/* 256-entry hue/luma → 0xAARRGGBB table (low luma bit significant). */
extern uint32_t antic_palette_rgb[256];

void antic_init (Antic *a, AnticMemRead mem, void *mem_ud, bool pal);
void antic_reset(Antic *a);

/* Register access; reg is the low byte of the address ($D4xx / $D0xx).
 * consol_in: CONSOL read value (console keys, active low; 0x07 = none). */
uint8_t antic_reg_read (Antic *a, uint8_t reg);
void    antic_reg_write(Antic *a, uint8_t reg, uint8_t v);
uint8_t gtia_reg_read  (Antic *a, uint8_t reg, uint8_t consol_in,
                        uint8_t trig[4]);
void    gtia_reg_write (Antic *a, uint8_t reg, uint8_t v);

/* ── The beam ───────────────────────────────────────────────────────────────
 * ANTIC keeps the beam: which line it is on, what happens as a line
 * begins (VCOUNT, the VBI), how many CPU cycles the line leaves the CPU,
 * WSYNC, and the frame's end (it paints the frame).  The machine only runs
 * the CPU for those cycles and wires the NMI:
 *
 *     AnticLine l;
 *     if (antic_line_begin(a, &l)) { line_end += l.cpu_cycles; if (l.nmi) pulse NMI; }
 *     ... the CPU runs to line_end (antic_take_wsync(): straight to it) ...
 *     if (antic_line_end(a)) a frame is done
 *
 * Today every line gives the CPU all ANTIC_CYCLES_PER_LINE cycles and the
 * picture is painted once, at the frame's end.  DMA cycle stealing and
 * display list interrupts belong in antic_line_begin(): the machine needn't
 * change for them. */
typedef struct {
    uint32_t cpu_cycles;    /* CPU cycles in this line */
    bool     nmi;           /* pulse the NMI line now (an enabled VBI) */
} AnticLine;

/* The line at scanline begins: false (and *l untouched) if it already has. */
bool antic_line_begin(Antic *a, AnticLine *l);
/* The line ends; true when it was the frame's last (the frame is painted,
 * line 0 is next). */
bool antic_line_end(Antic *a);
/* WSYNC was written since the last call. */
static inline bool antic_take_wsync(Antic *a) {
    bool w = a->wsync;
    a->wsync = false;
    return w;
}

/* The display list's character rows as screen codes (internal code, as in
 * memory) without painting: up to rows rows of cols codes, code 0 (a space)
 * where nothing is; 20-column modes take every other column.  Rows that
 * aren't character modes 2-7 are skipped.  Returns the rows filled. */
int antic_text_rows(Antic *a, uint8_t *codes, int rows, int cols);

/* Walk the display list once and paint the full frame. */
void antic_render_frame(Antic *a);
/* pixels_argb from pixels (after a load). */
void antic_refresh_argb(Antic *a);
