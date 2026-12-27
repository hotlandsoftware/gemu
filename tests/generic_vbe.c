/* generic-ia64's VESA BIOS Extensions (hardware/ia64/generic_vbe.h) on the
 * legacy VGA core alone: the ROM, INT 10h calls made through the ports as
 * the ROM's stub makes them, the DISPI registers and the picture. */
#include "generic_vbe.h"
#include "vga_ibm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { LFB = 0xC4000000u };

static uint8_t ram[0x100000];
static uint8_t vram[GENERIC_VBE_VRAM_SIZE];
static VgaIbm vga;
static GenericVbe vbe;

static uint16_t in16(uint16_t port) {
    uint64_t v = 0;
    CHECK(generic_vbe_io(&vbe, false, port, 2, &v));
    return (uint16_t)v;
}

static void out16(uint16_t port, uint16_t val) {
    uint64_t v = val;
    CHECK(generic_vbe_io(&vbe, true, port, 2, &v));
}

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

/* One INT 10h call as the stub makes it: buf is the caller's memory at
 * ES:0 (64 KiB); regs in AX BX CX DX DI ES, out AX BX CX DX. */
static uint8_t es_mem[0x10000];
static void int10(uint16_t r[6]) {
    for (unsigned i = 0; i < 6; i++)
        out16((uint16_t)(0x1E0 + i * 2), r[i]);
    uint16_t src = in16(0x1E8), n = in16(0x1EC);
    for (unsigned i = 0; i < n; i++)
        out16(0x1EE, get16(es_mem + (uint16_t)(src + i * 2)));
    out16(0x1EC, 0x4547);
    uint16_t dst = in16(0x1EA), m = in16(0x1EC);
    for (unsigned i = 0; i < m; i++) {
        uint16_t w = in16(0x1EE);
        es_mem[(uint16_t)(dst + i * 2)] = (uint8_t)w;
        es_mem[(uint16_t)(dst + i * 2 + 1)] = (uint8_t)(w >> 8);
    }
    for (unsigned i = 0; i < 4; i++)
        r[i] = in16((uint16_t)(0x1E0 + i * 2));
}

static uint16_t call(uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx, uint16_t di,
                     uint16_t out[4]) {
    uint16_t r[6] = { ax, bx, cx, dx, di, 0x2000 };
    int10(r);
    if (out) memcpy(out, r, 4 * sizeof r[0]);
    return r[0];
}

static uint16_t dispi_r(unsigned i) { out16(0x1CE, (uint16_t)i); return in16(0x1CF); }
static void dispi_w(unsigned i, uint16_t v) { out16(0x1CE, (uint16_t)i); out16(0x1D0, v); }

static void test_rom(void) {
    generic_vbe_install_rom(&vbe, ram);
    const uint8_t *r = ram + 0xC0000;
    CHECK(r[0] == 0x55 && r[1] == 0xAA && r[2] == GENERIC_VBE_ROM_SIZE / 512);
    uint8_t sum = 0;
    for (unsigned i = 0; i < GENERIC_VBE_ROM_SIZE; i++) sum += r[i];
    CHECK(sum == 0);
    const uint8_t *pcir = r + get16(r + 0x18);
    CHECK(memcmp(pcir, "PCIR", 4) == 0);
    CHECK(get16(pcir + 4) == 0x1234 && get16(pcir + 6) == 0x1111 && pcir[15] == 0x03);
    CHECK(r[0x100] == 0x56 && r[0x100 + 103] == 0xCF);       /* push si ... iret */
    CHECK(get32(ram + 0x40) == 0);
    generic_vbe_install_vector(ram);
    CHECK(get32(ram + 0x40) == 0xC0000100u);
}

/* A card other than the standard VGA names itself in the ROM; an ATI card
 * also gets the Rage 128 BIOS tables its drivers read. */
static void test_rom_ati(void) {
    static uint8_t ati_ram[0x100000];
    static GenericVbe ati;
    const GenericVbeCard card = { 0x1002, 0x5046, 0x1002, 0x0008, "Rage 128 PF" };
    GenericVgaOps ops;
    generic_vbe_ibm_ops(&ops, &vga);
    generic_vbe_init(&ati, &ops, vram, LFB, &card);
    generic_vbe_install_rom(&ati, ati_ram);
    const uint8_t *r = ati_ram + 0xC0000;
    uint8_t sum = 0;
    for (unsigned i = 0; i < GENERIC_VBE_ROM_SIZE; i++) sum += r[i];
    CHECK(sum == 0);
    const uint8_t *pcir = r + get16(r + 0x18);
    CHECK(memcmp(pcir, "PCIR", 4) == 0 && get16(pcir + 4) == 0x1002 && get16(pcir + 6) == 0x5046);
    CHECK(memcmp(r + 0x74, "761295520", 10) == 0 && get16(r + 0x48) == 0x80);
    CHECK(strcmp((const char *)r + 0x1A0, "Rage 128 PF") == 0);
    /* The standard card's ROM has neither. */
    CHECK(memcmp(ram + 0xC0074, "761295520", 9) != 0);
}

