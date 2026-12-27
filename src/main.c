/*
 * main.c - a core: gemu-core-FAMILY, the emulator of one family's machines
 * (configure builds it once per family, HAVE_FAMILY its one define).  gemu,
 * the launcher (launcher.c), runs it for -M NAME; it runs on its own as
 * well, with the same command line.
 */
#include "gemu/gemu.h"
#include "gemu/args.h"
#include "gemu/monitor.h"
#include "gemu/dev/device.h"
#include "gemu/dev/option.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include "gemu/win32_compat.h"
#endif
#if defined(_WIN32) && defined(GEMU_NOSSE)
#include <cpuid.h>
#endif

#include "family_setup.h"

typedef int (*SetupFn)(int argc, char *argv[]);

typedef struct {
    const char *name;
    SetupFn     fn;
    const char *desc;
} MachineEntry;

static const MachineEntry MACHINES[] = {
#include "generated/machines.inc"
};

#define N_MACHINES ((int)(sizeof MACHINES / sizeof *MACHINES))

/* What this core runs without -M (its family's default="yes" machine,
 * [default] in the list), as QEMU does; "": -M is required. */
static const char *const DEFAULT_MACHINE =
#include "generated/machine_default.inc"
    ;

/* ── Global device / soundhw listings ───────────────────────────────────── */

static void list_all_devices(void) {
    static const GemuDevDesc3 devs[] = {
#include "generated/devices.inc"
    };
    gemu_print_table3("Available devices", devs, (int)(sizeof devs / sizeof *devs));
}

/* With -M, only what that machine takes ("all", or its name in the list). */
static bool lists_machine(const char *machines, const char *m) {
    if (!strcmp(machines, "all")) return true;
    size_t n = strlen(m);
    for (const char *p = machines; (p = strstr(p, m)); p += n)
        if ((p == machines || p[-1] == ' ') && (p[n] == ',' || p[n] == 0))
            return true;
    return false;
}

static void list_all_soundhw(const char *machine) {
    static const GemuDevDesc3 hw[] = {
#include "generated/soundhw.inc"
    };
    GemuDevDesc3 rows[sizeof hw / sizeof *hw];
    int n = 0;
    for (size_t i = 0; i < sizeof hw / sizeof *hw; i++)
        if (!machine || lists_machine(hw[i].machines, machine))
            rows[n++] = hw[i];
    gemu_print_table3("Available sound hardware", rows, n);
}

/* ── Usage / machine listing ─────────────────────────────────────────────── */

static void print_machines(void) {
    GemuDevDesc tmp[N_MACHINES];
    for (int i = 0; i < N_MACHINES; i++)
        tmp[i] = (GemuDevDesc){ MACHINES[i].name, MACHINES[i].desc };
    gemu_print_table("Available machines (-M <machine>)", tmp, N_MACHINES);
}

static void machine_spec_name(const char *spec, char *out, size_t out_sz) {
    const char *comma = strchr(spec, ',');
    size_t len = comma ? (size_t)(comma - spec) : strlen(spec);
    if (out_sz == 0) return;
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, spec, len);
    out[len] = '\0';
}

/* --machine-settings NAME (for the Machine Manager, which has none of the
 * families' code): the -M NAME=VALUE settings of machine NAME - the options
 * of the parts its XML marks settings="yes" - one per line after a
 * "gemu-settings 1" line:
 *   name TAB kind TAB =default (or -) TAB min TAB max TAB choices TAB desc
 * kind a GemuOptKind number, choices separated by \x1f. */
static void put_field(const char *t) {
    for (; t && *t; t++) putchar(*t == '\t' || *t == '\n' || *t == '\r' ? ' ' : *t);
}

static int machine_settings(const char *machine) {
    size_t np;
    const GemuMachinePart *p = gemu_machine_parts(machine, &np);
    printf("gemu-settings 1\n");
    for (size_t i = 0; i < np; i++) {
        if (!(p[i].flags & GEMU_PART_SETTINGS)) continue;
        const GemuDeviceType *dt = gemu_device_type_find(p[i].type);
        for (const GemuOptionDef *o = dt ? dt->options : NULL; o && o->name; o++) {
            put_field(o->name);
            printf("\t%d\t", (int)o->kind);
            if (o->def) { putchar('='); put_field(o->def); } else putchar('-');
            printf("\t%lld\t%lld\t", (long long)o->min, (long long)o->max);
            for (int k = 0; o->choices && o->choices[k]; k++) {
                if (k) putchar('\x1f');
                put_field(o->choices[k]);
            }
            putchar('\t');
            put_field(o->desc);
            putchar('\n');
        }
    }
    return fflush(stdout) == 0 ? 0 : 1;
}

/* ── Entry point ─────────────────────────────────────────────────────────── */

#if defined(_WIN32) && defined(GEMU_NOSSE)
/* The crtdll build (configure --enable-crtdll, gemu-windows-i486-crtdll.zip):
 * built for CPUs - or Windows, NT 4 and older - without SSE.  On a machine
 * that can run the i686 build (SSE2 in the CPU, SSE turned on by Windows),
 * say it's the slow one; then carry on. */
/* mingw-w64's runtime: CPUID says SSE, and an SSE instruction runs */
int __mingw_has_sse(void);

