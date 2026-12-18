#pragma once
/*
 * cores.h - where the cores are.  Each family's machines are their own
 * program, gemu-core-FAMILY (gemu-core-mos, gemu-core-x86 ...), installed
 * or not on its own; gemu, the launcher (src/launcher.c), and the Machine
 * Managers start the one a machine needs.  A core is looked for beside the
 * program asking, then on PATH, as gemu-core-FAMILY (.exe on Windows) or
 * - the 8.3 name of the crtdll build, for Windows 3.1 and NT 3.1 on FAT -
 * gcFAMILY.exe.
 */
#include <stddef.h>

/* argv[0], for systems where the program can't find itself otherwise */
void gemu_cores_init(const char *argv0);

/* The installed core of family, as a path to run (malloc'd), or NULL. */
char *gemu_core_path(const char *family);
/* The folder this program is in, with its trailing separator (malloc'd),
 * or NULL when that can't be told. */
char *gemu_self_dir(void);

/* The name a core goes by here, for messages: "gemu-core-mos", or
 * "GCMOS.EXE" beside a crtdll launcher. */
const char *gemu_core_name(const char *family, char *buf, size_t len);
