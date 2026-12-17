/*
 * The monitor's console as a text screen (vc_console.h), as QEMU draws its
 * "compatmonitor0" console: light grey on black, what was printed scrolling
 * up, the prompt and the line being typed at the bottom.
 */
#include "vc_console.h"
#include "gemu/monitor_vc.h"
#include "vgafont16.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINES_MAX   2000       /* lines of scrollback */
#define LINE_MAX_W  1024       /* a longer one is split */
#define INPUT_MAX   255

#define FG      0xFFC0C0C0u
#define BG      0xFF000000u
#define BLINK_MS 500

typedef struct { char *s; int n; } VcLine;

struct VcConsole {
    VcLine   lines[LINES_MAX];  /* ring of finished lines */
    int      first, count;
    char     cur[LINE_MAX_W];   /* the line being printed (no newline yet) */
    int      cur_n;
    uint64_t pos;               /* how far into the monitor's output */
    int      esc;               /* inside an escape sequence: 1 ESC, 2 ESC [ */

    char     input[INPUT_MAX + 1];
    int      input_n, caret;
    int      browse;            /* history line Up/Down is at; count = a new one */
    char     saved[INPUT_MAX + 1];   /* what was typed before browsing */

    int      scroll;            /* screen rows back from the bottom */
    int      last_rows;         /* for a page's worth */
    bool     dirty, cursor_on;
    uint32_t blink_at;
};

VcConsole *vc_console_new(void) {
    VcConsole *c = calloc(1, sizeof(*c));
    if (c) {
        c->browse = -1;
        c->dirty = true;
        c->cursor_on = true;
    }
    return c;
}

void vc_console_free(VcConsole *c) {
    if (!c) return;
    for (int i = 0; i < LINES_MAX; i++) free(c->lines[i].s);
    free(c);
}

/* ── What was printed ────────────────────────────────────────────────────── */

static void end_line(VcConsole *c) {
    int slot = (c->first + c->count) % LINES_MAX;
    if (c->count == LINES_MAX) {
        c->first = (c->first + 1) % LINES_MAX;   /* the oldest goes */
        c->count--;
    }
    VcLine *l = &c->lines[slot];
    char *s = realloc(l->s, (size_t)c->cur_n + 1);
    if (s) {
        memcpy(s, c->cur, (size_t)c->cur_n);
        s[c->cur_n] = '\0';
        l->s = s;
        l->n = c->cur_n;
    } else {
        l->n = 0;
    }
    c->count++;
    c->cur_n = 0;
    if (c->scroll) c->scroll++;   /* what's being read stays put */
}

static void put_char(VcConsole *c, char ch) {
    if (c->cur_n == LINE_MAX_W) end_line(c);
    c->cur[c->cur_n++] = ch;
}

static void feed(VcConsole *c, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (c->esc == 1) {                /* ESC x, or ESC [ ... final */
            c->esc = ch == '[' ? 2 : 0;
            continue;
        }
        if (c->esc == 2) {
            if (ch >= 0x40 && ch <= 0x7E) c->esc = 0;
            continue;
        }
        if (ch == 0x1B)      c->esc = 1;
        else if (ch == '\n') end_line(c);
        else if (ch == '\t') do put_char(c, ' '); while (c->cur_n % 8);
        else if (ch == '\b') { if (c->cur_n) c->cur_n--; }
        else if (ch >= 0xC0) put_char(c, '?');    /* a UTF-8 character: not in the font */
        else if (ch >= 0x20 && ch != 0x7F && ch < 0x80) put_char(c, (char)ch);
        /* \r, other controls and UTF-8 continuation bytes: nothing */
    }
}

bool vc_console_sync(VcConsole *c, uint32_t now_ms) {
    char buf[4096];
    size_t n;
    while ((n = gemu_monitor_vc_read(&c->pos, buf, sizeof(buf))) > 0) {
        feed(c, buf, n);
        c->dirty = true;
    }
    if (now_ms - c->blink_at >= BLINK_MS) {
        c->blink_at = now_ms;
        c->cursor_on = !c->cursor_on;
        c->dirty = true;
    }
    bool d = c->dirty;
    c->dirty = false;
    return d;
}

