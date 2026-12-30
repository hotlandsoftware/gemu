/* The IBM 5150 on the core, with a stand-in for its BIOS ROM built below
 * (no IBM ROM needed).  Run: ninja check-ibm5150_core
 *
 * From reset the stand-in sets up the 8259 (IRQ 0 and 1 unmasked), PIT
 * channel 0 (count 4000h, IRQ 0) and channel 2 (a tone), reads the DIP
 * switches through the 8255, holds the keyboard clock low to reset it,
 * starts the speaker, writes "CGA" at B800:0 and "MDA" at B000:0 and
 * counts in a loop.  Its IRQ 0 counts ticks; its IRQ 1 keeps the scan
 * codes it reads.  RAM at 0000:0500: ticks (word), the scan codes' count
 * and 16 codes, at 0520 SW1 and SW2's two nibbles, at 0524 the loop's
 * counter.  The source, for NASM (org E000h, at F000:E000; the reset
 * vector at F000:FFF0 is JMP F000:E000):
 *
 * start:  cli
 *         xor ax,ax
 *         mov ss,ax
 *         mov sp,0x7000
 *         mov ds,ax
 *         mov word [8*4],irq0
 *         mov word [8*4+2],0xF000
 *         mov word [9*4],irq1
 *         mov word [9*4+2],0xF000
 *         mov al,0x13
 *         out 0x20,al
 *         mov al,0x08
 *         out 0x21,al
 *         mov al,0x09
 *         out 0x21,al
 *         mov al,0xFC
 *         out 0x21,al
 *         mov al,0x34
 *         out 0x43,al
 *         xor al,al
 *         out 0x40,al
 *         mov al,0x40
 *         out 0x40,al
 *         mov al,0xB6
 *         out 0x43,al
 *         mov ax,1193
 *         out 0x42,al
 *         mov al,ah
 *         out 0x42,al
 *         mov al,0x99
 *         out 0x63,al
 *         mov al,0xC4
 *         out 0x61,al
 *         in al,0x60
 *         mov [0x520],al
 *         in al,0x62
 *         and al,0x0F
 *         mov [0x521],al
 *         mov al,0xC0
 *         out 0x61,al
 *         in al,0x62
 *         and al,0x0F
 *         mov [0x522],al
 *         mov al,0x08
 *         out 0x61,al
 *         mov cx,0x1000
 * .hold:  loop .hold
 *         mov al,0x4B
 *         out 0x61,al
 *         mov dx,0x3D8
 *         mov al,0x29
 *         out dx,al
 *         mov dx,0x3B8
 *         out dx,al
 *         mov ax,0xB800
 *         mov es,ax
 *         mov word [es:0],0x1F43
 *         mov word [es:2],0x1F47
 *         mov word [es:4],0x1F41
 *         mov ax,0xB000
 *         mov es,ax
 *         mov word [es:0],0x074D
 *         mov word [es:2],0x0744
 *         mov word [es:4],0x0741
 *         sti
 * main:   inc word [0x524]
 *         jmp main
 * irq0:   push ax
 *         push ds
 *         xor ax,ax
 *         mov ds,ax
 *         inc word [0x500]
 *         mov al,0x20
 *         out 0x20,al
 *         pop ds
 *         pop ax
 *         iret
 * irq1:   push ax
 *         push bx
 *         push ds
 *         xor ax,ax
 *         mov ds,ax
 *         in al,0x60
 *         xor bx,bx
 *         mov bl,[0x502]
 *         and bl,0x0F
 *         mov [0x503+bx],al
 *         inc byte [0x502]
 *         in al,0x61
 *         mov ah,al
 *         or al,0x80
 *         out 0x61,al
 *         mov al,ah
 *         out 0x61,al
 *         mov al,0x20
 *         out 0x20,al
 *         pop ds
 *         pop bx
 *         pop ax
 *         iret
 */
