/* GEMU EFI (firmware/ia64-efi) on a fake platform: the boot manager's menu,
 * its countdown and -boot's order, the shell, reset and power off, the
 * clock and the save state; then, with RAM and a processor's registers, a
 * boot: the disk's partition and FAT, the OS loader's image, and the
 * services it calls (through the break, as the processor would). */
#include "gemu_efi.h"
#include "efi_priv.h"           /* the service and routine numbers */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); dump(); exit(1); \
} } while (0)

/* ── The fake platform ────────────────────────────────────────────────── */

static uint32_t fb[GEMU_EFI_SCREEN_W * GEMU_EFI_SCREEN_H];
static unsigned screens, resets, power_offs, reads, last_read_dev;
static uint64_t now_ns = 1;
static GemuEfi *efi;

static uint32_t *fake_screen(void *ud, unsigned w, unsigned h, unsigned *stride) {
    (void)ud;
    screens++;
    if (w != GEMU_EFI_SCREEN_W || h != GEMU_EFI_SCREEN_H) return NULL;
    *stride = w;
    return fb;
}
static uint64_t fake_clock(void *ud) { (void)ud; return now_ns; }
static uint64_t fake_time(void *ud) { (void)ud; return 991353600; }   /* 2001-06-01 00:00 */

/* 0: a 64 MB disk; 1: one the platform can't describe; 2: an empty CD. */
static bool cd_present;
static unsigned fake_count(void *ud) { (void)ud; return 3; }
static bool fake_info(void *ud, unsigned i, GemuEfiDevice *d) {
    (void)ud;
    if (i == 0) {
        *d = (GemuEfiDevice){ .media = GEMU_EFI_DISK, .present = true, .block_size = 512,
                              .blocks = 131072, .name = "SCSI disk (ID 0)" };
        return true;
    }
    if (i == 2) {
        *d = (GemuEfiDevice){ .media = GEMU_EFI_CDROM, .present = cd_present,
                              .block_size = 2048, .blocks = cd_present ? 1000 : 0,
                              .name = "SCSI CD-ROM (ID 2)", .target = 2 };
        return true;
    }
    return false;
}
static bool fake_read(void *ud, unsigned i, uint64_t lba, uint32_t n, void *buf) {
    (void)ud;
    reads++;
    last_read_dev = i;
    memset(buf, 0, n * (i == 2 ? 2048u : 512u));
    return lba == 0;
}
static void fake_reset(void *ud) { (void)ud; resets++; }
static void fake_power_off(void *ud) { (void)ud; power_offs++; }

static const GemuEfiPlatform platform = {
    .ud = NULL, .machine = "test-machine", .processor = "Itanium (Merced)",
    .ram_size = UINT64_C(512) << 20,
    .screen = fake_screen, .clock_ns = fake_clock, .unix_time = fake_time,
    .device_count = fake_count, .device_info = fake_info, .device_read = fake_read,
    .reset = fake_reset, .power_off = fake_power_off,
};

/* ── Helpers ──────────────────────────────────────────────────────────── */

static void dump(void) {
    if (!efi) return;
    char row[128];
    for (unsigned r = 0; gemu_efi_screen_row(efi, r, row, sizeof row); r++)
        if (row[0]) fprintf(stderr, "  %2u|%s\n", r, row);
}

/* The row holding `text`, or -1. */
static int find(const char *text) {
    char row[128];
    for (unsigned r = 0; gemu_efi_screen_row(efi, r, row, sizeof row); r++)
        if (strstr(row, text)) return (int)r;
    return -1;
}
static bool has(const char *text) { return find(text) >= 0; }
static bool row_is(const char *text) {
    char row[128];
    for (unsigned r = 0; gemu_efi_screen_row(efi, r, row, sizeof row); r++)
        if (!strcmp(row, text)) return true;
    return false;
}

/* ms of real time, polled every 50 ms as a machine's frames would. */
static void run_ms(unsigned ms) {
    for (unsigned t = 0; t < ms; t += 50) {
        now_ns += 50000000u;
        gemu_efi_poll(efi);
    }
}

static void tap(uint32_t k) {
    gemu_efi_key(efi, k, true);
    gemu_efi_key(efi, k, false);
}
static void type(const char *s) {
    while (*s) tap((unsigned char)*s++);
}

enum { K_UP = 0xff52, K_DOWN = 0xff54, K_END = 0xff57, K_ENTER = 0xff0d, K_ESC = 0xff1b };

/* The firmware, from power-on, with these -boot options (NULL: none). */
static void start(const GemuEfiBootOptions *boot) {
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&platform, boot);
    CHECK(efi);
    resets = power_offs = reads = 0;
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
}

static GemuEfiBootOptions opts(const char *order, const char *once, int menu, bool strict,
                               long reboot_ms, long splash_ms) {
    GemuEfiBootOptions b = { .menu = menu, .strict = strict,
                             .reboot_timeout_ms = reboot_ms, .splash_time_ms = splash_ms };
    snprintf(b.order, sizeof b.order, "%s", order);
    snprintf(b.once, sizeof b.once, "%s", once);
    return b;
}

/* The menu item highlighted: its row's first character is drawn in the
 * highlight (black on light gray), so the pixel just left of the text is
 * light gray (and blue, the box's inside, when it isn't). */
static bool highlighted(const char *item) {
    char row[128];
    int r = find(item);
    if (r < 0 || !gemu_efi_screen_row(efi, (unsigned)r, row, sizeof row)) return false;
    unsigned col = (unsigned)(strstr(row, item) - row);
    uint32_t px = fb[((unsigned)r * 16 + 8) * GEMU_EFI_SCREEN_W + (col - 1) * 8];
    CHECK(px == 0xAAAAAA || px == 0x0000AA);
    return px == 0xAAAAAA;
}

/* ── Tests ────────────────────────────────────────────────────────────── */

static void test_menu(void) {
    unsigned before = screens;
    start(NULL);
    CHECK(screens == before + 1);
    CHECK(find("GEMU EFI Boot Manager") == 0);
    CHECK(fb[0] == 0x0000AA);                               /* the title bar */
    CHECK(has("Running on Itanium (Merced) on 512 MB of RAM") && !has("Machine") && !has("Version"));
    CHECK(find("                                       GEMU EFI Boot Manager") == 0);   /* centred */
    CHECK(has("Please select a boot option"));
    CHECK(has("EFI Shell") && has("Boot From...") && has("Reset System") && has("Power Off"));
    CHECK(highlighted("EFI Shell") && !highlighted("Power Off"));
    CHECK(has(" navigate    Enter select") && !has("Esc back"));
    /* the box: a double-line border, white on blue, around the items */
    int r = find("EFI Shell");
    char row[128];
    CHECK(r > 0 && gemu_efi_screen_row(efi, (unsigned)r - 1, row, sizeof row));
    CHECK(strchr(row, (char)0xC9) && strchr(row, (char)0xBB));
    CHECK(has("Booting in 5 seconds (Hard Drive, CD-ROM, Floppy). Press any key to stop."));
    CHECK(gemu_efi_owns_keyboard(efi) && !gemu_efi_cpu_runs(efi));
}

