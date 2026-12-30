/* The 5150's and the PCjr's 8255 PPIs as core devices: see i8255_dev.h. */
#include "controller/i8255_dev.h"
#include "gemu/dev/option.h"
#include "gemu/dev/state.h"
#include <stdio.h>

I8255Pc *gemu_i8255(GemuDevice *d) { return d->priv; }
void gemu_i8255_set_kbd(GemuDevice *d, uint8_t scan) { gemu_i8255(d)->kb_data = scan; }

/* What the board puts on the input pins. */
static uint8_t read_pins(void *ud, int port) {
    I8255Pc *p = ud;
    uint8_t pb = i8255_pc_port_b(p);
    switch (port) {
    case 0: return (pb & 0x80) ? p->sw1 : p->kb_data;
    case 2: {
        uint8_t c = (pb & 0x04) ? (uint8_t)(p->sw2 & 0x0F)
                                : (uint8_t)((p->sw2 >> 4) & 0x01);
        /* With the cassette motor relay off (PB3 set) the cassette data
         * output - timer 2 - is wrapped back to the input; POST tests this
         * loop (error 131 if broken). */
        if ((pb & 0x08) ? p->timer2_out : p->cassette_in) c |= 0x10;
        if (p->timer2_out) c |= 0x20;
        return c;           /* no I/O channel or parity errors */
    }
    default: return 0xFF;
    }
}

static void write_pins(void *ud, int port, uint8_t v) {
    I8255Pc *p = ud;
    if (port == 1)
        for (int i = 0; i < 8; i++)
            gemu_line_set(p->pb[i], (v >> i) & 1);
}

static void pc_in(void *ud, int idx, bool level) {
    I8255Pc *p = ud;
    if (idx == 4) p->cassette_in = level;
    else          p->timer2_out = level;
}

static uint8_t io_r8(void *ud, uint64_t off) {
    return ppi8255_read(&gemu_i8255(ud)->chip, (uint8_t)off);
}
static void io_w8(void *ud, uint64_t off, uint8_t v) {
    ppi8255_write(&gemu_i8255(ud)->chip, (uint8_t)off, v);
}
static bool io_peek(void *ud, uint64_t off, uint8_t *v) { *v = io_r8(ud, off); return true; }
const GemuHandlers gemu_i8255_io = { .r8 = io_r8, .w8 = io_w8, .peek8 = io_peek };

static const GemuOptionDef ppi_opts[] = {
    { "sw1", "DIP switch block 1 (bit 0 = switch 1)", GEMU_OPT_INT, "0", 0, 255, NULL },
    { "sw2", "DIP switch block 2 (bit 0 = switch 1)", GEMU_OPT_INT, "0", 0, 255, NULL },
    { NULL, NULL, 0, NULL, 0, 0, NULL },
};

static bool ppi_init(GemuDevice *d) {
    I8255Pc *p = d->priv;
    p->chip.read_pins = read_pins;
    p->chip.write_pins = write_pins;
    p->chip.ud = p;
    for (int i = 0; i < 8; i++) {
        char name[16];
        snprintf(name, sizeof name, "pb%d", i);
        if (!(p->pb[i] = gemu_line_out(d, name)))
            return false;
    }
    if (!gemu_line_in(d, "pc4", pc_in, p, 4) || !gemu_line_in(d, "pc5", pc_in, p, 5))
        return false;
    GEMU_STATE_VAR(d, "control", p->chip.control);
    GEMU_STATE_ARRAY(d, "out", p->chip.out);
    GEMU_STATE_VAR(d, "kb_data", p->kb_data);
    GEMU_STATE_VAR(d, "timer2_out", p->timer2_out);
    GEMU_STATE_VAR(d, "cassette_in", p->cassette_in);
    return true;   /* sw1/sw2 are the options: configuration, not state */
}

static void ppi_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    I8255Pc *p = d->priv;
    p->sw1 = (uint8_t)gemu_opt_int(d, "sw1");
    p->sw2 = (uint8_t)gemu_opt_int(d, "sw2");
    p->kb_data = 0;
    p->timer2_out = gemu_line_in_level(gemu_line_find_in(d, "pc5"));
    p->cassette_in = gemu_line_in_level(gemu_line_find_in(d, "pc4"));
    ppi8255_reset(&p->chip);
    ppi8255_write(&p->chip, 3, 0x99);   /* the 5150's configuration; drives port B (0) */
}

static void ppi_describe(GemuDevice *d, char *buf, size_t len) {
    I8255Pc *p = d->priv;
    uint8_t pb = i8255_pc_port_b(p);
    snprintf(buf, len,
             "control %02X  port A %02X (%s)  port B %02X  port C %02X\n"
             "PB: timer 2 gate %d, speaker %d, %s, cassette motor %s, keyboard clock %s%s\n"
             "SW1 %02X  SW2 %02X",
             p->chip.control, ppi8255_read(&p->chip, 0), (pb & 0x80) ? "SW1" : "keyboard", pb,
             ppi8255_read(&p->chip, 2), pb & 1, (pb >> 1) & 1,
             (pb & 4) ? "SW2 1-4 on PC0-3" : "SW2 5 on PC0",
             (pb & 8) ? "off" : "on", (pb & 0x40) ? "running" : "held low",
             (pb & 0x80) ? ", keyboard clear" : "", p->sw1, p->sw2);
}

const GemuDeviceType gemu_i8255_type = {
    .name = "i8255-pc", .desc = "Intel 8255 PPI on the IBM 5150 motherboard",
    .size = sizeof(I8255Pc), .options = ppi_opts,
    .init = ppi_init, .reset = ppi_reset, .describe = ppi_describe,
};

