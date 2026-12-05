/* The Namco WSG as a core device: see namco_wsg_dev.h. */
#include "namco_wsg_dev.h"
#include "gemu/dev/state.h"
#include <stdio.h>

NamcoWsg *gemu_namco_wsg(GemuDevice *d) { return d->priv; }

static bool wsg_init(GemuDevice *d) {
    NamcoWsg *w = d->priv;
    namco_wsg_init(w);
    return GEMU_STATE_MEMBER(d, "", w, regs) && GEMU_STATE_MEMBER(d, "", w, acc) &&
           GEMU_STATE_MEMBER(d, "", w, enabled);
}

static void wsg_describe(GemuDevice *d, char *buf, size_t len) {
    const NamcoWsg *w = d->priv;
    int n = snprintf(buf, len, "%s;", w->enabled ? "enabled" : "muted");
    for (int v = 0; v < NAMCO_WSG_VOICES && n > 0 && (size_t)n < len; v++)
        n += snprintf(buf + n, len - (size_t)n, " v%d f %05X (%.0f Hz) wave %u vol %u", v,
                      (unsigned)namco_wsg_frequency(w, v),
                      96000.0 * namco_wsg_frequency(w, v) / 1048576.0,
                      namco_wsg_waveform(w, v), namco_wsg_volume(w, v));
}

const GemuDeviceType gemu_namco_wsg_type = {
    .name = "namco-wsg", .desc = "Namco 3-voice waveform sound generator",
    .size = sizeof(NamcoWsg), .init = wsg_init, .describe = wsg_describe,
};