/* Five seconds without a key: the order, each medium in turn. */
static void test_countdown(void) {
    start(NULL);
    run_ms(1000);
    CHECK(has("Booting in 4 seconds"));
    run_ms(3900);
    CHECK(has("Booting in 1 second (") && !has("Booting from"));
    run_ms(150);
    CHECK(find("Booting from Hard Drive") == 0);
    CHECK(has("SCSI disk (ID 0): found, but this machine can't start OS loaders."));
    CHECK(reads == 1 && last_read_dev == 0);
    CHECK(find("Booting from CD-ROM") > find("Booting from Hard Drive"));
    CHECK(has("SCSI CD-ROM (ID 2): no medium."));
    CHECK(has("Booting from Floppy") && has("No floppy drive is attached."));
    CHECK(has("No bootable device was found.") && has("Press any key for the boot menu."));
    run_ms(20000);
    CHECK(resets == 0 && has("No bootable device"));        /* no reboot-timeout */
    tap('x');
    CHECK(has("Please select a boot option") && !has("Booting in"));
    run_ms(10000);
    CHECK(has("Please select a boot option"));
    /* the device the platform couldn't describe is skipped, and reads go
     * to the platform's own number */
    cd_present = true;
    start(&(GemuEfiBootOptions){ .order = "d", .strict = true, .menu = 0,
                                 .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(has("SCSI CD-ROM (ID 2): found") && reads == 1 && last_read_dev == 2);
    cd_present = false;
}

static void test_keys_stop_countdown(void) {
    start(NULL);
    run_ms(1000);
    tap(K_DOWN);
    CHECK(!has("Booting in") && highlighted("Boot From...") && !highlighted("EFI Shell"));
    run_ms(10000);
    CHECK(has("Please select a boot option") && !has("Booting from"));
    tap(K_UP);
    tap(K_UP);                                             /* wraps to the last */
    CHECK(highlighted("Power Off"));
    gemu_efi_key(efi, K_DOWN, false);                       /* releases do nothing */
    CHECK(highlighted("Power Off"));
    tap(K_DOWN);
    CHECK(highlighted("EFI Shell"));
    tap(0xffe1);                                            /* Shift: nothing */
    CHECK(highlighted("EFI Shell"));
}

static void test_boot_from(void) {
    start(NULL);
    tap(K_DOWN);
    tap('\r');                                              /* Enter as a character */
    CHECK(has("Boot From...") && !has("Please select"));
    CHECK(has("Hard Drive     SCSI disk (ID 0)"));
    CHECK(has("CD-ROM         SCSI CD-ROM (ID 2) (no medium)"));
    CHECK(has("Floppy         (none attached)"));
    CHECK(has("Back to the main menu") && highlighted("Hard Drive"));
    CHECK(has(" navigate    Enter select    Esc back"));
    tap(K_ESC);
    CHECK(has("Please select a boot option") && highlighted("Boot From..."));
    tap(K_ENTER);
    tap(K_DOWN);
    tap('\n');
    CHECK(find("Booting from CD-ROM") == 0 && !has("Booting from Hard Drive"));
    CHECK(has("No bootable device was found."));
    tap(K_ENTER);
    CHECK(has("Please select a boot option"));
    tap(K_DOWN);
    tap(K_ENTER);
    tap(K_END);
    CHECK(highlighted("Back to the main menu"));
    tap(K_ENTER);
    CHECK(has("Please select a boot option") && highlighted("Boot From..."));
}

static void test_reset_power_off(void) {
    start(NULL);
    tap(K_DOWN); tap(K_DOWN);
    CHECK(highlighted("Reset System"));
    tap(K_ENTER);
    CHECK(resets == 1 && power_offs == 0);
    tap(K_END);
    tap(K_ENTER);
    CHECK(power_offs == 1 && resets == 1);
}

static void test_boot_options(void) {
    GemuEfiBootOptions b = opts("d", "", -1, false, -1, -1);
    start(&b);
    CHECK(has("(CD-ROM, Hard Drive, Floppy)"));
    b = opts("dn", "", -1, true, -1, -1);
    start(&b);
    CHECK(has("Booting in 5 seconds (CD-ROM). "));
    b = opts("ac", "", -1, false, -1, -1);
    start(&b);
    CHECK(has("(Floppy, Hard Drive, CD-ROM)"));
    b = opts("n", "", -1, true, -1, -1);
    start(&b);
    CHECK(has("(nothing to try)"));
    run_ms(5100);
    CHECK(has("There is nothing to boot."));
    /* once= the first power-on, order= after */
    b = opts("c", "d", -1, false, -1, -1);
    start(&b);
    CHECK(has("(CD-ROM, Hard Drive, Floppy)"));
    gemu_efi_reset(efi);
    CHECK(has("(Hard Drive, CD-ROM, Floppy)"));
    /* menu=off boots at once; splash-time sets the countdown */
    b = opts("", "", 0, false, -1, -1);
    start(&b);
    CHECK(find("Booting from Hard Drive") == 0);
    b = opts("", "", 1, false, -1, 2000);
    start(&b);
    CHECK(has("Booting in 2 seconds"));
    run_ms(2100);
    CHECK(has("Booting from Hard Drive"));
    /* reboot-timeout: nothing booted, so a reset after it; a key instead
     * goes to the menu */
    b = opts("d", "", 0, true, 1000, -1);
    start(&b);
    CHECK(has("Restarting in 1000 ms"));
    run_ms(900);
    CHECK(resets == 0);
    run_ms(200);
    CHECK(resets == 1);
    start(&b);
    tap(' ');
    run_ms(2000);
    CHECK(resets == 0 && has("Please select a boot option"));
    /* a boot chosen from the menu doesn't reboot */
    tap(K_DOWN); tap(K_ENTER); tap(K_ENTER);
    run_ms(2000);
    CHECK(resets == 0 && has("Press any key for the boot menu."));
}

static void test_shell(void) {
    start(NULL);
    tap(K_ENTER);
    CHECK(find("GEMU EFI Shell version 0.3") == 0);
    CHECK(has("Device mapping table"));
    CHECK(has("blk0 : Hard Drive SCSI disk (ID 0), 64 MB"));
    CHECK(has("blk1 : CD-ROM     SCSI CD-ROM (ID 2), no medium"));
    CHECK(has("Shell>"));
    run_ms(10000);
    CHECK(!has("Booting from"));                            /* no countdown here */
    type("ver\r");
    CHECK(has("GEMU EFI version 0.3 on test-machine, Itanium (Merced)"));
    type("foo bar\r");
    CHECK(has("'foo' is not a command. Type help for the list."));
    type("verx");
    tap(8);
    type("\r");
    CHECK(!has("'verx'"));
    type("cls\r");
    CHECK(find("Shell>") == 0 && !has("GEMU EFI version"));
    type("date\r");
    CHECK(has("06/01/2001"));
    type("time\r");
    CHECK(has("00:00:00 (UTC)"));
    type("echo hello   world\r");
    CHECK(has("hello world"));
    type("junk");
    tap(K_ESC);
    CHECK(!has("junk"));
    type("help\r");
    CHECK(has("map             - list the block devices"));
    /* a screenful scrolls */
    for (int i = 0; i < 60; i++) {
        char line[32];
        snprintf(line, sizeof line, "echo line%d\r", i);
        type(line);
    }
    char last[128];
    CHECK(gemu_efi_screen_row(efi, 36, last, sizeof last) && !strcmp(last, "Shell>"));
    CHECK(row_is("line59") && !row_is("line20"));
    CHECK(!gemu_efi_screen_row(efi, 37, last, sizeof last));
    type("reset -x\r");
    CHECK(has("reset: unknown option '-x'") && resets == 0);
    type("reset\r");
    CHECK(resets == 1);
    type("reset -s\r");
    CHECK(power_offs == 1);
    type("exit\r");
    CHECK(has("Please select a boot option") && !has("Booting in"));
}

/* The firmware's clock: a long gap between polls (the machine paused)
 * moves it 250 ms at most. */
static void test_clock(void) {
    start(NULL);
    now_ns += UINT64_C(60000000000);
    gemu_efi_poll(efi);
    CHECK(has("Booting in 5 seconds"));
    run_ms(1000);
    CHECK(has("Booting in 4 seconds"));
}

/* The state is the screen and the menu: restored, the firmware goes on as
 * it was. */
static void test_state(void) {
    start(NULL);
    tap(K_DOWN);
    size_t len;
    void *st = gemu_efi_state(efi, &len);
    CHECK(st && len > 100 * 37 * 2);                        /* the screen's text, at least */
    void *copy = malloc(len);
    memcpy(copy, st, len);
    tap(K_ENTER);                                           /* Boot From... */
    CHECK(has("Back to the main menu"));
    memcpy(gemu_efi_state(efi, &len), copy, len);
    free(copy);
    CHECK(has("Please select a boot option"));
    tap(K_DOWN);
    tap(K_ENTER);
    CHECK(resets == 1);                                     /* Reset System */
}

/* ── Booting ──────────────────────────────────────────────────────────── */

/* 32 MB of RAM with the legacy hole, and the registers the firmware uses. */
#define RAM_SIZE (UINT64_C(32) << 20)
static uint8_t *ram;
static uint64_t regs[0x300];
static GemuEfiCpuStart cpu_at;
static unsigned cpu_starts, code_writes;

static uint8_t *fake_ram(void *ud) { (void)ud; return ram; }
static bool fake_ram_range(void *ud, unsigned i, uint64_t *base, uint64_t *size) {
    (void)ud;
    if (i == 0) { *base = 0; *size = 0xA0000; return true; }
    if (i == 1) { *base = 0x100000; *size = RAM_SIZE - 0x100000; return true; }
    return false;
}
static void fake_cpu_start(void *ud, const GemuEfiCpuStart *at) {
    (void)ud;
    cpu_at = *at;
    cpu_starts++;
}
static uint64_t fake_cpu_get(void *ud, unsigned reg) { (void)ud; return reg < 0x300 ? regs[reg] : 0; }
static void fake_cpu_set(void *ud, unsigned reg, uint64_t v) { (void)ud; if (reg < 0x300) regs[reg] = v; }
static void fake_code_written(void *ud, uint64_t a, uint64_t n) { (void)ud; (void)a; (void)n; code_writes++; }

/* An 8 MB disk: an MBR, and in its partition 1 (from block 63) FAT16 with
 * \EFI\BOOT\BOOTIA64.EFI and "Hello World.txt" (a long name; 3000 bytes in
 * six clusters out of order). */
#define DISK_BLOCKS 16384u
#define PART_START  63u
#define DATA_SEC    (PART_START + 1 + 2 * 64 + 32)          /* cluster 2 */
#define IMAGE_BASE  UINT64_C(0x400000)
static uint8_t *disk;

static void le(uint8_t *p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static uint64_t rd_le(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = n; i-- > 0;) v = v << 8 | p[i];
    return v;
}
static uint8_t *cluster(unsigned c) { return disk + (DATA_SEC + c - 2) * 512u; }
static void dirent(uint8_t *d, const char *name11, uint8_t attr, unsigned clus, uint32_t size) {
    memcpy(d, name11, 11);
    d[11] = attr;
    le(d + 26, clus, 2);
    le(d + 28, size, 4);
}
static void fat16(unsigned c, unsigned next) {
    for (unsigned f = 0; f < 2; f++)
        le(disk + (PART_START + 1 + f * 64) * 512u + 2 * c, next, 2);
}
static uint8_t hello_byte(unsigned i) { return (uint8_t)('A' + (i * 7 + i / 512) % 26); }

static void make_disk(void) {
    disk = calloc(DISK_BLOCKS, 512);
    CHECK(disk);
    uint8_t *mbr = disk;
    le(mbr + 440, 0x12345678, 4);
    mbr[446 + 4] = 0x06;
    le(mbr + 446 + 8, PART_START, 4);
    le(mbr + 446 + 12, DISK_BLOCKS - PART_START, 4);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    uint8_t *vbr = disk + PART_START * 512u;
    memcpy(vbr, "\xEB\x3C\x90MSDOS5.0", 11);
    le(vbr + 11, 512, 2); vbr[13] = 1; le(vbr + 14, 1, 2); vbr[16] = 2;
    le(vbr + 17, 512, 2); le(vbr + 19, DISK_BLOCKS - PART_START, 2); vbr[21] = 0xF8;
    le(vbr + 22, 64, 2);
    vbr[510] = 0x55; vbr[511] = 0xAA;
    fat16(0, 0xFFF8); fat16(1, 0xFFFF);
    uint8_t *root = disk + (PART_START + 1 + 128) * 512u;
    dirent(root, "GEMUTEST   ", 0x08, 0, 0);
    dirent(root + 32, "EFI        ", 0x10, 2, 0);
    /* "Hello World.txt": two long-name entries, then its short name */
    static const char lfn[] = "Hello World.txt";
    const char *sfn = "HELLOW~1TXT";
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + (uint8_t)sfn[i]);
    static const unsigned at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    for (unsigned part = 2; part >= 1; part--) {
        uint8_t *d = root + 64 + (2 - part) * 32;
        d[0] = (uint8_t)(part | (part == 2 ? 0x40 : 0));
        d[11] = 0x0F;
        d[13] = sum;
        for (unsigned j = 0; j < 13; j++) {
            unsigned idx = (part - 1) * 13 + j;
            unsigned ch = idx < sizeof lfn - 1 ? (unsigned char)lfn[idx]
                        : idx == sizeof lfn - 1 ? 0 : 0xFFFF;
            le(d + at[j], ch, 2);
        }
    }
    dirent(root + 128, sfn, 0x20, 6, 3000);
    /* \EFI and \EFI\BOOT */
    fat16(2, 0xFFFF); fat16(3, 0xFFFF);
    dirent(cluster(2), ".          ", 0x10, 2, 0);
    dirent(cluster(2) + 32, "..         ", 0x10, 0, 0);
    dirent(cluster(2) + 64, "BOOT       ", 0x10, 3, 0);
    dirent(cluster(3), ".          ", 0x10, 3, 0);
    dirent(cluster(3) + 32, "..         ", 0x10, 2, 0);
    dirent(cluster(3) + 64, "BOOTIA64EFI", 0x20, 4, 0x400);
    /* the image: PE32+ for IA-64, linked at IMAGE_BASE, no relocations; at
     * its entry a function descriptor */
    uint8_t pe[0x400] = { 'M', 'Z' };
    le(pe + 0x3C, 0x40, 4);
    memcpy(pe + 0x40, "PE\0\0", 4);
    uint8_t *fh = pe + 0x44, *opt = fh + 20;
    le(fh, 0x200, 2); le(fh + 2, 1, 2); le(fh + 16, 240, 2); le(fh + 18, 0x22, 2);
    le(opt, 0x20B, 2);
    le(opt + 16, 0x1000, 4);                                /* entry */
    le(opt + 24, IMAGE_BASE, 8);
    le(opt + 32, 0x1000, 4); le(opt + 36, 0x200, 4);
    le(opt + 56, 0x2000, 4); le(opt + 60, 0x200, 4);
    le(opt + 68, 10, 2);                                    /* an application */
    le(opt + 108, 16, 4);
    uint8_t *sec = opt + 240;
    memcpy(sec, ".text", 5);
    le(sec + 8, 0x100, 4); le(sec + 12, 0x1000, 4); le(sec + 16, 0x200, 4); le(sec + 20, 0x200, 4);
    le(pe + 0x200, IMAGE_BASE + 0x1010, 8);
    le(pe + 0x208, IMAGE_BASE + 0x1800, 8);
    memcpy(cluster(4), pe, 0x400);
    fat16(4, 5); fat16(5, 0xFFFF);
    /* the text: clusters 6, 8, 7, 9, 10, 11 */
    static const unsigned chain[6] = { 6, 8, 7, 9, 10, 11 };
    for (unsigned i = 0; i < 6; i++) {
        fat16(chain[i], i < 5 ? chain[i + 1] : 0xFFFF);
        for (unsigned j = 0; j < 512 && i * 512 + j < 3000; j++)
            cluster(chain[i])[j] = hello_byte(i * 512 + j);
    }
}

static unsigned boot_count(void *ud) { (void)ud; return 1; }
static bool boot_info(void *ud, unsigned i, GemuEfiDevice *d) {
    (void)ud;
    if (i) return false;
    *d = (GemuEfiDevice){ .media = GEMU_EFI_DISK, .present = true, .block_size = 512,
                          .blocks = DISK_BLOCKS, .name = "SCSI disk (ID 0)", .pci_dev = 4 };
    return true;
}
static bool boot_read(void *ud, unsigned i, uint64_t lba, uint32_t n, void *buf) {
    (void)ud;
    if (i || lba + n > DISK_BLOCKS) return false;
    memcpy(buf, disk + lba * 512, (size_t)n * 512);
    return true;
}

static const GemuEfiPlatform boot_platform = {
    .ud = NULL, .machine = "test-machine", .processor = "Itanium (Merced)",
    .ram_size = RAM_SIZE,
    .screen = fake_screen, .clock_ns = fake_clock, .unix_time = fake_time,
    .device_count = boot_count, .device_info = boot_info, .device_read = boot_read,
    .reset = fake_reset, .power_off = fake_power_off,
    .ram = fake_ram, .ram_range = fake_ram_range, .cpu_start = fake_cpu_start,
    .cpu_get = fake_cpu_get, .cpu_set = fake_cpu_set, .code_written = fake_code_written,
    .pal_break = 0x100000, .sal_break = 0x100005,
};

#define EFI_RETRY_R9 UINT64_C(0x5952544552494645)
static bool last_retry;

/* The break for a service or routine: its number in r2, arguments in
 * r32-r39; the status from r8. */
static uint64_t svc(unsigned id, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                    bool retry) {
    regs[2] = id;
    regs[9] = retry ? EFI_RETRY_R9 : 0;
    regs[12] = cpu_at.sp;
    uint64_t a[5] = { a0, a1, a2, a3, a4 };
    for (unsigned i = 0; i < 5; i++) regs[32 + i] = a[i];
    CHECK(gemu_efi_call(efi, GEMU_EFI_BREAK));
    last_retry = regs[9] == EFI_RETRY_R9;
    return regs[8];
}
#define SVC(name, ...) svc(EFI_SVC_##name, __VA_ARGS__, false)

static uint64_t m64(uint64_t a) { CHECK(a + 8 <= RAM_SIZE); return rd_le(ram + a, 8); }
static void put_guid(uint64_t a, uint32_t d1, uint16_t d2, uint16_t d3, const uint8_t d4[8]) {
    le(ram + a, d1, 4); le(ram + a + 4, d2, 2); le(ram + a + 6, d3, 2);
    memcpy(ram + a + 8, d4, 8);
}
static void put_str16(uint64_t a, const char *s) {
    do le(ram + a, (unsigned char)*s, 2), a += 2; while (*s++);
}

/* The service a table's function pointer calls: descriptors lead to
 * thunks, one per service in order. */
static uint64_t thunks;
static unsigned svc_of(uint64_t fn) {
    uint64_t entry = m64(fn);
    CHECK(entry >= thunks && (entry - thunks) % EFI_THUNK_SIZE == 0);
    return (unsigned)((entry - thunks) / EFI_THUNK_SIZE);
}

static void test_boot(void) {
    ram = calloc(1, RAM_SIZE);
    CHECK(ram);
    make_disk();
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&boot_platform, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);

    /* The loader is found, loaded where it was linked, and the processor
     * started at the firmware's launch routine. */
    CHECK(has("Booting from Hard Drive") && cpu_starts == 1);
    CHECK(gemu_efi_cpu_runs(efi) && gemu_efi_owns_keyboard(efi));   /* ConIn */
    CHECK(cpu_at.ip && !(cpu_at.ip & 15) && cpu_at.ip < RAM_SIZE);
    CHECK(cpu_at.iva && !(cpu_at.iva & 0x7FFF) && cpu_at.sp && cpu_at.bsp && code_writes >= 2);
    CHECK(rd_le(ram + IMAGE_BASE + 0x1000, 8) == IMAGE_BASE + 0x1010);
    svc(EFI_ROUTINE_LAUNCH, 0, 0, 0, 0, 0, false);
    uint64_t image = regs[2], start_routine = regs[14];
    CHECK(image && start_routine);
    regs[33] = regs[34] = 0;
    svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false);
    CHECK(regs[14] == IMAGE_BASE + 0x1010 && regs[15] == IMAGE_BASE + 0x1800);
    uint64_t st = regs[3];
    CHECK(svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false) == EFI_INVALID_PARAMETER);
    CHECK(regs[14] != IMAGE_BASE + 0x1010);                 /* not started twice */

    /* The system table and its service tables. */
    CHECK(!memcmp(ram + st, "IBI SYST", 8));
    uint64_t rt = m64(st + 88), bs = m64(st + 96), conin = m64(st + 48), conout = m64(st + 64);
    CHECK(!memcmp(ram + bs, "BOOTSERV", 8) && !memcmp(ram + rt, "RUNTSERV", 8));
    CHECK(ram[m64(st + 24)] == 'G' && ram[m64(st + 24) + 2] == 'E');   /* L"GEMU" */
    thunks = m64(m64(bs + 24));
    for (unsigned i = 0; i < 43; i++)                       /* StartImage: its routine */
        CHECK(i == EFI_SVC_StartImage ? m64(m64(bs + 24 + 8 * i)) == start_routine
                                      : svc_of(m64(bs + 24 + 8 * i)) == i);
    for (unsigned i = 0; i < 11; i++)
        CHECK(svc_of(m64(rt + 24 + 8 * i)) == EFI_SVC_GetTime + i);
    CHECK(svc_of(m64(conout + 8)) == EFI_SVC_ConOutOutputString);
    CHECK(svc_of(m64(conin + 8)) == EFI_SVC_ConInReadKeyStroke);
    uint64_t n_config = m64(st + 104), config = m64(st + 112);
    CHECK(n_config >= 1 && rd_le(ram + config, 4) == 0xEB9D2D32);       /* the SAL table */
    CHECK(!memcmp(ram + m64(config + 16), "SST_", 4));

    /* Memory: pages, the map, pool. */
    uint64_t scratch_ptr = 0x1000;                          /* page 0: reserved, never allocated */
    CHECK(SVC(AllocatePages, EFI_ALLOC_ANY, EfiLoaderData, 4, scratch_ptr, 0) == EFI_SUCCESS);
    uint64_t sc = m64(scratch_ptr);
    CHECK(sc && !(sc & 0xFFF) && sc + 0x4000 <= RAM_SIZE);
    le(ram + sc, 0, 8);
    CHECK(SVC(GetMemoryMap, sc, 0, sc + 8, sc + 16, sc + 24) == EFI_BUFFER_TOO_SMALL);
    uint64_t need = m64(sc), dsz = m64(sc + 16);
    CHECK(need && dsz >= 40 && need + 64 < 0x3000);
    le(ram + sc, 0x3000 - 64, 8);
    CHECK(SVC(GetMemoryMap, sc, sc + 64, sc + 8, sc + 16, sc + 24) == EFI_SUCCESS);
    uint64_t n = m64(sc) / dsz, covered = 0, last_end = 0;
    bool found = false;
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t *d = ram + sc + 64 + i * dsz;
        uint64_t type = rd_le(d, 4), base = rd_le(d + 8, 8), pages = rd_le(d + 24, 8);
        CHECK(base >= last_end && pages);                   /* sorted, no overlaps */
        last_end = base + pages * 4096;
        covered += pages * 4096;
        found |= type == EfiLoaderData && base <= sc && sc + 0x4000 <= last_end;
        if (base == IMAGE_BASE) CHECK(type == EfiLoaderCode && pages == 2);
        if (i == 0) CHECK(base == 0 && type == EfiReservedMemoryType);   /* HAL wants page 0 described */
    }
    CHECK(found && covered == 0xA0000 + RAM_SIZE - 0x100000);   /* page 0 too, reserved */
    CHECK(SVC(AllocatePool, EfiLoaderData, 100, sc + 8, 0, 0) == EFI_SUCCESS);
    uint64_t pool = m64(sc + 8);
    CHECK(pool && pool + 100 <= RAM_SIZE);
    CHECK(SVC(FreePool, pool, 0, 0, 0, 0) == EFI_SUCCESS);
    CHECK(SVC(AllocatePages, EFI_ALLOC_ADDRESS, EfiLoaderData, 1, scratch_ptr, 0) != EFI_SUCCESS);

    /* The file system, through its handle and protocols. */
    static const uint8_t sfs_d4[8] = { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b };
    uint64_t guid = sc + 0x100, str = sc + 0x200, buf = sc + 0x1000;
    put_guid(guid, 0x964e5b22, 0x6459, 0x11d2, sfs_d4);
    le(ram + sc, 64, 8);
    CHECK(SVC(LocateHandle, 2, guid, 0, sc, sc + 0x40) == EFI_SUCCESS && m64(sc) == 8);
    uint64_t fs = m64(sc + 0x40);
    CHECK(SVC(HandleProtocol, fs, guid, sc + 8, 0, 0) == EFI_SUCCESS);
    uint64_t sfs = m64(sc + 8);
    CHECK(svc_of(m64(sfs + 8)) == EFI_SVC_OpenVolume);
    CHECK(SVC(OpenVolume, sfs, sc + 8, 0, 0, 0) == EFI_SUCCESS);
    uint64_t root = m64(sc + 8);
    CHECK(svc_of(m64(root + 8)) == EFI_SVC_FileOpen && svc_of(m64(root + 32)) == EFI_SVC_FileRead);
    put_str16(str, "\\efi\\boot\\..\\..\\Hello World.txt");          /* any case, and .. */
    CHECK(SVC(FileOpen, root, sc + 8, str, 1, 0) == EFI_SUCCESS);
    uint64_t file = m64(sc + 8);
    le(ram + sc, 5000, 8);
    CHECK(SVC(FileRead, file, sc, buf, 0, 0) == EFI_SUCCESS && m64(sc) == 3000);
    bool same = true;
    for (unsigned i = 0; i < 3000; i++) same &= ram[buf + i] == hello_byte(i);
    CHECK(same);
    CHECK(SVC(FileSetPosition, file, 1020, 0, 0, 0) == EFI_SUCCESS);
    le(ram + sc, 10, 8);
    CHECK(SVC(FileRead, file, sc, buf, 0, 0) == EFI_SUCCESS && m64(sc) == 10);
    CHECK(ram[buf] == hello_byte(1020) && ram[buf + 9] == hello_byte(1029));
    CHECK(SVC(FileWrite, file, sc, buf, 0, 0) == EFI_WRITE_PROTECTED);
    CHECK(SVC(FileClose, file, 0, 0, 0, 0) == EFI_SUCCESS);
    put_str16(str, "\\EFI\\nothing.efi");
    CHECK(SVC(FileOpen, root, sc + 8, str, 1, 0) == EFI_NOT_FOUND);

    /* A variable, the console, a key and the wait for it. */
    static const uint8_t global_d4[8] = { 0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c };
    put_guid(guid, 0x8be4df61, 0x93ca, 0x11d2, global_d4);
    put_str16(str, "Lang");
    le(ram + sc, 16, 8);
    CHECK(SVC(GetVariable, str, guid, 0, sc, buf) == EFI_SUCCESS && m64(sc) == 4);
    CHECK(!memcmp(ram + buf, "eng", 4));
    put_str16(str, "Hi from the loader\r\n");
    CHECK(SVC(ConOutOutputString, conout, str, 0, 0, 0) == EFI_SUCCESS);
    CHECK(has("Hi from the loader"));
    CHECK(SVC(ConInReadKeyStroke, conin, buf, 0, 0, 0) == EFI_NOT_READY);
    le(ram + sc, m64(conin + 16), 8);                       /* WaitForKey */
    SVC(WaitForEvent, 1, sc, sc + 8, 0, 0);
    CHECK(last_retry);                                      /* no key: it waits */
    gemu_efi_key(efi, 0xffe1, true);
    tap('q');                                               /* with Shift held: Q */
    gemu_efi_key(efi, 0xffe1, false);
    CHECK(svc(EFI_SVC_WaitForEvent, 1, sc, sc + 8, 0, 0, true) == EFI_SUCCESS && !last_retry);
    CHECK(m64(sc + 8) == 0);
    CHECK(SVC(ConInReadKeyStroke, conin, buf, 0, 0, 0) == EFI_SUCCESS);
    CHECK(rd_le(ram + buf + 2, 2) == 'Q');

    /* The loader returns: the boot manager again, the processor stopped. */
    regs[8] = 0x8000000000000001u;
    svc(EFI_ROUTINE_LAUNCH_DONE, 0, 0, 0, 0, 0, false);
    CHECK(has("The boot loader returned (status 0x8000000000000001)."));
    CHECK(!gemu_efi_cpu_runs(efi) && gemu_efi_owns_keyboard(efi));
    CHECK(!gemu_efi_call(efi, GEMU_EFI_BREAK));             /* nothing answers now */
    tap(K_ENTER);
    CHECK(has("Please select a boot option"));

    /* The shell sees the same volume. */
    tap(K_ENTER);
    CHECK(has("fs0  : FAT16, MBR partition 1 of SCSI disk (ID 0)"));
    type("ls fs0:\\EFI\\BOOT\r");
    CHECK(has("BOOTIA64.EFI") && has("1024"));
    type("ls fs0:\\\r");
    CHECK(has("Hello World.txt") && has("3000") && has("<DIR>"));
    free(disk);
    disk = NULL;
}

