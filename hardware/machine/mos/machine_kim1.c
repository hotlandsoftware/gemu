#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include "kim1.h"
#include "gemu/dev/space_cache.h"
#include "mos6502_dev.h"
#include "controller/m6530_dev.h"
#include "gemu/screendump.h"
#include "gemu/dev/device.h"
#include "gemu/dev/line.h"
#include "gemu/dev/option.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"
#include "gemu/dev/state.h"
#include "gemu/util.h"
#include "wozmon_rom.h"
#  include "hex_editor.h"
#include <SDL2/SDL.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#endif

static void kim1_reset_rriots(Kim1State *s);
static void kim1_nmi(Kim1State *s);   /* the ST key: the board's nmi line */
static uint8_t kim1_mem_read(uint16_t addr, void *ud);
static void kim1_mem_write(uint16_t addr, uint8_t val, void *ud);
static void kim1_update_monitor_display(Kim1State *s);
static void kim1_panel_command(Kim1State *s, uint8_t key);

static void kim1_hex_toggle(void *ud) {
    Kim1State *s = ud;
    if (!s->hex_editor) return;
    if (hex_editor_is_visible(s->hex_editor))
        hex_editor_hide(s->hex_editor);
    else
        hex_editor_show(s->hex_editor);
}

/* ── KIM-1 keypad action table ──────────────────────────────────────────── */

static const GemuActionDef kim1_actions[KIM1_NUM_ACTIONS] = {
    { "0",    KIM1_ACT_0,    "0" },
    { "1",    KIM1_ACT_1,    "1" },
    { "2",    KIM1_ACT_2,    "2" },
    { "3",    KIM1_ACT_3,    "3" },
    { "4",    KIM1_ACT_4,    "4" },
    { "5",    KIM1_ACT_5,    "5" },
    { "6",    KIM1_ACT_6,    "6" },
    { "7",    KIM1_ACT_7,    "7" },
    { "8",    KIM1_ACT_8,    "8" },
    { "9",    KIM1_ACT_9,    "9" },
    { "A",    KIM1_ACT_A,    "a" },
    { "B",    KIM1_ACT_B,    "b" },
    { "C",    KIM1_ACT_C,    "c" },
    { "D",    KIM1_ACT_D,    "d" },
    { "E",    KIM1_ACT_E,    "e" },
    { "F",    KIM1_ACT_F,    "f" },
    { "AD",   KIM1_ACT_AD,   "<" },
    { "DA",   KIM1_ACT_DA,   ">" },
    { "PC",   KIM1_ACT_PC,   "p" },
    { "+",    KIM1_ACT_PLUS, "+" },
    { "GO",   KIM1_ACT_GO,   "g" },
    { "ST",   KIM1_ACT_ST,   "s" },
    { "RS",   KIM1_ACT_RS,   "r" },
};

/* ── Hardware keyboard matrix (4 rows × 6 columns) ──────────────────────── *
 * Row selected by 74145 decoder (PB1-PB4 of the 6530-002): decoder values 0-3 = rows.
 * Columns read on PA0-PA5 (active-low when key pressed).
 *
 *        PA0      PA1      PA2      PA3      PA4       PA5
 * Row 0:  0        1        2        3        C         D
 * Row 1:  4        5        6        7        E         F
 * Row 2:  8        9        A        B        +        (nc)
 * Row 3: AD       DA       GO       ST       PC        RS
 */
