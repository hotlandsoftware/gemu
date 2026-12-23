/* GEMU EFI's boot manager: the menu, its countdown, -boot's order, and the
 * firmware's entry points (gemu_efi.h). */
#include "efi_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NS_PER_MS UINT64_C(1000000)
#define NS_PER_S  UINT64_C(1000000000)
/* A poll after a long gap (the machine paused, a save state loaded) moves
 * the firmware's clock by at most this much: its countdowns don't jump. */
#define EFI_MAX_STEP_NS (250 * NS_PER_MS)

/* The rows of the menu screen. */
#define ROW_TITLE   0
#define ROW_INFO    2
#define ROW_PROMPT  6
#define ROW_ITEMS   8
#define ROW_HELP    (EFI_ROWS - 4)
#define ROW_STATUS  (EFI_ROWS - 2)
#define ITEM_COL    4
#define ITEM_WIDTH  64

static const char *const main_items[] = {
    "EFI Shell", "Boot From...", "Reset System", "Power Off",
};
enum { MAIN_SHELL, MAIN_BOOT_FROM, MAIN_RESET, MAIN_POWER_OFF, MAIN_COUNT };
/* Boot From's items: the three media in GemuEfiMedia's order, then Back. */
enum { BOOT_FROM_BACK = 3, BOOT_FROM_COUNT };

const char *efi_media_name(GemuEfiMedia m) {
    return m == GEMU_EFI_DISK ? "Hard Drive" : m == GEMU_EFI_CDROM ? "CD-ROM" : "Floppy";
}

static uint64_t efi_countdown_ns(const GemuEfi *e) {
    if (e->boot.menu == 0) return 0;
    long ms = e->boot.splash_time_ms >= 0 ? e->boot.splash_time_ms : (long)GEMU_EFI_COUNTDOWN_MS;
    return (uint64_t)ms * NS_PER_MS;
}

/* ── Devices ──────────────────────────────────────────────────────────── */

void efi_scan_devices(GemuEfi *e) {
    unsigned n = e->p.device_count ? e->p.device_count(e->p.ud) : 0;
    e->n_dev = 0;
    for (unsigned i = 0; i < n && e->n_dev < EFI_MAX_DEVICES; i++) {
        GemuEfiDevice d;
        memset(&d, 0, sizeof d);
        if (!e->p.device_info || !e->p.device_info(e->p.ud, i, &d)) continue;
        d.name[sizeof d.name - 1] = '\0';
        e->dev_index[e->n_dev] = i;
        e->dev[e->n_dev++] = d;
    }
}

static unsigned efi_count_media(const GemuEfi *e, GemuEfiMedia m) {
    unsigned n = 0;
    for (unsigned i = 0; i < e->n_dev; i++)
        n += e->dev[i].media == m;
    return n;
}

/* ── -boot ────────────────────────────────────────────────────────────── */

/* This power-on's order: once= the first time, then order= (default "cda"),
 * and unless strict=on the other media after the listed ones. */
static void efi_boot_sequence(GemuEfi *e) {
    const char *list = e->boot.order[0] ? e->boot.order : "cda";
    if (e->boot.once[0] && !e->st.once_used) {
        list = e->boot.once;
        e->st.once_used = 1;
    }
    e->st.n_seq = 0;
    for (const char *p = list; *p; p++) {
        int m = *p == 'a' || *p == 'b' ? GEMU_EFI_FLOPPY : *p == 'c' ? GEMU_EFI_DISK
              : *p == 'd' ? GEMU_EFI_CDROM : -1;
        if (m < 0 || memchr(e->st.seq, m, e->st.n_seq)) continue;
        e->st.seq[e->st.n_seq++] = (uint8_t)m;
    }
    if (!e->boot.strict) {
        static const uint8_t dflt[3] = { GEMU_EFI_DISK, GEMU_EFI_CDROM, GEMU_EFI_FLOPPY };
        for (unsigned i = 0; i < 3; i++)
            if (!memchr(e->st.seq, dflt[i], e->st.n_seq))
                e->st.seq[e->st.n_seq++] = dflt[i];
    }
}

/* ── The menu ─────────────────────────────────────────────────────────── */

static unsigned efi_menu_count(const GemuEfi *e) {
    return e->st.menu == EFI_MENU_MAIN ? MAIN_COUNT : BOOT_FROM_COUNT;
}

