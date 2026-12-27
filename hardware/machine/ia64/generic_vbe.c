/* generic-ia64's VESA BIOS Extensions: see hardware/ia64/generic_vbe.h. */
#include "generic_vbe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── The ROM ─────────────────────────────────────────────────────────────── */

/* Where things are in the 2 KiB ROM at C000:0000: qemu-system-ia64's
 * layout, which leaves 48h-FFh and 2E0h-3E8h to the ATI BIOS tables. */
#define ROM_PCIR     0x020u
#define ROM_HANDLER  0x100u
#define ROM_OEM      0x180u
#define ROM_VENDOR   0x190u
#define ROM_PRODUCT  0x1A0u
#define ROM_REV      0x1C0u
#define ROM_MODES    0x1D0u
/* The ATI tables (the Rage 128's): the BIOS signature, the header that the
 * word at 48h points to, and what it points to in turn. */
#define ATI_SIGNATURE 0x074u
#define ATI_HEADER    0x080u
#define ATI_INIT      0x0E0u
#define ATI_MISC      0x0F0u
#define ATI_CRT       0x2E0u
#define ATI_PLL       0x300u
#define ATI_MEM       0x383u
#define ROM_SEG      (GENERIC_VBE_ROM_BASE >> 4)

#define BRIDGE_PORT  0x1E0u
#define BRIDGE_RUN   0x4547u      /* "GE" */

/* The INT 10h handler at C000:0100 (nasm -f bin, org 100h):
 *
 *     push si / push di / mov si,dx
 *     mov dx,1E0h / out dx,ax          ; AX
 *     mov ax,bx / mov dl,0E2h / out dx,ax   ; BX, then CX, DX (from SI), DI, ES
 *     ...
 *     mov dl,0E8h / in ax,dx / mov si,ax    ; the input's offset
 *     mov dl,0ECh / in ax,dx / mov cx,ax    ; its length in words
 *     mov dl,0EEh / jcxz run
 *  send: mov ax,[es:si] / out dx,ax / add si,2 / loop send
 *  run: mov dl,0ECh / mov ax,4547h / out dx,ax
 *     mov dl,0EAh / in ax,dx / mov di,ax    ; the output's offset
 *     mov dl,0ECh / in ax,dx / mov cx,ax    ; its length in words
 *     mov dl,0EEh / cld / jcxz done
 *  recv: in ax,dx / stosw / loop recv
 *  done: BX, CX, DX (through SI) and AX back from 1E2h, 1E4h, 1E6h, 1E0h
 *     pop di / pop si / iret
 *
 * Plain 8086 code: the HAL's emulator runs it a byte at a time. */
static const uint8_t generic_vbe_stub[] = {
    0x56, 0x57, 0x89, 0xd6, 0xba, 0xe0, 0x01, 0xef, 0x89, 0xd8, 0xb2, 0xe2,
    0xef, 0x89, 0xc8, 0xb2, 0xe4, 0xef, 0x89, 0xf0, 0xb2, 0xe6, 0xef, 0x89,
    0xf8, 0xb2, 0xe8, 0xef, 0x8c, 0xc0, 0xb2, 0xea, 0xef, 0xb2, 0xe8, 0xed,
    0x89, 0xc6, 0xb2, 0xec, 0xed, 0x89, 0xc1, 0xb2, 0xee, 0xe3, 0x09, 0x26,
    0x8b, 0x04, 0xef, 0x83, 0xc6, 0x02, 0xe2, 0xf7, 0xb2, 0xec, 0xb8, 0x47,
    0x45, 0xef, 0xb2, 0xea, 0xed, 0x89, 0xc7, 0xb2, 0xec, 0xed, 0x89, 0xc1,
    0xb2, 0xee, 0xfc, 0xe3, 0x04, 0xed, 0xab, 0xe2, 0xfc, 0xb2, 0xe2, 0xed,
    0x89, 0xc3, 0xb2, 0xe4, 0xed, 0x89, 0xc1, 0xb2, 0xe6, 0xed, 0x89, 0xc6,
    0xb2, 0xe0, 0xed, 0x89, 0xf2, 0x5f, 0x5e, 0xcf
};

/* The VESA modes: 8 bits (the DAC's palette), 16 (5:6:5) and 32 (x:8:8:8).
 * The 8- and 16-bit ones have their VBE 1.2 numbers. */
static const struct { uint16_t num, w, h; uint8_t bpp; } vbe_modes[] = {
    { 0x101,  640,  480,  8 }, { 0x103,  800,  600,  8 }, { 0x105, 1024,  768,  8 },
    { 0x107, 1280, 1024,  8 }, { 0x145, 1600, 1200,  8 },
    { 0x111,  640,  480, 16 }, { 0x114,  800,  600, 16 }, { 0x117, 1024,  768, 16 },
    { 0x11A, 1280, 1024, 16 }, { 0x146, 1600, 1200, 16 },
    { 0x140,  640,  480, 32 }, { 0x141,  800,  600, 32 }, { 0x142, 1024,  768, 32 },
    { 0x143, 1280, 1024, 32 }, { 0x144, 1600, 1200, 32 },
};
#define N_VBE_MODES (sizeof vbe_modes / sizeof vbe_modes[0])

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

static void ati_clock_range(uint8_t *pll, unsigned off, uint16_t ref, uint16_t div,
                            uint32_t min, uint32_t max) {
    put16(pll + off, ref); put16(pll + off + 2, div);
    put32(pll + off + 4, min); put32(pll + off + 8, max);
}

/* The Rage 128 BIOS tables qemu-system-ia64's ROM has (its
 * ia64_int10_install_ati_bios_info), for the card's 16 MiB. */
