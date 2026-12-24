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

/* ── The screen's modes ─────────────────────────────────────────────── */

static const struct { uint16_t w, h; } efi_gfx_modes[EFI_GFX_MODES] = {
    { 640, 480 }, { GEMU_EFI_SCREEN_W, GEMU_EFI_SCREEN_H }, { 1024, 768 }, { 1280, 1024 },
};

unsigned efi_gfx_mode(const GemuEfi *e) {
    return e->st.gfx_mode && e->st.gfx_mode <= EFI_GFX_MODES ? e->st.gfx_mode - 1u
                                                            : EFI_GFX_DEFAULT;
}

void efi_gfx_size(unsigned mode, unsigned *w, unsigned *h) {
    if (mode >= EFI_GFX_MODES) mode = EFI_GFX_DEFAULT;
    *w = efi_gfx_modes[mode].w;
    *h = efi_gfx_modes[mode].h;
}

/* The row length is kept in the state: after a save state is loaded the
 * machine's frame buffer is already in the mode, and asking the platform
 * again would clear it. */
uint32_t *efi_gfx_pixels(GemuEfi *e, unsigned *stride) {
    *stride = e->st.gfx_stride ? e->st.gfx_stride : e->stride;
    return e->fb;
}

bool efi_gfx_set(GemuEfi *e, unsigned mode, bool redraw) {
    if (mode >= EFI_GFX_MODES || !e->p.screen) return false;
    unsigned stride = 0;
    uint32_t *fb = e->p.screen(e->p.ud, efi_gfx_modes[mode].w, efi_gfx_modes[mode].h, &stride);
    if (!fb) return false;
    e->fb = fb;
    e->stride = stride;
    e->st.gfx_mode = mode == EFI_GFX_DEFAULT ? 0 : (uint8_t)(mode + 1u);
    e->st.gfx_stride = (uint16_t)stride;
    if (redraw) efi_con_redraw(e);
    return true;
}

/* ── The console ──────────────────────────────────────────────────────── */

