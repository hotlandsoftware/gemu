/* The Atari 400's core machine (stage T): its devices' state, with the
 * stand-in OS from tests/data/atari/standin.py.
 * Run: ninja check-atari400_core */
#include "../hardware/machine/mos/machine_atari400.c"
#include "test_env.h"
#include "data/atari/standin.h"
#include "../core/src/gemu_display_priv.h"   /* the menu bar, built for a display */
#include "gemu/menu.h"

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static const char *write_file(const char *name, const unsigned char *data, size_t len) {
    FILE *f = fopen(name, "wb");
    CHECK(f && fwrite(data, 1, len, f) == len);
    fclose(f);
    return name;
}

static const char *os_path, *cart_path, *atr_path;

static MosConfig cfg_for(bool cart, bool axlon) {
    MosConfig c;
    memset(&c, 0, sizeof c);
    c.machine = MOS_MACHINE_ATARI400;
    c.cpu = MOS_CPU_6502;
    c.display_type = GEMU_DISPLAY_NONE;
    c.mem_size = 0x4000;
    c.roms[0].path = os_path;
    c.roms[0].addr = 0xD800;
    c.n_roms = 1;
    c.cart_path = cart ? cart_path : NULL;
    c.atari810 = true;
    c.atari_disk[0].path = atr_path;     /* D1: */
    c.axlon1056 = axlon;
    c.generic_keyboard = true;
    return c;
}

static void steps(Atari400State *s, int n) {
    for (int i = 0; i < n; i++) a400_insn(s);
}

static bool same_bytes(const uint8_t *a, size_t na, const uint8_t *b, size_t nb) {
    return na == nb && !memcmp(a, b, na);
}

static bool same_machine(const Atari400State *a, const Atari400State *b) {
    return a->cpu.PC == b->cpu.PC && a->cpu.A == b->cpu.A && a->cpu.X == b->cpu.X &&
           a->cpu.Y == b->cpu.Y && a->cpu.SP == b->cpu.SP && a->cpu.P == b->cpu.P &&
           a->cpu.cycle_count == b->cpu.cycle_count &&
           !memcmp(a->ram, b->ram, sizeof a->ram) &&
           !memcmp(&a->pokey, &b->pokey, sizeof a->pokey) &&
           a->antic.nmien == b->antic.nmien && a->antic.dlist == b->antic.dlist &&
           !memcmp(a->antic.pixels, b->antic.pixels, sizeof a->antic.pixels) &&
           !memcmp(a->antic.pixels_argb, b->antic.pixels_argb, sizeof a->antic.pixels_argb) &&
           a->axlon_bank == b->axlon_bank && a->cart.bank == b->cart.bank &&
           (!a->axlon_ram || !memcmp(a->axlon_ram, b->axlon_ram,
                                     (size_t)A400_AXLON_EXT_BANKS * A400_AXLON_BANK_SIZE));
}

/* One SIO request to the 810s, as the OS's SIO routine is entered: the
 * device control block, a JSR's return address ($1235) on the stack, PC at
 * $E459.  The status the trap hands back. */
static uint8_t sio(Atari400State *s, uint8_t unit, uint8_t cmd, uint16_t buf,
                   uint16_t count, uint16_t aux) {
    s->ram[0x0300] = 0x31;                       /* DDEVIC: disk */
    s->ram[0x0301] = unit;                       /* DUNIT */
    s->ram[0x0302] = cmd;                        /* DCOMND */
    s->ram[0x0304] = (uint8_t)buf;   s->ram[0x0305] = (uint8_t)(buf >> 8);
    s->ram[0x0308] = (uint8_t)count; s->ram[0x0309] = (uint8_t)(count >> 8);
    s->ram[0x030A] = (uint8_t)aux;   s->ram[0x030B] = (uint8_t)(aux >> 8);
    s->cpu.SP = 0xFD;
    s->ram[0x01FE] = 0x34;
    s->ram[0x01FF] = 0x12;
    s->cpu.PC = 0xE459;
    CHECK(a400_sio_service(s));
    CHECK(s->cpu.PC == 0x1235);                  /* back to the caller */
    return s->ram[0x0303];                       /* DSTATS */
}

