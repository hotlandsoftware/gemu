/* The COSMAC VIP on the core (stage R2), with the stand-in from
 * tests/data/rca/standin.py.  Built with -DR_HEAD against HEAD's driver it
 * runs HEAD's own frame.  Run: ninja check-vip_core */
#include "../hardware/machine/rca/machine_vip.c"
#include "test_env.h"
#include "rca_harness.h"

#ifdef R_HEAD
#define CPU(s) (&(s)->cpu)
static void frame(RcaVipState *s) {           /* HEAD's rca_machine_run, one frame */
    const RcaConfig *cfg = s->cfg;
    s->key_down = -1;
    if (rca_vip_has_keypad(cfg))
        for (int k = 0; k < 16; k++) if (s->keys[k]) { s->key_down = k; break; }
    s->cpu.EF[3] = !vip_ascii_pending(s) && (!rca_vip_has_keypad(cfg) || s->key_down < 0);
    const int n = cfg->vga == RCA_VGA_CDP1869 ? CDP1869_MCYCLES_PER_FRAME : CDP1861_MCYCLES_PER_FRAME;
    for (int i = 0; i < n; i++) {
        s->cpu.EF[1] = !s->ef2_down;
        if (s->tape.playing) s->cpu.EF[2] = (bool)vip_tape_ef3(&s->tape, s->cpu.cycle_count);
        else s->cpu.EF[2] = !rca_vip_has_vp601(cfg) || s->ascii_key < 0;
        s->cpu.EF[3] = !vip_ascii_pending(s) && (!rca_vip_has_keypad(cfg) || s->key_down < 0);
        cdp1802_step(&s->cpu);
    }
}
#else
#define CPU(s) ((s)->cpu)
static void frame(RcaVipState *s) { vip_frame(s); }
void vip_core_checks(void);
#endif

static void report(RcaVipState *s, int frames) {
    printf("%4d", frames);
    hash("ram", s->mem, 0x8000);
    hash("vram", s->vram, sizeof s->vram);
    cpu_report(CPU(s));
}

int main(int argc, char **argv) {
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    write_file("vip.rom", rca_standin_vip, sizeof rca_standin_vip);
    RcaConfig c = rca_cfg(RCA_MACHINE_COSMAC_VIP, RCA_VGA_CDP1861, "vip.rom", 0);
    c.keyboard = RCA_KEYBOARD_KEYPAD;
    RcaVipState *s = rca_vip_create(&c);
    CHECK(s);
    static const int at[] = { 1, 10, 100, 500 };
    int done = 0;
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
        while (done < at[i]) { frame(s); done++; }
        if (argc > 1) report(s, done);
    }
    CHECK(s->mem[0x600] == (uint8_t)500 && s->mem[0x601] == 0xFF);   /* frames; no key */
    rca_vip_destroy(s);
#ifndef R_HEAD
    if (argc < 2) vip_core_checks();
#endif
    printf("vip_core: %u checks passed\n", checks);
    return 0;
}

#ifndef R_HEAD
static float *cap;
static size_t cap_n;
static void capture(void *ud, const float *s, size_t n) {
    (void)ud;
    cap = realloc(cap, (cap_n + n) * sizeof *cap);
    memcpy(cap + cap_n, s, n * sizeof *cap);
    cap_n += n;
}

/* A monitor at 8000h (vip_monitor_rom()): the reset, OUT 4, the keypad on
 * OUT 2 and EF3, no interrupt before the display is on.  Written out here:
 * it starts as RCA's does, then copies 0000h to 0500h and has 0501h say
 * whether key 7 is held and 0502h whether EF4 is low. */
static const uint8_t monitor_rom[] = {
    0xF8, 0x80, 0xB2, 0xF8, 0x08, 0xA2, 0xE2, 0xD2,     /* on at 8008 with R2 */
    0x64, 0x00,                                         /* OUT 4: the RAM at 0000h */
    0xF8, 0x00, 0xB4, 0xA4, 0xF8, 0x05, 0xB6, 0xF8, 0x00, 0xA6,
    0x04, 0x56, 0x16,                                   /* 0500 = (0000) */
    0x62, 0x07,                                         /* OUT 2: key 7 */
    0xF8, 0x00, 0x3E, 0x1F, 0xF8, 0x01, 0x56, 0x16,     /* 19: 0501 = EF3 low */
    0xF8, 0x00, 0x3F, 0x27, 0xF8, 0x01, 0x56, 0x26,     /* 21: 0502 = EF4 low */
    0x30, 0x19,
};

