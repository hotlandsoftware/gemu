/* GEMU EFI's shell: a command line on the console, with the firmware's
 * own commands (stage 1: no file systems yet). */
#include "efi_priv.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SHELL_PROMPT "Shell> "
#define SHELL_MAX_ARGS 8

static void shell_map(GemuEfi *e) {
    efi_scan_devices(e);
    efi_con_puts(e, "Device mapping table\n");
    if (!e->n_dev) efi_con_puts(e, "  (no block devices)\n");
    for (unsigned k = 0; k < e->n_dev; k++) {
        const GemuEfiDevice *d = &e->dev[k];
        efi_con_printf(e, "  blk%u : %-10s %s", k, efi_media_name(d->media), d->name);
        if (!d->present)
            efi_con_puts(e, ", no medium\n");
        else
            efi_con_printf(e, ", %llu MB\n", (unsigned long long)
                           (d->blocks * d->block_size >> 20));
    }
}

/* The FAT volumes, as fs0, fs1, ...: their blks (the runtime set up for
 * them if it isn't yet). */
static unsigned shell_volumes(GemuEfi *e, int *out, unsigned max) {
    if (!e->st.run.active && !efi_run_init(e)) return 0;
    unsigned n = 0;
    for (int k = 0; k < EFI_MAX_BLK && n < max; k++)
        if (e->st.run.blk[k].live && e->st.run.blk[k].fat) out[n++] = k;
    return n;
}

static void shell_map_fs(GemuEfi *e) {
    int vol[EFI_MAX_BLK];
    unsigned n = shell_volumes(e, vol, EFI_MAX_BLK);
    for (unsigned i = 0; i < n; i++) {
        const EfiBlk *b = &e->st.run.blk[vol[i]];
        const char *kind = b->kind == EFI_BLK_GPT ? "GPT partition" : b->kind == EFI_BLK_MBR
                         ? "MBR partition" : b->kind == EFI_BLK_ELTORITO ? "El Torito image"
                         : "whole device";
        efi_con_printf(e, "  fs%u  : FAT%u, %s %u of %s, %llu MB\n", i, b->fat, kind,
                       b->part_no, e->dev[b->dev].name,
                       (unsigned long long)(b->blocks * b->block_size >> 20));
    }
}

/* "fsN:\\path" to a volume's blk and its path; false if not one. */
static bool shell_fs_path(GemuEfi *e, const char *arg, int *blk, char *path, size_t len) {
    unsigned n;
    int used = 0;
    if (sscanf(arg, "fs%u:%n", &n, &used) != 1 || !used) return false;
    int vol[EFI_MAX_BLK];
    if (n >= shell_volumes(e, vol, EFI_MAX_BLK)) return false;
    *blk = vol[n];
    snprintf(path, len, "%s%s", arg[used] == '\\' ? "" : "\\", arg + used);
    for (char *p = path; *p; p++) if (*p == '/') *p = '\\';
    return true;
}

static void shell_ls_entry(GemuEfi *e, int blk, const char *path, bool is_dir, uint64_t size,
                           void *ctx) {
    (void)blk; (void)ctx;
    const char *name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    if (is_dir) efi_con_printf(e, "  <DIR>          %s\n", name);
    else efi_con_printf(e, "  %14llu %s\n", (unsigned long long)size, name);
}

static void shell_ls(GemuEfi *e, const char *arg) {
    int blk;
    char path[256];
    if (!shell_fs_path(e, arg ? arg : "fs0:", &blk, path, sizeof path)) {
        efi_con_puts(e, "ls: give a volume and path, as fs0:\\EFI (see map)\n");
        return;
    }
    efi_con_printf(e, "Directory of %s\n", arg ? arg : "fs0:");
    if (!strcmp(path, "\\")) path[0] = '\0';
    efi_fat_list(e, blk, path, shell_ls_entry, NULL);
}

/* fsN:\\path\\image.efi [args]: start it, the command line its options. */
static bool shell_start(GemuEfi *e, unsigned argc, char **argv) {
    int blk;
    char path[256];
    if (!shell_fs_path(e, argv[0], &blk, path, sizeof path)) return false;
    uint16_t opts[EFI_LINE_MAX + 1];
    uint32_t n = 0;
    for (unsigned i = 0; i < argc; i++)
        for (const char *p = argv[i]; (*p || i + 1 < argc) && n < EFI_LINE_MAX; p++) {
            if (!*p) { opts[n++] = ' '; break; }
            opts[n++] = (uint8_t)*p;
        }
    opts[n++] = 0;
    efi_con_cursor(e, false);
    e->st.from_shell = 1;
    if (efi_start_file(e, blk, path, (const uint8_t *)opts, n * 2, -1)) return true;
    e->st.from_shell = 0;
    efi_con_cursor(e, true);
    efi_con_printf(e, "%s: not found, or not an IA-64 EFI image\n", argv[0]);
    return true;
}

static void shell_help(GemuEfi *e) {
    efi_con_puts(e,
        "cls             - clear the screen\n"
        "date            - show the date (UTC)\n"
        "echo [text]     - print the text\n"
        "exit            - return to the boot manager\n"
        "help            - this list\n"
        "ls fsN:[\\path]   - list a directory\n"
        "map             - list the block devices and file systems\n"
        "reset [-s]      - restart the machine, or with -s power it off\n"
        "time            - show the time (UTC)\n"
        "ver             - show the firmware version\n"
        "fsN:\\path\\x.efi - start an EFI image\n");
}