#include "../hardware/machine/x86/machine_ibm5150.c"
#include "xt_keys.h"
#include "test_env.h"
#include "gemu/sha256.h"

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static const uint8_t standin_code[] = {
    0xFA, 0x31, 0xC0, 0x8E, 0xD0, 0xBC, 0x00, 0x70, 0x8E, 0xD8, 0xC7, 0x06,
    0x20, 0x00, 0xBC, 0xE0, 0xC7, 0x06, 0x22, 0x00, 0x00, 0xF0, 0xC7, 0x06,
    0x24, 0x00, 0xCD, 0xE0, 0xC7, 0x06, 0x26, 0x00, 0x00, 0xF0, 0xB0, 0x13,
    0xE6, 0x20, 0xB0, 0x08, 0xE6, 0x21, 0xB0, 0x09, 0xE6, 0x21, 0xB0, 0xFC,
    0xE6, 0x21, 0xB0, 0x34, 0xE6, 0x43, 0x30, 0xC0, 0xE6, 0x40, 0xB0, 0x40,
    0xE6, 0x40, 0xB0, 0xB6, 0xE6, 0x43, 0xB8, 0xA9, 0x04, 0xE6, 0x42, 0x88,
    0xE0, 0xE6, 0x42, 0xB0, 0x99, 0xE6, 0x63, 0xB0, 0xC4, 0xE6, 0x61, 0xE4,
    0x60, 0xA2, 0x20, 0x05, 0xE4, 0x62, 0x24, 0x0F, 0xA2, 0x21, 0x05, 0xB0,
    0xC0, 0xE6, 0x61, 0xE4, 0x62, 0x24, 0x0F, 0xA2, 0x22, 0x05, 0xB0, 0x08,
    0xE6, 0x61, 0xB9, 0x00, 0x10, 0xE2, 0xFE, 0xB0, 0x4B, 0xE6, 0x61, 0xBA,
    0xD8, 0x03, 0xB0, 0x29, 0xEE, 0xBA, 0xB8, 0x03, 0xEE, 0xB8, 0x00, 0xB8,
    0x8E, 0xC0, 0x26, 0xC7, 0x06, 0x00, 0x00, 0x43, 0x1F, 0x26, 0xC7, 0x06,
    0x02, 0x00, 0x47, 0x1F, 0x26, 0xC7, 0x06, 0x04, 0x00, 0x41, 0x1F, 0xB8,
    0x00, 0xB0, 0x8E, 0xC0, 0x26, 0xC7, 0x06, 0x00, 0x00, 0x4D, 0x07, 0x26,
    0xC7, 0x06, 0x02, 0x00, 0x44, 0x07, 0x26, 0xC7, 0x06, 0x04, 0x00, 0x41,
    0x07, 0xFB, 0xFF, 0x06, 0x24, 0x05, 0xEB, 0xFA, 0x50, 0x1E, 0x31, 0xC0,
    0x8E, 0xD8, 0xFF, 0x06, 0x00, 0x05, 0xB0, 0x20, 0xE6, 0x20, 0x1F, 0x58,
    0xCF, 0x50, 0x53, 0x1E, 0x31, 0xC0, 0x8E, 0xD8, 0xE4, 0x60, 0x31, 0xDB,
    0x8A, 0x1E, 0x02, 0x05, 0x80, 0xE3, 0x0F, 0x88, 0x87, 0x03, 0x05, 0xFE,
    0x06, 0x02, 0x05, 0xE4, 0x61, 0x88, 0xC4, 0x0C, 0x80, 0xE6, 0x61, 0x88,
    0xE0, 0xE6, 0x61, 0xB0, 0x20, 0xE6, 0x20, 0x1F, 0x5B, 0x58, 0xCF,
};
static uint8_t bios[IBM5150_BIOS_SIZE];

static void build_standin(void) {
    memset(bios, 0x90, sizeof bios);
    memcpy(bios, standin_code, sizeof standin_code);
    static const uint8_t reset[] = { 0xEA, 0x00, 0xE0, 0x00, 0xF0 };   /* JMP F000:E000 */
    memcpy(bios + 0x1FF0, reset, sizeof reset);
    memset(bios + 0x1FF5, 0xFF, sizeof bios - 0x1FF5);
}

static void write_file(const char *name, const uint8_t *data, size_t len) {
    FILE *f = fopen(name, "wb");
    CHECK(f && fwrite(data, 1, len, f) == len);
    fclose(f);
}

