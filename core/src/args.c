#include "gemu/module.h"
#include "gemu/args.h"
#include "gemu/net.h"
#include "gemu/gemu.h"
#include "gemu/gemu_display.h"
#include "gemu/vnc.h"
#include "gemu/drive.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>
#ifndef _WIN32
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#endif

/* ── Display backend table (fixed set, same for all binaries) ────────────── */

typedef struct { GemuDisplayType type; const char *name; const char *desc; } DispEntry;

static const DispEntry display_table[] = {
    { GEMU_DISPLAY_SDL,    "sdl",    "SDL2 windowed display (hardware-accelerated)" },
    { GEMU_DISPLAY_GTK,    "gtk",    "GTK3 windowed display" },
    { GEMU_DISPLAY_QT6,    "qt6",    "Qt 6 windowed display" },
    { GEMU_DISPLAY_CURSES, "curses", "ncurses terminal (half-block Unicode characters)" },
    { GEMU_DISPLAY_NONE,   "none",   "Headless (no display)" },
#ifdef _WIN32
    { GEMU_DISPLAY_WIN32,  "win32",  "Native Win32 window" },
#endif
#ifdef __APPLE__
    { GEMU_DISPLAY_MAC,    "mac",    "SDL2 window with macOS integrations" },
#endif
};
#define N_DISPLAYS (int)(sizeof(display_table) / sizeof(display_table[0]))

/* The displays a machine takes: on Windows and macOS the native one goes
 * wherever the SDL one does. */
static unsigned display_mask(unsigned mask) {
#ifdef _WIN32
    if (mask & GEMU_DISP_F(GEMU_DISPLAY_SDL)) mask |= GEMU_DISP_F(GEMU_DISPLAY_WIN32);
#endif
#ifdef __APPLE__
    if (mask & GEMU_DISP_F(GEMU_DISPLAY_SDL)) mask |= GEMU_DISP_F(GEMU_DISPLAY_MAC);
#endif
    return mask;
}

GemuDisplayType gemu_display_default_window(void) {
#if defined(_WIN32)
    return GEMU_DISPLAY_WIN32;
#elif defined(__APPLE__)
    return GEMU_DISPLAY_MAC;
#else
    return GEMU_DISPLAY_SDL;
#endif
}

/* ── Help / listing helpers ──────────────────────────────────────────────── */

static void print_usage(const GemuArgsDef *def) {
    printf("GEMU v" GEMU_VERSION_STR " - Generic EMUlator\n"
           "Usage: %s -M <machine> [options] [rom]\n\n"
           "Options:\n", def->prog);
    if (def->n_machines > 0)
        printf("  %-14s Machine type      (-M help lists them)\n", "-M TYPE");
    if (def->n_machines > 0)
        printf("  %-14s Machine feature toggles, e.g. nes,-feature\n", "-M M,OPTS");
    if (def->n_cpus > 0)
        printf("  %-14s CPU model         (use -cpu ? to list)\n", "-cpu TYPE");
    printf("  %-14s Execution engine  (use -accel ? to list)\n", "-accel TYPE");
    if (def->n_vgas > 0)
        printf("  %-14s Video chip        (use -vga ? to list)\n", "-vga TYPE");
    printf("  %-14s Display backend   (use -display ? to list)\n", "-display TYPE");
    printf("  %-14s   sdl and gtk: show-menubar=on|off (default on)\n", "  [,OPTION...]");
    printf("  %-14s Window scale factor\n", "-scale N");
    printf("  %-14s Draw every frame, even when running behind (sdl and gtk\n"
           "  %-15s skip drawing one now and then on a slow host)\n", "--no-frame-skips", "");
    printf("  %-14s VNC server, QEMU syntax (use -vnc ? for details)\n", "-vnc ADDR");
    if (def->block_devices) {
        printf("  %-14s Block device, QEMU syntax (file=,if=,bus=,unit=,index=,\n"
               "  %-14s media=disk|cdrom,readonly=,snapshot=,format=raw,id=)\n", "-drive OPTS", "");
        printf("  %-14s IDE disks (= -drive file=FILE,index=0..3,media=disk)\n", "-hda..-hdd FILE");
        printf("  %-14s CD-ROM (= -drive file=FILE,index=2,media=cdrom)\n", "-cdrom FILE");
        printf("  %-14s Floppies (= -drive file=FILE,index=0..1,if=floppy)\n", "-fda/-fdb FILE");
        printf("  %-14s Discard all disk writes on exit (snapshot=on everywhere)\n", "-snapshot");
        printf("  %-14s Leave out the machine's default devices: drives, network\n"
               "  %-14s adapter, coprocessor... (QEMU syntax)\n", "-nodefaults", "");
    }
    if (def->net_devices) {
        printf("  %-14s Network adapter + backend, QEMU syntax: TYPE[,model=M][,mac=ADDR|random]\n"
               "  %-14s [,hostfwd=...]; TYPE user|tap|wss; -nic none = no adapters\n", "-nic SPEC", "");
        printf("  %-14s Host backend: user,id=ID[,net=,hostfwd=,restrict=,...] |\n"
               "  %-14s tap,id=ID,ifname=NAME,script=no | wss,id=ID,url=wss://HOST/PATH\n"
               "  %-14s (a WebSocket Ethernet relay; ws:// unencrypted) (attach: -device MODEL,netdev=ID)\n",
               "-netdev SPEC", "", "");
        printf("  %-14s Legacy hub: nic[,model=,macaddr=,vlan=] | user[,vlan=] | none\n", "-net SPEC");
    }
    printf("  %-14s Pause/halt instead of exiting on monitor shutdown\n", "-no-shutdown");
    printf("  %-14s Start paused; \"cont\" runs, \"step N\" runs N instructions\n", "-S");
    printf("  %-14s Name the VM: window title becomes \"GEMU (NAME)\"\n", "-name NAME");
    printf("  %-14s Monitor: stdio | none | telnet:HOST:PORT,server,nowait\n",
           "-monitor SPEC");
    printf("  %-14s GMP/QMP-compatible monitor over TCP or stdio (alias: -qmp)\n", "-gmp ADDR");
    printf("  %-14s Show this help\n", "-h, -help");
    if (def->extra_help && def->extra_help[0])
        printf("%s", def->extra_help);
}

