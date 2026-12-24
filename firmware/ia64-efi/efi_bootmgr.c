/* GEMU EFI's boot manager: the menu, its countdown, -boot's order, and the
 * firmware's entry points (gemu_efi.h). */
#include "efi_priv.h"
#include <ctype.h>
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
#define ROW_PROMPT  4
#define ROW_ITEMS   7           /* the box's top border is the row above */
#define ROW_HELP    (EFI_ROWS - 4)
#define ROW_STATUS  (EFI_ROWS - 2)
#define BOX_MIN     32          /* the box's inside, in columns: at least */
#define BOX_ATTR    EFI_ATTR(EFI_WHITE, EFI_BLUE)
#define ITEM_ATTR   EFI_ATTR(EFI_LIGHTGRAY, EFI_BLUE)

static const char *const main_items[] = {
    "EFI Shell", "Boot From...", "Reset System", "Power Off",
};
enum { MAIN_SHELL, MAIN_BOOT_FROM, MAIN_RESET, MAIN_POWER_OFF, MAIN_COUNT };
/* Boot From's items: the three media in GemuEfiMedia's order, then Back. */
enum { BOOT_FROM_BACK = 3, BOOT_FROM_COUNT };

const char *efi_media_name(GemuEfiMedia m) {
    return m == GEMU_EFI_DISK ? "Hard Drive" : m == GEMU_EFI_CDROM ? "CD-ROM" : "Floppy";
}