static void hash(const char *label, const void *p, size_t n) {
    uint8_t d[GEMU_SHA256_DIGEST_LEN];
    char hex[65];
    GemuSha256Ctx c;
    gemu_sha256_init(&c);
    gemu_sha256_update(&c, p, n);
    gemu_sha256_final(&c, d);
    gemu_sha256_hex(d, hex);
    printf(" %s %.12s", label, hex);
}

/* the sound, as the front end would take it */
static size_t audio_n, audio_loud;
static void capture(void *ud, const float *smp, size_t n) {
    (void)ud;
    for (size_t i = 0; i < n; i++) audio_loud += smp[i] > 0.01f || smp[i] < -0.01f;
    audio_n += n;
}

static X86Config cfg_for(X86VgaType vga, const char *opts) {
    X86Config c;
    memset(&c, 0, sizeof c);
    c.machine = X86_MACHINE_IBM5150;
    c.cpu = X86_CPU_8088;
    c.vga = vga;
    c.machine_opts = opts;
    c.ram_size = 64 * 1024;
    c.display_type = GEMU_DISPLAY_NONE;
    c.roms[0] = (X86RomLoad){ "ibm5150-standin.rom", "bios" };
    c.n_roms = 1;
    return c;
}

static Ibm5150State *create(X86Config c) {
    Ibm5150State *s = ibm5150_create(&c);
    CHECK(s);
    gemu_mixer_set_output(s->machine, IBM5150_AUDIO_HZ, 1, capture, NULL);
    return s;
}

static void frames(Ibm5150State *s, int n) { while (n-- > 0) run_frame(s); }

static uint16_t ram16(const Ibm5150State *s, uint32_t a) { return (uint16_t)(s->ram[a] | s->ram[a + 1] << 8); }
static uint8_t peek(Ibm5150State *s, uint32_t a) {
    uint8_t v = 0;
    if (!ibm5150_mon_read(s, a, &v)) fprintf(stderr, "%05X: ", (unsigned)a);
    CHECK(ibm5150_mon_read(s, a, &v));
    return v;
}

static void report(Ibm5150State *s, const char *what) {
    printf("%-8s", what);
    hash("ram", s->ram, s->ram_size);
    if (s->has_cga) hash("cga", s->cga->vram, 0x4000);
    hash("screen", gemu_screen_render(s->head_screen[0])->pix,
         (size_t)gemu_screen_render(s->head_screen[0])->width * gemu_screen_render(s->head_screen[0])->height * 4);
    printf(" ticks %u kb %u %04X:%04X cyc %llu\n", ram16(s, 0x500), s->ram[0x502], s->cpu.cs, s->cpu.ip,
           (unsigned long long)s->cycles);
}

/* the stand-in running on a board: interrupts, the keyboard, the switches */
static void boots(Ibm5150State *s, uint8_t sw1, uint8_t sw2) {
    uint64_t c0 = s->cycles;
    frames(s, 30);
    CHECK(s->cpu.cs == 0xF000 && s->cpu.ip >= 0xE0B6 && s->cpu.ip < 0xE0DE);   /* the loop or an IRQ */
    /* 4000h PIT clocks a tick: ticks over the cycles run, give or take one */
    unsigned want = (unsigned)((s->cycles - c0) / 4 / 0x4000);
    CHECK(ram16(s, 0x500) + 1u >= want && ram16(s, 0x500) <= want + 1);
    CHECK(ram16(s, 0x524) != 0);
    CHECK(s->ram[0x502] == 1 && s->ram[0x503] == 0xAA);   /* the keyboard's reset reply */
    CHECK(s->ram[0x520] == sw1);
    CHECK(s->ram[0x521] == (sw2 & 0x0F) && s->ram[0x522] == ((sw2 >> 4) & 1));
}