static void test_info(void) {
    memcpy(es_mem + 0x100, "VBE2", 4);
    uint16_t r[4];
    CHECK(call(0x4F00, 0, 0, 0, 0x100, r) == 0x004F);
    const uint8_t *b = es_mem + 0x100;
    CHECK(memcmp(b, "VESA", 4) == 0 && get16(b + 4) == 0x0200);
    CHECK(get16(b + 18) == GENERIC_VBE_VRAM_SIZE >> 16);
    uint32_t modes = get32(b + 14);
    CHECK(modes >> 16 == 0xC000);
    const uint8_t *list = ram + 0xC0000 + (modes & 0xFFFF);
    unsigned n = 0;
    bool has_117 = false;
    while (get16(list + n * 2) != 0xFFFF) has_117 |= get16(list + n++ * 2) == 0x117;
    CHECK(n == 15 && has_117);
    const char *oem = (const char *)ram + 0xC0000 + (get32(b + 6) & 0xFFFF);
    CHECK(strncmp(oem, "GEMU", 4) == 0);
    CHECK(es_mem[0x100 + 511] == 0 && in16(0x1EC) == 256);    /* 512 bytes back */

    memset(es_mem, 0, sizeof es_mem);                         /* no "VBE2": 256 */
    CHECK(call(0x4F00, 0, 0, 0, 0x100, NULL) == 0x004F && in16(0x1EC) == 128);
}

static void test_mode_info(void) {
    CHECK(call(0x4F01, 0, 0x117, 0, 0x300, NULL) == 0x004F);
    const uint8_t *b = es_mem + 0x300;
    CHECK(get16(b) == 0x009B && b[2] == 0x07 && get16(b + 8) == 0xA000);
    CHECK(get16(b + 16) == 2048 && get16(b + 18) == 1024 && get16(b + 20) == 768);
    CHECK(b[25] == 16 && b[27] == 6);
    CHECK(b[31] == 5 && b[32] == 11 && b[33] == 6 && b[34] == 5 && b[35] == 5 && b[36] == 0);
    CHECK(get32(b + 40) == LFB);
    CHECK(call(0x4F01, 0, 0x4140, 0, 0x300, NULL) == 0x004F);  /* flag bits ignored */
    CHECK(b[25] == 32 && b[27] == 6 && b[38] == 24 && get16(b + 16) == 2560);
    CHECK(call(0x4F01, 0, 0x101, 0, 0x300, NULL) == 0x004F && b[25] == 8 && b[27] == 4);
    CHECK(call(0x4F01, 0, 0x150, 0, 0x300, NULL) == 0x014F);   /* no such mode */
}

