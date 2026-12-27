/* A laptop's battery and AC adapter for an ACPI OS: see acpi_battery.h. */
#include "acpi_battery.h"

#include "gemu/dev/device.h"
#include "gemu/dev/option.h"
#include "gemu/dev/state.h"
#include "gemu/monitor.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NS_PER_MIN UINT64_C(60000000000)

AcpiBattery *acpi_battery_of(GemuDevice *d) { return d->priv; }

static uint64_t full_uwh(const AcpiBattery *b) { return (uint64_t)b->design_mwh * 1000; }
static uint32_t warning_mwh(const AcpiBattery *b) { return b->design_mwh / 10; }
static uint32_t low_mwh(const AcpiBattery *b) { return b->design_mwh / 20; }

unsigned acpi_battery_percent(const AcpiBattery *b) {
    uint64_t full = full_uwh(b);
    return full ? (unsigned)(b->remain_uwh * 100 / full) : 0;
}

static bool charging(const AcpiBattery *b) {
    return b->present && b->ac && !b->inhibit && b->remain_uwh < full_uwh(b);
}
static bool discharging(const AcpiBattery *b) { return b->present && !b->ac; }

static void raise_events(AcpiBattery *b, unsigned ev) {
    b->events |= (uint8_t)ev;
    if (b->notify) b->notify(b->host);
}

/* After any change: tell the OS of a new percent, and cut the power when
 * nothing is left to run on. */
static void settle(AcpiBattery *b) {
    unsigned pct = acpi_battery_percent(b);
    if (pct != b->last_pct) {
        b->last_pct = (uint8_t)pct;
        raise_events(b, ACPI_BATTERY_EV_STATUS);
    }
    bool powered = b->ac || (b->present && b->remain_uwh);
    if (powered) {
        b->dead = 0;
    } else if (!b->dead && b->power_lost) {
        b->dead = 1;
        b->power_lost(b->host, b->present ? "the battery ran out" : "no battery and no AC");
    }
}

uint32_t acpi_battery_read(AcpiBattery *b, unsigned off) {
    acpi_battery_poll(b);
    switch (off) {
    case ACPI_BATTERY_STA:
        return b->present ? 0x1F : 0x0F;
    case ACPI_BATTERY_STATE:
        if (!b->present) return 0;
        return (discharging(b) ? 1u : 0u) | (charging(b) ? 2u : 0u) |
               (discharging(b) && b->remain_uwh <= (uint64_t)low_mwh(b) * 1000 ? 4u : 0u);
    case ACPI_BATTERY_RATE:
        if (discharging(b))
            return b->drain_min ? (uint32_t)((uint64_t)b->design_mwh * 60 / b->drain_min)
                                : 0xFFFFFFFFu;
        if (charging(b))
            return b->charge_min ? (uint32_t)((uint64_t)b->design_mwh * 60 / b->charge_min)
                                 : 0xFFFFFFFFu;
        return 0;
    case ACPI_BATTERY_REMAIN:  return b->present ? (uint32_t)(b->remain_uwh / 1000) : 0xFFFFFFFFu;
    case ACPI_BATTERY_VOLTAGE: return b->present ? b->voltage_mv : 0xFFFFFFFFu;
    case ACPI_BATTERY_DESIGN:
    case ACPI_BATTERY_FULL:    return b->design_mwh;
    case ACPI_BATTERY_WARNING: return warning_mwh(b);
    case ACPI_BATTERY_LOW:     return low_mwh(b);
    case ACPI_BATTERY_PSR:     return b->ac;
    case ACPI_BATTERY_EVENTS:  return b->events;
    }
    return 0;
}

void acpi_battery_write(AcpiBattery *b, unsigned off, uint32_t v) {
    if (off == ACPI_BATTERY_EVENTS)
        b->events &= (uint8_t)~v;
}

void acpi_battery_poll(AcpiBattery *b) {
    if (!b->now_ns) return;
    uint64_t now = b->now_ns(b->host);
    if (now < b->last_ns)                       /* the machine was reset: its clock restarts */
        b->last_ns = now;
    uint64_t dt = now - b->last_ns;
    if (dt < 10000000)                          /* 10 ms at a time is plenty */
        return;
    b->last_ns = now;
    uint32_t minutes = discharging(b) ? b->drain_min : charging(b) ? b->charge_min : 0;
    if (!minutes) {
        b->frac = 0;
        settle(b);
        return;
    }
    /* full_uwh in `minutes`: per step of at most a second, so the product
     * fits 64 bits (a million mWh times a billion ns) */
    uint64_t full = full_uwh(b), den = minutes * NS_PER_MIN, moved = 0;
    while (dt) {
        uint64_t step = dt < 1000000000 ? dt : 1000000000;
        dt -= step;
        uint64_t num = full * step + b->frac;
        moved += num / den;
        b->frac = num % den;
    }
    if (discharging(b))
        b->remain_uwh = moved >= b->remain_uwh ? 0 : b->remain_uwh - moved;
    else
        b->remain_uwh = b->remain_uwh + moved >= full ? full : b->remain_uwh + moved;
    settle(b);
}

