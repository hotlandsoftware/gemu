/* The KIM-1 on the core (stage M4), with a stand-in for its two 6530 ROMs
 * built below.  Run: ninja check-kim1_core
 *
 * The stand-in's program sits where the KIM monitor's routines are trapped:
 * from reset it starts the 6530-002's timer (IRQ on), then loops calling
 * SCANDS ($1F1F) and GETKEY ($1F6A) and walking a pattern through $0200;
 * the IRQ restarts the timer and counts, the NMI (ST) counts.  The traps'
 * return points hold what the real ROM's do (an RTS, AK's JMP), and the
 * monitor's entry after a tape operation ($1C4F) jumps back to the loop. */
#include "../hardware/machine/mos/machine_kim1.c"
#include "test_env.h"
#include "gemu/sha256.h"

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static uint8_t rom002[1024], rom003[1024];   /* $1C00, $1800 */

static void put(uint16_t addr, const uint8_t *b, size_t n) {
    uint8_t *rom = addr >= 0x1C00u ? rom002 + (addr - 0x1C00u) : rom003 + (addr - 0x1800u);
    memcpy(rom, b, n);
}

static void build_standin(void) {
    memset(rom002, 0xEA, sizeof rom002);
    memset(rom003, 0xEA, sizeof rom003);
    static const uint8_t main_[] = {
        0xD8,                   /* $1D00 CLD                        */
        0xA2, 0xFF, 0x9A,       /*       LDX #$FF / TXS             */
        0xA9, 0x7F,             /*       LDA #$7F                   */
        0x8D, 0x4F, 0x17,       /*       STA $174F  (/1024, IRQ on) */
        0x58,                   /*       CLI                        */
        0xE6, 0x10,             /* $1D0A INC $10                    */
        0xD0, 0x02,             /*       BNE +2                     */
        0xE6, 0x11,             /*       INC $11                    */
        0x20, 0x1F, 0x1F,       /* $1D10 JSR SCANDS                 */
        0x85, 0x12,             /*       STA $12                    */
        0x20, 0x6A, 0x1F,       /*       JSR GETKEY                 */
        0xC9, 0x15,             /*       CMP #$15  (no key)         */
        0xF0, 0x02,             /*       BEQ +2                     */
        0x85, 0x13,             /*       STA $13                    */
        0xA6, 0x10,             /* $1D1E LDX $10                    */
        0x8A,                   /*       TXA                        */
        0x9D, 0x00, 0x02,       /*       STA $0200,X                */
        0x4C, 0x0A, 0x1D,       /*       JMP $1D0A                  */
    };
    static const uint8_t irq[] = {
        0x48,                   /* $1D80 PHA                        */
        0xA9, 0x7F,             /*       LDA #$7F                   */
        0x8D, 0x4F, 0x17,       /*       STA $174F  (restart)       */
        0xE6, 0x14,             /*       INC $14                    */
        0x68, 0x40,             /*       PLA / RTI                  */
    };
    static const uint8_t nmi[] = { 0xE6, 0x15, 0x40 };          /* INC $15 / RTI */
    static const uint8_t jmp_loop[] = { 0x4C, 0x0A, 0x1D };
    static const uint8_t jmp_ak[] = { 0x4C, 0xFE, 0x1E };
    static const uint8_t rts[] = { 0x60 };
    static const uint8_t vectors[] = { 0xC0, 0x1D, 0x00, 0x1D, 0x80, 0x1D };
    put(0x1D00, main_, sizeof main_);
    put(0x1D80, irq, sizeof irq);
    put(0x1DC0, nmi, sizeof nmi);
    put(0x1C4F, jmp_loop, sizeof jmp_loop);   /* the monitor, after tape */
    put(0x1F45, jmp_ak, sizeof jmp_ak);       /* SCANDS's JMP AK */
    put(0x1F18, rts, 1);                      /* AK's RTS */
    put(0x1F90, rts, 1);                      /* GETKEY's RTS */
    put(0x1FFA, vectors, sizeof vectors);
    for (unsigned i = 0; i < 0x40; i++)       /* ROM bytes the monitor shows */
        rom003[0x100 + i] = (uint8_t)(i * 7 + 3);
}