enum { TABLE_PAGER_MIN_ROWS = 15 };

static void table_row(char *buf, size_t len, const GemuDevDesc *devs,
                      const GemuDevDesc3 *devs3, int i, int maxw) {
    if (devs3)
        snprintf(buf, len, "  %-*s  %s [%s]", maxw, devs3[i].name,
                 devs3[i].desc, devs3[i].machines);
    else
        snprintf(buf, len, "  %-*s  %s", maxw, devs[i].name, devs[i].desc);
}

#ifndef _WIN32
static bool text_contains_ci(const char *text, const char *needle) {
    if (!needle[0]) return true;
    for (; *text; text++) {
        const char *a = text, *b = needle;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            a++; b++;
        }
        if (!*b) return true;
    }
    return false;
}

static struct termios pager_saved_termios;
static bool pager_termios_active;

static void pager_restore_terminal(void) {
    if (pager_termios_active) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &pager_saved_termios);
        pager_termios_active = false;
    }
}

static bool pager_begin(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return false;
    if (tcgetattr(STDIN_FILENO, &pager_saved_termios) != 0) return false;
    struct termios raw = pager_saved_termios;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return false;
    pager_termios_active = true;
    static bool registered;
    if (!registered) { atexit(pager_restore_terminal); registered = true; }
    return true;
}

static void pager_size(int *columns, int *rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
        *columns = ws.ws_col ? ws.ws_col : 80;
        *rows = ws.ws_row ? ws.ws_row : 24;
    } else {
        *columns = 80;
        *rows = 24;
    }
}

static int pager_read_key(void) {
    unsigned char c;
    if (read(STDIN_FILENO, &c, 1) != 1) return 'q';
    if (c != 0x1b) return c;
    unsigned char seq[2];
    if (read(STDIN_FILENO, &seq[0], 1) != 1 || seq[0] != '[') return 0x1b;
    if (read(STDIN_FILENO, &seq[1], 1) != 1) return 0x1b;
    if (seq[1] == 'C' || seq[1] == 'B') return 'n';
    if (seq[1] == 'D' || seq[1] == 'A') return 'p';
    return 0x1b;
}

static void pager_search(char *query, size_t query_len) {
    size_t used = 0;
    query[0] = '\0';
    printf("\033[2K\r/Search: ");
    fflush(stdout);
    for (;;) {
        unsigned char c;
        if (read(STDIN_FILENO, &c, 1) != 1) break;
        if (c == '\r' || c == '\n') break;
        if (c == 0x1b) { query[0] = '\0'; break; }
        if (c == 0x7f || c == '\b') {
            if (used) { used--; query[used] = '\0'; printf("\b \b"); fflush(stdout); }
        } else if (c >= 0x20 && c < 0x7f && used + 1 < query_len) {
            query[used++] = (char)c;
            query[used] = '\0';
            putchar(c);
            fflush(stdout);
        }
    }
}

