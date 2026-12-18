/* hex_editor_core.c - the GTK and Win32 hex editors' shared logic
 * (hex_editor_core.h). */
#include "hex_editor_core.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

int hex_byte_col(int i) {
    return HEX_DATA_START + i * 3 + (i >= 8);   /* a second space after byte 7 */
}

int hex_format_line(char *out, size_t out_sz, uint32_t addr, const uint8_t *bytes, int n) {
    char *p = out;
    p += snprintf(p, out_sz, "%04X: ", addr);
    for (int i = 0; i < HEX_LINE_BYTES; i++) {
        const char *sep = i == 7 ? "  " : " ";
        if (i < n) p += snprintf(p, out_sz - (size_t)(p - out), "%02X%s", bytes[i], sep);
        else       p += snprintf(p, out_sz - (size_t)(p - out), "  %s", sep);
    }
    /* (byte 15's space is the one before the ASCII, at HEX_ASCII_START) */
    for (int i = 0; i < HEX_LINE_BYTES; i++)
        *p++ = i < n && bytes[i] >= 32 && bytes[i] < 127 ? (char)bytes[i] : '.';
    *p = '\0';
    return (int)(p - out);
}

bool hex_byte_at(const HexRegion *m, int line, int col, int *byte_idx, int *nibble,
                 uint32_t *addr) {
    int i = -1, digit = 0;
    for (int b = 0; b < HEX_LINE_BYTES; b++) {
        int start = hex_byte_col(b);
        if (col >= start && col < start + 2) { i = b; digit = col - start; break; }
    }
    if (i < 0 && col >= HEX_ASCII_START && col < HEX_ASCII_START + HEX_LINE_BYTES)
        i = col - HEX_ASCII_START;
    if (i < 0 || line < 0) return false;
    size_t off = (size_t)line * HEX_LINE_BYTES + (size_t)i;
    if (off >= m->size) return false;
    *byte_idx = i;
    *nibble = digit;
    *addr = m->base_addr + (uint32_t)off;
    return true;
}

int hex_digit_value(unsigned c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a') + 10;
    if (c >= 'A' && c <= 'F') return (int)(c - 'A') + 10;
    return -1;
}

uint8_t hex_read(const HexRegion *m, uint32_t addr) {
    uint32_t off = addr - m->base_addr;
    return m->data && off < m->size ? m->data[off] : 0;
}

bool hex_write(HexRegion *m, uint32_t addr, uint8_t val) {
    uint32_t off = addr - m->base_addr;
    if (m->read_only || !m->data || off >= m->size) return false;
    m->data[off] = val;
    return true;
}

bool hex_step(const HexRegion *m, uint32_t from, int32_t delta, uint32_t *to) {
    uint32_t off = from - m->base_addr;
    if (delta < 0 && off < (uint32_t)-delta) return false;
    uint32_t new_off = off + (uint32_t)delta;
    if (new_off >= m->size) return false;
    *to = m->base_addr + new_off;
    return true;
}

bool hex_step_digit(const HexRegion *m, uint32_t from, int nibble, int32_t delta,
                    uint32_t *to, int *to_nibble) {
    int64_t digit = (int64_t)(from - m->base_addr) * 2 + nibble + delta;
    if (digit < 0 || digit >= (int64_t)m->size * 2) return false;
    *to = m->base_addr + (uint32_t)(digit / 2);
    *to_nibble = (int)(digit & 1);
    return true;
}

uint8_t hex_set_nibble(uint8_t old, int nibble, int value) {
    return nibble == 0 ? (uint8_t)((old & 0x0Fu) | (unsigned)value << 4)
                       : (uint8_t)((old & 0xF0u) | (unsigned)value);
}

bool hex_parse_goto(const HexRegion *m, const char *text, uint32_t *addr,
                    char *msg, size_t msg_len) {
    if (!m->data || m->size == 0) {
        snprintf(msg, msg_len, "No data to navigate");
        return false;
    }
    uint32_t a = (uint32_t)strtoul(text, NULL, 16);
    uint32_t end = m->base_addr + (uint32_t)m->size;
    if (a < m->base_addr || a >= end) {
        snprintf(msg, msg_len, "Address $%04X out of range ($%04X-$%04X)",
                 a, m->base_addr, end - 1);
        return false;
    }
    *addr = a;
    return true;
}

bool hex_parse_value(const char *text, uint8_t *val) {
    char *end;
    unsigned long v = strtoul(text, &end, 16);
    if (end == text || v > 0xFF) return false;
    *val = (uint8_t)v;
    return true;
}
