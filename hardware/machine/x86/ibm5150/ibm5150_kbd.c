/* The IBM 5150's keyboard: the interface on the board (scan codes shifted
 * into the 8255's port A, IRQ 1, the reset the BIOS does by holding the
 * clock line low), the host's keys as XT scan codes, and the monitor's
 * sendkey. */
#include "ibm5150_board.h"
#include "gemu/dev/state.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static void kb_update_irq(Ibm5150State *s) {
    gemu_line_set(s->kb_irq, s->kb_full && !(i8255_pc_port_b(s->ppi) & 0x80));
}

/* Shift the next byte into the PPI if the keyboard may send one. */
void ibm5150_kb_service(Ibm5150State *s) {
    if (s->kb_full || !kb_enabled(s) || s->cycles < s->kb_next_at) return;
    if (s->kb_reset_at) {
        if (s->cycles < s->kb_reset_at) return;
        s->kb_reset_at = 0;
        s->ppi->kb_data = 0xAA;
    } else if (s->kbq_len > 0) {
        s->ppi->kb_data = s->kbq[0];
        memmove(s->kbq, s->kbq + 1, (size_t)(s->kbq_len - 1));
        s->kbq_len--;
    } else {
        return;
    }
    s->kb_full = true;
    s->kb_next_at = s->cycles + KB_BYTE_GAP;
    kb_update_irq(s);
}

void ibm5150_kb_port_b_changed(Ibm5150State *s, uint8_t old, uint8_t val) {
    if ((old & 0x40) && !(val & 0x40))           /* clock pulled low */
        s->kb_clock_low_at = s->cycles;
    if (!(old & 0x40) && (val & 0x40) &&         /* clock released after a reset hold */
        s->cycles - s->kb_clock_low_at >= KB_RESET_HOLD) {
        s->kbq_len = 0;
        s->kb_reset_at = s->cycles + KB_RESET_REPLY;
    }
    if (val & 0x80) {                            /* clear: empty the shift register */
        s->kb_full = false;
        s->ppi->kb_data = 0;
    }
    kb_update_irq(s);
}

/* The keyboard as a board device: its queue and timing are its state. */
static bool kbd_init(GemuDevice *d) {
    Ibm5150State *s = machine_of(d);
    if (!(s->kb_irq = gemu_line_out(d, "irq"))) return false;
    GEMU_STATE_ARRAY(d, "queue", s->kbq);
    GEMU_STATE_VAR(d, "queued", s->kbq_len);
    GEMU_STATE_VAR(d, "full", s->kb_full);
    GEMU_STATE_VAR(d, "clock_low_at", s->kb_clock_low_at);
    GEMU_STATE_VAR(d, "reset_at", s->kb_reset_at);
    GEMU_STATE_VAR(d, "next_at", s->kb_next_at);
    GEMU_STATE_VAR(d, "port_b", s->port_b);
    return true;
}
/* After the PPI's reset (it's later in the tree): port B is 0 again. */
static void kbd_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    Ibm5150State *s = machine_of(d);
    s->kbq_len = 0;
    s->kb_full = false;
    s->kb_reset_at = s->kb_next_at = 0;
    s->port_b = i8255_pc_port_b(s->ppi);
    kb_update_irq(s);
}
const GemuDeviceType ibm5150_kbd_type = {
    .name = "ibm5150-keyboard", .desc = "IBM 5150 keyboard interface (scan codes into the PPI, IRQ 1)",
    .size = sizeof(Ibm5150State *), .init = kbd_init, .reset = kbd_reset,
};

/* ── Keyboard: XT scan code set 1, polled via gemu_display_is_key_held()
 * (the same full-keyboard pattern machine_pecom.c uses) since a PC
 * keyboard has far more keys than the 32-bit action-bitmask model fits. ── */

