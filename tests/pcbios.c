/* GEMU's ROMless PC BIOS (firmware/x86-bios) on the 8088 core, with a
 * bare bus: 1M of memory with the ROM at F0000h, a keyboard port, the
 * rest of the ports ignored.  Run: ninja check-pcbios
 *
 * From reset: POST, then INT 19h boots a diskette image whose boot sector
 * (below) prints "OK" with INT 10h, keeps INT 12h's and INT 11h's answers,
 * INT 13h AH=08h's CX and AH=02h's AX at 0000:0600 on, reads sector 2 to
 * 0000:0800 and waits in INT 16h for a key, which the test types.  Then:
 * no diskette, "No bootable device."; -boot's errors; a hard disk image's
 * geometry from its partition table; booting it with -boot c.  And the
 * VGA: POST's BIOS data and fonts, INT 10h AH=1Ah; the video BIOS alone as
 * an option ROM at C0000h, called as IBM's POST calls it.
 *
 * The boot sector, for NASM (org 7C00h):
 *   xor ax,ax / mov ds,ax / mov ss,ax / mov sp,7C00h / mov [60Ah],dl
 *   mov ax,0E4Fh / int 10h / mov ax,0E4Bh / int 10h
 *   int 12h / mov [600h],ax / int 11h / mov [602h],ax
 *   mov ah,8 / mov dl,0 / int 13h / mov [604h],cx
 *   mov ax,0201h / mov cx,2 / mov dx,0 / mov bx,800h / push ds / pop es
 *   int 13h / mov [608h],ax
 *   mov ah,0 / int 16h / mov [606h],ax / cli / hlt */
#include "pcbios.h"
#include "gemu/drive.h"
#include "gemu/monitor.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

/* drive.c registers drives with the monitor, which this test doesn't link */
bool gemu_monitor_register_media(GemuMonitor *mon, const GemuMediaDevice *dev) {
    (void)mon; (void)dev;
    return false;
}
GemuMediaDevice *gemu_monitor_find_media(GemuMonitor *mon, const char *name) {
    (void)mon; (void)name;
    return NULL;
}

static const uint8_t boot_code[] = {
    0x31, 0xC0, 0x8E, 0xD8, 0x8E, 0xD0, 0xBC, 0x00, 0x7C, 0x88, 0x16, 0x0A, 0x06, 0xB8,
    0x4F, 0x0E, 0xCD, 0x10, 0xB8, 0x4B, 0x0E, 0xCD, 0x10, 0xCD, 0x12, 0xA3, 0x00, 0x06,
    0xCD, 0x11, 0xA3, 0x02, 0x06, 0xB4, 0x08, 0xB2, 0x00, 0xCD, 0x13, 0x89, 0x0E, 0x04,
    0x06, 0xB8, 0x01, 0x02, 0xB9, 0x02, 0x00, 0xBA, 0x00, 0x00, 0xBB, 0x00, 0x08, 0x1E,
    0x07, 0xCD, 0x13, 0xA3, 0x08, 0x06, 0xB4, 0x00, 0xCD, 0x16, 0xA3, 0x06, 0x06, 0xFA,
    0xF4,
};

static uint8_t mem[1 << 20];
static const uint8_t *rom;
static const uint8_t *vrom;     /* the video option ROM at C0000h, when tested */
static uint8_t scancode;
static int pending = -1;        /* an interrupt vector to deliver */

static uint8_t mem_r(uint32_t a, void *ud) {
    (void)ud;
    if (a >= 0xF0000) return rom[a - 0xF0000];
    if (vrom && a >= PCBIOS_VIDEO_ROM_BASE && a < PCBIOS_VIDEO_ROM_BASE + PCBIOS_VIDEO_ROM_SIZE)
        return vrom[a - PCBIOS_VIDEO_ROM_BASE];
    return mem[a];
}
static void mem_w(uint32_t a, uint8_t v, void *ud) { (void)ud; if (a < 0xF0000) mem[a] = v; }
static uint8_t io_r(uint16_t p, void *ud) { (void)ud; return p == 0x60 ? scancode : 0xFF; }
static void io_w(uint16_t p, uint8_t v, void *ud) { (void)ud; (void)p; (void)v; }
static bool intr(void *ud) { (void)ud; return pending >= 0; }
static uint8_t ack(void *ud) { (void)ud; uint8_t v = (uint8_t)pending; pending = -1; return v; }

