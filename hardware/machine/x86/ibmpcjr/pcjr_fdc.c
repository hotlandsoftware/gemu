/* The IBM PCjr's diskette adapter, beside its uPD765 (run without DMA):
 * the control register at F2h, which the NEC sees as a PC adapter's
 * digital output register (its reset, drive 0's motor), and the watchdog
 * timer that pulls the BIOS out of a hung transfer through IRQ 6, about 3 s
 * after its strobe's falling edge while enabled. */
#include "pcjr_board.h"
#include "gemu/dev/state.h"
#include <stdio.h>

#define WD_CLOCKS ((uint64_t)PCJR_CPU_HZ * 3u)

static void fdc_ctl_w(void *ud, uint64_t o, uint8_t v) {
    PcjrState *s = ud;
    (void)o;
    uint8_t old = s->fdc_ctl;
    s->fdc_ctl = v;
    /* to the NEC as a PC adapter's DOR: reset (active low), drive 0's motor */
    if (s->has_fdc) upd765_write(s->fdc, 0x3F2, (uint8_t)((v & 0x80 ? 0x04 : 0) | (v & 0x01 ? 0x10 : 0)));
    if (!(v & 0x20)) {                            /* disabled: stopped, its IRQ dropped */
        s->wd_at = 0;
        s->wd_fired = false;
    } else if ((old & 0x40) && !(v & 0x40)) {     /* the strobe's falling edge starts it */
        s->wd_at = s->cycles + WD_CLOCKS;
        s->wd_fired = false;
    }
    gemu_line_set(s->wd_irq, s->wd_fired);
}
const GemuHandlers pcjr_fdc_ctl_io = { .w8 = fdc_ctl_w };

void pcjr_fdc_ctl_service(PcjrState *s) {
    if (s->wd_at && s->cycles >= s->wd_at) {
        s->wd_at = 0;
        s->wd_fired = true;
        gemu_line_set(s->wd_irq, true);
    }
}

uint64_t pcjr_fdc_ctl_quiet(const PcjrState *s) {
    if (!s->wd_at) return UINT64_MAX;
    return s->wd_at > s->cycles ? s->wd_at - s->cycles : 0;
}

static bool ctl_init(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    if (!(s->wd_irq = gemu_line_out(d, "watchdog"))) return false;
    GEMU_STATE_VAR(d, "control", s->fdc_ctl);
    GEMU_STATE_VAR(d, "wd_at", s->wd_at);
    GEMU_STATE_VAR(d, "wd_fired", s->wd_fired);
    return true;
}
static void ctl_reset(GemuDevice *d, GemuResetKind k) {
    (void)k;
    PcjrState *s = pcjr_of(d);
    s->fdc_ctl = 0;
    s->wd_at = 0;
    s->wd_fired = false;
    gemu_line_set(s->wd_irq, false);
}
static void ctl_post_load(GemuDevice *d) {
    PcjrState *s = pcjr_of(d);
    gemu_line_set(s->wd_irq, s->wd_fired);
}
static void ctl_describe(GemuDevice *d, char *buf, size_t len) {
    PcjrState *s = pcjr_of(d);
    snprintf(buf, len, "control %02X (%s, drive 0 motor %s), watchdog %s", s->fdc_ctl,
             (s->fdc_ctl & 0x80) ? "running" : "NEC held in reset", (s->fdc_ctl & 0x01) ? "on" : "off",
             s->wd_fired ? "fired" : s->wd_at ? "running" : (s->fdc_ctl & 0x20) ? "enabled" : "off");
}
const GemuDeviceType pcjr_fdc_ctl_type = {
    .name = "pcjr-diskette-control", .desc = "IBM PCjr diskette adapter's control register and watchdog",
    .size = sizeof(PcjrState *), .init = ctl_init, .reset = ctl_reset,
    .post_load = ctl_post_load, .describe = ctl_describe,
};
