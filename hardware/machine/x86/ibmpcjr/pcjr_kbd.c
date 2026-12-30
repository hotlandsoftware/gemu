/* The IBM PCjr's keyboard: its serial stream into the board (the start
 * bit's edge latched onto NMI through the register at A0h, the bits on the
 * 8255's PC6 for the BIOS to time on PIT channel 1), the host's keys and
 * the monitor's sendkey (xt_keys.c).  The keyboard is taken as on its
 * cable: no infrared link. */
#include "pcjr_board.h"
#include "xt_keys.h"
#include "gemu/dev/state.h"
#include <stdio.h>
#include <string.h>

/* The keyboard's bits, in CPU clocks: each bit two halves of 220 us, the
 * BIOS's 263 clocks of PIT channel 1 (in mode 3, which counts by two:
 * KBDNMI's 526).  A byte is a start bit, eight data bits (LSB first) and
 * parity, a 1 sent high then low, a 0 low then high; the line idles low. */
#define KB_HALF  (263u * 4u)
#define KB_BIT   (2u * KB_HALF)
#define KB_FRAME (10u * KB_BIT)
#define KB_GAP   (PCJR_CPU_HZ / 1000u)      /* between bytes, after the BIOS is done */

/* ── A0h: NMI enable and the keyboard's latch ─────────────────────────────── */

static void nmi_update(PcjrState *s) {
    bool line = s->nmi_latch && (s->nmi_reg & 0x80);
    if (line && !s->nmi_line) s->cpu.nmi_pending = true;
    s->nmi_line = line;
    gemu_line_set(s->nmi_latch_out, s->nmi_latch);
}

static uint8_t nmi_r(void *ud, uint64_t o) {
    PcjrState *s = ud;
    (void)o;
    s->nmi_latch = false;                        /* reading A0h clears the latch */
    nmi_update(s);
    return 0xFF;
}
static bool nmi_peek(void *ud, uint64_t o, uint8_t *v) { (void)ud; (void)o; *v = 0xFF; return true; }
static void nmi_w(void *ud, uint64_t o, uint8_t v) {
    PcjrState *s = ud;
    (void)o;
    s->nmi_reg = v;
    s->pit->external = (v & 0x20) ? 0x2 : 0;    /* PIT 1 counts PIT 0's cycles */
    nmi_update(s);
}
const GemuHandlers pcjr_nmi_io = { .r8 = nmi_r, .w8 = nmi_w, .peek8 = nmi_peek };

void pcjr_nmi_state(PcjrState *s, GemuDevice *board) {
    GEMU_STATE_VAR(board, "nmi_reg", s->nmi_reg);
    GEMU_STATE_VAR(board, "nmi_latch", s->nmi_latch);
    GEMU_STATE_VAR(board, "nmi_line", s->nmi_line);
    GEMU_STATE_VAR(board, "nmi_pending", s->cpu.nmi_pending);
}
void pcjr_nmi_reset(PcjrState *s) {
    s->nmi_reg = 0;
    s->nmi_latch = s->nmi_line = false;
    s->cpu.nmi_pending = false;
    if (s->pit) s->pit->external = 0;
    gemu_line_set(s->nmi_latch_out, false);
}
void pcjr_nmi_post_load(PcjrState *s) {
    s->pit->external = (s->nmi_reg & 0x20) ? 0x2 : 0;
    gemu_line_set(s->nmi_latch_out, s->nmi_latch);
}

/* ── The keyboard's line ──────────────────────────────────────────────────── */

/* The data line now. */
static bool kb_level(const PcjrState *s) {
    if (!s->tx_active) return false;
    uint64_t t = s->cycles - s->tx_start;
    if (t >= KB_FRAME) return false;
    unsigned k = (unsigned)(t / KB_BIT);
    bool second = t % KB_BIT >= KB_HALF;
    bool bit;
    if (k == 0) bit = true;                                  /* start */
    else if (k <= 8) bit = (s->tx_byte >> (k - 1)) & 1;
    else bit = !(__builtin_popcount(s->tx_byte) & 1);         /* odd parity */
    return bit != second;
}