static bool table_pager(const char *heading, const GemuDevDesc *devs,
                        const GemuDevDesc3 *devs3, int n, int maxw) {
    if (n < TABLE_PAGER_MIN_ROWS || !pager_begin()) return false;

    int *matches = malloc((size_t)n * sizeof(*matches));
    if (!matches) { pager_restore_terminal(); return false; }
    char query[128] = "";
    int page = 0;

    for (;;) {
        int cols, terminal_rows;
        pager_size(&cols, &terminal_rows);
        /* One row for the heading and one for the status bar.  Rows are
         * truncated to the terminal width below, so every item consumes
         * exactly one terminal line. */
        int page_rows = terminal_rows - 2;
        if (page_rows < 1) page_rows = 1;

        int count = 0;
        for (int i = 0; i < n; i++) {
            char row[1024];
            table_row(row, sizeof(row), devs, devs3, i, maxw);
            if (text_contains_ci(row, query)) matches[count++] = i;
        }
        int pages = count ? (count + page_rows - 1) / page_rows : 1;
        if (page >= pages) page = pages - 1;

        printf("\033[H\033[2J%s%s:\n", heading,
               query[0] ? " (filtered)" : "");
        int first = page * page_rows;
        int last = first + page_rows;
        if (last > count) last = count;
        for (int i = first; i < last; i++) {
            char row[1024];
            table_row(row, sizeof(row), devs, devs3, matches[i], maxw);
            printf("%.*s\n", cols, row);
        }
        if (!count) printf("  No matches for \"%s\".\n", query);

        char status[256];
        snprintf(status, sizeof(status), " Page %d / %d   <-/-> page   / search   q quit%s%s ",
                 page + 1, pages, query[0] ? "   filter: " : "", query);
        printf("\033[30;42m%-*.*s\033[0m", cols, cols, status);
        fflush(stdout);

        int key = pager_read_key();
        if (key == 'q' || key == 'Q' || key == 0x1b || key == 0x03 || key == 0x04) break;
        if (key == '/' ) { pager_search(query, sizeof(query)); page = 0; }
        else if (key == 'n' || key == ' ' || key == '\r' || key == '\n') {
            if (page + 1 < pages) page++;
        } else if (key == 'p' || key == 'b') {
            if (page > 0) page--;
        }
    }
    putchar('\n');
    free(matches);
    pager_restore_terminal();
    return true;
}
#endif

void gemu_print_table(const char *heading, const GemuDevDesc *devs, int n) {
    int maxw = 0;
    for (int i = 0; i < n; i++) {
        int w = (int)strlen(devs[i].name);
        if (w > maxw) maxw = w;
    }
#ifndef _WIN32
    if (table_pager(heading, devs, NULL, n, maxw)) return;
#endif
    printf("%s:\n", heading);
    for (int i = 0; i < n; i++) {
        char row[1024];
        table_row(row, sizeof(row), devs, NULL, i, maxw);
        printf("%s\n", row);
    }
}

void gemu_print_table3(const char *heading, const GemuDevDesc3 *devs, int n) {
    int maxw = 0;
    for (int i = 0; i < n; i++) {
        int w = (int)strlen(devs[i].name);
        if (w > maxw) maxw = w;
    }
#ifndef _WIN32
    if (table_pager(heading, NULL, devs, n, maxw)) return;
#endif
    printf("%s:\n", heading);
    for (int i = 0; i < n; i++) {
        char row[1024];
        table_row(row, sizeof(row), NULL, devs, i, maxw);
        printf("%s\n", row);
    }
}

static void list_devices(const char *kind, const GemuDevDesc *devs, int n) {
    char heading[64];
    snprintf(heading, sizeof(heading), "Available %s", kind);
    gemu_print_table(heading, devs, n);
}

/* The display a machine gets without -display: GTK in a GTK build (where
 * the family takes it), else Qt 6 in a Qt build, else the platform's own
 * window. */
static GemuDisplayType default_display(unsigned mask) {
#ifdef GEMU_GTK
    /* (with --enable-modules, only once GTK's module is installed) */
    if ((mask & GEMU_DISP_F(GEMU_DISPLAY_GTK))
#  ifdef GEMU_MODULES
        && gemu_module_load("gtk", false)
#  endif
       )
        return GEMU_DISPLAY_GTK;
#endif
#ifdef GEMU_QT6
    if ((mask & GEMU_DISP_F(GEMU_DISPLAY_QT6))
#  ifdef GEMU_MODULES
        && gemu_module_load("qt6", false)
#  endif
       )
        return GEMU_DISPLAY_QT6;
#endif
    (void)mask;
    return gemu_display_default_window();
}

static const char *display_name(GemuDisplayType type) {
    for (int i = 0; i < N_DISPLAYS; i++)
        if (display_table[i].type == type) return display_table[i].name;
    return "?";
}

/* The display to use for `type`: itself if its window can open here, else
 * - GTK or SDL missing, or no display server - the platform's own window
 * (it goes wherever SDL's does, display_mask()), else none, said on stderr.
 * With SDL's window a module (Linux, the BSDs), there's none of the
 * platform's: after SDL's, GTK's, then the terminal, of those in `mask`
 * (the machine's).  Machines only ever see the one that works, so their
 * tool windows (hex editor, Game Genie) match it. */
