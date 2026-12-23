/* GEMU EFI (firmware/ia64-efi) on a fake platform: the boot manager's menu,
 * its countdown and -boot's order, the shell, reset and power off, the
 * clock and the save state. */
#include "gemu_efi.h"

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
        *d = (GemuEfiDevice){ GEMU_EFI_DISK, true, 512, 131072, "SCSI disk (ID 0)" };
        return true;
    }
    if (i == 2) {
        *d = (GemuEfiDevice){ GEMU_EFI_CDROM, cd_present, 2048, cd_present ? 1000 : 0,
                              "SCSI CD-ROM (ID 2)" };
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
 * light gray. */
static bool highlighted(const char *item) {
    int r = find(item);
    if (r < 0) return false;
    return fb[((unsigned)r * 16 + 8) * GEMU_EFI_SCREEN_W + 4 * 8] == 0xAAAAAA;
}

/* ── Tests ────────────────────────────────────────────────────────────── */

static void test_menu(void) {
    unsigned before = screens;
    start(NULL);
    CHECK(screens == before + 1);
    CHECK(find("GEMU EFI Boot Manager") == 0);
    CHECK(fb[0] == 0x0000AA);                               /* the title bar */
    CHECK(has("Machine     test-machine") && has("Memory      512 MB"));
    CHECK(has("Please select a boot option"));
    CHECK(has("EFI Shell") && has("Boot From...") && has("Reset System") && has("Power Off"));
    CHECK(highlighted("EFI Shell") && !highlighted("Power Off"));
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
    CHECK(has("SCSI disk (ID 0): found, but this firmware can't start OS loaders yet."));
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
    CHECK(find("GEMU EFI Shell version 0.1") == 0);
    CHECK(has("Device mapping table"));
    CHECK(has("blk0 : Hard Drive SCSI disk (ID 0), 64 MB"));
    CHECK(has("blk1 : CD-ROM     SCSI CD-ROM (ID 2), no medium"));
    CHECK(has("Shell>"));
    run_ms(10000);
    CHECK(!has("Booting from"));                            /* no countdown here */
    type("ver\r");
    CHECK(has("GEMU EFI version 0.1 on test-machine, Itanium (Merced)"));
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
    gemu_efi_destroy(efi);
    efi = NULL;
    printf("gemu_efi: %u checks passed\n", checks);
    return 0;
}
