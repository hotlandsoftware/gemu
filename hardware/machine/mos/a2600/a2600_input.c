/* Atari 2600 input - see a2600_input.h. */
#include "a2600_input.h"
#include <string.h>

/* ── Actions ─────────────────────────────────────────────────────────────── */

static const GemuActionDef a26_actions[A26_NUM_ACTIONS] = {
    { "Up",               GEMU_ACTION(A26_ACT_P1_UP),      "Up"         },
    { "Down",             GEMU_ACTION(A26_ACT_P1_DOWN),    "Down"       },
    { "Left",             GEMU_ACTION(A26_ACT_P1_LEFT),    "Left"       },
    { "Right",            GEMU_ACTION(A26_ACT_P1_RIGHT),   "Right"      },
    { "Fire",             GEMU_ACTION(A26_ACT_P1_FIRE),    "Space"      },
    { "P2 Up",            GEMU_ACTION(A26_ACT_P2_UP),      "w"          },
    { "P2 Down",          GEMU_ACTION(A26_ACT_P2_DOWN),    "s"          },
    { "P2 Left",          GEMU_ACTION(A26_ACT_P2_LEFT),    "a"          },
    { "P2 Right",         GEMU_ACTION(A26_ACT_P2_RIGHT),   "d"          },
    { "P2 Fire",          GEMU_ACTION(A26_ACT_P2_FIRE),    "Left Shift" },
    { "Game Reset",       GEMU_ACTION(A26_ACT_RESET),      "F2"         },
    { "Game Select",      GEMU_ACTION(A26_ACT_SELECT),     "F1"         },
    { "Color/B&W",        GEMU_ACTION(A26_ACT_COLOR),      "F3"         },
    { "Left Difficulty",  GEMU_ACTION(A26_ACT_LEFT_DIFF),  "F5"         },
    { "Right Difficulty", GEMU_ACTION(A26_ACT_RIGHT_DIFF), "F6"         },
};

/* Player p's (0: P1, 1: P2) first action: up, down, left, right, fire follow. */
static int player_base(int p) { return p ? A26_ACT_P2_UP : A26_ACT_P1_UP; }

static bool held(const Atari2600State *s, int act) { return (s->held & GEMU_ACTION(act)) != 0; }

/* ── The controllers ─────────────────────────────────────────────────────────
 * Port A carries both jacks: the left's four lines in bits 4-7, the right's
 * in bits 0-3, low when pulled.  A jack's player is P1 for the left, P2 for
 * the right; a pair of paddles is turned by both (P1 the first, P2 the
 * second), on whichever jack has paddles first. */

typedef struct {
    A2600Controller id;
    const char     *name;        /* -device, device_add, the window's page */
    /* The jack's four lines (bit 0: pin 1 ... bit 3: pin 4), 1 = released. */
    uint8_t (*lines)(const Atari2600State *s, int jack);
    /* Its TIA inputs, over the defaults (fire released, pots not connected). */
    void    (*tia)(Atari2600State *s, int jack);
} A26ControllerKind;

/* Joysticks (CX40, CX10): up, down, left, right on pins 1-4, fire on INPT4/5. */
static uint8_t joystick_lines(const Atari2600State *s, int jack) {
    int base = player_base(jack);
    uint8_t v = 0x0F;
    for (int d = 0; d < 4; d++)
        if (held(s, base + d)) v &= (uint8_t)~(1u << d);
    return v;
}
static void joystick_tia(Atari2600State *s, int jack) {
    s->tia.fire[jack] = held(s, player_base(jack) + 4);
}

/* Which paddle (0-3) player p (0/1) turns, or -1. */
static int player_paddle(const Atari2600State *s, int p) {
    if (s->cfg->a2600_ports[0] == A2600_CTRL_CX30) return p;
    if (s->cfg->a2600_ports[1] == A2600_CTRL_CX30) return 2 + p;
    return -1;
}

/* Paddles (CX30): the pair's buttons on pins 4 (first) and 3 (second), the
 * pots on INPT0-1 (left jack) or INPT2-3 (right). */