/* ── Typing ──────────────────────────────────────────────────────────────── */

static void touched(VcConsole *c) {
    c->scroll = 0;            /* typing shows the prompt */
    c->cursor_on = true;
    c->dirty = true;
}

static void set_input(VcConsole *c, const char *s) {
    snprintf(c->input, sizeof(c->input), "%s", s);
    c->input_n = c->caret = (int)strlen(c->input);
}

static void recall(VcConsole *c, int dir) {
    int n = gemu_monitor_vc_history_count();
    int b = c->browse < 0 ? n : c->browse;
    if (b == n && dir < 0) snprintf(c->saved, sizeof(c->saved), "%s", c->input);
    b += dir;
    if (b < 0 || b > n) return;
    c->browse = b;
    set_input(c, b < n ? gemu_monitor_vc_history(b) : c->saved);
}

void vc_console_key(VcConsole *c, VcKey key) {
    int page = c->last_rows > 2 ? c->last_rows - 1 : 1;
    switch (key) {
    case VC_KEY_SCROLL_UP:   c->scroll += 1;    c->dirty = true; return;
    case VC_KEY_SCROLL_DOWN: c->scroll -= 1;    break;
    case VC_KEY_PAGE_UP:     c->scroll += page; c->dirty = true; return;
    case VC_KEY_PAGE_DOWN:   c->scroll -= page; break;
    case VC_KEY_ENTER: {
        char line[INPUT_MAX + 1];
        memcpy(line, c->input, (size_t)c->input_n + 1);
        set_input(c, "");
        c->browse = -1;
        touched(c);
        gemu_monitor_vc_submit(line);
        return;
    }
    case VC_KEY_BACKSPACE:
        if (c->caret > 0) {
            memmove(c->input + c->caret - 1, c->input + c->caret, (size_t)(c->input_n - c->caret + 1));
            c->caret--;
            c->input_n--;
        }
        break;
    case VC_KEY_DELETE:
        if (c->caret < c->input_n) {
            memmove(c->input + c->caret, c->input + c->caret + 1, (size_t)(c->input_n - c->caret));
            c->input_n--;
        }
        break;
    case VC_KEY_LEFT:  if (c->caret > 0) c->caret--; break;
    case VC_KEY_RIGHT: if (c->caret < c->input_n) c->caret++; break;
    case VC_KEY_HOME:  c->caret = 0; break;
    case VC_KEY_END:   c->caret = c->input_n; break;
    case VC_KEY_UP:    recall(c, -1); break;
    case VC_KEY_DOWN:  recall(c, 1); break;
    case VC_KEY_KILL:  set_input(c, ""); break;
    }
    if (c->scroll < 0) c->scroll = 0;
    if (key != VC_KEY_SCROLL_DOWN && key != VC_KEY_PAGE_DOWN) touched(c);
    else c->dirty = true;
}

void vc_console_text(VcConsole *c, const char *utf8) {
    for (const unsigned char *u = (const unsigned char *)utf8; *u; u++) {
        if (*u >= 0x80 && *u < 0xC0) continue;               /* continuation */
        char ch = *u < 0x80 ? (char)*u : '?';
        if ((unsigned char)ch < 0x20 || ch == 0x7F || c->input_n >= INPUT_MAX) continue;
        memmove(c->input + c->caret + 1, c->input + c->caret, (size_t)(c->input_n - c->caret + 1));
        c->input[c->caret++] = ch;
        c->input_n++;
    }
    touched(c);
}

/* ── Drawing ─────────────────────────────────────────────────────────────── */

static int rows_of(int n, int cols) { return n <= 0 ? 1 : (n + cols - 1) / cols; }

