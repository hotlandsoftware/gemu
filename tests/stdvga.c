/* Standalone standard VGA (Bochs VBE) card on the VGA core: no CPU, machine,
 * ROM file or host UI is linked. */
#include "stdvga.h"
#include "bus/pci.h"
#include "vga.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { FB_BASE = 0xE0000000u, MMIO_BASE = 0xE1000000u, ROM_BASE = 0xE2000000u };

static uint64_t ticks;
static uint64_t clock_fn(void *opaque) { (void)opaque; return ticks; }

static uint8_t vram[STDVGA_VRAM_SIZE];
static uint8_t rom[0x9000];
static Vga vga;
static StdVga card;
static const PciFunctionOps *ops = &stdvga_pci_ops;

static void setup(void) {
    static const StdVgaWiring w = { .max_w = 2048, .max_h = 1536, .clock = clock_fn,
                                    .clock_hz = 6000000 };
    memset(vram, 0, sizeof vram);
    vga_init(&vga, vram, sizeof vram);
    stdvga_init(&card, &vga, &w);
    for (unsigned i = 0; i < sizeof rom; i++) rom[i] = (uint8_t)(i * 7);
    rom[0] = 0x55; rom[1] = 0xAA;
    stdvga_set_rom(&card, rom, sizeof rom);
}

static uint32_t cfg_r(unsigned reg, unsigned len) { return ops->cfg_read(&card, reg, len); }
static void cfg_w(unsigned reg, unsigned len, uint32_t v) { ops->cfg_write(&card, reg, len, v); }
static uint64_t io_r(uint16_t port, unsigned len) {
    uint64_t v = 0;
    CHECK(ops->io_access(&card, false, port, len, &v));
    return v;
}
static void io_w(uint16_t port, unsigned len, uint64_t v) {
    CHECK(ops->io_access(&card, true, port, len, &v));
}
static uint64_t mem_r(uint64_t a, unsigned len) {
    uint64_t v = 0;
    CHECK(ops->mem_access(&card, false, a, len, &v));
    return v;
}
static void mem_w(uint64_t a, unsigned len, uint64_t v) {
    CHECK(ops->mem_access(&card, true, a, len, &v));
}

/* The firmware's way in: size the BARs, place them, enable decode. */
static void place(void) {
    cfg_w(0x10, 4, FB_BASE);
    cfg_w(0x18, 4, MMIO_BASE);
    cfg_w(0x30, 4, ROM_BASE);
    cfg_w(0x04, 2, 0x0007);
}

/* A VBE register as SeaVGABIOS writes it: a word at 1CEh, then a word at
 * 1CFh, which the bus splits into bytes at 1CFh and 1D0h. */
static void vbe_split(unsigned idx, uint16_t v) {
    io_w(0x1CE, 2, idx);
    io_w(0x1CF, 1, v & 0xFF);
    io_w(0x1D0, 1, v >> 8);
}
static uint16_t vbe_get(unsigned idx) {
    io_w(0x1CE, 2, idx);
    return (uint16_t)(io_r(0x1CF, 1) | io_r(0x1D0, 1) << 8);
}

static void test_config(void) {
    setup();
    CHECK(cfg_r(0x00, 4) == 0x11111234u);
    CHECK(cfg_r(0x08, 4) >> 8 == 0x030000u);      /* VGA-compatible display */
    cfg_w(0x10, 4, 0xFFFFFFFFu);
    CHECK(cfg_r(0x10, 4) == (uint32_t)(-(int32_t)STDVGA_VRAM_SIZE | 0x8));
    cfg_w(0x14, 4, 0xFFFFFFFFu);
    CHECK(cfg_r(0x14, 4) == 0);
    cfg_w(0x18, 4, 0xFFFFFFFFu);
    CHECK(cfg_r(0x18, 4) == (uint32_t)-(int32_t)STDVGA_MMIO_BAR_SIZE);
    cfg_w(0x30, 4, 0xFFFFFFFEu);
    CHECK(cfg_r(0x30, 4) == (uint32_t)-(int32_t)STDVGA_ROM_BAR_SIZE);
    /* No decode until COMMAND says so. */
    uint64_t v;
    CHECK(!ops->io_access(&card, false, 0x3CC, 1, &v));
    CHECK(!ops->mem_access(&card, false, 0xA0000, 1, &v));
}

