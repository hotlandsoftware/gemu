/* The KIM-1's front panel as the window shows it - see kim1_panel.h. */
#include "kim1_panel.h"
#include <string.h>

/* ── Visual keypad layout (6 rows × 4 cols) for on-screen rendering ──────── */
static const uint32_t keypad_matrix[6][4] = {
    { KIM1_ACT_GO,  KIM1_ACT_ST,  KIM1_ACT_RS,  0             },
    { KIM1_ACT_AD,  KIM1_ACT_DA,  KIM1_ACT_PC,  KIM1_ACT_PLUS },
    { KIM1_ACT_C,   KIM1_ACT_D,   KIM1_ACT_E,   KIM1_ACT_F    },
    { KIM1_ACT_8,   KIM1_ACT_9,   KIM1_ACT_A,   KIM1_ACT_B    },
    { KIM1_ACT_4,   KIM1_ACT_5,   KIM1_ACT_6,   KIM1_ACT_7    },
    { KIM1_ACT_0,   KIM1_ACT_1,   KIM1_ACT_2,   KIM1_ACT_3    },
};

/* ── Key labels (for visual rendering) ──────────────────────────────────── */

static const char *key_labels[6][4] = {
    {"GO", "ST", "RS", "SST"},
    {"AD", "DA", "PC", "+" },
    {"C",  "D",  "E",  "F" },
    {"8",  "9",  "A",  "B" },
    {"4",  "5",  "6",  "7" },
    {"0",  "1",  "2",  "3" },
};

/* ── 5×7 bitmap font (7 bytes per char, MSB = leftmost pixel) ─────────────
 *
 * Characters: 0-9, A-F, +, and the letters in AD/DA/PC/GO/ST/RS.
 */

#define FONT_W  5
#define FONT_H  7