static GemuDisplayType usable_display(GemuDisplayType type, unsigned mask) {
    (void)mask;
    while (!gemu_display_available(type)) {
        GemuDisplayType next = GEMU_DISPLAY_NONE;
        if (type == GEMU_DISPLAY_GTK || type == GEMU_DISPLAY_QT6)
            next = gemu_display_default_window();
#ifdef _WIN32
        else if (type == GEMU_DISPLAY_SDL)
            next = GEMU_DISPLAY_WIN32;
#elif defined(GEMU_SDL_MODULE)
        else if (type == GEMU_DISPLAY_SDL) {
            if ((mask & GEMU_DISP_F(GEMU_DISPLAY_GTK)) && gemu_display_available(GEMU_DISPLAY_GTK))
                next = GEMU_DISPLAY_GTK;
            else if ((mask & GEMU_DISP_F(GEMU_DISPLAY_QT6)) && gemu_display_available(GEMU_DISPLAY_QT6))
                next = GEMU_DISPLAY_QT6;
            else if (mask & GEMU_DISP_F(GEMU_DISPLAY_CURSES))
                next = GEMU_DISPLAY_CURSES;
        }
#endif
        fprintf(stderr, "gemu: the %s display can't be opened here; using %s\n",
                display_name(type), next == GEMU_DISPLAY_NONE ? "no display" : display_name(next));
        type = next;
    }
    return type;
}

/* The run-time module a display's window is in (--enable-modules,
 * gemu/module.h), or NULL: built in. */
static const char *display_module(GemuDisplayType type) {
#if defined(GEMU_MODULES) && defined(GEMU_GTK)
    if (type == GEMU_DISPLAY_GTK) return "gtk";
#endif
#if defined(GEMU_MODULES) && defined(GEMU_QT6)
    if (type == GEMU_DISPLAY_QT6) return "qt6";
#endif
#ifdef GEMU_SDL_MODULE
    if (type == GEMU_DISPLAY_SDL) return "sdl";
#endif
    (void)type;
    return NULL;
}

static void list_displays(unsigned mask) {
    /* the supported entries, the default one marked, and any whose module
     * isn't installed */
    GemuDevDesc tmp[N_DISPLAYS];
    static char marked[N_DISPLAYS][160];
    GemuDisplayType dflt = default_display(mask);
    int n = 0;
    for (int i = 0; i < N_DISPLAYS; i++) {
        GemuDisplayType type = display_table[i].type;
        if (!(mask & GEMU_DISP_F(type))) continue;
        const char *module = display_module(type);
        if (module && !gemu_module_load(module, false))
            snprintf(marked[n], sizeof marked[n], "%s (not installed: gemu-module-%s.so)",
                     display_table[i].desc, module);
        else
            snprintf(marked[n], sizeof marked[n], "%s%s", display_table[i].desc,
                     type == dflt ? " (default)" : "");
        tmp[n] = (GemuDevDesc){ display_table[i].name, marked[n] };
        n++;
    }
    gemu_print_table("Available display backends", tmp, n);
}

/* Every display this build has (gemu -display ? without a machine; each
 * machine takes some of them). */
void gemu_list_displays(void) {
    unsigned mask = GEMU_DISP_F(GEMU_DISPLAY_SDL) | GEMU_DISP_F(GEMU_DISPLAY_NONE);
#ifdef GEMU_GTK
    mask |= GEMU_DISP_F(GEMU_DISPLAY_GTK);
#endif
#ifdef GEMU_QT6
    mask |= GEMU_DISP_F(GEMU_DISPLAY_QT6);
#endif
#ifndef GEMU_NO_CURSES
    mask |= GEMU_DISP_F(GEMU_DISPLAY_CURSES);
#endif
    list_displays(display_mask(mask));
}

static void print_vnc_help(void) {
    printf("-vnc ADDR[,OPTION...]  (same syntax as QEMU)\n"
           "  :N               listen on all interfaces, port 5900+N\n"
           "  host:N           listen on host (name or address; [v6] in brackets)\n"
           "  unix:/path       listen on a Unix domain socket (POSIX only)\n"
           "  none             no VNC server\n"
           "Options:\n"
           "  password=on      require a password; set it from the monitor with\n"
           "                   'change vnc password' or 'set_password vnc PASSWORD'\n"
           "  to=L             if 5900+N is in use, try displays up to L\n"
           "  share=allow-exclusive|force-shared|ignore\n"
           "Without -display, -vnc runs without a local window.\n"
           "Examples:  -vnc :0   -vnc localhost:1   -vnc :1,password=on\n");
}

static void split_machine_spec(const char *spec, char *machine, size_t machine_sz,
                               const char **opts) {
    const char *comma = strchr(spec, ',');
    size_t len = comma ? (size_t)(comma - spec) : strlen(spec);
    if (machine_sz > 0) {
        if (len >= machine_sz) len = machine_sz - 1;
        memcpy(machine, spec, len);
        machine[len] = '\0';
    }
    if (opts) *opts = comma ? comma + 1 : NULL;
}

/* -M MACHINE,...,bios=NAME,...: NAME goes to bios_set (romdb.c picks the
 * ROM set by it); the other options stay the machine's, NULL if none are
 * left.  False for an empty bios=. */
static const char *bios_set;
const char *gemu_args_bios(void) { return bios_set; }