/* ── The device ───────────────────────────────────────────────────────── */

static const char *const state_names[] = { "unplugged", "plugged", "idle", NULL };

static const GemuOptionDef battery_options[] = {
    { "percent",  "charge at power-on (%)", GEMU_OPT_INT, "100", 0, 100, NULL },
    { "state",    "unplugged: on battery; plugged: on AC, charging; idle: on AC, not charging",
      GEMU_OPT_CHOICE, "unplugged", 0, 0, state_names },
    { "present",  "a battery in the bay", GEMU_OPT_BOOL, "on", 0, 0, NULL },
    { "capacity", "design capacity (mWh)", GEMU_OPT_INT, "50000", 1000, 1000000, NULL },
    { "drain",    "minutes from full to empty on battery (0: the charge holds)",
      GEMU_OPT_INT, "0", 0, 100000, NULL },
    { "charge",   "minutes from empty to full on AC (0: the charge holds; default half of drain)",
      GEMU_OPT_INT, "0", 0, 100000, NULL },
    { NULL, NULL, 0, NULL, 0, 0, NULL },
};

static void set_percent(AcpiBattery *b, unsigned pct) {
    b->remain_uwh = full_uwh(b) * pct / 100;
    b->frac = 0;
}

static void set_sim(AcpiBattery *b, uint32_t drain, uint32_t charge, bool charge_given) {
    b->drain_min = drain;
    b->charge_min = charge_given ? charge : drain ? (drain / 2 ? drain / 2 : 1) : 0;
}

static bool battery_init(GemuDevice *d) {
    AcpiBattery *b = d->priv;
    b->design_mwh = (uint32_t)gemu_opt_int(d, "capacity");
    b->voltage_mv = 11100;
    b->present = gemu_opt_bool(d, "present");
    int st = gemu_opt_choice(d, "state");
    b->ac = st != 0;
    b->inhibit = st == 2;
    set_percent(b, (unsigned)gemu_opt_int(d, "percent"));
    set_sim(b, (uint32_t)gemu_opt_int(d, "drain"), (uint32_t)gemu_opt_int(d, "charge"),
            gemu_opt_given(d, "charge"));
    b->last_pct = (uint8_t)acpi_battery_percent(b);
    const char *p = "";
    return GEMU_STATE_MEMBER(d, p, b, present) && GEMU_STATE_MEMBER(d, p, b, ac) &&
           GEMU_STATE_MEMBER(d, p, b, inhibit) && GEMU_STATE_MEMBER(d, p, b, events) &&
           GEMU_STATE_MEMBER(d, p, b, last_pct) && GEMU_STATE_MEMBER(d, p, b, dead) &&
           GEMU_STATE_MEMBER(d, p, b, drain_min) && GEMU_STATE_MEMBER(d, p, b, charge_min) &&
           GEMU_STATE_MEMBER(d, p, b, remain_uwh) && GEMU_STATE_MEMBER(d, p, b, frac) &&
           GEMU_STATE_MEMBER(d, p, b, last_ns);
}

static const char *state_word(const AcpiBattery *b) {
    if (!b->ac) return "unplugged (on battery)";
    if (charging(b)) return "plugged in, charging";
    return b->inhibit ? "plugged in, not charging" : "plugged in, charged";
}

/* How long the rest lasts, or takes to fill, at the simulated rate. */
static void time_left(const AcpiBattery *b, char *buf, size_t len) {
    uint64_t full = full_uwh(b);
    uint32_t minutes = discharging(b) ? b->drain_min : charging(b) ? b->charge_min : 0;
    buf[0] = 0;
    if (!minutes || !full) return;
    uint64_t part = discharging(b) ? b->remain_uwh : full - b->remain_uwh;
    uint64_t secs = part * minutes * 60 / full;
    snprintf(buf, len, ", %" PRIu64 ":%02" PRIu64 ":%02" PRIu64 " %s", secs / 3600,
             secs / 60 % 60, secs % 60, discharging(b) ? "left" : "to full");
}

static void describe(const AcpiBattery *b, char *buf, size_t len) {
    char t[48];
    time_left(b, t, sizeof t);
    if (!b->present)
        snprintf(buf, len, "no battery; AC %s", b->ac ? "plugged in" : "unplugged");
    else
        snprintf(buf, len, "%u%% (%" PRIu64 " of %u mWh); %s%s", acpi_battery_percent(b),
                 b->remain_uwh / 1000, b->design_mwh, state_word(b), t);
}

static void battery_describe(GemuDevice *d, char *buf, size_t len) { describe(d->priv, buf, len); }

static void print_info(AcpiBattery *b, GemuMonitor *mon) {
    char buf[200];
    acpi_battery_poll(b);
    describe(b, buf, sizeof buf);
    gemu_monitor_printf(mon, "battery: %s\n", buf);
    if (b->drain_min || b->charge_min)
        gemu_monitor_printf(mon, "simulation: full to empty in %u min, empty to full in %u min\n",
                            b->drain_min, b->charge_min);
    else
        gemu_monitor_printf(mon, "simulation: off (the charge holds)\n");
}

