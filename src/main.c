#include "gemu/gemu.h"
#include "gemu/args.h"
#include "gemu/monitor.h"
#if defined(GEMU_GTK) || defined(__APPLE__)
#include "gemu/machine_manager.h"
#endif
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

#ifdef HAVE_CHIP8
int chip8_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_ENGINE
int engine_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_IA64
int ia64_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_MITSU
int mitsu_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_MOS
int mos_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_OTHER
int other_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_RCA
int rca_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_X86
int x86_setup(int argc, char *argv[]);
#endif
#ifdef HAVE_Z80
int z80_setup(int argc, char *argv[]);
#endif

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

/* ── Global device / soundhw listings ───────────────────────────────────── */

static void list_all_devices(void) {
    static const GemuDevDesc3 devs[] = {
#include "generated/devices.inc"
    };
    gemu_print_table3("Available devices", devs, (int)(sizeof devs / sizeof *devs));
}

static void list_all_soundhw(void) {
    static const GemuDevDesc3 hw[] = {
#include "generated/soundhw.inc"
    };
    gemu_print_table3("Available sound hardware", hw, (int)(sizeof hw / sizeof *hw));
}

/* ── Usage / machine listing ─────────────────────────────────────────────── */

static void print_machines(void) {
    GemuDevDesc tmp[N_MACHINES];
    for (int i = 0; i < N_MACHINES; i++)
        tmp[i] = (GemuDevDesc){ MACHINES[i].name, MACHINES[i].desc };
    gemu_print_table("Available machines (-M <machine>)", tmp, N_MACHINES);
}

static void print_usage(const char *prog) {
    FILE *f = stderr;
    fprintf(f, "GEMU v" GEMU_VERSION_STR " - Generic EMUlator\n"
               "Usage: %s -M <machine> [options] [rom]\n\n", prog);

#define OPT(name, desc) fprintf(f, "  %-26s %s\n", name, desc)

    fprintf(f, "Standard options:\n");
    OPT("-M <machine>",       "Select emulated machine (use -M ? to list all)");
    OPT("-cpu <type>",        "CPU model, if selectable (use -cpu ? to list)");
    OPT("-accel <type>",      "Execution engine: jit (IA-64 default) | interpreter");
    OPT("-vga <type>",        "Video chip, if selectable (use -vga ? to list)");
    OPT("-h, -help",          "Show this help");
    OPT("--disable-warnings", "Don't show start-up warnings (gemu-nosse.exe's SSE alert, an old comctl32.dll)");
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

    fprintf(f, "Use '-M ?' to list all available machines.\n"
               "Use '-M <machine> -h' for machine-specific options and examples.\n");
}

static void machine_spec_name(const char *spec, char *out, size_t out_sz) {
    const char *comma = strchr(spec, ',');
    size_t len = comma ? (size_t)(comma - spec) : strlen(spec);
    if (out_sz == 0) return;
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, spec, len);
    out[len] = '\0';
}

/* ── Entry point ─────────────────────────────────────────────────────────── */

#if defined(_WIN32) && defined(GEMU_NOSSE)
/* gemu-nosse.exe (configure --enable-nosse): built for CPUs - or Windows,
 * NT 4 and older - without SSE.  On a machine that can run the stock
 * gemu.exe (SSE2 in the CPU, SSE turned on by Windows), say it's the
 * slow one; then carry on. */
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
        "to use the stock gemu.exe for speed.\n"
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

    /* No arguments at all: in a graphical session, open the Machine Manager
     * (it starts machines as their own gemu processes); otherwise, or in
     * builds without one (GTK's, or macOS's own), the usage text below says
     * how to write a command line. */
#if defined(GEMU_GTK) || defined(__APPLE__)
    if (argc == 1 && gemu_machine_manager_run(prog))
        return 0;
#endif

    /* Global -device ? and -soundhw ? - list across all families without -M */
    for (int i = 1; i < argc - 1; i++) {
        if (strcmp(argv[i], "-device") == 0 && strcmp(argv[i + 1], "?") == 0) {
            list_all_devices();
            return 0;
        }
        if (strcmp(argv[i], "-soundhw") == 0 && strcmp(argv[i + 1], "?") == 0) {
            list_all_soundhw();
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

    /* -M ? lists all machines */
    if (machine_name && strcmp(machine_name, "?") == 0) {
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

    /* Legacy argv[0] dispatch for backward compat with symlinks */
    const char *base = strrchr(prog, '/');
    base = base ? base + 1 : prog;
#ifdef HAVE_CHIP8
    if (strcmp(base, "gemu-chip8") == 0) return chip8_setup(argc, argv);
#endif
#ifdef HAVE_ENGINE
    if (strcmp(base, "gemu-engine") == 0) return engine_setup(argc, argv);
#endif
#ifdef HAVE_IA64
    if (strcmp(base, "gemu-ia64") == 0)  return ia64_setup(argc, argv);
#endif
#ifdef HAVE_MITSU
    if (strcmp(base, "gemu-mitsu") == 0) return mitsu_setup(argc, argv);
#endif
#ifdef HAVE_MOS
    if (strcmp(base, "gemu-mos") == 0)   return mos_setup(argc, argv);
#endif
#ifdef HAVE_OTHER
    if (strcmp(base, "gemu-other") == 0) return other_setup(argc, argv);
#endif
#ifdef HAVE_RCA
    if (strcmp(base, "gemu-rca") == 0)   return rca_setup(argc, argv);
#endif
#ifdef HAVE_X86
    if (strcmp(base, "gemu-x86") == 0)   return x86_setup(argc, argv);
#endif
#ifdef HAVE_Z80
    if (strcmp(base, "gemu-z80") == 0)   return z80_setup(argc, argv);
#endif

    print_usage(prog);
    return 1;
}