static bool take_bios_opt(const char *prog, const char *opts, const char **rest_out) {
    static char rest[512], name[64];
    *rest_out = opts;
    if (!opts || !strstr(opts, "bios="))
        return true;
    size_t n = 0;
    rest[0] = 0;
    for (const char *p = opts; *p;) {
        const char *end = strchr(p, ',');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len >= 5 && strncmp(p, "bios=", 5) == 0) {
            size_t l = len - 5;
            if (l == 0) {
                fprintf(stderr, "%s: -M ...,bios= needs a name (bios=help lists them)\n", prog);
                return false;
            }
            if (l > sizeof name - 1) l = sizeof name - 1;
            memcpy(name, p + 5, l);
            name[l] = 0;
            bios_set = name;
        } else if (len && n + len + 2 < sizeof rest) {
            if (n) rest[n++] = ',';
            memcpy(rest + n, p, len);
            rest[n += len] = 0;
        }
        p += len + (end != NULL);
    }
    *rest_out = n ? rest : NULL;
    return true;
}

static void print_monitor_help(void) {
    printf("Monitor backends:\n"
           "  stdio                                      console monitor on stdin/stdout (default)\n"
           "  vc                                         console in the window: Ctrl+Alt+2\n"
           "                                             (after the machine's monitors)\n"
           "  none                                       disable monitor\n"
           "  telnet:127.0.0.1:4444,server,nowait       listen for one telnet client\n"
           "  gmp:127.0.0.1:4444                        listen for GMP/QMP JSON clients\n"
           "  gmp-stdio                                  GMP/QMP JSON on stdin/stdout\n");
}

/* ── Validation helpers ──────────────────────────────────────────────────── */

bool gemu_args_is_help(const char *s) {
    return strcmp(s, "?") == 0 || strcmp(s, "help") == 0;
}

static bool dev_validate(const char *prog, const char *flag,
                          const GemuDevDesc *devs, int n, const char *val) {
    for (int i = 0; i < n; i++)
        if (strcmp(devs[i].name, val) == 0) return true;
    fprintf(stderr, "%s: unknown %s '%s' (try %s ?)\n", prog, flag, val, flag);
    return false;
}

/* ── Address:file argument helper ────────────────────────────────────────── */

int gemu_parse_addr_arg(const char *prog, const char *arg,
                        uint32_t *addr, const char **path) {
    const char *colon = strchr(arg, ':');
    if (!colon) {
        *path = arg;
        return 0;
    }
    if (colon == arg) {
        fprintf(stderr, "%s: expected ADDR:FILE, got '%s'\n", prog, arg);
        return -1;
    }
    char buf[32];
    size_t len = (size_t)(colon - arg);
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, arg, len);
    buf[len] = '\0';
    *addr = (uint32_t)strtoul(buf, NULL, 0);
    *path = colon + 1;
    if (!**path) {
        fprintf(stderr, "%s: missing file path in '%s'\n", prog, arg);
        return -1;
    }
    return 1;
}

/* ── Main parser ─────────────────────────────────────────────────────────── */