static void write_file(const char *name, const uint8_t *data, size_t len) {
    FILE *f = fopen(name, "wb");
    CHECK(f && fwrite(data, 1, len, f) == len);
    fclose(f);
}

static void hash_hex(const void *p, size_t n, char hex[65]) {
    uint8_t d[GEMU_SHA256_DIGEST_LEN];
    GemuSha256Ctx c;
    gemu_sha256_init(&c);
    gemu_sha256_update(&c, p, n);
    gemu_sha256_final(&c, d);
    gemu_sha256_hex(d, hex);
}

static void hash(const char *label, const void *p, size_t n) {
    char hex[65];
    hash_hex(p, n, hex);
    printf(" %s %.12s", label, hex);
}

static void hash_file(const char *label, const char *path) {
    FILE *f = fopen(path, "rb");
    CHECK(f);
    static uint8_t buf[1 << 22];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    printf(" %s %zu", label, n);
    hash("", buf, n);
}

static MosConfig cfg_for(void) {
    MosConfig c;
    memset(&c, 0, sizeof c);
    c.machine = MOS_MACHINE_KIM1;
    c.cpu = MOS_CPU_6502;
    c.display_type = GEMU_DISPLAY_NONE;
    c.roms[0].path = "kim-003.rom";
    c.roms[0].addr = 0x1800;
    c.roms[1].path = "kim-002.rom";
    c.roms[1].addr = 0x1C00;
    c.n_roms = 2;
    return c;
}

/* The run loop's frame, without a window: 1/60 s of machine time. */
static void frame(Kim1State *s) {
    GemuMachine *m = s->core->machine;
    gemu_machine_run_until(m, gemu_machine_time(m) + GEMU_SEC(1) / KIM1_FRAME_HZ);
    gemu_screen_frame_begin(s->core->screen);
}

static void frames(Kim1State *s, int n) { while (n-- > 0) frame(s); }

static void press(Kim1State *s, uint32_t bit) {
    kim1_queue_keypress(s, bit);
    frame(s);
}

static void press_hex(Kim1State *s, const char *digits) {
    for (const char *p = digits; *p; p++)
        press(s, kim1_raw_key_to_action((uint32_t)(unsigned char)*p));
}

static void report(Kim1State *s, const char *what) {
    printf("%-10s", what);
    hash("ram", s->ram, sizeof s->ram);
    hash("r003", s->rriot_003->ram, sizeof s->rriot_003->ram);
    hash("r002", s->rriot_002->ram, sizeof s->rriot_002->ram);
    hash("panel", kim1_fb(s), sizeof s->fb);
    printf(" segs %02X%02X%02X%02X%02X%02X %s %04X pc %04X%s",
           s->seg_cache[0], s->seg_cache[1], s->seg_cache[2], s->seg_cache[3],
           s->seg_cache[4], s->seg_cache[5], s->kim_address_mode ? "AD" : "DA",
           s->kim_panel_addr, s->kim_saved_pc, s->kim_running_user ? " run" : "");
    printf(" PC%04X A%02X X%02X Y%02X SP%02X P%02X cyc %llu\n", s->cpu->PC, s->cpu->A,
           s->cpu->X, s->cpu->Y, s->cpu->SP, s->cpu->P,
           (unsigned long long)s->cpu->cycle_count);
}

/* The tape parameters as the monitor keeps them ($17F5-$17F9). */
static void tape_params(Kim1State *s, uint16_t start, uint16_t end, uint8_t id) {
    s->rriot_002->ram[0x35] = (uint8_t)start;
    s->rriot_002->ram[0x36] = (uint8_t)(start >> 8);
    s->rriot_002->ram[0x37] = (uint8_t)end;
    s->rriot_002->ram[0x38] = (uint8_t)(end >> 8);
    s->rriot_002->ram[0x39] = id;
}

