#pragma once
#include "display.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * Universal argument parser shared by all gemu binaries.
 *
 * Each binary registers its supported devices and flags via GemuArgsDef.
 * gemu_args_parse() handles -M, -cpu, -accel, -vga, -display, -scale, -vnc,
 * -monitor, -gmp/-qmp, and -h.
 * Binary-specific flags (e.g. chip8's -hz) are returned unmodified in
 * rem_argv[0..(*rem_argc)-1]; rem_argv must be pre-allocated to argc entries.
 * Pass NULL/NULL for rem_argc/rem_argv if no binary-specific flags exist.
 */

typedef struct {
    const char *name;
    const char *desc;
} GemuDevDesc;

/* Same shape as the generated devices.inc / soundhw.inc entries. */
typedef struct {
    const char *name;
    const char *desc;
    const char *machines;
} GemuDevDesc3;

/*
 * Print "  <name>  <desc>" rows under a heading, with the name column
 * auto-sized.  The 3-column variant appends " [<machines>]" to each row.
 */
void gemu_print_table (const char *heading, const GemuDevDesc  *devs, int n);
void gemu_print_table3(const char *heading, const GemuDevDesc3 *devs, int n);
/* Every display backend this build has, marked as `-display ?` marks them
 * (gemu -display ? without -M) */
void gemu_list_displays(void);
/* the general usage text (stderr), for "Usage: PROG -M <machine> ..." */
void gemu_print_usage(const char *prog);
/* An option value asking for the list of choices: "?" or "help" (QEMU's
 * -M help, -device help ...). */
bool gemu_args_is_help(const char *value);

/* Bitmask helper: GEMU_DISP_F(GEMU_DISPLAY_SDL) | GEMU_DISP_F(...) */
#define GEMU_DISP_F(t) (1u << (unsigned)(t))

typedef struct {
    const char        *prog;            /* binary name shown in usage */
    const GemuDevDesc *machines;
    int                n_machines;
    const GemuDevDesc *cpus;            /* NULL / n_cpus=0 → -cpu not listed */
    int                n_cpus;
    bool               cpu_props;       /* -cpu NAME,PROP=VALUE,...: only NAME
                                         * is checked here, the core parses
                                         * the rest */
    const GemuDevDesc *accels;          /* -accel engines, first = default;
                                         * NULL → only "interpreter" */
    int                n_accels;
    const GemuDevDesc *vgas;            /* NULL / n_vgas=0 → -vga not listed */
    int                n_vgas;
    unsigned           display_mask;    /* bitfield of supported GemuDisplayType */
    const char        *extra_help;      /* optional binary-specific usage text */
    /* QEMU-style block devices: -drive, -hda..-hdd, -cdrom, -fda/-fdb
     * (and -floppy), -snapshot are parsed into the drive table (gemu/drive.h)
     * with block_default_if as -drive's default if=. */
    bool               vga_options;     /* -vga NAME,opts accepted (else an error) */
    bool               block_devices;
    int                block_default_if; /* GemuDriveInterface */
    bool               block_own_images; /* machines load the files (gemu_drive_set_own_images) */
    /* QEMU-style networking (gemu/net.h): -netdev, -nic, -net.  Families
     * without network adapter models leave it false; they still accept
     * -nic none / -net none. */
    bool               net_devices;
} GemuArgsDef;

/*
 * Caller initialises GemuArgs with its own defaults before calling.
 * gemu_args_parse only writes fields that were explicitly given on the
 * command line.
 */
typedef struct {
    const char     *rom_path;
    const char     *machine;       /* NULL until -M given */
    const char     *machine_opts;  /* comma tail from -M machine,opt,... */
    const char     *cpu;           /* NULL until -cpu given */
    const char     *accel;         /* NULL until -accel given (validated) */
    const char     *vga;           /* NULL until -vga given (name only) */
    const char     *vga_opts;      /* comma tail from -vga name,opt=val,... */
    GemuDisplayType display_type;
    int             display_scale;
    const char     *vnc_addr;      /* -vnc spec (NULL = none); the display layer
                                    * runs the server - machines need nothing */
    const char     *monitor_spec;  /* NULL = stdio */
    bool            display_explicit; /* true if -display was given */
    bool            no_shutdown;   /* -no-shutdown: pause instead of monitor-quit */
} GemuArgs;

/*
 * Parse argc/argv.
 * -h/-help/--help, -M ?, -cpu ?, -vga ?, -display ? all print and exit(0).
 * Returns false and prints an error message on invalid input.
 */
bool gemu_args_parse(int argc, char **argv,
                     const GemuArgsDef *def, GemuArgs *out,
                     int *rem_argc, char **rem_argv);

/* -M MACHINE,bios=NAME: which of the machine's alternative ROM sets to use
 * (the bios="NAME" ones in its XML; see hardware/romdb.h).  The parser takes
 * it out of machine_opts, so it works on every machine; NULL if not given. */
const char *gemu_args_bios(void);

/* The platform's own window: the native Win32 one on Windows (SDL's only
 * with -display sdl), macOS's on macOS, SDL's elsewhere.  It's the default
 * display - but GTK is, in a GTK build, where the family takes it - and
 * where GTK's can't open.  gemu_args_parse() gives the default in place of
 * a default of SDL. */
GemuDisplayType gemu_display_default_window(void);

/*
 * Parse an "ADDR:FILE" or plain "FILE" argument.
 *
 * Returns  1: colon syntax found - *addr set from the hex/decimal prefix,
 *             *path points to the character after the colon.
 * Returns  0: no colon - *addr is unchanged, *path == arg.
 * Returns -1: malformed input (empty addr or empty path after colon);
 *             an error is printed to stderr using prog as the program name.
 */
int gemu_parse_addr_arg(const char *prog, const char *arg,
                        uint32_t *addr, const char **path);