static void ati_tables(const GenericVbeCard *c, uint8_t *r) {
    static const uint8_t header[8] = { 0x02, 0xA0, 0x01, 0x01, 0x03, 0x01, 0x4A, 0x00 };
    static const uint8_t crt[30] = {
        0x12, 0x00, 0x80, 0x00, 0x00, 0x00, 0x63, 0x4f, 0x51, 0x8c,
        0x0c, 0x02, 0xdf, 0x01, 0xe9, 0x01, 0x82, 0x00, 0xd6, 0x09,
    };
    uint8_t *h = r + ATI_HEADER, *pll = r + ATI_PLL;
    memcpy(r + ATI_SIGNATURE, "761295520", 10);
    put16(r + 0x48, ATI_HEADER);
    memcpy(h, header, sizeof header);
    put16(h + 0x0C, ATI_INIT);
    put16(h + 0x14, ATI_MISC);
    put16(h + 0x1C, c->subsys_vendor);
    put16(h + 0x1E, c->subsys_id);
    put16(h + 0x2E, ATI_CRT);
    put16(h + 0x30, ATI_PLL);
    memcpy(r + ATI_MISC, "R128AGP SGS1UN", 15);
    memcpy(r + ATI_CRT, crt, sizeof crt);
    const unsigned mb = GENERIC_VBE_VRAM_SIZE >> 20;
    r[ATI_MEM - 3] = 3;                         /* the memory reset table's offset */
    r[ATI_MEM - 2] = 0;
    r[ATI_MEM - 1] = 0;
    r[ATI_MEM] = (uint8_t)mb;
    r[ATI_MEM + 1] = 0x25;
    r[ATI_MEM + 2] = 0;
    r[ATI_MEM + 3] = 1;
    r[ATI_MEM + 4] = 0;
    r[ATI_MEM + 5] = 0xFF;
    pll[0] = 6; pll[1] = 0x32; pll[2] = 3; pll[3] = 2;
    put16(pll + 0x04, 0x0600); put16(pll + 0x06, 0x05F8);
    put16(pll + 0x08, 12000); put16(pll + 0x0A, 12000);
    pll[0x0C] = 3; pll[0x0D] = 12;
    ati_clock_range(pll, 0x0E, 2950, 65, 12500, 40000);
    ati_clock_range(pll, 0x1A, 2950, 29, 12500, 26041);
    ati_clock_range(pll, 0x26, 2950, 29, 12500, 26041);
}

void generic_vbe_install_rom(const GenericVbe *v, uint8_t *ram) {
    const GenericVbeCard *c = &v->card;
    bool ati = c->vendor == 0x1002;
    uint8_t *r = ram + GENERIC_VBE_ROM_BASE;
    memset(r, 0, GENERIC_VBE_ROM_SIZE);
    r[0] = 0x55; r[1] = 0xAA;
    r[2] = GENERIC_VBE_ROM_SIZE / 512;
    r[3] = 0xCB;                                /* initialization: retf */
    put16(r + 0x18, ROM_PCIR);
    uint8_t *p = r + ROM_PCIR;                  /* PCI data structure */
    memcpy(p, "PCIR", 4);
    put16(p + 4, c->vendor ? c->vendor : 0x1234);
    put16(p + 6, c->vendor ? c->device : 0x1111);
    put16(p + 10, 0x18);                        /* its length */
    p[15] = 0x03;                               /* class: VGA display */
    put16(p + 16, GENERIC_VBE_ROM_SIZE / 512);
    put16(p + 18, 0x0100);                      /* code revision */
    p[21] = 0x80;                               /* last image, x86 code */
    memcpy(r + ROM_OEM, "GEMU generic-ia64 VBE", 22);
    memcpy(r + ROM_VENDOR, "GEMU", 5);
    snprintf((char *)r + ROM_PRODUCT, ROM_REV - ROM_PRODUCT, "%s",
             c->product ? c->product : "Standard VGA");
    memcpy(r + ROM_REV, "1.0", 4);
    for (unsigned i = 0; i < N_VBE_MODES; i++)
        put16(r + ROM_MODES + i * 2, vbe_modes[i].num);
    put16(r + ROM_MODES + N_VBE_MODES * 2, 0xFFFF);
    memcpy(r + ROM_HANDLER, generic_vbe_stub, sizeof generic_vbe_stub);
    if (ati) ati_tables(c, r);
    uint8_t sum = 0;
    for (unsigned i = 0; i < GENERIC_VBE_ROM_SIZE - 1; i++)
        sum += r[i];
    r[GENERIC_VBE_ROM_SIZE - 1] = (uint8_t)-sum;
}

void generic_vbe_install_vector(uint8_t *ram) {
    put16(ram + 0x10 * 4, ROM_HANDLER);
    put16(ram + 0x10 * 4 + 2, ROM_SEG);
}

/* ── DISPI ───────────────────────────────────────────────────────────────── */

static unsigned dispi_bytes_pp(unsigned bpp) { return bpp == 15 ? 2 : (bpp + 7) / 8; }

static uint32_t dispi_pitch(const GenericVbe *v) {
    return v->dispi[GENERIC_DISPI_VIRT_WIDTH] * dispi_bytes_pp(v->dispi[GENERIC_DISPI_BPP]);
}

static void dispi_update_virt_height(GenericVbe *v) {
    uint32_t pitch = dispi_pitch(v);
    uint32_t h = pitch ? GENERIC_VBE_VRAM_SIZE / pitch : 0;
    v->dispi[GENERIC_DISPI_VIRT_HEIGHT] = (uint16_t)(h > 0xFFFF ? 0xFFFF : h);
}