static const uint32_t hw_keymap[4][6] = {
    { KIM1_ACT_0,  KIM1_ACT_1,  KIM1_ACT_2,  KIM1_ACT_3,  KIM1_ACT_C,    KIM1_ACT_D  },
    { KIM1_ACT_4,  KIM1_ACT_5,  KIM1_ACT_6,  KIM1_ACT_7,  KIM1_ACT_E,    KIM1_ACT_F  },
    { KIM1_ACT_8,  KIM1_ACT_9,  KIM1_ACT_A,  KIM1_ACT_B,  KIM1_ACT_PLUS, 0           },
    { KIM1_ACT_AD, KIM1_ACT_DA, KIM1_ACT_GO, KIM1_ACT_ST, KIM1_ACT_PC,   KIM1_ACT_RS },
};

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
static const uint32_t kim1_pal[256] = {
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

static uint32_t kim1_pointer_key(Kim1State *s) {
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

static int kim1_action_to_key_number(uint32_t bit) {
    switch (bit) {
    case KIM1_ACT_0:    return 0x00;
    case KIM1_ACT_1:    return 0x01;
    case KIM1_ACT_2:    return 0x02;
    case KIM1_ACT_3:    return 0x03;
    case KIM1_ACT_4:    return 0x04;
    case KIM1_ACT_5:    return 0x05;
    case KIM1_ACT_6:    return 0x06;
    case KIM1_ACT_7:    return 0x07;
    case KIM1_ACT_8:    return 0x08;
    case KIM1_ACT_9:    return 0x09;
    case KIM1_ACT_A:    return 0x0A;
    case KIM1_ACT_B:    return 0x0B;
    case KIM1_ACT_C:    return 0x0C;
    case KIM1_ACT_D:    return 0x0D;
    case KIM1_ACT_E:    return 0x0E;
    case KIM1_ACT_F:    return 0x0F;
    case KIM1_ACT_AD:   return 0x10;
    case KIM1_ACT_DA:   return 0x11;
    case KIM1_ACT_PLUS: return 0x12;
    case KIM1_ACT_GO:   return 0x13;
    case KIM1_ACT_PC:   return 0x14;
    default:            return -1;
    }
}

static void kim1_queue_keypress(Kim1State *s, uint32_t newly_pressed) {
    if (!newly_pressed || s->kim_key_pending)
        return;

    for (int i = 0; i < KIM1_NUM_ACTIONS; i++) {
        uint32_t bit = 1u << i;
        if (!(newly_pressed & bit))
            continue;

        int key = kim1_action_to_key_number(bit);
        if (key >= 0) {
            kim1_panel_command(s, (uint8_t)key);
        } else if (bit == KIM1_ACT_RS) {
            mos6502_reset(s->cpu);
            kim1_reset_rriots(s);
        } else if (bit == KIM1_ACT_ST) {
            if (s->kim_running_user)
                s->kim_saved_pc = s->cpu->PC;
            s->kim_running_user = false;
            kim1_nmi(s);
        }
        return;
    }
}

static uint32_t kim1_raw_key_to_action(uint32_t cp) {
    if (cp >= '0' && cp <= '9')
        return 1u << (cp - '0');
    if (cp >= 'a' && cp <= 'f')
        return 1u << (10 + cp - 'a');
    if (cp >= 'A' && cp <= 'F')
        return 1u << (10 + cp - 'A');
    switch (cp) {
    case '<': return KIM1_ACT_AD;
    case '>': return KIM1_ACT_DA;
    case 'p': case 'P': return KIM1_ACT_PC;
    case '+': return KIM1_ACT_PLUS;
    case 'g': case 'G': return KIM1_ACT_GO;
    case 's': case 'S': return KIM1_ACT_ST;
    case 'r': case 'R': return KIM1_ACT_RS;
    default: return 0;
    }
}

/* ── Cassette tape I/O ───────────────────────────────────────────────────── *
 *
 * KIM-1 binary tape format (used by DUMPT $1800 / LOADT $1873 routines):
 *   2A  ID  SAL SAH  EAL EAH  <data bytes>  2F  CHKL CHKH  04 04
 *
 * Checksum = SAL+SAH+EAL+EAH + sum(data) masked to 16 bits.
 * Parameters are read/written from RRIOT RAM at $17F5–$17F9.
 * On success: ram[$FA]=$00, ram[$FB]=$00.  On error: $FF, $FF.
 * PC is redirected to $1C4F (MONITR entry) after either op.
 */

#define TAPE_SAL  (s->rriot_002->ram[0x35])   /* $17F5 */
#define TAPE_SAH  (s->rriot_002->ram[0x36])   /* $17F6 */
#define TAPE_EAL  (s->rriot_002->ram[0x37])   /* $17F7 */
#define TAPE_EAH  (s->rriot_002->ram[0x38])   /* $17F8 */
#define TAPE_ID   (s->rriot_002->ram[0x39])   /* $17F9 */

static void tape_ok(Kim1State *s) {
    s->ram[0xFA] = 0x00;
    s->ram[0xFB] = 0x00;
}
static void tape_fail(Kim1State *s, const char *msg) {
    fprintf(stderr, "gemu-kim1: tape: %s\n", msg);
    s->ram[0xFA] = 0xFF;
    s->ram[0xFB] = 0xFF;
}

/* ── WAV cassette encode / decode ──────────────────────────────────────────
 *
 * KIM-1 FSK timing recovered from 6530-003 ROM ($199E short, $19C4 long):
 *   Short burst : 9 cycles,  126 µs half-period  → ~3968 Hz
 *   Long  burst : 6 cycles,  195 µs half-period  → ~2564 Hz
 *   Bit 0 = SSL  |  Bit 1 = SLL  (LSB-first)
 *   Sync leader : 100 × 0x16  then start marker 0x2A
 * On tape a bit is two runs, not three bursts: its short tone (two thirds
 * of the bit for a 0, one third for a 1), then its long tone, the next
 * bit's short tone after.  So the decoder reads a bit as a short run and
 * a long run and compares their lengths, and syncs as the ROM does: bit
 * by bit to a SYN ($16), then characters to the '*' ($2A).
 */

/* ---- encode helpers ---- */
static void kwav_w16(FILE *f, uint16_t v) { fputc(v&0xFF,f); fputc(v>>8,f); }
static void kwav_w32(FILE *f, uint32_t v) { kwav_w16(f,v&0xFFFFu); kwav_w16(f,v>>16); }

#define KWAV_SRATE  44100
#define KWAV_AMP    28000
#define KWAV_HP_S   6       /* short half-period (samples at 44100) */
#define KWAV_HP_L   9       /* long  half-period */
#define KWAV_CY_S   9       /* short burst cycles */
#define KWAV_CY_L   6       /* long  burst cycles */

static void kwav_burst_enc(FILE *f, int ncyc, int hp, int *pol)
{
    for (int h = 0; h < ncyc*2; h++) {
        int16_t s = (int16_t)(*pol * KWAV_AMP);
        for (int i = 0; i < hp; i++) kwav_w16(f, (uint16_t)s);
        *pol = -(*pol);
    }
}
static void kwav_enc_byte(FILE *f, uint8_t byte, int *pol)
{
    for (int b = 0; b < 8; b++) {
        kwav_burst_enc(f, KWAV_CY_S, KWAV_HP_S, pol);
        if ((byte >> b) & 1) {
            kwav_burst_enc(f, KWAV_CY_L, KWAV_HP_L, pol);
            kwav_burst_enc(f, KWAV_CY_L, KWAV_HP_L, pol);
        } else {
            kwav_burst_enc(f, KWAV_CY_S, KWAV_HP_S, pol);
            kwav_burst_enc(f, KWAV_CY_L, KWAV_HP_L, pol);
        }
    }
}

static bool path_ends_wav(const char *p)
{
    size_t n = strlen(p);
    if (n < 4) return false;
    const char *e = p + n - 4;
    return e[0]=='.' &&
           (e[1]=='w'||e[1]=='W') &&
           (e[2]=='a'||e[2]=='A') &&
           (e[3]=='v'||e[3]=='V');
}

static bool kim1_tape_save_wav(Kim1State *s)
{
    FILE *fp = fopen(s->cfg->tape_path, "wb");
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof(msg), "cannot write '%s': %s",
                 s->cfg->tape_path, strerror(errno));
        tape_fail(s, msg); return false;
    }
    uint16_t start = (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH << 8));
    uint16_t end   = (uint16_t)(TAPE_EAL | ((uint16_t)TAPE_EAH << 8));
    uint8_t  id    = TAPE_ID;
    uint16_t cksum = (uint16_t)(TAPE_SAL + TAPE_SAH + TAPE_EAL + TAPE_EAH);

    fwrite("RIFF",1,4,fp); long riff_pos = ftell(fp); kwav_w32(fp,0);
    fwrite("WAVE",1,4,fp);
    fwrite("fmt ",1,4,fp); kwav_w32(fp,16);
    kwav_w16(fp,1); kwav_w16(fp,1);               /* PCM, mono */
    kwav_w32(fp,KWAV_SRATE); kwav_w32(fp,KWAV_SRATE*2);
    kwav_w16(fp,2); kwav_w16(fp,16);              /* block align, bps */
    fwrite("data",1,4,fp); long data_pos = ftell(fp); kwav_w32(fp,0);
    long data_start = ftell(fp);

    int pol = 1;
    for (int i = 0; i < 100; i++) kwav_enc_byte(fp, 0x16, &pol);
    kwav_enc_byte(fp, 0x2A,      &pol);
    kwav_enc_byte(fp, id,        &pol);
    kwav_enc_byte(fp, TAPE_SAL,  &pol);
    kwav_enc_byte(fp, TAPE_SAH,  &pol);
    kwav_enc_byte(fp, TAPE_EAL,  &pol);
    kwav_enc_byte(fp, TAPE_EAH,  &pol);
    if (end >= start) {
        for (uint32_t a = start; a <= (uint32_t)end; a++) {
            uint8_t b = kim1_mem_read((uint16_t)a, s);
            cksum = (uint16_t)(cksum + b);
            kwav_enc_byte(fp, b, &pol);
        }
    }
    kwav_enc_byte(fp, 0x2F,         &pol);
    kwav_enc_byte(fp, cksum & 0xFF, &pol);
    kwav_enc_byte(fp, cksum >> 8,   &pol);
    kwav_enc_byte(fp, 0x04, &pol);
    kwav_enc_byte(fp, 0x04, &pol);

    uint32_t dsz = (uint32_t)(ftell(fp) - data_start);
    fseek(fp, data_pos,  SEEK_SET); kwav_w32(fp, dsz);
    fseek(fp, riff_pos,  SEEK_SET); kwav_w32(fp, 36 + dsz);
    fclose(fp);

    printf("gemu-kim1: tape SAVE $%04X-$%04X -> %s (WAV, %.1fs)\n",
           start, end, s->cfg->tape_path, (double)dsz / (KWAV_SRATE*2));
    tape_ok(s);
    return true;
}

/* ---- decode helpers ---- */
typedef struct {
    FILE    *fp;
    uint32_t sr;
    int      ch, bps;
    float    thresh;         /* S/L half-cycle threshold (samples) */
    float    hp_x, hp_y;    /* IIR DC-removal state */
    int      zx_sign;
    int      zx_n;
    int      pend_n, pend_t; /* half-cycles that began the next run */
    long     pend_len;
} KWavDec;

static bool kwav_open(KWavDec *d, FILE *fp)
{
    memset(d, 0, sizeof(*d));
    d->fp = fp;
    char tag[4]; unsigned char sb[4];

    if (fread(tag,1,4,fp)!=4 || memcmp(tag,"RIFF",4)) return false;
    fread(sb,1,4,fp); /* skip RIFF size */
    if (fread(tag,1,4,fp)!=4 || memcmp(tag,"WAVE",4)) return false;

    bool got_fmt = false;
    for (;;) {
        if (fread(tag,1,4,fp)!=4 || fread(sb,1,4,fp)!=4) break;
        uint32_t csz = (uint32_t)sb[0] | ((uint32_t)sb[1]<<8) |
                       ((uint32_t)sb[2]<<16) | ((uint32_t)sb[3]<<24);
        long cend = ftell(fp) + (long)csz;

        if (memcmp(tag,"fmt ",4)==0) {
            unsigned char fb[16];
            if (fread(fb,1,16,fp)!=16) return false;
            if ((fb[0]|(fb[1]<<8)) != 1) return false; /* PCM only */
            d->ch  = fb[2] | (fb[3]<<8);
            d->sr  = (uint32_t)fb[4] | ((uint32_t)fb[5]<<8) |
                     ((uint32_t)fb[6]<<16) | ((uint32_t)fb[7]<<24);
            d->bps = fb[14] | (fb[15]<<8);
            /* between the tones' half-cycles, 138 and 207 us (and the
             * encoder's, 136 and 204) */
            d->thresh = (float)(172.0 * (double)d->sr * 1e-6);
            got_fmt = true;
            fseek(fp, cend, SEEK_SET);
        } else if (memcmp(tag,"data",4)==0) {
            break;   /* fp now at first PCM byte */
        } else {
            fseek(fp, cend, SEEK_SET);
        }
    }
    return got_fmt && d->sr >= 11000 && (d->bps == 8 || d->bps == 16);
}