bool gemu_args_parse(int argc, char **argv,
                     const GemuArgsDef *def, GemuArgs *out,
                     int *rem_argc, char **rem_argv) {
    if (rem_argc) *rem_argc = 0;
    if (def->block_devices && def->block_own_images) gemu_drive_set_own_images();

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];

        /* ── Help ── */
        if (strcmp(a, "-h") == 0 || strcmp(a, "-help") == 0 ||
            strcmp(a, "--help") == 0) {
            print_usage(def);
            exit(0);
        }

        if (strcmp(a, "-no-shutdown") == 0) {
            out->no_shutdown = true;
            continue;
        }
        if (strcmp(a, "-S") == 0) {
            gemu_monitor_set_start_paused(true);
            continue;
        }
        if (strcmp(a, "--no-frame-skips") == 0 || strcmp(a, "-no-frame-skips") == 0) {
            gemu_display_set_frame_skip(false);
            continue;
        }

        /* ── Block devices (QEMU's -drive and its legacy shorthands) ── */
        if (def->block_devices) {
            static const struct {
                const char *opt; GemuDriveInterface iface; int index; GemuDriveMedia media;
            } legacy[] = {
                { "-hda",    GEMU_DRIVE_IF_IDE,    0, GEMU_DRIVE_MEDIA_DISK },
                { "-hdb",    GEMU_DRIVE_IF_IDE,    1, GEMU_DRIVE_MEDIA_DISK },
                { "-hdc",    GEMU_DRIVE_IF_IDE,    2, GEMU_DRIVE_MEDIA_DISK },
                { "-hdd",    GEMU_DRIVE_IF_IDE,    3, GEMU_DRIVE_MEDIA_DISK },
                { "-cdrom",  GEMU_DRIVE_IF_IDE,    2, GEMU_DRIVE_MEDIA_CDROM },
                { "-fda",    GEMU_DRIVE_IF_FLOPPY, 0, GEMU_DRIVE_MEDIA_DISK },
                { "-floppy", GEMU_DRIVE_IF_FLOPPY, 0, GEMU_DRIVE_MEDIA_DISK },
                { "-fdb",    GEMU_DRIVE_IF_FLOPPY, 1, GEMU_DRIVE_MEDIA_DISK },
            };
            if (strcmp(a, "-snapshot") == 0) {
                gemu_drive_snapshot_all();
                continue;
            }
            if (strcmp(a, "-nodefaults") == 0) {
                gemu_drive_set_nodefaults();
                continue;
            }
            bool handled = false;
            for (size_t k = 0; k < sizeof(legacy) / sizeof(legacy[0]); k++) {
                if (strcmp(a, legacy[k].opt) != 0) continue;
                if (i + 1 >= argc) {
                    fprintf(stderr, "%s: %s requires an argument\n", def->prog, a);
                    return false;
                }
                if (!gemu_drive_add_legacy(legacy[k].iface, legacy[k].index,
                                           legacy[k].media, argv[++i]))
                    return false;
                handled = true;
                break;
            }
            if (handled) continue;
            if (strcmp(a, "-drive") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "%s: -drive requires an argument\n", def->prog);
                    return false;
                }
                gemu_drive_set_default_if((GemuDriveInterface)def->block_default_if);
                if (!gemu_drive_add(argv[++i])) return false;
                continue;
            }
        }

        /* ── Networking (QEMU's -netdev / -nic / -net) ── */
        if (strcmp(a, "-netdev") == 0 || strcmp(a, "-nic") == 0 ||
            strcmp(a, "-net") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: %s requires an argument\n", def->prog, a);
                return false;
            }
            const char *spec = argv[++i];
            bool none = strcmp(a, "-netdev") != 0 && strcmp(spec, "none") == 0;
            if (!def->net_devices && !none) {
                fprintf(stderr, "%s: %s: this machine has no network adapters "
                        "(only -nic none applies)\n", def->prog, a);
                return false;
            }
            bool ok = a[4] == 'd' ? gemu_net_parse_netdev(spec)
                    : a[3] == 'c' ? gemu_net_parse_nic(spec)
                    : gemu_net_parse_net(spec);
            if (!ok) return false;
            continue;
        }

        /* ── -name NAME | -name guest=NAME[,...] (QEMU syntax) ── */
        if (strcmp(a, "-name") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -name requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            const char *guest = strstr(v, "guest=");
            if (guest && (guest == v || guest[-1] == ',')) v = guest + 6;
            char name[128];
            size_t n = strcspn(v, ",");
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, v, n);
            name[n] = '\0';
            gemu_set_vm_name(name);
            continue;
        }

        /* ── -M TYPE ── */
        if (strcmp(a, "-M") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -M requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) {
                list_devices("machines", def->machines, def->n_machines);
                exit(0);
            }
            static char machine_name[128];
            const char *machine_opts = NULL;
            split_machine_spec(v, machine_name, sizeof(machine_name), &machine_opts);
            if (!machine_name[0]) {
                fprintf(stderr, "%s: -M requires a machine name before options\n", def->prog);
                return false;
            }
            if (!dev_validate(def->prog, "-M", def->machines, def->n_machines, machine_name))
                return false;
            out->machine = machine_name;
            if (!take_bios_opt(def->prog, machine_opts, &out->machine_opts))
                return false;
            continue;
        }

        /* ── -cpu TYPE ── */
        if (strcmp(a, "-cpu") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -cpu requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) {
                list_devices("CPUs", def->cpus, def->n_cpus);
                exit(0);
            }
            if (def->n_cpus == 0) {
                fprintf(stderr, "%s: -cpu not supported\n", def->prog);
                return false;
            }
            const char *comma = def->cpu_props ? strchr(v, ',') : NULL;
            if (comma) {                    /* check just the name */
                char name[64];
                size_t len = (size_t)(comma - v);
                if (len >= sizeof name) len = sizeof name - 1;
                memcpy(name, v, len);
                name[len] = '\0';
                if (!dev_validate(def->prog, "-cpu", def->cpus, def->n_cpus, name))
                    return false;
            } else if (!dev_validate(def->prog, "-cpu", def->cpus, def->n_cpus, v)) {
                return false;
            }
            out->cpu = v;
            continue;
        }

        /* ── -accel TYPE ── */
        if (strcmp(a, "-accel") == 0) {
            static const GemuDevDesc interp_only[] = {
                { "interpreter", "Interpret guest instructions one at a time" },
            };
            const GemuDevDesc *accels = def->n_accels ? def->accels : interp_only;
            int n_accels = def->n_accels ? def->n_accels : 1;
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -accel requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) {
                list_devices("accelerators", accels, n_accels);
                exit(0);
            }
            if (!dev_validate(def->prog, "-accel", accels, n_accels, v))
                return false;
            out->accel = v;
            continue;
        }

        /* ── -vga TYPE ── */
        if (strcmp(a, "-vga") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -vga requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) {
                list_devices("video chips", def->vgas, def->n_vgas);
                exit(0);
            }
            if (def->n_vgas == 0) {
                fprintf(stderr, "%s: -vga not supported\n", def->prog);
                return false;
            }
            /* -vga NAME[,OPTION=VALUE...]: options belong to the card */
            static char vga_name[64];
            const char *comma = strchr(v, ',');
            size_t len = comma ? (size_t)(comma - v) : strlen(v);
            if (len >= sizeof(vga_name)) len = sizeof(vga_name) - 1;
            memcpy(vga_name, v, len);
            vga_name[len] = '\0';
            if (!dev_validate(def->prog, "-vga", def->vgas, def->n_vgas, vga_name))
                return false;
            if (comma && !def->vga_options) {
                fprintf(stderr, "%s: -vga %s takes no options\n", def->prog, vga_name);
                return false;
            }
            out->vga = vga_name;
            out->vga_opts = comma ? comma + 1 : NULL;
            continue;
        }

        /* ── -display TYPE ── */
        if (strcmp(a, "-display") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -display requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) {
                list_displays(display_mask(def->display_mask));
                exit(0);
            }
            /* TYPE[,OPTION...], as QEMU's -display */
            const char *opts = strchr(v, ',');
            size_t name_len = opts ? (size_t)(opts - v) : strlen(v);
            bool found = false;
            for (int d = 0; d < N_DISPLAYS; d++) {
                if (strlen(display_table[d].name) == name_len &&
                    strncmp(display_table[d].name, v, name_len) == 0) {
                    out->display_type     = display_table[d].type;
                    out->display_explicit = true;
                    found = true;
                    break;
                }
            }
            if (!found) {
                fprintf(stderr, "%s: unknown display '%.*s' (try -display ?)\n",
                        def->prog, (int)name_len, v);
                return false;
            }
            while (opts) {
                const char *opt = opts + 1;
                opts = strchr(opt, ',');
                size_t len = opts ? (size_t)(opts - opt) : strlen(opt);
                bool menubar_display = gemu_display_is_sdl(out->display_type) ||
                                       out->display_type == GEMU_DISPLAY_GTK ||
                                       out->display_type == GEMU_DISPLAY_QT6 ||
                                       out->display_type == GEMU_DISPLAY_WIN32;
                if (menubar_display && len == 16 && strncmp(opt, "show-menubar=off", 16) == 0) {
                    gemu_display_set_show_menubar(false);
                } else if (menubar_display && len == 15 && strncmp(opt, "show-menubar=on", 15) == 0) {
                    gemu_display_set_show_menubar(true);
                } else {
                    fprintf(stderr, "%s: -display %.*s: unknown option '%.*s'%s\n", def->prog,
                            (int)name_len, v, (int)len, opt,
                            menubar_display ? " (supported: show-menubar=on|off)" : "");
                    return false;
                }
            }
            continue;
        }

        /* ── -scale N ── */
        if (strcmp(a, "-scale") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -scale requires an argument\n", def->prog);
                return false;
            }
            int s = atoi(argv[++i]);
            if (s < 1) s = 1;
            out->display_scale = s;
            continue;
        }

        /* ── -vnc ADDR ── */
        if (strcmp(a, "-vnc") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -vnc requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) { print_vnc_help(); exit(0); }
            if (!gemu_vnc_configure(v)) return false;
            out->vnc_addr = gemu_vnc_configured() ? v : NULL;   /* "-vnc none" */
            continue;
        }

        /* ── -monitor SPEC ── */
        if (strcmp(a, "-monitor") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: -monitor requires an argument\n", def->prog);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) { print_monitor_help(); exit(0); }
            out->monitor_spec = v;
            continue;
        }

        /* ── -gmp ADDR / -qmp ADDR ── */
        if (strcmp(a, "-gmp") == 0 || strcmp(a, "-qmp") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: %s requires an argument\n", def->prog, a);
                return false;
            }
            const char *v = argv[++i];
            if (gemu_args_is_help(v)) { print_monitor_help(); exit(0); }
            static char gmp_spec[256];
            if (strcmp(v, "stdio") == 0)
                snprintf(gmp_spec, sizeof(gmp_spec), "gmp-stdio");
            else
                snprintf(gmp_spec, sizeof(gmp_spec), "gmp:%s", v);
            out->monitor_spec = gmp_spec;
            continue;
        }

        /* ── Positional: ROM path ── */
        if (a[0] != '-') {
            out->rom_path = a;
            continue;
        }

        /* ── Unknown flag: pass back to caller, or error ── */
        if (rem_argv && rem_argc) {
            rem_argv[(*rem_argc)++] = argv[i];
            /* if the next token looks like a value (no leading -), consume it too */
            if (i + 1 < argc && argv[i + 1][0] != '-')
                rem_argv[(*rem_argc)++] = argv[++i];
        } else {
            fprintf(stderr, "%s: unknown option '%s' (try -h)\n", def->prog, a);
            return false;
        }
    }

    /* Validate the final display choice against what this binary supports */
    if (out->display_explicit &&
        !(display_mask(def->display_mask) & GEMU_DISP_F(out->display_type))) {
        const char *name = "unknown";
        for (int d = 0; d < N_DISPLAYS; d++)
            if (display_table[d].type == out->display_type) { name = display_table[d].name; break; }
        fprintf(stderr, "%s: display '%s' not supported (try -display ?)\n",
                def->prog, name);
        return false;
    }

    /* VNC without an explicit -display → headless */
    if (out->vnc_addr && !out->display_explicit)
        out->display_type = GEMU_DISPLAY_NONE;

    if (out->display_type == GEMU_DISPLAY_SDL && !out->display_explicit)
        out->display_type = default_display(display_mask(def->display_mask));

    out->display_type = usable_display(out->display_type, display_mask(def->display_mask));

    /* -display curses owns the terminal: its keys come from stdin and its
     * picture fills the screen, so a monitor there would take keystrokes
     * from the machine and print over the picture.  No monitor by default;
     * one on stdio is refused, and vc too (this display has no console for
     * it: it would end up on stdio).  The telnet one works beside it. */
    if (out->display_type == GEMU_DISPLAY_CURSES) {
        if (!out->monitor_spec) {
            out->monitor_spec = "none";
        } else if (strcasecmp(out->monitor_spec, "stdio") == 0 ||
                   strcasecmp(out->monitor_spec, "gmp-stdio") == 0 ||
                   strcasecmp(out->monitor_spec, "vc") == 0) {
            fprintf(stderr, "%s: -display curses uses the terminal: the monitor can't be on "
                            "stdio too (try -monitor telnet:127.0.0.1:4444,server,nowait)\n",
                    def->prog);
            return false;
        }
    }

    return true;
}