uint16_t generic_vbe_dispi_read(GenericVbe *v, unsigned index) {
    bool caps = v->dispi[GENERIC_DISPI_ENABLE] & GENERIC_DISPI_GETCAPS;
    switch (index) {
    case GENERIC_DISPI_XRES: return caps ? GENERIC_VBE_MAX_W : v->dispi[index];
    case GENERIC_DISPI_YRES: return caps ? GENERIC_VBE_MAX_H : v->dispi[index];
    case GENERIC_DISPI_BPP:  return caps ? 32 : v->dispi[index];
    case GENERIC_DISPI_VIDEO_MEMORY_64K: return GENERIC_VBE_VRAM_SIZE >> 16;
    default: return index < GENERIC_DISPI_NREGS ? v->dispi[index] : 0;
    }
}

void generic_vbe_dispi_write(GenericVbe *v, unsigned index, uint16_t val) {
    uint16_t *d = v->dispi;
    switch (index) {
    case GENERIC_DISPI_ID:
        if (val >= 0xB0C0 && val <= 0xB0C5) d[index] = val;
        break;
    case GENERIC_DISPI_XRES:
        if (val <= GENERIC_VBE_MAX_W) d[index] = val;
        break;
    case GENERIC_DISPI_YRES:
        if (val <= GENERIC_VBE_MAX_H) d[index] = val;
        break;
    case GENERIC_DISPI_BPP:
        if (val == 0) val = 8;
        if (val == 4 || val == 8 || val == 15 || val == 16 || val == 24 || val == 32)
            d[index] = val;
        break;
    case GENERIC_DISPI_ENABLE:
        if ((val & GENERIC_DISPI_ENABLED) && !(d[index] & GENERIC_DISPI_ENABLED)) {
            /* As the Bochs card: a new mode starts at its own width, at the
             * top of VRAM, cleared unless asked not to be. */
            d[GENERIC_DISPI_VIRT_WIDTH] = d[GENERIC_DISPI_XRES];
            d[GENERIC_DISPI_X_OFFSET] = d[GENERIC_DISPI_Y_OFFSET] = 0;
            d[GENERIC_DISPI_BANK] = 0;
            dispi_update_virt_height(v);
            if (!(val & GENERIC_DISPI_NOCLEARMEM)) {
                uint64_t n = (uint64_t)dispi_pitch(v) * d[GENERIC_DISPI_YRES];
                memset(v->vram, 0, n < GENERIC_VBE_VRAM_SIZE ? (size_t)n : GENERIC_VBE_VRAM_SIZE);
            }
        }
        d[index] = val;
        break;
    case GENERIC_DISPI_BANK:
        if (val < (GENERIC_VBE_VRAM_SIZE >> 16)) d[index] = val;
        break;
    case GENERIC_DISPI_VIRT_WIDTH:
        if (val <= 8192) {
            d[index] = val;
            dispi_update_virt_height(v);
        }
        break;
    case GENERIC_DISPI_VIRT_HEIGHT:                 /* follows the width */
        break;
    case GENERIC_DISPI_X_OFFSET:
    case GENERIC_DISPI_Y_OFFSET:
        d[index] = val;
        break;
    default:
        return;
    }
    if (index != GENERIC_DISPI_ID && index != GENERIC_DISPI_BANK && v->ops.mode_changed)
        v->ops.mode_changed(v->ops.opaque);
}

bool generic_vbe_enabled(const GenericVbe *v) {
    return v->dispi[GENERIC_DISPI_ENABLE] & GENERIC_DISPI_ENABLED;
}

uint8_t *generic_vbe_window(GenericVbe *v, uint64_t addr) {
    if (!generic_vbe_enabled(v) || addr < 0xA0000 || addr >= 0xB0000)
        return NULL;
    uint32_t off = (uint32_t)v->dispi[GENERIC_DISPI_BANK] * 0x10000u + (uint32_t)(addr - 0xA0000);
    return off < GENERIC_VBE_VRAM_SIZE ? v->vram + off : NULL;
}

/* ── The legacy BIOS ─────────────────────────────────────────────────────── */

static void vga_out8(GenericVbe *v, uint16_t port, uint8_t val) {
    v->ops.io_write(v->ops.opaque, port, val);
}

static uint8_t vga_in8(GenericVbe *v, uint16_t port) {
    return v->ops.io_read(v->ops.opaque, port);
}

/* Text mode's memory at B8000h. */
#define TEXT_OFF 0x18000u

/* The standard VGA BIOS's register sets for modes 03h and 12h. */
static void vga_program(GenericVbe *v, uint8_t misc, const uint8_t seq[5], const uint8_t crtc[25],
                        const uint8_t gc[9], const uint8_t attr[20]) {
    static const uint8_t ega[16][3] = {
        {0,0,0},{0,0,42},{0,42,0},{0,42,42},{42,0,0},{42,0,42},{42,21,0},{42,42,42},
        {21,21,21},{21,21,63},{21,63,21},{21,63,63},{63,21,21},{63,21,63},{63,63,21},{63,63,63}
    };
    vga_out8(v, 0x3C2, misc);
    for (unsigned i = 0; i < 5; i++) { vga_out8(v, 0x3C4, (uint8_t)i); vga_out8(v, 0x3C5, seq[i]); }
    vga_out8(v, 0x3D4, 0x11); vga_out8(v, 0x3D5, crtc[0x11] & 0x7F);
    for (unsigned i = 0; i < 25; i++) { vga_out8(v, 0x3D4, (uint8_t)i); vga_out8(v, 0x3D5, crtc[i]); }
    for (unsigned i = 0; i < 9; i++) { vga_out8(v, 0x3CE, (uint8_t)i); vga_out8(v, 0x3CF, gc[i]); }
    for (unsigned i = 0; i < 20; i++) {
        (void)vga_in8(v, 0x3DA);
        vga_out8(v, 0x3C0, (uint8_t)i); vga_out8(v, 0x3C0, attr[i]);
    }
    vga_out8(v, 0x3C6, 0xFF); vga_out8(v, 0x3C8, 0);
    for (unsigned i = 0; i < 16; i++)
        for (unsigned c = 0; c < 3; c++) vga_out8(v, 0x3C9, ega[i][c]);
    (void)vga_in8(v, 0x3DA);
    vga_out8(v, 0x3C0, 0x20);
}