static void efi_draw_item(GemuEfi *e, unsigned i) {
    char text[EFI_COLS + 1];
    if (e->st.menu == EFI_MENU_MAIN) {
        snprintf(text, sizeof text, "  %s", main_items[i]);
    } else if (i == BOOT_FROM_BACK) {
        snprintf(text, sizeof text, "  Back to the main menu");
    } else {
        /* The medium, and what of it is attached. */
        char what[48] = "(none attached)";
        unsigned n = 0;
        for (unsigned k = 0; k < e->n_dev; k++) {
            if (e->dev[k].media != (GemuEfiMedia)i) continue;
            if (!n++) snprintf(what, sizeof what, "%s%s", e->dev[k].name,
                               e->dev[k].present ? "" : " (no medium)");
        }
        if (n > 1) {
            size_t l = strlen(what);
            snprintf(what + l, sizeof what - l, " + %u more", n - 1);
        }
        snprintf(text, sizeof text, "  %-14s %s", efi_media_name((GemuEfiMedia)i), what);
    }
    char padded[ITEM_WIDTH + 1];
    snprintf(padded, sizeof padded, "%-*s", ITEM_WIDTH, text);
    uint8_t attr = i == e->st.sel ? EFI_HIGHLIGHT : EFI_NORMAL;
    for (unsigned c = 0; c < ITEM_WIDTH; c++) {
        e->st.attr = attr;
        efi_con_goto(e, ROW_ITEMS + i, ITEM_COL + c);
        efi_con_putc(e, padded[c]);
    }
    e->st.attr = EFI_NORMAL;
}

static void efi_draw_status(GemuEfi *e) {
    char text[EFI_COLS + 1] = "";
    if (e->st.timer == EFI_TIMER_AUTOBOOT) {
        uint64_t left = e->st.timer_ns > e->st.clock_ns ? e->st.timer_ns - e->st.clock_ns : 0;
        uint64_t secs = (left + NS_PER_S - 1) / NS_PER_S;
        e->st.timer_shown = secs;
        char order[48] = "";
        for (unsigned i = 0; i < e->st.n_seq; i++) {
            size_t l = strlen(order);
            snprintf(order + l, sizeof order - l, "%s%s", i ? ", " : "",
                     efi_media_name((GemuEfiMedia)e->st.seq[i]));
        }
        snprintf(text, sizeof text, "Booting in %u second%s (%s). Press any key to stop.",
                 (unsigned)secs, secs == 1 ? "" : "s", e->st.n_seq ? order : "nothing to try");
    }
    efi_con_line(e, ROW_STATUS, 2, EFI_BRIGHT, text);
}

static void efi_draw_menu(GemuEfi *e) {
    efi_con_cursor(e, false);
    efi_con_attr(e, EFI_NORMAL);
    efi_con_clear(e);
    char title[EFI_COLS + 1];
    snprintf(title, sizeof title, "GEMU EFI Boot Manager%*s", EFI_COLS - 2 - 21,
             "Version " EFI_VERSION " ");
    efi_con_line(e, ROW_TITLE, 0, EFI_TITLE, "");
    efi_con_line(e, ROW_TITLE, 1, EFI_TITLE, title);
    char line[EFI_COLS + 1];
    snprintf(line, sizeof line, "Machine     %s", e->p.machine ? e->p.machine : "IA-64");
    efi_con_line(e, ROW_INFO, 2, EFI_NORMAL, line);
    snprintf(line, sizeof line, "Processor   %s", e->p.processor ? e->p.processor : "Itanium");
    efi_con_line(e, ROW_INFO + 1, 2, EFI_NORMAL, line);
    snprintf(line, sizeof line, "Memory      %llu MB", (unsigned long long)(e->p.ram_size >> 20));
    efi_con_line(e, ROW_INFO + 2, 2, EFI_NORMAL, line);
    efi_con_line(e, ROW_PROMPT, 2, EFI_BRIGHT, e->st.menu == EFI_MENU_MAIN
                 ? "Please select a boot option" : "Boot From...");
    for (unsigned i = 0; i < efi_menu_count(e); i++)
        efi_draw_item(e, i);
    efi_con_line(e, ROW_HELP, 2, EFI_DIM, e->st.menu == EFI_MENU_MAIN
                 ? "Use Up and Down to choose an option, then Enter."
                 : "Use Up and Down to choose an option, then Enter. Esc goes back.");
    efi_draw_status(e);
}

void efi_enter_menu(GemuEfi *e, bool countdown) {
    e->st.phase = EFI_PHASE_MENU;
    e->st.menu = EFI_MENU_MAIN;
    e->st.sel = 0;
    e->st.timer = EFI_TIMER_NONE;
    if (countdown) {
        e->st.timer = EFI_TIMER_AUTOBOOT;
        e->st.timer_ns = e->st.clock_ns + efi_countdown_ns(e);
    }
    efi_scan_devices(e);
    efi_draw_menu(e);
}

static void efi_open_menu(GemuEfi *e, EfiMenu menu, unsigned sel) {
    e->st.menu = (uint8_t)menu;
    e->st.sel = (uint8_t)sel;
    efi_scan_devices(e);
    efi_draw_menu(e);
}

