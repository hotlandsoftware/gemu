/* The EGA core (vga/x86/ega.c): its ports, the memory's read and write
 * modes, odd/even addressing, the frame timing and vertical interrupt, the
 * diagnostic bits the IBM BIOS's self-test reads, and a rendered text
 * dot.  Run: ninja check-ega */
#include "ega.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#define CPU_HZ 4772727u

static EgaDevice e;

static void out(uint16_t port, uint8_t v) { ega_io_write(&e, port, v); }
static uint8_t in(uint16_t port) {
    uint8_t v = 0;
    CHECK(ega_io_read(&e, port, &v));
    return v;
}
static void reg(uint16_t index_port, uint8_t index, uint8_t v) { out(index_port, index); out(index_port + 1, v); }

/* The registers of the IBM BIOS's mode 3 on the Enhanced Color Display
 * (80x25 text, 350 lines), as it loads them. */
static void mode3(void) {
    static const uint8_t crtc[25] = { 0x5B, 0x4F, 0x53, 0x37, 0x51, 0x5B, 0x6C, 0x1F, 0x00, 0x0D,
                                      0x0B, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x5E, 0x2B, 0x5D, 0x28,
                                      0x0F, 0x5E, 0x0A, 0xA3, 0xFF };
    static const uint8_t seq[5] = { 0x03, 0x01, 0x03, 0x00, 0x03 };
    static const uint8_t gc[9] = { 0, 0, 0, 0, 0, 0x10, 0x0E, 0x00, 0xFF };
    out(0x3C2, 0xA7);
    for (unsigned i = 0; i < 5; i++) reg(0x3C4, (uint8_t)i, seq[i]);
    for (unsigned i = 0; i < 25; i++) reg(0x3D4, (uint8_t)i, crtc[i]);
    for (unsigned i = 0; i < 9; i++) reg(0x3CE, (uint8_t)i, gc[i]);
    (void)in(0x3DA);                           /* the flip-flop to the index */
    for (unsigned i = 0; i < 16; i++) reg(0x3C0, (uint8_t)i, (uint8_t)(i == 15 ? 0x3F : 0));
    reg(0x3C0, 0x10, 0x08);
    reg(0x3C0, 0x12, 0x0F);
    reg(0x3C0, 0x13, 0x00);
    out(0x3C0, 0x20);                          /* the palette back to the display */
}

/* Put the beam on shown line y, dot x (the frame counts from vertical
 * retrace, line 15Eh in mode 3; 365 lines of 93 x 8 dots). */
static void beam_to(uint32_t y, uint32_t x) {
    e.dot = ((y + 365 - 0x15E) % 365) * 93u * 8u + x;
}

static uint8_t diag(void) { return (uint8_t)((in(0x3DA) >> 4) & 3); }

