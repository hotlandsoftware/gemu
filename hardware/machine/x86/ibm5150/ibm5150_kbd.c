/* The IBM 5150's keyboard: the interface on the board (scan codes shifted
 * into the 8255's port A, IRQ 1, the reset the BIOS does by holding the
 * clock line low), the host's keys as XT scan codes, and the monitor's
 * sendkey. */
#include "ibm5150_board.h"
#include "xt_keys.h"
#include "gemu/dev/state.h"
#include <string.h>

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

/* ── The host's keys and sendkey (xt_keys.c) ── */

void ibm5150_kb_queue(Ibm5150State *s, uint8_t code) {
    if (s->kbq_len < (int)sizeof(s->kbq)) s->kbq[s->kbq_len++] = code;
}
static void kb_queue_cb(void *ud, uint8_t code) { ibm5150_kb_queue(ud, code); }

void ibm5150_kb_scan(Ibm5150State *s) { xt_keys_scan(s->display, s->key_down, kb_queue_cb, s); }

GemuMonCmd ibm5150_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    return xt_sendkey(mon, args, NULL, 0, kb_queue_cb, ud);
}
