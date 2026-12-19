/*
 * GEMU monitor - devices plugged in and out while the machine runs: input
 * devices, and drives in drive bays (GemuInputPort.storage).
 *
 * The machine registers its ports (gemu_monitor_register_input_port):
 * each is a QEMU bus that holds one device.  On them, as in QEMU:
 *
 *   device_add <driver>[,id=<id>][,bus=<port>]   plug a device in
 *   device_add help                              what fits this machine
 *   device_del <id>                              unplug it
 *   info qtree                                   the ports and their devices
 *
 * and the QMP commands device_add / device_del (monitor_qmp.c), which run
 * mon_input_add / mon_input_del on the emulator thread.  device_del also
 * takes a port's name, or a driver's when only one such device is plugged
 * in: devices plugged in at startup (-device) have no id.
 */
#include "monitor_priv.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* ── Registry ────────────────────────────────────────────────────────────── */

bool gemu_monitor_register_input_port(GemuMonitor *mon, const GemuInputPort *port) {
    if (!mon || !port || !port->name || !port->drivers || !port->plug ||
        mon->n_ports >= INPUT_PORT_MAX)
        return false;
    mon->ports[mon->n_ports++] = *port;
    return true;
}

int gemu_monitor_input_port_count(const GemuMonitor *mon) {
    return mon ? mon->n_ports : 0;
}

const GemuInputPort *gemu_monitor_input_port_get(const GemuMonitor *mon, int index) {
    return mon && index >= 0 && index < mon->n_ports ? &mon->ports[index] : NULL;
}

/* ── Lookups ─────────────────────────────────────────────────────────────── */

static bool port_takes(const GemuInputPort *p, const char *driver) {
    for (int i = 0; p->drivers[i]; i++)
        if (strcasecmp(p->drivers[i], driver) == 0) return true;
    return false;
}

static GemuInputPort *find_port(GemuMonitor *mon, const char *name) {
    for (int i = 0; i < mon->n_ports; i++)
        if (strcasecmp(mon->ports[i].name, name) == 0) return &mon->ports[i];
    return NULL;
}

/* The port holding the device called `id`: its id, else its port's name,
 * else its driver's if exactly one is plugged in. */
static GemuInputPort *find_device(GemuMonitor *mon, const char *id) {
    for (int i = 0; i < mon->n_ports; i++)
        if (mon->ports[i].driver[0] && mon->ports[i].id[0] &&
            strcmp(mon->ports[i].id, id) == 0)
            return &mon->ports[i];
    GemuInputPort *p = find_port(mon, id);
    if (p && p->driver[0]) return p;
    GemuInputPort *only = NULL;
    for (int i = 0; i < mon->n_ports; i++)
        if (mon->ports[i].driver[0] && strcasecmp(mon->ports[i].driver, id) == 0) {
            if (only) return NULL;   /* two of them: say which, by id or port */
            only = &mon->ports[i];
        }
    return only;
}

/* QEMU's rule for ids: a letter, then letters, digits, '-', '.', '_'. */
static bool valid_id(const char *id) {
    if (!isalpha((unsigned char)id[0])) return false;
    for (const char *c = id; *c; c++)
        if (!isalnum((unsigned char)*c) && *c != '-' && *c != '.' && *c != '_') return false;
    return true;
}

static bool fail(const char **klass, char *desc, size_t len, const char *k,
                 const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 5, 6)))
#endif
    ;

static bool fail(const char **klass, char *desc, size_t len, const char *k,
                 const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(desc, len, fmt, ap);
    va_end(ap);
    *klass = k;
    return false;
}

/* ── Plugging ────────────────────────────────────────────────────────────── */

bool mon_input_add(GemuMonitor *mon, const char *driver, const char *id,
                   const char *bus, const char **klass, char *desc, size_t desc_len) {
    if (!driver || !*driver)
        return fail(klass, desc, desc_len, "GenericError", "Parameter 'driver' is missing");
    bool known = false;
    for (int i = 0; i < mon->n_ports; i++) known |= port_takes(&mon->ports[i], driver);
    if (!known)
        return fail(klass, desc, desc_len, "GenericError",
                    "'%s' is not a valid device model name", driver);
    if (id && *id) {
        if (!valid_id(id))
            return fail(klass, desc, desc_len, "GenericError",
                        "Parameter 'id' expects an identifier");
        for (int i = 0; i < mon->n_ports; i++)
            if (mon->ports[i].driver[0] && strcmp(mon->ports[i].id, id) == 0)
                return fail(klass, desc, desc_len, "GenericError",
                            "Duplicate device ID '%s'", id);
    }

    GemuInputPort *port = NULL;
    if (bus && *bus) {
        port = find_port(mon, bus);
        if (!port)
            return fail(klass, desc, desc_len, "GenericError", "Bus '%s' not found", bus);
        if (!port_takes(port, driver))
            return fail(klass, desc, desc_len, "GenericError",
                        "Device '%s' can't go on bus '%s'", driver, port->name);
        if (port->driver[0])
            return fail(klass, desc, desc_len, "GenericError",
                        "Bus '%s' is full (%s is plugged in; device_del it first)",
                        port->name, port->driver);
    } else {
        for (int i = 0; i < mon->n_ports && !port; i++)
            if (!mon->ports[i].driver[0] && port_takes(&mon->ports[i], driver))
                port = &mon->ports[i];
        if (!port)
            return fail(klass, desc, desc_len, "GenericError",
                        "No free bus for device '%s'", driver);
    }

    char err[200] = "";
    if (!port->plug(port->ud, port->arg, driver, err, sizeof(err)))
        return fail(klass, desc, desc_len, "GenericError", "%s",
                    err[0] ? err : "the machine refused the device");
    /* the driver's name as the port spells it */
    for (int i = 0; port->drivers[i]; i++)
        if (strcasecmp(port->drivers[i], driver) == 0) driver = port->drivers[i];
    snprintf(port->driver, sizeof(port->driver), "%s", driver);
    snprintf(port->id, sizeof(port->id), "%s", id ? id : "");
    return true;
}