typedef struct { const char *name; uint8_t code; } XtKeyEnt;
static const XtKeyEnt XT_KEYMAP[] = {
    {"Escape",0x01},{"1",0x02},{"2",0x03},{"3",0x04},{"4",0x05},{"5",0x06},
    {"6",0x07},{"7",0x08},{"8",0x09},{"9",0x0A},{"0",0x0B},{"-",0x0C},{"=",0x0D},
    {"Backspace",0x0E},{"Tab",0x0F},
    {"Q",0x10},{"W",0x11},{"E",0x12},{"R",0x13},{"T",0x14},{"Y",0x15},{"U",0x16},
    {"I",0x17},{"O",0x18},{"P",0x19},{"[",0x1A},{"]",0x1B},{"Return",0x1C},
    {"Left Ctrl",0x1D},{"Right Ctrl",0x1D},
    {"A",0x1E},{"S",0x1F},{"D",0x20},{"F",0x21},{"G",0x22},{"H",0x23},{"J",0x24},
    {"K",0x25},{"L",0x26},{";",0x27},{"'",0x28},{"`",0x29},
    {"Left Shift",0x2A},{"\\",0x2B},
    {"Z",0x2C},{"X",0x2D},{"C",0x2E},{"V",0x2F},{"B",0x30},{"N",0x31},{"M",0x32},
    {",",0x33},{".",0x34},{"/",0x35},{"Right Shift",0x36},{"Keypad *",0x37},
    {"Left Alt",0x38},{"Right Alt",0x38},{"Space",0x39},{"CapsLock",0x3A},
    {"F1",0x3B},{"F2",0x3C},{"F3",0x3D},{"F4",0x3E},{"F5",0x3F},
    {"F6",0x40},{"F7",0x41},{"F8",0x42},{"F9",0x43},{"F10",0x44},
    {"Numlock",0x45},{"ScrollLock",0x46},
    {"Home",0x47},{"Up",0x48},{"PageUp",0x49},{"Keypad -",0x4A},
    {"Left",0x4B},{"Keypad 5",0x4C},{"Right",0x4D},{"Keypad +",0x4E},
    {"End",0x4F},{"Down",0x50},{"PageDown",0x51},{"Insert",0x52},{"Delete",0x53},
};
#define XT_KEYMAP_N ((int)(sizeof(XT_KEYMAP) / sizeof(XT_KEYMAP[0])))

void ibm5150_kb_scan(Ibm5150State *s) {
    bool now[128] = {0};
    for (int i = 0; i < XT_KEYMAP_N; i++)
        if (gemu_display_is_key_held(s->display, XT_KEYMAP[i].name))
            now[XT_KEYMAP[i].code] = true;
    /* Keys that changed together in one frame (common with VNC, which
     * delivers Shift and the letter back to back) are sent in the order a
     * typist produces them: releases before presses, and modifiers inside
     * ordinary keys - otherwise Shift+P can arrive as "p", or the key after
     * a shifted one gets shifted too. */
    static const uint8_t modifiers[] = { 0x1D, 0x2A, 0x36, 0x38 };
    for (int pass = 0; pass < 4; pass++) {
        bool want_mod  = pass == 1 || pass == 2;   /* 0: key up, 1: mod up, */
        bool want_down = pass >= 2;                /* 2: mod down, 3: key down */
        for (int code = 1; code < 128; code++) {
            if (now[code] == s->key_down[code]) continue;
            bool mod = memchr(modifiers, code, sizeof(modifiers)) != NULL;
            if (mod != want_mod || now[code] != want_down)
                continue;
            s->key_down[code] = now[code];
            if (s->kbq_len < (int)sizeof(s->kbq))
                s->kbq[s->kbq_len++] = (uint8_t)(now[code] ? code : (code | 0x80));
        }
    }
}

void ibm5150_kb_queue(Ibm5150State *s, uint8_t code) {
    if (s->kbq_len < (int)sizeof(s->kbq)) s->kbq[s->kbq_len++] = code;
}

/* Named keys for sendkey, using QEMU's names where it has them. */
static const XtKeyEnt SENDKEY_NAMES[] = {
    {"esc",0x01},{"backspace",0x0E},{"tab",0x0F},{"ret",0x1C},{"enter",0x1C},
    {"ctrl",0x1D},{"shift",0x2A},{"shift_r",0x36},{"alt",0x38},{"spc",0x39},
    {"space",0x39},{"caps_lock",0x3A},{"num_lock",0x45},{"scroll_lock",0x46},
    {"f1",0x3B},{"f2",0x3C},{"f3",0x3D},{"f4",0x3E},{"f5",0x3F},{"f6",0x40},
    {"f7",0x41},{"f8",0x42},{"f9",0x43},{"f10",0x44},{"home",0x47},{"up",0x48},
    {"pgup",0x49},{"left",0x4B},{"right",0x4D},{"end",0x4F},{"down",0x50},
    {"pgdn",0x51},{"insert",0x52},{"delete",0x53},{"minus",0x0C},{"equal",0x0D},
};