/* The next byte goes out when the BIOS can take it: the last one's NMI
 * handled (the latch read clear) and NMI enabled.  A real keyboard sends
 * regardless, and the BIOS loses what comes while it isn't listening; here
 * nothing typed is lost. */
static bool kb_can_send(const PcjrState *s) {
    return !s->tx_active && s->kbq_len > 0 && !s->nmi_latch && (s->nmi_reg & 0x80);
}

/* After the board's clocks moved on: the line as it is now (the 8255
 * reads it after a catch-up), the frame's end, the next byte's start. */
void pcjr_kb_service(PcjrState *s) {
    if (s->tx_active && s->cycles - s->tx_start >= KB_FRAME) {
        s->tx_active = false;
        s->kb_next_at = s->tx_start + KB_FRAME + KB_GAP;
    }
    if (kb_can_send(s) && s->cycles >= s->kb_next_at) {
        s->tx_byte = s->kbq[0];
        memmove(s->kbq, s->kbq + 1, (size_t)--s->kbq_len);
        s->tx_start = s->cycles;
        s->tx_active = true;
        s->nmi_latch = true;                     /* the start bit's edge */
        nmi_update(s);
    }
    gemu_line_set(s->kb_data, kb_level(s));
}

uint64_t pcjr_kb_quiet(const PcjrState *s) {
    if (s->tx_active) return s->tx_start + KB_FRAME - s->cycles;
    if (kb_can_send(s)) return s->kb_next_at > s->cycles ? s->kb_next_at - s->cycles : 0;
    return UINT64_MAX;
}

/* ── The host's keys and sendkey ──────────────────────────────────────────── *
 *
 * The 62-key keyboard sends the 83-key codes for the keys it has, and the
 * BIOS (KEY62_INT) takes the 83-key board's others straight, so F1-F10 and
 * the keypad are sent as themselves; Fn is its own code. */

static void kb_queue(void *ud, uint8_t code) {
    PcjrState *s = ud;
    if (s->kbq_len < (int)sizeof s->kbq) s->kbq[s->kbq_len++] = code;
}

void pcjr_kb_scan(PcjrState *s) { xt_keys_scan(s->display, s->key_down, kb_queue, s); }

static const XtKeyName PCJR_KEYS[] = { {"fn", 0x54} };

GemuMonCmd pcjr_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    return xt_sendkey(mon, args, PCJR_KEYS, sizeof PCJR_KEYS / sizeof PCJR_KEYS[0], kb_queue, ud);
}

/* ── The keyboard as a board part ─────────────────────────────────────────── */

static bool kbd_init(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    if (!(s->kb_data = gemu_line_out(d, "data"))) return false;
    GEMU_STATE_ARRAY(d, "queue", s->kbq);
    GEMU_STATE_VAR(d, "queued", s->kbq_len);
    GEMU_STATE_VAR(d, "sending", s->tx_active);
    GEMU_STATE_VAR(d, "byte", s->tx_byte);
    GEMU_STATE_VAR(d, "start", s->tx_start);
    GEMU_STATE_VAR(d, "next_at", s->kb_next_at);
    return true;
}
static void kbd_reset(GemuDevice *d, GemuResetKind k) {
    (void)k;
    PcjrState *s = pcjr_of(d);
    s->kbq_len = 0;
    s->tx_active = false;
    s->kb_next_at = 0;
    gemu_line_set(s->kb_data, false);
}
static void kbd_post_load(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    gemu_line_set(s->kb_data, kb_level(s));
}
static void kbd_describe(GemuDevice *d, char *buf, size_t len) {
    PcjrState *s = pcjr_of(d);
    snprintf(buf, len, "%d scan code%s queued%s", s->kbq_len, s->kbq_len == 1 ? "" : "s",
             s->tx_active ? "; sending one" : "");
}
const GemuDeviceType pcjr_kbd_type = {
    .name = "pcjr-keyboard", .desc = "IBM PCjr keyboard (serial, by cable)",
    .size = sizeof(PcjrState *), .init = kbd_init, .reset = kbd_reset,
    .post_load = kbd_post_load, .describe = kbd_describe,
};
