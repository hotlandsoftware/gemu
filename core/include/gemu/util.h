#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Portable millisecond sleep (no SDL dependency): gemu_sleep_ns() in
 * gemu/dev/scheduler.h, counted the same way. */
void gemu_sleep_ms(unsigned ms);

/*
 * Build the path of a file inside gemu's per-user config directory:
 *   POSIX:   $HOME/.gemu/<file>            (falls back to /tmp)
 *   Windows: %LOCALAPPDATA%\gemu\<file>    (falls back to %APPDATA%)
 */
void gemu_config_path(char *out, size_t len, const char *file);

/* The part of path after its last directory separator ('/', and '\' on
 * Windows): the file's own name.  path itself when it has none. */
const char *gemu_path_base(const char *path);

/* A whole file, malloc'd, its length in *len, with a NUL after the last
 * byte (so a text file is also a string).  NULL if it can't be opened or
 * read; the caller says why. */
uint8_t *gemu_read_file(const char *path, size_t *len);

/* Rename tmp over path, replacing it, as POSIX rename() does on every
 * platform; for "write aside, then rename over" saves.  False, with tmp
 * removed, if it can't. */
bool gemu_replace_file(const char *tmp, const char *path);

/* Best-effort creation of the directory containing path. */
void gemu_ensure_parent_dir(const char *path);

/* A new, empty directory in the system's temporary directory ($TMPDIR or
 * /tmp; %TEMP% or %TMP% on Windows), named prefix and a unique tail: its
 * path, malloc'd, or NULL if none could be made. */
char *gemu_make_temp_dir(const char *prefix);
