/* The Pac-Man board on its real ROMs (roms/pacman.zip, or PACMAN_ROMS=DIR
 * or .zip; skipped when they're not here): it boots through its self-test
 * to the attract mode, takes a coin and starts a game; frames are 50,688
 * T-states; state round-trips; the screen layout, the colour DACs and the
 * joystick restrictor. Run: ninja check-pacman_core */
#include "../hardware/machine/z80/machine_pacman.c"
#include "z80_harness.h"
#include "romdb.h"

#define OUT_FILE "pacman-out.txt"

static bool add_rom(const char *path, const char *region, uint32_t addr, void *ud) {
    Z80Config *c = ud;
    if (c->n_roms >= Z80_MAX_ROM_LOADS) return false;
    c->roms[c->n_roms++] = (Z80RomLoad){ .addr = addr, .path = strdup(path), .region = region };
    return true;
}

static bool pacman_cfg(Z80Config *c) {
    /* PACMAN_ROMS, or roms/pacman.zip above the run directory (ninja
     * check runs each test in build/all/tests/run/NAME-XXXX) */
    const char *src = getenv("PACMAN_ROMS");
    static char found[64];
    for (int up = 3; !src && up <= 6; up++) {
        found[0] = 0;
        for (int i = 0; i < up; i++) strcat(found, "../");
        strcat(found, "roms/pacman.zip");
        FILE *f = fopen(found, "rb");
        if (f) { fclose(f); src = found; }
    }
    if (!src) return false;
    memset(c, 0, sizeof *c);
    c->machine = Z80_MACHINE_PACMAN;
    c->clock_hz = PAC_CLOCK_HZ;
    c->display_type = GEMU_DISPLAY_NONE;
    return romdb_load_dir(src, "pacman", add_rom, c) >= 6;
}

/* The video RAM offset of the player's cell (x 0-27, y 0-35). */
static unsigned cell(int x, int y) { return tile_offset(y, 27 - x); }

/* True if the text is on the player's screen, left to right (the font's
 * tiles are ASCII for letters and digits; the blank is tile 40h). */
static uint8_t font(char ch) { return ch == ' ' ? 0x40 : (uint8_t)ch; }
static bool on_screen(const PacmanState *s, const char *text) {
    int n = (int)strlen(text);
    for (int y = 0; y < 36; y++)
        for (int x = 0; x + n <= 28; x++) {
            int i = 0;
            while (i < n && s->vram[cell(x + i, y)] == font(text[i])) i++;
            if (i == n) return true;
        }
    return false;
}

static void frames(PacmanState *s, int n, uint32_t held) {
    for (int i = 0; i < n; i++) { s->held = held; pacman_frame(s); }
}

static void test_layout(void) {
    /* the corners of the player's screen and of the playfield */
    CHECK(cell(0, 0) == 0x3DD && cell(27, 0) == 0x3C2 && cell(0, 1) == 0x3FD);
    CHECK(cell(27, 2) == 0x040 && cell(27, 3) == 0x041 && cell(26, 2) == 0x060);
    CHECK(cell(0, 33) == 0x3BF && cell(0, 34) == 0x01D && cell(27, 35) == 0x022);
    /* every visible cell has its own offset */
    static bool seen[0x400];
    for (int y = 0; y < 36; y++)
        for (int x = 0; x < 28; x++) {
            unsigned o = cell(x, y);
            CHECK(o < 0x400 && !seen[o]);
            seen[o] = true;
        }
    /* the colour DACs: the classic levels */
    static const double rg[3] = { 1000, 470, 220 }, b[2] = { 470, 220 };
    CHECK(dac(1, rg, 3) == 0x21 && dac(5, rg, 3) == 0xB8 && dac(6, rg, 3) == 0xDE && dac(7, rg, 3) == 0xFF);
    CHECK(dac(1, b, 2) == 0x51 && dac(2, b, 2) == 0xAE && dac(3, b, 2) == 0xFF);
    /* the 4-way restrictor: the newest direction wins, then what's left */
    uint8_t last = 0;
    CHECK(joy_restrict(JOY_UP, 0, &last) == JOY_UP);
    CHECK(joy_restrict(JOY_UP | JOY_LEFT, JOY_UP, &last) == JOY_LEFT);
    CHECK(joy_restrict(JOY_UP | JOY_LEFT, JOY_UP | JOY_LEFT, &last) == JOY_LEFT);
    CHECK(joy_restrict(JOY_UP, JOY_UP | JOY_LEFT, &last) == JOY_UP);
    CHECK(joy_restrict(0, JOY_UP, &last) == 0);
}

static void test_tile_pixels(PacmanState *s) {
    /* A tile through the decode, the palette and the rotation: the
     * player's cell (3, 10) with tile 'P' in palette 1. The tile's pixel at
     * the board's (x, y) is the player's (7 - y, x) in the cell. */
    memset(s->vram, 0x40, sizeof s->vram);
    unsigned o = cell(3, 10);
    s->vram[o] = 'P';
    s->cram[o] = 1;
    render(s);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            uint32_t want = s->colors[s->prom_lookup[4 + s->tiles['P'][y][x]] & 15u];
            CHECK(s->screen_fb[(10 * 8 + x) * PAC_SCREEN_W + 3 * 8 + 7 - y] == want);
        }
}

