/* Novell NE1000: the 8-bit ISA Ethernet card (1987) around a DP8390
 * (dp8390.c), with 8K of buffer RAM and the station address PROM.
 *
 * Any machine with an "io" space can fit it: the card maps its own 32
 * ports at base= and drives an output line irq<N> for its irq= jumper,
 * which the machine connects to its interrupt controller (the ibm5150
 * wires every ISA card's irq2..irq7).  Its network backend is the adapter
 * gemu_net_resolve() made for it, found by name (id=; the setup fills it
 * in): -device ne1000,netdev=n0, -nic user,model=ne1000.  Without one the
 * card works and its cable carries nothing.
 *
 * No ROM: the PROM holds only the MAC address (mac=), which the card makes
 * up; the boot ROM socket is left empty, as it usually was.
 *
 * The ports (from base):
 *   00h-0Fh  the DP8390's registers
 *   10h-17h  the data port: remote DMA to and from the buffer
 *   18h-1Fh  reset: an access resets the DP8390
 * The DP8390's local address space:
 *   0000h-1FFFh  the PROM: MAC address, then 57h 57h at 0Eh-0Fh ("WW", the
 *                NE1000/NE2000 signature drivers look for); 16 bytes,
 *                repeated
 *   2000h-3FFFh  8K of RAM (pages 20h-3Fh: transmit buffer and ring)
 *   4000h-FFFFh  nothing (reads FFh) */
#include "dp8390.h"
#include "gemu/dev/device.h"
#include "gemu/dev/line.h"
#include "gemu/dev/option.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/space.h"
#include "gemu/dev/state.h"
#include "gemu/net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NE1000_RAM_BASE 0x2000u
#define NE1000_RAM_SIZE 0x2000u
#define NE1000_PORTS    0x20u
#define BYTE_TIME_PS    800000u       /* 10 Mbit/s */
#define POLL_IDLE       GEMU_MSEC(1)  /* how often an idle receiver looks */

typedef struct {
    Dp8390     nic;
    uint8_t    ram[NE1000_RAM_SIZE];
    uint8_t    prom[16];
    uint16_t   base;
    unsigned   irq_n;
    GemuLine  *irq;
    GemuTimer *tx_timer, *rx_timer;
    GemuNic   *net;                   /* HOST POINTER: the backend, or NULL */
    GemuDevice *dev;
} Ne1000;

/* ── The DP8390's surroundings ─────────────────────────────────────────── */

static uint8_t mem_read(void *opaque, uint16_t a) {
    Ne1000 *n = opaque;
    if (a < NE1000_RAM_BASE) return n->prom[a & 15];
    if (a < NE1000_RAM_BASE + NE1000_RAM_SIZE) return n->ram[a - NE1000_RAM_BASE];
    return 0xFF;
}

static void mem_write(void *opaque, uint16_t a, uint8_t v) {
    Ne1000 *n = opaque;
    if (a >= NE1000_RAM_BASE && a < NE1000_RAM_BASE + NE1000_RAM_SIZE)
        n->ram[a - NE1000_RAM_BASE] = v;
}

static void irq_out(void *opaque, bool level) {
    Ne1000 *n = opaque;
    if (n->irq) gemu_line_set(n->irq, level);
}

static void tx_start(void *opaque, unsigned byte_times) {
    Ne1000 *n = opaque;
    gemu_timer_start(n->tx_timer, (GemuTime)byte_times * BYTE_TIME_PS, 0, 0);
}

static void tx_out(void *opaque, const uint8_t *frame, size_t len) {
    Ne1000 *n = opaque;
    if (n->net) gemu_nic_send(n->net, frame, len);
}

static void tx_done(void *ud, int param) {
    (void)param;
    dp8390_tx_done(&((Ne1000 *)ud)->nic);
}

/* The wire: one frame at a time, at the pace frames take (the backend
 * queues a burst at once); an idle wire is looked at every millisecond.  A
 * receiver that is off lets the frames go by - at the same pace, so only
 * those that would have arrived meanwhile are missed. */
static void rx_poll(void *ud, int param) {
    (void)param;
    Ne1000 *n = ud;
    uint8_t frame[2048];
    GemuTime next = POLL_IDLE;
    size_t len = gemu_nic_recv(n->net, frame, sizeof frame);
    if (len) {
        unsigned times = dp8390_receive(&n->nic, frame, len);
        if (!times) {                          /* the receiver is off */
            times = 8 + (unsigned)len + 4 + 12;
            n->nic.r.frames_ignored++;
        }
        next = (GemuTime)times * BYTE_TIME_PS;
    }
    gemu_timer_start(n->rx_timer, next, 0, 0);
}

static void wire(Ne1000 *n) {
    Dp8390Wiring w = { mem_read, mem_write, irq_out, tx_start, tx_out, n };
    n->nic.w = w;
}

/* ── Ports ─────────────────────────────────────────────────────────────── */

static uint8_t port_r(void *ud, uint64_t off) {
    Ne1000 *n = ud;
    if (off < 0x10) return dp8390_read(&n->nic, (unsigned)off);
    if (off < 0x18) return dp8390_dma_read(&n->nic);
    gemu_timer_stop(n->tx_timer);              /* the reset port */
    dp8390_reset(&n->nic);
    return 0xFF;
}

static void port_w(void *ud, uint64_t off, uint8_t v) {
    Ne1000 *n = ud;
    if (off < 0x10) dp8390_write(&n->nic, (unsigned)off, v);
    else if (off < 0x18) dp8390_dma_write(&n->nic, v);
    else {
        gemu_timer_stop(n->tx_timer);
        dp8390_reset(&n->nic);
    }
}