static bool text_mode(const GenericVbe *v) {
    return !v->vbe_mode && v->ops.text_mode(v->ops.opaque);
}

static void text_put(GenericVbe *v, unsigned row, unsigned col, uint8_t ch, int attr) {
    if (row >= 25 || col >= 80) return;
    uint32_t off = (row * 80 + col) * 2;
    v->ops.mem_write(v->ops.opaque, TEXT_OFF + off, ch);
    if (attr >= 0) v->ops.mem_write(v->ops.opaque, TEXT_OFF + off + 1, (uint8_t)attr);
}

static void text_get(GenericVbe *v, unsigned row, unsigned col, uint8_t *ch, uint8_t *attr) {
    uint32_t off = (row * 80 + col) * 2;
    *ch = v->ops.mem_read(v->ops.opaque, TEXT_OFF + off);
    *attr = v->ops.mem_read(v->ops.opaque, TEXT_OFF + off + 1);
}

/* Scroll the window (r0,c0)-(r1,c1) up (n > 0) or down (n < 0); 0 clears. */
static void text_scroll(GenericVbe *v, int n, uint8_t attr, unsigned r0, unsigned c0,
                        unsigned r1, unsigned c1) {
    if (r1 > 24) r1 = 24;
    if (c1 > 79) c1 = 79;
    if (r0 > r1 || c0 > c1) return;
    int rows = (int)(r1 - r0 + 1);
    if (n == 0 || n >= rows || -n >= rows) n = rows;
    for (int i = 0; i < rows; i++) {
        unsigned dst = n > 0 ? r0 + (unsigned)i : r1 - (unsigned)i;
        int src = n > 0 ? (int)dst + n : (int)dst + n;
        for (unsigned c = c0; c <= c1; c++) {
            uint8_t ch = ' ', at = attr;
            if (src >= (int)r0 && src <= (int)r1) text_get(v, (unsigned)src, c, &ch, &at);
            text_put(v, dst, c, ch, at);
        }
    }
}

static void cursor_sync(GenericVbe *v) {
    unsigned pos = v->cursor_row * 80u + v->cursor_col;
    vga_out8(v, 0x3D4, 0x0E); vga_out8(v, 0x3D5, (uint8_t)(pos >> 8));
    vga_out8(v, 0x3D4, 0x0F); vga_out8(v, 0x3D5, (uint8_t)pos);
}

static void teletype(GenericVbe *v, uint8_t ch) {
    if (!text_mode(v)) return;
    switch (ch) {
    case 7: return;
    case 8: if (v->cursor_col) v->cursor_col--; break;
    case 10: v->cursor_row++; break;
    case 13: v->cursor_col = 0; break;
    default:
        text_put(v, v->cursor_row, v->cursor_col, ch, -1);
        if (++v->cursor_col >= 80) { v->cursor_col = 0; v->cursor_row++; }
    }
    if (v->cursor_row >= 25) {
        uint8_t c, at;
        text_get(v, 24, 79, &c, &at);
        text_scroll(v, 1, at, 0, 0, 24, 79);
        v->cursor_row = 24;
    }
    cursor_sync(v);
}

static void set_legacy_mode(GenericVbe *v, uint8_t al) {
    static const uint8_t seq3[5] = { 0x03, 0x00, 0x03, 0x00, 0x02 };
    static const uint8_t crtc3[25] = {
        0x5f,0x4f,0x50,0x82,0x55,0x81,0xbf,0x1f,0x00,0x4f,0x0d,0x0e,0x00,
        0x00,0x00,0x50,0x9c,0x0e,0x8f,0x28,0x1f,0x96,0xb9,0xa3,0xff
    };
    static const uint8_t gc3[9] = { 0,0,0,0,0,0x10,0x0e,0,0xff };
    static const uint8_t attr3[20] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,0x0c,0,0x0f,0x08 };
    static const uint8_t seq12[5] = { 0x03, 0x01, 0x0f, 0x00, 0x06 };
    static const uint8_t crtc12[25] = {
        0x5f,0x4f,0x50,0x82,0x54,0x80,0x0b,0x3e,0x00,0x40,0x00,0x00,0x00,
        0x00,0x00,0x00,0xea,0x0c,0xdf,0x28,0x00,0xe7,0x04,0xe3,0xff
    };
    static const uint8_t gc12[9] = { 0,0,0,0,0,0,0x05,0x0f,0xff };
    static const uint8_t attr12[20] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,0x01,0,0x0f,0 };
    bool keep = al & 0x80;
    uint8_t mode = al & 0x7F;
    generic_vbe_dispi_write(v, GENERIC_DISPI_ENABLE, 0);
    v->vbe_mode = 0;
    if (mode == 0x11 || mode == 0x12) {
        vga_program(v, 0xE3, seq12, crtc12, gc12, attr12);
        if (!keep)                       /* all four planes: map mask 0Fh */
            for (uint32_t i = 0; i < 0x10000; i++) v->ops.mem_write(v->ops.opaque, i, 0);
        mode = 0x12;
    } else {                             /* 03h, and text for anything else */
        vga_program(v, 0x67, seq3, crtc3, gc3, attr3);
        if (!keep)
            for (unsigned i = 0; i < 80 * 25; i++) text_put(v, i / 80, i % 80, ' ', 0x07);
        mode = 0x03;
    }
    v->mode = mode;
    v->cursor_row = v->cursor_col = 0;
    v->cursor_start = 0x0d; v->cursor_end = 0x0e;
    if (mode == 0x03) cursor_sync(v);
}

/* ── VBE ─────────────────────────────────────────────────────────────────── */

#define VBE_OK      0x004Fu
#define VBE_FAILED  0x014Fu

