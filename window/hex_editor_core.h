#pragma once
/*
 * What the GTK and Win32 hex editors (hex_editor_gtk.c, hex_editor_win32.c)
 * share, apart from drawing: the text layout of a line, which byte a
 * character cell is, reading and writing a byte, moving the selection, and
 * the Goto and Value boxes.  Each tab's memory is a HexRegion (hex_editor.h).
 *
 * A line:  "XXXX: XX XX XX XX XX XX XX XX  XX XX XX XX XX XX XX XX  AAAAAAAAAAAAAAAA"
 *           address  16 bytes in two groups of 8                    their ASCII
 */
#include "hex_editor.h"

#define HEX_MAX_TABS     8
#define HEX_LINE_BYTES   16
#define HEX_DATA_START   6      /* column of byte 0's first digit */
#define HEX_ASCII_START  55     /* column of byte 0's character */
#define HEX_FMT_BUF      128    /* holds one formatted line and its NUL */

/* The column of byte i's (0-15) first hex digit. */
int hex_byte_col(int i);

/* Line `addr`'s text, n (0-16) bytes of it present, into out; its length. */
int hex_format_line(char *out, size_t out_sz, uint32_t addr, const uint8_t *bytes, int n);

/* The byte at character cell (line, col): its index in the line, the digit
 * (0 high, 1 low; 0 in the ASCII part) and its address.  False for a cell
 * that's no byte, or past the end of the memory. */
bool hex_byte_at(const HexRegion *m, int line, int col, int *byte_idx, int *nibble,
                 uint32_t *addr);

/* A hex digit's value, -1 for any other character. */
int hex_digit_value(unsigned c);

/* The byte at addr (0 outside the memory or without data). */
uint8_t hex_read(const HexRegion *m, uint32_t addr);
/* Write it; false if read-only, without data or outside the memory. */
bool hex_write(HexRegion *m, uint32_t addr, uint8_t val);

/* Where a selection at `from` goes when moved by delta bytes; false if that
 * leaves the memory (the selection then stays). */
bool hex_step(const HexRegion *m, uint32_t from, int32_t delta, uint32_t *to);
/* The same, a hex digit at a time from digit `nibble` of `from`. */
bool hex_step_digit(const HexRegion *m, uint32_t from, int nibble, int32_t delta,
                    uint32_t *to, int *to_nibble);
/* old with its high (nibble 0) or low (1) digit replaced by value. */
uint8_t hex_set_nibble(uint8_t old, int nibble, int value);

/* The Goto box: the address typed, if it's in the memory; else false with
 * why in msg (for the status line). */
bool hex_parse_goto(const HexRegion *m, const char *text, uint32_t *addr,
                    char *msg, size_t msg_len);
/* The Value box: a byte in hex; false for anything else. */
bool hex_parse_value(const char *text, uint8_t *val);

/* Line and byte-in-line of addr. */
static inline int hex_line_of(const HexRegion *m, uint32_t addr) {
    return (int)((addr - m->base_addr) / HEX_LINE_BYTES);
}
static inline int hex_byte_of(const HexRegion *m, uint32_t addr) {
    return (int)((addr - m->base_addr) % HEX_LINE_BYTES);
}