static void test_set_mode(void) {
    uint16_t r[4];
    CHECK(call(0x4F02, 0x4117, 0, 0, 0, NULL) == 0x004F);
    CHECK(generic_vbe_enabled(&vbe));
    CHECK(dispi_r(GENERIC_DISPI_XRES) == 1024 && dispi_r(GENERIC_DISPI_YRES) == 768);
    CHECK(dispi_r(GENERIC_DISPI_BPP) == 16);
    CHECK(dispi_r(GENERIC_DISPI_ENABLE) & GENERIC_DISPI_LFB);
    CHECK(call(0x4F03, 0, 0, 0, 0, r) == 0x004F && r[1] == 0x4117);

    static uint32_t pic[GENERIC_VBE_MAX_W * GENERIC_VBE_MAX_H];
    vram[0] = 0x00; vram[1] = 0xF8;                            /* red, 5:6:5 */
    vram[2048 + 2] = 0x1F; vram[2048 + 3] = 0x00;              /* blue at (1,1) */
    unsigned w, h;
    CHECK(generic_vbe_scanout(&vbe, pic, &w, &h) && w == 1024 && h == 768);
    CHECK(pic[0] == 0xFFFF0000u && pic[1024 + 1] == 0xFF0000FFu && pic[2] == 0xFF000000u);

    /* logical scan line and display start */
    CHECK(call(0x4F06, 0x0000, 1280, 0, 0, r) == 0x004F && r[1] == 2560 && r[2] == 1280);
    CHECK(call(0x4F07, 0x0000, 0, 10, 0, NULL) == 0x004F);
    CHECK(call(0x4F07, 0x0001, 0, 0, 0, r) == 0x004F && r[3] == 10);
    CHECK(dispi_r(GENERIC_DISPI_Y_OFFSET) == 10);

    /* 32 bits a pixel; the mode starts cleared at the top of VRAM */
    CHECK(call(0x4F02, 0x4143, 0, 0, 0, NULL) == 0x004F);
    CHECK(vram[0] == 0 && vram[1] == 0);
    vram[4] = 0x56; vram[5] = 0x34; vram[6] = 0x12;
    CHECK(generic_vbe_scanout(&vbe, pic, &w, &h) && w == 1280 && h == 1024);
    CHECK(pic[1] == 0xFF123456u);

    /* 8 bits: the DAC, through 4F09 (blue, green, red, pad; 6 bits) */
    CHECK(call(0x4F02, 0x4101, 0, 0, 0, NULL) == 0x004F);
    es_mem[0x400] = 0x3F; es_mem[0x401] = 0x00; es_mem[0x402] = 0x20; es_mem[0x403] = 0;
    CHECK(call(0x4F09, 0x0000, 1, 7, 0x400, NULL) == 0x004F);
    CHECK(vga.dac[7][0] == 0x20 && vga.dac[7][1] == 0 && vga.dac[7][2] == 0x3F);
    CHECK(call(0x4F09, 0x0001, 1, 7, 0x500, NULL) == 0x004F);
    CHECK(es_mem[0x500] == 0x3F && es_mem[0x502] == 0x20);
    vram[0] = 7;
    CHECK(generic_vbe_scanout(&vbe, pic, &w, &h) && pic[0] == 0xFF8200FFu);
    CHECK(call(0x4F08, 0x0800, 0, 0, 0, r) == 0x004F && r[1] >> 8 == 6);  /* stays 6 */

    /* the 64 KiB window at A0000 */
    CHECK(call(0x4F05, 0x0000, 0, 3, 0, NULL) == 0x004F);
    CHECK(generic_vbe_window(&vbe, 0xA0010) == vram + 3 * 0x10000 + 0x10);
    CHECK(call(0x4F05, 0x0100, 0, 0, 0, r) == 0x004F && r[3] == 3);
    CHECK(generic_vbe_window(&vbe, 0xB8000) == NULL);
    CHECK(call(0x4F04, 0, 0, 0, 0, NULL) == 0x014F);           /* save state: no */
}