static int find_mode(uint16_t num) {
    for (unsigned i = 0; i < N_VBE_MODES; i++)
        if (vbe_modes[i].num == num) return (int)i;
    return -1;
}

static uint8_t *out_bytes(GenericVbe *v, unsigned bytes) {
    memset(v->out, 0, sizeof v->out);
    v->out_n = (uint16_t)((bytes + 1) / 2);
    return (uint8_t *)v->out;
}

static void vbe_info(GenericVbe *v) {
    bool vbe2 = v->in_n >= 2 && v->in[0] == 0x4256 && v->in[1] == 0x3245;   /* "VBE2" */
    uint8_t *b = out_bytes(v, vbe2 ? 512 : 256);
    memcpy(b, "VESA", 4);
    put16(b + 4, 0x0200);
    put32(b + 6, ROM_SEG << 16 | ROM_OEM);
    put32(b + 10, 0);                                 /* a 6-bit DAC */
    put32(b + 14, ROM_SEG << 16 | ROM_MODES);
    put16(b + 18, GENERIC_VBE_VRAM_SIZE >> 16);
    put16(b + 20, 0x0100);
    put32(b + 22, ROM_SEG << 16 | ROM_VENDOR);
    put32(b + 26, ROM_SEG << 16 | ROM_PRODUCT);
    put32(b + 30, ROM_SEG << 16 | ROM_REV);
    v->res[0] = VBE_OK;
}

static void vbe_mode_info(GenericVbe *v) {
    int i = find_mode(v->req[2] & 0x1FF);
    if (i < 0) { v->res[0] = VBE_FAILED; return; }
    unsigned bpp = vbe_modes[i].bpp, w = vbe_modes[i].w, h = vbe_modes[i].h;
    unsigned pitch = w * (bpp / 8);
    unsigned pages = GENERIC_VBE_VRAM_SIZE / (pitch * h) - 1;
    if (pages > 255) pages = 255;
    uint8_t *b = out_bytes(v, 256);
    put16(b + 0, 0x009B);              /* supported, color, graphics, LFB */
    b[2] = 0x07;                       /* window A: there, readable, writable */
    put16(b + 4, 64); put16(b + 6, 64);
    put16(b + 8, 0xA000);
    put16(b + 16, (uint16_t)pitch);
    put16(b + 18, (uint16_t)w); put16(b + 20, (uint16_t)h);
    b[22] = 8; b[23] = 16; b[24] = 1;
    b[25] = (uint8_t)bpp; b[26] = 1;
    b[27] = bpp == 8 ? 4 : 6;          /* packed pixel / direct color */
    b[29] = (uint8_t)pages; b[30] = 1;
    uint8_t masks[8] = { 0 };
    if (bpp == 16) { uint8_t m[8] = { 5, 11, 6, 5, 5, 0, 0, 0 }; memcpy(masks, m, 8); }
    if (bpp == 32) { uint8_t m[8] = { 8, 16, 8, 8, 8, 0, 8, 24 }; memcpy(masks, m, 8); }
    memcpy(b + 31, masks, 8);
    put32(b + 40, v->lfb_base);
    put16(b + 50, (uint16_t)pitch);    /* VBE 3.0's linear fields */
    b[52] = b[53] = (uint8_t)pages;
    memcpy(b + 54, masks, 8);
    v->res[0] = VBE_OK;
}

static void vbe_set_mode(GenericVbe *v) {
    uint16_t bx = v->req[1];
    uint16_t num = bx & 0x1FF;
    if (num < 0x100) {
        set_legacy_mode(v, (uint8_t)(num | (bx & 0x8000 ? 0x80 : 0)));
        v->res[0] = VBE_OK;
        return;
    }
    int i = find_mode(num);
    if (i < 0) { v->res[0] = VBE_FAILED; return; }
    generic_vbe_dispi_write(v, GENERIC_DISPI_ENABLE, 0);
    generic_vbe_dispi_write(v, GENERIC_DISPI_XRES, vbe_modes[i].w);
    generic_vbe_dispi_write(v, GENERIC_DISPI_YRES, vbe_modes[i].h);
    generic_vbe_dispi_write(v, GENERIC_DISPI_BPP, vbe_modes[i].bpp);
    generic_vbe_dispi_write(v, GENERIC_DISPI_ENABLE,
        GENERIC_DISPI_ENABLED | GENERIC_DISPI_LFB | (bx & 0x8000 ? GENERIC_DISPI_NOCLEARMEM : 0));
    v->vbe_mode = num | (bx & 0x4000);
    v->res[0] = VBE_OK;
}