static void monitor_checks(void) {
    static const uint8_t ram[] = { 0x5A };
    write_file("ram.bin", ram, sizeof ram);
    write_file("mon.rom", monitor_rom, sizeof monitor_rom);
    RcaConfig c = rca_cfg(RCA_MACHINE_COSMAC_VIP, RCA_VGA_CDP1861, "ram.bin", 0);
    c.keyboard = RCA_KEYBOARD_BOTH;
    c.roms[1].path = "mon.rom";
    c.roms[1].addr = 0x8000;
    c.n_roms = 2;
    RcaVipState *s = rca_vip_create(&c), *t = rca_vip_create(&c);
    CHECK(s && t && s->real_wiring && s->boot);
    uint8_t *a;
    size_t na;
    CHECK(gemu_machine_save_state(t->core->machine, &a, &na));     /* as the reset left it */
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 4; i++) vip_frame(s);
        CHECK(!s->boot && s->cpu->P == 2 && s->cpu->IE && s->mem[0x500] == 0x5A);
        CHECK(s->key_latch == 7 && s->mem[0x501] == 0 && s->mem[0x502] == 0);
        s->keys[7] = 1;
        vip_frame(s);
        CHECK(s->mem[0x501] == 1 && s->mem[0x502] == 0);
        s->keys[7] = 0;
        s->keys[3] = 1;                                     /* not the one it asks for */
        s->ascii_key = 'A';                                 /* the VP-601: EF4 */
        vip_frame(s);
        CHECK(s->mem[0x501] == 0 && s->mem[0x502] == 1);
        s->keys[3] = 0;
        if (round == 0) {
            rca_vip_reset(s, &c);
            CHECK(s->boot);
        } else if (round == 1) {
            CHECK(gemu_machine_load_state(s->core->machine, a, na));
            CHECK(s->boot && s->cpu->mem_read == vip_boot_read);
        }
    }
    free(a);
    rca_vip_destroy(s);
    rca_vip_destroy(t);
    /* told to start somewhere else: as without a monitor */
    c.has_start_addr = true;
    c.start_addr = 0;
    s = rca_vip_create(&c);
    CHECK(s && !s->real_wiring && !s->boot && s->cpu->R[0] == 0 && !s->cpu->mem_read);
    rca_vip_destroy(s);
    c.start_addr = 0x8000;                                  /* the monitor: the reset goes there */
    s = rca_vip_create(&c);
    CHECK(s && s->real_wiring);
    rca_vip_destroy(s);
}

/* The core machine's own checks (stage R2). */
void vip_core_checks(void) {
    RcaConfig c = rca_cfg(RCA_MACHINE_COSMAC_VIP, RCA_VGA_CDP1861, "vip.rom", 0);
    c.keyboard = RCA_KEYBOARD_KEYPAD;
    c.sound_hw = RCA_SOUND_PCSPK;
    RcaVipState *s = rca_vip_create(&c), *t = rca_vip_create(&c);
    CHECK(s && t && s->core->vdc && !s->core->vis && s->core->tone);
    /* frames are exactly their machine cycles and time */
    GemuTime t0 = gemu_machine_time(s->core->machine);
    uint64_t c0 = s->cpu->cycle_count;
    for (int i = 0; i < 60; i++) vip_frame(s);
    CHECK(s->cpu->cycle_count - c0 == 60u * CDP1861_MCYCLES_PER_FRAME);
    CHECK(gemu_machine_time(s->core->machine) - t0 == 60 * gemu_clocks(VIP_MCYCLE_HZ, CDP1861_MCYCLES_PER_FRAME));
    /* the screen is the CDP1861's frame */
    const GemuBitmap *b = gemu_screen_render(s->core->screen);
    CHECK(b->width == CDP1861_DISPLAY_W && b->height == CDP1861_DISPLAY_H);
    bool same = true;
    for (int i = 0; i < CDP1861_DISPLAY_W * CDP1861_DISPLAY_H; i++)
        same &= b->pix[(i / CDP1861_DISPLAY_W) * b->stride + i % CDP1861_DISPLAY_W] ==
                (s->vram[i] ? 0xFFFFFFFFu : 0xFF100080u);
    CHECK(same);
    /* every byte is where it is in memory, as it was before or after the frame
     * (the stand-in draws meanwhile): the picture doesn't drift */
    for (int f = 0; f < 20; f++) {
        uint8_t before[1024];
        memcpy(before, &s->mem[0x100], sizeof before);
        vip_frame(s);
        unsigned wrong = 0;
        for (int i = 0; i < 1024; i++) {
            uint8_t shown = 0;
            for (int bit = 0; bit < 8; bit++) shown = (uint8_t)(shown << 1 | s->vram[i * 8 + bit]);
            wrong += shown != before[i] && shown != s->mem[0x100 + i];
        }
        CHECK(wrong == 0);
    }
    /* a pause stops a running frame at an instruction's fetch */
    gemu_monitor_pause(s->monitor);
    vip_frame(s);
    CHECK(gemu_cdp1802_ended(s->core->cpu) == GEMU_CDP1802_STOPPED && s->cpu->state == CDP1802_S_FETCH);
    /* state: round trip; another VIP runs on alike */
    uint8_t *a, *bb;
    size_t na, nb;
    RcaVipState *u = rca_vip_create(&c);
    CHECK(u);
    for (int i = 0; i < 61; i++) vip_frame(u);
    CHECK(gemu_machine_save_state(u->core->machine, &a, &na));
    for (int i = 0; i < 20; i++) vip_frame(u);
    CHECK(gemu_machine_load_state(u->core->machine, a, na));
    CHECK(gemu_machine_save_state(u->core->machine, &bb, &nb));
    CHECK(na == nb && !memcmp(a, bb, na));
    free(bb);
    CHECK(gemu_machine_load_state(t->core->machine, a, na));
    for (int i = 0; i < 30; i++) { vip_frame(u); vip_frame(t); }
    CHECK(!memcmp(u->mem, t->mem, VIP_MEM_SIZE) && !memcmp(u->vram, t->vram, sizeof u->vram) &&
          u->cpu->cycle_count == t->cpu->cycle_count && u->cpu->R[3] == t->cpu->R[3]);
    free(a);
    /* the beeper: Q's tone, through the mixer, on for part of the time */
    gemu_mixer_set_output(u->core->machine, 44100, 1, capture, NULL);
    for (int i = 0; i < 120; i++) vip_frame(u);
    size_t on = 0;
    for (size_t i = 0; i < cap_n; i++) on += cap[i] != 0.0f;
    printf("vip_core: tone: %zu samples, %zu sounding\n", cap_n, on);
    CHECK(cap_n > 80000 && on > cap_n / 8 && on < cap_n);
    free(cap);
    rca_vip_destroy(u);
    rca_vip_destroy(t);
    rca_vip_destroy(s);
    monitor_checks();
}
#endif
