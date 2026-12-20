/* The UM6578's mouse port - see um6578_mouse.h. */
#include "um6578_mouse.h"
#include "gemu/sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ── Title profiles ──────────────────────────────────────────────────────────
 * Go! Go! Connie-chan! Asobou Mouse (Bandai, 1997; -M asobou).  Its mouse
 * driver was brought up against these, found by tracing it; each stands in
 * for hardware timing that isn't modelled (most likely the PS/2 port's
 * clocking and its IRQ), and should go when that is. */

/* $36/$37: the driver's packet parser state; it takes a new movement packet
 * only at byte 0 of the packet with its "expecting" flag set. */
static bool connie_mouse_ready(const Um6578State *s) {
    return s->ram_lo[0x36] == 0 && s->ram_lo[0x37] == 1;
}

/* The driver's mouse variables. */
static bool connie_traced_ram(uint16_t addr) {
    switch (addr) {
    case 0x06: case 0x07: case 0x08: case 0x09:
    case 0x28: case 0x29: case 0x2a: case 0x2b:
    case 0x2c: case 0x2d: case 0x2e: case 0x2f:
    case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x38:
    case 0x60: case 0x67:
    case 0x68: case 0x69: case 0x6a: case 0x6b:
    case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        return true;
    default:
        return false;
    }
}

static void connie_describe(GemuMonitor *mon, const Um6578State *s) {
    gemu_monitor_printf(mon, "mouse-state: z20=%02X z21=%02X bounds x=%02X..%02X y=%02X..%02X pos=%02X,%02X parsed=%02X/%02X/%02X last=%02X/%02X changed=%02X hist=%02X idx=%02X raw=%02X stage=%02X busy=%02X flag=%02X\n",
           s->ram_lo[0x20], s->ram_lo[0x21],
           s->ram_lo[0x28], s->ram_lo[0x2a],
           s->ram_lo[0x29], s->ram_lo[0x2b],
           s->ram_lo[0x2c], s->ram_lo[0x2d],
           s->ram_lo[0x31], s->ram_lo[0x32], s->ram_lo[0x33],
           s->ram_lo[0x2f], s->ram_lo[0x60],
           s->ram_lo[0x2e], s->ram_lo[0x68], s->ram_lo[0x67],
           s->ram_lo[0x35], s->ram_lo[0x37], s->ram_lo[0x36], s->ram_lo[0x30]);
}

static const Um6578Title titles[] = {
    {
        .name = "Go! Go! Connie-chan! Asobou Mouse",
        .sha256 = "66c254482eeae9cc36a9c32bc8da3fd010922e1a25087433eaf2c9f521abfbca",
        .stream_on_reset = true,                  /* it never sends F4 */
        .mouse_ready = connie_mouse_ready,
        .no_reply_lo = 0xDCF1, .no_reply_hi = 0xDD50,   /* its queue-draining loop */
        .traced_ram = connie_traced_ram,
        .describe = connie_describe,
    },
};

const Um6578Title *um6578_title_of(const uint8_t *rom, uint32_t size) {
    uint8_t d[GEMU_SHA256_DIGEST_LEN];
    char hex[65];
    GemuSha256Ctx c;
    gemu_sha256_init(&c);
    gemu_sha256_update(&c, rom, size);
    gemu_sha256_final(&c, d);
    gemu_sha256_hex(d, hex);
    for (size_t i = 0; i < sizeof titles / sizeof titles[0]; i++)
        if (!strcmp(hex, titles[i].sha256)) return &titles[i];
    return NULL;
}

/* ── The host's pointer ──────────────────────────────────────────────────── */

static GemuPointerState pointer_state(Um6578State *s) {
    if (s->mouse_synth_active) {
        return (GemuPointerState){
            .x = s->mouse_synth_x,
            .y = s->mouse_synth_y,
            .button = s->mouse_synth_left,
            .right_button = s->mouse_synth_right,
        };
    }
    if (!s->display) return (GemuPointerState){ .x = -1, .y = -1 };
    return gemu_display_get_pointer(s->display);
}

/* ── $4016: the legacy Subor-style reply ─────────────────────────────────── */