static void test_rom(void) {
    setup();
    cfg_w(0x30, 4, ROM_BASE);
    cfg_w(0x04, 2, 0x0002);
    CHECK(!ops->mem_claims(&card, ROM_BASE));
    /* The i2000 firmware enables the ROM with a byte write. */
    cfg_w(0x30, 1, 0x01);
    CHECK(cfg_r(0x30, 4) == (ROM_BASE | 1u));
    CHECK(ops->mem_claims(&card, ROM_BASE));
    CHECK(mem_r(ROM_BASE, 2) == 0xAA55);
    CHECK(mem_r(ROM_BASE + 0x123, 1) == (uint8_t)(0x123 * 7));
    CHECK(mem_r(ROM_BASE + sizeof rom, 1) == 0xFF);    /* past the image */
    mem_w(ROM_BASE, 1, 0);                             /* read-only */
    CHECK(mem_r(ROM_BASE, 1) == 0x55);
}

static void test_vbe_regs(void) {
    setup();
    place();
    CHECK(vbe_get(0) == 0xB0C5);
    vbe_split(0, 0xB0C0);
    CHECK(vbe_get(0) == 0xB0C0);
    vbe_split(0, 0x1234);                 /* not an ID: ignored */
    CHECK(vbe_get(0) == 0xB0C0);
    vbe_split(1, 640);
    vbe_split(2, 480);
    vbe_split(3, 32);
    CHECK(vbe_get(1) == 640 && vbe_get(2) == 480 && vbe_get(3) == 32);
    io_w(0x1CE, 2, 1);                     /* a whole word at 1D0h */
    io_w(0x1D0, 2, 800);
    CHECK(vbe_get(1) == 800);
    CHECK(vbe_get(10) == STDVGA_VRAM_SIZE / 0x10000);
    vbe_split(4, STDVGA_VBE_GETCAPS);
    CHECK(vbe_get(1) == 2048 && vbe_get(2) == 1536 && vbe_get(3) == 32);
    vbe_split(4, 0);
    /* The same registers through BAR2, a word each from 500h. */
    CHECK(mem_r(MMIO_BASE + 0x502, 2) == 800);
    mem_w(MMIO_BASE + 0x502, 2, 1024);
    CHECK(vbe_get(1) == 1024);
    CHECK(mem_r(MMIO_BASE + 0x600, 4) == 8);
    /* ...and the VGA ports from 400h: Misc Output read at 3CCh. */
    io_w(0x3C2, 1, 0x67);
    CHECK(mem_r(MMIO_BASE + 0x40C, 1) == 0x67);
}

static void test_lfb_32(void) {
    setup();
    place();
    memset(vram, 0xEE, 64);
    vbe_split(1, 64);
    vbe_split(2, 16);
    vbe_split(3, 32);
    vbe_split(4, STDVGA_VBE_ENABLED | STDVGA_VBE_LFB);
    CHECK(vram[0] == 0);                   /* enabling clears VRAM */
    CHECK(vbe_get(6) == 64);               /* virtual width follows */
    mem_w(FB_BASE + (3 * 64 + 5) * 4, 4, 0x00123456);
    static uint32_t fb[64 * 16];
    uint32_t w = 0, h = 0;
    CHECK(stdvga_scanout(&card, fb, 64, 16, &w, &h));
    CHECK(w == 64 && h == 16);
    CHECK(fb[3 * 64 + 5] == 0xFF123456u);
    CHECK(fb[0] == 0xFF000000u);
    /* Panning: Y offset 3 brings row 3 to the top. */
    vbe_split(9, 3);
    CHECK(stdvga_scanout(&card, fb, 64, 16, &w, &h));
    CHECK(fb[5] == 0xFF123456u);
    /* Off again: the VGA core's picture is the caller's. */
    vbe_split(4, 0);
    CHECK(!stdvga_scanout(&card, fb, 64, 16, &w, &h));
}