static void draw_char(uint32_t *argb, int pitch, int col, int row, unsigned char ch, bool inverse) {
    const uint8_t *glyph = &vgafont16[ch * 16];
    uint32_t *p = argb + (size_t)row * VC_CHAR_H * pitch + (size_t)col * VC_CHAR_W;
    for (int y = 0; y < VC_CHAR_H; y++, p += pitch) {
        uint8_t bits = glyph[y];
        for (int x = 0; x < VC_CHAR_W; x++) {
            bool on = (bits & (0x80 >> x)) != 0;
            p[x] = on != inverse ? FG : BG;
        }
    }
}

/* Logical line i, 0 the oldest kept: the finished ones, then the one
 * being printed, then the prompt with what's typed. */
typedef struct { const char *s; int n; const char *s2; int n2; bool prompt; } Logical;

/* a partial line printed (no newline yet) has a row of its own, except
 * the password's "Password: ", which is typed after */
static bool cur_apart(const VcConsole *c) {
    return c->cur_n && !gemu_monitor_vc_reading_password();
}

static int logical_count(const VcConsole *c) { return c->count + cur_apart(c) + 1; }

static Logical logical(const VcConsole *c, int i, const char *prompt) {
    Logical l = {0};
    if (i < c->count) {
        const VcLine *ln = &c->lines[(c->first + i) % LINES_MAX];
        l.s = ln->s ? ln->s : "";
        l.n = ln->s ? ln->n : 0;
        return l;
    }
    if (i == c->count && cur_apart(c)) {
        l.s = c->cur;
        l.n = c->cur_n;
        return l;
    }
    /* the last: the prompt, then what's being typed; or "Password: " and
     * nothing (the password isn't shown) */
    l.prompt = true;
    if (gemu_monitor_vc_reading_password()) {
        l.s = c->cur;
        l.n = c->cur_n;
    } else {
        l.s = prompt;
        l.n = (int)strlen(prompt);
        l.s2 = c->input;
        l.n2 = c->input_n;
    }
    return l;
}

void vc_console_render(VcConsole *c, uint32_t *argb, int cols, int rows) {
    int pitch = cols * VC_CHAR_W;
    for (size_t i = 0, n = (size_t)pitch * rows * VC_CHAR_H; i < n; i++) argb[i] = BG;
    if (cols < 1 || rows < 1) return;
    c->last_rows = rows;
    const char *prompt = "(gemu) ";

    /* how far back there is to scroll */
    int total = 0;
    for (int i = 0; i < logical_count(c); i++) {
        Logical l = logical(c, i, prompt);
        total += rows_of(l.n + l.n2 + (l.prompt ? 1 : 0), cols);   /* (+1: the cursor's cell) */
    }
    int max_scroll = total > rows ? total - rows : 0;
    if (c->scroll > max_scroll) c->scroll = max_scroll;

    /* lines from the newest up, each wrapped, the screen's bottom row being
     * "scroll" rows above the last */
    int bottom = rows - 1 + c->scroll;   /* screen row of the last row drawn */
    if (total < rows) bottom = total - 1;   /* not full yet: from the top, as QEMU's */
    for (int i = logical_count(c) - 1; i >= 0 && bottom >= 0; i--) {
        Logical l = logical(c, i, prompt);
        int len = l.n + l.n2;
        int nrows = rows_of(len + (l.prompt ? 1 : 0), cols);
        int top = bottom - nrows + 1;
        for (int k = 0; k < len; k++) {
            int r = top + k / cols;
            if (r < 0 || r >= rows) continue;
            unsigned char ch = (unsigned char)(k < l.n ? l.s[k] : l.s2[k - l.n]);
            bool cur = l.prompt && c->cursor_on && k == l.n + (l.s2 ? c->caret : 0);
            draw_char(argb, pitch, k % cols, r, ch, cur);
        }
        if (l.prompt && c->cursor_on) {
            int k = l.n + (l.s2 ? c->caret : 0);
            if (k >= len) {                       /* the caret past the end */
                int r = top + k / cols;
                if (r >= 0 && r < rows) draw_char(argb, pitch, k % cols, r, ' ', true);
            }
        }
        bottom = top - 1;
    }
}