static bool parse_uint(const char *s, unsigned max, unsigned *out) {
    char *end;
    if (!isdigit((unsigned char)*s)) return false;
    unsigned long v = strtoul(s, &end, 10);
    while (isspace((unsigned char)*end)) end++;
    if (*end == '%') end++;
    while (isspace((unsigned char)*end)) end++;
    if (*end || v > max) return false;
    *out = (unsigned)v;
    return true;
}

static void cmd_set(GemuDevice *d, GemuMonitor *mon, const char *args) {
    AcpiBattery *b = d->priv;
    unsigned pct;
    if (!parse_uint(args, 100, &pct)) {
        gemu_monitor_printf(mon, "battery_set: a percentage, 0-100\n");
        return;
    }
    acpi_battery_poll(b);
    set_percent(b, pct);
    settle(b);
    print_info(b, mon);
}

static void cmd_state(GemuDevice *d, GemuMonitor *mon, const char *args) {
    AcpiBattery *b = d->priv;
    acpi_battery_poll(b);
    unsigned ev = 0;
    bool ac = b->ac;
    if (!strcmp(args, "unplugged") || !strcmp(args, "unplug") || !strcmp(args, "battery")) {
        ac = false;
    } else if (!strcmp(args, "plugged") || !strcmp(args, "plug") || !strcmp(args, "ac") ||
               !strcmp(args, "charging")) {
        ac = true;
        b->inhibit = 0;
        if (!strcmp(args, "charging") && b->present && b->remain_uwh >= full_uwh(b))
            gemu_monitor_printf(mon, "battery_state: it's full; it charges once it drops\n");
    } else if (!strcmp(args, "idle") || !strcmp(args, "not-charging") ||
               !strcmp(args, "notcharging")) {
        ac = true;
        b->inhibit = 1;
    } else if (!strcmp(args, "removed") || !strcmp(args, "remove")) {
        if (b->present) ev |= ACPI_BATTERY_EV_INFO | ACPI_BATTERY_EV_STATUS;
        b->present = 0;
    } else if (!strcmp(args, "inserted") || !strcmp(args, "insert")) {
        if (!b->present) ev |= ACPI_BATTERY_EV_INFO | ACPI_BATTERY_EV_STATUS;
        b->present = 1;
    } else if (*args) {
        gemu_monitor_printf(mon, "battery_state: plugged, unplugged, charging, idle "
                                 "(on AC, not charging), removed or inserted\n");
        return;
    }
    if (ac != b->ac) {
        b->ac = ac;
        ev |= ACPI_BATTERY_EV_AC | ACPI_BATTERY_EV_STATUS;
    }
    /* "charging" and "idle" change _BST without a new percent */
    if (*args && !ev && b->present) ev |= ACPI_BATTERY_EV_STATUS;
    if (ev) raise_events(b, ev);
    settle(b);
    print_info(b, mon);
}

static void cmd_sim(GemuDevice *d, GemuMonitor *mon, const char *args) {
    AcpiBattery *b = d->priv;
    acpi_battery_poll(b);
    if (!strcmp(args, "off")) {
        set_sim(b, 0, 0, true);
    } else if (*args) {
        char a[32] = "", c[32] = "";
        unsigned drain, charge = 0;
        int n = sscanf(args, "%31s %31s", a, c);
        if (n < 1 || !parse_uint(a, 100000, &drain) || (n == 2 && !parse_uint(c, 100000, &charge))) {
            gemu_monitor_printf(mon, "battery_sim: off, or <drain-minutes> [charge-minutes]\n");
            return;
        }
        set_sim(b, drain, charge, n == 2);
    }
    b->frac = 0;
    if (b->present) raise_events(b, ACPI_BATTERY_EV_STATUS);   /* a new rate */
    print_info(b, mon);
}

static void cmd_info(GemuDevice *d, GemuMonitor *mon, const char *args) {
    (void)args;
    print_info(d->priv, mon);
}

static const GemuDeviceCmd battery_cmds[] = {
    { "battery_set",   "<percent>", "set the battery's charge", cmd_set },
    { "battery_state", "plugged|unplugged|charging|idle|removed|inserted",
      "plug or unplug AC, hold off charging (idle), take the battery out or put it back", cmd_state },
    { "battery_sim",   "off|<drain-min> [charge-min]",
      "run the battery down on battery and up on AC, full<->empty in these minutes", cmd_sim },
    { "battery_info",  "", "show the battery and AC state", cmd_info },
    { NULL, NULL, NULL, NULL },
};

const GemuDeviceType acpi_battery_type = {
    .name = "battery", .desc = "laptop battery and AC adapter (ACPI)",
    .size = sizeof(AcpiBattery), .options = battery_options, .commands = battery_cmds,
    .init = battery_init, .describe = battery_describe,
};