int main(void) {
    ega_init(&e, EGA_MONITOR_ECD, 256);
    ega_reset(&e);

    /* the switches, one a clock select (ECD: 1001b; read back reversed) */
    out(0x3C2, 0x00);  CHECK(in(0x3C2) & 0x10);     /* sel 0: switch 1 (bit 3) */
    out(0x3C2, 0x04);  CHECK(!(in(0x3C2) & 0x10));
    out(0x3C2, 0x08);  CHECK(!(in(0x3C2) & 0x10));
    out(0x3C2, 0x0C);  CHECK(in(0x3C2) & 0x10);

    /* the CRTC answers only at the block misc bit 0 picks */
    uint8_t v;
    out(0x3C2, 0x00);
    CHECK(!ega_io_read(&e, 0x3DA, &v));
    CHECK(ega_io_read(&e, 0x3BA, &v));
    out(0x3C2, 0x01);
    CHECK(ega_io_read(&e, 0x3DA, &v));
    CHECK(!ega_io_read(&e, 0x3BA, &v));

    /* the attribute controller: 3C0 and 3C1 both write, on one flip-flop
     * that reading input status 1 resets */
    (void)in(0x3DA);
    out(0x3C0, 0x05); out(0x3C1, 0x2A);
    CHECK(e.attr[5] == 0x2A);
    out(0x3C0, 0x06); out(0x3C0, 0x15);
    CHECK(e.attr[6] == 0x15);
    out(0x3C0, 0x07);
    (void)in(0x3DA);                           /* back to the index */
    out(0x3C0, 0x08); out(0x3C1, 0x11);
    CHECK(e.attr[8] == 0x11 && e.attr[7] != 0x08);

    /* planar memory at A0000: write mode 0 with set/reset, the latches, write
     * mode 1, write mode 2, read mode 1 */
    out(0x3C2, 0x23);
    reg(0x3CE, 6, 0x04);                       /* A0000, 64K, no odd/even */
    reg(0x3C4, 4, 0x06);
    reg(0x3C4, 2, 0x0F);
    reg(0x3CE, 5, 0x00);
    reg(0x3CE, 8, 0xFF);
    CHECK(ega_mem_decoded(&e, 0xA0000) && !ega_mem_decoded(&e, 0xB8000));
    reg(0x3CE, 0, 0x05); reg(0x3CE, 1, 0x0F);  /* set/reset 0101 on all planes */
    ega_mem_write(&e, 0xA0010, 0x00);
    CHECK(e.vram[0][0x10] == 0xFF && e.vram[1][0x10] == 0x00 &&
          e.vram[2][0x10] == 0xFF && e.vram[3][0x10] == 0x00);
    reg(0x3CE, 1, 0x00);
    reg(0x3CE, 8, 0x0F);                       /* bit mask: the low four bits from the data */
    (void)ega_mem_read(&e, 0xA0010);           /* the latches */
    ega_mem_write(&e, 0xA0010, 0x00);
    CHECK(e.vram[0][0x10] == 0xF0 && e.vram[1][0x10] == 0x00);
    reg(0x3CE, 8, 0xFF);
    reg(0x3CE, 5, 0x01);                       /* write mode 1: copy */
    (void)ega_mem_read(&e, 0xA0010);
    ega_mem_write(&e, 0xA0020, 0x55);
    CHECK(e.vram[0][0x20] == 0xF0 && e.vram[1][0x20] == 0x00 && e.vram[2][0x20] == 0xF0);
    reg(0x3CE, 5, 0x02);                       /* write mode 2: a colour */
    ega_mem_write(&e, 0xA0030, 0x0A);
    CHECK(e.vram[0][0x30] == 0x00 && e.vram[1][0x30] == 0xFF &&
          e.vram[2][0x30] == 0x00 && e.vram[3][0x30] == 0xFF);
    reg(0x3CE, 5, 0x08);                       /* read mode 1: compare to colour 1010 */
    reg(0x3CE, 2, 0x0A); reg(0x3CE, 7, 0x0F);
    CHECK(ega_mem_read(&e, 0xA0030) == 0xFF);
    CHECK(ega_mem_read(&e, 0xA0010) == 0x00);
    reg(0x3CE, 7, 0x00);                       /* nothing compared: all match */
    CHECK(ega_mem_read(&e, 0xA0010) == 0xFF);
    reg(0x3CE, 5, 0x00);
    reg(0x3CE, 4, 0x01);                       /* read map 1 */
    CHECK(ega_mem_read(&e, 0xA0030) == 0xFF);

    /* odd/even text at B8000: even bytes to plane 0, odd to plane 1, at the
     * even offset */
    memset(e.vram, 0, sizeof e.vram);
    mode3();
    ega_mem_write(&e, 0xB8000, 'A');
    ega_mem_write(&e, 0xB8001, 0x1E);
    ega_mem_write(&e, 0xB8002, 'B');
    CHECK(e.vram[0][0] == 'A' && e.vram[1][0] == 0x1E && e.vram[0][2] == 'B');
    CHECK(ega_mem_peek(&e, 0xB8001) == 0x1E);
    CHECK(!ega_mem_decoded(&e, 0xA0000));

    /* the frame: 365 lines of 93 characters of 8 dots at 16.257 MHz */
    int w, h;
    ega_screen_size(&e, &w, &h);
    CHECK(w == 640 && h == 350);
    e.dot = 0; e.dot_frac = 0;
    uint32_t c = ega_clocks_to_frame(&e, CPU_HZ);
    CHECK(c > 70000 && c < 90000);             /* about 1/59.7 s */
    CHECK(!ega_tick(&e, c - 1, CPU_HZ));
    CHECK(ega_tick(&e, 1, CPU_HZ));

    /* the vertical interrupt: enabled by CRTC 11h bit 5 clear and bit 4
     * set; latched at retrace; cleared by writing bit 4 clear */
    reg(0x3D4, 0x11, 0x1B);                    /* enabled, not clearing */
    CHECK(!ega_irq(&e));
    CHECK(ega_tick(&e, ega_clocks_to_frame(&e, CPU_HZ), CPU_HZ));
    CHECK(ega_irq(&e) && (in(0x3C2) & 0x80));
    reg(0x3D4, 0x11, 0x0B);
    CHECK(!ega_irq(&e) && !(in(0x3C2) & 0x80));
    reg(0x3D4, 0x11, 0x3B);                    /* disabled */
    CHECK(ega_tick(&e, ega_clocks_to_frame(&e, CPU_HZ), CPU_HZ));
    CHECK(!ega_irq(&e));
    reg(0x3D4, 0x11, 0x2B);

    /* input status 1: display enable and vertical retrace */
    beam_to(0, 0);
    CHECK(!(in(0x3DA) & 0x09));
    beam_to(0, 700);                           /* past the 640 shown dots */
    CHECK((in(0x3DA) & 0x09) == 0x01);
    beam_to(0x15E, 0);                         /* retrace */
    CHECK((in(0x3DA) & 0x09) == 0x09);

    /* the diagnostic bits: a solid block (colour 15 = 3Fh) at the top left,
     * black beside it */
    for (unsigned r = 0; r < 14; r++) e.vram[2][0xDB * 32 + r] = 0xFF;
    e.vram[0][0] = 0xDB; e.vram[1][0] = 0x0F;
    e.vram[0][2] = ' ';  e.vram[1][2] = 0x0F;
    beam_to(3, 4);
    CHECK(diag() == 3);
    beam_to(3, 12);                            /* the blank next to it */
    CHECK(diag() == 0);
    reg(0x3C0, 0x0F, 0x05);                    /* colour 15: blue and red only */
    reg(0x3C0, 0x32, 0x0F);                    /* (index 12h, the palette back on) */
    beam_to(3, 4);
    CHECK(diag() == 3);
    reg(0x3C0, 0x32, 0x1F);                    /* green, secondary blue */
    CHECK(diag() == 0);
    reg(0x3C0, 0x2F, 0x38);                    /* colour 15: the secondary ones */
    reg(0x3C0, 0x32, 0x2F);
    CHECK(diag() == 3);
    reg(0x3C0, 0x32, 0x1F);
    CHECK(diag() == 2);                        /* secondary blue only */
    out(0x3C0, 0x0F);                          /* palette to the CPU: blank */
    CHECK(diag() == 0);                        /* (and the flip-flop to the index) */
    reg(0x3C0, 0x0F, 0x3F);
    reg(0x3C0, 0x32, 0x0F);

    /* and the picture: the block white, the space black */
    static uint32_t px[640 * 350];
    ega_render(&e, px, w, h);
    CHECK(px[3 * 640 + 4] == 0xFFFFFFFFu);
    CHECK(px[3 * 640 + 12] == 0xFF000000u);

    char buf[512];
    ega_describe(&e, buf, sizeof buf);
    CHECK(strstr(buf, "text, 640x350") && strstr(buf, "crtc 5B 4F"));

    printf("ega: %u checks ok\n", checks);
    return 0;
}