/* ── Handing the machine to an OS ─────────────────────────────────────── */

/* The OS's view after SetVirtualAddressMap: everything at VOFF + pa. */
#define VOFF UINT64_C(0xE000000080000000)
/* and one page the OS has yet to fault in (paged_in once it has) */
#define PAGED_VA UINT64_C(0x8000000074710E40)
static bool paged_in;
static uint64_t paged_pa;
static bool fake_translate(void *ud, uint64_t va, uint64_t *pa) {
    (void)ud;
    if (paged_in && va >> 13 == PAGED_VA >> 13) {
        *pa = paged_pa + (va & 0x1FFF);
        return true;
    }
    if (va < VOFF || va - VOFF >= RAM_SIZE) return false;
    *pa = va - VOFF;
    return true;
}
static unsigned exit_boots;
static unsigned exit_cols = 99, exit_rows = 99;
static void fake_exit_boot(void *ud, unsigned cols, unsigned rows) {
    (void)ud;
    exit_boots++;
    exit_cols = cols;
    exit_rows = rows;
}
static uint8_t nvram[GEMU_EFI_NVRAM_MAX];
static size_t nvram_len;
static unsigned nvram_writes;
static void fake_nvram_write(void *ud, const void *d, size_t n) {
    (void)ud;
    CHECK(n <= sizeof nvram);
    memcpy(nvram, d, n);
    nvram_len = n;
    nvram_writes++;
}

