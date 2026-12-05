/* The Namco WSG on its own: the register map, the accumulators, pitch,
 * volume and the enable. No machine or ROM is linked. */
#include "namco_wsg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static uint8_t wave[NAMCO_WSG_WAVE_LEN];
static NamcoWsg w;

static void setup(void) {
    /* waveform n, sample i: (i + n) & 15, so each sample says where it is */
    for (int n = 0; n < 8; n++)
        for (int i = 0; i < 32; i++) wave[n * 32 + i] = (uint8_t)((i + n) & 15);
    w.wave = wave;
    namco_wsg_init(&w);
    w.enabled = true;
}

/* Writes a voice's frequency nibble by nibble, as the game does. */
static void set_freq(int v, uint32_t f) {
    unsigned base = 0x10u + 5u * (unsigned)v;
    for (unsigned n = v ? 1 : 0; n <= 4; n++) namco_wsg_write(&w, base + n, (uint8_t)(f >> (4 * n)));
}

static void test_registers(void) {
    setup();
    CHECK(w.wave == wave && w.enabled);
    set_freq(0, 0xABCDE);
    CHECK(namco_wsg_frequency(&w, 0) == 0xABCDE);
    set_freq(1, 0x12345);                       /* voice 1 has no bits 0-3 */
    CHECK(namco_wsg_frequency(&w, 1) == 0x12340);
    set_freq(2, 0xFEDCB);
    CHECK(namco_wsg_frequency(&w, 2) == 0xFEDC0);
    namco_wsg_write(&w, 0x05, 0xF3);           /* only D0-D3 are wired; 3 bits of waveform */
    namco_wsg_write(&w, 0x0A, 6);
    namco_wsg_write(&w, 0x0F, 0x0D);
    CHECK(w.regs[0x05] == 3 && namco_wsg_waveform(&w, 0) == 3);
    CHECK(namco_wsg_waveform(&w, 1) == 6 && namco_wsg_waveform(&w, 2) == 5);
    namco_wsg_write(&w, 0x15, 9);
    namco_wsg_write(&w, 0x1A, 0x1A);
    namco_wsg_write(&w, 0x1F, 15);
    CHECK(namco_wsg_volume(&w, 0) == 9 && namco_wsg_volume(&w, 1) == 10 && namco_wsg_volume(&w, 2) == 15);
    /* the accumulator registers set the count's nibbles */
    for (unsigned r = 0; r < 5; r++) namco_wsg_write(&w, r, (uint8_t)(r + 1));
    CHECK(w.acc[0] == 0x54321);
    for (unsigned r = 6; r < 10; r++) namco_wsg_write(&w, r, 0xF);
    CHECK(w.acc[1] == 0xFFFF0);
    namco_wsg_write(&w, 0x0B, 7);
    CHECK(w.acc[2] == 0x00070);
}

static void test_pitch(void) {
    setup();
    namco_wsg_write(&w, 0x15, 15);              /* voice 0 at full volume, waveform 0 */
    set_freq(0, 0x1000);                        /* 2^20 / 2^12 = 256 ticks a period */
    int first = namco_wsg_tick(&w);
    CHECK(w.acc[0] == 0x1000);
    CHECK(first == (0 - 8) * 15);               /* sample 0 until the count reaches 8000h */
    for (int i = 1; i < 8; i++) namco_wsg_tick(&w);
    CHECK(namco_wsg_tick(&w) == (1 - 8) * 15);  /* the 9th tick: 9000h, sample 1 */
    for (int i = 9; i < 256; i++) namco_wsg_tick(&w);
    CHECK(w.acc[0] == 0);                       /* a whole period, wrapped */
    /* the voices add; volume 0 is silent */
    namco_wsg_write(&w, 0x0A, 2);               /* voice 1 waveform 2 */
    namco_wsg_write(&w, 0x1A, 4);
    w.acc[0] = 0; w.acc[1] = 0;
    set_freq(0, 0);
    int v = namco_wsg_tick(&w);
    CHECK(v == (0 - 8) * 15 + (2 - 8) * 4);
    namco_wsg_write(&w, 0x15, 0);
    CHECK(namco_wsg_tick(&w) == (2 - 8) * 4);
    /* the board's sound enable: silent, the accumulators run on */
    set_freq(1, 0x100);
    w.enabled = false;
    uint32_t before = w.acc[1];
    CHECK(namco_wsg_tick(&w) == 0 && w.acc[1] == before + 0x100);
    /* power-on keeps the waveform PROM */
    namco_wsg_init(&w);
    CHECK(w.wave == wave && !w.enabled && namco_wsg_frequency(&w, 1) == 0);
}

int main(void) {
    test_registers();
    test_pitch();
    printf("namco_wsg: %u checks passed\n", checks);
    return 0;
}