static bool port_peek(void *ud, uint64_t off, uint8_t *v) {
    if (off >= 0x10) return false;
    *v = dp8390_peek(&((Ne1000 *)ud)->nic, (unsigned)off);
    return true;
}

static const GemuHandlers ne1000_io = { .r8 = port_r, .w8 = port_w, .peek8 = port_peek };

/* ── The device ────────────────────────────────────────────────────────── */

static const char *const bases[] = { "0x300", "0x320", "0x340", "0x360", NULL };
static const char *const irqs[] = { "3", "2", "4", "5", NULL };

static const GemuOptionDef ne1000_options[] = {
    { "base", "I/O base (the card's jumpers)", GEMU_OPT_CHOICE, "0x300", 0, 0, bases },
    { "irq", "interrupt line (the card's jumpers)", GEMU_OPT_CHOICE, "3", 0, 0, irqs },
    { "netdev", "the -netdev it is plugged into", GEMU_OPT_STRING, "", 0, 0, NULL },
    { "mac", "station address (xx:xx:xx:xx:xx:xx, or random)", GEMU_OPT_STRING, "", 0, 0, NULL },
    { "id", "the adapter's name (info network, set_link)", GEMU_OPT_STRING, "", 0, 0, NULL },
    { NULL, NULL, 0, NULL, 0, 0, NULL },
};

/* What the PROM holds: the station address, then the signature. */
static void fill_prom(Ne1000 *n) {
    static const uint8_t fallback[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    memset(n->prom, 0, sizeof n->prom);
    if (n->net) gemu_nic_mac(n->net, n->prom);
    else memcpy(n->prom, fallback, 6);
    n->prom[14] = n->prom[15] = 0x57;
}

static bool ne1000_init(GemuDevice *d) {
    Ne1000 *n = d->priv;
    n->dev = d;
    n->base = (uint16_t)strtoul(gemu_opt_str(d, "base"), NULL, 0);
    n->irq_n = (unsigned)atoi(gemu_opt_str(d, "irq"));
    const char *id = gemu_opt_str(d, "id");
    n->net = id[0] ? gemu_net_find_nic(id) : NULL;
    fill_prom(n);

    char line[8];
    snprintf(line, sizeof line, "irq%u", n->irq_n);
    GemuSpace *io = gemu_space_find(d->machine, "io");
    if (!io) {
        gemu_device_error(d, "the machine has no \"io\" space for an ISA card");
        return false;
    }
    GemuMapping *mp = gemu_space_map(io, n->base, NE1000_PORTS, &ne1000_io, n, 0, GEMU_MAP_SHARED);
    if (!mp) {
        gemu_device_error(d, "ports %03Xh-%03Xh aren't in the io space", n->base,
                          n->base + NE1000_PORTS - 1);
        return false;
    }
    gemu_mapping_set_name(mp, d->path);
    if (!(n->irq = gemu_line_out(d, line)) ||
        !(n->tx_timer = gemu_timer_new(d, tx_done, n)) ||
        !(n->rx_timer = gemu_timer_new(d, rx_poll, n)))
        return false;
    wire(n);
    dp8390_init(&n->nic, &n->nic.w);
    if (n->net)
        gemu_timer_start(n->rx_timer, POLL_IDLE, 0, 0);
    return gemu_state_add(d, "dp8390", &n->nic.r, sizeof n->nic.r, 1) &&
           gemu_state_add(d, "ram", n->ram, 1, sizeof n->ram);
}

static void ne1000_reset(GemuDevice *d, GemuResetKind kind) {
    (void)kind;
    Ne1000 *n = d->priv;
    gemu_timer_stop(n->tx_timer);
    memset(n->ram, 0, sizeof n->ram);
    dp8390_init(&n->nic, &n->nic.w);           /* power-on: the registers clear */
}

static void ne1000_post_load(GemuDevice *d) {
    wire(d->priv);                             /* (the state is the registers alone) */
}

static void ne1000_describe(GemuDevice *d, char *buf, size_t len) {
    Ne1000 *n = d->priv;
    const Dp8390Regs *r = &n->nic.r;
    const uint8_t *m = n->prom;
    snprintf(buf, len,
             "ports %03Xh-%03Xh, IRQ %u, MAC %02x:%02x:%02x:%02x:%02x:%02x, %s%s\n"
             "%s; CR %02X ISR %02X IMR %02X RCR %02X TCR %02X; ring %02X-%02X, BNRY %02X CURR %02X\n"
             "%u frames out, %u in, %u lost (ring full), %u missed (receiver off)",
             n->base, n->base + NE1000_PORTS - 1, n->irq_n, m[0], m[1], m[2], m[3], m[4], m[5],
             n->net ? "network " : "no network attached",
             n->net ? gemu_nic_name(n->net) : "",
             dp8390_rx_running(&n->nic) ? "running" :
             (r->cr & DP8390_CR_STP) ? "stopped" : (r->tcr & DP8390_TCR_LB) ? "loopback" : "started",
             r->cr, r->isr, r->imr, r->rcr, r->tcr, r->pstart, r->pstop, r->bnry, r->curr,
             r->frames_out, r->frames_in, r->frames_dropped, r->frames_ignored);
}

const GemuDeviceType gemu_ne1000_type = {
    .name = "ne1000", .desc = "Novell NE1000 Ethernet (8-bit ISA, DP8390)",
    .size = sizeof(Ne1000), .options = ne1000_options,
    .init = ne1000_init, .reset = ne1000_reset, .post_load = ne1000_post_load,
    .describe = ne1000_describe,
};