static uint8_t sum8(uint64_t a, unsigned n) {
    uint8_t s = 0;
    while (n--) s += ram[a++];
    return s;
}
static uint64_t config_find(uint64_t st, uint32_t d1) {
    for (uint64_t i = 0, n = m64(st + 104), t = m64(st + 112); i < n; i++)
        if (rd_le(ram + t + 24 * i, 4) == d1) return m64(t + 24 * i + 16);
    return 0;
}
static bool table_crc_ok(uint64_t t) {
    uint32_t len = (uint32_t)rd_le(ram + t + 12, 4), crc = (uint32_t)rd_le(ram + t + 16, 4);
    le(ram + t + 16, 0, 4);
    bool ok = efi_crc32(ram + t, len, 0) == crc;
    le(ram + t + 16, crc, 4);
    return ok;
}

/* Whether the DSDT (through the system table's ACPI 2.0 RSDP, XSDT and
 * FADT's X_DSDT) holds the name `name`. */
static bool dsdt_has(uint64_t st, const char *name) {
    uint64_t rsdp = config_find(st, 0x8868E871), xsdt = rsdp ? m64(rsdp + 24) : 0;
    for (uint64_t e = xsdt + 36; xsdt && e < xsdt + rd_le(ram + xsdt + 4, 4); e += 8) {
        uint64_t t = m64(e);
        if (memcmp(ram + t, "FACP", 4)) continue;
        uint64_t dsdt = m64(t + 140);
        unsigned len = (unsigned)rd_le(ram + dsdt + 4, 4);
        CHECK(!memcmp(ram + dsdt, "DSDT", 4) && !sum8(dsdt, len));
        for (unsigned i = 36; i + 4 <= len; i++)
            if (!memcmp(ram + dsdt + i, name, 4)) return true;
    }
    return false;
}