/* US layout: scan code for an ASCII character, and whether it needs shift. */
bool ibm5150_ascii_to_scan(char ch, uint8_t *code, bool *shift) {
    static const char unshifted[] = "\0\0" "1234567890-=\0\0" "qwertyuiop[]\0\0"
                                    "asdfghjkl;'`\0\\" "zxcvbnm,./";
    static const char shifted[]   = "\0\0" "!@#$%^&*()_+\0\0" "QWERTYUIOP{}\0\0"
                                    "ASDFGHJKL:\"~\0|" "ZXCVBNM<>?";
    if (ch == ' ') { *code = 0x39; *shift = false; return true; }
    for (unsigned i = 0; i < sizeof(unshifted) - 1; i++) {
        if (unshifted[i] && unshifted[i] == ch) { *code = (uint8_t)i; *shift = false; return true; }
        if (shifted[i]   && shifted[i]   == ch) { *code = (uint8_t)i; *shift = true;  return true; }
    }
    return false;
}

static bool sendkey_name(const char *name, uint8_t *code) {
    for (size_t i = 0; i < sizeof(SENDKEY_NAMES) / sizeof(SENDKEY_NAMES[0]); i++)
        if (strcasecmp(name, SENDKEY_NAMES[i].name) == 0) { *code = SENDKEY_NAMES[i].code; return true; }
    bool shift;
    return name[0] && !name[1] && ibm5150_ascii_to_scan((char)tolower((unsigned char)name[0]), code, &shift);
}

/* "ctrl-alt-delete": press each key in order, release in reverse.  Returns
 * false (queueing nothing) unless every part is a key name. */
static bool sendkey_combo(Ibm5150State *s, const char *tok) {
    uint8_t codes[8];
    int n = 0;
    for (const char *p = tok; *p; ) {
        const char *dash = strchr(p, '-');
        size_t len = dash ? (size_t)(dash - p) : strlen(p);
        char part[32];
        if (n == 8 || len == 0 || len >= sizeof(part)) return false;
        memcpy(part, p, len);
        part[len] = '\0';
        if (!sendkey_name(part, &codes[n])) return false;
        n++;
        p += len + (dash ? 1 : 0);
    }
    if (n == 0) return false;
    for (int i = 0; i < n; i++) ibm5150_kb_queue(s, codes[i]);
    for (int i = n - 1; i >= 0; i--) ibm5150_kb_queue(s, (uint8_t)(codes[i] | 0x80));
    return true;
}

GemuMonCmd ibm5150_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    Ibm5150State *s = ud;
    if (!*args) {
        gemu_monitor_printf(mon, "usage: sendkey <keys|text>...  e.g. sendkey ctrl-alt-delete, "
                                 "sendkey PRINT spc 2+2 ret\n");
        return GEMU_MON_NONE;
    }
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", args);
    for (char *tok = strtok(buf, " \t"); tok; tok = strtok(NULL, " \t")) {
        if (strlen(tok) > 1 && sendkey_combo(s, tok))   /* named key or combo */
            continue;
        for (const char *p = tok; *p; p++) {       /* literal text */
            uint8_t code; bool shift;
            if (!ibm5150_ascii_to_scan(*p, &code, &shift)) {
                gemu_monitor_printf(mon, "sendkey: can't type '%c'\n", *p);
                return GEMU_MON_NONE;
            }
            if (shift) ibm5150_kb_queue(s, 0x2A);
            ibm5150_kb_queue(s, code);
            ibm5150_kb_queue(s, (uint8_t)(code | 0x80));
            if (shift) ibm5150_kb_queue(s, 0xAA);
        }
    }
    return GEMU_MON_NONE;
}