/* The submenu of m whose label starts with prefix, or NULL. */
static const GemuMenu *submenu_of(const GemuMenu *m, const char *prefix) {
    for (int i = 0; m && i < m->n; i++)
        if (m->items[i].type == GEMU_MENU_SUBMENU &&
            !strncmp(m->items[i].label, prefix, strlen(prefix)))
            return m->items[i].submenu;
    return NULL;
}

static bool has_item(const GemuMenu *m, const char *label) {
    for (int i = 0; m && i < m->n; i++)
        if (!strcmp(m->items[i].label, label)) return true;
    return false;
}

/* A blank single-density ATR of `sectors` 128-byte sectors. */
static const char *blank_atr(const char *name, unsigned sectors) {
    size_t bytes = (size_t)sectors * 128u;
    unsigned char *img = calloc(1, 16 + bytes);
    CHECK(img);
    img[0] = 0x96; img[1] = 0x02;
    img[2] = (unsigned char)(bytes / 16); img[3] = (unsigned char)(bytes / 16 >> 8);
    img[4] = 128;
    const char *path = write_file(name, img, 16 + bytes);
    free(img);
    return path;
}

/* Sector `sec` (single density) of the image file, as written back. */
static void file_sector(const char *path, unsigned sec, uint8_t out[128]) {
    FILE *f = fopen(path, "rb");
    CHECK(f && fseek(f, 16 + (long)(sec - 1) * 128, SEEK_SET) == 0 &&
          fread(out, 1, 128, f) == 128);
    fclose(f);
}

/* The 810s: D1: to D8:, sector writes through to the image (not with
 * snapshot=on, nor to a write-protected disk), status, format. */