static uint8_t paddle_lines(const Atari2600State *s, int jack) {
    uint8_t v = 0x0F;
    for (int p = 0; p < 2; p++)
        if (player_paddle(s, p) == jack * 2 + p && held(s, player_base(p) + 4))
            v &= (uint8_t)~(p ? 0x4u : 0x8u);
    return v;
}
static void paddle_tia(Atari2600State *s, int jack) {
    /* Charge time grows with the pot's resistance (counter-clockwise). */
    for (int i = jack * 2; i < jack * 2 + 2; i++)
        s->tia.pot_charge[i] = (uint32_t)(TIA_LINE_CLOCKS * (4.0 + s->paddle[i] * 230.0));
}

static const A26ControllerKind kinds[] = {
    { A2600_CTRL_CX40, "cx40", joystick_lines, joystick_tia },
    { A2600_CTRL_CX10, "cx10", joystick_lines, joystick_tia },
    { A2600_CTRL_CX30, "cx30", paddle_lines,   paddle_tia },
};
#define N_KINDS (sizeof kinds / sizeof kinds[0])

static const A26ControllerKind *kind_of(A2600Controller id) {
    for (size_t i = 0; i < N_KINDS; i++)
        if (kinds[i].id == id) return &kinds[i];
    return NULL;   /* A2600_CTRL_NONE: an empty jack */
}

A2600Controller a26_controller_by_name(const char *name) {
    for (size_t i = 0; i < N_KINDS; i++)
        if (!strcmp(kinds[i].name, name)) return kinds[i].id;
    return A2600_CTRL_NONE;
}

static const char *controller_name(A2600Controller id) {
    const A26ControllerKind *k = kind_of(id);
    return k ? k->name : "none";
}

/* ── The RIOT's ports ────────────────────────────────────────────────────── */

uint8_t a26_read_pa(void *ud) {
    const Atari2600State *s = ud;
    uint8_t v = 0xFF;
    for (int jack = 0; jack < 2; jack++) {
        const A26ControllerKind *k = kind_of(s->cfg->a2600_ports[jack]);
        uint8_t lines = k ? k->lines(s, jack) : 0x0F;
        v &= (uint8_t)~((~lines & 0x0Fu) << (jack ? 0 : 4));
    }
    return v;
}

uint8_t a26_read_pb(void *ud) {
    const Atari2600State *s = ud;
    uint8_t v = 0x3F;   /* Color; buttons released; bits 2, 4, 5 float high */
    if (held(s, A26_ACT_RESET))  v &= (uint8_t)~0x01u;
    if (held(s, A26_ACT_SELECT)) v &= (uint8_t)~0x02u;
    if (!s->color)    v &= (uint8_t)~0x08u;
    if (s->diff_a[0]) v |= 0x40u;
    if (s->diff_a[1]) v |= 0x80u;
    return v;
}

/* The TIA's inputs as the jacks' controllers drive them. */
static void update_tia_inputs(Atari2600State *s) {
    for (int jack = 0; jack < 2; jack++) {
        s->tia.fire[jack] = false;
        s->tia.pot_charge[jack * 2] = s->tia.pot_charge[jack * 2 + 1] = UINT32_MAX;
        const A26ControllerKind *k = kind_of(s->cfg->a2600_ports[jack]);
        if (k && k->tia) k->tia(s, jack);
    }
}

/* ── The window's actions and the jacks ─────────────────────────────────── */