static void vbe_call(GenericVbe *v) {
    uint16_t ax = v->req[0], bx = v->req[1], cx = v->req[2], dx = v->req[3];
    uint8_t bl = (uint8_t)bx, bh = (uint8_t)(bx >> 8);
    uint16_t *d = v->dispi;
    switch (ax & 0xFF) {
    case 0x00: vbe_info(v); break;
    case 0x01: vbe_mode_info(v); break;
    case 0x02: vbe_set_mode(v); break;
    case 0x03:
        v->res[1] = v->vbe_mode ? v->vbe_mode : v->mode;
        v->res[0] = VBE_OK;
        break;
    case 0x05:                                       /* window control */
        if (bl != 0) { v->res[0] = VBE_FAILED; break; }
        if (bh == 0) generic_vbe_dispi_write(v, GENERIC_DISPI_BANK, dx);
        else v->res[3] = d[GENERIC_DISPI_BANK];
        v->res[0] = VBE_OK;
        break;
    case 0x06: {                                     /* logical scan line */
        unsigned bpp = dispi_bytes_pp(d[GENERIC_DISPI_BPP]);
        if (bl == 0) generic_vbe_dispi_write(v, GENERIC_DISPI_VIRT_WIDTH, cx);
        else if (bl == 2) generic_vbe_dispi_write(v, GENERIC_DISPI_VIRT_WIDTH, (uint16_t)(cx / bpp));
        else if (bl == 3) {
            uint32_t maxw = 8192;
            v->res[1] = (uint16_t)(maxw * bpp > 0xFFFF ? 0xFFFF : maxw * bpp);
            v->res[2] = (uint16_t)maxw;
            v->res[0] = VBE_OK;
            break;
        } else if (bl != 1) { v->res[0] = VBE_FAILED; break; }
        v->res[1] = (uint16_t)dispi_pitch(v);
        v->res[2] = d[GENERIC_DISPI_VIRT_WIDTH];
        v->res[3] = d[GENERIC_DISPI_VIRT_HEIGHT];
        v->res[0] = VBE_OK;
        break;
    }
    case 0x07:                                       /* display start */
        if (bl == 0 || bl == 0x80) {
            generic_vbe_dispi_write(v, GENERIC_DISPI_X_OFFSET, cx);
            generic_vbe_dispi_write(v, GENERIC_DISPI_Y_OFFSET, dx);
        } else if (bl == 1) {
            v->res[1] = 0;
            v->res[2] = d[GENERIC_DISPI_X_OFFSET];
            v->res[3] = d[GENERIC_DISPI_Y_OFFSET];
        } else { v->res[0] = VBE_FAILED; break; }
        v->res[0] = VBE_OK;
        break;
    case 0x08:                                       /* DAC width: 6 bits */
        if (bl > 1) { v->res[0] = VBE_FAILED; break; }
        v->res[1] = (uint16_t)(6 << 8 | bl);
        v->res[0] = VBE_OK;
        break;
    case 0x09: {                                     /* palette data */
        unsigned first = dx, n = cx;
        if (first > 255 || n > 256 - first) { v->res[0] = VBE_FAILED; break; }
        if ((bl & 0x7F) == 0) {
            const uint8_t *in = (const uint8_t *)v->in;
            for (unsigned i = 0; i < n && i * 2 + 1 < v->in_n; i++) {
                const uint8_t rgb[3] = { in[i * 4 + 2] & 0x3F, in[i * 4 + 1] & 0x3F,
                                         in[i * 4 + 0] & 0x3F };
                v->ops.dac_set(v->ops.opaque, first + i, rgb);
            }
        } else if (bl == 1) {
            uint8_t *b = out_bytes(v, n * 4);
            for (unsigned i = 0; i < n; i++) {
                uint8_t rgb[3];
                v->ops.dac_get(v->ops.opaque, first + i, rgb);
                b[i * 4 + 2] = rgb[0];
                b[i * 4 + 1] = rgb[1];
                b[i * 4 + 0] = rgb[2];
            }
        } else { v->res[0] = VBE_FAILED; break; }
        v->res[0] = VBE_OK;
        break;
    }
    default:                    /* 04h state, 0Ah PM interface, 10h, 15h... */
        v->res[0] = VBE_FAILED;
        break;
    }
}

/* How many words of input a call reads from ES:DI or ES:DX, and where. */
static unsigned call_input(const GenericVbe *v, uint16_t *offset) {
    uint16_t ax = v->req[0];
    uint8_t ah = (uint8_t)(ax >> 8), al = (uint8_t)ax;
    *offset = v->req[4];
    if (ax == 0x4F00) return 2;                               /* "VBE2"? */
    if (ax == 0x4F09 && (v->req[1] & 0x7F) == 0) return v->req[2] * 2u;
    *offset = v->req[3];
    if (ah == 0x10 && al == 0x02) return 9;                   /* 17 bytes */
    if (ah == 0x10 && al == 0x12) return (v->req[2] * 3u + 1) / 2;
    return 0;
}

static uint16_t call_output_offset(const GenericVbe *v) {
    uint8_t ah = (uint8_t)(v->req[0] >> 8);
    return ah == 0x10 ? v->req[3] : v->req[4];                /* ES:DX or ES:DI */
}