static int strncasecmp_ascii(const char *a, const char *b, size_t n) {
    for (; n--; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
    return 0;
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

/* The main menu lists the saved boot options first: the active Boot####
 * in BootOrder, as many as fit, then main_items. */
#define EFI_MENU_OPTIONS 16

/* Boot#### `num`'s description, if it's there and active. */
static bool efi_option_desc(GemuEfi *e, unsigned num, char *desc, size_t len) {
    char var[16];
    uint8_t opt[4096];
    uint32_t olen = sizeof opt;
    snprintf(var, sizeof var, "Boot%04X", num);
    if (!efi_var_get(e, efi_guid_global, var, opt, &olen, NULL) || olen > sizeof opt ||
        olen < 8 || !(opt[0] & 1))                              /* LOAD_OPTION_ACTIVE */
        return false;
    size_t n = 0;
    for (uint32_t off = 6; off + 1 < olen && (opt[off] | opt[off + 1]); off += 2) {
        uint16_t ch = (uint16_t)(opt[off] | opt[off + 1] << 8);
        if (n + 1 < len) desc[n++] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
    }
    desc[n] = '\0';
    if (!n) snprintf(desc, len, "Boot%04X", num);
    return true;
}

/* The boot options the main menu lists: how many, their numbers in `nums`. */
static unsigned efi_menu_options(GemuEfi *e, uint16_t *nums) {
    uint16_t order[64];
    uint32_t olen = sizeof order;
    unsigned n = 0;
    if (e->st.menu != EFI_MENU_MAIN ||
        !efi_var_get(e, efi_guid_global, "BootOrder", order, &olen, NULL) || olen > sizeof order)
        return 0;
    char desc[2];
    for (uint32_t i = 0; i < olen / 2 && n < EFI_MENU_OPTIONS; i++)
        if (efi_option_desc(e, order[i], desc, sizeof desc)) {
            if (nums) nums[n] = order[i];
            n++;
        }
    return n;
}

static unsigned efi_menu_count(GemuEfi *e) {
    return e->st.menu == EFI_MENU_MAIN ? efi_menu_options(e, NULL) + MAIN_COUNT : BOOT_FROM_COUNT;
}

/* Item i's row: below a divider when it's past the boot options. */
static unsigned efi_item_row(GemuEfi *e, unsigned i) {
    unsigned nb = efi_menu_options(e, NULL);
    return ROW_ITEMS + i + (nb && i >= nb);
}

/* An item's text, as the menu shows it. */
static void efi_item_text(GemuEfi *e, unsigned i, char *text, size_t len) {
    uint16_t nums[EFI_MENU_OPTIONS];
    unsigned nb = efi_menu_options(e, nums);
    if (e->st.menu == EFI_MENU_MAIN && i < nb) {
        char desc[80];
        efi_option_desc(e, nums[i], desc, sizeof desc);
        snprintf(text, len, "  %s", desc);
    } else if (e->st.menu == EFI_MENU_MAIN) {
        snprintf(text, len, "  %s", main_items[i - nb]);
    } else if (i == BOOT_FROM_BACK) {
        snprintf(text, len, "  Back to the main menu");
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
        snprintf(text, len, "  %-14s %s", efi_media_name((GemuEfiMedia)i), what);
    }
}

/* The box around the items: its inside's width (the longest item and a
 * margin), and its left border's column, centred. */
static unsigned efi_box_width(GemuEfi *e) {
    unsigned w = BOX_MIN;
    for (unsigned i = 0; i < efi_menu_count(e); i++) {
        char text[EFI_COLS + 1];
        efi_item_text(e, i, text, sizeof text);
        if (strlen(text) + 2 > w) w = (unsigned)strlen(text) + 2;
    }
    return w > EFI_COLS - 2 ? EFI_COLS - 2 : w;
}
static unsigned efi_box_col(unsigned width) { return (EFI_COLS - width - 2) / 2; }

static void efi_cell(GemuEfi *e, unsigned row, unsigned col, uint8_t attr, unsigned char c) {
    e->st.attr = attr;
    efi_con_goto(e, row, col);
    efi_con_putc(e, (char)c);
}

static void efi_draw_item(GemuEfi *e, unsigned i) {
    char text[EFI_COLS + 1];
    efi_item_text(e, i, text, sizeof text);
    unsigned w = efi_box_width(e), col = efi_box_col(w) + 1;
    size_t n = strlen(text);
    uint8_t attr = i == e->st.sel ? EFI_HIGHLIGHT : ITEM_ATTR;
    for (unsigned c = 0; c < w; c++)
        efi_cell(e, efi_item_row(e, i), col + c, attr, c < n ? (unsigned char)text[c] : ' ');
    e->st.attr = EFI_NORMAL;
}

/* A double-line box, blue inside, around the items. */
static void efi_draw_box(GemuEfi *e) {
    unsigned w = efi_box_width(e), col = efi_box_col(w), n = efi_menu_count(e);
    unsigned nb = efi_menu_options(e, NULL);
    unsigned top = ROW_ITEMS - 1, bottom = ROW_ITEMS + n + (nb > 0);
    for (unsigned c = 1; c <= w; c++) {
        efi_cell(e, top, col + c, BOX_ATTR, 0xCD);              /* = */
        efi_cell(e, bottom, col + c, BOX_ATTR, 0xCD);
    }
    efi_cell(e, top, col, BOX_ATTR, 0xC9);                      /* corners */
    efi_cell(e, top, col + w + 1, BOX_ATTR, 0xBB);
    efi_cell(e, bottom, col, BOX_ATTR, 0xC8);
    efi_cell(e, bottom, col + w + 1, BOX_ATTR, 0xBC);
    for (unsigned r = ROW_ITEMS; r < bottom; r++) {
        efi_cell(e, r, col, BOX_ATTR, 0xBA);                    /* sides */
        efi_cell(e, r, col + w + 1, BOX_ATTR, 0xBA);
    }
    if (nb) {                                   /* the boot options' divider */
        unsigned r = ROW_ITEMS + nb;
        efi_cell(e, r, col, BOX_ATTR, 0xC7);
        for (unsigned c = 1; c <= w; c++) efi_cell(e, r, col + c, BOX_ATTR, 0xC4);
        efi_cell(e, r, col + w + 1, BOX_ATTR, 0xB6);
    }
    e->st.attr = EFI_NORMAL;
}

/* A row of the screen with `text` centred on it. */
static void efi_center(GemuEfi *e, unsigned row, uint8_t attr, const char *text) {
    size_t n = strlen(text);
    efi_con_line(e, row, 0, attr, "");
    efi_con_line(e, row, n < EFI_COLS ? (unsigned)(EFI_COLS - n) / 2 : 0, attr, text);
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
    efi_center(e, ROW_STATUS, EFI_BRIGHT, text);
}

static void efi_draw_menu(GemuEfi *e) {
    efi_con_cursor(e, false);
    efi_con_attr(e, EFI_NORMAL);
    efi_con_clear(e);
    efi_center(e, ROW_TITLE, EFI_TITLE, "GEMU EFI Boot Manager");
    char line[EFI_COLS + 1];
    snprintf(line, sizeof line, "Running on %s on %llu MB of RAM",
             e->p.processor ? e->p.processor : "Itanium",
             (unsigned long long)(e->p.ram_size >> 20));
    efi_center(e, ROW_INFO, EFI_NORMAL, line);
    efi_center(e, ROW_PROMPT, EFI_BRIGHT, e->st.menu == EFI_MENU_MAIN
                 ? "Please select a boot option" : "Boot From...");
    for (unsigned i = 0; i < efi_menu_count(e); i++)
        efi_draw_item(e, i);
    efi_draw_box(e);
    /* \x18\x19: the font's up and down arrows */
    efi_center(e, ROW_HELP, EFI_DIM, e->st.menu == EFI_MENU_MAIN
               ? "\x18\x19 navigate    Enter select"
               : "\x18\x19 navigate    Enter select    Esc back");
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
    /* The variables and partitions, for the boot options it lists. */
    if (!e->st.run.active) efi_run_init(e);
    efi_draw_menu(e);
}

static void efi_open_menu(GemuEfi *e, EfiMenu menu, unsigned sel) {
    e->st.menu = (uint8_t)menu;
    e->st.sel = (uint8_t)sel;
    efi_scan_devices(e);
    efi_draw_menu(e);
}

/* Back from Boot From to the main menu, on its Boot From item. */
static void efi_back_to_main(GemuEfi *e) {
    e->st.menu = EFI_MENU_MAIN;
    efi_open_menu(e, EFI_MENU_MAIN, efi_menu_options(e, NULL) + MAIN_BOOT_FROM);
}

/* ── Booting ──────────────────────────────────────────────────────────── */

/* Start the image at `path` on blk k: true if the processor now runs it. */
bool efi_start_file(GemuEfi *e, int k, const char *path, const uint8_t *options,
                    uint32_t options_len, int boot_number) {
    uint8_t *data;
    uint64_t size, st;
    if (!efi_fat_load(e, k, path, &data, &size)) return false;
    /* Its file path node, for LoadedImage.FilePath */
    size_t n = strlen(path);
    uint64_t fp = efi_alloc_fw(e, 4 + (n + 1) * 2 + 4, EfiBootServicesData);
    if (fp) {
        efi_wr(e, fp, 0x0404, 2);
        efi_wr(e, fp + 2, 4 + (n + 1) * 2, 2);
        for (size_t i = 0; i < n; i++) efi_wr(e, fp + 4 + 2 * i, (uint8_t)path[i], 2);
        efi_wr(e, fp + 4 + (n + 1) * 2, 0x0004FF7F, 4);
    }
    efi_con_printf(e, "  Starting %s\n", path);
    uint64_t h = efi_image_load(e, data, size, 0, e->st.run.blk[k].handle, fp, &st);
    free(data);
    if (!h) {
        efi_con_printf(e, "  It can't be loaded (status %#llx).\n", (unsigned long long)st);
        return false;
    }
    if (options_len) {
        uint64_t li = efi_find_proto(e, h, efi_guid_loaded_image);
        uint64_t opt = efi_alloc_pool(e, EfiLoaderData, options_len);
        uint8_t *p = opt ? efi_mem(e, opt, options_len) : NULL;
        if (p && li) {
            memcpy(p, options, options_len);
            efi_wr(e, li + 48, options_len, 4);
            efi_wr(e, li + 56, opt, 8);
        }
    }
    if (boot_number >= 0) {
        uint16_t cur = (uint16_t)boot_number;
        efi_var_set(e, efi_guid_global, "BootCurrent", 6, &cur, 2);
    }
    return efi_image_launch(e, h);
}

/* Windows keeps copies of its boot options (\EFI\Microsoft\WINNT50\Boot####,
 * a 16-byte header then the EFI_LOAD_OPTION): with the variables not kept
 * yet, they are how a disk installed elsewhere boots here. */
static void efi_import_option(GemuEfi *e, int k, const char *path, bool is_dir,
                              uint64_t size, void *ctx) {
    uintptr_t depth = (uintptr_t)ctx;   /* \EFI\<vendor>\<dir>: two levels down */
    const char *name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    if (is_dir) {
        if (depth < 2) efi_fat_list(e, k, path, efi_import_option, (void *)(depth + 1));
        return;
    }
    unsigned num;
    char tail;
    if (strlen(name) != 8 || strncasecmp_ascii(name, "Boot", 4) ||
        sscanf(name + 4, "%4x%c", &num, &tail) != 1 || size < 8 || size > 4096)
        return;
    uint8_t *data;
    if (!efi_fat_load(e, k, path, &data, &size)) return;
    const uint8_t *opt = data;
    uint64_t len = size;
    uint64_t hdr_num, hdr_len;
    memcpy(&hdr_num, data, 8);
    memcpy(&hdr_len, data + 8, 8);
    if (size > 16 && hdr_num == num && hdr_len <= size - 16 && hdr_len >= 8) {
        opt = data + 16;
        len = hdr_len;
    }
    char var[16];
    snprintf(var, sizeof var, "Boot%04X", num);
    uint32_t have = 0;
    if (!efi_var_get(e, efi_guid_global, var, NULL, &have, NULL))
        efi_var_set(e, efi_guid_global, var, 7, opt, (uint32_t)len);
    uint16_t order[64];
    uint32_t olen = sizeof order;
    if (!efi_var_get(e, efi_guid_global, "BootOrder", order, &olen, NULL)) olen = 0;
    bool listed = false;
    for (uint32_t i = 0; i < olen / 2; i++) listed |= order[i] == num;
    if (!listed && olen / 2 < 64) {
        order[olen / 2] = (uint16_t)num;
        efi_var_set(e, efi_guid_global, "BootOrder", 7, order, olen + 2);
    }
    free(data);
}

/* The Boot#### copies on every EFI system partition, as variables. */
void efi_import_options(GemuEfi *e) {
    for (int b = 0; b < EFI_MAX_BLK; b++)
        if (e->st.run.blk[b].live && e->st.run.blk[b].fat)
            efi_fat_list(e, b, "\\EFI", efi_import_option, (void *)(uintptr_t)0);
}

/* A load option (Boot#### or Driver####): its description, the partition
 * its device path names and the file there; false if it isn't active or
 * can't be found.  *data_off: where its optional data starts. */
static bool efi_parse_option(GemuEfi *e, const uint8_t *opt, uint32_t len, char *desc,
                             size_t desc_len, int *blk, char *path, size_t path_len,
                             uint32_t *data_off) {
    if (len < 8 || !(opt[0] & 1)) return false;                 /* LOAD_OPTION_ACTIVE */
    uint16_t fpl = (uint16_t)(opt[4] | opt[5] << 8);
    uint32_t off = 6;
    size_t dn = 0;
    while (off + 1 < len && (opt[off] | opt[off + 1])) {
        uint16_t ch = (uint16_t)(opt[off] | opt[off + 1] << 8);
        if (dn + 1 < desc_len) desc[dn++] = ch < 0x80 ? (char)ch : '?';
        off += 2;
    }
    desc[dn] = '\0';
    off += 2;
    if (off > len || fpl > len - off) return false;
    size_t rest;
    int k = efi_blk_from_path(e, opt + off, fpl, &rest);
    if (k < 0 || !e->st.run.blk[k].fat) return false;
    size_t o = 0;
    for (size_t p = rest; p + 4 <= fpl && opt[off + p] != 0x7F;) {
        unsigned n = (unsigned)(opt[off + p + 2] | opt[off + p + 3] << 8);
        if (n < 4 || p + n > fpl) break;
        if (opt[off + p] == 4 && opt[off + p + 1] == 4)
            for (unsigned c = 4; c + 1 < n && o + 1 < path_len; c += 2) {
                uint16_t ch = (uint16_t)(opt[off + p + c] | opt[off + p + c + 1] << 8);
                if (!ch) break;
                path[o++] = ch < 0x80 ? (char)ch : '?';
            }
        p += n;
    }
    path[o] = '\0';
    if (!o) snprintf(path, path_len, "\\EFI\\BOOT\\BOOTIA64.EFI");
    *blk = k;
    *data_off = off + fpl;
    return true;
}

/* Boot#### `num`, if it's on device `dev` (any: -1): true if it started. */
static bool efi_boot_option(GemuEfi *e, unsigned num, int dev) {
    char var[16], desc[80], path[256];
    uint8_t opt[4096];
    uint32_t len = sizeof opt, data_off;
    int k;
    snprintf(var, sizeof var, "Boot%04X", num);
    if (!efi_var_get(e, efi_guid_global, var, opt, &len, NULL) || len > sizeof opt ||
        !efi_parse_option(e, opt, len, desc, sizeof desc, &k, path, sizeof path, &data_off) ||
        (dev >= 0 && e->st.run.blk[k].dev != dev))
        return false;
    efi_con_printf(e, "  %s (Boot%04X)\n", desc, num);
    return efi_start_file(e, k, path, opt + data_off, len - data_off, (int)num);
}

/* Boot#### for this device: true if one started. */
static bool efi_boot_options(GemuEfi *e, unsigned dev) {
    uint16_t order[64];
    uint32_t olen = sizeof order;
    if (!efi_var_get(e, efi_guid_global, "BootOrder", order, &olen, NULL)) return false;
    for (uint32_t i = 0; i < olen / 2; i++)
        if (efi_boot_option(e, order[i], (int)dev)) return true;
    return false;
}

/* The next Driver#### in DriverOrder: true if one is running now. */
static bool efi_next_driver(GemuEfi *e) {
    uint16_t order[64];
    uint32_t olen = sizeof order;
    if (!e->st.run.active ||
        !efi_var_get(e, efi_guid_global, "DriverOrder", order, &olen, NULL) || olen > sizeof order)
        return false;
    while (e->st.driver_at < olen / 2) {
        unsigned num = order[e->st.driver_at++];
        char var[16], desc[80], path[256];
        uint8_t opt[4096];
        uint32_t len = sizeof opt, data_off;
        int k;
        snprintf(var, sizeof var, "Driver%04X", num);
        if (!efi_var_get(e, efi_guid_global, var, opt, &len, NULL) || len > sizeof opt ||
            !efi_parse_option(e, opt, len, desc, sizeof desc, &k, path, sizeof path, &data_off))
            continue;
        efi_con_printf(e, "Loading %s (Driver%04X)\n", desc, num);
        e->st.driver_running = 1;
        if (efi_start_file(e, k, path, opt + data_off, len - data_off, -1)) return true;
        e->st.driver_running = 0;
    }
    return false;
}

/* One device: true if it started an OS loader - \EFI\BOOT\BOOTIA64.EFI on
 * one of its FAT partitions, else a boot option on it. */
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
    if (!e->st.run.active) {
        efi_con_puts(e, "found, but this machine can't start OS loaders.\n");
        return false;
    }
    unsigned fats = 0;
    for (int b = 0; b < EFI_MAX_BLK; b++)
        fats += e->st.run.blk[b].live && e->st.run.blk[b].dev == k && e->st.run.blk[b].fat;
    if (!fats) {
        efi_con_puts(e, "no EFI system partition.\n");
        return false;
    }
    efi_con_puts(e, "\n");
    for (int b = 0; b < EFI_MAX_BLK; b++) {
        EfiBlk *blk = &e->st.run.blk[b];
        if (!blk->live || blk->dev != k || !blk->fat) continue;
        if (efi_start_file(e, b, "\\EFI\\BOOT\\BOOTIA64.EFI", NULL, 0, -1)) return true;
    }
    if (efi_boot_options(e, k)) return true;
    efi_con_puts(e, "  No boot loader was found on it.\n");
    return false;
}

void efi_boot_ended(GemuEfi *e, const char *why) {
    efi_run_stop(e);
    if (e->st.from_shell) {
        e->st.from_shell = 0;
        efi_shell_resume(e, why);
        return;
    }
    e->st.phase = EFI_PHASE_MESSAGE;
    efi_con_cursor(e, false);
    efi_con_attr(e, EFI_BRIGHT);
    efi_con_printf(e, "\n%s\n", why);
    efi_con_attr(e, EFI_NORMAL);
    efi_con_puts(e, "Press any key for the boot menu.\n");
}

static void efi_boot_go(GemuEfi *e);

/* Boot Boot#### `pick` (-1: none), else the media in `seq`, each device of
 * each in turn. */
static void efi_boot(GemuEfi *e, int pick, const uint8_t *seq, unsigned n, bool automatic) {
    e->st.phase = EFI_PHASE_MESSAGE;
    e->st.from_shell = 0;
    e->st.timer = EFI_TIMER_NONE;
    efi_con_cursor(e, false);
    efi_con_attr(e, EFI_NORMAL);
    efi_con_clear(e);
    efi_scan_devices(e);
    efi_run_init(e);                    /* memory, tables, partitions; false: can't boot */
    if (n > sizeof e->st.boot_seq) n = sizeof e->st.boot_seq;
    if (n) memcpy(e->st.boot_seq, seq, n);      /* seq is NULL for a Boot#### */
    e->st.boot_n = (uint8_t)n;
    e->st.boot_auto = automatic;
    e->st.driver_at = 0;
    e->st.driver_running = 0;
    e->st.boot_pick = (uint16_t)(pick >= 0 ? pick + 1 : 0);
    efi_boot_go(e);
}

/* In the driver's break: the processor stops (the phase isn't IMAGE now)
 * and the boot goes on from gemu_efi_poll - starting the processor again
 * can't happen in the middle of one of its instructions. */
void efi_boot_driver_done(GemuEfi *e, uint64_t status) {
    e->st.driver_running = 2;
    e->st.phase = EFI_PHASE_MESSAGE;
    if (status >> 63)
        efi_con_printf(e, "  It returned status %#llx.\n", (unsigned long long)status);
}

/* The drivers (Driver####), then the option picked in the menu, or else
 * BootNext once, then the media in order. */
static void efi_boot_go(GemuEfi *e) {
    if (efi_next_driver(e)) return;
    if (e->st.boot_pick) {
        unsigned num = e->st.boot_pick - 1u;
        e->st.boot_pick = 0;
        if (e->st.run.active && efi_boot_option(e, num, -1)) return;
        efi_run_stop(e);
        efi_con_attr(e, EFI_BRIGHT);
        efi_con_printf(e, "\nBoot%04X can't be started: its device or file wasn't found.\n", num);
        efi_con_attr(e, EFI_NORMAL);
        efi_con_puts(e, "Press any key for the boot menu.\n");
        return;
    }
    const uint8_t *seq = e->st.boot_seq;
    unsigned n = e->st.boot_n;
    bool automatic = e->st.boot_auto;
    bool booted = false;
    uint16_t next;
    uint32_t nlen = sizeof next;
    if (e->st.run.active && efi_var_get(e, efi_guid_global, "BootNext", &next, &nlen, NULL) &&
        nlen == 2) {
        efi_var_set(e, efi_guid_global, "BootNext", 0, NULL, 0);     /* used once */
        booted = efi_boot_option(e, next, -1);
    }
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
    efi_run_stop(e);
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
    uint16_t nums[EFI_MENU_OPTIONS];
    unsigned nb = efi_menu_options(e, nums);
    if (e->st.menu == EFI_MENU_MAIN && e->st.sel < nb) {
        efi_boot(e, nums[e->st.sel], NULL, 0, false);
    } else if (e->st.menu == EFI_MENU_MAIN) {
        switch (e->st.sel - nb) {
        case MAIN_SHELL:     efi_shell_enter(e); break;
        case MAIN_BOOT_FROM: efi_open_menu(e, EFI_MENU_BOOT_FROM, 0); break;
        case MAIN_RESET:     if (e->p.reset) e->p.reset(e->p.ud); break;
        case MAIN_POWER_OFF: if (e->p.power_off) e->p.power_off(e->p.ud); break;
        }
    } else if (e->st.sel == BOOT_FROM_BACK) {
        efi_back_to_main(e);
    } else {
        uint8_t m = e->st.sel;
        efi_boot(e, -1, &m, 1, false);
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
        if (e->st.menu == EFI_MENU_BOOT_FROM) efi_back_to_main(e);
        return;
    default: return;
    }
    if (e->st.sel != old) {
        efi_draw_item(e, old);
        efi_draw_item(e, e->st.sel);
    }
}

/* A key's character with Shift held (US layout), for keys that come
 * unshifted with the Shift keys separately (the monitor's sendkey); typed
 * text comes shifted already. */
static uint32_t efi_shifted(uint32_t k) {
    static const char from[] = "`1234567890-=[]\\;',./", to[] = "~!@#$%^&*()_+{}|:\"<>?";
    if (k >= 'a' && k <= 'z') return k - 'a' + 'A';
    const char *p = k < 0x80 && k ? strchr(from, (int)k) : NULL;
    return p ? (uint32_t)(unsigned char)to[p - from] : k;
}

void gemu_efi_key(GemuEfi *e, uint32_t keysym, bool down) {
    if (keysym == 0xffe1 || keysym == 0xffe2) {         /* Shift_L, Shift_R */
        uint8_t bit = keysym == 0xffe1 ? 1 : 2;
        e->st.shift = (uint8_t)(down ? e->st.shift | bit : e->st.shift & ~bit);
        return;
    }
    if (e->st.shift) keysym = efi_shifted(keysym);
    int key = down ? efi_key_code(keysym) : EFI_KEY_NONE;
    if (key == EFI_KEY_NONE) return;
    switch ((EfiPhase)e->st.phase) {
    case EFI_PHASE_MENU:    efi_menu_key(e, key); break;
    case EFI_PHASE_MESSAGE: efi_enter_menu(e, false); break;
    case EFI_PHASE_SHELL:   efi_shell_key(e, key); break;
    case EFI_PHASE_IMAGE:   efi_con_in_key(e, key); break;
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
    if (e->st.driver_running == 2) {            /* a Driver#### returned */
        e->st.driver_running = 0;
        efi_boot_go(e);
        return;
    }
    if (e->st.timer == EFI_TIMER_NONE) return;
    if (e->st.clock_ns >= e->st.timer_ns) {
        EfiTimer t = (EfiTimer)e->st.timer;
        e->st.timer = EFI_TIMER_NONE;
        if (t == EFI_TIMER_AUTOBOOT)
            efi_boot(e, -1, e->st.seq, e->st.n_seq, true);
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
    return !(e->st.phase == EFI_PHASE_IMAGE && e->st.run.exited);
}

bool gemu_efi_cpu_runs(const GemuEfi *e) {
    return e->st.phase == EFI_PHASE_IMAGE && e->st.run.active;
}

void *gemu_efi_state(GemuEfi *e, size_t *len) {
    *len = sizeof e->st;
    return &e->st;
}