/* ── Usage ────────────────────────────────────────────────────────────────── */

/* The general usage text: gemu (the launcher) and every core print it. */
void gemu_print_usage(const char *prog) {
    FILE *f = stderr;
    fprintf(f, "GEMU v" GEMU_VERSION_STR " - Generic EMUlator\n"
               "Usage: %s -M <machine> [options] [rom]\n\n", prog);

#define OPT(name, desc) fprintf(f, "  %-26s %s\n", name, desc)

    fprintf(f, "Standard options:\n");
    OPT("-M <machine>",       "Select emulated machine (-M ? or -M help lists them)");
    OPT("-cpu <type>",        "CPU model, if selectable (use -cpu ? to list)");
    OPT("-accel <type>",      "Execution engine: jit (IA-64 default) | interpreter");
    OPT("-vga <type>",        "Video chip, if selectable (use -vga ? to list)");
    OPT("-h, -help",          "Show this help");
    OPT("--disable-warnings", "Don't show start-up warnings (the 486 build's SSE alert, an old comctl32.dll)");
    fprintf(f, "\n");

    fprintf(f, "Display options:\n");
#ifdef _WIN32
    OPT("-display <type>",    "Display backend: win32 | sdl | gtk | curses | none (use -display ? to list)");
#elif defined(__APPLE__)
    OPT("-display <type>",    "Display backend: mac | sdl | gtk | curses | none (use -display ? to list)");
#else
    OPT("-display <type>",    "Display backend: sdl | gtk | curses | none (use -display ? to list)");
#endif
    OPT("-scale N",           "Window scale factor");
    OPT("-vnc <addr>",        "Start VNC server on <addr> (use -vnc ? for address format)");
    fprintf(f, "\n");

    fprintf(f, "Media options:\n");
    OPT("-rom [ADDR:]FILE",   "Load ROM image at ADDR (auto-detected if omitted)");
    OPT("-rom DIR",           "Scan directory and load known ROMs by SHA-256");
    OPT("-cartridge FILE",    "Insert cartridge (NES .nes, Studio II)");
    OPT("-floppy FILE",       "Insert floppy/disk image");
    OPT("-tape [ADDR:]FILE",  "Insert cassette tape (KIM-1, COSMAC VIP)");
    OPT("-start ADDR",        "Override reset vector / force start address");
    fprintf(f, "\n");

    fprintf(f, "Machine options:\n");
    OPT("-m SIZE",            "RAM size - plain number = KB, or suffix K/M (e.g. 32K, 1M)");
    OPT("-cg NAME",           "Character generator, if selectable (use -cg ? to list)");
    OPT("-device NAME",       "Attach a device (use -device ? to list all)");
    OPT("-soundhw NAME",      "Sound hardware (use -soundhw ? to list all)");
    OPT("-renderer MODE",     "SDL renderer: auto | software | accelerated");
    fprintf(f, "\n");

    fprintf(f, "Debug options:\n");
    OPT("-monitor <spec>",    "Monitor: stdio | none | telnet:HOST:PORT,server,nowait");
    fprintf(f, "\n");

#undef OPT

    fprintf(f, "Use '-M ?' or '-M help' to list all available machines.\n"
               "Use '-M <machine> -h' for machine-specific options and examples.\n");
}
