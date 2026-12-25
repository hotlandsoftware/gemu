#pragma once
/* Debug switches are process-startup configuration, and some are read on
 * the per-instruction path (looking them up through the CRT there is
 * expensive, especially on MinGW: uncached, getenv() was 10% of a cold
 * boot).  Included after <stdlib.h>, this makes every getenv() in the file
 * one CRT lookup per call site, then a load and a branch. */
#include <stdbool.h>
#include <stdlib.h>

#define getenv(name) (__extension__({                                   \
    static const char *env_value_;                                          \
    static bool env_done_;                                                  \
    if (!env_done_) { env_value_ = (getenv)(name); env_done_ = true; }      \
    env_value_; }))
