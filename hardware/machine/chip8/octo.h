#pragma once
#include <stdint.h>

/*
 * octo_compile - assemble an Octo (.8o) source string into CHIP-8 bytecode.
 *
 * out      : caller-allocated buffer to receive bytecode (loaded at 0x200)
 * out_max  : size of that buffer
 * errbuf   : filled with a human-readable error message on failure
 * Returns  : number of bytes written, or -1 on error
 */
int octo_compile(const char *source, uint8_t *out, int out_max,
                 char *errbuf, int errbuf_size);

/* Octo's own defaults, used when a .8o source is run: Octo programs expect
 * more cycles a frame than classic .ch8 ROMs, and its yellow-on-black look. */
#define OCTO_DEFAULT_CPF      30
#define OCTO_DEFAULT_FG_ARGB  0xFFFFCC00u