static void on_unknown(X86Cpu *c, uint8_t op, void *ud) {
    PcBios *b = ud;
    if (op != 0xFE || !pcbios_trap(b, c)) {
        fprintf(stderr, "unknown opcode %02X at %04X:%04X\n", op, c->cs, c->ip);
        exit(1);
    }
}

static void cpu_init(X86Cpu *c, PcBios *b) {
    memset(c, 0, sizeof *c);
    c->type = X86_CPU_8088;
    c->mem_read8 = mem_r;
    c->mem_write8 = mem_w;
    c->io_read8 = io_r;
    c->io_write8 = io_w;
    c->intr_pending = intr;
    c->intr_ack = ack;
    c->on_unknown_opcode = on_unknown;
    c->bus_ud = b;
    x86_reset(c);
}

/* Run until the CPU halts (stop_if_waiting: also in a wait with IF on). */
static void run(X86Cpu *c, bool stop_if_waiting) {
    for (long i = 0; i < 20000000; i++) {
        x86_step(c);        /* first: a pending interrupt wakes a halted CPU */
        if (c->halted && (!(c->flags & X86_FLAG_IF) || stop_if_waiting)) return;
    }
    fprintf(stderr, "at %04X:%04X halted=%d flags=%04X\n", c->cs, c->ip, c->halted, c->flags);
    CHECK(!"ran away");
}

/* Text on the CGA's screen (80x25 at B8000h). */
static bool on_screen(const char *s) {
    char text[80 * 25 + 1];
    for (int i = 0; i < 80 * 25; i++) text[i] = (char)mem[0xB8000 + 2 * i];
    text[80 * 25] = 0;
    return strstr(text, s) != NULL;
}

static void write_image(const char *name, size_t size, void (*fill)(uint8_t *img)) {
    uint8_t *img = calloc(1, size);
    CHECK(img);
    fill(img);
    FILE *f = fopen(name, "wb");
    CHECK(f && fwrite(img, 1, size, f) == size);
    fclose(f);
    free(img);
}

static void fill_floppy(uint8_t *img) {
    memcpy(img, boot_code, sizeof boot_code);
    memset(img + 512, 0xA5, 512);
}

/* 10M, partitioned for 4 heads and 17 sectors (an XT's disk); boots like
 * the diskette */
static void fill_hd(uint8_t *img) {
    memcpy(img, boot_code, sizeof boot_code);
    uint8_t *e = img + 446;
    e[0] = 0x80; e[1] = 1; e[2] = 1; e[3] = 0;
    e[4] = 0x01; e[5] = 3; e[6] = 17 | 0x40; e[7] = 0x2F;   /* to cylinder 303 */
    img[510] = 0x55; img[511] = 0xAA;
    memset(img + 512, 0x5A, 512);
}

static PcBios *machine(const char *boot, PcBiosConfig *cfg, X86Cpu *c) {
    PcBios *b = pcbios_new(boot);
    CHECK(b);
    memset(mem, 0, sizeof mem);
    cpu_init(c, b);
    pcbios_configure(b, cfg, c);
    rom = pcbios_rom(b);
    return b;
}

static char disk_text[256];
static void disk_line(void *ud, const char *t) { (void)ud; snprintf(disk_text, sizeof disk_text, "%s", t); }

