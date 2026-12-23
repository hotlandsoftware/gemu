/* The generic IA-64 machine on the core (stage I1), on ia64-firmware.bin
 * and the Windows XP 64-bit CD (roms/; IA64_FW=FILE, IA64_CD=FILE; the
 * boot part is skipped without them): from power-on to the CD's prompt
 * and its "No bootable image found" (no key pressed), reported at time
 * base targets (ITC ticks, 200 MHz, one per slot here), on the
 * machine's deterministic clock (GEMU_CPI=1, GEMU_FIXED_TIME: 5 ns a
 * time-base tick from 2001-06-01).  Run: ninja check-generic_ia64_core */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include <stdint.h>
#include "test_env.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FAKE_EPOCH 991353600     /* 2001-06-01 00:00:00 UTC */

#include "../hardware/machine/ia64/machine_generic_ia64.c"
#include "gemu/sha256.h"

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static FILE *rep;

/* The machine to time base tb (or a halt, a breakpoint, a watchpoint). */
static void generic_run_to(Ia64GenericState *s, uint64_t tb) {
    GemuMachine *m = s->core->machine;
    while (!s->halted && merced_get_time_base(s->cpu) < tb) {
        uint64_t before = merced_get_time_base(s->cpu);
        gemu_machine_run_until(m, gemu_machine_time(m) + gemu_clocks(GENERIC_ITC_HZ, tb - before));
        if (merced_get_time_base(s->cpu) == before) break;      /* stopped */
        if (gemu_monitor_is_paused(s->monitor)) break;
    }
}

static void run_to(Ia64GenericState *s, uint64_t tb) { generic_run_to(s, tb); }
void generic_ia64_core_checks(GenericConfig *c, const char *fw);
static void generic_ia64_efi_checks(const GenericConfig *c);

static void hash(const char *label, const void *p, size_t n) {
    uint8_t d[GEMU_SHA256_DIGEST_LEN];
    GemuSha256Ctx c;
    gemu_sha256_init(&c);
    gemu_sha256_update(&c, p, n);
    gemu_sha256_final(&c, d);
    char hex[65];
    gemu_sha256_hex(d, hex);
    fprintf(rep, " %s %.12s", label, hex);
}

static void report(Ia64GenericState *s, uint64_t tb) {
    fprintf(rep, "%5llu M", (unsigned long long)(tb / 1000000u));
    hash("ram", s->ram, (size_t)s->ram_size);
    hash("fb", s->fb, sizeof s->fb);
    hash("nvram", s->qemu_nvram, sizeof s->qemu_nvram);
    hash("sapic", s->iosapic_redir, sizeof s->iosapic_redir);
    const char *dump = getenv("FB_DUMP");       /* FB_DUMP=PREFIX: the screen as PREFIX-<M>.ppm */
    if (dump) {
        char path[600];
        snprintf(path, sizeof path, "%s-%llu.ppm", dump, (unsigned long long)(tb / 1000000u));
        generic_screendump(s, path);
    }
    fprintf(rep, " ip %016llX insts %llu tb %llu halted %d\n", (unsigned long long)s->cpu->ip,
            (unsigned long long)s->cpu->ninsts,
            (unsigned long long)merced_get_time_base(s->cpu), s->halted);
}

/* ENV=FILE, or NAME in roms/ from the run directory (ninja check runs
 * each test in build/tests/run/NAME-XXXX); NULL if it isn't there. */
static const char *find(const char *env, const char *name, char *buf, size_t len) {
    const char *e = getenv(env);
    static const char *const ups[] = { "../../../../roms/", "../../../roms/", "roms/" };
    for (int i = 0; i < (e ? 1 : 3); i++) {
        if (e) snprintf(buf, len, "%s", e);
        else snprintf(buf, len, "%s%s", ups[i], name);
        FILE *f = fopen(buf, "rb");
        if (f) { fclose(f); return buf; }
    }
    return NULL;
}