static void test_os_handover(void) {
    GemuEfiPlatform p = boot_platform;
    p.fpswa_break = 0x100001;
    p.translate = fake_translate;
    p.exit_boot = fake_exit_boot;
    p.nvram_write = fake_nvram_write;
    p.hw = (GemuEfiHardware){
        .region = { { 0x0, 0xA0000, GEMU_EFI_REGION_RESERVED },
                    { 0xFEE00000, 0x200000, GEMU_EFI_REGION_MMIO },
                    { 0x7FF0000000, 0x10000000, GEMU_EFI_REGION_MMIO_RUNTIME } },
        .n_region = 3, .cpus = 2, .local_sapic = 0xFEE00000, .io_sapic = 0x80110000,
        .acpi_pm_port = 0x2000, .sci_irq = 9, .reset_value = 1,
        .pci_ecam = 0x7FF0000000, .pci_io_size = 0x1000000,
        .pci_mem_base = 0xC1000000, .pci_mem_size = 0x10000000, .pci_slots = 7, .pci_gsi = 16,
        .ps2 = true, .vendor = "GEMU", .product = "test-machine",
    };
    memset(ram, 0, RAM_SIZE);
    make_disk();
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&p, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
    CHECK(gemu_efi_cpu_runs(efi));
    svc(EFI_ROUTINE_LAUNCH, 0, 0, 0, 0, 0, false);
    uint64_t image = regs[2];
    regs[33] = regs[34] = 0;
    svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false);
    uint64_t st = regs[3], rt = m64(st + 88);

    /* ACPI 2.0: the RSDP (both checksums), its XSDT, the FADT and MADT. */
    uint64_t rsdp = config_find(st, 0x8868E871);
    CHECK(rsdp && rsdp == config_find(st, 0xEB9D2D30) && config_find(st, 0xEB9D2D31));
    CHECK(!memcmp(ram + rsdp, "RSD PTR ", 8) && !sum8(rsdp, 20) && !sum8(rsdp, 36));
    uint64_t xsdt = m64(rsdp + 24);
    CHECK(!memcmp(ram + xsdt, "XSDT", 4) && !sum8(xsdt, (unsigned)rd_le(ram + xsdt + 4, 4)));
    bool facp = false, apic = false;
    for (uint64_t e = xsdt + 36; e < xsdt + rd_le(ram + xsdt + 4, 4); e += 8) {
        uint64_t t = m64(e);
        CHECK(!sum8(t, (unsigned)rd_le(ram + t + 4, 4)));
        facp |= !memcmp(ram + t, "FACP", 4);
        apic |= !memcmp(ram + t, "APIC", 4);
    }
    CHECK(facp && apic);
    CHECK(dsdt_has(st, "PS2K") && !dsdt_has(st, "PS2M"));     /* no mouse on the port */

    /* FPSWA: revision 1.0 and a descriptor whose entry is the break stub. */
    static const uint8_t fpswa_d4[8] = { 0x9a, 0x29, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d };
    uint64_t sc = 0x200000, guid = sc + 0x100;
    put_guid(guid, 0xc41b6531, 0x97b9, 0x11d3, fpswa_d4);
    le(ram + sc, 64, 8);
    CHECK(SVC(LocateHandle, 2, guid, 0, sc, sc + 0x40) == EFI_SUCCESS && m64(sc) == 8);
    CHECK(SVC(HandleProtocol, m64(sc + 0x40), guid, sc + 8, 0, 0) == EFI_SUCCESS);
    uint64_t fpswa = m64(sc + 8), fpswa_entry = m64(m64(fpswa + 8));
    CHECK(rd_le(ram + fpswa, 4) == 0x10000 && fpswa_entry && !(fpswa_entry & 15));

    /* Variables: the non-volatile ones go to the machine, whole. */
    static const uint8_t gl_d4[8] = { 0x8b, 0x8c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    uint64_t vg = sc + 0x300, vn = sc + 0x340, vd = sc + 0x380;
    put_guid(vg, 0x12345678, 0x1234, 0x5678, gl_d4);
    unsigned w0 = nvram_writes;
    put_str16(vn, "Volatile");
    memcpy(ram + vd, "abc", 3);
    CHECK(SVC(SetVariable, vn, vg, 6, 3, vd) == EFI_SUCCESS && nvram_writes == w0);
    put_str16(vn, "Kept");
    CHECK(SVC(SetVariable, vn, vg, 7, 3, vd) == EFI_SUCCESS && nvram_writes == w0 + 1);
    CHECK(!memcmp(nvram, "GEMUNVAR", 8) && nvram_len > 20);
    put_str16(vn, "Gone");
    CHECK(SVC(SetVariable, vn, vg, 7, 3, vd) == EFI_SUCCESS && nvram_writes == w0 + 2);
    CHECK(SVC(SetVariable, vn, vg, 0, 0, 0) == EFI_SUCCESS && nvram_writes == w0 + 3);

    /* Notify functions for leaving boot services and for the virtual map:
     * the service asks for each to be called (r10, entry r14, gp r15,
     * arguments r16-r17), then goes on when called again. */
    uint64_t fn = sc + 0x400;
    le(ram + fn, 0x123450, 8);
    le(ram + fn + 8, 0x777, 8);
    CHECK(SVC(CreateEvent, 0x201, 16, fn, 0xC0DE, sc + 0x410) == EFI_SUCCESS);
    CHECK(SVC(CreateEvent, 0x60000202, 16, fn, 0xBEEF, sc + 0x418) == EFI_SUCCESS);
    uint64_t ev_exit = m64(sc + 0x410), ev_virt = m64(sc + 0x418);

    /* ExitBootServices with the map's key; the machine hears of it. */
    le(ram + sc, 0x3000, 8);
    CHECK(SVC(GetMemoryMap, sc, sc + 0x1000, sc + 8, sc + 16, sc + 24) == EFI_SUCCESS);
    uint64_t key = m64(sc + 8), dsz = m64(sc + 16), msize = m64(sc);
    CHECK(SVC(ExitBootServices, image, key + 1, 0, 0, 0) == EFI_INVALID_PARAMETER && !exit_boots);
    SVC(ExitBootServices, image, key, 0, 0, 0);
    CHECK(last_retry && regs[10] == 1 && regs[14] == 0x123450 && regs[15] == 0x777);
    CHECK(regs[16] == ev_exit && regs[17] == 0xC0DE && !exit_boots);
    CHECK(svc(EFI_SVC_ExitBootServices, image, key, 0, 0, 0, true) == EFI_SUCCESS);
    CHECK(!last_retry && !regs[10] && exit_boots == 1);
    CHECK(exit_cols == 0 && exit_rows == 0);   /* never asked: a PC's text mode */

    /* SetVirtualAddressMap: the runtime regions at VOFF + pa; the call
     * itself comes with the OS's (virtual) pointer to the map. */
    unsigned runtime = 0;
    for (uint64_t d = sc + 0x1000; d < sc + 0x1000 + msize; d += dsz)
        if (m64(d + 32) >> 63) { le(ram + d + 16, m64(d + 8) + VOFF, 8); runtime++; }
    CHECK(runtime >= 3);
    uint64_t gettime_desc = m64(rt + 24), gettime_entry = m64(gettime_desc);
    SVC(SetVirtualAddressMap, msize, dsz, 1, VOFF + sc + 0x1000, 0);
    CHECK(last_retry && regs[10] == 1 && regs[16] == ev_virt && regs[17] == 0xBEEF);
    CHECK(m64(st + 88) == rt);                  /* not converted before the drivers are */
    uint64_t early = sc + 0x420;                /* a driver converts its pointer meanwhile */
    le(ram + early, rt, 8);
    CHECK(SVC(ConvertPointer, 0, VOFF + early, 0, 0, 0) == EFI_SUCCESS && m64(early) == VOFF + rt);
    CHECK(svc(EFI_SVC_SetVirtualAddressMap, msize, dsz, 1, VOFF + sc + 0x1000, 0, true) == EFI_SUCCESS);
    CHECK(!last_retry);
    CHECK(SVC(SetVirtualAddressMap, msize, dsz, 1, VOFF + sc + 0x1000, 0) == EFI_UNSUPPORTED);
    CHECK(m64(st + 88) == VOFF + rt && m64(rt + 24) == VOFF + gettime_desc);
    CHECK(m64(gettime_desc) == VOFF + gettime_entry && m64(m64(fpswa + 8) - VOFF) == VOFF + fpswa_entry);
    CHECK(table_crc_ok(st) && table_crc_ok(rt));

    /* The OS's runtime calls: its pointers are virtual. */
    CHECK(SVC(GetTime, VOFF + sc + 0x100, 0, 0, 0, 0) == EFI_SUCCESS);
    CHECK(rd_le(ram + sc + 0x100, 2) == 2001 && ram[sc + 0x102] == 6);
    /* A pointer with no translation: the guest touches it (the touch
     * routine, at its virtual address, loads from it - the OS's TLB miss or
     * page fault) and the call runs again; still unmapped, it fails. */
    uint64_t touch = VOFF + thunks + EFI_TOUCH_ROUTINE_OFF;
    CHECK(SVC(GetTime, sc + 0x100, 0, 0, 0, 0) == EFI_INVALID_PARAMETER);   /* unmapped */
    CHECK(last_retry && regs[10] == 1 && regs[14] == touch && regs[16] == sc + 0x100);
    CHECK(svc(EFI_SVC_GetTime, sc + 0x100, 0, 0, 0, 0, true) == EFI_INVALID_PARAMETER);
    CHECK(!last_retry);
    /* paged in by the OS meanwhile: the call that runs again succeeds */
    paged_pa = (sc + 0x2000) & ~UINT64_C(0x1FFF);
    CHECK(SVC(GetTime, PAGED_VA, 0, 0, 0, 0) == EFI_INVALID_PARAMETER);
    CHECK(last_retry && regs[14] == touch && regs[16] == PAGED_VA);
    paged_in = true;
    CHECK(svc(EFI_SVC_GetTime, PAGED_VA, 0, 0, 0, 0, true) == EFI_SUCCESS && !last_retry);
    CHECK(rd_le(ram + paged_pa + (PAGED_VA & 0x1FFF), 2) == 2001);
    paged_in = false;
    /* the routine is there: ld1 r8 = [r32]; br.ret b0 */
    uint8_t want[16];
    efi_ia64_touch_routine(want);
    CHECK(!memcmp(ram + thunks + EFI_TOUCH_ROUTINE_OFF, want, 16));
    uint64_t ptr = sc + 0x200;
    le(ram + ptr, gettime_entry, 8);
    CHECK(SVC(ConvertPointer, 0, VOFF + ptr, 0, 0, 0) == EFI_SUCCESS && m64(ptr) == VOFF + gettime_entry);

    /* A firmware given that store has "Kept" and not the others after its
     * reset; damaged or foreign stores are refused. */
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&p, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi);
    nvram[nvram_len - 1] ^= 1;
    CHECK(!gemu_efi_load_nvram(efi, nvram, nvram_len));
    nvram[nvram_len - 1] ^= 1;
    CHECK(!gemu_efi_load_nvram(efi, nvram, 65536) && !gemu_efi_load_nvram(efi, "GEMU", 4));
    CHECK(gemu_efi_load_nvram(efi, nvram, nvram_len));
    memset(ram, 0, RAM_SIZE);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
    CHECK(gemu_efi_cpu_runs(efi));
    uint64_t size = sc + 0x3C0;
    put_guid(vg, 0x12345678, 0x1234, 0x5678, gl_d4);
    put_str16(vn, "Kept");
    le(ram + size, 16, 8);
    CHECK(SVC(GetVariable, vn, vg, 0, size, vd + 8) == EFI_SUCCESS && !memcmp(ram + vd + 8, "abc", 3));
    put_str16(vn, "Gone");
    CHECK(SVC(GetVariable, vn, vg, 0, size, vd + 8) == EFI_NOT_FOUND);
    put_str16(vn, "Volatile");
    CHECK(SVC(GetVariable, vn, vg, 0, size, vd + 8) == EFI_NOT_FOUND);
    free(disk);
    disk = NULL;
}