static bool kwav_sample(KWavDec *d, float *out)
{
    float raw;
    if (d->bps == 16) {
        int lo = fgetc(d->fp), hi = fgetc(d->fp);
        if (lo == EOF || hi == EOF) return false;
        raw = (float)(int16_t)((unsigned)lo | ((unsigned)(uint8_t)hi << 8)) / 32768.0f;
        for (int c = 1; c < d->ch; c++) { fgetc(d->fp); fgetc(d->fp); }
    } else {
        int v = fgetc(d->fp);
        if (v == EOF) return false;
        raw = ((float)v - 128.0f) / 128.0f;
        for (int c = 1; c < d->ch; c++) fgetc(d->fp);
    }
    float y = 0.9999f * (d->hp_y + raw - d->hp_x);
    d->hp_x = raw; d->hp_y = y; *out = y;
    return true;
}

/* Length of next half-cycle in samples, or -1 for EOF.  A little
 * hysteresis: noise about zero isn't a crossing.  (The sample that crosses
 * begins the next half-cycle.) */
static int kwav_half(KWavDec *d)
{
    float s;
    for (;;) {
        if (!kwav_sample(d, &s)) return -1;
        int sign = s > 0.02f ? 1 : s < -0.02f ? -1 : d->zx_sign;
        if (!sign) continue;
        if (!d->zx_sign) d->zx_sign = sign;
        if (sign != d->zx_sign) {
            int len = d->zx_n;
            d->zx_n = 1; d->zx_sign = sign;
            return len;
        }
        d->zx_n++;
    }
}

/* The next run of half-cycles of one kind: 'S' (short, ~3700 Hz) or 'L'
 * (long, ~2400 Hz), its length in samples in *len; 0 at EOF.  One or two
 * half-cycles of the other kind are noise, counted in the run; a third
 * ends it, and they begin the next. */
static int kwav_run(KWavDec *d, long *len)
{
    int cur = d->pend_n ? d->pend_t : 0, odd = 0;
    long n = d->pend_len, odd_len = 0;
    d->pend_n = 0;
    d->pend_len = 0;
    for (;;) {
        int hlen = kwav_half(d);
        if (hlen < 0) { *len = n + odd_len; return cur; }
        int t = ((float)hlen < d->thresh) ? 'S' : 'L';
        if (!cur) { cur = t; n = hlen; }
        else if (t == cur) { n += odd_len + hlen; odd = 0; odd_len = 0; }
        else {
            odd_len += hlen;
            if (++odd >= 3) {
                d->pend_n = odd; d->pend_t = t; d->pend_len = odd_len;
                *len = n;
                return cur;
            }
        }
    }
}

/* One bit: a short run, then a long one; 1 if the short is the shorter.
 * -1 at EOF. */
static int kwav_read_bit(KWavDec *d)
{
    long ls, ll;
    int t;
    do {
        t = kwav_run(d, &ls);
        if (!t) return -1;
    } while (t != 'S');
    if (!kwav_run(d, &ll)) return -1;
    return ls < ll;
}

/* Decode one byte (LSB first). Returns 0-255 or -1 for EOF. */
static int kwav_read_byte(KWavDec *d)
{
    int val = 0;
    for (int b = 0; b < 8; b++) {
        int bit = kwav_read_bit(d);
        if (bit < 0) return -1;
        val |= bit << b;
    }
    return val;
}

static bool kim1_tape_load_wav(Kim1State *s, FILE *fp)
{
    KWavDec d;
    if (!kwav_open(&d, fp)) {
        tape_fail(s, "WAV: not PCM or unsupported format");
        return false;
    }
    /* Sync as the ROM does: bits until the last eight are a SYN ($16),
     * then characters: SYNs, the start marker '*' ($2A); anything else,
     * sync again. */
    for (;;) {
        unsigned sr = 0;
        int nbits = 0, b;
        for (;;) {
            int bit = kwav_read_bit(&d);
            if (bit < 0) { tape_fail(s, "WAV: start marker not found"); return false; }
            sr = (sr >> 1) | ((unsigned)bit << 7);
            if (++nbits >= 8 && sr == 0x16) break;
        }
        do b = kwav_read_byte(&d); while (b == 0x16);
        if (b < 0) { tape_fail(s, "WAV: start marker not found"); return false; }
        if (b == 0x2A) break;
    }

    int r_id = kwav_read_byte(&d); if (r_id < 0) goto trunc;
    int r_sal= kwav_read_byte(&d); if (r_sal< 0) goto trunc;
    int r_sah= kwav_read_byte(&d); if (r_sah< 0) goto trunc;
    int r_eal= kwav_read_byte(&d); if (r_eal< 0) goto trunc;
    int r_eah= kwav_read_byte(&d); if (r_eah< 0) goto trunc;

    {
        uint8_t req_id = TAPE_ID;
        if (req_id!=0x00 && req_id!=0xFF && (uint8_t)r_id!=req_id) {
            tape_fail(s,"WAV: ID mismatch"); return false;
        }
        uint16_t fstart = (uint16_t)(r_sal | (r_sah<<8));
        uint16_t fend   = (uint16_t)(r_eal | (r_eah<<8));
        uint16_t load_at = (req_id==0xFF)
            ? (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH<<8)) : fstart;
        if (fend < fstart) { tape_fail(s,"WAV: bad address range"); return false; }

        uint16_t cksum = (uint16_t)(r_sal + r_sah + r_eal + r_eah);
        uint16_t size  = (uint16_t)(fend - fstart + 1);
        for (uint16_t i = 0; i < size; i++) {
            int b = kwav_read_byte(&d); if (b<0) goto trunc;
            cksum = (uint16_t)(cksum + b);
            kim1_mem_write((uint16_t)(load_at + i), (uint8_t)b, s);
        }
        int em = kwav_read_byte(&d);
        if (em != 0x2F) { tape_fail(s,"WAV: bad end marker"); return false; }
        int cl = kwav_read_byte(&d); if (cl<0) goto trunc;
        int ch = kwav_read_byte(&d); if (ch<0) goto trunc;
        if (cksum != (uint16_t)(cl|(ch<<8))) { tape_fail(s,"WAV: checksum mismatch"); return false; }

        printf("gemu-kim1: tape LOAD $%04X-$%04X ID=$%02X <- %s (WAV)\n",
               fstart, fend, (uint8_t)r_id, s->cfg->tape_path);
        tape_ok(s);
        return true;
    }
trunc:
    tape_fail(s,"WAV: file truncated"); return false;
}

static void kim1_tape_save(Kim1State *s) {
    if (!s->cfg->tape_path) {
        tape_fail(s, "no -tape FILE specified");
        return;
    }
    if (path_ends_wav(s->cfg->tape_path)) {
        (void)kim1_tape_save_wav(s);
        return;
    }

    uint16_t start = (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH << 8));
    uint16_t end   = (uint16_t)(TAPE_EAL | ((uint16_t)TAPE_EAH << 8));
    uint8_t  id    = TAPE_ID;

    if (end < start) {
        tape_fail(s, "end address < start address");
        return;
    }

    FILE *fp = fopen(s->cfg->tape_path, "wb");
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof(msg), "cannot write '%s': %s", s->cfg->tape_path, strerror(errno));
        tape_fail(s, msg);
        return;
    }

    uint16_t cksum = (uint16_t)(TAPE_SAL + TAPE_SAH + TAPE_EAL + TAPE_EAH);

    fputc(0x2A, fp);
    fputc(id,   fp);
    fputc(TAPE_SAL, fp);
    fputc(TAPE_SAH, fp);
    fputc(TAPE_EAL, fp);
    fputc(TAPE_EAH, fp);

    for (uint32_t a = start; a <= (uint32_t)end; a++) {
        uint8_t b = kim1_mem_read((uint16_t)a, s);
        fputc(b, fp);
        cksum = (uint16_t)(cksum + b);
    }

    fputc(0x2F,           fp);
    fputc(cksum & 0xFF,   fp);
    fputc(cksum >> 8,     fp);
    fputc(0x04, fp);
    fputc(0x04, fp);
    fclose(fp);

    printf("gemu-kim1: tape SAVE $%04X-$%04X ID=$%02X -> %s\n",
           start, end, id, s->cfg->tape_path);
    tape_ok(s);
}