static void drives_checks(void) {
    const char *blank = blank_atr("core-blank.atr", 10);
    uint8_t got[128], pat[128];
    for (int i = 0; i < 128; i++) pat[i] = (uint8_t)(i * 7 + 1);

    MosConfig c = cfg_for(false, false);
    c.atari_drives = 3;                          /* D1: to D3: */
    c.atari_disk[1].path = blank;                /* D2: */
    Atari400State *s = atari400_create(&c);
    CHECK(s && s->sio.drive[2].present && !s->sio.drive[3].present &&
          s->sio.drive[0].data && s->sio.drive[1].data && !s->sio.drive[2].data);

    /* status: motor on, not write-protected, single density */
    CHECK(sio(s, 2, 'S', 0x2000, 4, 0) == 0x01);
    CHECK(s->ram[0x2000] == 0x10 && s->ram[0x2002] == 0xE0);
    /* a sector written goes to the file, and reads back */
    memcpy(s->ram + 0x2000, pat, 128);
    CHECK(sio(s, 2, 'W', 0x2000, 128, 5) == 0x01);
    CHECK(sio(s, 2, 'R', 0x3000, 128, 5) == 0x01 && !memcmp(s->ram + 0x3000, pat, 128));
    file_sector(blank, 5, got);
    CHECK(!memcmp(got, pat, 128));
    CHECK(sio(s, 2, 'P', 0x2000, 128, 6) == 0x01);       /* put: the same, unverified */
    /* errors: no such sector; no disk, as no drive (the OS then boots
     * the cartridge, BASIC or Memo Pad); no such command */
    CHECK(sio(s, 2, 'R', 0x3000, 128, 11) == 0x90);
    CHECK(sio(s, 3, 'R', 0x3000, 128, 1) == 0x8A);
    CHECK(sio(s, 3, 'S', 0x2000, 4, 0) == 0x8A);
    CHECK(sio(s, 4, 'S', 0x2000, 4, 0) == 0x8A);
    CHECK(sio(s, 2, 'X', 0x2000, 128, 1) == 0x8B);
    /* format: every sector blank, no bad sectors ($FF list) */
    CHECK(sio(s, 2, '!', 0x2000, 128, 0) == 0x01 && s->ram[0x2000] == 0xFF && s->ram[0x207F] == 0xFF);
    file_sector(blank, 5, got);
    CHECK(got[0] == 0 && got[127] == 0);
    atari400_destroy(s);

    /* write-protected (readonly=on): refused, as the drive refuses it */
    c.atari_disk[1].readonly = true;
    s = atari400_create(&c);
    CHECK(s);
    CHECK(sio(s, 2, 'S', 0x2000, 4, 0) == 0x01 && (s->ram[0x2000] & 0x08));
    memcpy(s->ram + 0x2000, pat, 128);
    CHECK(sio(s, 2, 'W', 0x2000, 128, 5) == 0x90);
    CHECK(sio(s, 2, '!', 0x2000, 128, 0) == 0x90);
    atari400_destroy(s);

    /* snapshot=on: written in memory, the file untouched */
    c.atari_disk[1].readonly = false;
    c.atari_disk[1].snapshot = true;
    s = atari400_create(&c);
    CHECK(s);
    memcpy(s->ram + 0x2000, pat, 128);
    CHECK(sio(s, 2, 'W', 0x2000, 128, 5) == 0x01);
    CHECK(sio(s, 2, 'R', 0x3000, 128, 5) == 0x01 && !memcmp(s->ram + 0x3000, pat, 128));
    file_sector(blank, 5, got);
    CHECK(got[0] == 0);
    atari400_destroy(s);

    /* while it runs: the bays d1-d8, an 810 plugged in and out */
    c = cfg_for(false, false);
    s = atari400_create(&c);
    CHECK(s);
    int bays = 0, d4 = -1;
    for (int i = 0; i < gemu_monitor_input_port_count(s->monitor); i++) {
        const GemuInputPort *p = gemu_monitor_input_port_get(s->monitor, i);
        if (!p->storage) continue;
        bays++;
        if (!strcmp(p->name, "d4")) d4 = i;
    }
    CHECK(bays == 8 && d4 >= 0);
    const GemuInputPort *bay = gemu_monitor_input_port_get(s->monitor, d4);
    CHECK(!bay->driver[0] && !strcmp(bay->media, "floppy3") && !s->sio.drive[3].present);
    char err[200];
    CHECK(a400_drive_change(&s->sio.drive[3], blank, err, sizeof err) == GEMU_MEDIA_ERR);  /* no drive */
    gemu_monitor_enqueue_command(s->monitor, "device_add atari810,bus=d4");
    while (gemu_monitor_poll(s->monitor) != GEMU_MON_NONE) {}
    CHECK(s->sio.drive[3].present && !strcmp(bay->driver, "atari810"));
    CHECK(sio(s, 4, 'S', 0x2000, 4, 0) == 0x8A);                /* no disk yet */
    CHECK(a400_drive_change(&s->sio.drive[3], blank, err, sizeof err) == GEMU_MEDIA_OK);
    CHECK(sio(s, 4, 'R', 0x3000, 128, 1) == 0x01);
    /* the menus: Blocks > Add drive..., the drives' slots (not an empty
     * bay's) with Remove drive; the bays aren't Input's */
    GemuDisplay disp = { .monitor = s->monitor };
    GemuMenu *bar = gemu_display_build_menubar(&disp);
    const GemuMenu *blocks = submenu_of(bar, "Blocks");
    CHECK(has_item(blocks, "Add drive..."));
    CHECK(submenu_of(blocks, "floppy0:") && submenu_of(blocks, "floppy3:") &&
          !submenu_of(blocks, "floppy1:"));
    CHECK(has_item(submenu_of(blocks, "floppy3:"), "Remove drive"));
    CHECK(submenu_of(bar, "Input") && !submenu_of(submenu_of(bar, "Input"), "D1:"));
    gemu_menu_free(bar);
    gemu_monitor_enqueue_command(s->monitor, "device_del d4");
    while (gemu_monitor_poll(s->monitor) != GEMU_MON_NONE) {}
    CHECK(!s->sio.drive[3].present && !s->sio.drive[3].data && !bay->driver[0]);
    CHECK(sio(s, 4, 'S', 0x2000, 4, 0) == 0x8A);                /* gone, disk and all */
    atari400_destroy(s);

    /* the eighth drive is the last */
    c = cfg_for(false, false);
    c.atari_drives = MOS_ATARI_MAX_DRIVES;
    c.atari_disk[7].path = blank;
    s = atari400_create(&c);
    CHECK(s && s->sio.drive[7].present && s->sio.drive[7].data);
    CHECK(sio(s, 8, 'S', 0x2000, 4, 0) == 0x01);
    CHECK(sio(s, 9, 'S', 0x2000, 4, 0) == 0x8A);
    atari400_destroy(s);
    remove(blank);
}