/* ── The menu's boot options ──────────────────────────────────────────── */

static uint8_t store[4096];
static size_t store_used;

/* A non-volatile EFI_GLOBAL_VARIABLE record in `store`. */
static void store_var(const char *name, const void *data, uint32_t len) {
    static const uint8_t global[16] = { 0x61, 0xDF, 0xE4, 0x8B, 0xCA, 0x93, 0xD2, 0x11,
                                        0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C };
    uint32_t nlen = (uint32_t)strlen(name) + 1, size = (32 + nlen * 2 + len + 7) & ~7u;
    uint8_t *r = store + 16 + store_used;
    memset(r, 0, size);
    le(r, size, 4); le(r + 4, 7, 4);
    memcpy(r + 8, global, 16);
    le(r + 24, nlen, 4); le(r + 28, len, 4);
    for (uint32_t i = 0; i < nlen; i++) le(r + 32 + 2 * i, (uint8_t)name[i], 2);
    memcpy(r + 32 + nlen * 2, data, len);
    store_used += size;
}

/* Boot#### `num`: `desc`, \EFI\BOOT\BOOTIA64.EFI on the MBR partition 1 of
 * the disk with signature `sig`. */
static void store_option(unsigned num, bool active, const char *desc, uint32_t sig) {
    static const char file[] = "\\EFI\\BOOT\\BOOTIA64.EFI";
    uint8_t opt[512] = { 0 }, *p = opt + 6;
    le(opt, active, 4);
    for (const char *c = desc; ; c++, p += 2) { le(p, (uint8_t)*c, 2); if (!*c) break; }
    p += 2;
    uint8_t *dp = p;
    p[0] = 4; p[1] = 1; le(p + 2, 42, 2);           /* hard drive: partition 1 */
    le(p + 4, 1, 4); le(p + 8, PART_START, 8); le(p + 16, DISK_BLOCKS - PART_START, 8);
    le(p + 24, sig, 4); p[40] = 1; p[41] = 1;
    p += 42;
    unsigned fl = 4 + (unsigned)sizeof file * 2;    /* file path */
    p[0] = 4; p[1] = 4; le(p + 2, fl, 2);
    for (unsigned i = 0; i < sizeof file; i++) le(p + 4 + 2 * i, (uint8_t)file[i], 2);
    p += fl;
    p[0] = 0x7F; p[1] = 0xFF; le(p + 2, 4, 2);
    p += 4;
    le(opt + 4, (uint64_t)(p - dp), 2);
    char name[16];
    snprintf(name, sizeof name, "Boot%04X", num);
    store_var(name, opt, (uint32_t)(p - opt));
}

/* The firmware with the store's variables, at its menu. */
static void start_with_store(void) {
    memcpy(store, "GEMUNVAR", 8);
    le(store + 8, 1, 4);
    le(store + 12, store_used, 4);
    le(store + 16 + store_used, efi_crc32(store, 16 + store_used, 0), 4);
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&boot_platform, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 1, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi && gemu_efi_load_nvram(efi, store, 16 + store_used + 4));
    memset(ram, 0, RAM_SIZE);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
}