static void efi_con_draw(GemuEfi *e, unsigned row, unsigned col) {
    unsigned stride, w, h;
    uint32_t *fb = efi_gfx_pixels(e, &stride);
    if (!fb) return;
    efi_gfx_size(efi_gfx_mode(e), &w, &h);
    if ((col + 1u) * FONT_WIDTH > w || (row + 1u) * FONT_HEIGHT > h) return;
    uint16_t cell = e->st.cells[row][col];
    const uint8_t *glyph = vgafont16 + (cell & 0xFF) * FONT_HEIGHT;
    uint32_t fg = efi_palette[(cell >> 8) & 15], bg = efi_palette[(cell >> 12) & 15];
    bool cursor = e->st.cursor_on && row == e->st.row && col == e->st.col;
    uint32_t *px = fb + (size_t)row * FONT_HEIGHT * stride + (size_t)col * FONT_WIDTH;
    for (unsigned y = 0; y < FONT_HEIGHT; y++, px += stride) {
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

/* The console's size: ConOut's mode while an image runs, else the screen;
 * no more than the screen's mode holds. */
unsigned efi_con_cols(const GemuEfi *e) {
    unsigned w, h, n = e->st.cols && e->st.cols <= EFI_COLS ? e->st.cols : EFI_COLS;
    efi_gfx_size(efi_gfx_mode(e), &w, &h);
    return n < w / FONT_WIDTH ? n : w / FONT_WIDTH;
}
unsigned efi_con_rows(const GemuEfi *e) {
    unsigned w, h, n = e->st.rows && e->st.rows <= EFI_ROWS ? e->st.rows : EFI_ROWS;
    efi_gfx_size(efi_gfx_mode(e), &w, &h);
    return n < h / FONT_HEIGHT ? n : h / FONT_HEIGHT;
}

void efi_con_init(GemuEfi *e) {
    e->fb = NULL;
    efi_gfx_set(e, EFI_GFX_DEFAULT, false);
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
    unsigned rows = efi_con_rows(e), cols = efi_con_cols(e);
    efi_con_move(e, row < rows ? row : rows - 1, col < cols ? col : cols - 1);
}

void efi_con_cursor(GemuEfi *e, bool on) {
    e->st.cursor_on = on;
    efi_con_draw(e, e->st.row, e->st.col);
}

static void efi_con_scroll(GemuEfi *e) {
    unsigned rows = efi_con_rows(e);
    memmove(e->st.cells[0], e->st.cells[1], sizeof e->st.cells[0] * (rows - 1));
    for (unsigned c = 0; c < EFI_COLS; c++)
        e->st.cells[rows - 1][c] = (uint16_t)(' ' | e->st.attr << 8);
    efi_con_redraw(e);
}

static void efi_con_newline(GemuEfi *e) {
    if (e->st.row + 1u < efi_con_rows(e)) {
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
        if (e->st.col + 1u < efi_con_cols(e)) efi_con_move(e, e->st.row, e->st.col + 1u);
        else efi_con_newline(e);
    }
}

/* Unicode as the VGA font (code page 437) has it: box drawing, blocks,
 * arrows and Latin-1's letters; the rest as '?'. */
static const struct { uint16_t u; uint8_t c; } efi_cp437[] = {
    {0x2500, 0xC4}, {0x2502, 0xB3}, {0x250C, 0xDA}, {0x2510, 0xBF}, {0x2514, 0xC0},
    {0x2518, 0xD9}, {0x251C, 0xC3}, {0x2524, 0xB4}, {0x252C, 0xC2}, {0x2534, 0xC1},
    {0x253C, 0xC5}, {0x2550, 0xCD}, {0x2551, 0xBA}, {0x2552, 0xD5}, {0x2553, 0xD6},
    {0x2554, 0xC9}, {0x2555, 0xB8}, {0x2556, 0xB7}, {0x2557, 0xBB}, {0x2558, 0xD4},
    {0x2559, 0xD3}, {0x255A, 0xC8}, {0x255B, 0xBE}, {0x255C, 0xBD}, {0x255D, 0xBC},
    {0x255E, 0xC6}, {0x255F, 0xC7}, {0x2560, 0xCC}, {0x2561, 0xB5}, {0x2562, 0xB6},
    {0x2563, 0xB9}, {0x2564, 0xD1}, {0x2565, 0xD2}, {0x2566, 0xCB}, {0x2567, 0xCF},
    {0x2568, 0xD0}, {0x2569, 0xCA}, {0x256A, 0xD8}, {0x256B, 0xD7}, {0x256C, 0xCE},
    {0x2580, 0xDF}, {0x2584, 0xDC}, {0x2588, 0xDB}, {0x258C, 0xDD}, {0x2590, 0xDE},
    {0x2591, 0xB0}, {0x2592, 0xB1}, {0x2593, 0xB2}, {0x2190, 0x1B}, {0x2191, 0x18},
    {0x2192, 0x1A}, {0x2193, 0x19}, {0x25B2, 0x1E}, {0x25BA, 0x10}, {0x25BC, 0x1F},
    {0x25C4, 0x11}, {0x25A0, 0xFE}, {0x2022, 0x07}, {0x00A0, 0xFF}, {0x00A1, 0xAD},
    {0x00A2, 0x9B}, {0x00A3, 0x9C}, {0x00A5, 0x9D}, {0x00AA, 0xA6}, {0x00AB, 0xAE},
    {0x00AC, 0xAA}, {0x00B0, 0xF8}, {0x00B1, 0xF1}, {0x00B2, 0xFD}, {0x00B5, 0xE6},
    {0x00B7, 0xFA}, {0x00BA, 0xA7}, {0x00BB, 0xAF}, {0x00BC, 0xAC}, {0x00BD, 0xAB},
    {0x00BF, 0xA8}, {0x00C4, 0x8E}, {0x00C5, 0x8F}, {0x00C6, 0x92}, {0x00C7, 0x80},
    {0x00C9, 0x90}, {0x00D1, 0xA5}, {0x00D6, 0x99}, {0x00DC, 0x9A}, {0x00DF, 0xE1},
    {0x00E0, 0x85}, {0x00E1, 0xA0}, {0x00E2, 0x83}, {0x00E4, 0x84}, {0x00E5, 0x86},
    {0x00E6, 0x91}, {0x00E7, 0x87}, {0x00E8, 0x8A}, {0x00E9, 0x82}, {0x00EA, 0x88},
    {0x00EB, 0x89}, {0x00EC, 0x8D}, {0x00ED, 0xA1}, {0x00EE, 0x8C}, {0x00EF, 0x8B},
    {0x00F1, 0xA4}, {0x00F2, 0x95}, {0x00F3, 0xA2}, {0x00F4, 0x93}, {0x00F6, 0x94},
    {0x00F7, 0xF6}, {0x00F9, 0x97}, {0x00FA, 0xA3}, {0x00FB, 0x96}, {0x00FC, 0x81},
    {0x00FF, 0x98},
};

void efi_con_putc16(GemuEfi *e, uint16_t u) {
    if (u < 0x80) {
        if (u >= 0x20 || u == '\n' || u == '\r' || u == '\b') efi_con_putc(e, (char)u);
        return;
    }
    for (size_t i = 0; i < sizeof efi_cp437 / sizeof efi_cp437[0]; i++)
        if (efi_cp437[i].u == u) {
            efi_con_putc(e, (char)efi_cp437[i].c);
            return;
        }
    efi_con_putc(e, '?');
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