/* ── Booting ──────────────────────────────────────────────────────────── */

/* One device: true if it started an OS loader.  Stage 1 reads the first
 * block to show the device works, but starts nothing. */
static bool efi_boot_device(GemuEfi *e, unsigned k) {
    const GemuEfiDevice *d = &e->dev[k];
    efi_con_printf(e, "  %s: ", d->name);
    if (!d->present) {
        efi_con_puts(e, "no medium.\n");
        return false;
    }
    uint32_t bs = d->block_size ? d->block_size : 512;
    uint8_t *block = bs <= (1u << 16) ? malloc(bs) : NULL;
    bool ok = block && e->p.device_read &&
              e->p.device_read(e->p.ud, e->dev_index[k], 0, 1, block);
    free(block);
    if (!ok) {
        efi_con_puts(e, "can't be read.\n");
        return false;
    }
    efi_con_puts(e, "found, but this firmware can't start OS loaders yet.\n");
    return false;
}

/* Boot the media in `seq`, each device of each in turn. */
static void efi_boot(GemuEfi *e, const uint8_t *seq, unsigned n, bool automatic) {
    e->st.phase = EFI_PHASE_MESSAGE;
    e->st.timer = EFI_TIMER_NONE;
    efi_con_cursor(e, false);
    efi_con_attr(e, EFI_NORMAL);
    efi_con_clear(e);
    efi_scan_devices(e);
    bool booted = false;
    for (unsigned i = 0; i < n && !booted; i++) {
        GemuEfiMedia m = (GemuEfiMedia)seq[i];
        efi_con_attr(e, EFI_BRIGHT);
        efi_con_printf(e, "Booting from %s\n", efi_media_name(m));
        efi_con_attr(e, EFI_NORMAL);
        if (!efi_count_media(e, m))
            efi_con_printf(e, "  No %s is attached.\n",
                           m == GEMU_EFI_DISK ? "hard drive" : m == GEMU_EFI_CDROM
                           ? "CD-ROM drive" : "floppy drive");
        for (unsigned k = 0; k < e->n_dev && !booted; k++)
            if (e->dev[k].media == m) booted = efi_boot_device(e, k);
    }
    if (booted) return;
    efi_con_attr(e, EFI_BRIGHT);
    efi_con_puts(e, n ? "\nNo bootable device was found.\n" : "\nThere is nothing to boot.\n");
    efi_con_attr(e, EFI_NORMAL);
    if (automatic && e->boot.reboot_timeout_ms >= 0) {
        e->st.timer = EFI_TIMER_REBOOT;
        e->st.timer_ns = e->st.clock_ns + (uint64_t)e->boot.reboot_timeout_ms * NS_PER_MS;
        efi_con_printf(e, "Restarting in %ld ms (-boot reboot-timeout); "
                       "press any key for the boot menu.\n", e->boot.reboot_timeout_ms);
    } else {
        efi_con_puts(e, "Press any key for the boot menu.\n");
    }
}

/* ── Keys ─────────────────────────────────────────────────────────────── */

static int efi_key_code(uint32_t k) {
    switch (k) {
    case '\r': case '\n': case 0xff0d: case 0xff8d: return EFI_KEY_ENTER;
    case 27: case 0xff1b:                           return EFI_KEY_ESC;
    case 8: case 127: case 0xff08:                  return EFI_KEY_BACKSPACE;
    case 9: case 0xff09:                            return EFI_KEY_TAB;
    case 0xff52: case 0xff97: return EFI_KEY_UP;
    case 0xff54: case 0xff99: return EFI_KEY_DOWN;
    case 0xff51: case 0xff96: return EFI_KEY_LEFT;
    case 0xff53: case 0xff98: return EFI_KEY_RIGHT;
    case 0xff50: case 0xff95: return EFI_KEY_HOME;
    case 0xff57: case 0xff9c: return EFI_KEY_END;
    case 0xff55: case 0xff9a: return EFI_KEY_PGUP;
    case 0xff56: case 0xff9b: return EFI_KEY_PGDN;
    case 0xffff: case 0xff9f: return EFI_KEY_DELETE;
    default: break;
    }
    if (k >= 0xffbe && k <= 0xffc9) return EFI_KEY_F1 + (int)(k - 0xffbe);
    if (k >= 0x20 && k < 0x7f) return (int)k;
    return EFI_KEY_NONE;                        /* Shift, Ctrl, ... */
}

static void efi_menu_select(GemuEfi *e) {
    if (e->st.menu == EFI_MENU_MAIN) {
        switch (e->st.sel) {
        case MAIN_SHELL:     efi_shell_enter(e); break;
        case MAIN_BOOT_FROM: efi_open_menu(e, EFI_MENU_BOOT_FROM, 0); break;
        case MAIN_RESET:     if (e->p.reset) e->p.reset(e->p.ud); break;
        case MAIN_POWER_OFF: if (e->p.power_off) e->p.power_off(e->p.ud); break;
        }
    } else if (e->st.sel == BOOT_FROM_BACK) {
        efi_open_menu(e, EFI_MENU_MAIN, MAIN_BOOT_FROM);
    } else {
        uint8_t m = e->st.sel;
        efi_boot(e, &m, 1, false);
    }
}