/* POKEY's timers on its own clocks (AUDCTL): a period in CPU cycles. */
static void pokey_checks(void) {
    static const struct { uint8_t audctl, audf0, audf1; int timer; uint32_t period; } t[] = {
        { 0x00, 9, 0, 0, 10u * 28u },             /* 64 kHz */
        { 0x01, 9, 0, 0, 10u * 114u },            /* 15 kHz */
        { 0x40, 9, 0, 0, 9u + 4u },               /* channel 1 at 1.79 MHz */
        { 0x10, 0x34, 0x12, 1, 0x1235u * 28u },   /* 1+2 joined, 64 kHz */
        { 0x50, 0x34, 0x12, 1, 0x1234u + 7u },    /* 1+2 joined, 1.79 MHz */
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        Pokey p;
        pokey_init(&p);
        pokey_write(&p, 0x08, t[i].audctl);
        pokey_write(&p, 0x00, t[i].audf0);
        pokey_write(&p, 0x02, t[i].audf1);
        uint8_t bit = t[i].timer ? POKEY_IRQ_TIMER2 : POKEY_IRQ_TIMER1;
        pokey_write(&p, 0x0E, bit);               /* IRQEN */
        pokey_write(&p, 0x09, 0);                 /* STIMER */
        pokey_run(&p, t[i].period - 1);
        CHECK(!(p.irq_pending & bit));
        pokey_run(&p, 1);
        CHECK(p.irq_pending & bit);
        /* the next one a period on, however the cycles come */
        pokey_write(&p, 0x0E, 0);
        pokey_write(&p, 0x0E, bit);
        for (uint32_t n = 0; n + 3 < t[i].period; n += 3) pokey_run(&p, 3);
        CHECK(!(p.irq_pending & bit));
        pokey_run(&p, 3);
        CHECK(p.irq_pending & bit);
    }
}

/* ANTIC's beam: a line begins once; the VBI's NMI on its line when NMIEN
 * has it; WSYNC is taken once; the frame ends after lines_total lines. */
static void beam_checks(void) {
    static uint8_t mem[0x10000];
    Antic a;
    antic_init(&a, (AnticMemRead)NULL, mem, false);
    a.mem = NULL;
    a.dmactl = 0;                                 /* no display list DMA: no reads */
    AnticLine l;
    int frames = 0, nmis = 0;
    antic_reg_write(&a, 0x0E, ANTIC_NMI_VBI);
    for (int i = 0; i < ANTIC_LINES_NTSC; i++) {
        CHECK(antic_line_begin(&a, &l) && l.cpu_cycles == ANTIC_CYCLES_PER_LINE);
        CHECK(!antic_line_begin(&a, &l));
        if (l.nmi) { nmis++; CHECK(a.scanline == ANTIC_VBI_LINE); }
        CHECK(antic_reg_read(&a, 0x0B) == (uint8_t)(a.scanline >> 1));   /* VCOUNT */
        frames += antic_line_end(&a);
    }
    CHECK(frames == 1 && nmis == 1 && a.scanline == 0 && (a.nmist & ANTIC_NMI_VBI));
    antic_reg_write(&a, 0x0A, 0);                 /* WSYNC */
    CHECK(antic_take_wsync(&a) && !antic_take_wsync(&a));
}

/* A Maxflash 1 Mbit cartridge (CAR type 41): 16 banks of 8K at $A000; CCTL
 * $D500-$D51F picks the bank (bit 4 switches it off), the rest of the page
 * isn't its. */