/* Idle once the PS/2 stream is enabled (Connie-chan uses that after reset). */
uint32_t um6578_subor_mouse_word(Um6578State *s) {
    uint32_t v = (1u << 21);                    /* E: some real units keep this always set */
    if (s->mouse.streaming)
        return v;

    GemuPointerState ptr = pointer_state(s);

    int dx = ptr.rel_x;
    int dy = ptr.rel_y;
    if (dx == 0 && dy == 0) {
        if (ptr.x < 0 || ptr.y < 0) return v;
        dx = s->mouse_legacy_have_pos ? ptr.x - s->mouse_legacy_px : 0;
        dy = s->mouse_legacy_have_pos ? ptr.y - s->mouse_legacy_py : 0;
    }
    if (ptr.x >= 0 && ptr.y >= 0) {
        s->mouse_legacy_px = ptr.x;
        s->mouse_legacy_py = ptr.y;
        s->mouse_legacy_have_pos = true;
    }
    bool left = ptr.button || ptr.pressed;
    bool right = ptr.right_button || ptr.right_pressed;
    if (s->trace_io && (dx != 0 || dy != 0 || left || right))
        fprintf(stderr,
                "um6578: mouse sample (legacy $4016) x=%d y=%d rel=%d,%d dx=%d dy=%d left=%d right=%d pc=%04X\n",
                ptr.x, ptr.y, ptr.rel_x, ptr.rel_y, dx, dy,
                left ? 1 : 0, right ? 1 : 0, s->cpu->PC);

    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    if (ax > 127) ax = 127;
    if (ay > 127) ay = 127;

    if (left)               v |= (1u << 23); /* left button */
    if (right)              v |= (1u << 22); /* right button */
    if (dy < 0) v |= (1u << 19);              /* up */
    if (dy > 0) v |= (1u << 18);              /* down */
    if (dx < 0) v |= (1u << 17);              /* left */
    if (dx > 0) v |= (1u << 16);              /* right */
    v |= ((uint32_t)ax & 0x7Fu) << 8;         /* X magnitude, bits 14-8 */
    v |= ((uint32_t)ay & 0x7Fu);              /* Y magnitude, bits 6-0 */
    return v;
}

/* ── $4020: the byte queue ───────────────────────────────────────────────── */

bool um6578_mouse_queue_empty(const Um6578State *s) {
    return s->mouse_qhead == s->mouse_qtail;
}

static void queue_push(Um6578State *s, uint8_t v) {
    uint8_t next = (uint8_t)((s->mouse_qtail + 1u) & 0x0Fu);
    if (next == s->mouse_qhead)
        s->mouse_qhead = (uint8_t)((s->mouse_qhead + 1u) & 0x0Fu);
    s->mouse_queue[s->mouse_qtail] = v;
    s->mouse_qtail = next;
}

uint8_t um6578_mouse_read_queue(Um6578State *s) {
    if (um6578_mouse_queue_empty(s)) return 0xFFu;
    uint8_t v = s->mouse_queue[s->mouse_qhead];
    s->mouse_qhead = (uint8_t)((s->mouse_qhead + 1u) & 0x0Fu);
    if (um6578_mouse_queue_empty(s))
        um6578_irq_clear(s, UM6578_IRQ_KEYBOARD);
    else
        um6578_irq_raise(s, UM6578_IRQ_KEYBOARD);
    return v;
}

static void queue_byte(Um6578State *s, uint8_t v) {
    queue_push(s, v);
    um6578_irq_raise(s, UM6578_IRQ_KEYBOARD);
}

/* ── $4021, $4022: commands and their replies ────────────────────────────── */

void um6578_mouse_command(Um6578State *s, uint8_t val) {
    if (s->trace_io)
        fprintf(stderr, "um6578: mouse cmd %02X pc=%04X\n", val, s->cpu->PC);

    bool reset = val == 0xFF && !s->mouse.param_cmd;
    ps2_mouse_clear_output(&s->mouse);      /* a new command drops an unread reply */
    if (reset) {
        ps2_mouse_init(&s->mouse);
        s->mouse_have_pos = false;
        s->mouse_legacy_have_pos = false;
        s->mouse_qhead = s->mouse_qtail = 0;
        um6578_irq_clear(s, UM6578_IRQ_KEYBOARD);
    }
    ps2_mouse_command(&s->mouse, val);
    if (reset && s->title && s->title->stream_on_reset)
        s->mouse.streaming = true;
}