static void efi_menu_key(GemuEfi *e, int key) {
    if (e->st.timer == EFI_TIMER_AUTOBOOT) {    /* any key stops the countdown */
        e->st.timer = EFI_TIMER_NONE;
        efi_draw_status(e);
    }
    unsigned n = efi_menu_count(e), old = e->st.sel;
    switch (key) {
    case EFI_KEY_UP:   e->st.sel = (uint8_t)((e->st.sel + n - 1) % n); break;
    case EFI_KEY_DOWN: e->st.sel = (uint8_t)((e->st.sel + 1) % n); break;
    case EFI_KEY_HOME: case EFI_KEY_PGUP: e->st.sel = 0; break;
    case EFI_KEY_END:  case EFI_KEY_PGDN: e->st.sel = (uint8_t)(n - 1); break;
    case EFI_KEY_ENTER: efi_menu_select(e); return;
    case EFI_KEY_ESC:
        if (e->st.menu == EFI_MENU_BOOT_FROM) efi_open_menu(e, EFI_MENU_MAIN, MAIN_BOOT_FROM);
        return;
    default: return;
    }
    if (e->st.sel != old) {
        efi_draw_item(e, old);
        efi_draw_item(e, e->st.sel);
    }
}

void gemu_efi_key(GemuEfi *e, uint32_t keysym, bool down) {
    int key = down ? efi_key_code(keysym) : EFI_KEY_NONE;
    if (key == EFI_KEY_NONE) return;
    switch ((EfiPhase)e->st.phase) {
    case EFI_PHASE_MENU:    efi_menu_key(e, key); break;
    case EFI_PHASE_MESSAGE: efi_enter_menu(e, false); break;
    case EFI_PHASE_SHELL:   efi_shell_key(e, key); break;
    }
}

/* ── Entry points ─────────────────────────────────────────────────────── */

GemuEfi *gemu_efi_create(const GemuEfiPlatform *platform, const GemuEfiBootOptions *boot) {
    GemuEfi *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->p = *platform;
    if (boot) {
        e->boot = *boot;
        e->boot.order[sizeof e->boot.order - 1] = '\0';
        e->boot.once[sizeof e->boot.once - 1] = '\0';
    } else {
        e->boot.menu = -1;
        e->boot.reboot_timeout_ms = -1;
        e->boot.splash_time_ms = -1;
    }
    return e;
}

void gemu_efi_destroy(GemuEfi *e) {
    free(e);
}

void gemu_efi_reset(GemuEfi *e) {
    uint8_t once_used = e->st.once_used;
    memset(&e->st, 0, sizeof e->st);
    e->st.magic = EFI_STATE_MAGIC;
    e->st.once_used = once_used;
    e->last_ns = 0;
    efi_con_init(e);
    efi_boot_sequence(e);
    efi_enter_menu(e, true);
}

void gemu_efi_poll(GemuEfi *e) {
    uint64_t now = e->p.clock_ns ? e->p.clock_ns(e->p.ud) : 0;
    if (e->last_ns && now > e->last_ns) {
        uint64_t step = now - e->last_ns;
        e->st.clock_ns += step < EFI_MAX_STEP_NS ? step : EFI_MAX_STEP_NS;
    }
    e->last_ns = now ? now : 1;
    if (e->st.timer == EFI_TIMER_NONE) return;
    if (e->st.clock_ns >= e->st.timer_ns) {
        EfiTimer t = (EfiTimer)e->st.timer;
        e->st.timer = EFI_TIMER_NONE;
        if (t == EFI_TIMER_AUTOBOOT)
            efi_boot(e, e->st.seq, e->st.n_seq, true);
        else if (e->p.reset)
            e->p.reset(e->p.ud);
        return;
    }
    if (e->st.timer == EFI_TIMER_AUTOBOOT) {
        uint64_t left = e->st.timer_ns - e->st.clock_ns;
        if ((left + NS_PER_S - 1) / NS_PER_S != e->st.timer_shown)
            efi_draw_status(e);
    }
}

bool gemu_efi_owns_keyboard(const GemuEfi *e) {
    (void)e;
    return true;                /* stage 1: nothing else runs */
}

bool gemu_efi_cpu_runs(const GemuEfi *e) {
    (void)e;
    return false;
}

void *gemu_efi_state(GemuEfi *e, size_t *len) {
    *len = sizeof e->st;
    return &e->st;
}