int main(int argc, char **argv) {
    (void)argv;
    rep = stderr;
    setenv("GEMU_FIXED_TIME", "991353600", 1);
    setenv("GEMU_CPI", "1", 1);
    static char fw_buf[512], cd_buf[512];
    const char *fw = find("IA64_FW", "ia64-firmware.bin", fw_buf, sizeof fw_buf);
    const char *cd = find("IA64_CD", "XPItanium.iso", cd_buf, sizeof cd_buf);
    GenericConfig c;
    memset(&c, 0, sizeof c);
    c.ram_size = UINT64_C(512) << 20;
    c.nvram = "none";                       /* never the user's ~/.gemu files */
    c.display_type = GEMU_DISPLAY_NONE;
    c.jit = getenv("IA64_JIT") != NULL;      /* the new build's fast path through the JIT */
    if (!fw || !cd) {
        fprintf(rep, "generic_ia64_core: boot skipped (no ia64-firmware.bin or XPItanium.iso)\n");
    } else {
        char opt[700];
        snprintf(opt, sizeof opt, "if=ide,index=2,media=cdrom,file=%s,readonly=on", cd);
        CHECK(gemu_drive_add(opt));
        Ia64GenericState *s = ia64_generic_create(&c);
        CHECK(s && ia64_generic_load_firmware(s, fw));
        static const uint64_t at[] = { 10, 50, 100, 200, 400, 700, 1000, 1500, 2000, 3000 };
        /* ninja check (no argument) stops at 200 M: the whole boot takes a minute */
        for (size_t i = 0; i < sizeof at / sizeof at[0] && (argc > 1 || at[i] <= 200); i++) {
            run_to(s, at[i] * 1000000u);
            if (argc > 1) report(s, at[i] * 1000000u);
        }
        CHECK(!s->halted);
        ia64_generic_destroy(s);
    }
    if (argc < 2) {
        generic_ia64_core_checks(&c, fw);
        generic_ia64_efi_checks(&c);
    }
    fprintf(rep, "generic_ia64_core: %u checks passed\n", checks);
    return 0;
}

/* The core machine's own checks (stage I1). */
void generic_ia64_core_checks(GenericConfig *c, const char *fw) {
    Ia64GenericState *s = ia64_generic_create(c);
    CHECK(s && s->core->slot_ticks == 1 && !s->core->host_time);
    char buf[512];
    gemu_device_describe(s->core->cpu, buf, sizeof buf);
    CHECK(s->core->vga && s->core->com1 && s->core->ram);
    /* the clock: the PM timer and the RTC follow the time base */
    merced_advance_itc(s->cpu, GENERIC_ITC_HZ * 3 + 7);     /* 3 s and 35 ns */
    CHECK(generic_rtc_seconds(s) == FAKE_EPOCH + 3);
    CHECK(generic_acpi_pm_ticks(s) == (uint32_t)(3 * GENERIC_ACPI_PM_HZ + 35 * GENERIC_ACPI_PM_HZ / 1000000000u));
    CHECK(bus_read(s, GENERIC_ACPI_PM_BASE + 8, 4) == generic_acpi_pm_ticks(s));
    ia64_generic_destroy(s);
    if (!fw) return;

    /* with the firmware: frames are INSTR_PER_FRAME slots of the time base;
     * a state taken mid-boot reloads, and another machine runs on alike */
    s = ia64_generic_create(c);
    Ia64GenericState *t = ia64_generic_create(c);
    CHECK(s && t && ia64_generic_load_firmware(s, fw) && ia64_generic_load_firmware(t, fw));
    uint64_t tb0 = merced_get_time_base(s->cpu);
    generic_frame(s);
    CHECK(merced_get_time_base(s->cpu) - tb0 == INSTR_PER_FRAME && s->cpu->ninsts == INSTR_PER_FRAME);
    generic_run_to(s, 50000000);
    uint8_t *a, *b;
    size_t na, nb;
    CHECK(gemu_machine_save_state(s->core->machine, &a, &na));
    generic_run_to(s, 60000000);
    CHECK(gemu_machine_load_state(s->core->machine, a, na));
    CHECK(gemu_machine_save_state(s->core->machine, &b, &nb));
    CHECK(na == nb && !memcmp(a, b, na));
    free(b);
    CHECK(gemu_machine_load_state(t->core->machine, a, na));
    generic_run_to(s, 80000000);
    generic_run_to(t, 80000000);
    CHECK(!memcmp(s->ram, t->ram, (size_t)s->ram_size) && !memcmp(s->fb, t->fb, sizeof s->fb) &&
          s->cpu->ip == t->cpu->ip && s->cpu->ninsts == t->cpu->ninsts);
    free(a);
    ia64_generic_destroy(t);
    ia64_generic_destroy(s);
}