/* A Windows that saves the SSE registers when it switches threads: 98 and
 * ME (4.10, 4.90), and NT from 2000 (5.0).  95, NT 3.51 and NT 4 don't -
 * on a real CPU SSE then faults, but an emulator may run it all the same
 * (v86 does), and the threads would overwrite each other's registers. */
static bool windows_saves_sse(void) {
    return gemu_win_9x() ? gemu_win_at_least(4, 10) : gemu_win_at_least(5, 0);
}

static bool stock_build_would_run(void) {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(d & bit_SSE2))
        return false;
    if (!windows_saves_sse())
        return false;
    /* and Windows lets programs use it: the runtime tries one SSE
     * instruction (IsProcessorFeaturePresent won't do - before 2000 it
     * never says SSE, even where Windows allows it) */
    return __mingw_has_sse() != 0;
}

static void nosse_alert(void) {
    if (!stock_build_would_run()) return;
    static const char msg[] =
        "Your machine supports SSE instructions.\n"
        "You should only use this binary on older hardware. It is *highly* recommended "
        "to use the i686 build (gemu-windows-i686.zip) for speed.\n"
        "Use --disable-warnings to suppress this error";
    fprintf(stderr, "gemu: %s\n", msg);
    fflush(stderr);
    MessageBoxA(NULL, msg, "GEMU", MB_OK | MB_ICONWARNING);
}
#endif

int main(int argc, char *argv[]) {
    const char *prog = argv[0];
#ifdef _WIN32
    gemu_win32s_init();               /* Win32s: no box for each missing DLL (SDL2, ws2_32) */
#endif

    /* --disable-warnings: taken out here, so no machine sees it */
    bool warnings = true;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--disable-warnings") == 0) {
            warnings = false;
            memmove(&argv[i], &argv[i + 1], (size_t)(argc - i) * sizeof(*argv));  /* and the NULL */
            argc--;
            i--;
        }
    }
#ifdef _WIN32
    gemu_win_warnings(warnings);      /* comctl32's, when a window wants it */
#endif
#if defined(_WIN32) && defined(GEMU_NOSSE)
    if (warnings) nosse_alert();
#else
    (void)warnings;
#endif

    /* SIGINT/SIGTERM end the emulator cleanly via the monitor, like QEMU.
     * SDL must not install its own handlers: they turn the signal into an
     * SDL_QUIT event that headless runs (-display none, VNC) never read. */
    gemu_monitor_install_signal_handlers();
#ifdef _WIN32
    _putenv("SDL_NO_SIGNAL_HANDLERS=1");
#else
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 1);
#endif

    if (argc == 3 && strcmp(argv[1], "--machine-settings") == 0)
        return machine_settings(argv[2]);

    /* Global -device ? and -soundhw ? (or help) - list across all families without -M */
    for (int i = 1; i < argc - 1; i++) {
        if (strcmp(argv[i], "-device") == 0 && gemu_args_is_help(argv[i + 1])) {
            list_all_devices();
            return 0;
        }
        if (strcmp(argv[i], "-soundhw") == 0 && gemu_args_is_help(argv[i + 1])) {
            const char *m = NULL;
            char base[128];
            for (int j = 1; j < argc - 1; j++)
                if (strcmp(argv[j], "-M") == 0 && !gemu_args_is_help(argv[j + 1])) {
                    machine_spec_name(argv[j + 1], base, sizeof base);
                    m = base;
                }
            list_all_soundhw(m);
            return 0;
        }
    }

    /* Scan for -M <machine> */
    const char *machine_name = NULL;
    for (int i = 1; i < argc - 1; i++) {
        if (strcmp(argv[i], "-M") == 0) {
            machine_name = argv[i + 1];
            break;
        }
    }

    /* -display ? without -M: the displays this core's machines take.  They
     * all share one family parser, which lists them and exits. */
    if (!machine_name && N_MACHINES > 0) {
        for (int i = 1; i < argc - 1; i++) {
            if (strcmp(argv[i], "-display") == 0 && gemu_args_is_help(argv[i + 1])) {
                char *list[] = { argv[0], argv[i], argv[i + 1], NULL };
                return MACHINES[0].fn(3, list);
            }
        }
    }

    /* -M ? (or -M help) lists all machines */
    if (machine_name && gemu_args_is_help(machine_name)) {
        print_machines();
        return 0;
    }

    /* Dispatch via -M */
    if (machine_name) {
        char base_machine[128];
        machine_spec_name(machine_name, base_machine, sizeof(base_machine));
        gemu_monitor_set_machine(base_machine);
        for (int i = 0; i < N_MACHINES; i++) {
            if (strcmp(base_machine, MACHINES[i].name) == 0)
                return MACHINES[i].fn(argc, argv);
        }
        fprintf(stderr, "gemu: unknown machine '%s' (use -M ? to list)\n", base_machine);
        return 1;
    }

    /* No -M: the default machine, unless the usage was asked for. */
    bool usage = false;
    for (int i = 1; i < argc; i++)
        usage |= !strcmp(argv[i], "-h") || !strcmp(argv[i], "-help") ||
                 !strcmp(argv[i], "--help");
    if (DEFAULT_MACHINE[0] && !usage) {
        gemu_monitor_set_machine(DEFAULT_MACHINE);
        for (int i = 0; i < N_MACHINES; i++)
            if (strcmp(DEFAULT_MACHINE, MACHINES[i].name) == 0)
                return MACHINES[i].fn(argc, argv);
    }

    gemu_print_usage(prog);
    return 1;
}