static void test_16_and_8(void) {
    setup();
    place();
    vbe_split(1, 16);
    vbe_split(2, 2);
    vbe_split(3, 16);
    vbe_split(4, STDVGA_VBE_ENABLED | STDVGA_VBE_LFB);
    mem_w(FB_BASE, 2, 0xF800);             /* pure red in 5:6:5 */
    mem_w(FB_BASE + 2, 2, 0x07E0);         /* pure green */
    static uint32_t fb[16 * 2];
    uint32_t w, h;
    CHECK(stdvga_scanout(&card, fb, 16, 2, &w, &h));
    CHECK(fb[0] == 0xFFFF0000u && fb[1] == 0xFF00FF00u);

    /* 8 bits a pixel through the DAC, at 6 bits, then at VBE's 8. */
    vbe_split(4, 0);
    vbe_split(3, 8);
    vbe_split(4, STDVGA_VBE_ENABLED | STDVGA_VBE_LFB);
    io_w(0x3C8, 1, 7);
    io_w(0x3C9, 1, 0x3F);
    io_w(0x3C9, 1, 0x00);
    io_w(0x3C9, 1, 0x20);
    mem_w(FB_BASE, 1, 7);
    CHECK(stdvga_scanout(&card, fb, 16, 2, &w, &h));
    CHECK(fb[0] == 0xFFFF0082u);
    vbe_split(4, STDVGA_VBE_ENABLED | STDVGA_VBE_LFB | STDVGA_VBE_8BIT_DAC |
                 STDVGA_VBE_NOCLEARMEM);
    io_w(0x3C8, 1, 7);
    io_w(0x3C9, 1, 0x81);
    io_w(0x3C9, 1, 0x42);
    io_w(0x3C9, 1, 0x03);
    CHECK(stdvga_scanout(&card, fb, 16, 2, &w, &h));
    CHECK(fb[0] == 0xFF814203u);
    io_w(0x3C7, 1, 7);
    CHECK(io_r(0x3C9, 1) == 0x81 && io_r(0x3C9, 1) == 0x42 && io_r(0x3C9, 1) == 0x03);
}

static void test_banked_window(void) {
    setup();
    place();
    vbe_split(1, 640);
    vbe_split(2, 480);
    vbe_split(3, 8);
    vbe_split(4, STDVGA_VBE_ENABLED);
    vbe_split(5, 2);
    mem_w(0xA0010, 4, 0xCAFEF00Du);
    CHECK(vram[0x20010] == 0x0D && vram[0x20013] == 0xCA);
    CHECK(mem_r(0xA0010, 4) == 0xCAFEF00Du);
    CHECK(mem_r(0xB0000, 1) == 0xFF);      /* the bank is 64 KiB */
    /* With VBE off the window is the planes'. */
    vbe_split(4, 0);
    io_w(0x3C4, 2, 0x0F02);                /* map mask: all planes */
    io_w(0x3CE, 2, 0xFF08);                /* bit mask: every bit */
    mem_w(0xA0000, 1, 0x5A);
    CHECK(vga.plane[0][0] == 0x5A && vram[0] != 0x5A);
}

static void test_retrace(void) {
    setup();
    place();
    io_w(0x3C2, 1, 0x01);                  /* colour: input status 1 at 3DAh */
    ticks = 0;
    CHECK((io_r(0x3DA, 1) & 0x08) == 0);
    ticks = 6000000 / 60 - 1000;            /* the frame's last lines */
    CHECK(io_r(0x3DA, 1) & 0x08);
}

int main(void) {
    test_config();
    test_rom();
    test_vbe_regs();
    test_lfb_32();
    test_16_and_8();
    test_banked_window();
    test_retrace();
    printf("stdvga: %u checks passed\n", checks);
    return 0;
}
