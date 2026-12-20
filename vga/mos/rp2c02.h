#pragma once
#include <stdbool.h>
#include <stdint.h>

#define RP2C02_WIDTH          256
#define RP2C02_HEIGHT         240
#define RP2C02_LINES_TOTAL    262
#define RP2C02_DOTS_PER_LINE  341

/* PPUCTRL (0x2000) bits */
#define PPUCTRL_NT_SELECT  0x03u
#define PPUCTRL_VRAM_INC   0x04u
#define PPUCTRL_SPR_PT     0x08u
#define PPUCTRL_BG_PT      0x10u
#define PPUCTRL_SPR_8x16   0x20u
#define PPUCTRL_NMI_EN     0x80u

/* PPUMASK (0x2001) bits */
#define PPUMASK_GRAY       0x01u
#define PPUMASK_BG_LEFT    0x02u
#define PPUMASK_SPR_LEFT   0x04u
#define PPUMASK_SHOW_BG    0x08u
#define PPUMASK_SHOW_SPR   0x10u

/* PPUSTATUS (0x2002) bits */
#define PPUSTAT_SPR_OVF    0x20u
#define PPUSTAT_SPR0_HIT   0x40u
#define PPUSTAT_VBLANK     0x80u

/* Nametable mirroring modes */
#define RP2C02_MIRROR_HORIZONTAL  0
#define RP2C02_MIRROR_VERTICAL    1
#define RP2C02_MIRROR_SINGLE_A    2
#define RP2C02_MIRROR_SINGLE_B    3
#define RP2C02_MIRROR_4SCREEN     4

typedef struct Rp2c02 {
    uint8_t  vram[0x1000];
    uint8_t  oam[256];
    uint8_t  palette[32];

    uint16_t v;
    uint16_t t;
    uint8_t  x;
    bool     w;

    uint8_t  ppuctrl;
    uint8_t  ppumask;
    uint8_t  ppumask_pending;
    int      ppumask_delay;
    uint8_t  ppustatus;
    uint8_t  oamaddr;
    uint8_t  read_buf;
    uint8_t  open_bus;

    int      scanline;
    int      dot;
    int      lines_total;  /* lines a frame (the model's: rp2c02_init) */
    int      vblank_line;  /* the line where VBlank and NMI start */
    uint64_t frame;
    bool     odd_frame;
    bool     no_odd_skip;

    bool     nmi_pending;

    uint8_t  nt_latch;
    uint8_t  at_latch;
    uint8_t  pt_lo_latch;
    uint8_t  pt_hi_latch;
    uint16_t bg_shift_lo;
    uint16_t bg_shift_hi;
    uint16_t bg_attr_lo;
    uint16_t bg_attr_hi;
    uint8_t  at_latch_lo;
    uint8_t  at_latch_hi;

    uint8_t  oam2[32];
    /* Sprite evaluation, run dot by dot (65-256) from OAMADDR. */
    uint8_t  eval_s;        /* byte read from OAM on the last odd dot */
    uint8_t  eval_slot;     /* secondary OAM entries filled (0-8) */
    uint8_t  eval_byte;     /* 0 = next byte is a Y, 1-3 = copying an entry */
    uint8_t  eval_ovf_copy; /* bytes still to read after an overflow hit */
    bool     eval_done;     /* every entry of OAM has been looked at */
    uint8_t  n_spr;
    bool     spr0_next;
    bool     spr0_active;
    bool     spr_is_zero[8];
    uint8_t  spr_shift_lo[8];
    uint8_t  spr_shift_hi[8];
    uint8_t  spr_attr[8];
    uint8_t  spr_x[8];

    uint8_t  pixels[RP2C02_WIDTH * RP2C02_HEIGHT];
    uint32_t pixels_argb[RP2C02_WIDTH * RP2C02_HEIGHT];

    /* Optional alternate palette (e.g. a 2C04's).
     * If non-NULL, points to 64 ARGB values used instead of rp2c02_palette_rgb. */
    const uint32_t *alt_palette_rgb;
    /* pixels only: pixels_argb isn't written (it is rp2c02_rgb(ppu)[pixel &
     * 0x3F] wherever it's wanted).  Set by a front end that draws from
     * pixels; rp2c02_refresh_argb() makes pixels_argb whole again. */
    bool     no_argb;
    bool     dirty;

    uint8_t  mirror;

    uint8_t (*chr_read) (uint16_t addr, void *ud);
    void    (*chr_write)(uint16_t addr, uint8_t val, void *ud);
    void    *chr_ud;

    uint8_t (*nt_read) (uint16_t addr, void *ud);
    void    (*nt_write)(uint16_t addr, uint8_t val, void *ud);
    void    *nt_ud;

    void (*irq_scanline)(void *ud);
    void *irq_ud;

    /* The board's own handling of $0000-$3EFF (optional): when ext_read is
     * set, every access there goes to ext_read / ext_write instead of the
     * chr_* / nt_* callbacks and vram (and rp2c02_run() goes dot by dot, so
     * the board sees each one).  NULL = the usual path, at no cost. */
    uint8_t (*ext_read) (uint16_t addr, void *ud);
    void    (*ext_write)(uint16_t addr, uint8_t val, void *ud);
    void     *ext_ud;

    /* Direct reads (optional): rd_page[i] (i < 63) is host memory holding
     * the bytes chr_read / nt_read return for PPU addresses i*256 to
     * i*256+255, or NULL where they must be called.  Used only while
     * *rd_gen == rd_gen_ok - while the map the machine filled them from is
     * unchanged; otherwise the callbacks again.  rd_gen NULL: never. */
    const uint8_t  *rd_page[64];
    const uint64_t *rd_gen;
    uint64_t        rd_gen_ok;

    bool debug;
} Rp2c02;