/* A command reply goes to $4020 one byte at a time, each strobe of $4022. */
void um6578_mouse_strobe(Um6578State *s) {
    const Um6578Title *t = s->title;
    if (t && (t->no_reply_lo || t->no_reply_hi) &&
        s->cpu->PC >= t->no_reply_lo && s->cpu->PC <= t->no_reply_hi)
        return;
    if (ps2_mouse_has_data(&s->mouse) && um6578_mouse_queue_empty(s))
        queue_byte(s, ps2_mouse_read(&s->mouse));
}

void um6578_mouse_reset(Um6578State *s) {
    s->mouse_qhead = s->mouse_qtail = 0;
    ps2_mouse_init(&s->mouse);
    s->mouse_have_pos = s->mouse_legacy_have_pos = false;
}

/* ── Movement, once a frame ──────────────────────────────────────────────── */

static void queue_ps2_packet(Um6578State *s, int dx, int dy, bool left, bool right) {
    if (dx == 0 && dy == 0 && left == s->mouse.left && right == s->mouse.right)
        return;
    /* host Y grows downward; PS/2 Y grows upward */
    ps2_mouse_report(&s->mouse, dx, -dy, left, right, NULL, NULL);
    uint8_t pkt[3];
    for (int i = 0; i < 3; i++) {
        pkt[i] = ps2_mouse_read(&s->mouse);
        queue_push(s, pkt[i]);
    }
    if (s->trace_io)
        fprintf(stderr, "um6578: queue mouse ps2 %02X %02X %02X dx=%d dy=%d pc=%04X\n",
                pkt[0], pkt[1], pkt[2], dx, dy, s->cpu->PC);
    /* the packet's bytes are serviced through the keyboard byte IRQ */
    um6578_irq_raise(s, UM6578_IRQ_KEYBOARD);
}

/* The display's pointer (local mouse or VNC), or the monitor's, sampled
 * once a frame: a PS/2 packet queued when it moved or a button changed,
 * the queue is empty, no command reply is waiting, and the program (its
 * profile) is ready for one. */
void um6578_mouse_frame_tick(Um6578State *s) {
    if (!s->mouse.streaming)
        return;
    if (!um6578_mouse_queue_empty(s) || ps2_mouse_has_data(&s->mouse))   /* a command reply goes first */
        return;
    if (s->title && s->title->mouse_ready && !s->title->mouse_ready(s))
        return;

    GemuPointerState ptr = pointer_state(s);

    int dx = ptr.rel_x;
    int dy = ptr.rel_y;
    if (dx == 0 && dy == 0) {
        if (!s->mouse_synth_active)
            return;
        dx = s->mouse_have_pos ? ptr.x - s->mouse_px : 0;
        dy = s->mouse_have_pos ? ptr.y - s->mouse_py : 0;
    }
    if (ptr.x >= 0 && ptr.y >= 0) {
        s->mouse_px = ptr.x;
        s->mouse_py = ptr.y;
        s->mouse_have_pos = true;
    }
    bool left = ptr.button || ptr.pressed;
    bool right = ptr.right_button || ptr.right_pressed;
    if (dx == 0 && dy == 0 && left == s->mouse.left && right == s->mouse.right)
        return;
    if (s->trace_io && (dx != 0 || dy != 0 || left || right))
        fprintf(stderr,
                "um6578: mouse port sample x=%d y=%d rel=%d,%d dx=%d dy=%d left=%d right=%d\n",
                ptr.x, ptr.y, ptr.rel_x, ptr.rel_y, dx, dy,
                left ? 1 : 0, right ? 1 : 0);
    queue_ps2_packet(s, dx, dy, left, right);
}

bool um6578_mouse_traced_ram(const Um6578State *s, uint16_t addr) {
    return s->title && s->title->traced_ram && s->title->traced_ram(addr);
}

/* ── The monitor's mouse ─────────────────────────────────────────────────── */

static bool parse_int_token(const char **p, int *out) {
    while (**p == ' ' || **p == '\t') (*p)++;
    if (!**p) return false;

    char *end = NULL;
    long v = strtol(*p, &end, 0);
    if (end == *p) return false;
    *out = (int)v;
    *p = end;
    return true;
}

