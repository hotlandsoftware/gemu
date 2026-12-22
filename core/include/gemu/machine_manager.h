#pragma once
#include <stdbool.h>

/*
 * Machine Manager: the window `gemu` opens when it is started with no
 * arguments in a graphical session (macOS, where it is native, and GTK
 * builds elsewhere).  The user picks a
 * machine, its media, devices and display; Start runs that command line as
 * a separate gemu process, and the manager stays open for the next one.
 *
 * Returns false without showing anything when there is no graphical
 * session (or GTK can't open one) - the caller prints its usage text then -
 * and true once the window has been closed and every machine it started
 * has exited (on macOS the process ends there instead).  prog is argv[0], shown in the command-line preview.
 */
bool gemu_machine_manager_run(const char *prog);

/* The same in Qt 6 (machine_manager_qt6.cpp; configure --enable-qt6, the
 * "qt6-manager" module with --enable-modules): what gemu opens when it has
 * no GTK one (a Qt-only build), or GTK's can't start. */
bool gemu_machine_manager_qt6_run(const char *prog);