static void test_menu_options(void) {
    make_disk();
    /* BootOrder: an inactive option, one that's there, one that isn't */
    store_used = 0;
    store_option(4, false, "Hidden", 0x12345678);
    store_option(3, true, "Test OS", 0x12345678);
    store_option(5, true, "Elsewhere", 0xDEADBEEF);
    static const uint16_t order[] = { 4, 3, 9, 5 };
    store_var("BootOrder", order, sizeof order);
    start_with_store();
    CHECK(has("Please select a boot option") && !gemu_efi_cpu_runs(efi));
    CHECK(has("Test OS") && has("Elsewhere") && !has("Hidden") && !has("Boot0009"));
    CHECK(highlighted("Test OS") && find("Elsewhere") == find("Test OS") + 1);
    /* a divider, then the firmware's own items */
    int r = find("EFI Shell");
    char row[128];
    CHECK(r == find("Elsewhere") + 2 && gemu_efi_screen_row(efi, (unsigned)r - 1, row, sizeof row));
    CHECK(strchr(row, (char)0xC7) && strchr(row, (char)0xC4) && strchr(row, (char)0xB6));
    tap(K_DOWN); tap(K_DOWN);
    CHECK(highlighted("EFI Shell") && has("Booting in") == false);
    tap(K_DOWN); tap(K_ENTER);
    CHECK(has("Back to the main menu"));
    tap(K_ESC);
    CHECK(highlighted("Boot From...") && has("Test OS"));
    tap(K_DOWN); tap(K_DOWN); tap(K_ENTER);             /* Power Off */
    CHECK(power_offs == 1);
    /* an option whose disk isn't here */
    start_with_store();
    tap(K_DOWN); tap(K_ENTER);
    CHECK(has("Boot0005 can't be started") && !gemu_efi_cpu_runs(efi));
    tap(' ');
    CHECK(highlighted("Test OS"));
    /* the one that's there boots, BootCurrent naming it */
    unsigned starts = cpu_starts;
    tap(K_ENTER);
    CHECK(has("Test OS (Boot0003)") && cpu_starts == starts + 1 && gemu_efi_cpu_runs(efi));
    uint16_t cur = 0;
    uint32_t len = sizeof cur;
    CHECK(efi_var_get(efi, efi_guid_global, "BootCurrent", &cur, &len, NULL) && cur == 3);
    free(disk);
    disk = NULL;
}

/* With a mouse on the 8042's aux port, the DSDT lists it. */
/* A loader that asked the console's mode (ELILO, which hands it to Linux)
 * leaves the display in that text geometry */
static void test_handover_console(void) {
    GemuEfiPlatform p = boot_platform;
    p.exit_boot = fake_exit_boot;
    p.hw = (GemuEfiHardware){ .local_sapic = 0xFEE00000, .io_sapic = 0x80110000,
                              .acpi_pm_port = 0x2000, .sci_irq = 9, .ps2 = true };
    make_disk();
    memset(ram, 0, RAM_SIZE);
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&p, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
    CHECK(gemu_efi_cpu_runs(efi));
    svc(EFI_ROUTINE_LAUNCH, 0, 0, 0, 0, 0, false);
    uint64_t image = regs[2];
    regs[33] = regs[34] = 0;
    svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false);
    const uint64_t sc = 0x200000, con = m64(regs[3] + 56);
    CHECK(SVC(ConOutQueryMode, 0, 2, sc, sc + 8, 0) == EFI_SUCCESS);
    CHECK(m64(sc) == 100 && m64(sc + 8) == 37);
    {   /* no screen_base: no Graphics Output */
        static const uint8_t gop_d4[8] = { 0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A };
        put_guid(sc + 0x200, 0x9042A9DE, 0x23DC, 0x4A38, gop_d4);
        CHECK(SVC(HandleProtocol, con, sc + 0x200, sc + 0x210, 0, 0) == EFI_UNSUPPORTED);
        static const uint8_t out_d4[8] = { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B };
        put_guid(sc + 0x300, 0x387477C2, 0x69C7, 0x11D2, out_d4);  /* the handle is right */
        CHECK(SVC(HandleProtocol, con, sc + 0x300, sc + 0x210, 0, 0) == EFI_SUCCESS);
    }
    le(ram + sc + 0x100, 0x3000, 8);
    CHECK(SVC(GetMemoryMap, sc + 0x100, sc + 0x1000, sc + 0x108, sc + 0x110, sc + 0x118)
          == EFI_SUCCESS);
    exit_boots = 0;
    CHECK(SVC(ExitBootServices, image, m64(sc + 0x108), 0, 0, 0) == EFI_SUCCESS);
    CHECK(exit_boots == 1 && exit_cols == 100 && exit_rows == 37);
    free(disk);
    disk = NULL;
}

/* The Graphics Output and UGA Draw protocols, on a screen of any mode. */
static uint32_t gfx_fb[1280 * 1024];
static unsigned gfx_w, gfx_h;
static uint32_t *gfx_screen(void *ud, unsigned w, unsigned h, unsigned *stride) {
    (void)ud;
    if (w > 1280 || h > 1024) return NULL;
    memset(gfx_fb, 0, sizeof gfx_fb);                   /* cleared, as DISPI does */
    gfx_w = w;
    gfx_h = h;
    *stride = w;
    return gfx_fb;
}

/* A service with eight register arguments and two more on the stack
 * (Blt's height and Delta, at sp+16 and sp+24). */
static uint64_t svc10(unsigned id, const uint64_t a[10]) {
    regs[2] = id;
    regs[9] = 0;
    regs[12] = cpu_at.sp;
    for (unsigned i = 0; i < 8; i++) regs[32 + i] = a[i];
    CHECK(cpu_at.sp + 32 <= RAM_SIZE);
    le(ram + cpu_at.sp + 16, a[8], 8);
    le(ram + cpu_at.sp + 24, a[9], 8);
    CHECK(gemu_efi_call(efi, GEMU_EFI_BREAK));
    return regs[8];
}
#define BLT(op, buf, sx, sy, dx, dy, w, h, delta) \
    svc10(EFI_SVC_GopBlt, (const uint64_t[10]){ gop, buf, op, sx, sy, dx, dy, w, h, delta })