int main(int argc, char **argv) {
    (void)argv;
    harness_start(OUT_FILE);
    test_layout();
    Z80Config c;
    if (!pacman_cfg(&c)) {
        fprintf(rep, "pacman_core: %u checks passed; the machine skipped (no ROMs; PACMAN_ROMS=DIR)\n", checks);
        return 0;
    }
    PacmanState *s = pacman_create(&c), *t = pacman_create(&c);
    CHECK(s && t);

    /* frames end at VBLANK: 264 lines of 192 T-states */
    frames(s, 5, 0);
    uint64_t c0 = s->cpu->cycles;
    GemuTime t0 = gemu_machine_time(s->core->machine);
    frames(s, 60, 0);
    CHECK(gemu_z80_ended(s->core->cpu) == GEMU_Z80_DONE);
    double per = (double)(s->cpu->cycles - c0) / 60.0;
    CHECK(per > 50688 - 24 && per < 50688 + 24);
    /* the machine's time is the CPU's (a T-state is 325.52 ps: within a
     * picosecond of rounding) */
    int64_t dt = (int64_t)(gemu_machine_time(s->core->machine) - t0) -
                 (int64_t)gemu_clocks(PAC_CLOCK_HZ, s->cpu->cycles - c0);
    CHECK(dt >= -1 && dt <= 1);

    /* the self-test, then the attract mode: interrupts in IM 2 with the
     * vector it wrote, the watchdog kept fed */
    frames(s, 400, 0);
    CHECK(s->cpu->im == 2 && (s->latch & 1u) && s->int_vector != 0xFF && s->cpu->int_data == s->int_vector);
    CHECK(s->watchdog_resets == 0);
    CHECK(on_screen(s, "HIGH SCORE") && on_screen(s, "CREDIT"));
    /* the address decode: A15 and the mirrors */
    CHECK(pac_peek(s, 0x8123) == s->rom[0x123] && pac_peek(s, 0x6C10) == s->ram[0x10]);
    CHECK(pac_peek(s, 0x4800) == 0xBF && pac_peek(s, 0x5080) == PAC_DSW1_DEFAULT && pac_peek(s, 0x50C0) == 0xFF);
    s->held = GEMU_ACTION(ACT_COIN1);
    CHECK(pac_peek(s, 0x5000) == 0xDF && pac_peek(s, 0x5F3F) == 0xDF && pac_peek(s, 0x5040) == 0xFF);

    /* a coin, a credit; start: a game, with sound */
    frames(s, 5, GEMU_ACTION(ACT_COIN1));
    frames(s, 60, 0);
    CHECK(s->coins == 1 && on_screen(s, "CREDIT  1"));
    frames(s, 5, GEMU_ACTION(ACT_START1));
    frames(s, 60, 0);
    CHECK(on_screen(s, "READY") && on_screen(s, "PLAYER ONE"));
    CHECK(s->wsg->enabled);
    frames(s, 240, 0);
    CHECK(!on_screen(s, "READY") && s->watchdog_resets == 0);

    /* state: round trip; another machine runs on alike */
    uint8_t *a, *b;
    size_t na, nb;
    CHECK(gemu_machine_save_state(s->core->machine, &a, &na));
    frames(s, 20, GEMU_ACTION(ACT_P1_UP));
    CHECK(gemu_machine_load_state(s->core->machine, a, na));
    CHECK(gemu_machine_save_state(s->core->machine, &b, &nb));
    CHECK(na == nb && !memcmp(a, b, na));
    free(b);
    CHECK(gemu_machine_load_state(t->core->machine, a, na));
    CHECK(!memcmp(s->screen_fb, t->screen_fb, sizeof s->screen_fb));   /* redrawn on load */
    for (int i = 0; i < 120; i++) {
        uint32_t h = i < 60 ? GEMU_ACTION(ACT_P1_UP) : GEMU_ACTION(ACT_P1_LEFT);
        s->held = t->held = h;
        pacman_frame(s);
        pacman_frame(t);
    }
    CHECK(!memcmp(s->ram, t->ram, sizeof s->ram) && !memcmp(s->vram, t->vram, sizeof s->vram) &&
          s->cpu->cycles == t->cpu->cycles && !memcmp(s->screen_fb, t->screen_fb, sizeof s->screen_fb) &&
          !memcmp(s->wsg->acc, t->wsg->acc, sizeof s->wsg->acc));
    free(a);

    /* the watchdog: a program that stops kicking it is reset in 16 frames */
    pacman_step(s, 1000);
    s->cpu->pc = 0x4C00;                                 /* JR $ in RAM: never kicks */
    s->ram[0] = 0x18; s->ram[1] = 0xFE;
    s->cpu->iff1 = s->cpu->iff2 = false;
    uint32_t resets = s->watchdog_resets;
    frames(s, 17, 0);
    CHECK(s->watchdog_resets == resets + 1);

    /* the screen device: the player's picture */
    const GemuBitmap *bmp = gemu_screen_render(s->core->screen);
    CHECK(bmp->width == PAC_SCREEN_W && bmp->height == PAC_SCREEN_H);
    test_tile_pixels(t);
    const GemuBitmap *tb = gemu_screen_render(t->core->screen);
    CHECK(tb->pix[(10 * 8) * tb->stride + 3 * 8] == t->screen_fb[(10 * 8) * PAC_SCREEN_W + 3 * 8]);

    if (argc > 1) z80_report(s->cpu, pac_insns(s));   /* the CPU at the end, for comparing builds */
    pacman_destroy(t);
    pacman_destroy(s);
    fprintf(rep, "pacman_core: %u checks passed\n", checks);
    return 0;
}
