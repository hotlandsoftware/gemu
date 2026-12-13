/* The Super NES controller's shift register.  Run: ninja check-snes_pad */
#include "input/snes_pad.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static uint32_t read_n(SnesPad *p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)snes_pad_read(p) << i;
    return v;
}

int main(void) {
    SnesPad p = { 0 };
    snes_pad_reset(&p);
    CHECK(snes_pad_data(&p) == 1);              /* nothing latched: 1s */

    snes_pad_set_buttons(&p, SNES_PAD_B | SNES_PAD_START | SNES_PAD_A | SNES_PAD_R);
    snes_pad_latch(&p, true);
    CHECK(snes_pad_read(&p) == 1 && snes_pad_read(&p) == 1);   /* latched: B, no shifting */
    snes_pad_latch(&p, false);
    /* 12 buttons, 4 zero bits, then 1s */
    CHECK(read_n(&p, 16) == (SNES_PAD_B | SNES_PAD_START | SNES_PAD_A | SNES_PAD_R));
    CHECK(read_n(&p, 8) == 0xFF);

    /* the register holds what it latched; the buttons may change */
    snes_pad_latch(&p, true);
    snes_pad_latch(&p, false);
    snes_pad_set_buttons(&p, SNES_PAD_Y);
    CHECK(snes_pad_read(&p) == 1 && snes_pad_read(&p) == 0);
    /* while latched it follows the buttons */
    snes_pad_latch(&p, true);
    snes_pad_set_buttons(&p, SNES_PAD_X | 0xF000u);             /* 12-15 can't be set */
    snes_pad_latch(&p, false);
    CHECK(read_n(&p, 16) == SNES_PAD_X);

    printf("snes_pad: %u checks passed\n", checks);
    return 0;
}