static void kim1_tape_load(Kim1State *s) {
    if (!s->cfg->tape_path) {
        tape_fail(s, "no -tape FILE specified");
        return;
    }

    FILE *fp = fopen(s->cfg->tape_path, "rb");
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof(msg), "cannot read '%s': %s", s->cfg->tape_path, strerror(errno));
        tape_fail(s, msg);
        return;
    }
    /* auto-detect WAV by RIFF magic */
    {
        unsigned char mg[4];
        bool is_wav = fread(mg,1,4,fp)==4 && memcmp(mg,"RIFF",4)==0;
        rewind(fp);
        if (is_wav) { (void)kim1_tape_load_wav(s, fp); fclose(fp); return; }
    }

    int b;
    if ((b = fgetc(fp)) != 0x2A) { tape_fail(s, "bad start marker"); fclose(fp); return; }

    uint8_t file_id  = (uint8_t)fgetc(fp);
    uint8_t sal      = (uint8_t)fgetc(fp);
    uint8_t sah      = (uint8_t)fgetc(fp);
    uint8_t eal      = (uint8_t)fgetc(fp);
    uint8_t eah      = (uint8_t)fgetc(fp);
    if (feof(fp)) { tape_fail(s, "truncated header"); fclose(fp); return; }

    uint8_t req_id = TAPE_ID;
    if (req_id != 0x00 && req_id != 0xFF && req_id != file_id) {
        tape_fail(s, "ID mismatch");
        fclose(fp);
        return;
    }

    uint16_t file_start = (uint16_t)(sal | ((uint16_t)sah << 8));
    uint16_t file_end   = (uint16_t)(eal | ((uint16_t)eah << 8));
    /* ID=$FF: load at stored start address rather than file's */
    uint16_t load_at = (req_id == 0xFF)
        ? (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH << 8))
        : file_start;

    if (file_end < file_start) { tape_fail(s, "bad address range"); fclose(fp); return; }

    uint16_t cksum = (uint16_t)(sal + sah + eal + eah);
    uint16_t size  = (uint16_t)(file_end - file_start + 1);

    for (uint16_t i = 0; i < size; i++) {
        if ((b = fgetc(fp)) == EOF) { tape_fail(s, "truncated data"); fclose(fp); return; }
        uint8_t byte = (uint8_t)b;
        cksum = (uint16_t)(cksum + byte);
        kim1_mem_write((uint16_t)(load_at + i), byte, s);
    }

    if ((b = fgetc(fp)) != 0x2F) { tape_fail(s, "bad end marker"); fclose(fp); return; }

    uint8_t  chkl     = (uint8_t)fgetc(fp);
    uint8_t  chkh     = (uint8_t)fgetc(fp);
    uint16_t file_chk = (uint16_t)(chkl | ((uint16_t)chkh << 8));
    fclose(fp);

    if (cksum != file_chk) { tape_fail(s, "checksum mismatch"); return; }

    printf("gemu-kim1: tape LOAD $%04X-$%04X ID=$%02X <- %s\n",
           file_start, file_end, file_id, s->cfg->tape_path);
    tape_ok(s);
}

#undef TAPE_SAL
#undef TAPE_SAH
#undef TAPE_EAL
#undef TAPE_EAH
#undef TAPE_ID

static void kim1_set_a_nz(Kim1State *s, uint8_t v) {
    s->cpu->A = v;
    s->cpu->P = (uint8_t)((s->cpu->P & ~(MOS6502_P_N | MOS6502_P_Z))
             | (v == 0 ? MOS6502_P_Z : 0)
             | (v & 0x80u ? MOS6502_P_N : 0));
}

static void kim1_panel_refresh(Kim1State *s) {
    uint8_t data = kim1_mem_read(s->kim_panel_addr, s);
    s->ram[0xFB] = (uint8_t)(s->kim_panel_addr >> 8);
    s->ram[0xFA] = (uint8_t)s->kim_panel_addr;
    s->ram[0xF9] = data;
    kim1_update_monitor_display(s);
}

static void kim1_display_blank(Kim1State *s) {
    for (int i = 0; i < KIM1_NUM_DIGITS; i++)
        s->seg_cache[i] = 0;
}

static void kim1_panel_command(Kim1State *s, uint8_t key) {
    if (s->kim_running_user && key != 0x15 && key != 0x16)
        return;

    if (key <= 0x0F) {
        if (s->kim_address_mode) {
            s->kim_panel_addr = (uint16_t)((s->kim_panel_addr << 4) | key);
        } else {
            uint8_t data = (uint8_t)((kim1_mem_read(s->kim_panel_addr, s) << 4) | key);
            kim1_mem_write(s->kim_panel_addr, data, s);
        }
        kim1_panel_refresh(s);
        return;
    }

    switch (key) {
    case 0x10: /* AD */
        s->kim_address_mode = true;
        kim1_panel_refresh(s);
        break;
    case 0x11: /* DA */
        s->kim_address_mode = false;
        kim1_panel_refresh(s);
        break;
    case 0x12: /* + */
        s->kim_panel_addr++;
        kim1_panel_refresh(s);
        break;
    case 0x13: /* GO */
        s->kim_saved_pc = s->kim_panel_addr;
        s->cpu->PC = s->kim_panel_addr;
        s->kim_running_user = true;
        kim1_display_blank(s);
        break;
    case 0x14: /* PC */
        s->kim_panel_addr = s->kim_saved_pc;
        s->kim_address_mode = true;
        kim1_panel_refresh(s);
        break;
    default:
        break;
    }
}

/* ── Framebuffer rendering ──────────────────────────────────────────────── */

/* px made to show seg_cache and keypad_held: the whole panel the first
 * time, then the digits and keys that changed (each digit's segments
 * cover the same pixels lit or not, and no two digits share any). */