static void test_legacy(void) {
    uint16_t r[4];
    call(0x0003, 0, 0, 0, 0, NULL);                            /* text, VBE off */
    CHECK(!generic_vbe_enabled(&vbe) && vga_ibm_is_text_mode(&vga));
    CHECK(vga_ibm_mem_read(&vga, 0) == ' ' && vga_ibm_mem_read(&vga, 1) == 0x07);
    call(0x0F00, 0, 0, 0, 0, r);
    CHECK((r[0] & 0xFF) == 3 && r[0] >> 8 == 80);
    CHECK(call(0x4F03, 0, 0, 0, 0, r) == 0x004F && r[1] == 3);
    call(0x0E41, 0, 0, 0, 0, NULL);                            /* "A", then CR LF */
    call(0x0E0D, 0, 0, 0, 0, NULL);
    call(0x0E0A, 0, 0, 0, 0, NULL);
    CHECK(vga_ibm_mem_read(&vga, 0) == 'A');
    call(0x0300, 0, 0, 0, 0, r);
    CHECK(r[3] == 0x0100);                                     /* row 1, column 0 */
    call(0x0200, 0, 0, 0x0105, 0, NULL);                       /* row 1, column 5 */
    call(0x0942, 0x001E, 3, 0, 0, NULL);                       /* "BBB" on blue */
    CHECK(vga_ibm_mem_read(&vga, (80 + 7) * 2) == 'B' && vga_ibm_mem_read(&vga, (80 + 7) * 2 + 1) == 0x1E);
    call(0x0601, 0x0700, 0x0000, 0x184F, 0, NULL);             /* scroll up a line */
    CHECK(vga_ibm_mem_read(&vga, 7 * 2) == 'B' && vga_ibm_mem_read(&vga, 0) == ' ');
    {
        /* The screen starts at the CRTC start address (0C/0D), in cells:
         * Linux's vgacon scrolls by moving it.  A white full block three
         * rows down is the top-left cell once the start is row 3. */
        static uint8_t font[256 * 16];
        static uint32_t fb[640 * 400];
        memset(font + 0xDB * 16, 0xFF, 16);
        vga_ibm_mem_write(&vga, 3 * 80 * 2, 0xDB);
        vga_ibm_mem_write(&vga, 3 * 80 * 2 + 1, 0x0F);
        vga_ibm_render(&vga, fb, 640, 400, font);
        uint32_t at_zero = fb[0];
        vga.crtc[0x0C] = 0x00;
        vga.crtc[0x0D] = 3 * 80;
        vga_ibm_render(&vga, fb, 640, 400, font);
        CHECK(fb[0] != at_zero && fb[0] == fb[640 * 15 + 7] && fb[0] != fb[640 * 16]);
        vga.crtc[0x0D] = 0;
    }
    call(0x1A00, 0, 0, 0, 0, r);
    CHECK(r[0] == 0x001A && r[1] == 0x0008);
    call(0x1010, 0x0005, 0x0203, 0x0100, 0, NULL);             /* DAC 5 = 1,2,3 */
    CHECK(vga.dac[5][0] == 1 && vga.dac[5][1] == 2 && vga.dac[5][2] == 3);
    call(0x0012, 0, 0, 0, 0, NULL);                            /* 640x480x16 */
    CHECK(!vga_ibm_is_text_mode(&vga) && vga_ibm_mode_set(&vga));
    int w, h;
    vga_ibm_picture_size(&vga, &w, &h);
    CHECK(w == 640 && h == 480);
    call(0x4F02, 0x0003, 0, 0, 0, NULL);                       /* a VGA mode via VBE */
    CHECK(vga_ibm_is_text_mode(&vga));
}

static void test_dispi(void) {
    generic_vbe_reset(&vbe);
    CHECK(dispi_r(GENERIC_DISPI_ID) == 0xB0C5);
    CHECK(dispi_r(GENERIC_DISPI_VIDEO_MEMORY_64K) == GENERIC_VBE_VRAM_SIZE >> 16);
    dispi_w(GENERIC_DISPI_ENABLE, GENERIC_DISPI_GETCAPS);
    CHECK(dispi_r(GENERIC_DISPI_XRES) == GENERIC_VBE_MAX_W && dispi_r(GENERIC_DISPI_BPP) == 32);
    dispi_w(GENERIC_DISPI_ENABLE, 0);
    /* as the firmware sets up its console (data at 1D0h) */
    dispi_w(GENERIC_DISPI_XRES, 640); dispi_w(GENERIC_DISPI_YRES, 400);
    dispi_w(GENERIC_DISPI_BPP, 32);
    dispi_w(GENERIC_DISPI_XRES + 100, 1);                      /* no such register */
    dispi_w(GENERIC_DISPI_YRES, 5000);                         /* too tall: kept */
    dispi_w(GENERIC_DISPI_ENABLE, GENERIC_DISPI_ENABLED | GENERIC_DISPI_LFB);
    CHECK(dispi_r(GENERIC_DISPI_YRES) == 400 && dispi_r(GENERIC_DISPI_VIRT_WIDTH) == 640);
    CHECK(dispi_r(GENERIC_DISPI_VIRT_HEIGHT) == GENERIC_VBE_VRAM_SIZE / 2560);
    CHECK(generic_vbe_dispi_read(&vbe, GENERIC_DISPI_BPP) == 32);
    /* the bridge takes whole aligned words only */
    uint64_t v = 0x1234;
    CHECK(generic_vbe_io(&vbe, true, 0x1E1, 1, &v));
    CHECK(generic_vbe_io(&vbe, false, 0x1E3, 2, &v) && v == 0);
    CHECK(!generic_vbe_io(&vbe, false, 0x1F0, 2, &v));
}

int main(void) {
    vga_ibm_reset(&vga);
    GenericVgaOps ops;
    generic_vbe_ibm_ops(&ops, &vga);
    generic_vbe_init(&vbe, &ops, vram, LFB, NULL);
    test_rom();
    test_rom_ati();
    test_info();
    test_mode_info();
    test_set_mode();
    test_legacy();
    test_dispi();
    printf("generic_vbe: %u checks passed\n", checks);
    return 0;
}