static void cart_checks(void) {
    size_t n = 16 + 0x20000;
    unsigned char *img = calloc(1, n);
    CHECK(img);
    memcpy(img, "CART", 4);
    img[7] = 41;
    for (int b = 0; b < 16; b++) memset(img + 16 + b * 0x2000, 0x40 + b, 0x2000);
    const char *path = write_file("core-maxflash.car", img, n);
    free(img);
    MosConfig c = cfg_for(false, false);
    c.cart_path = path;
    Atari400State *s = atari400_create(&c);
    CHECK(s && a400_cart_banked(&s->cart));
    CHECK(a400_read(0xA000, s) == 0x40 && a400_read(0xBFFF, s) == 0x40);
    a400_write(0xD503, 0, s);
    CHECK(s->cart.bank == 3 && a400_read(0xA123, s) == 0x43);
    uint8_t v;
    CHECK(a400_mon_read(s, 0xA123, &v) && v == 0x43);
    a400_read(0xD523, s);                         /* not the 1 Mbit cartridge's */
    CHECK(s->cart.bank == 3 && s->cart.enabled);
    a400_read(0xD51F, s);                         /* bank 15, switched off */
    CHECK(s->cart.bank == 15 && !s->cart.enabled && a400_read(0xA000, s) == 0xFF);
    char st[96];
    a400_cart_status(&s->cart, st, sizeof st);
    CHECK(!strcmp(st, "128K Maxflash cartridge at $A000, bank 15 (disabled)"));
    a400_reset(s);
    CHECK(s->cart.bank == 0 && s->cart.enabled && a400_read(0xA000, s) == 0x40);
    atari400_destroy(s);
    remove(path);
}