static bool parse_button_token(const char **p, const char *name) {
    size_t n = strlen(name);
    while (**p == ' ' || **p == '\t') (*p)++;
    if (strncasecmp(*p, name, n) != 0)
        return false;
    char c = (*p)[n];
    if (c && c != ' ' && c != '\t')
        return false;
    *p += n;
    return true;
}

static GemuMonCmd cmd_mouseclear(GemuMonitor *mon, const char *args, void *ud) {
    Um6578State *s = ud;
    if (*args) {
        gemu_monitor_printf(mon, "usage: mouseclear\n");
        return GEMU_MON_NONE;
    }
    s->mouse_synth_active = false;
    s->mouse_have_pos = false;
    s->mouse_legacy_have_pos = false;
    gemu_monitor_printf(mon, "mouse: using host pointer\n");
    return GEMU_MON_NONE;
}

/* mouse <x> <y> [left] [right] [none]  /  mousemove <dx> <dy> [left] [right] [none] */
static void mouse_command(GemuMonitor *mon, Um6578State *s, const char *args, bool relative) {
    const char *p = args;
    const char *usage = relative ? "usage: mousemove <dx> <dy> [left] [right] [none]\n"
                                 : "usage: mouse <x> <y> [left] [right] [none]\n";
    int x = 0, y = 0;
    if (!parse_int_token(&p, &x) || !parse_int_token(&p, &y)) {
        gemu_monitor_printf(mon, "%s", usage);
        return;
    }

    bool left = s->mouse_synth_left;
    bool right = s->mouse_synth_right;
    while (true) {
        if (parse_button_token(&p, "left")) {
            left = true;
        } else if (parse_button_token(&p, "right")) {
            right = true;
        } else if (parse_button_token(&p, "none")) {
            left = right = false;
        } else {
            break;
        }
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p) {
        gemu_monitor_printf(mon, "%s", usage);
        return;
    }

    bool was_synthetic = s->mouse_synth_active;
    if (relative && was_synthetic) {
        x += s->mouse_synth_x;
        y += s->mouse_synth_y;
    }
    if (!was_synthetic) {
        s->mouse_px = x;
        s->mouse_py = y;
        s->mouse_have_pos = true;
        s->mouse_legacy_px = x;
        s->mouse_legacy_py = y;
        s->mouse_legacy_have_pos = true;
    }
    s->mouse_synth_active = true;
    s->mouse_synth_x = x;
    s->mouse_synth_y = y;
    s->mouse_synth_left = left;
    s->mouse_synth_right = right;
    gemu_monitor_printf(mon, "mouse: x=%d y=%d left=%d right=%d\n",
                        x, y, left ? 1 : 0, right ? 1 : 0);
}

static GemuMonCmd cmd_mouse(GemuMonitor *mon, const char *args, void *ud) {
    mouse_command(mon, ud, args, false);
    return GEMU_MON_NONE;
}

static GemuMonCmd cmd_mousemove(GemuMonitor *mon, const char *args, void *ud) {
    mouse_command(mon, ud, args, true);
    return GEMU_MON_NONE;
}

static GemuMonCmd cmd_mousestate(GemuMonitor *mon, const char *args, void *ud) {
    Um6578State *s = ud;
    if (*args) {
        gemu_monitor_printf(mon, "usage: mousestate\n");
        return GEMU_MON_NONE;
    }
    gemu_monitor_printf(mon, "mouse-state: host=%s x=%d y=%d left=%d right=%d stream=%d q=%u/%u\n",
           s->mouse_synth_active ? "synthetic" : "display",
           s->mouse_synth_x, s->mouse_synth_y,
           s->mouse_synth_left ? 1 : 0, s->mouse_synth_right ? 1 : 0,
           s->mouse.streaming ? 1 : 0,
           (unsigned)s->mouse_qhead, (unsigned)s->mouse_qtail);
    if (s->title && s->title->describe)
        s->title->describe(mon, s);
    return GEMU_MON_NONE;
}

void um6578_mouse_bind(Um6578State *s) {
    gemu_monitor_bind(s->monitor, "mouse", cmd_mouse, s);
    gemu_monitor_bind(s->monitor, "mousemove", cmd_mousemove, s);
    gemu_monitor_bind(s->monitor, "mouseclear", cmd_mouseclear, s);
    gemu_monitor_bind(s->monitor, "mousestate", cmd_mousestate, s);
}