static void scenario(bool verbose) {
    Ibm5150State *s = create(cfg_for(X86_VGA_CGA, NULL));
    CHECK(s->ram_size == 64 * 1024 && s->has_cga && !s->has_mda && s->n_heads == 1);
    /* 64K planar, CGA 80x25; no diskettes (-nodefaults has none: none here
     * is drive A: empty, so SW1-1 is on, one drive) */
    uint8_t sw1 = s->sw1;
    CHECK((sw1 & 0x3E) == 0x2C);
    boots(s, sw1, s->sw2);
    if (verbose) report(s, "boot");

    /* the speaker: PIT channel 2 through port B bits 0-1 */
    size_t loud = audio_loud;
    frames(s, 10);
    CHECK(audio_n > 0 && audio_loud > loud);

    /* video memory: the stand-in's text, and the monitor's view of it */
    CHECK(peek(s, 0xB8000) == 'C' && peek(s, 0xB8001) == 0x1F && peek(s, 0xB8004) == 'A');
    CHECK(!ibm5150_mon_read(s, 0xB0000, &(uint8_t){0}));  /* no MDA */
    CHECK(peek(s, 0xFFFF0) == 0xEA && peek(s, 0xFE000) == 0xFA);
    CHECK(!ibm5150_mon_write(s, 0xFE000, 0));
    CHECK(ibm5150_mon_write(s, 0x600, 0x5A) && s->ram[0x600] == 0x5A);
    CHECK(!ibm5150_mon_read(s, 0xD0000, &(uint8_t){0}));  /* open bus */
    CHECK(s->cpu.read_page[0xB8] == s->cga->vram && s->cpu.read_page[0xFE] == s->bios);

    /* keys: make and break codes, paced by the keyboard */
    ibm5150_kb_queue(s, 0x1E);
    ibm5150_kb_queue(s, 0x9E);
    uint8_t code;
    bool shift;
    CHECK(xt_ascii_to_scan('B', &code, &shift) && code == 0x30 && shift);
    ibm5150_kb_queue(s, 0x2A); ibm5150_kb_queue(s, code); ibm5150_kb_queue(s, code | 0x80); ibm5150_kb_queue(s, 0xAA);
    frames(s, 10);
    static const uint8_t keys[] = { 0xAA, 0x1E, 0x9E, 0x2A, 0x30, 0xB0, 0xAA };
    CHECK(s->ram[0x502] == sizeof keys && !memcmp(s->ram + 0x503, keys, sizeof keys));
    if (verbose) report(s, "keys");

    /* the screen: CGA 80x25 text, with "CGA" in its corner */
    const GemuBitmap *b = gemu_screen_render(s->head_screen[0]);
    CHECK(b->width == IBM5150_CGA_FB_W && b->height == IBM5150_CGA_FB_H);
    bool lit = false;
    for (int y = 0; y < 16 && !lit; y++)
        for (int x = 0; x < 8; x++) lit |= b->pix[y * b->width + x] != b->pix[0];
    CHECK(lit);

    /* state: round trip; another board runs on alike */
    uint8_t *a, *bb;
    size_t na, nb;
    CHECK(gemu_machine_save_state(s->machine, &a, &na));
    frames(s, 20);
    CHECK(gemu_machine_load_state(s->machine, a, na));
    CHECK(gemu_machine_save_state(s->machine, &bb, &nb));
    CHECK(na == nb && !memcmp(a, bb, na));
    free(bb);
    Ibm5150State *t = create(cfg_for(X86_VGA_CGA, NULL));
    CHECK(gemu_machine_load_state(t->machine, a, na));
    ibm5150_kb_queue(s, 0x1F); ibm5150_kb_queue(t, 0x1F);
    for (int i = 0; i < 30; i++) { run_frame(s); run_frame(t); }
    CHECK(!memcmp(s->ram, t->ram, s->ram_size) && s->cycles == t->cycles &&
          s->cpu.cs == t->cpu.cs && s->cpu.ip == t->cpu.ip &&
          !memcmp(s->cga->vram, t->cga->vram, 0x4000));
    CHECK(s->ram[0x502] == sizeof keys + 1 && s->ram[0x503 + sizeof keys] == 0x1F);
    free(a);
    if (verbose) report(s, "end");
    ibm5150_destroy(t);
    ibm5150_destroy(s);
}

