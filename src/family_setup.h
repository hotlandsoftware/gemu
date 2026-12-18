#pragma once
/*
 * Each core's entry point into its family (src/main.c calls the one its
 * HAVE_<FAMILY> names): parse the command line, run the machine, return
 * the exit status.
 */

int chip8_setup(int argc, char *argv[]);
int engine_setup(int argc, char *argv[]);
int ia64_setup(int argc, char *argv[]);
int mitsu_setup(int argc, char *argv[]);
int mos_setup(int argc, char *argv[]);
int other_setup(int argc, char *argv[]);
int rca_setup(int argc, char *argv[]);
int x86_setup(int argc, char *argv[]);
int z80_setup(int argc, char *argv[]);

/* ia64_setup's -selftest FILE (src/ia64_selftest.c). */
int ia64_selftest_main(const char *path);