int main(void) {
    X86Cpu c;

    /* -boot's spec */
    CHECK(!pcbios_new("x"));
    CHECK(!pcbios_new("order=d"));
    CHECK(!pcbios_new("menu=maybe"));
    CHECK(!pcbios_new("reboot-timeout=70000"));
    CHECK(!pcbios_new("bogus=1"));
    CHECK(!pcbios_new("cac"));              /* a drive twice */
    PcBios *ok = pcbios_new("order=ca,once=a,menu=off,strict=on,splash-time=0,reboot-timeout=-1");
    CHECK(ok);
    /* the monitor's boot_set */
    char err[160];
    CHECK(pcbios_boot_set(ok, "ac", err, sizeof err) && !strcmp(pcbios_boot_order(ok), "ac"));
    CHECK(!pcbios_boot_set(ok, "d", err, sizeof err) && strstr(err, "Invalid boot device 'd'"));
    CHECK(!pcbios_boot_set(ok, "aa", err, sizeof err) && strstr(err, "given twice"));
    CHECK(!pcbios_boot_set(ok, "", err, sizeof err));
    CHECK(!strcmp(pcbios_boot_order(ok), "ac"));
    pcbios_free(ok);

    /* a diskette boot */
    write_image("pcbios-a.img", 368640, fill_floppy);
    CHECK(gemu_drive_add("file=pcbios-a.img,if=floppy,index=0,snapshot=on"));
    GemuDrive *fda = gemu_drive_get(GEMU_DRIVE_IF_FLOPPY, 0, 0);
    CHECK(fda);
    PcBiosConfig cfg = {
        .name = "GEMU Test BIOS", .model = 0xFE, .ram_kb = 640,
        .video = PCBIOS_VIDEO_CGA, .floppy = { fda },
    };
    PcBios *b = machine("menu=off", &cfg, &c);
    CHECK(rom[0xFFF0] == 0xEA && rom[0xFFFE] == 0xFE);
    uint8_t sum = 0;
    for (int i = 0; i < 0x10000; i++) sum = (uint8_t)(sum + rom[i]);
    CHECK(sum == 0);
    run(&c, true);                          /* to the INT 16h wait */
    CHECK(c.cs == 0xF000 && (c.flags & X86_FLAG_IF));
    CHECK(on_screen("GEMU Test BIOS") && on_screen("640K RAM, 8088 CPU"));
    CHECK(on_screen("Booting from Floppy...") && on_screen("OK"));
    CHECK(!on_screen("Press ESC"));
    CHECK(mem[0x60A] == 0x00);              /* DL: drive A: */
    CHECK((mem[0x600] | mem[0x601] << 8) == 640);
    uint16_t equip = (uint16_t)(mem[0x602] | mem[0x603] << 8);
    CHECK((equip & 0x31) == 0x21);          /* a diskette drive, 80x25 colour */
    CHECK((mem[0x604] | mem[0x605] << 8) == 0x2709);  /* 40 cylinders, 9 sectors */
    CHECK((mem[0x608] | mem[0x609] << 8) == 0x0001);  /* one sector, no error */
    for (int i = 0; i < 512; i++) CHECK(mem[0x800 + i] == 0xA5);
    CHECK(mem[0x41E] == 0 && mem[0x41A] == 0x1E);     /* the keyboard buffer, empty */
    /* the key 'a': make, then break */
    scancode = 0x1E;
    pending = 9;
    run(&c, true);
    scancode = 0x9E;
    pending = 9;
    run(&c, false);
    CHECK(!(c.flags & X86_FLAG_IF));        /* the boot sector's CLI; HLT */
    CHECK((mem[0x606] | mem[0x607] << 8) == 0x1E61);
    pcbios_free(b);

    /* no diskette: nothing to boot */
    cfg.floppy[0] = NULL;
    b = machine("menu=off", &cfg, &c);
    run(&c, true);
    CHECK(on_screen("No bootable device."));
    pcbios_free(b);

    /* a hard disk: its geometry from the partition table, then -boot c */
    write_image("pcbios-c.img", 10u << 20, fill_hd);
    CHECK(gemu_drive_add("file=pcbios-c.img,if=ide,index=0,snapshot=on"));
    GemuDrive *hda = gemu_drive_get(GEMU_DRIVE_IF_IDE, 0, 0);
    CHECK(hda);
    cfg.floppy[0] = fda;
    cfg.hard_disk[0] = hda;
    b = machine("c", &cfg, &c);             /* -boot c: no menu unless menu=on */
    pcbios_describe_disks(b, disk_line, NULL);
    CHECK(strstr(disk_text, "(301 cylinders, 4 heads, 17 sectors, drive 80h)"));
    run(&c, true);
    CHECK(on_screen("Booting from Hard Disk...") && !on_screen("Booting from Floppy"));
    CHECK(!on_screen("Press ESC"));
    CHECK(mem[0x60A] == 0x80);
    CHECK(mem[0x475] == 1);                 /* one hard disk */
    for (int i = 0; i < 512; i++) CHECK(mem[0x800 + i] == 0xA5);  /* A:'s sector 2 */
    pcbios_free(b);

    /* a VGA: POST in its 80x25, 9x16 text */
    cfg.hard_disk[0] = NULL;
    cfg.floppy[0] = NULL;
    cfg.video = PCBIOS_VIDEO_VGA;
    b = machine("menu=off", &cfg, &c);
    run(&c, true);
    CHECK(on_screen("GEMU Test BIOS") && on_screen("No bootable device."));
    CHECK(mem[0x449] == 3 && mem[0x44A] == 80 && mem[0x484] == 24 && mem[0x485] == 16);
    CHECK(mem[0x489] == 0x51 && (mem[0x487] & 0x60) == 0x60);
    CHECK((mem[0x410] & 0x30) == 0x20);
    CHECK((mem[0x43 * 4] | mem[0x43 * 4 + 1] << 8) == 0x2800 && mem[0x43 * 4 + 3] == 0xF0);
    CHECK(rom[0x2800 + 'A' * 16 + 4] != 0);     /* the 8x16 font's 'A' */
    CHECK(rom[0x3800 + 0x1C * 64] == 40 && rom[0x3800 + 0x1C * 64 + 9] == 0x63);  /* 13h's entry */
    /* INT 10h AX=1A00h: the VGA on a colour monitor */
    static const uint8_t dcc_code[] = {
        0x31, 0xC0, 0x8E, 0xD8,                 /* xor ax,ax; mov ds,ax */
        0xB8, 0x00, 0x1A, 0xCD, 0x10,           /* mov ax,1A00h; int 10h */
        0xA3, 0x00, 0x06, 0x89, 0x1E, 0x02, 0x06, 0xFA, 0xF4,   /* mov [600h],ax; [602h],bx; cli; hlt */
    };
    memcpy(mem + 0x700, dcc_code, sizeof dcc_code);
    c.cs = 0; c.ip = 0x700; c.halted = false;
    run(&c, false);
    CHECK(mem[0x600] == 0x1A && mem[0x602] == 0x08 && mem[0x603] == 0x00);
    pcbios_free(b);

    /* the video BIOS alone: 55 AA, 16K, a zero sum; POST calls C000:0003,
     * which takes over INT 10h (the old vector to INT 42h) and sets mode 3 */
    PcBios *vb = pcbios_new_video_rom();
    CHECK(vb);
    PcBiosConfig vc = { .video = PCBIOS_VIDEO_VGA };
    memset(mem, 0, sizeof mem);
    cpu_init(&c, vb);
    pcbios_configure_video_rom(vb, &vc, &c);
    vrom = pcbios_rom(vb);
    CHECK(vrom[0] == 0x55 && vrom[1] == 0xAA && vrom[2] == 0x20);
    sum = 0;
    for (unsigned i = 0; i < PCBIOS_VIDEO_ROM_SIZE; i++) sum = (uint8_t)(sum + vrom[i]);
    CHECK(sum == 0 && !memcmp(vrom + 0x10, "GEMU VGA BIOS", 13));
    mem[0x10 * 4] = 0x65; mem[0x10 * 4 + 1] = 0xF0; mem[0x10 * 4 + 3] = 0xF0;   /* F000:F065 */
    static const uint8_t call_code[] = { 0x9A, 0x03, 0x00, 0x00, 0xC0, 0xFA, 0xF4 };  /* call far; cli; hlt */
    memcpy(mem + 0x700, call_code, sizeof call_code);
    c.cs = 0; c.ip = 0x700; c.ss = 0x30; c.sp = 0x100;
    run(&c, false);
    CHECK(c.cs == 0 && c.ip == 0x707);
    CHECK((mem[0x40] | mem[0x41] << 8) == 0x0040 && (mem[0x42] | mem[0x43] << 8) == 0xC000);
    CHECK((mem[0x108] | mem[0x109] << 8) == 0xF065 && (mem[0x10A] | mem[0x10B] << 8) == 0xF000);
    CHECK(mem[0x449] == 3 && mem[0x489] == 0x51 && mem[0x485] == 16);
    CHECK((mem[0x43 * 4 + 2] | mem[0x43 * 4 + 3] << 8) == 0xC000);
    CHECK(mem[0xB8000] == 0x20 && mem[0xB8001] == 0x07);
    /* and its INT 10h: teletype */
    static const uint8_t tty_code[] = { 0xB8, 0x41, 0x0E, 0xCD, 0x10, 0xFA, 0xF4 };   /* mov ax,0E41h */
    memcpy(mem + 0x700, tty_code, sizeof tty_code);
    c.cs = 0; c.ip = 0x700; c.halted = false;
    run(&c, false);
    CHECK(mem[0xB8000] == 'A' && mem[0x450] == 1);
    vrom = NULL;
    pcbios_free(vb);

    remove("pcbios-a.img");
    remove("pcbios-c.img");
    printf("pcbios: %u checks passed\n", checks);
    return 0;
}