static void kim1_render_fb(Kim1State *s) {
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
static const uint32_t *kim1_fb(Kim1State *s) {
    kim1_render_fb(s);
    if (s->fb_stale) {
        for (int i = 0; i < KIM1_FB_WIDTH * KIM1_FB_HEIGHT; i++)
            s->fb[i] = kim1_pal[s->px[i]];
        s->fb_stale = false;
    }
    return s->fb;
}

static void kim1_present(Kim1State *s);   /* below: it renders the core screen */

/* ── 6530 timer helpers ─────────────────────────────────────────────────── */

/* The 6530s' IRQ outputs are wired-OR onto the CPU's IRQ (lines: see
 * "The core machine"). */

/* 6530-002 port A: the keypad's columns (PA0-PA5, active low) for the row
 * the 74145 decoder selects from PB1-PB4 (values 0-3); PA7 is the TTY's
 * break line, high when idle. */
static uint8_t kim1_keypad_read(void *ud) {
    Kim1State *s = ud;
    uint8_t in = 0xFFu;
    int dec = (s->rriot_002->pb >> 1) & 0x0F;
    if (dec <= 3) {
        for (int col = 0; col < 6; col++) {
            uint32_t bit = hw_keymap[dec][col];
            if (bit && (s->keypad_held & bit))
                in &= (uint8_t)~(1u << col);
        }
    }
    return in;
}

/* Port B inputs read low on both chips. */
static uint8_t kim1_rriot_pb_read(void *ud) {
    (void)ud;
    return 0;
}

/* 6530-002 PA: segment data for the digit PB1-PB4 selects through the
 * 74145 (values 4-9 are LEDs 1-6). */
static void kim1_segments_write(void *ud, uint8_t val) {
    Kim1State *s = ud;
    int dec = (s->rriot_002->pb >> 1) & 0x0F;
    if (dec >= 4 && dec <= 9) {
        s->seg_cache[dec - 4] = val;
        s->display_dirty = true;
    }
}
/* 6530-002 PB: a new digit selected latches the current PA into it. */
static void kim1_digit_select(void *ud, uint8_t val) {
    Kim1State *s = ud;
    int dec = (val >> 1) & 0x0F;
    if (dec >= 4 && dec <= 9) {
        s->seg_cache[dec - 4] = s->rriot_002->pa;
        s->display_dirty = true;
    }
}

/* The 6530 RAM at $1780-$17FF: -003's at $1780, -002's at $17C0. */
static uint8_t *kim1_rriot_ram(Kim1State *s, uint16_t a) {
    return a < 0x17C0u ? &s->rriot_003->ram[a - 0x1780u]
                       : &s->rriot_002->ram[a - 0x17C0u];
}

/* ── 6530 RRIOT reset state ─────────────────────────────────────────────── */

static void kim1_reset_rriots(Kim1State *s) {
    s->keypad_prev = 0;
    s->kim_key_pending = false;
    s->kim_key_number = 0x15u;
    s->kim_address_mode = true;
    s->kim_panel_addr = 0x0000u;
    s->kim_saved_pc = 0x0000u;
    s->kim_running_user = false;

    s->rriot_003->read_pb = kim1_rriot_pb_read;
    s->rriot_003->ud = s;
    s->rriot_002->read_pa = kim1_keypad_read;
    s->rriot_002->read_pb = kim1_rriot_pb_read;
    s->rriot_002->write_pa = kim1_segments_write;
    s->rriot_002->write_pb = kim1_digit_select;
    s->rriot_002->ud = s;
    m6530_reset(s->rriot_003);
    m6530_reset(s->rriot_002);

    /* The monitor's setup runs as traps, so leave the chips as it would:
     * 6530-002 PB0=1 (TTY idle high) with PB0-PB5 outputs.  Both timer
     * flags start set, so the monitor's first BIT $1747 spin exits instead
     * of waiting for a timer that hasn't been started. */
    s->rriot_002->pb = 0x01u;
    s->rriot_002->ddrb = 0x3Fu;
    s->rriot_003->irq_flag = true;
    s->rriot_002->irq_flag = true;   /* (not loaded through C-F: no IRQ) */
    kim1_panel_refresh(s);
}

static uint8_t kim1_hex_to_segments(uint8_t v) {
    static const uint8_t segs[16] = {
        0x3Fu, /* 0: a b c d e f     */
        0x06u, /* 1: b c             */
        0x5Bu, /* 2: a b d e g       */
        0x4Fu, /* 3: a b c d g       */
        0x66u, /* 4: b c f g         */
        0x6Du, /* 5: a c d f g       */
        0x7Du, /* 6: a c d e f g     */
        0x07u, /* 7: a b c           */
        0x7Fu, /* 8: a b c d e f g   */
        0x6Fu, /* 9: a b c d f g     */
        0x77u, /* A: a b c e f g     */
        0x7Cu, /* b: c d e f g       */
        0x39u, /* C: a d e f         */
        0x5Eu, /* d: b c d e g       */
        0x79u, /* E: a d e f g       */
        0x71u, /* F: a e f g         */
    };
    return segs[v & 0x0Fu];
}

static void kim1_update_monitor_display(Kim1State *s) {
    uint8_t fb = s->ram[0xFB];
    uint8_t fa = s->ram[0xFA];
    uint8_t f9 = s->ram[0xF9];

    s->seg_cache[0] = kim1_hex_to_segments(fb >> 4);
    s->seg_cache[1] = kim1_hex_to_segments(fb);
    s->seg_cache[2] = kim1_hex_to_segments(fa >> 4);
    s->seg_cache[3] = kim1_hex_to_segments(fa);
    s->seg_cache[4] = kim1_hex_to_segments(f9 >> 4);
    s->seg_cache[5] = kim1_hex_to_segments(f9);
    s->display_dirty = true;
}

/* ── Memory callbacks ────────────────────────────────────────────────────── */

#define KIM1_HZ        1000000u   /* the CPU's clock */
#define KIM1_FRAME_HZ  60u        /* host frames */

/* ── The core machine (stage M4) ─────────────────────────────────────────────
 * board (kim1-board): the 1 KB RAM, the ROMs, expansion RAM, the display's
 * segments and the panel's high-level monitor state; cpu (mos6502): the
 * CPU and the machine's executor at 1 MHz; riot003, riot002 (m6530): the
 * two RRIOTs, their irqs wire-ORed onto the CPU's; the board's "nmi" line
 * (the ST key) to the CPU's.
 * The bus, "program" (16 bits).  The RRIOTs and ROM decode A12-A0 only, so
 * in every 8K block, at priority 2: -003's I/O at +$1700, -002's at +$1740,
 * their RAM at +$1780 and +$17C0, and the ROM page at +$1800 (a handler:
 * the reads carry the monitor's traps, the writes are dropped).  Expansion
 * RAM ($0400 up, all 16 bits) at priority 1; the 1 KB RAM at $0000 and,
 * at priority 0 under expansion RAM, at the start of every other 8K block.
 * Anything else reads $00. */
typedef struct Kim1Core {
    GemuMachine *machine;
    GemuDevice  *board, *cpu, *riot003, *riot002;
    GemuSpace   *bus;
    GemuSpaceCache       cache;
    GemuLine    *nmi;
    GemuScreen  *screen;
} Kim1Core;

/* To the window, unless it shows this already: colour indices where it
 * takes them, ARGB (the core screen) otherwise. */
static void kim1_present(Kim1State *s) {
    if (s->shown_valid && s->shown_keys == s->keypad_held &&
        !memcmp(s->shown_segs, s->seg_cache, sizeof s->shown_segs))
        return;
    if (gemu_display_can_render_indexed(s->display)) {
        kim1_render_fb(s);
        gemu_display_render_indexed(s->display, s->px, kim1_pal, 0xFFu,
                                    KIM1_FB_WIDTH, KIM1_FB_HEIGHT);
    } else {
        const GemuBitmap *b = gemu_screen_render(s->core->screen);
        gemu_display_render(s->display, b->pix, b->width, b->height);
    }
    memcpy(s->shown_segs, s->seg_cache, sizeof s->shown_segs);
    s->shown_keys = s->keypad_held;
    s->shown_valid = true;
}

static uint8_t kim1_mem_read(uint16_t addr, void *ud) {
    Kim1State *s = ud;
    gemu_monitor_check_read(s->monitor, addr);
    return gemu_space_cache_read8(&s->core->cache, addr);
}

/* The ROM page ($1800-$1FFF in every 8K block): the 6530s' ROMs, with the
 * monitor's routines trapped as the CPU reads their first bytes.  A trap
 * hands the CPU a NOP and sets PC: the CPU goes on from there, so it must
 * be the first byte of an instruction (the routine's RTS, mostly). */
static uint8_t kim1_rom_r8(void *ud, uint64_t off) {
    Kim1State *s = ud;
    uint16_t a = (uint16_t)(0x1800u + off);
    if (a == 0x1F1Fu) {
        if (!s->kim_running_user)
            kim1_update_monitor_display(s);
        s->cpu->PC = 0x1F45u;   /* SCANDS's JMP AK */
        return 0xEAu;
    }
    if (a == 0x1EFEu) {
        kim1_set_a_nz(s, s->kim_key_pending ? 0xFFu : 0x00u);
        s->cpu->PC = 0x1F18u;   /* AK's RTS */
        return 0xEAu;
    }
    if (a == 0x1F6Au) {
        kim1_set_a_nz(s, s->kim_key_pending ? s->kim_key_number : 0x15u);
        s->kim_key_pending = false;
        s->cpu->PC = 0x1F90u;   /* GETKEY's RTS */
        return 0xEAu;
    }
    /* DUMPT: CPU about to execute at $1800 - save memory block to tape */
    if (a == 0x1800u) {
        kim1_tape_save(s);
        s->cpu->PC = 0x1C4Fu;
        return 0xEAu;
    }
    /* LOADT: CPU about to execute at $1873 - load tape into memory */
    if (a == 0x1873u) {
        kim1_tape_load(s);
        s->cpu->PC = 0x1C4Fu;
        return 0xEAu;
    }
    /* OUTCH: CPU about to execute at $1EA0 - output char in A to serial terminal */
    if (s->serial && a == 0x1EA0u) {
        s->serial->write_byte(s->serial->ud, s->cpu->A);
        s->cpu->PC = 0x1ED3u;   /* skip to OUTCH's RTS */
        return 0xEAu;
    }
    /* GETCH: CPU about to execute at $1E5A - read char from serial terminal (blocking) */
    if (s->serial && a == 0x1E5Au) {
        while (!s->serial->key_available(s->serial->ud)) {
            s->serial->poll(s->serial->ud);
            if (s->serial->should_quit(s->serial->ud)) break;
            if (s->display) {
                gemu_display_poll(s->display);
                if (gemu_display_should_quit(s->display)) break;
                kim1_present(s);
            }
            gemu_sleep_ms(1);
        }
        kim1_set_a_nz(s, s->serial->read_byte(s->serial->ud));
        s->cpu->PC = 0x1E87u;   /* skip to GETCH's RTS */
        return 0xEAu;
    }
    if (a < 0x1C00u) return s->rom_003[a - 0x1800u];
    return s->rom_002[a - 0x1C00u];
}
static void kim1_rom_w8(void *ud, uint64_t off, uint8_t val) { (void)ud; (void)off; (void)val; }
static bool kim1_rom_peek(void *ud, uint64_t off, uint8_t *v) {
    const Kim1State *s = ud;
    *v = off < 0x400u ? s->rom_003[off] : s->rom_002[off - 0x400u];
    return true;
}
static const GemuHandlers kim1_rom_handlers = { .r8 = kim1_rom_r8, .w8 = kim1_rom_w8,
                                               .peek8 = kim1_rom_peek };

static bool kim1_bus_build(Kim1State *s) {
    Kim1Core *c = s->core;
    if (!(c->bus = gemu_space_new(c->machine, "program", 16, 8, GEMU_LITTLE_ENDIAN)))
        return false;
    c->cache.space = c->bus;
    gemu_space_set_unmapped(c->bus, 0, NULL, NULL, NULL);
    bool ok = true;
    for (uint32_t base = 0; base < 0x10000u && ok; base += 0x2000u) {
        ok = gemu_space_map(c->bus, base + 0x1700u, 0x40, &gemu_m6530_io, c->riot003, 2, 0) &&
             gemu_space_map(c->bus, base + 0x1740u, 0x40, &gemu_m6530_io, c->riot002, 2, 0) &&
             gemu_space_map_ram(c->bus, base + 0x1780u, 0x40, s->rriot_003->ram, 0, 2) &&
             gemu_space_map_ram(c->bus, base + 0x17C0u, 0x40, s->rriot_002->ram, 0, 2) &&
             gemu_space_map(c->bus, base + 0x1800u, 0x800, &kim1_rom_handlers, s, 2, 0) &&
             gemu_space_map_ram(c->bus, base, 0x400, s->ram, 0, base ? 0 : 2);
    }
    if (ok && s->ext_ram)
        ok = gemu_space_map_ram(c->bus, 0x0400u, s->ext_ram_top - 0x0400u, s->ext_ram, 0, 1) != NULL;
    return ok;
}

static void kim1_mem_write(uint16_t addr, uint8_t val, void *ud) {
    Kim1State *s = ud;
    gemu_monitor_check_write(s->monitor, addr);
    gemu_space_cache_write8(&s->core->cache, addr, val);
}

/* ── Monitor ─────────────────────────────────────────────────────────────── */

/* Memory view, decoded like kim1_mem_read() but side-effect free: board RAM
 * (and its mirrors), expansion RAM, 6530 RAM and ROM.  The 6530 RRIOT I/O
 * and timer registers ($1700-$177F and mirrors) return false, and the
 * monitor-ROM trap addresses read as their plain ROM bytes. */
static bool kim1_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    Kim1State *s = ud;
    if (addr > 0xFFFF) return false;
    uint16_t a = (uint16_t)(addr & 0x1FFFu);
    if (a >= KIM1_U2_BASE && a < KIM1_U2_BASE + 0x0080u) return false;
    if (a >= 0x1780u && a < 0x1800u) { *val = *kim1_rriot_ram(s, a); return true; }
    if (a >= 0x1800u) {
        *val = a < 0x1C00u ? s->rom_003[a - 0x1800u] : s->rom_002[a - 0x1C00u];
        return true;
    }
    if (addr < 0x0400u) { *val = s->ram[addr]; return true; }
    if (s->ext_ram && addr < s->ext_ram_top) { *val = s->ext_ram[addr - 0x0400u]; return true; }
    if (a < 0x0400u) { *val = s->ram[a]; return true; }
    return false;
}