int main(void) {
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    os_path = write_file("core-os.rom", a400_standin_os, sizeof a400_standin_os);
    cart_path = write_file("core-cart.rom", a400_standin_cart, sizeof a400_standin_cart);
    atr_path = write_file("core-disk.atr", a400_standin_atr, sizeof a400_standin_atr);
    MosConfig c1 = cfg_for(true, true), c2 = cfg_for(true, true), c3 = cfg_for(false, true),
              c4 = cfg_for(true, false);

    Atari400State *s = atari400_create(&c1);
    CHECK(s && s->core && s->core->machine && s->core->axlon && s->core->fdd);
    steps(s, 200000);
    antic_render_frame(&s->antic);
    /* the OS ran: the cartridge's line, Axlon's markers, the SIO read */
    CHECK(s->ram[0x2000 + 40] == 0x30 && s->ram[0x2000 + 86] == 0x5C);
    CHECK(s->ram[0x2050] == 0x11 && s->ram[0x2051] == 0xA5 && s->ram[0x2052] == 0x5A);
    CHECK(s->ram[0x2054] == 0x01 && s->ram[0x2000 + 120] == 1);
    /* the monitor's view is the bus's, without its side effects: the same
     * bytes outside open bus and the I/O pages (the cartridge, Axlon's bank, the OS),
     * none inside; writes to RAM and Axlon's bank only */
    uint8_t bank0 = s->axlon_bank;
    a400_write(0xCFFF, 5, s);                    /* an Axlon bank in the window */
    bool same_view = true;
    for (uint32_t addr = 0; addr < 0x10000u; addr++) {
        uint8_t v;
        bool none = addr >= 0xC000u && addr < 0xD800u;   /* open bus, I/O */
        bool got = a400_mon_read(s, addr, &v);
        same_view &= none ? !got : got && v == a400_read((uint16_t)addr, s);
    }
    CHECK(same_view && s->axlon_bank == 5);
    uint8_t keep = s->axlon_ram[4 * A400_AXLON_BANK_SIZE];
    CHECK(a400_mon_write(s, 0x2000, s->ram[0x2000]) && a400_mon_write(s, 0x4000, 0x5A));
    CHECK(s->axlon_ram[4 * A400_AXLON_BANK_SIZE] == 0x5A);
    s->axlon_ram[4 * A400_AXLON_BANK_SIZE] = keep;
    CHECK(!a400_mon_write(s, 0xA000, 0) && !a400_mon_write(s, 0xD800, 0) &&
          !a400_mon_write(s, 0xD400, 0) && !a400_mon_write(s, 0xCFFF, 0));
    CHECK(s->axlon_bank == 5);                   /* the monitor's write selected nothing */
    a400_write(0xCFFF, bank0, s);
    /* the text view: the display list's 12 mode 2 rows from $2000, then 2
     * of mode 6 (every other column) */
    uint8_t codes[24 * 40];
    CHECK(antic_text_rows(&s->antic, codes, 24, 40) == 14);
    CHECK(!memcmp(codes, s->ram + 0x2000, 12 * 40));
    CHECK(codes[12 * 40 + 2] == s->ram[0x2000 + 480 + 1] && codes[12 * 40 + 3] == 0);

    /* save, run on, load: back where it was; save again: the same bytes */
    uint8_t *a, *b;
    size_t na, nb;
    CHECK(gemu_machine_save_state(s->core->machine, &a, &na));
    uint64_t cyc = s->cpu.cycle_count;
    uint8_t bank = s->axlon_bank;
    s->antic.colbk ^= 0x0E;
    steps(s, 30000);
    antic_render_frame(&s->antic);
    CHECK(s->cpu.cycle_count != cyc);
    CHECK(gemu_machine_load_state(s->core->machine, a, na));
    CHECK(s->cpu.cycle_count == cyc && s->axlon_bank == bank);
    CHECK(gemu_machine_save_state(s->core->machine, &b, &nb));
    CHECK(same_bytes(a, na, b, nb));
    free(b);

    /* another machine with the same cartridge and Axlon: loads it (the ARGB
     * frame worked out again) and runs on exactly as the first */
    Atari400State *t = atari400_create(&c2);
    CHECK(t);
    steps(t, 777);
    t->axlon_ram[12345] = 0x77;
    CHECK(gemu_machine_load_state(t->core->machine, a, na));
    CHECK(same_machine(s, t));
    steps(s, 100000);
    steps(t, 100000);
    CHECK(same_machine(s, t));

    /* no cartridge, or no Axlon: refused, untouched */
    Atari400State *u = atari400_create(&c3);
    CHECK(u);
    steps(u, 500);
    uint64_t ucyc = u->cpu.cycle_count;
    CHECK(!gemu_machine_load_state(u->core->machine, a, na));
    CHECK(strstr(gemu_machine_error(u->core->machine), "cartridge"));
    CHECK(u->cpu.cycle_count == ucyc);
    Atari400State *v = atari400_create(&c4);
    CHECK(v && !v->core->axlon);
    CHECK(!gemu_machine_load_state(v->core->machine, a, na));
    free(a);

    /* T3: frames through the scheduler are the instructions a second
     * machine steps by hand; the machine's time is the CPU's cycles at its
     * clock; a frame is 262 lines of 114 cycles */
    MosConfig c5 = cfg_for(true, false), c6 = cfg_for(true, false);
    Atari400State *f = atari400_create(&c5), *g = atari400_create(&c6);
    CHECK(f && g);
    GemuTime t0 = gemu_machine_time(f->core->machine);
    uint64_t c0 = f->cpu.cycle_count, fr0 = f->frame;
    uint64_t sf0 = gemu_screen_frame_number(a400_screen(f));
    for (int i = 0; i < 100; i++) a400_run_frame(f);
    CHECK(f->frame == fr0 + 100 && !f->core->stopped && f->antic.scanline == 0);
    /* T4: ANTIC's screen began each of those frames, and shows its picture */
    CHECK(gemu_screen_frame_number(a400_screen(f)) == sf0 + 100);
    const GemuBitmap *bmp = gemu_screen_render(a400_screen(f));
    CHECK(bmp->width == ANTIC_FB_W && bmp->height == ANTIC_FB_H);
    bool same = true;
    for (int y = 0; y < ANTIC_FB_H; y++)
        same &= !memcmp(bmp->pix + y * bmp->stride, f->antic.pixels_argb + y * ANTIC_FB_W,
                        ANTIC_FB_W * sizeof(uint32_t));
    CHECK(same);
    int vpos = gemu_screen_vpos(a400_screen(f));
    CHECK(vpos >= 0 && vpos < f->antic.lines_total);
    CHECK(f->ram[0x80] >= 99);                           /* the stand-in OS's VBI count */
    while (g->cpu.insn_count < f->cpu.insn_count) a400_insn(g);
    CHECK(g->cpu.cycle_count == f->cpu.cycle_count && g->cpu.PC == f->cpu.PC && g->frame == f->frame);
    CHECK(same_machine(f, g));
    uint64_t ran = f->cpu.cycle_count - c0;
    GemuTime took = gemu_machine_time(f->core->machine) - t0;
    GemuTime want = gemu_clocks((uint64_t)ATARI400_CPU_HZ_NTSC, ran);
    CHECK(took + 1000 >= want && took <= want + 1000);
    CHECK(ran >= 100u * 262u * 114u && ran < 100u * 262u * 114u + 300u);
    /* a pause stops the run after an instruction, mid-frame; the beam is
     * where stepping the same instructions puts it (the next run carries on
     * from there, not from line 0) */
    uint64_t fr1 = f->frame;
    for (int i = 0; i < 40; i++) a400_insn(f);
    gemu_monitor_pause(f->monitor);
    a400_run_frame(f);
    CHECK(f->core->stopped && f->frame == fr1 && f->antic.scanline > 0);
    while (g->cpu.insn_count < f->cpu.insn_count) a400_insn(g);
    CHECK(g->antic.scanline == f->antic.scanline && g->line_end == f->line_end && same_machine(f, g));
    /* a watchpoint stops the run after the CPU's access, mid-frame: the
     * stand-in OS's VBI counts frames at $80 (and its main loop reads it) */
    CHECK(gemu_monitor_enqueue_command(f->monitor, "watch 80"));
    CHECK(gemu_monitor_enqueue_command(f->monitor, "cont"));
    while (gemu_monitor_poll(f->monitor) != GEMU_MON_NONE) {}
    CHECK(!gemu_monitor_is_paused(f->monitor));
    fr1 = f->frame;
    a400_run_frame(f);
    CHECK(f->core->stopped && gemu_monitor_is_paused(f->monitor) && f->frame == fr1);
    CHECK(gemu_monitor_enqueue_command(f->monitor, "delete"));
    CHECK(gemu_monitor_enqueue_command(f->monitor, "wwatch 80"));
    CHECK(gemu_monitor_enqueue_command(f->monitor, "cont"));
    while (gemu_monitor_poll(f->monitor) != GEMU_MON_NONE) {}
    uint8_t vbi0 = f->ram[0x80];
    a400_run_frame(f);
    CHECK(f->core->stopped && gemu_monitor_is_paused(f->monitor));
    CHECK(f->ram[0x80] == (uint8_t)(vbi0 + 1) && f->antic.scanline == ANTIC_VBI_LINE);
    CHECK(gemu_monitor_enqueue_command(f->monitor, "delete"));
    CHECK(gemu_monitor_enqueue_command(f->monitor, "cont"));
    while (gemu_monitor_poll(f->monitor) != GEMU_MON_NONE) {}
    fr1 = f->frame;
    a400_run_frame(f);
    CHECK(!f->core->stopped && f->frame == fr1 + 1);
    atari400_destroy(g);
    atari400_destroy(f);

    /* T7: the 400 has no settings: any is refused */
    MosConfig cb = cfg_for(false, false);
    cb.machine_opts = "frame_irq";
    CHECK(!atari400_create(&cb));

    atari400_destroy(v);
    atari400_destroy(u);
    atari400_destroy(t);
    atari400_destroy(s);
    drives_checks();
    pokey_checks();
    beam_checks();
    cart_checks();
    remove(os_path);
    remove(cart_path);
    remove(atr_path);
    printf("atari400_core: %u checks passed\n", checks);
    return 0;
}