static void bios_call(GenericVbe *v) {
    uint16_t ax = v->req[0], bx = v->req[1], cx = v->req[2], dx = v->req[3];
    uint8_t ah = (uint8_t)(ax >> 8), al = (uint8_t)ax;
    uint8_t bl = (uint8_t)bx, bh = (uint8_t)(bx >> 8);
    memcpy(v->res, v->req, sizeof v->res);
    v->out_n = 0;
    switch (ah) {
    case 0x00: set_legacy_mode(v, al); break;
    case 0x01:
        v->cursor_start = (uint8_t)(cx >> 8); v->cursor_end = (uint8_t)cx;
        vga_out8(v, 0x3D4, 0x0A); vga_out8(v, 0x3D5, v->cursor_start);
        vga_out8(v, 0x3D4, 0x0B); vga_out8(v, 0x3D5, v->cursor_end);
        break;
    case 0x02:
        v->cursor_row = (uint8_t)(dx >> 8); v->cursor_col = (uint8_t)dx;
        if (text_mode(v)) cursor_sync(v);
        break;
    case 0x03:
        v->res[3] = (uint16_t)(v->cursor_row << 8 | v->cursor_col);
        v->res[2] = (uint16_t)(v->cursor_start << 8 | v->cursor_end);
        break;
    case 0x06: case 0x07:
        if (text_mode(v))
            text_scroll(v, ah == 0x06 ? al : -(int)al, bh, cx >> 8, cx & 0xFF, dx >> 8, dx & 0xFF);
        break;
    case 0x08:
        if (text_mode(v)) {
            uint8_t ch, at;
            text_get(v, v->cursor_row, v->cursor_col, &ch, &at);
            v->res[0] = (uint16_t)(at << 8 | ch);
        }
        break;
    case 0x09: case 0x0A:
        if (text_mode(v))
            for (unsigned i = 0; i < cx; i++) {
                unsigned pos = v->cursor_row * 80u + v->cursor_col + i;
                if (pos >= 80 * 25) break;
                text_put(v, pos / 80, pos % 80, al, ah == 0x09 ? bl : -1);
            }
        break;
    case 0x0E: teletype(v, al); break;
    case 0x0F:
        v->res[0] = (uint16_t)(80 << 8 | v->mode);           /* both are 80 wide */
        v->res[1] = bx & 0x00FF;
        break;
    case 0x10: {
        const uint8_t *in = (const uint8_t *)v->in;
        switch (al) {
        case 0x00:
            (void)vga_in8(v, 0x3DA);
            vga_out8(v, 0x3C0, bl & 0x1F); vga_out8(v, 0x3C0, bh);
            vga_out8(v, 0x3C0, 0x20);
            break;
        case 0x02:
            for (unsigned i = 0; i < 17 && i < v->in_n * 2u; i++) {
                (void)vga_in8(v, 0x3DA);
                vga_out8(v, 0x3C0, (uint8_t)(i == 16 ? 0x11 : i)); vga_out8(v, 0x3C0, in[i]);
            }
            vga_out8(v, 0x3C0, 0x20);
            break;
        case 0x07:
            v->res[1] = (uint16_t)(v->ops.attr_get(v->ops.opaque, bl & 0x1F) << 8 | bl);
            break;
        case 0x10: {
            const uint8_t rgb[3] = { (uint8_t)(dx >> 8) & 0x3F, (uint8_t)(cx >> 8) & 0x3F,
                                     (uint8_t)cx & 0x3F };
            v->ops.dac_set(v->ops.opaque, bx & 0xFF, rgb);
            break;
        }
        case 0x12:
            for (unsigned i = 0; i < cx && bx + i < 256 && i * 3 + 2 < v->in_n * 2u; i++) {
                const uint8_t rgb[3] = { in[i * 3] & 0x3F, in[i * 3 + 1] & 0x3F,
                                         in[i * 3 + 2] & 0x3F };
                v->ops.dac_set(v->ops.opaque, bx + i, rgb);
            }
            break;
        case 0x15: {
            uint8_t e[3];
            v->ops.dac_get(v->ops.opaque, bx & 0xFF, e);
            v->res[3] = (uint16_t)(e[0] << 8 | (dx & 0xFF));
            v->res[2] = (uint16_t)(e[1] << 8 | e[2]);
            break;
        }
        case 0x17: {
            unsigned n = cx;
            if (bx + n > 256) n = 256 - bx;
            uint8_t *b = out_bytes(v, n * 3);
            for (unsigned i = 0; i < n; i++)
                v->ops.dac_get(v->ops.opaque, bx + i, b + i * 3);
            break;
        }
        default: break;
        }
        break;
    }
    case 0x12:
        if (bl == 0x10) v->res[1] = 0x0003, v->res[2] = 0x0009;  /* color, 256K */
        break;
    case 0x1A:
        if (al == 0x00) v->res[0] = 0x001A, v->res[1] = 0x0008;  /* VGA, color */
        break;
    case 0x4F:
        v->res[0] = VBE_FAILED;
        vbe_call(v);
        break;
    default:
        break;
    }
}

/* ── Ports ───────────────────────────────────────────────────────────────── */

bool generic_vbe_io(GenericVbe *v, bool write, uint16_t port, unsigned size, uint64_t *val) {
    if (port == 0x1CE || port == 0x1CF || port == 0x1D0) {
        if (port == 0x1CE) {
            if (write) v->index = (uint16_t)*val;
            else *val = v->index;
        } else if (write) {
            generic_vbe_dispi_write(v, v->index, (uint16_t)*val);
        } else {
            *val = generic_vbe_dispi_read(v, v->index);
        }
        return true;
    }
    if (port < BRIDGE_PORT || port >= BRIDGE_PORT + 0x10)
        return false;
    unsigned reg = (port - BRIDGE_PORT) / 2;
    if (size != 2 || (port & 1)) {
        if (!write) *val = 0;
        return true;
    }
    uint16_t w = (uint16_t)*val;
    if (write) {
        if (reg < 6) {
            v->req[reg] = w;
            if (reg == 0) { v->ran = false; v->in_n = v->out_n = v->out_pos = 0; }
        } else if (reg == 6) {
            if (w == BRIDGE_RUN && !v->ran) {
                v->ran = true;
                bios_call(v);
                if (getenv("GEMU_VBE_DEBUG"))         /* each INT 10h call */
                    fprintf(stderr, "vbe: int10 ax=%04x bx=%04x cx=%04x dx=%04x"
                            " -> ax=%04x bx=%04x cx=%04x dx=%04x, %u words in, %u out\n",
                            v->req[0], v->req[1], v->req[2], v->req[3],
                            v->res[0], v->res[1], v->res[2], v->res[3], v->in_n, v->out_n);
            }
        } else if (v->in_n < GENERIC_VBE_BUF_WORDS) {
            v->in[v->in_n++] = w;
        }
        return true;
    }
    uint16_t offset;
    switch (reg) {
    case 0: case 1: case 2: case 3:
        *val = v->ran ? v->res[reg] : v->req[reg];
        break;
    case 4:
        call_input(v, &offset);
        *val = offset;
        break;
    case 5:
        *val = call_output_offset(v);
        break;
    case 6:
        *val = v->ran ? v->out_n : call_input(v, &offset);
        break;
    default:
        *val = v->out_pos < v->out_n ? v->out[v->out_pos++] : 0;
        break;
    }
    return true;
}

/* ── Picture ─────────────────────────────────────────────────────────────── */

