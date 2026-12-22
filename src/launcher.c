/*
 * launcher.c - gemu, the launcher.  The machines are in the cores,
 * gemu-core-FAMILY (main.c, once per family), each installed or not on its
 * own; gemu knows every machine configure was given (launcher_machines.inc)
 * and which family's core runs it, and:
 *
 *   gemu -M NAME ...   runs NAME's core with the whole command line (exec on
 *                      Unix; on Windows a child it waits for, ended with it)
 *   gemu -M ?          lists the machines of the cores it finds (or -M help)
 *   gemu -device ?, -soundhw ?   the same for devices and sound hardware
 *   gemu               the Machine Manager (GTK, macOS), else the usage
 *
 * Cores are found beside gemu, then on PATH (gemu_cores.c).  On Win32s
 * (Windows 3.1) a program can't wait for another, so there gemu says to run
 * the core (GCFAMILY.EXE) itself.
 */
#include "gemu/gemu.h"
#include "gemu/args.h"
#include "gemu/cores.h"
#if defined(GEMU_GTK) || defined(GEMU_QT6) || defined(__APPLE__)
#include "gemu/machine_manager.h"
#endif
#include "gemu/module.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include "gemu/win32_compat.h"
#else
#include <unistd.h>
#endif

typedef struct { const char *name, *family, *desc; } LauncherMachine;

static const LauncherMachine machines[] = {
#include "generated/launcher_machines.inc"
    { NULL, NULL, NULL }
};

static const GemuDevDesc3 devices[] = {
#include "generated/devices.inc"
    { NULL, NULL, NULL }
};

static const GemuDevDesc3 soundhws[] = {
#include "generated/soundhw.inc"
    { NULL, NULL, NULL }
};

/* ── Installed cores ─────────────────────────────────────────────────────── */

#define MAX_FAMILIES 32
static struct { const char *family; char *path; } cores[MAX_FAMILIES];
static int n_cores;

/* family's core, looked for once (NULL: not installed) */
static const char *core_of(const char *family) {
    for (int i = 0; i < n_cores; i++)
        if (strcmp(cores[i].family, family) == 0)
            return cores[i].path;
    if (n_cores == MAX_FAMILIES) return gemu_core_path(family);
    cores[n_cores].family = family;
    cores[n_cores].path = gemu_core_path(family);
    return cores[n_cores++].path;
}

static const LauncherMachine *machine_find(const char *name) {
    for (const LauncherMachine *m = machines; m->name; m++)
        if (strcmp(m->name, name) == 0)
            return m;
    return NULL;
}

static bool machine_installed(const char *name) {
    const LauncherMachine *m = machine_find(name);
    return m && core_of(m->family);
}

/* the families configure knew, once each, in table order */
static int families(const char **out, int max) {
    int n = 0;
    for (const LauncherMachine *m = machines; m->name; m++) {
        bool seen = false;
        for (int i = 0; i < n && !seen; i++) seen = strcmp(out[i], m->family) == 0;
        if (!seen && n < max) out[n++] = m->family;
    }
    return n;
}

static bool any_core(void) {
    const char *fam[MAX_FAMILIES];
    int n = families(fam, MAX_FAMILIES);
    for (int i = 0; i < n; i++)
        if (core_of(fam[i])) return true;
    return false;
}

static void no_cores(void) {
    fprintf(stderr, "gemu: no cores installed (gemu-core-FAMILY beside gemu or on PATH)\n");
}

/* ── Listings ────────────────────────────────────────────────────────────── */

static int list_machines(void) {
    int n = 0;
    for (const LauncherMachine *m = machines; m->name; m++) n++;
    GemuDevDesc *rows = calloc((size_t)n + 1, sizeof *rows);
    if (!rows) return 1;
    int k = 0;
    for (const LauncherMachine *m = machines; m->name; m++)
        if (core_of(m->family))
            rows[k++] = (GemuDevDesc){ m->name, m->desc };
    if (k)
        gemu_print_table("Available machines (-M <machine>)", rows, k);
    else
        no_cores();
    free(rows);
    return 0;
}

/* devices.inc / soundhw.inc: the rows of the installed machines, each
 * naming just those ("all" stays all) */