/* DUMPT ($1800) or LOADT ($1873) as the program would call it. */
static void tape_op(Kim1State *s, uint16_t entry) {
    s->cpu->PC = entry;
    frame(s);
}

static bool tape_ok_flag(Kim1State *s) { return s->ram[0xFA] == 0 && s->ram[0xFB] == 0; }
static bool tape_failed(Kim1State *s) { return s->ram[0xFA] == 0xFF && s->ram[0xFB] == 0xFF; }

/* The whole scenario: with `verbose` the hashes along the way, so two builds
 * can be compared; the checks either way. */
static void scenario(bool verbose) {
    MosConfig c = cfg_for();
    Kim1State *s = kim1_create(&c);
    CHECK(s && s->core);
    if (verbose) report(s, "reset");
    frames(s, 30);
    if (verbose) report(s, "30");
    CHECK(s->ram[0x14] >= 2);                 /* the timer interrupts */
    CHECK(s->ram[0x12] == 0x00 && s->ram[0x13] == 0x00);  /* AK: none, GETKEY: $15 */

    /* the panel: AD 0300, DA, two bytes entered, + */
    press(s, KIM1_ACT_AD);
    press_hex(s, "0300");
    CHECK(s->kim_address_mode && s->kim_panel_addr == 0x0300);
    press(s, KIM1_ACT_DA);
    press_hex(s, "a5");
    CHECK(s->ram[0x300] == 0xA5 && !s->kim_address_mode);
    press(s, KIM1_ACT_PLUS);
    press_hex(s, "3c");
    CHECK(s->ram[0x301] == 0x3C && s->kim_panel_addr == 0x0301);
    CHECK(s->seg_cache[0] == kim1_hex_to_segments(0x0) &&
          s->seg_cache[3] == kim1_hex_to_segments(0x1) &&
          s->seg_cache[5] == kim1_hex_to_segments(0xC));
    if (verbose) report(s, "panel");

    /* a ROM byte shown: AD 1900 */
    press(s, KIM1_ACT_AD);
    press_hex(s, "1900");
    CHECK(s->ram[0xF9] == rom003[0x100]);
    if (verbose) report(s, "rom");

    /* PC, GO at the loop (the display blanks), ST (the NMI), RS */
    press(s, KIM1_ACT_PC);
    CHECK(s->kim_address_mode);
    press(s, KIM1_ACT_AD);
    press_hex(s, "1d0a");
    press(s, KIM1_ACT_GO);
    CHECK(s->kim_running_user && s->kim_saved_pc == 0x1D0A);
    CHECK(!s->seg_cache[0] && !s->seg_cache[5]);
    press_hex(s, "7");                        /* ignored while it runs */
    CHECK(s->kim_panel_addr == 0x1D0A);
    if (verbose) report(s, "go");
    uint8_t nmis = s->ram[0x15];
    press(s, KIM1_ACT_ST);
    CHECK(!s->kim_running_user && s->ram[0x15] == (uint8_t)(nmis + 1));
    if (verbose) report(s, "st");
    press(s, KIM1_ACT_RS);
    CHECK(s->kim_address_mode && s->ram[0x15] == (uint8_t)(nmis + 1));
    frames(s, 10);
    if (verbose) report(s, "rs");

    /* tape: no file */
    tape_params(s, 0x0300, 0x033F, 0x42);
    tape_op(s, 0x1800);
    CHECK(tape_failed(s));
    /* the raw image and the WAV, saved and loaded back */
    for (unsigned i = 0; i < 0x40; i++)
        s->ram[0x300 + i] = (uint8_t)(i * 13 + 1);
    uint8_t want[0x40];
    memcpy(want, s->ram + 0x300, sizeof want);
    static const char *const files[] = { "kim-tape.kim", "kim-tape.wav" };
    for (int f = 0; f < 2; f++) {
        c.tape_path = files[f];
        memcpy(s->ram + 0x300, want, sizeof want);
        tape_params(s, 0x0300, 0x033F, 0x42);
        tape_op(s, 0x1800);
        CHECK(tape_ok_flag(s));
        if (verbose) { printf("%-10s", files[f]); hash_file("file", files[f]); printf("\n"); }
        memset(s->ram + 0x300, 0, 0x40);
        tape_params(s, 0, 0, 0x42);
        tape_op(s, 0x1873);
        CHECK(tape_ok_flag(s) && !memcmp(s->ram + 0x300, want, sizeof want));
        tape_params(s, 0, 0, 0x43);           /* another ID */
        tape_op(s, 0x1873);
        CHECK(tape_failed(s));
        memset(s->ram + 0x300, 0, 0x40);      /* ID $FF: to the address asked */
        tape_params(s, 0x0380, 0, 0xFF);
        tape_op(s, 0x1873);
        CHECK(tape_ok_flag(s) && !memcmp(s->ram + 0x380, want, sizeof want));
        if (verbose) report(s, files[f]);
    }
    c.tape_path = NULL;

    /* the monitor's view: ROM, RIOT RAM, RAM; not the RIOTs' registers */
    uint8_t v;
    CHECK(kim1_mon_read(s, 0x1900, &v) && v == rom003[0x100]);
    CHECK(kim1_mon_read(s, 0x1F1F, &v) && v == rom002[0x31F]);    /* a trap, as ROM */
    CHECK(!kim1_mon_read(s, 0x1740, &v));
    CHECK(kim1_mon_write(s, 0x17C1, 0x66) && s->rriot_002->ram[1] == 0x66);
    CHECK(!kim1_mon_write(s, 0x1C00, 0));
    CHECK(kim1_mon_read(s, 0x2300, &v) && v == s->ram[0x300]);    /* a mirror */

    /* the screen is the panel */
    const GemuBitmap *b = gemu_screen_render(s->core->screen);
    CHECK(b->width == KIM1_FB_WIDTH && b->height == KIM1_FB_HEIGHT &&
          !memcmp(b->pix, kim1_fb(s), sizeof s->fb));

    /* state: round trip; another board runs on alike */
    uint8_t *a, *bb;
    size_t na, nb;
    CHECK(gemu_machine_save_state(s->core->machine, &a, &na));
    frames(s, 20);
    CHECK(gemu_machine_load_state(s->core->machine, a, na));
    CHECK(gemu_machine_save_state(s->core->machine, &bb, &nb));
    CHECK(na == nb && !memcmp(a, bb, na));
    free(bb);
    MosConfig d = cfg_for();
    Kim1State *t = kim1_create(&d);
    CHECK(t && gemu_machine_load_state(t->core->machine, a, na));
    for (int i = 0; i < 30; i++) { frame(s); frame(t); }
    CHECK(!memcmp(s->ram, t->ram, sizeof s->ram) && s->cpu->PC == t->cpu->PC &&
          s->cpu->cycle_count == t->cpu->cycle_count &&
          !memcmp(s->seg_cache, t->seg_cache, sizeof s->seg_cache));
    free(a);
    if (verbose) report(s, "end");
    kim1_destroy(t);
    kim1_destroy(s);
}

int main(int argc, char **argv) {
    (void)argv;
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    test_config_here();
    build_standin();
    write_file("kim-003.rom", rom003, sizeof rom003);
    write_file("kim-002.rom", rom002, sizeof rom002);

    CHECK(kim1_raw_key_to_action('a') == KIM1_ACT_A && kim1_raw_key_to_action('G') == KIM1_ACT_GO &&
          kim1_raw_key_to_action('<') == KIM1_ACT_AD && !kim1_raw_key_to_action('z'));
    scenario(argc > 1);

    /* ROMs missing: no machine */
    MosConfig c = cfg_for();
    c.n_roms = 1;
    CHECK(!kim1_create(&c));
    printf("kim1_core: %u checks passed\n", checks);
    return 0;
}