/* ── The PCjr's ───────────────────────────────────────────────────────────── */

I8255Pcjr *gemu_i8255_pcjr(GemuDevice *d) { return d->priv; }

static uint8_t jr_read_pins(void *ud, int port) {
    I8255Pcjr *p = ud;
    if (port != 2) return 0xFF;
    uint8_t pb = p->chip.out[1], c = 0;
    if (p->kb_latch) c |= 0x01;
    if (!p->modem) c |= 0x02;
    if (!p->fdc) c |= 0x04;
    if (!p->expansion) c |= 0x08;
    if ((pb & 0x08) && p->timer2_out) c |= 0x10;
    if (p->timer2_out) c |= 0x20;
    if (p->kb_data) c |= 0x40;
    return c;                       /* PC7 low: the keyboard on its cable */
}

static void jr_outputs(I8255Pcjr *p) {
    uint8_t pb = p->chip.out[1];
    unsigned mux = (pb >> 5) & 3;
    for (int i = 0; i < 8; i++) gemu_line_set(p->pb[i], (pb >> i) & 1);
    gemu_line_set(p->beeper, (pb & 0x02) && (!(pb & 0x10) || mux == 0));
    gemu_line_set(p->sn76496, mux == 3);
}
static void jr_write_pins(void *ud, int port, uint8_t v) {
    (void)v;
    if (port == 1) jr_outputs(ud);
}

static void jr_pc_in(void *ud, int idx, bool level) {
    I8255Pcjr *p = ud;
    if (idx == 0)      p->kb_latch = level;
    else if (idx == 5) p->timer2_out = level;
    else               p->kb_data = level;
}

static uint8_t jr_io_r8(void *ud, uint64_t off) { return ppi8255_read(&gemu_i8255_pcjr(ud)->chip, (uint8_t)off); }
static void jr_io_w8(void *ud, uint64_t off, uint8_t v) { ppi8255_write(&gemu_i8255_pcjr(ud)->chip, (uint8_t)off, v); }
static bool jr_io_peek(void *ud, uint64_t off, uint8_t *v) { *v = jr_io_r8(ud, off); return true; }
const GemuHandlers gemu_i8255_pcjr_io = { .r8 = jr_io_r8, .w8 = jr_io_w8, .peek8 = jr_io_peek };

static const GemuOptionDef jr_opts[] = {
    { "fdc",       "the diskette adapter is fitted (PC2 low)", GEMU_OPT_BOOL, "on", 0, 0, NULL },
    { "expansion", "the 64K memory and display expansion is fitted (PC3 low)", GEMU_OPT_BOOL, "on", 0, 0, NULL },
    { "modem",     "the internal modem is fitted (PC1 low)", GEMU_OPT_BOOL, "off", 0, 0, NULL },
    { NULL, NULL, 0, NULL, 0, 0, NULL },
};

static bool jr_init(GemuDevice *d) {
    I8255Pcjr *p = d->priv;
    p->chip.read_pins = jr_read_pins;
    p->chip.write_pins = jr_write_pins;
    p->chip.ud = p;
    for (int i = 0; i < 8; i++) {
        char name[16];
        snprintf(name, sizeof name, "pb%d", i);
        if (!(p->pb[i] = gemu_line_out(d, name))) return false;
    }
    if (!(p->beeper = gemu_line_out(d, "beeper")) || !(p->sn76496 = gemu_line_out(d, "sn76496")) ||
        !gemu_line_in(d, "pc0", jr_pc_in, p, 0) || !gemu_line_in(d, "pc5", jr_pc_in, p, 5) ||
        !gemu_line_in(d, "pc6", jr_pc_in, p, 6))
        return false;
    GEMU_STATE_VAR(d, "control", p->chip.control);
    GEMU_STATE_ARRAY(d, "out", p->chip.out);
    GEMU_STATE_VAR(d, "kb_latch", p->kb_latch);
    GEMU_STATE_VAR(d, "kb_data", p->kb_data);
    GEMU_STATE_VAR(d, "timer2_out", p->timer2_out);
    return true;   /* fdc/expansion/modem are the options: configuration, not state */
}

static void jr_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    I8255Pcjr *p = d->priv;
    p->fdc = gemu_opt_bool(d, "fdc");
    p->expansion = gemu_opt_bool(d, "expansion");
    p->modem = gemu_opt_bool(d, "modem");
    p->kb_latch = gemu_line_in_level(gemu_line_find_in(d, "pc0"));
    p->timer2_out = gemu_line_in_level(gemu_line_find_in(d, "pc5"));
    p->kb_data = gemu_line_in_level(gemu_line_find_in(d, "pc6"));
    ppi8255_reset(&p->chip);
    jr_outputs(p);
}

static void jr_post_load(GemuDevice *d) { jr_outputs(d->priv); }

static void jr_describe(GemuDevice *d, char *buf, size_t len) {
    I8255Pcjr *p = d->priv;
    uint8_t pb = p->chip.out[1];
    static const char *const mux[] = { "8253", "cassette", "I/O channel", "SN76496" };
    snprintf(buf, len, "control %02X; A %02X, B %02X (sound from the %s, beeper %s), C %02X",
             p->chip.control, p->chip.out[0], pb, mux[(pb >> 5) & 3], (pb & 0x10) ? "off" : "on",
             jr_read_pins(p, 2));
}

const GemuDeviceType gemu_i8255_pcjr_type = {
    .name = "i8255-pcjr", .desc = "Intel 8255 PPI on the IBM PCjr system board",
    .size = sizeof(I8255Pcjr), .options = jr_opts,
    .init = jr_init, .reset = jr_reset, .post_load = jr_post_load, .describe = jr_describe,
};