static int list_table3(const char *heading, const GemuDevDesc3 *tab) {
    int n = 0;
    while (tab[n].name) n++;
    GemuDevDesc3 *rows = calloc((size_t)n + 1, sizeof *rows);
    char **owned = calloc((size_t)n + 1, sizeof *owned);
    if (!rows || !owned) { free(rows); free(owned); return 1; }
    int k = 0;
    bool any = any_core();
    for (int i = 0; i < n; i++) {
        const char *list = tab[i].machines;
        if (!list || strcmp(list, "all") == 0) {
            if (any) rows[k++] = tab[i];
            continue;
        }
        size_t cap = strlen(list) + 1;
        char *keep = malloc(cap);
        if (!keep) continue;
        keep[0] = '\0';
        for (const char *p = list; *p; ) {
            while (*p == ' ' || *p == ',') p++;
            const char *e = p;
            while (*e && *e != ',') e++;
            const char *te = e;
            while (te > p && te[-1] == ' ') te--;
            char name[128];
            size_t len = (size_t)(te - p);
            if (len && len < sizeof name) {
                memcpy(name, p, len);
                name[len] = '\0';
                if (machine_installed(name)) {
                    if (keep[0]) strcat(keep, ", ");
                    strcat(keep, name);
                }
            }
            p = e;
        }
        if (keep[0]) {
            owned[k] = keep;
            rows[k] = tab[i];
            rows[k].machines = keep;
            k++;
        } else {
            free(keep);
        }
    }
    if (k)
        gemu_print_table3(heading, rows, k);
    else
        no_cores();
    for (int i = 0; i < k; i++) free(owned[i]);
    free(owned);
    free(rows);
    return 0;
}

static void usage(const char *prog) {
    gemu_print_usage(prog);
    const char *fam[MAX_FAMILIES];
    int n = families(fam, MAX_FAMILIES);
    char name[64];
    fprintf(stderr, "\nLoaded cores:\n");
    for (int i = 0; i < n; i++) {
        const char *p = core_of(fam[i]);
        fprintf(stderr, "  %-18s %s\n", gemu_core_name(fam[i], name, sizeof name),
                p ? p : "not installed");
    }
}

/* ── Running a core ──────────────────────────────────────────────────────── */

#ifdef _WIN32
/* The command line after argv[0], as typed: what the core gets after its
 * own name, quoting and all. */
static const char *args_after_prog(const char *cmd) {
    const char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') p++;
        if (*p) p++;
    } else {
        while (*p && *p != ' ' && *p != '\t') p++;
    }
    return p;           /* the separating blank too, if any */
}

/* The core as a child: Windows has no exec.  It shares the console; Ctrl+C
 * is the core's to handle (gemu just waits), and a job ends it with gemu
 * if gemu is ended (Windows 2000 and later: CreateJobObject). */
static int run_core(const char *core) {
    const char *rest = args_after_prog(GetCommandLineA());
    size_t len = strlen(core) + strlen(rest) + 3;
    char *cmd = malloc(len);
    if (!cmd) return 1;
    snprintf(cmd, len, "\"%s\"%s", core, rest);

    typedef HANDLE (WINAPI *CreateJobFn)(LPSECURITY_ATTRIBUTES, LPCSTR);
    typedef BOOL (WINAPI *SetJobFn)(HANDLE, JOBOBJECTINFOCLASS, LPVOID, DWORD);
    typedef BOOL (WINAPI *AssignFn)(HANDLE, HANDLE);
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    CreateJobFn create_job = k32 ? (CreateJobFn)(void (*)(void))GetProcAddress(k32, "CreateJobObjectA") : NULL;
    SetJobFn set_job = k32 ? (SetJobFn)(void (*)(void))GetProcAddress(k32, "SetInformationJobObject") : NULL;
    AssignFn assign = k32 ? (AssignFn)(void (*)(void))GetProcAddress(k32, "AssignProcessToJobObject") : NULL;
    HANDLE job = create_job && set_job && assign ? create_job(NULL, NULL) : NULL;
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!set_job(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
            CloseHandle(job);
            job = NULL;
        }
    }

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    fflush(stdout);
    fflush(stderr);
    BOOL ok = CreateProcessA(core, cmd, NULL, NULL, TRUE, job ? CREATE_SUSPENDED : 0,
                             NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) {
        fprintf(stderr, "gemu: can't run %s (error %lu)\n", core, (unsigned long)GetLastError());
        if (job) CloseHandle(job);
        return 1;
    }
    if (job) {
        assign(job, pi.hProcess);          /* may fail (gemu in a job already): it runs anyway */
        ResumeThread(pi.hThread);
    }
    CloseHandle(pi.hThread);
    SetConsoleCtrlHandler(NULL, TRUE);     /* Ctrl+C: the core's */
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    return (int)code;
}
#else
static int run_core(const char *core, char **argv) {
    argv[0] = (char *)core;
    fflush(stdout);
    fflush(stderr);
    execv(core, argv);
    fprintf(stderr, "gemu: can't run %s: ", core);
    perror(NULL);
    return 1;
}
#endif

