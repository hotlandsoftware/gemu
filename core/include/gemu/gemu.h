#pragma once

#define GEMU_VERSION_MAJOR 0
#define GEMU_VERSION_MINOR 0
#define GEMU_VERSION_PATCH 2
/* STAGE is "" for a release, "A" while the next one is in development
 * (alpha), or "RC1", "RC2"... for the candidates before it; STR is the
 * numbers, then " " and STAGE when STAGE isn't "". */
#define GEMU_VERSION_STAGE "A"
#define GEMU_VERSION_STR   "0.0.2 A"

#define GEMU_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

#ifdef __GNUC__
#  define GEMU_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define GEMU_UNLIKELY(x) __builtin_expect(!!(x), 0)
#  define GEMU_PACKED      __attribute__((packed))
#else
#  define GEMU_LIKELY(x)   (x)
#  define GEMU_UNLIKELY(x) (x)
#  define GEMU_PACKED
#endif

/* A printf-style function: argument fmt_idx is the format, checked against
 * the arguments from first_idx on.  On mingw (stdio.h makes it say so) the
 * check follows mingw's own printf, which every Windows build uses (it does
 * %zu and %lld, even on crtdll.dll), not msvcrt's. */
#include <stdio.h>
#if defined(__MINGW_PRINTF_FORMAT)
#  define GEMU_PRINTF(fmt_idx, first_idx) \
       __attribute__((format(__MINGW_PRINTF_FORMAT, fmt_idx, first_idx)))
#elif defined(__GNUC__)
#  define GEMU_PRINTF(fmt_idx, first_idx) __attribute__((format(printf, fmt_idx, first_idx)))
#else
#  define GEMU_PRINTF(fmt_idx, first_idx)
#endif