void a26_input_cfg(const MosConfig *cfg, GemuDisplayConfig *in) {
    static GemuActionDef actions[A26_NUM_ACTIONS];
    static GemuInputPage pages[3];
    int n = 0, n_pages = 0;
    for (int jack = 0; jack < 2; jack++) {
        if (cfg->a2600_ports[jack] == A2600_CTRL_NONE) continue;
        memcpy(&actions[n], &a26_actions[jack * 5], 5 * sizeof(actions[0]));
        n += 5;
        pages[n_pages++] = (GemuInputPage){ controller_name(cfg->a2600_ports[jack]), 5 };
    }
    memcpy(&actions[n], &a26_actions[10], 5 * sizeof(actions[0]));   /* the console */
    n += 5;
    pages[n_pages++] = (GemuInputPage){ "console", 5 };
    in->actions     = actions;
    in->n_actions   = n;
    in->ini_section = "atari2600";
    in->pages       = pages;
    in->n_pages     = n_pages;
}

/* device_add / device_del and Input > Left/Right controller: the RIOT and
 * the TIA read cfg->a2600_ports as they go, so a plug changes it and the
 * window's bindings. */
static bool jack_plug(void *ud, int jack, const char *driver, char *err, size_t err_len) {
    (void)err; (void)err_len;
    Atari2600State *s = ud;
    MosConfig *cfg = (MosConfig *)s->cfg;   /* the setup's, not a constant */
    cfg->a2600_ports[jack] = driver ? a26_controller_by_name(driver) : A2600_CTRL_NONE;
    if (cfg->n_a2600_ports < jack + 1) cfg->n_a2600_ports = jack + 1;
    s->paddle[jack * 2] = s->paddle[jack * 2 + 1] = 0.5;    /* a pair, centred */
    if (s->display) {
        GemuDisplayConfig in = { 0 };
        a26_input_cfg(cfg, &in);
        gemu_display_set_input(s->display, &in);
    }
    return true;
}

void a26_jacks_register(Atari2600State *s) {
    static const char *drivers[N_KINDS + 1];
    for (size_t i = 0; i < N_KINDS; i++) drivers[i] = kinds[i].name;
    static const char *const names[2]  = { "left", "right" };
    static const char *const labels[2] = { "Left controller", "Right controller" };
    for (int jack = 0; jack < 2; jack++) {
        A2600Controller c = s->cfg->a2600_ports[jack];
        GemuInputPort port = {
            .name = names[jack], .label = labels[jack], .drivers = drivers,
            .ud = s, .arg = jack, .plug = jack_plug,
        };
        snprintf(port.driver, sizeof port.driver, "%s", c == A2600_CTRL_NONE ? "" : controller_name(c));
        gemu_monitor_register_input_port(s->monitor, &port);
    }
}

/* ── Once a frame ────────────────────────────────────────────────────────── */

void a26_input_frame(Atari2600State *s) {
    uint32_t h = s->held;
    if (s->inject_frames > 0) { h |= s->inject_mask; s->inject_frames--; }
    s->held = h;
    uint32_t pressed = h & ~s->prev_held;
    s->prev_held = h;
    if (pressed & GEMU_ACTION(A26_ACT_COLOR))      s->color = !s->color;
    if (pressed & GEMU_ACTION(A26_ACT_LEFT_DIFF))  s->diff_a[0] = !s->diff_a[0];
    if (pressed & GEMU_ACTION(A26_ACT_RIGHT_DIFF)) s->diff_a[1] = !s->diff_a[1];

    /* Paddles: the mouse turns player 1's; the left/right keys turn either. */
    for (int p = 0; p < 2; p++) {
        int i = player_paddle(s, p);
        if (i < 0) continue;
        int left = player_base(p) + 2, right = left + 1;
        if (h & GEMU_ACTION(left))  s->paddle[i] += 0.02;
        if (h & GEMU_ACTION(right)) s->paddle[i] -= 0.02;
        if (p == 0 && s->display) {
            GemuPointerState ptr = gemu_display_get_pointer(s->display);
            if (ptr.x >= 0) s->paddle[i] = 1.0 - (double)ptr.x / (A2600_FB_W - 1);
            if (ptr.button) s->held |= GEMU_ACTION(A26_ACT_P1_FIRE);
        }
        if (s->paddle[i] < 0) s->paddle[i] = 0;
        if (s->paddle[i] > 1) s->paddle[i] = 1;
    }
    update_tia_inputs(s);
}