/* GEMU EFI's screen row holding `text`, or -1. */
static int efi_row(Ia64GenericState *s, const char *text) {
    char row[128];
    for (unsigned r = 0; gemu_efi_screen_row(s->efi, r, row, sizeof row); r++)
        if (strstr(row, text)) return (int)r;
    return -1;
}

static void efi_keys(Ia64GenericState *s, const uint32_t *keys, size_t n) {
    for (size_t i = 0; i < n; i++)
        CHECK(generic_key_queue(s, keys[i]));
    generic_ps2_feed(s);
}

/* Without -bios: the built-in GEMU EFI on the standard VGA, the machine's
 * keys going to it, its menu's reset and power off, its save state. */
static void generic_ia64_efi_checks(const GenericConfig *c) {
    GenericConfig e = *c;
    e.builtin_firmware = true;
    Ia64GenericState *s = ia64_generic_create(&e), *t = ia64_generic_create(&e);
    CHECK(s && s->efi && s->qemu_firmware && generic_vbe_enabled(&s->vbe));
    CHECK(!generic_cpu_runs(s) && gemu_efi_owns_keyboard(s->efi));
    const uint32_t *px = generic_render_frame(s);
    CHECK(s->pic_w == 800 && s->pic_h == 600 && (px[0] & 0xFFFFFF) == 0x0000AA);
    CHECK(efi_row(s, "GEMU EFI Boot Manager") == 0 && efi_row(s, "Running on Itanium (Merced) on ") > 0);
    CHECK(efi_row(s, "Booting in 5 seconds (Hard Drive, CD-ROM, Floppy)") > 0);
    /* keys through the machine's queue: no PS/2 bytes, the menu moves */
    static const uint32_t down_enter[] = { 0xff54, '\r' };
    efi_keys(s, down_enter, 2);
    CHECK(i8042_empty(&s->kbc) && efi_row(s, "Back to the main menu") > 0);
    /* the state carries the firmware: another machine shows the same */
    uint8_t *a;
    size_t na;
    CHECK(gemu_machine_save_state(s->core->machine, &a, &na));
    static const uint32_t esc[] = { 0x1b };
    efi_keys(s, esc, 1);
    CHECK(efi_row(s, "Back to the main menu") < 0);
    CHECK(gemu_machine_load_state(s->core->machine, a, na));
    CHECK(efi_row(s, "Back to the main menu") > 0);
    CHECK(gemu_machine_load_state(t->core->machine, a, na));
    CHECK(efi_row(t, "Back to the main menu") > 0);
    free(a);
    /* Reset System and Power Off ask the machine */
    static const uint32_t to_reset[] = { 0x1b, 0xff54, '\r' };
    efi_keys(s, to_reset, 3);
    CHECK(s->reset_requested && !s->poweroff_requested);
    generic_machine_reset(s);
    CHECK(!s->reset_requested && efi_row(s, "Booting in 5 seconds") > 0);
    static const uint32_t to_off[] = { 0xff57, '\r' };
    efi_keys(s, to_off, 2);
    CHECK(s->poweroff_requested);
    ia64_generic_destroy(t);
    ia64_generic_destroy(s);
}
