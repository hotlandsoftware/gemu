/* The ACPI battery (hardware/device/power/acpi_battery.c): its registers,
 * the drain and charge simulation, events, losing power, the monitor
 * commands and the options.  Run: ninja check-acpi_battery */
#include "power/acpi_battery.h"
#include "gemu/dev/device.h"
#include "gemu/monitor.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

extern const GemuDeviceType acpi_battery_type;

/* The monitor's printf, into a buffer (no monitor here). */
static char out[1024];
void gemu_monitor_printf(const GemuMonitor *mon, const char *fmt, ...) {
    (void)mon;
    size_t n = strlen(out);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + n, sizeof out - n, fmt, ap);
    va_end(ap);
}

static uint64_t now;
static unsigned notified, lost;
static char lost_why[64];
static void host_notify(void *h) { (void)h; notified++; }
static void host_lost(void *h, const char *why) {
    (void)h;
    lost++;
    snprintf(lost_why, sizeof lost_why, "%s", why);
}
static uint64_t host_now(void *h) { (void)h; return now; }

static GemuDevice *dev;
static AcpiBattery *bat;

static void cmd(const char *name, const char *args) {
    out[0] = 0;
    for (const GemuDeviceCmd *c = acpi_battery_type.commands; c->name; c++)
        if (!strcmp(c->name, name)) {
            c->fn(dev, NULL, args);
            return;
        }
    CHECK(!"no such command");
}

static uint32_t reg(unsigned off) { return acpi_battery_read(bat, off); }
static void minutes(double m) { now += (uint64_t)(m * 60e9); acpi_battery_poll(bat); }

static GemuMachine *make(const char *opts) {
    GemuMachine *m = gemu_machine_new("test");
    CHECK(m);
    dev = gemu_device_add(m, &acpi_battery_type, "battery", NULL, opts);
    if (!dev) return m;
    bat = acpi_battery_of(dev);
    bat->notify = host_notify;
    bat->power_lost = host_lost;
    bat->now_ns = host_now;
    CHECK(gemu_machine_init(m));
    return m;
}