#ifdef _WIN32
/* Win32s: no waiting for a child, so the core is to be run itself */
static int win32s_refuse(const LauncherMachine *m) {
    char name[64], msg[512];
    if (m)
        snprintf(msg, sizeof msg,
                 "On Windows 3.1 (Win32s), GEMU.EXE can't start the core for you.\n\n"
                 "Run %s instead, with the same arguments:\n\n%s -M %s ...",
                 gemu_core_name(m->family, name, sizeof name), name, m->name);
    else
        snprintf(msg, sizeof msg,
                 "On Windows 3.1 (Win32s), GEMU.EXE can't start the cores for you.\n\n"
                 "Run the core of your machine's family itself (GCMOS.EXE for the "
                 "NES and Atari, GCX86.EXE for the IBM PC, GCCHIP8.EXE ...) "
                 "with the same arguments: GCMOS.EXE -M nes -cartridge GAME.NES");
    fprintf(stderr, "gemu: %s\n", msg);
    MessageBoxA(NULL, msg, "GEMU", MB_OK | MB_ICONSTOP);
    return 1;
}
#endif

/* ── Entry point ─────────────────────────────────────────────────────────── */

static void machine_spec_name(const char *spec, char *out, size_t out_sz) {
    const char *comma = strchr(spec, ',');
    size_t len = comma ? (size_t)(comma - spec) : strlen(spec);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, spec, len);
    out[len] = '\0';
}

int main(int argc, char *argv[]) {
    const char *prog = argv[0];
#ifdef _WIN32
    gemu_win32s_init();
#endif
    gemu_cores_init(prog);

    const char *machine = NULL;
    bool help = false, dev_list = false, snd_list = false, disp_list = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-M") == 0 && i + 1 < argc && !machine)
            machine = argv[i + 1];
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "-help") || !strcmp(argv[i], "--help"))
            help = true;
        else if (i + 1 < argc && !strcmp(argv[i], "-device") && gemu_args_is_help(argv[i + 1]))
            dev_list = true;
        else if (i + 1 < argc && !strcmp(argv[i], "-soundhw") && gemu_args_is_help(argv[i + 1]))
            snd_list = true;
        else if (i + 1 < argc && !strcmp(argv[i], "-display") && gemu_args_is_help(argv[i + 1]))
            disp_list = true;
    }
    bool machine_list = machine && gemu_args_is_help(machine);

    const LauncherMachine *m = NULL;
    char base[128] = "";
    if (machine && !machine_list) {
        machine_spec_name(machine, base, sizeof base);
        m = machine_find(base);
    }
#ifdef _WIN32
    if (gemu_win_32s())
        return win32s_refuse(m);
#endif

    if (machine_list)
        return list_machines();
    if (!machine) {
        if (dev_list) return list_table3("Available devices", devices);
        if (snd_list) return list_table3("Available sound hardware", soundhws);
        if (disp_list) {
            gemu_list_displays();
            return 0;
        }
        /* No arguments at all: in a graphical session, the Machine Manager
         * (it starts machines in their cores).  "gemu -display gtk" or
         * "-display qt6" (with nothing else) opens that toolkit's */
        const char *mgr = argc == 3 && !strcmp(argv[1], "-display") ? argv[2] : NULL;
#ifdef __APPLE__
        const char *native_mgr = "mac";
#else
        const char *native_mgr = "gtk";
#endif
        bool mgr_named = mgr && (!strcmp(mgr, native_mgr) || !strcmp(mgr, "qt6"));
#if defined(GEMU_GTK) || defined(__APPLE__)
        if (argc == 1 || (mgr && !strcmp(mgr, native_mgr))) {
#  if defined(GEMU_MODULES) && !defined(__APPLE__)
            bool (*run)(const char *) = GEMU_MODULE_FN("gtk-manager", gemu_machine_manager_run);
#  else
            bool (*run)(const char *) = gemu_machine_manager_run;
#  endif
            if (run && run(prog))
                return 0;
        }
#endif
#ifdef GEMU_QT6
        /* Qt's, in a build without GTK (or without its module installed) */
        if (argc == 1 || (mgr && !strcmp(mgr, "qt6"))) {
            bool (*run)(const char *) = GEMU_MODULE_FN("qt6-manager", gemu_machine_manager_qt6_run);
            if (run && run(prog))
                return 0;
        }
#endif
        if (mgr_named) {
            fprintf(stderr, "gemu: can't open the %s Machine Manager (not in this build, "
                            "or no graphical session)\n", mgr);
            return 1;
        }
        usage(prog);
        return help ? 0 : 1;
    }

    if (!m) {
        fprintf(stderr, "gemu: unknown machine '%s' (use -M ? to list)\n", base);
        return 1;
    }
    const char *core = core_of(m->family);
    if (!core) {
        char name[64];
        fprintf(stderr, "gemu: %s runs in %s, which isn't installed (beside gemu or on PATH)\n",
                m->name, gemu_core_name(m->family, name, sizeof name));
        return 1;
    }
#ifdef _WIN32
    return run_core(core);
#else
    return run_core(core, argv);
#endif
}