bool mon_input_del(GemuMonitor *mon, const char *id, char *gone_id, char *gone_port,
                   const char **klass, char *desc, size_t desc_len) {
    if (!id || !*id)
        return fail(klass, desc, desc_len, "GenericError", "Parameter 'id' is missing");
    GemuInputPort *port = find_device(mon, id);
    if (!port)
        return fail(klass, desc, desc_len, "DeviceNotFound", "Device '%s' not found", id);
    char err[200] = "";
    if (!port->plug(port->ud, port->arg, NULL, err, sizeof(err)))
        return fail(klass, desc, desc_len, "GenericError", "%s",
                    err[0] ? err : "the machine refused to unplug the device");
    if (gone_id)   snprintf(gone_id, 32, "%s", port->id);
    if (gone_port) snprintf(gone_port, 32, "%s", port->name);
    port->driver[0] = '\0';
    port->id[0] = '\0';
    return true;
}

/* ── Human monitor ───────────────────────────────────────────────────────── */

static void list_drivers(GemuMonitor *mon) {
    if (!mon->n_ports) {
        mon_printf(mon, "This machine has no ports for devices.\n");
        return;
    }
    mon_printf(mon, "Devices (input, and drives):\n");
    for (int i = 0; i < mon->n_ports; i++)
        for (int j = 0; mon->ports[i].drivers[j]; j++) {
            const char *drv = mon->ports[i].drivers[j];
            bool seen = false;     /* once, with every bus it fits */
            for (int k = 0; k < i && !seen; k++) seen = port_takes(&mon->ports[k], drv);
            if (seen) continue;
            mon_printf(mon, "name \"%s\", bus ", drv);
            const char *sep = "";
            for (int k = i; k < mon->n_ports; k++)
                if (port_takes(&mon->ports[k], drv)) {
                    mon_printf(mon, "%s%s", sep, mon->ports[k].name);
                    sep = "|";
                }
            mon_printf(mon, "\n");
        }
}

GemuMonCmd mon_cmd_device_add(GemuMonitor *mon, const char *args) {
    if (!*args) {
        mon_printf(mon, "usage: device_add <driver>[,id=<id>][,bus=<port>] (device_add help: the drivers)\n");
        return GEMU_MON_NONE;
    }
    if (!strcmp(args, "help") || !strcmp(args, "?")) {
        list_drivers(mon);
        return GEMU_MON_NONE;
    }
    /* driver[,key=value]... */
    char buf[MON_LINE_MAX], id[32] = "", bus[32] = "";
    snprintf(buf, sizeof(buf), "%s", args);
    char *save = NULL, *driver = strtok_r(buf, ",", &save);
    for (char *opt = strtok_r(NULL, ",", &save); opt; opt = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(opt, '=');
        if (eq) *eq++ = '\0';
        if (eq && !strcmp(opt, "id"))       snprintf(id, sizeof(id), "%s", eq);
        else if (eq && !strcmp(opt, "bus")) snprintf(bus, sizeof(bus), "%s", eq);
        else {
            mon_printf(mon, "Error: Property '%s.%s' not found\n", driver, opt);
            return GEMU_MON_NONE;
        }
    }
    const char *klass;
    char desc[256];
    if (!mon_input_add(mon, driver, id, bus, &klass, desc, sizeof(desc)))
        mon_printf(mon, "Error: %s\n", desc);
    return GEMU_MON_NONE;
}

GemuMonCmd mon_cmd_device_del(GemuMonitor *mon, const char *args) {
    if (!*args || strchr(args, ' ')) {
        mon_printf(mon, "usage: device_del <id> (an id, a port or a driver from 'info qtree')\n");
        return GEMU_MON_NONE;
    }
    const char *klass;
    char desc[256];
    if (!mon_input_del(mon, args, NULL, NULL, &klass, desc, sizeof(desc)))
        mon_printf(mon, "Error: %s\n", desc);
    return GEMU_MON_NONE;
}

void mon_input_qtree(GemuMonitor *mon) {
    for (int i = 0; i < mon->n_ports; i++) {
        const GemuInputPort *p = &mon->ports[i];
        mon_printf(mon, "bus: %s\n  type %s\n", p->name, p->storage ? "drive-bay" : "input-port");
        if (p->driver[0])
            mon_printf(mon, "  dev: %s, id \"%s\"\n", p->driver, p->id);
    }
}