static void test_gop(void) {
    GemuEfiPlatform p = boot_platform;
    p.screen = gfx_screen;
    p.screen_base = 0xC4000000;
    make_disk();
    memset(ram, 0, RAM_SIZE);
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&p, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
    CHECK(gemu_efi_cpu_runs(efi) && gfx_w == 800 && gfx_h == 600);
    svc(EFI_ROUTINE_LAUNCH, 0, 0, 0, 0, 0, false);
    uint64_t image = regs[2];
    regs[33] = regs[34] = 0;
    svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false);
    uint64_t st = regs[3], con = m64(st + 56), bs = m64(st + 96);
    thunks = m64(m64(bs + 24));
    const uint64_t sc = 0x200000;
    static const uint8_t gop_d4[8] = { 0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A };
    static const uint8_t uga_d4[8] = { 0xB8, 0x38, 0x77, 0xAA, 0x68, 0x8F, 0xB8, 0x39 };
    put_guid(sc, 0x9042A9DE, 0x23DC, 0x4A38, gop_d4);
    put_guid(sc + 0x10, 0x982C298B, 0xF4FA, 0x41CB, uga_d4);

    /* On the console's handle: the protocol, its mode as the screen is. */
    CHECK(SVC(HandleProtocol, con, sc, sc + 0x20, 0, 0) == EFI_SUCCESS);
    uint64_t gop = m64(sc + 0x20), mode = m64(gop + 24);
    CHECK(svc_of(m64(gop)) == EFI_SVC_GopQueryMode && svc_of(m64(gop + 8)) == EFI_SVC_GopSetMode &&
          svc_of(m64(gop + 16)) == EFI_SVC_GopBlt);
    CHECK(rd_le(ram + mode, 4) == 4 && rd_le(ram + mode + 4, 4) == 1);
    uint64_t info = m64(mode + 8);
    CHECK(rd_le(ram + info + 4, 4) == 800 && rd_le(ram + info + 8, 4) == 600 &&
          rd_le(ram + info + 12, 4) == 1 && rd_le(ram + info + 32, 4) == 800);
    CHECK(m64(mode + 16) == 36 && m64(mode + 24) == 0xC4000000 && m64(mode + 32) == 800 * 600 * 4);

    /* QueryMode: each mode's information in pool. */
    CHECK(SVC(GopQueryMode, gop, 3, sc + 0x30, sc + 0x38, 0) == EFI_SUCCESS);
    CHECK(m64(sc + 0x30) == 36 && rd_le(ram + m64(sc + 0x38) + 4, 4) == 1280 &&
          rd_le(ram + m64(sc + 0x38) + 8, 4) == 1024);
    CHECK(SVC(GopQueryMode, gop, 4, sc + 0x30, sc + 0x38, 0) == EFI_INVALID_PARAMETER);

    /* SetMode: the screen switched and cleared, Mode follows; a text mode
     * the screen can't hold is gone. */
    CHECK(SVC(ConOutQueryMode, 0, 2, sc + 0x40, sc + 0x48, 0) == EFI_SUCCESS);
    CHECK(SVC(GopSetMode, gop, 0, 0, 0, 0) == EFI_SUCCESS && gfx_w == 640 && gfx_h == 480);
    CHECK(rd_le(ram + mode + 4, 4) == 0 && m64(mode + 32) == 640 * 480 * 4 &&
          rd_le(ram + m64(mode + 8) + 4, 4) == 640);
    CHECK(SVC(ConOutQueryMode, 0, 2, sc + 0x40, sc + 0x48, 0) == EFI_UNSUPPORTED);
    CHECK(SVC(ConOutQueryMode, 0, 0, sc + 0x40, sc + 0x48, 0) == EFI_SUCCESS);
    CHECK(SVC(GopSetMode, gop, 4, 0, 0, 0) == EFI_UNSUPPORTED && gfx_w == 640);
    CHECK(SVC(GopSetMode, gop, 2, 0, 0, 0) == EFI_SUCCESS && gfx_w == 1024 && gfx_h == 768);

    /* Blt: fill, buffer to video, video to buffer, video to video. */
    const uint64_t buf = sc + 0x1000;
    le(ram + buf, 0x00123456, 4);
    CHECK(BLT(0, buf, 0, 0, 10, 20, 5, 3, 0) == EFI_SUCCESS);
    CHECK(gfx_fb[20 * 1024 + 10] == 0x123456 && gfx_fb[22 * 1024 + 14] == 0x123456);
    CHECK(gfx_fb[23 * 1024 + 10] == 0 && gfx_fb[20 * 1024 + 15] == 0 && gfx_fb[20 * 1024 + 9] == 0);
    for (unsigned i = 0; i < 4; i++) le(ram + buf + 0x100 + 4 * i, 0xA0 + i, 4);
    CHECK(BLT(2, buf + 0x100, 0, 0, 100, 50, 2, 2, 8) == EFI_SUCCESS);      /* 2x2, Delta 8 */
    CHECK(gfx_fb[50 * 1024 + 100] == 0xA0 && gfx_fb[50 * 1024 + 101] == 0xA1 &&
          gfx_fb[51 * 1024 + 100] == 0xA2 && gfx_fb[51 * 1024 + 101] == 0xA3);
    CHECK(BLT(2, buf + 0x100, 1, 1, 200, 60, 1, 1, 8) == EFI_SUCCESS);      /* from (1,1) */
    CHECK(gfx_fb[60 * 1024 + 200] == 0xA3);
    CHECK(BLT(1, buf + 0x200, 100, 50, 1, 0, 2, 2, 16) == EFI_SUCCESS);     /* to (1,0) */
    CHECK(rd_le(ram + buf + 0x204, 4) == 0xA0 && rd_le(ram + buf + 0x208, 4) == 0xA1 &&
          rd_le(ram + buf + 0x214, 4) == 0xA2 && rd_le(ram + buf + 0x218, 4) == 0xA3);
    for (unsigned i = 0; i < 3; i++) le(ram + buf + 0x300 + 4 * i, 0xB0 + i, 4);
    CHECK(BLT(2, buf + 0x300, 0, 0, 0, 0, 1, 3, 4) == EFI_SUCCESS);         /* a column */
    CHECK(BLT(3, 0, 0, 0, 0, 1, 1, 3, 0) == EFI_SUCCESS);                   /* down one */
    CHECK(gfx_fb[0] == 0xB0 && gfx_fb[1024] == 0xB0 && gfx_fb[2 * 1024] == 0xB1 &&
          gfx_fb[3 * 1024] == 0xB2);
    CHECK(BLT(0, buf, 0, 0, 10, 20, 0, 3, 0) == EFI_INVALID_PARAMETER);     /* no width */
    CHECK(BLT(0, buf, 0, 0, 1020, 20, 5, 1, 0) == EFI_INVALID_PARAMETER);   /* off the right */
    CHECK(BLT(3, 0, 0, 765, 0, 0, 1, 4, 0) == EFI_INVALID_PARAMETER);       /* off the bottom */
    CHECK(BLT(4, buf, 0, 0, 0, 0, 1, 1, 0) == EFI_INVALID_PARAMETER);

    /* UGA Draw: the same screen, by resolution. */
    CHECK(SVC(HandleProtocol, con, sc + 0x10, sc + 0x28, 0, 0) == EFI_SUCCESS);
    uint64_t uga = m64(sc + 0x28);
    CHECK(svc_of(m64(uga)) == EFI_SVC_UgaGetMode && svc_of(m64(uga + 16)) == EFI_SVC_UgaBlt);
    CHECK(SVC(UgaGetMode, uga, sc + 0x50, sc + 0x54, sc + 0x58, sc + 0x5C) == EFI_SUCCESS);
    CHECK(rd_le(ram + sc + 0x50, 4) == 1024 && rd_le(ram + sc + 0x54, 4) == 768 &&
          rd_le(ram + sc + 0x58, 4) == 32 && rd_le(ram + sc + 0x5C, 4) == 60);
    CHECK(SVC(UgaSetMode, uga, 800, 600, 16, 60) == EFI_UNSUPPORTED);
    CHECK(SVC(UgaSetMode, uga, 800, 500, 32, 60) == EFI_UNSUPPORTED);
    CHECK(SVC(UgaSetMode, uga, 1280, 1024, 32, 0) == EFI_SUCCESS && gfx_w == 1280);
    CHECK(rd_le(ram + mode + 4, 4) == 3);

    /* The image returns: the firmware's own screen again, its text on it. */
    CHECK(SVC(GopSetMode, gop, 0, 0, 0, 0) == EFI_SUCCESS && gfx_w == 640);
    svc(EFI_ROUTINE_LAUNCH_DONE, 0, 0, 0, 0, 0, false);
    CHECK(!gemu_efi_cpu_runs(efi) && gfx_w == 800 && gfx_h == 600);
    bool drawn = false;
    for (unsigned i = 0; i < 800 * 600 && !drawn; i++) drawn = gfx_fb[i] != 0;
    CHECK(drawn);
    free(disk);
    disk = NULL;
}

static void test_acpi_mouse(void) {
    GemuEfiPlatform p = boot_platform;
    p.hw = (GemuEfiHardware){ .local_sapic = 0xFEE00000, .io_sapic = 0x80110000,
                              .acpi_pm_port = 0x2000, .sci_irq = 9, .ps2 = true, .ps2_mouse = true };
    make_disk();
    memset(ram, 0, RAM_SIZE);
    gemu_efi_destroy(efi);
    efi = gemu_efi_create(&p, &(GemuEfiBootOptions){
        .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
    CHECK(efi);
    gemu_efi_reset(efi);
    gemu_efi_poll(efi);
    CHECK(gemu_efi_cpu_runs(efi));
    svc(EFI_ROUTINE_LAUNCH, 0, 0, 0, 0, 0, false);
    uint64_t image = regs[2];
    regs[33] = regs[34] = 0;
    svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false);
    CHECK(dsdt_has(regs[3], "PS2K") && dsdt_has(regs[3], "PS2M"));
    free(disk);
    disk = NULL;
}

/* With a battery: BAT0 and ADP0, GPE 0's method, the FADT's GPE0 block
 * and a mobile profile; without, none of it.  No _S4 either way. */
static void test_acpi_battery(void) {
    for (int with = 0; with < 2; with++) {
        GemuEfiPlatform p = boot_platform;
        p.hw = (GemuEfiHardware){ .local_sapic = 0xFEE00000, .io_sapic = 0x80110000,
                                  .acpi_pm_port = 0x2000, .sci_irq = 9, .ps2 = true,
                                  .gpe0_port = with ? 0x2010 : 0,
                                  .battery_port = with ? 0x2020 : 0 };
        make_disk();
        memset(ram, 0, RAM_SIZE);
        gemu_efi_destroy(efi);
        efi = gemu_efi_create(&p, &(GemuEfiBootOptions){
            .order = "c", .strict = true, .menu = 0, .reboot_timeout_ms = -1, .splash_time_ms = -1 });
        CHECK(efi);
        gemu_efi_reset(efi);
        gemu_efi_poll(efi);
        CHECK(gemu_efi_cpu_runs(efi));
        svc(EFI_ROUTINE_LAUNCH, 0, 0, 0, 0, 0, false);
        uint64_t image = regs[2];
        regs[33] = regs[34] = 0;
        svc(EFI_ROUTINE_START, image, 0, 0, 0, 0, false);
        uint64_t st = regs[3];
        CHECK(dsdt_has(st, "BAT0") == with && dsdt_has(st, "ADP0") == with &&
              dsdt_has(st, "_E00") == with && !dsdt_has(st, "_S4_") &&
              dsdt_has(st, "ACPI0003") == with && dsdt_has(st, "_S5_"));
        uint64_t rsdp = config_find(st, 0x8868E871), xsdt = m64(rsdp + 24), fadt = 0;
        for (uint64_t e = xsdt + 36; e < xsdt + rd_le(ram + xsdt + 4, 4); e += 8)
            if (!memcmp(ram + m64(e), "FACP", 4)) fadt = m64(e);
        CHECK(fadt && !sum8(fadt, 244));
        CHECK(rd_le(ram + fadt + 80, 4) == (with ? 0x2010u : 0) && ram[fadt + 92] == (with ? 4 : 0));
        CHECK(ram[fadt + 220] == (with ? 1 : 0) && m64(fadt + 224) == (with ? 0x2010u : 0));
        CHECK(ram[fadt + 45] == (with ? 2 : 4));
        free(disk);
        disk = NULL;
    }
}

int main(void) {
    test_menu();
    test_countdown();
    test_keys_stop_countdown();
    test_boot_from();
    test_reset_power_off();
    test_boot_options();
    test_shell();
    test_clock();
    test_state();
    test_boot();
    test_os_handover();
    test_menu_options();
    test_acpi_mouse();
    test_acpi_battery();
    test_handover_console();
    test_gop();
    gemu_efi_destroy(efi);
    efi = NULL;
    printf("gemu_efi: %u checks passed\n", checks);
    return 0;
}