/* Writes go to RAM only (board, expansion, 6530 RAM); not ROM or I/O. */
static bool kim1_mon_write(void *ud, uint64_t addr, uint8_t val) {
    Kim1State *s = ud;
    if (addr > 0xFFFF) return false;
    uint16_t a = (uint16_t)(addr & 0x1FFFu);
    if (a >= KIM1_U2_BASE && a < KIM1_U2_BASE + 0x0080u) return false;
    if (a >= 0x1780u && a < 0x1800u) { *kim1_rriot_ram(s, a) = val; return true; }
    if (a >= 0x1800u) return false;
    if (addr < 0x0400u) { s->ram[addr] = val; return true; }
    if (s->ext_ram && addr < s->ext_ram_top) { s->ext_ram[addr - 0x0400u] = val; return true; }
    if (a < 0x0400u) { s->ram[a] = val; return true; }
    return false;
}

static void kim1_mon_cpu_state(void *ud, char *buf, size_t len) {
    const Kim1State *s = ud;
    mos6502_format_state(s->cpu, buf, len);
}

static GemuMonCmd kim1_cmd_hexeditor(GemuMonitor *mon, const char *args, void *ud) {
    Kim1State *s = ud;
    (void)args;
    if (!s->hex_editor) {
        gemu_monitor_printf(mon, "hexeditor: not available with this display\n");
        return GEMU_MON_NONE;
    }
    kim1_hex_toggle(s);
    return GEMU_MON_NONE;
}

/* ── ROM loading ─────────────────────────────────────────────────────────── */

static bool load_rom_file(const char *path, uint8_t *dest, size_t expected,
                           const char *label) {
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "gemu-kim1: cannot find '%s' (%s)\n", path, label);
        return false;
    }
    if ((size_t)st.st_size != expected) {
        fprintf(stderr, "gemu-kim1: '%s' is %ld bytes, expected %zu (%s)\n",
                path, (long)st.st_size, expected, label);
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "gemu-kim1: cannot open '%s'\n", path);
        return false;
    }
    if (fread(dest, 1, expected, f) != expected) {
        fprintf(stderr, "gemu-kim1: short read on '%s'\n", path);
        fclose(f);
        return false;
    }
    fclose(f);
    return true;
}

static bool load_roms(Kim1State *s) {
    if (s->cfg->n_roms < 2) {
        fprintf(stderr, "gemu-kim1: need both 6530-002.bin and 6530-003.bin\n"
                        "  Use: -rom 0x1800:6530-003.bin -rom 0x1C00:6530-002.bin\n"
                        "  Or point at ROM directory: -rom /path/to/kim1/roms/\n");
        return false;
    }

    bool got_002 = false, got_003 = false;
    for (int i = 0; i < s->cfg->n_roms; i++) {
        uint32_t addr = s->cfg->roms[i].addr & 0xFFFFu;
        const char *path = s->cfg->roms[i].path;

        /* the 6530-003 (tape) at $1800, the 6530-002 (the monitor, with
         * the vectors) at $1C00 */
        if (addr == 0x1800u) {
            if (!load_rom_file(path, s->rom_003, 1024, "6530-003"))
                return false;
            got_003 = true;
            printf("gemu-kim1: 6530-003 loaded @ $1800 <- %s\n", path);
            gemu_monitor_register_rom(s->monitor, 0x1800u, 1024, path);
        } else if (addr == 0x1C00u) {
            if (!load_rom_file(path, s->rom_002, 1024, "6530-002"))
                return false;
            got_002 = true;
            printf("gemu-kim1: 6530-002 loaded @ $1C00 <- %s\n", path);
            gemu_monitor_register_rom(s->monitor, 0x1C00u, 1024, path);
        }
    }

    if (!got_003) fprintf(stderr, "gemu-kim1: missing 6530-003.bin at $1800\n");
    if (!got_002) fprintf(stderr, "gemu-kim1: missing 6530-002.bin at $1C00\n");
    if (!got_002 || !got_003) return false;

    gemu_monitor_register_rom(s->monitor, 0xFC00u, 1024, "6530-002 (vector mirror)");
    return true;
}