int main(void) {
    /* 50 Wh, half full, on battery, full to empty in 100 minutes */
    GemuMachine *m = make("percent=50,drain=100");
    CHECK(reg(ACPI_BATTERY_STA) == 0x1F && reg(ACPI_BATTERY_PSR) == 0);
    CHECK(reg(ACPI_BATTERY_DESIGN) == 50000 && reg(ACPI_BATTERY_FULL) == 50000);
    CHECK(reg(ACPI_BATTERY_WARNING) == 5000 && reg(ACPI_BATTERY_LOW) == 2500);
    CHECK(reg(ACPI_BATTERY_STATE) == 1 && reg(ACPI_BATTERY_REMAIN) == 25000);
    CHECK(reg(ACPI_BATTERY_RATE) == 30000);                 /* 50 Wh in 100 min */
    CHECK(reg(ACPI_BATTERY_EVENTS) == 0 && !notified);

    /* a minute: 500 mWh, so 49% - an event */
    minutes(1);
    CHECK(reg(ACPI_BATTERY_REMAIN) == 24500 && acpi_battery_percent(bat) == 49);
    CHECK(notified == 1 && reg(ACPI_BATTERY_EVENTS) == ACPI_BATTERY_EV_STATUS);
    acpi_battery_write(bat, ACPI_BATTERY_EVENTS, ACPI_BATTERY_EV_STATUS);
    CHECK(reg(ACPI_BATTERY_EVENTS) == 0);
    /* in small steps it adds up the same (the remainder carries) */
    for (int i = 0; i < 600; i++) { now += 100000000; acpi_battery_poll(bat); }
    CHECK(reg(ACPI_BATTERY_REMAIN) == 24000);

    /* on AC: charging, empty to full in half of drain */
    notified = 0;
    cmd("battery_state", "plugged");
    CHECK(reg(ACPI_BATTERY_PSR) == 1 && reg(ACPI_BATTERY_STATE) == 2);
    CHECK(reg(ACPI_BATTERY_EVENTS) == (ACPI_BATTERY_EV_AC | ACPI_BATTERY_EV_STATUS) && notified);
    CHECK(reg(ACPI_BATTERY_RATE) == 60000 && strstr(out, "charging"));
    minutes(25);
    CHECK(reg(ACPI_BATTERY_REMAIN) == 49000);
    minutes(5);                                             /* full, and it stops */
    CHECK(reg(ACPI_BATTERY_REMAIN) == 50000 && reg(ACPI_BATTERY_STATE) == 0 &&
          reg(ACPI_BATTERY_RATE) == 0 && acpi_battery_percent(bat) == 100);

    /* idle: on AC, held off charging */
    cmd("battery_set", "80");
    cmd("battery_state", "idle");
    minutes(10);
    CHECK(reg(ACPI_BATTERY_REMAIN) == 40000 && reg(ACPI_BATTERY_STATE) == 0 &&
          strstr(out, "not charging"));

    /* unplugged at 6%: not critical; at 5% (the low level): critical */
    cmd("battery_state", "unplugged");
    cmd("battery_set", "6%");
    CHECK(reg(ACPI_BATTERY_STATE) == 1);
    cmd("battery_set", "5");
    CHECK(reg(ACPI_BATTERY_STATE) == (1 | 4) && strstr(out, "0:05:00 left"));
    cmd("battery_set", "101");
    CHECK(strstr(out, "0-100") && reg(ACPI_BATTERY_REMAIN) == 2500);

    /* run down to nothing: the power goes, once */
    minutes(4);
    CHECK(!lost);
    minutes(2);
    CHECK(reg(ACPI_BATTERY_REMAIN) == 0 && lost == 1 && strstr(lost_why, "ran out"));
    minutes(2);
    CHECK(lost == 1);
    cmd("battery_state", "plugged");                        /* AC brings it back */
    CHECK(!bat->dead);

    /* the battery out: an info event; then AC out too, and nothing runs it */
    acpi_battery_write(bat, ACPI_BATTERY_EVENTS, 0xFF);
    cmd("battery_state", "removed");
    CHECK(reg(ACPI_BATTERY_STA) == 0x0F && reg(ACPI_BATTERY_STATE) == 0 &&
          (reg(ACPI_BATTERY_EVENTS) & ACPI_BATTERY_EV_INFO) && strstr(out, "no battery"));
    cmd("battery_state", "unplugged");
    CHECK(lost == 2 && strstr(lost_why, "no battery"));
    cmd("battery_state", "inserted");
    cmd("battery_state", "sideways");
    CHECK(strstr(out, "plugged, unplugged"));

    /* the simulation off: the charge holds, its rate unknown */
    cmd("battery_state", "plugged");
    cmd("battery_set", "70");
    cmd("battery_state", "unplugged");
    cmd("battery_sim", "off");
    CHECK(strstr(out, "simulation: off"));
    minutes(30);
    CHECK(reg(ACPI_BATTERY_REMAIN) == 35000 && reg(ACPI_BATTERY_RATE) == 0xFFFFFFFFu);
    cmd("battery_sim", "60 30");
    CHECK(bat->drain_min == 60 && bat->charge_min == 30 && reg(ACPI_BATTERY_RATE) == 50000);
    cmd("battery_sim", "x");
    CHECK(strstr(out, "battery_sim:"));

    /* the clock going back (a reset) doesn't make a jump */
    now = 0;
    acpi_battery_poll(bat);
    minutes(6);
    CHECK(reg(ACPI_BATTERY_REMAIN) == 30000);
    cmd("battery_info", "");
    CHECK(strstr(out, "60%") && strstr(out, "unplugged"));
    gemu_machine_free(m);

    /* options: the state, no battery, a bad percent */
    m = make("state=idle,present=off,capacity=20000");
    CHECK(dev && reg(ACPI_BATTERY_STA) == 0x0F && reg(ACPI_BATTERY_PSR) == 1 &&
          reg(ACPI_BATTERY_DESIGN) == 20000);
    gemu_machine_free(m);
    m = make("percent=101");
    CHECK(!dev && strstr(gemu_machine_error(m), "percent"));
    gemu_machine_free(m);

    printf("acpi_battery: %u checks passed\n", checks);
    return 0;
}