static bool shell_tm(GemuEfi *e, struct tm *out) {
    if (!e->p.unix_time) return false;
    time_t t = (time_t)e->p.unix_time(e->p.ud);
    struct tm *tm = gmtime(&t);
    if (!tm) return false;
    *out = *tm;
    return true;
}

static void shell_run(GemuEfi *e, char *line) {
    char *argv[SHELL_MAX_ARGS];
    unsigned argc = 0;
    for (char *tok = strtok(line, " \t"); tok && argc < SHELL_MAX_ARGS; tok = strtok(NULL, " \t"))
        argv[argc++] = tok;
    if (!argc) return;
    const char *cmd = argv[0];
    struct tm tm;
    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        shell_help(e);
    } else if (!strcmp(cmd, "cls")) {
        efi_con_clear(e);
    } else if (!strcmp(cmd, "ver")) {
        efi_con_printf(e, "GEMU EFI version %s on %s, %s\n", EFI_VERSION,
                       e->p.machine ? e->p.machine : "IA-64",
                       e->p.processor ? e->p.processor : "Itanium");
    } else if (!strcmp(cmd, "map")) {
        shell_map(e);
        shell_map_fs(e);
    } else if (!strcmp(cmd, "ls") || !strcmp(cmd, "dir")) {
        shell_ls(e, argc > 1 ? argv[1] : NULL);
    } else if (shell_start(e, argc, argv)) {
        /* started, or said why not */
    } else if (!strcmp(cmd, "echo")) {
        for (unsigned i = 1; i < argc; i++)
            efi_con_printf(e, "%s%s", i > 1 ? " " : "", argv[i]);
        efi_con_putc(e, '\n');
    } else if (!strcmp(cmd, "date")) {
        if (shell_tm(e, &tm))
            efi_con_printf(e, "%02d/%02d/%04d\n", tm.tm_mon + 1, tm.tm_mday, tm.tm_year + 1900);
        else
            efi_con_puts(e, "date: the clock isn't available\n");
    } else if (!strcmp(cmd, "time")) {
        if (shell_tm(e, &tm))
            efi_con_printf(e, "%02d:%02d:%02d (UTC)\n", tm.tm_hour, tm.tm_min, tm.tm_sec);
        else
            efi_con_puts(e, "time: the clock isn't available\n");
    } else if (!strcmp(cmd, "reset")) {
        bool off = argc > 1 && (!strcmp(argv[1], "-s") || !strcmp(argv[1], "/s"));
        if (argc > 1 && !off && strcmp(argv[1], "-w") && strcmp(argv[1], "-c")) {
            efi_con_printf(e, "reset: unknown option '%s' (reset [-s])\n", argv[1]);
        } else if (off) {
            if (e->p.power_off) e->p.power_off(e->p.ud);
        } else if (e->p.reset) {
            e->p.reset(e->p.ud);
        }
    } else if (!strcmp(cmd, "exit")) {
        efi_enter_menu(e, false);
    } else {
        efi_con_printf(e, "'%s' is not a command. Type help for the list.\n", cmd);
    }
}

static void shell_prompt(GemuEfi *e) {
    e->st.line_len = 0;
    e->st.line[0] = '\0';
    efi_con_attr(e, EFI_BRIGHT);
    efi_con_puts(e, SHELL_PROMPT);
    efi_con_attr(e, EFI_NORMAL);
}

void efi_shell_enter(GemuEfi *e) {
    e->st.phase = EFI_PHASE_SHELL;
    e->st.timer = EFI_TIMER_NONE;
    efi_con_attr(e, EFI_NORMAL);
    efi_con_clear(e);
    efi_con_cursor(e, true);
    efi_con_attr(e, EFI_BRIGHT);
    efi_con_printf(e, "GEMU EFI Shell version %s\n", EFI_VERSION);
    efi_con_attr(e, EFI_NORMAL);
    shell_map(e);
    shell_map_fs(e);
    efi_con_puts(e, "\nType help for the commands, exit to return to the boot manager.\n\n");
    shell_prompt(e);
}

void efi_shell_resume(GemuEfi *e, const char *why) {
    e->st.phase = EFI_PHASE_SHELL;
    efi_con_attr(e, EFI_NORMAL);
    if (e->st.col) efi_con_putc(e, '\n');
    efi_con_printf(e, "%s\n", why);
    efi_con_cursor(e, true);
    shell_prompt(e);
}

void efi_shell_key(GemuEfi *e, int key) {
    if (key == EFI_KEY_ENTER) {
        char line[EFI_LINE_MAX + 1];
        memcpy(line, e->st.line, sizeof line);
        efi_con_putc(e, '\n');
        shell_run(e, line);
        if (e->st.phase == EFI_PHASE_SHELL)     /* not exit, nor an image started */
            shell_prompt(e);
    } else if (key == EFI_KEY_BACKSPACE) {
        if (!e->st.line_len) return;
        e->st.line[--e->st.line_len] = '\0';
        efi_con_puts(e, "\b \b");
    } else if (key == EFI_KEY_ESC) {
        while (e->st.line_len) {
            e->st.line[--e->st.line_len] = '\0';
            efi_con_puts(e, "\b \b");
        }
    } else if (key >= 0x20 && key < 0x7f) {
        /* The line stays on one row, so Backspace can always reach it. */
        if (e->st.line_len >= EFI_LINE_MAX || e->st.col + 1u >= EFI_COLS) return;
        e->st.line[e->st.line_len++] = (char)key;
        e->st.line[e->st.line_len] = '\0';
        efi_con_putc(e, (char)key);
    }
}