/* ── The core machine's devices, state, executor and screen (stage M4) ── */

static void kim1_board_describe(GemuDevice *d, char *buf, size_t len) {
    const Kim1State *s = *(Kim1State **)d->priv;
    snprintf(buf, len, "1 KB RAM%s; display %02X %02X %02X %02X %02X %02X\n"
             "panel: %s mode, address %04X%s%s",
             s->ext_ram ? " + expansion" : "",
             s->seg_cache[0], s->seg_cache[1], s->seg_cache[2], s->seg_cache[3],
             s->seg_cache[4], s->seg_cache[5],
             s->kim_address_mode ? "address" : "data", s->kim_panel_addr,
             s->kim_key_pending ? ", a key waiting" : "",
             s->kim_running_user ? ", running a program" : "");
}

static const GemuDeviceType kim1_board_type = {
    .name = "kim1-board", .desc = "KIM-1 board (RAM, ROM, LED display, keypad)",
    .size = sizeof(Kim1State *), .describe = kim1_board_describe,
};

#define B(field) ok &= GEMU_STATE_MEMBER(d, "", s, field)
/* The board's state: the RAM, the display's segments, the panel's
 * high-level monitor (key, mode, address, the program's PC), expansion RAM.
 * Not saved: the ROMs (loaded; WozMon patched in), the host's keys this
 * frame, the frame buffer (drawn from the rest). */
static bool kim1_board_state(Kim1State *s, GemuDevice *d) {
    bool ok = true;
    B(ram); B(seg_cache);
    B(kim_key_pending); B(kim_key_number); B(kim_address_mode); B(kim_panel_addr);
    B(kim_saved_pc); B(kim_running_user);
    if (s->ext_ram) ok &= gemu_state_add(d, "ext_ram", s->ext_ram, 1, s->ext_ram_top - 0x0400u);
    return ok;
}
#undef B

static void kim1_step_insn(Kim1State *s);
static bool kim1_stop_before(void *ud) {
    Kim1State *s = ud;
    return gemu_monitor_check_exec(s->monitor, s->cpu->PC);
}
static void kim1_insn(void *ud) { kim1_step_insn(ud); }
static bool kim1_stop_after(void *ud) {
    return gemu_monitor_is_paused(((Kim1State *)ud)->monitor);
}
static uint64_t kim1_cycles(void *ud) { return ((Kim1State *)ud)->cpu->cycle_count; }

/* The panel as a core screen (board's "screen", 520x960): the LED digits
 * and the keypad, drawn when the screen is rendered. */
static void kim1_screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip) {
    Kim1State *s = ud;
    const uint32_t *fb = kim1_fb(s);
    for (int y = clip->y0; y < clip->y1; y++)
        memcpy(bmp->pix + (size_t)y * (size_t)bmp->stride, fb + (size_t)y * KIM1_FB_WIDTH,
               KIM1_FB_WIDTH * sizeof(uint32_t));
}

static bool kim1_screendump(void *ud, const char *path) {
    Kim1State *s = ud;
    const GemuBitmap *b = gemu_screen_render(s->core->screen);
    (void)b;   /* the update drew s->fb, the same pixels */
    return gemu_screendump_argb(path, kim1_fb(s), KIM1_FB_WIDTH, KIM1_FB_HEIGHT);
}