static const uint8_t font_data[128][FONT_H] = {
    ['0'] = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E},
    ['1'] = {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    ['2'] = {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},
    ['3'] = {0x0E, 0x11, 0x01, 0x06, 0x01, 0x11, 0x0E},
    ['4'] = {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},
    ['5'] = {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    ['6'] = {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},
    ['7'] = {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    ['8'] = {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},
    ['9'] = {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    ['A'] = {0x04, 0x0A, 0x11, 0x11, 0x1F, 0x11, 0x11},
    ['B'] = {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
    ['C'] = {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E},
    ['D'] = {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E},
    ['E'] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F},
    ['F'] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
    ['+'] = {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00},
    ['G'] = {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E},
    ['O'] = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E},
    ['P'] = {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
    ['R'] = {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
    ['S'] = {0x0E, 0x11, 0x10, 0x0E, 0x01, 0x11, 0x0E},
    ['T'] = {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
};

/* ── 7-segment segment geometry (scaled for KIM1_DIGIT_W=72, KIM1_DIGIT_H=110) */

static const struct { int x, y, w, h; } seg_rects[8] = {
    {12,   4, 48, 10},  /* a - top horizontal       */
    {58,  12,  8, 42},  /* b - top right vertical    */
    {58,  60,  8, 42},  /* c - bottom right vertical */
    {12, 100, 48, 10},  /* d - bottom horizontal     */
    { 6,  60,  8, 42},  /* e - bottom left vertical  */
    { 6,  12,  8, 42},  /* f - top left vertical     */
    {12,  52, 48, 10},  /* g - middle horizontal     */
    {66, 100,  8,  8},  /* dp - decimal point        */
};

/* ── Colours (0xAARRGGBB) ───────────────────────────────────────────────── */

/* The panel is drawn in colour indices (Kim1State.px); kim1_pal[] gives
 * their colours. */
enum {
    COLOUR_BG,          /* black front panel         */
    COLOUR_LIT,         /* bright red LED on         */
    COLOUR_OFF,         /* dim red LED off (visible) */
    COLOUR_KEY_BG,      /* key background            */
    COLOUR_KEY_BD,      /* key border                */
    COLOUR_KEY_LIT,     /* key pressed highlight     */
    COLOUR_KEY_TEXT,    /* key label text            */
};
const uint32_t kim1_pal[256] = {
    [COLOUR_BG]       = 0xFF000000u,
    [COLOUR_LIT]      = 0xFFFF2020u,
    [COLOUR_OFF]      = 0xFF301010u,
    [COLOUR_KEY_BG]   = 0xFF6A6A68u,
    [COLOUR_KEY_BD]   = 0xFF3F3F3Fu,
    [COLOUR_KEY_LIT]  = 0xFF8A7A50u,
    [COLOUR_KEY_TEXT] = 0xFFFFFFFFu,
};

/* ── Framebuffer helpers ────────────────────────────────────────────────── */

static void fill_rect(uint8_t *fb, int fb_w, int x, int y,
                      int w, int h, uint8_t colour) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > fb_w) w = fb_w - x;
    if (y + h > KIM1_FB_HEIGHT) h = KIM1_FB_HEIGHT - y;
    if (w <= 0 || h <= 0) return;
    for (int row = 0; row < h; row++)
        memset(fb + (y + row) * fb_w + x, colour, (size_t)w);
}

static void draw_rect_border(uint8_t *fb, int fb_w, int x, int y,
                             int w, int h, int t, uint8_t c) {
    fill_rect(fb, fb_w, x, y, w, t, c);             /* top    */
    fill_rect(fb, fb_w, x, y + h - t, w, t, c);     /* bottom */
    fill_rect(fb, fb_w, x, y + t, t, h - 2 * t, c); /* left   */
    fill_rect(fb, fb_w, x + w - t, y + t, t, h - 2 * t, c); /* right */
}

/* ── Font rendering ─────────────────────────────────────────────────────── */

static void draw_char_scaled(uint8_t *fb, int fb_w, int x, int y,
                             char ch, int scale, uint8_t colour) {
    int c = (int)(unsigned char)ch;
    if (c < 0 || c > 127 || scale <= 0) return;
    const uint8_t *bits = font_data[c];
    if (!bits[0] && !bits[1] && !bits[2] && !bits[3] &&
        !bits[4] && !bits[5] && !bits[6]) return;

    for (int row = 0; row < FONT_H; row++) {
        uint8_t b = bits[row];
        for (int col = 0; col < FONT_W; col++) {
            if (b & (0x10u >> col))
                fill_rect(fb, fb_w, x + col * scale, y + row * scale,
                          scale, scale, colour);
        }
    }
}

static void draw_text_scaled(uint8_t *fb, int fb_w, int x, int y,
                             const char *s, int scale, uint8_t colour) {
    while (*s) {
        draw_char_scaled(fb, fb_w, x, y, *s, scale, colour);
        x += (FONT_W + 1) * scale;
        s++;
    }
}

/* ── Keypad rendering ───────────────────────────────────────────────────── */

/* The keys (all, or those pressed or released since px_keys): each key's
 * pixels are its own, so one drawn again is as the whole panel drawn. */
static void draw_keypad(Kim1State *s, bool all) {
    uint8_t *fb = s->px;
    int fw = KIM1_FB_WIDTH;

    int kw = KIM1_KEY_W, kh = KIM1_KEY_H, kg = KIM1_KEY_GAP;
    int total_w = kw * KIM1_KEYPAD_COLS + kg * (KIM1_KEYPAD_COLS - 1);
    int ox = (KIM1_FB_WIDTH - total_w) / 2;
    int oy = KIM1_KEYPAD_Y;

    for (int row = 0; row < KIM1_KEYPAD_ROWS; row++) {
        for (int col = 0; col < KIM1_KEYPAD_COLS; col++) {
            const char *label = key_labels[row][col];
            if (!label) continue;

            int kx = ox + col * (kw + kg);
            int ky = oy + row * (kh + kg);

            uint32_t bit = keypad_matrix[row][col];
            bool pressed = bit && (s->keypad_held & bit);
            if (!all && pressed == (bit && (s->px_keys & bit))) continue;

            bool inactive = strcmp(label, "SST") == 0;
            uint8_t key_bg = inactive ? COLOUR_BG :
                              (pressed ? COLOUR_KEY_LIT : COLOUR_KEY_BG);

            fill_rect(fb, fw, kx + 5, ky + 5, kw - 10, kh - 10, key_bg);
            draw_rect_border(fb, fw, kx, ky, kw, kh, 5,
                             pressed ? COLOUR_KEY_LIT : COLOUR_KEY_BD);

            int scale = (strlen(label) >= 3) ? 4 : ((strlen(label) == 2) ? 5 : 6);
            int text_w = ((int)strlen(label) * FONT_W +
                         ((int)strlen(label) - 1)) * scale;
            int text_h = FONT_H * scale;
            int tx = kx + (kw - text_w) / 2;
            int ty = ky + (kh - text_h) / 2;
            draw_text_scaled(fb, fw, tx, ty, label, scale, COLOUR_KEY_TEXT);
        }
    }
}

uint32_t kim1_pointer_key(Kim1State *s) {
    if (!s->display) return 0;

    GemuPointerState ptr = gemu_display_get_pointer(s->display);
    if ((!ptr.button && !ptr.pressed) || ptr.x < 0 || ptr.y < 0)
        return 0;

    int kw = KIM1_KEY_W, kh = KIM1_KEY_H, kg = KIM1_KEY_GAP;
    int total_w = kw * KIM1_KEYPAD_COLS + kg * (KIM1_KEYPAD_COLS - 1);
    int ox = (KIM1_FB_WIDTH - total_w) / 2;
    int oy = KIM1_KEYPAD_Y;

    for (int row = 0; row < KIM1_KEYPAD_ROWS; row++) {
        for (int col = 0; col < KIM1_KEYPAD_COLS; col++) {
            uint32_t bit = keypad_matrix[row][col];
            if (!bit) continue;

            int kx = ox + col * (kw + kg);
            int ky = oy + row * (kh + kg);
            if (ptr.x >= kx && ptr.x < kx + kw &&
                ptr.y >= ky && ptr.y < ky + kh)
                return bit;
        }
    }

    return 0;
}

/* ── Framebuffer rendering ──────────────────────────────────────────────── */

/* px made to show seg_cache and keypad_held: the whole panel the first
 * time, then the digits and keys that changed (each digit's segments
 * cover the same pixels lit or not, and no two digits share any). */
void kim1_render_fb(Kim1State *s) {
    uint8_t *fb = s->px;
    int fw = KIM1_FB_WIDTH;
    bool all = !s->px_valid || s->px_keypad != s->has_keypad;

    if (all)   /* Clear background */
        memset(fb, COLOUR_BG, sizeof s->px);

    /* Segment patterns are cached from Port A/Port B writes in kim1_mem_write. */
    uint8_t segs[KIM1_NUM_DIGITS];
    for (int d = 0; d < KIM1_NUM_DIGITS; d++)
        segs[d] = s->seg_cache[d];

    /* ── 7-segment display ──────────────────────────────────────────── */

    int display_middle_gap = 24;
    int total_dw = (KIM1_DIGIT_W + KIM1_DIGIT_GAP) * KIM1_NUM_DIGITS -
                   KIM1_DIGIT_GAP + display_middle_gap;
    int dox = (KIM1_FB_WIDTH - total_dw) / 2;
    int doy = 10;

    for (int d = 0; d < KIM1_NUM_DIGITS; d++) {
        uint8_t pat = segs[d];
        if (!all && pat == s->px_segs[d]) continue;
        int dx = dox + d * (KIM1_DIGIT_W + KIM1_DIGIT_GAP);
        if (d >= 4)
            dx += display_middle_gap;

        for (int i = 0; i < 8; i++) {
            bool lit = (pat >> i) & 1u;
            fill_rect(fb, fw, dx + seg_rects[i].x, doy + seg_rects[i].y,
                      seg_rects[i].w, seg_rects[i].h,
                      lit ? COLOUR_LIT : COLOUR_OFF);
        }
    }

    /* ── Visual keypad ──────────────────────────────────────────────── */

    if (s->has_keypad && (all || s->keypad_held != s->px_keys))
        draw_keypad(s, all);

    if (all || s->keypad_held != s->px_keys ||
        memcmp(segs, s->px_segs, sizeof segs) != 0)
        s->fb_stale = true;
    memcpy(s->px_segs, segs, sizeof segs);
    s->px_keys = s->keypad_held;
    s->px_keypad = s->has_keypad;
    s->px_valid = true;
}

/* The panel in ARGB (fb), made from px when that changed. */
const uint32_t *kim1_fb(Kim1State *s) {
    kim1_render_fb(s);
    if (s->fb_stale) {
        for (int i = 0; i < KIM1_FB_WIDTH * KIM1_FB_HEIGHT; i++)
            s->fb[i] = kim1_pal[s->px[i]];
        s->fb_stale = false;
    }
    return s->fb;
}