bool generic_vbe_scanout(const GenericVbe *v, uint32_t *out, unsigned *w, unsigned *h) {
    const uint16_t *d = v->dispi;
    unsigned bpp = d[GENERIC_DISPI_BPP];
    if (!generic_vbe_enabled(v) || bpp < 8)
        return false;
    unsigned xres = d[GENERIC_DISPI_XRES], yres = d[GENERIC_DISPI_YRES];
    if (!xres || !yres || xres > GENERIC_VBE_MAX_W || yres > GENERIC_VBE_MAX_H)
        return false;
    unsigned bypp = dispi_bytes_pp(bpp);
    uint64_t pitch = dispi_pitch(v);
    uint32_t pal[256];
    if (bpp == 8)
        for (unsigned i = 0; i < 256; i++) {
            uint8_t e[3];
            v->ops.dac_get(v->ops.opaque, i, e);
            pal[i] = 0xFF000000u | (uint32_t)(e[0] << 2 | e[0] >> 4) << 16 |
                     (uint32_t)(e[1] << 2 | e[1] >> 4) << 8 | (uint32_t)(e[2] << 2 | e[2] >> 4);
        }
    uint64_t base = (uint64_t)d[GENERIC_DISPI_Y_OFFSET] * pitch + (uint64_t)d[GENERIC_DISPI_X_OFFSET] * bypp;
    for (unsigned y = 0; y < yres; y++) {
        uint32_t *o = out + (size_t)y * xres;
        uint64_t row = base + y * pitch;
        if (row + (uint64_t)xres * bypp > GENERIC_VBE_VRAM_SIZE) {
            memset(o, 0, xres * sizeof *o);
            continue;
        }
        const uint8_t *p = v->vram + row;
        switch (bpp) {
        case 8:
            for (unsigned x = 0; x < xres; x++) o[x] = pal[p[x]];
            break;
        case 15: case 16:
            for (unsigned x = 0; x < xres; x++) {
                unsigned px = p[x * 2] | p[x * 2 + 1] << 8, r, g, b;
                if (bpp == 15) { r = px >> 10 & 31; g = (px >> 5 & 31) << 1 | (px >> 9 & 1); }
                else           { r = px >> 11 & 31; g = px >> 5 & 63; }
                b = px & 31;
                o[x] = 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
            }
            break;
        case 24:
            for (unsigned x = 0; x < xres; x++)
                o[x] = 0xFF000000u | (uint32_t)p[x * 3 + 2] << 16 | (uint32_t)p[x * 3 + 1] << 8 | p[x * 3];
            break;
        default:
            for (unsigned x = 0; x < xres; x++)
                o[x] = 0xFF000000u | (uint32_t)p[x * 4 + 2] << 16 | (uint32_t)p[x * 4 + 1] << 8 | p[x * 4];
            break;
        }
    }
    *w = xres;
    *h = yres;
    return true;
}

/* ── The standard VGA's core ─────────────────────────────────────────────── */

static uint8_t ibm_io_read(void *o, uint16_t port) { return vga_ibm_io_read(o, port); }
static void ibm_io_write(void *o, uint16_t port, uint8_t val) { vga_ibm_io_write(o, port, val); }

/* Offsets from A0000h to the core's: from its current aperture. */
static bool ibm_off(VgaIbm *vga, uint32_t off, uint32_t *at) {
    uint32_t base, size;
    vga_ibm_aperture(vga, &base, &size);
    uint32_t a = 0xA0000 + off;
    if (a < base || a - base >= size) return false;
    *at = a - base;
    return true;
}

static uint8_t ibm_mem_read(void *o, uint32_t off) {
    uint32_t at;
    return ibm_off(o, off, &at) ? vga_ibm_mem_read(o, at) : 0xFF;
}

static void ibm_mem_write(void *o, uint32_t off, uint8_t val) {
    uint32_t at;
    if (ibm_off(o, off, &at)) vga_ibm_mem_write(o, at, val);
}

static bool ibm_text_mode(void *o) { return vga_ibm_is_text_mode(o); }

static void ibm_dac_get(void *o, unsigned i, uint8_t rgb[3]) {
    memcpy(rgb, ((VgaIbm *)o)->dac[i & 0xFF], 3);
}

static void ibm_dac_set(void *o, unsigned i, const uint8_t rgb[3]) {
    memcpy(((VgaIbm *)o)->dac[i & 0xFF], rgb, 3);
}

static uint8_t ibm_attr_get(void *o, unsigned i) { return ((VgaIbm *)o)->attr[i & 0x1F]; }

void generic_vbe_ibm_ops(GenericVgaOps *ops, VgaIbm *vga) {
    *ops = (GenericVgaOps){
        .opaque = vga, .io_read = ibm_io_read, .io_write = ibm_io_write,
        .mem_read = ibm_mem_read, .mem_write = ibm_mem_write, .text_mode = ibm_text_mode,
        .dac_get = ibm_dac_get, .dac_set = ibm_dac_set, .attr_get = ibm_attr_get,
    };
}

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

void generic_vbe_init(GenericVbe *v, const GenericVgaOps *ops, uint8_t *vram,
                      uint32_t lfb_base, const GenericVbeCard *card) {
    memset(v, 0, sizeof *v);
    v->ops = *ops;
    if (card) v->card = *card;
    v->vram = vram;
    v->lfb_base = lfb_base;
    generic_vbe_reset(v);
}

void generic_vbe_reset(GenericVbe *v) {
    memset(v->dispi, 0, sizeof v->dispi);
    v->dispi[GENERIC_DISPI_ID] = 0xB0C5;
    v->dispi[GENERIC_DISPI_BPP] = 8;
    v->index = 0;
    memset(v->req, 0, sizeof v->req);
    memset(v->res, 0, sizeof v->res);
    v->ran = false;
    v->in_n = v->out_n = v->out_pos = 0;
    v->mode = 0x03;
    v->vbe_mode = 0;
    v->cursor_row = v->cursor_col = 0;
    v->cursor_start = 0x0d; v->cursor_end = 0x0e;
}