static bool kim1_core_build(Kim1State *s) {
    Kim1Core *c = s->core = calloc(1, sizeof *c);
    if (!c || !(c->machine = gemu_machine_new("kim1")))
        return false;
    /* -M settings: to the parts the XML marks settings="yes" (stage H2) */
    if (!gemu_machine_set_settings(c->machine, s->cfg->machine_opts))
        return false;
    static const char *const variant[] = { "6502", "2a03", "2a07", "6501", "6507" };
    char cpu_opts[32];
    snprintf(cpu_opts, sizeof cpu_opts, "variant=%s", variant[s->cfg->cpu]);
    bool ok = (c->board = gemu_device_add(c->machine, &kim1_board_type, "board", NULL, NULL)) &&
              (c->cpu = gemu_device_add(c->machine, &gemu_mos6502_type, "cpu", NULL, cpu_opts)) &&
              (c->riot003 = gemu_device_add(c->machine, &gemu_m6530_type, "riot003", NULL, NULL)) &&
              (c->riot002 = gemu_device_add(c->machine, &gemu_m6530_type, "riot002", NULL, NULL));
    if (ok) {
        *(Kim1State **)c->board->priv = s;
        ok = kim1_board_state(s, c->board);
    }
    if (!ok) {
        fprintf(stderr, "gemu-kim1: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    bool inited = gemu_machine_init(c->machine);
    if (inited) {
        s->cpu = gemu_mos6502(c->cpu);
        s->rriot_003 = gemu_m6530(c->riot003);
        s->rriot_002 = gemu_m6530(c->riot002);
        s->cpu->mem_read  = kim1_mem_read;
        s->cpu->mem_write = kim1_mem_write;
        s->cpu->mem_ud    = s;
        gemu_m6530_set_cycles(c->riot003, kim1_cycles, s);
        gemu_m6530_set_cycles(c->riot002, kim1_cycles, s);
    }
    GemuMos6502Hooks h = { .stop_before = kim1_stop_before, .insn = kim1_insn,
                           .stop_after = kim1_stop_after, .ud = s };
    ok = inited && kim1_bus_build(s) &&
         gemu_line_connect(gemu_line_find_out(c->riot003, "irq"), c->cpu, "irq", 0) &&
         gemu_line_connect(gemu_line_find_out(c->riot002, "irq"), c->cpu, "irq", 0) &&
         (c->nmi = gemu_line_out(c->board, "nmi")) && gemu_line_connect(c->nmi, c->cpu, "nmi", 0) &&
         gemu_mos6502_exec(c->cpu, KIM1_HZ, &h) &&
         (c->screen = gemu_screen_new(c->board, "screen")) &&
         gemu_screen_set_size(c->screen, KIM1_FB_WIDTH, KIM1_FB_HEIGHT);
    if (ok)
        gemu_screen_set_update(c->screen, kim1_screen_update, s);
    if (!ok || !gemu_machine_start(c->machine)) {
        fprintf(stderr, "gemu-kim1: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    gemu_monitor_attach_machine(s->monitor, c->machine, "program");
    return true;
}

static void kim1_nmi(Kim1State *s) { gemu_line_pulse(s->core->nmi); }

static void kim1_core_free(Kim1State *s) {
    if (!s->core) return;
    gemu_machine_free(s->core->machine);
    free(s->core);
    s->core = NULL;
}

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

Kim1State *kim1_create(const MosConfig *cfg) {
    Kim1State *s = calloc(1, sizeof(*s));
    if (!s) return NULL;

    s->cfg        = cfg;
    s->has_keypad = true;  /* always show visual keypad; it's the primary UI */
    s->monitor    = gemu_monitor_create();
    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = kim1_mon_read, .write = kim1_mon_write, .ud = s,
        .addr_bits = 16, .big_endian = false });
    gemu_monitor_set_cpu_state_cb(s->monitor, kim1_mon_cpu_state, s);
    gemu_monitor_bind(s->monitor, "hexeditor", kim1_cmd_hexeditor, s);

    if (!load_roms(s)) {
        gemu_monitor_destroy(s->monitor);
        free(s);
        return NULL;
    }

    if (cfg->want_wozmon) {
        /* Patch EWoz KIM monitor (WozMon) into unused tail of the 6530-003 ROM ($1800) */
        const uint32_t off = WOZMON_LOAD_ADDR - 0x1800u; /* = 0x2A0 = 672 */
        if (off + WOZMON_SIZE <= sizeof(s->rom_003)) {
            memcpy(s->rom_003 + off, wozmon_rom, WOZMON_SIZE);
            printf("gemu-kim1: wozmon patched into 6530-003 @ $%04X\n",
                   WOZMON_LOAD_ADDR);
        } else {
            fprintf(stderr, "gemu-kim1: wozmon does not fit in 6530-003 ROM\n");
        }
    }

    if (gemu_display_wanted(cfg->display_type)) {
        GemuDisplayGtkExtras gtk_extras = {
            .monitor       = s->monitor,
            .hex_toggle_cb = kim1_hex_toggle,
            .hex_toggle_ud = s,
        };
        s->display = gemu_display_create(cfg->display_type,
            &(GemuDisplayConfig){
                .fb_width    = KIM1_FB_WIDTH,
                .fb_height   = KIM1_FB_HEIGHT,
                .scale       = cfg->display_scale,
                /* the panel's natural size, unless -scale was given */
                .window_width  = cfg->display_scale ? 0 : KIM1_PRESENT_WIDTH,
                .window_height = cfg->display_scale ? 0 : KIM1_PRESENT_HEIGHT,
                .renderer    = cfg->display_renderer,
                .actions     = kim1_actions,
                .n_actions   = KIM1_NUM_ACTIONS,
                .ini_section = "kim-keypad",
                .no_rebind   = true,
                .gtk         = &gtk_extras,
            });
        if (!s->display)
            fprintf(stderr, "gemu-kim1: failed to create display window\n");
        else
            gemu_monitor_set_input_reset_cb(s->monitor,
                                            gemu_display_reset_input_bindings_ud,
                                            s->display);
    }

    /* Expansion RAM: covers $0400–(mem_size-1), $2000+ without KIM-1 mirroring */
    if (cfg->mem_size > 0x0400u) {
        uint32_t top = cfg->mem_size < 0x10000u ? cfg->mem_size : 0xFFFFu;
        s->ext_ram = calloc(1, top - 0x0400u);
        if (s->ext_ram) {
            s->ext_ram_top = top;
            printf("gemu-kim1: expansion RAM %u KB ($0400-$%04X)\n",
                   (top - 0x0400u) / 1024u, top - 1u);
        }
    }

    if (!kim1_core_build(s)) {
        kim1_destroy(s);
        return NULL;
    }
    gemu_monitor_set_screendump_cb(s->monitor, kim1_screendump, s);

    {   /* for the display in use (none with -display none or curses) */
        HexRegion kim1_regions[6] = {
            { "RAM ($0000-$03FF)",      s->ram,      sizeof(s->ram),      false, 0x0000u },
            { "6530-003 RAM ($1780)",   s->rriot_003->ram, sizeof(s->rriot_003->ram), false, 0x1780u },
            { "6530-002 RAM ($17C0)",   s->rriot_002->ram, sizeof(s->rriot_002->ram), false, 0x17C0u },
            { "ROM 6530-003 ($1800)",   s->rom_003,  sizeof(s->rom_003),  true,  0x1800u },
            { "ROM 6530-002 ($1C00)",   s->rom_002,  sizeof(s->rom_002),  true,  0x1C00u },
        };
        int n_regions = 5;
        if (s->ext_ram) {
            /* Cap the hex editor's view of expansion RAM to 4 KB - plenty
             * for hand-scrolling, and keeps startup allocation bounded. */
            size_t hex_sz = s->ext_ram_top - 0x0400u;
            if (hex_sz > 4096u) hex_sz = 4096u;
            kim1_regions[n_regions++] = (HexRegion){
                "Expansion RAM ($0400+)", s->ext_ram, hex_sz, false, 0x0400u
            };
        }
        s->hex_editor = hex_editor_create(cfg->display_type, kim1_regions, n_regions);
    }

    kim1_reset_rriots(s);
    s->serial = cfg->serial;
    s->display_dirty = true;

    mos6502_reset(s->cpu);
    if (cfg->has_start_addr)
        s->cpu->PC = cfg->start_addr;
    return s;
}

void kim1_destroy(Kim1State *s) {
    kim1_core_free(s);
    hex_editor_destroy(s->hex_editor);
    gemu_display_destroy(s->display);
    gemu_monitor_destroy(s->monitor);
    free(s->ext_ram);
    free(s);
}

/* ── Run loop ────────────────────────────────────────────────────────────── */


/* Execute one CPU instruction and advance the RRIOT timers with it. */
static void kim1_step_insn(Kim1State *s) {
    mos6502_step(s->cpu);
    gemu_m6530_tick(s->core->riot003);
    gemu_m6530_tick(s->core->riot002);
}

void kim1_run(Kim1State *s, const MosConfig *cfg) {
    gemu_monitor_start(s->monitor);

    bool quit = false;
    while (!quit) {

        /* Serial terminal must poll first: it batch-collects SDL events and
         * pushes non-terminal events back so gemu_display_poll sees them. */
        if (s->serial) {
            s->serial->poll(s->serial->ud);
            if (s->serial->should_quit(s->serial->ud))
                quit = true;
        }

        s->keypad_held = 0;
        if (s->display) {
            uint32_t held = gemu_display_poll(s->display) | kim1_pointer_key(s);
            uint32_t raw_pressed = 0;
            uint32_t cp;
            while ((cp = gemu_display_pop_raw_key(s->display)) != 0)
                raw_pressed |= kim1_raw_key_to_action(cp);
            /* Drain chars forwarded by the terminal (SDL_TEXTINPUT events that
             * could not be pushed back via SDL_PushEvent on SDL3-compat). */
            if (s->serial && s->serial->pop_forwarded)
                while ((cp = s->serial->pop_forwarded(s->serial->ud)) != 0)
                    raw_pressed |= kim1_raw_key_to_action(cp);
            if (held != s->keypad_held) s->display_dirty = true;
            s->keypad_held = held;
            kim1_queue_keypress(s, (held & ~s->keypad_prev) | raw_pressed);
            s->keypad_prev = held;
            if (gemu_display_should_quit(s->display))
                quit = true;
            if (gemu_display_reset_requested(s->display)) {
                gemu_display_clear_flags(s->display);
                mos6502_reset(s->cpu);
                kim1_reset_rriots(s);
            }
        }

        GemuMonCmd cmd;
        while ((cmd = gemu_monitor_poll(s->monitor)) != GEMU_MON_NONE) {
            if      (cmd == GEMU_MON_QUIT)   { if (cfg->no_shutdown) gemu_monitor_shutdown_or_pause(s->monitor, true); else { quit = true; break; } }
            else if (cmd == GEMU_MON_RESET) {
                mos6502_reset(s->cpu);
                kim1_reset_rriots(s);
            }
            else if (cmd == GEMU_MON_STEP) {
                for (uint32_t n = gemu_monitor_step_count(s->monitor); n; n--)
                    kim1_step_insn(s);
            }
        }
        if (quit) break;
        gemu_display_set_paused(s->display, gemu_monitor_is_paused(s->monitor));

        bool paused = gemu_monitor_is_paused(s->monitor);
        GemuMachine *m = s->core->machine;
        if (!paused) {   /* 1/60 s of machine time (the cpu device's executor) */
            gemu_machine_run_until(m, gemu_machine_time(m) + GEMU_SEC(1) / KIM1_FRAME_HZ);
            gemu_screen_frame_begin(s->core->screen);
        }


        if (s->display && s->display_dirty) {
            s->display_dirty = false;
            kim1_present(s);
        }

        hex_editor_refresh(s->hex_editor);

        /* Pace to the machine's time; paused, a frame's delay. */
        if (!paused) {
            gemu_machine_pace(m, 0);
        } else {
            gemu_machine_pace_reset(m);
            gemu_sleep_ms(1000u / KIM1_FRAME_HZ);
        }
    }

    printf("gemu-kim1: %llu cycles, %llu instructions\n",
           (unsigned long long)s->cpu->cycle_count,
           (unsigned long long)s->cpu->insn_count);

    gemu_monitor_stop(s->monitor);
    (void)cfg;
}