extern const uint32_t rp2c02_palette_rgb[64];

/* The 64 ARGB colours pixels' values index (pixel & 0x3F). */
static inline const uint32_t *rp2c02_rgb(const Rp2c02 *ppu) {
    return ppu->alt_palette_rgb ? ppu->alt_palette_rgb : rp2c02_palette_rgb;
}

/* The family's timing: lines a frame, the VBlank line, and whether a
 * rendered odd frame drops a dot (only the NTSC 2C02 does). */
typedef enum {
    RP2C02_MODEL_2C02,      /* NTSC: 262 lines, VBlank at 241 */
    RP2C02_MODEL_2C07,      /* PAL: 312 lines, VBlank at 241 */
    RP2C02_MODEL_2C04,      /* the VS. System's RGB PPU: 262 lines, VBlank at 241 */
    RP2C02_MODEL_UA6538,    /* the Dendy's: 312 lines, VBlank at 291 */
} Rp2c02Model;

void    rp2c02_init(Rp2c02 *ppu, Rp2c02Model model);
/* Where a nametable address ($2000-$2FFF) lands in CIRAM (vram), with the
 * mirroring the board has set. */
uint16_t rp2c02_ciram_index(const Rp2c02 *ppu, uint16_t addr);
/* pixels_argb from pixels and the palette (after a state load). */
void     rp2c02_refresh_argb(Rp2c02 *ppu);
void    rp2c02_reset(Rp2c02 *ppu);

uint8_t rp2c02_read(Rp2c02 *ppu, uint8_t reg);
void    rp2c02_write(Rp2c02 *ppu, uint8_t reg, uint8_t val);

void    rp2c02_tick(Rp2c02 *ppu);
/* n ticks: the same as n rp2c02_tick() calls, faster - the common
 * stretches of a line run in loops of their own.  The caller takes
 * nmi_pending afterwards, so a run should end within a CPU cycle of the
 * tick rp2c02_ticks_to_event() named. */
void    rp2c02_run(Rp2c02 *ppu, uint32_t n);
/* Ticks, counting the one that does it, until the PPU could next change
 * something outside it without a register access - setting VBlank (and
 * NMI), ending the frame, or calling irq_scanline - or fewer. */
uint32_t rp2c02_ticks_to_event(const Rp2c02 *ppu);
