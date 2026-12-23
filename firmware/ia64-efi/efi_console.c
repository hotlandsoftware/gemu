/* GEMU EFI's text console: EFI_ROWS x EFI_COLS cells of the 8x16 VGA font
 * on the platform's framebuffer, kept as text in the state (so a save
 * state carries the screen, and tests can read it). */
#include "efi_priv.h"
#include "vgafont16.h"
#include <stdio.h>
#include <string.h>

/* EFI's 16 text colours (the CGA palette). */
static const uint32_t efi_palette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

static void efi_con_draw(GemuEfi *e, unsigned row, unsigned col) {
    if (!e->fb) return;
    uint16_t cell = e->st.cells[row][col];
    const uint8_t *glyph = vgafont16 + (cell & 0xFF) * FONT_HEIGHT;
    uint32_t fg = efi_palette[(cell >> 8) & 15], bg = efi_palette[(cell >> 12) & 15];
    bool cursor = e->st.cursor_on && row == e->st.row && col == e->st.col;
    uint32_t *px = e->fb + (size_t)row * FONT_HEIGHT * e->stride + (size_t)col * FONT_WIDTH;
    for (unsigned y = 0; y < FONT_HEIGHT; y++, px += e->stride) {
        uint8_t bits = cursor && y >= FONT_HEIGHT - 3 && y < FONT_HEIGHT - 1 ? 0xFF : glyph[y];
        for (unsigned x = 0; x < FONT_WIDTH; x++)
            px[x] = bits & (0x80 >> x) ? fg : bg;
    }
}

void efi_con_redraw(GemuEfi *e) {
    for (unsigned r = 0; r < EFI_ROWS; r++)
        for (unsigned c = 0; c < EFI_COLS; c++)
            efi_con_draw(e, r, c);
}

void efi_con_init(GemuEfi *e) {
    e->fb = e->p.screen ? e->p.screen(e->p.ud, GEMU_EFI_SCREEN_W, GEMU_EFI_SCREEN_H,
                                      &e->stride) : NULL;
    e->st.attr = EFI_NORMAL;
    e->st.cursor_on = 0;
    efi_con_clear(e);
}

void efi_con_clear(GemuEfi *e) {
    for (unsigned r = 0; r < EFI_ROWS; r++)
        for (unsigned c = 0; c < EFI_COLS; c++)
            e->st.cells[r][c] = (uint16_t)(' ' | e->st.attr << 8);
    e->st.row = e->st.col = 0;
    efi_con_redraw(e);
}

void efi_con_attr(GemuEfi *e, uint8_t attr) {
    e->st.attr = attr;
}

/* Moving the cursor redraws the cells it leaves and enters. */
static void efi_con_move(GemuEfi *e, unsigned row, unsigned col) {
    unsigned r0 = e->st.row, c0 = e->st.col;
    e->st.row = (uint16_t)row;
    e->st.col = (uint16_t)col;
    if (e->st.cursor_on) {
        efi_con_draw(e, r0, c0);
        efi_con_draw(e, row, col);
    }
}

void efi_con_goto(GemuEfi *e, unsigned row, unsigned col) {
    efi_con_move(e, row < EFI_ROWS ? row : EFI_ROWS - 1, col < EFI_COLS ? col : EFI_COLS - 1);
}

void efi_con_cursor(GemuEfi *e, bool on) {
    e->st.cursor_on = on;
    efi_con_draw(e, e->st.row, e->st.col);
}

static void efi_con_scroll(GemuEfi *e) {
    memmove(e->st.cells[0], e->st.cells[1], sizeof e->st.cells[0] * (EFI_ROWS - 1));
    for (unsigned c = 0; c < EFI_COLS; c++)
        e->st.cells[EFI_ROWS - 1][c] = (uint16_t)(' ' | e->st.attr << 8);
    efi_con_redraw(e);
}

static void efi_con_newline(GemuEfi *e) {
    if (e->st.row + 1u < EFI_ROWS) {
        efi_con_move(e, e->st.row + 1u, 0);
    } else {
        e->st.col = 0;
        efi_con_scroll(e);
    }
}

void efi_con_putc(GemuEfi *e, char ch) {
    unsigned char c = (unsigned char)ch;
    if (c == '\n') {
        efi_con_newline(e);
    } else if (c == '\r') {
        efi_con_move(e, e->st.row, 0);
    } else if (c == '\b') {
        if (e->st.col) efi_con_move(e, e->st.row, e->st.col - 1u);
    } else {
        e->st.cells[e->st.row][e->st.col] = (uint16_t)(c | e->st.attr << 8);
        efi_con_draw(e, e->st.row, e->st.col);
        if (e->st.col + 1u < EFI_COLS) efi_con_move(e, e->st.row, e->st.col + 1u);
        else efi_con_newline(e);
    }
}

void efi_con_puts(GemuEfi *e, const char *s) {
    while (*s) efi_con_putc(e, *s++);
}

void efi_con_printf(GemuEfi *e, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    efi_con_puts(e, buf);
}

void efi_con_line(GemuEfi *e, unsigned row, unsigned col, uint8_t attr, const char *text) {
    if (row >= EFI_ROWS) return;
    size_t n = strlen(text);
    for (unsigned c = col; c < EFI_COLS; c++) {
        unsigned char ch = c - col < n ? (unsigned char)text[c - col] : ' ';
        e->st.cells[row][c] = (uint16_t)(ch | attr << 8);
        efi_con_draw(e, row, c);
    }
}

bool gemu_efi_screen_row(const GemuEfi *e, unsigned row, char *buf, size_t len) {
    if (row >= EFI_ROWS || !len) return false;
    size_t n = 0;
    for (unsigned c = 0; c < EFI_COLS && n + 1 < len; c++)
        buf[n++] = (char)(e->st.cells[row][c] & 0xFF);
    while (n && buf[n - 1] == ' ') n--;
    buf[n] = '\0';
    return true;
}