/* the monochrome cards, and both kinds at once */
static void mono(bool verbose) {
    Ibm5150State *s = create(cfg_for(X86_VGA_MDA, NULL));
    CHECK((s->sw1 & 0x30) == 0x30 && s->has_mda && !s->has_cga);
    boots(s, s->sw1, s->sw2);
    CHECK(peek(s, 0xB0000) == 'M' && peek(s, 0xB0001) == 0x07 && peek(s, 0xB1000) == 'M');   /* 4K mirrored */
    CHECK(!ibm5150_mon_read(s, 0xB8000, &(uint8_t){0}));
    const GemuBitmap *b = gemu_screen_render(s->head_screen[0]);
    CHECK(b->width == MDA_WIDTH && b->height == MDA_HEIGHT);
    if (verbose) report(s, "mda");
    ibm5150_destroy(s);

    s = create(cfg_for(X86_VGA_HERCULES, NULL));
    CHECK((s->sw1 & 0x30) == 0x30 && s->has_herc && !s->has_mda);
    boots(s, s->sw1, s->sw2);
    CHECK(peek(s, 0xB0000) == 'M' && peek(s, 0xB0004) == 'A');
    if (verbose) report(s, "herc");
    ibm5150_destroy(s);

    X86Config c = cfg_for(X86_VGA_CGA, NULL);
    c.has_vga2 = true;
    c.vga2 = X86_VGA_MDA;
    s = create(c);
    CHECK(s->n_heads == 2 && s->has_cga && s->has_mda && (s->sw1 & 0x30) == 0x20);
    boots(s, s->sw1, s->sw2);
    CHECK(peek(s, 0xB8000) == 'C' && peek(s, 0xB0000) == 'M');
    if (verbose) report(s, "dual");
    ibm5150_destroy(s);
}

/* -M ibm5150,OPTS: the switches the program reads */
static void switches(void) {
    X86Config c = cfg_for(X86_VGA_CGA, "floppy=off");
    c.ram_size = 640 * 1024;
    Ibm5150State *s = create(c);
    /* 64K planar + 15 x 32K, all the switches can say; drive A: empty */
    CHECK(s->ram_size == 544 * 1024 && s->sw2 == 15 && s->sw1 == (0x0C | 0x20));
    boots(s, s->sw1, s->sw2);
    ibm5150_destroy(s);

    s = create(cfg_for(X86_VGA_CGA, "floppies=2,ram-switch=256K,display=cga40"));
    /* 64K planar + 6 x 32K; two drives (B: added empty); CGA 40x25 */
    CHECK(s->ram_size == 64 * 1024 && s->sw2 == 6);
    CHECK(s->sw1 == (0x01 | 0x0C | 0x10 | 0x40));
    boots(s, s->sw1, s->sw2);
    ibm5150_destroy(s);

    CHECK(!ibm5150_create(&(X86Config){ .machine = X86_MACHINE_IBM5150 }));   /* no BIOS */
    /* SW1-2 follows -device 8087, unless fpu= says otherwise */
    X86Config fc = cfg_for(X86_VGA_CGA, NULL);
    fc.fpu = true;
    s = create(fc);
    CHECK(s->has_fpu && s->cpu.fpu == &s->fpu && (s->sw1 & 0x02) && s->dev_fpu);
    ibm5150_destroy(s);
    fc = cfg_for(X86_VGA_CGA, "fpu=off");
    fc.fpu = true;
    s = create(fc);
    CHECK(s->has_fpu && !(s->sw1 & 0x02));
    ibm5150_destroy(s);
    s = create(cfg_for(X86_VGA_CGA, NULL));
    CHECK(!s->has_fpu && !s->cpu.fpu && !(s->sw1 & 0x02) && !s->dev_fpu);
    ibm5150_destroy(s);
    X86Config bad = cfg_for(X86_VGA_CGA, "fpu=maybe");
    CHECK(!ibm5150_create(&bad));
    bad = cfg_for(X86_VGA_CGA, "ram-switch=8K");
    CHECK(!ibm5150_create(&bad));
    bad = cfg_for(X86_VGA_CGA, "nosuch=1");
    CHECK(!ibm5150_create(&bad));
}

int main(int argc, char **argv) {
    (void)argv;
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    test_config_here();
    build_standin();
    write_file("ibm5150-standin.rom", bios, sizeof bios);
    scenario(argc > 1);
    mono(argc > 1);
    switches();
    printf("ibm5150_core: %u checks passed\n", checks);
    return 0;
}
