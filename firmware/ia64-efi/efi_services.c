/* GEMU EFI's services: the system table and its boot and runtime services,
 * the handle database, events, variables and the console, all answered in
 * the host when an image's call reaches gemu_efi_call (see efi_ia64.c for
 * how it gets there).  GEMU_EFI_TRACE=1 logs every call to stderr. */
#include "efi_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EFI_RETRY UINT64_C(0x5952544552494645)          /* "EFIRETRY" in r9 */
#define EVT_SIGNAL_EXIT_BOOT_SERVICES       0x00000201u
#define EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE   0x60000202u

#define G(d1, d2, d3, a, b, c, d, e_, f, g, h) { \
    (uint8_t)(d1), (uint8_t)((d1) >> 8), (uint8_t)((d1) >> 16), (uint8_t)((uint32_t)(d1) >> 24), \
    (uint8_t)(d2), (uint8_t)((d2) >> 8), (uint8_t)(d3), (uint8_t)((d3) >> 8), \
    a, b, c, d, e_, f, g, h }

const uint8_t efi_guid_loaded_image[16] =
    G(0x5B1B31A1, 0x9562, 0x11D2, 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_device_path[16] =
    G(0x09576E91, 0x6D3F, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_block_io[16] =
    G(0x964E5B21, 0x6459, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_disk_io[16] =
    G(0xCE345171, 0xBA0B, 0x11D2, 0x8E, 0x4F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_sfs[16] =
    G(0x964E5B22, 0x6459, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_text_in[16] =
    G(0x387477C1, 0x69C7, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_text_out[16] =
    G(0x387477C2, 0x69C7, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_file_info[16] =
    G(0x09576E92, 0x6D3F, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_fs_info[16] =
    G(0x09576E93, 0x6D3F, 0x11D2, 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B);
const uint8_t efi_guid_fs_label[16] =
    G(0xDB47D7D3, 0xFE81, 0x11D3, 0x9A, 0x35, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D);
const uint8_t efi_guid_global[16] =
    G(0x8BE4DF61, 0x93CA, 0x11D2, 0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C);
const uint8_t efi_guid_sal[16] =
    G(0xEB9D2D32, 0x2D88, 0x11D3, 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D);
static const uint8_t guid_acpi20[16] =
    G(0x8868E871, 0xE4F1, 0x11D3, 0xBC, 0x22, 0x00, 0x80, 0xC7, 0x3C, 0x88, 0x81);
static const uint8_t guid_acpi10[16] =
    G(0xEB9D2D30, 0x2D88, 0x11D3, 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D);
static const uint8_t guid_fpswa[16] =             /* c41b6531-97b9-11d3-9a29-0090273fc14d */
    { 0x31, 0x65, 0x1B, 0xC4, 0xB9, 0x97, 0xD3, 0x11,
      0x9A, 0x29, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D };
static const uint8_t guid_gop[16] =
    G(0x9042A9DE, 0x23DC, 0x4A38, 0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A);
static const uint8_t guid_uga_draw[16] =
    G(0x982C298B, 0xF4FA, 0x41CB, 0xB8, 0x38, 0x77, 0xAA, 0x68, 0x8F, 0xB8, 0x39);
static const uint8_t guid_smbios[16] =
    G(0xEB9D2D31, 0x2D88, 0x11D3, 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D);

static const char *const service_names[] = {
#define X(name, fn) #name,
    EFI_SERVICES(X)
#undef X
};
static EfiServiceFn *const service_fns[] = {
#define X(name, fn) fn,
    EFI_SERVICES(X)
#undef X
};

bool efi_guid_eq(const uint8_t *a, const uint8_t *b) {
    return !memcmp(a, b, 16);
}

uint32_t efi_crc32(const void *data, size_t len, uint32_t crc) {
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static uint64_t now_ns(GemuEfi *e) {
    return e->p.clock_ns ? e->p.clock_ns(e->p.ud) : e->st.clock_ns;
}

/* ── Handles and protocols ────────────────────────────────────────────── */

uint64_t efi_new_handle(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    for (int i = 0; i < EFI_MAX_HANDLES; i++)
        if (!r->handle_live[i]) {
            r->handle_live[i] = 1;
            return r->handles + (uint64_t)i * 16;
        }
    return 0;
}

int efi_handle_index(GemuEfi *e, uint64_t h) {
    EfiRun *r = &e->st.run;
    h = EFI_PHYS(h);
    if (h < r->handles || (h - r->handles) % 16) return -1;
    uint64_t i = (h - r->handles) / 16;
    return i < EFI_MAX_HANDLES && r->handle_live[i] ? (int)i : -1;
}

static int proto_find(GemuEfi *e, uint64_t h, const uint8_t *guid) {
    EfiRun *r = &e->st.run;
    for (int i = 0; i < r->n_protos; i++)
        if (r->protos[i].handle == h && efi_guid_eq(r->protos[i].guid, guid)) return i;
    return -1;
}

bool efi_install(GemuEfi *e, uint64_t h, const uint8_t guid[16], uint64_t iface) {
    EfiRun *r = &e->st.run;
    h = EFI_PHYS(h);
    if (proto_find(e, h, guid) >= 0 || r->n_protos >= EFI_MAX_PROTOS) return false;
    EfiProto *p = &r->protos[r->n_protos++];
    p->handle = h;
    p->iface = iface;
    memcpy(p->guid, guid, 16);
    return true;
}

static void proto_remove(GemuEfi *e, int i) {
    EfiRun *r = &e->st.run;
    uint64_t h = r->protos[i].handle;
    memmove(&r->protos[i], &r->protos[i + 1], (r->n_protos - i - 1) * sizeof r->protos[0]);
    r->n_protos--;
    for (int k = 0; k < r->n_protos; k++)
        if (r->protos[k].handle == h) return;
    int hi = efi_handle_index(e, h);        /* its last protocol: the handle goes */
    if (hi >= 0) r->handle_live[hi] = 0;
}

uint64_t efi_find_proto(GemuEfi *e, uint64_t h, const uint8_t guid[16]) {
    int i = proto_find(e, EFI_PHYS(h), guid);
    return i < 0 ? 0 : e->st.run.protos[i].iface;
}

uint64_t efi_fn(GemuEfi *e, unsigned service) {
    return e->st.run.desc + (uint64_t)service * 16;
}

/* A table header's CRC32 (HeaderSize bytes, the CRC field zero). */
void efi_table_crc(GemuEfi *e, uint64_t table) {
    uint32_t size = (uint32_t)efi_rd(e, table + 12, 4);
    efi_wr(e, table + 16, 0, 4);
    uint8_t *p = efi_mem(e, table, size);
    if (p) efi_wr(e, table + 16, efi_crc32(p, size, 0), 4);
}

/* Argument i of a call: in0-in7, then the memory stack (variadic calls). */
static uint64_t arg(GemuEfi *e, const EfiCall *c, unsigned i) {
    return i < 8 ? c->a[i] : efi_rd(e, c->sp + 16 + (i - 8) * 8, 8);
}

/* ── Boot services ────────────────────────────────────────────────────── */

void bs_success(GemuEfi *e, EfiCall *c) { (void)e; c->status = EFI_SUCCESS; }
void bs_unsupported(GemuEfi *e, EfiCall *c) { (void)e; c->status = EFI_UNSUPPORTED; }

void bs_raise_tpl(GemuEfi *e, EfiCall *c) {
    c->status = e->st.run.tpl;
    e->st.run.tpl = (uint32_t)c->a[0];
}

void bs_restore_tpl(GemuEfi *e, EfiCall *c) {
    e->st.run.tpl = (uint32_t)c->a[0];
    c->status = EFI_SUCCESS;
}

static bool type_ok(uint64_t t) {
    return (t < EfiMaxMemoryType && t != EfiConventionalMemory) || (t >= 0x80000000u && t <= 0xFFFFFFFFu);
}

void bs_allocate_pages(GemuEfi *e, EfiCall *c) {
    uint64_t how = c->a[0], type = c->a[1], pages = c->a[2];
    if (how > EFI_ALLOC_ADDRESS || !type_ok(type) || !efi_mem_ok(e, c->a[3], 8)) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    uint64_t a = efi_alloc_pages(e, (int)how, (uint32_t)type, pages, efi_rd(e, c->a[3], 8));
    if (!a) {
        c->status = how == EFI_ALLOC_ADDRESS ? EFI_NOT_FOUND : EFI_OUT_OF_RESOURCES;
        return;
    }
    efi_wr(e, c->a[3], a, 8);
    c->status = EFI_SUCCESS;
}

void bs_free_pages(GemuEfi *e, EfiCall *c) {
    c->status = efi_free_pages(e, EFI_PHYS(c->a[0]), c->a[1]) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

#define DESC_SIZE 48u

void bs_get_memory_map(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    uint64_t need = (uint64_t)r->n_map * DESC_SIZE;
    uint64_t have = efi_rd(e, c->a[0], 8);
    if (!efi_wr(e, c->a[0], need, 8)) { c->status = EFI_INVALID_PARAMETER; return; }
    efi_wr(e, c->a[3], DESC_SIZE, 8);
    efi_wr(e, c->a[4], 1, 4);
    if (have < need) { c->status = EFI_BUFFER_TOO_SMALL; return; }
    uint8_t *p = efi_mem(e, c->a[1], need);
    if (!p) { c->status = EFI_INVALID_PARAMETER; return; }
    memset(p, 0, need);
    for (unsigned i = 0; i < r->n_map; i++, p += DESC_SIZE) {
        memcpy(p, &r->map[i].type, 4);
        memcpy(p + 8, &r->map[i].start, 8);
        memcpy(p + 24, &r->map[i].pages, 8);
        memcpy(p + 32, &r->map[i].attr, 8);
    }
    efi_wr(e, c->a[2], r->map_key, 8);
    c->status = EFI_SUCCESS;
}

void bs_allocate_pool(GemuEfi *e, EfiCall *c) {
    if (!type_ok(c->a[0]) || !efi_mem_ok(e, c->a[2], 8)) { c->status = EFI_INVALID_PARAMETER; return; }
    uint64_t a = efi_alloc_pool(e, (uint32_t)c->a[0], c->a[1]);
    if (!a) { c->status = EFI_OUT_OF_RESOURCES; return; }
    efi_wr(e, c->a[2], a, 8);
    c->status = EFI_SUCCESS;
}

void bs_free_pool(GemuEfi *e, EfiCall *c) {
    c->status = efi_free_pool(e, c->a[0]) ? EFI_SUCCESS : EFI_INVALID_PARAMETER;
}

/* Events */

static int event_index(GemuEfi *e, uint64_t ev) {
    EfiRun *r = &e->st.run;
    ev = EFI_PHYS(ev);
    if (ev < r->events || (ev - r->events) % 16) return -1;
    uint64_t i = (ev - r->events) / 16;
    return i < EFI_MAX_EVENTS && r->ev[i].live ? (int)i : -1;
}

static uint64_t event_new(GemuEfi *e, uint32_t type, uint32_t tpl, uint64_t notify,
                          uint64_t ctx, uint8_t kind) {
    EfiRun *r = &e->st.run;
    for (int i = 0; i < EFI_MAX_EVENTS; i++) {
        EfiEvent *v = &r->ev[i];
        if (v->live) continue;
        memset(v, 0, sizeof *v);
        v->live = 1;
        v->type = type;
        v->tpl = tpl;
        v->notify = notify;
        v->ctx = ctx;
        v->kind = kind;
        return r->events + (uint64_t)i * 16;
    }
    return 0;
}

/* Is event i signalled (timers fire here)? */
static bool event_ready(GemuEfi *e, int i) {
    EfiEvent *v = &e->st.run.ev[i];
    if (v->kind == EFI_EVENT_KEY) return e->st.run.key_n > 0;
    if (v->timer && now_ns(e) >= v->trigger_ns) {
        v->signaled = 1;
        if (v->timer == 1 && v->period_ns) v->trigger_ns += v->period_ns;
        else v->timer = 0;
    }
    return v->signaled;
}

void bs_create_event(GemuEfi *e, EfiCall *c) {
    static bool warned;
    uint32_t type = (uint32_t)c->a[0];
    if (c->a[2] && type != EVT_SIGNAL_EXIT_BOOT_SERVICES &&
        type != EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE && !warned) {
        warned = true;
        fprintf(stderr, "GEMU EFI: notify functions of events of type %#x aren't called yet\n",
                type);
    }
    uint64_t ev = event_new(e, (uint32_t)c->a[0], (uint32_t)c->a[1], c->a[2], c->a[3],
                            EFI_EVENT_PLAIN);
    if (!ev) { c->status = EFI_OUT_OF_RESOURCES; return; }
    c->status = efi_wr(e, c->a[4], ev, 8) ? EFI_SUCCESS : EFI_INVALID_PARAMETER;
}

void bs_set_timer(GemuEfi *e, EfiCall *c) {
    int i = event_index(e, c->a[0]);
    if (i < 0 || c->a[1] > 2) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiEvent *v = &e->st.run.ev[i];
    uint64_t ns = c->a[2] * 100;
    v->timer = (uint8_t)c->a[1];
    v->period_ns = c->a[1] == 1 ? (ns ? ns : 1000000) : 0;
    v->trigger_ns = now_ns(e) + ns;
    c->status = EFI_SUCCESS;
}

void bs_wait_for_event(GemuEfi *e, EfiCall *c) {
    uint64_t n = c->a[0];
    if (!n || n > 64) { c->status = EFI_INVALID_PARAMETER; return; }
    for (uint64_t k = 0; k < n; k++) {
        int i = event_index(e, efi_rd(e, c->a[1] + 8 * k, 8));
        if (i < 0) {
            efi_wr(e, c->a[2], k, 8);
            c->status = EFI_INVALID_PARAMETER;
            return;
        }
        if (event_ready(e, i)) {
            if (e->st.run.ev[i].kind != EFI_EVENT_KEY) e->st.run.ev[i].signaled = 0;
            efi_wr(e, c->a[2], k, 8);
            c->status = EFI_SUCCESS;
            return;
        }
    }
    c->retry = true;
}

void bs_signal_event(GemuEfi *e, EfiCall *c) {
    int i = event_index(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    e->st.run.ev[i].signaled = 1;
    c->status = EFI_SUCCESS;
}

void bs_close_event(GemuEfi *e, EfiCall *c) {
    int i = event_index(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    e->st.run.ev[i].live = 0;
    c->status = EFI_SUCCESS;
}

void bs_check_event(GemuEfi *e, EfiCall *c) {
    int i = event_index(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    if (event_ready(e, i)) {
        if (e->st.run.ev[i].kind != EFI_EVENT_KEY) e->st.run.ev[i].signaled = 0;
        c->status = EFI_SUCCESS;
    } else {
        c->status = EFI_NOT_READY;
    }
}

/* Protocols */

void bs_install_protocol(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    if (!efi_mem_ok(e, c->a[0], 8) || !efi_read_guid(e, c->a[1], guid) || c->a[2]) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    uint64_t h = efi_rd(e, c->a[0], 8);
    bool fresh = !h;
    if (fresh && !(h = efi_new_handle(e))) { c->status = EFI_OUT_OF_RESOURCES; return; }
    if (!fresh && efi_handle_index(e, h) < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    if (!efi_install(e, h, guid, c->a[3])) {
        c->status = fresh ? EFI_OUT_OF_RESOURCES : EFI_INVALID_PARAMETER;
        return;
    }
    efi_wr(e, c->a[0], h, 8);
    c->status = EFI_SUCCESS;
}

void bs_reinstall_protocol(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    if (!efi_read_guid(e, c->a[1], guid)) { c->status = EFI_INVALID_PARAMETER; return; }
    int i = proto_find(e, EFI_PHYS(c->a[0]), guid);
    if (i < 0 || e->st.run.protos[i].iface != c->a[2]) { c->status = EFI_NOT_FOUND; return; }
    e->st.run.protos[i].iface = c->a[3];
    c->status = EFI_SUCCESS;
}

void bs_uninstall_protocol(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    if (!efi_read_guid(e, c->a[1], guid)) { c->status = EFI_INVALID_PARAMETER; return; }
    int i = proto_find(e, EFI_PHYS(c->a[0]), guid);
    if (i < 0 || e->st.run.protos[i].iface != c->a[2]) { c->status = EFI_NOT_FOUND; return; }
    proto_remove(e, i);
    c->status = EFI_SUCCESS;
}

void bs_handle_protocol(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    if (efi_handle_index(e, c->a[0]) < 0 || !efi_read_guid(e, c->a[1], guid) ||
        !efi_mem_ok(e, c->a[2], 8)) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    int i = proto_find(e, EFI_PHYS(c->a[0]), guid);
    if (i < 0) { c->status = EFI_UNSUPPORTED; return; }
    efi_wr(e, c->a[2], e->st.run.protos[i].iface, 8);
    c->status = EFI_SUCCESS;
}

void bs_open_protocol(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    if (efi_handle_index(e, c->a[0]) < 0 || !efi_read_guid(e, c->a[1], guid)) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    int i = proto_find(e, EFI_PHYS(c->a[0]), guid);
    if (i < 0) { c->status = EFI_UNSUPPORTED; return; }
    if (c->a[2]) efi_wr(e, c->a[2], e->st.run.protos[i].iface, 8);
    c->status = EFI_SUCCESS;
}

/* The handles with `guid` (all handles if NULL), into a host list. */
static unsigned handles_with(GemuEfi *e, const uint8_t *guid, uint64_t *out) {
    EfiRun *r = &e->st.run;
    unsigned n = 0;
    for (int i = 0; i < EFI_MAX_HANDLES; i++) {
        if (!r->handle_live[i]) continue;
        uint64_t h = r->handles + (uint64_t)i * 16;
        if (!guid || proto_find(e, h, guid) >= 0) out[n++] = h;
    }
    return n;
}

static bool search(GemuEfi *e, uint64_t type, uint64_t guid_addr, uint64_t *out, unsigned *n) {
    uint8_t guid[16];
    if (type == 0) { *n = handles_with(e, NULL, out); return true; }
    if (type != 2 || !efi_read_guid(e, guid_addr, guid)) return false;
    *n = handles_with(e, guid, out);
    return true;
}

void bs_locate_handle(GemuEfi *e, EfiCall *c) {
    uint64_t list[EFI_MAX_HANDLES];
    unsigned n;
    if (!search(e, c->a[0], c->a[1], list, &n) || !efi_mem_ok(e, c->a[3], 8)) {
        c->status = c->a[0] == 1 ? EFI_NOT_FOUND : EFI_INVALID_PARAMETER;
        return;
    }
    uint64_t have = efi_rd(e, c->a[3], 8);
    efi_wr(e, c->a[3], (uint64_t)n * 8, 8);
    if (!n) { c->status = EFI_NOT_FOUND; return; }
    if (have < (uint64_t)n * 8) { c->status = EFI_BUFFER_TOO_SMALL; return; }
    uint8_t *p = efi_mem(e, c->a[4], (uint64_t)n * 8);
    if (!p) { c->status = EFI_INVALID_PARAMETER; return; }
    memcpy(p, list, (size_t)n * 8);
    c->status = EFI_SUCCESS;
}

void bs_locate_handle_buffer(GemuEfi *e, EfiCall *c) {
    uint64_t list[EFI_MAX_HANDLES];
    unsigned n;
    if (!search(e, c->a[0], c->a[1], list, &n)) { c->status = EFI_INVALID_PARAMETER; return; }
    efi_wr(e, c->a[3], n, 8);
    if (!n) { c->status = EFI_NOT_FOUND; return; }
    uint64_t buf = efi_alloc_pool(e, EfiBootServicesData, (uint64_t)n * 8);
    uint8_t *p = buf ? efi_mem(e, buf, (uint64_t)n * 8) : NULL;
    if (!p) { c->status = EFI_OUT_OF_RESOURCES; return; }
    memcpy(p, list, (size_t)n * 8);
    efi_wr(e, c->a[4], buf, 8);
    c->status = EFI_SUCCESS;
}

void bs_locate_protocol(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    if (!efi_read_guid(e, c->a[0], guid) || !efi_mem_ok(e, c->a[2], 8)) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    EfiRun *r = &e->st.run;
    for (int i = 0; i < r->n_protos; i++)
        if (efi_guid_eq(r->protos[i].guid, guid)) {
            efi_wr(e, c->a[2], r->protos[i].iface, 8);
            c->status = EFI_SUCCESS;
            return;
        }
    efi_wr(e, c->a[2], 0, 8);
    c->status = EFI_NOT_FOUND;
}

uint64_t efi_dp_size(GemuEfi *e, uint64_t dp) {
    uint64_t off = 0;
    for (unsigned i = 0; i < 64; i++) {
        uint8_t type = (uint8_t)efi_rd(e, dp + off, 1);
        uint16_t len = (uint16_t)efi_rd(e, dp + off + 2, 2);
        if (!efi_mem_ok(e, dp + off, 4) || len < 4) return 0;
        off += len;
        if (type == 0x7F && (uint8_t)efi_rd(e, dp + off - len + 1, 1) == 0xFF) return off;
    }
    return 0;
}

/* The handle with `protocol` whose device path is the longest start of
 * *dp; *dp moves past it. */
void bs_locate_device_path(GemuEfi *e, EfiCall *c) {
    uint8_t guid[16];
    uint64_t dp = efi_rd(e, c->a[1], 8);
    uint64_t len = dp ? efi_dp_size(e, dp) : 0;
    if (!efi_read_guid(e, c->a[0], guid) || !len) { c->status = EFI_INVALID_PARAMETER; return; }
    const uint8_t *want = efi_mem(e, dp, len);
    EfiRun *r = &e->st.run;
    uint64_t best = 0, best_n = 0;
    bool found = false;
    for (int i = 0; i < r->n_protos; i++) {
        if (!efi_guid_eq(r->protos[i].guid, efi_guid_device_path)) continue;
        uint64_t h = r->protos[i].handle, hp = r->protos[i].iface;
        if (proto_find(e, h, guid) < 0) continue;
        uint64_t n = efi_dp_size(e, hp);
        if (n < 4) continue;
        n -= 4;                                 /* without its end node */
        const uint8_t *have = efi_mem(e, hp, n);
        if (have && n <= len - 4 && !memcmp(have, want, n) && (!found || n > best_n)) {
            found = true;
            best = h;
            best_n = n;
        }
    }
    if (!found) { c->status = EFI_NOT_FOUND; return; }
    efi_wr(e, c->a[2], best, 8);
    efi_wr(e, c->a[1], dp + best_n, 8);
    c->status = EFI_SUCCESS;
}

void bs_install_config_table(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    uint8_t guid[16];
    if (!efi_read_guid(e, c->a[0], guid)) { c->status = EFI_INVALID_PARAMETER; return; }
    int at = -1;
    for (int i = 0; i < r->n_config; i++)
        if (efi_guid_eq(efi_mem(e, r->config + 24u * i, 16), guid)) at = i;
    if (at >= 0 && !c->a[1]) {                  /* remove */
        uint8_t *t = efi_mem(e, r->config, 24u * EFI_MAX_CONFIG);
        memmove(t + 24 * at, t + 24 * (at + 1), 24u * (r->n_config - at - 1));
        r->n_config--;
    } else if (at >= 0) {
        efi_wr(e, r->config + 24u * at + 16, c->a[1], 8);
    } else if (!c->a[1]) {
        c->status = EFI_NOT_FOUND;
        return;
    } else {
        if (r->n_config >= EFI_MAX_CONFIG) { c->status = EFI_OUT_OF_RESOURCES; return; }
        memcpy(efi_mem(e, r->config + 24u * r->n_config, 16), guid, 16);
        efi_wr(e, r->config + 24u * r->n_config + 16, c->a[1], 8);
        r->n_config++;
    }
    efi_wr(e, r->systab + 104, r->n_config, 8);
    efi_table_crc(e, r->systab);
    c->status = EFI_SUCCESS;
}

/* Events of `type` with notify functions, to be called before a service
 * goes on: notify_start picks them (once), notify_next asks for the next
 * call - true while there is one. */

static void notify_start(GemuEfi *e, unsigned service, uint32_t type) {
    EfiRun *r = &e->st.run;
    r->notifying = (uint16_t)service;
    r->notify_left = 0;
    for (int i = 0; i < EFI_MAX_EVENTS; i++)
        if (r->ev[i].live && r->ev[i].type == type && r->ev[i].notify)
            r->notify_left |= UINT64_C(1) << i;
}

static bool notify_next(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    while (r->notify_left) {
        int i = __builtin_ctzll(r->notify_left);
        r->notify_left &= r->notify_left - 1;
        if (!r->ev[i].live || !r->ev[i].notify) continue;
        c->call_fn = r->ev[i].notify;
        c->call_arg[0] = r->events + (uint64_t)i * 16;
        c->call_arg[1] = r->ev[i].ctx;
        c->retry = true;
        return true;
    }
    r->notifying = 0;
    return false;
}

/* ExitBootServices(ImageHandle, MapKey): the EXIT_BOOT_SERVICES events'
 * notify functions run first. */
void bs_exit_boot_services(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    if (r->notifying != EFI_SVC_ExitBootServices) {
        if (c->a[1] != r->map_key) { c->status = EFI_INVALID_PARAMETER; return; }
        notify_start(e, EFI_SVC_ExitBootServices, EVT_SIGNAL_EXIT_BOOT_SERVICES);
    }
    if (notify_next(e, c)) return;
    if (c->a[1] != r->map_key) { c->status = EFI_INVALID_PARAMETER; return; }
    r->exited = 1;
    fprintf(stderr, "GEMU EFI: ExitBootServices: the OS has the machine\n");
    if (e->p.exit_boot)
        e->p.exit_boot(e->p.ud, e->st.con_asked ? efi_con_cols(e) : 0,
                       e->st.con_asked ? efi_con_rows(e) : 0);
    c->status = EFI_SUCCESS;
}

void bs_next_monotonic(GemuEfi *e, EfiCall *c) {
    c->status = efi_wr(e, c->a[0], ++e->st.run.monotonic, 8) ? EFI_SUCCESS
                                                             : EFI_INVALID_PARAMETER;
}

void bs_stall(GemuEfi *e, EfiCall *c) {
    uint64_t now = now_ns(e);
    if (!c->is_retry) e->st.run.stall_until = now + c->a[0] * 1000;
    if (now < e->st.run.stall_until) c->retry = true;
    else c->status = EFI_SUCCESS;
}

void bs_protocols_per_handle(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    uint64_t h = EFI_PHYS(c->a[0]);
    if (efi_handle_index(e, h) < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    unsigned n = 0;
    for (int i = 0; i < r->n_protos; i++) n += r->protos[i].handle == h;
    uint64_t buf = efi_alloc_pool(e, EfiBootServicesData, (uint64_t)n * 24);
    if (!buf) { c->status = EFI_OUT_OF_RESOURCES; return; }
    unsigned k = 0;
    for (int i = 0; i < r->n_protos; i++) {
        if (r->protos[i].handle != h) continue;
        uint64_t g = buf + (uint64_t)n * 8 + 16u * k;
        memcpy(efi_mem(e, g, 16), r->protos[i].guid, 16);
        efi_wr(e, buf + 8u * k++, g, 8);
    }
    efi_wr(e, c->a[1], buf, 8);
    efi_wr(e, c->a[2], n, 8);
    c->status = EFI_SUCCESS;
}

/* InstallMultipleProtocolInterfaces(Handle *, guid, iface, ..., NULL) */
void bs_install_multiple(GemuEfi *e, EfiCall *c) {
    if (!efi_mem_ok(e, c->a[0], 8)) { c->status = EFI_INVALID_PARAMETER; return; }
    uint64_t h = efi_rd(e, c->a[0], 8);
    bool fresh = !h;
    if (fresh && !(h = efi_new_handle(e))) { c->status = EFI_OUT_OF_RESOURCES; return; }
    unsigned first = e->st.run.n_protos;
    for (unsigned i = 1; i < 64; i += 2) {
        uint64_t g = arg(e, c, i);
        uint8_t guid[16];
        if (!g) break;
        if (!efi_read_guid(e, g, guid) || !efi_install(e, h, guid, arg(e, c, i + 1))) {
            while (e->st.run.n_protos > first) proto_remove(e, e->st.run.n_protos - 1);
            c->status = EFI_INVALID_PARAMETER;
            return;
        }
    }
    efi_wr(e, c->a[0], h, 8);
    c->status = EFI_SUCCESS;
}

void bs_uninstall_multiple(GemuEfi *e, EfiCall *c) {
    uint64_t h = EFI_PHYS(c->a[0]);
    for (unsigned i = 1; i < 64; i += 2) {
        uint64_t g = arg(e, c, i);
        uint8_t guid[16];
        if (!g) break;
        int p = efi_read_guid(e, g, guid) ? proto_find(e, h, guid) : -1;
        if (p >= 0) proto_remove(e, p);
    }
    c->status = EFI_SUCCESS;
}

void bs_calculate_crc32(GemuEfi *e, EfiCall *c) {
    uint8_t *p = efi_mem(e, c->a[0], c->a[1]);
    if ((!p && c->a[1]) || !c->a[1]) { c->status = EFI_INVALID_PARAMETER; return; }
    efi_wr(e, c->a[2], efi_crc32(p, c->a[1], 0), 4);
    c->status = EFI_SUCCESS;
}

void bs_copy_mem(GemuEfi *e, EfiCall *c) {
    uint8_t *d = efi_mem(e, c->a[0], c->a[2]), *s = efi_mem(e, c->a[1], c->a[2]);
    if (d && s) memmove(d, s, c->a[2]);
    c->status = EFI_SUCCESS;
}

void bs_set_mem(GemuEfi *e, EfiCall *c) {
    uint8_t *d = efi_mem(e, c->a[0], c->a[1]);
    if (d) memset(d, (int)(c->a[2] & 0xFF), c->a[1]);
    c->status = EFI_SUCCESS;
}

/* ── Runtime services ─────────────────────────────────────────────────── */

void rt_unsupported(GemuEfi *e, EfiCall *c) { (void)e; c->status = EFI_UNSUPPORTED; }

void rt_get_time(GemuEfi *e, EfiCall *c) {
    uint8_t *t = efi_mem(e, c->a[0], 16);
    if (!t) { c->status = EFI_INVALID_PARAMETER; return; }
    time_t now = e->p.unix_time ? (time_t)e->p.unix_time(e->p.ud) : 0;
    struct tm *tm = gmtime(&now);
    memset(t, 0, 16);
    if (tm) {
        uint16_t y = (uint16_t)(tm->tm_year + 1900);
        memcpy(t, &y, 2);
        t[2] = (uint8_t)(tm->tm_mon + 1);
        t[3] = (uint8_t)tm->tm_mday;
        t[4] = (uint8_t)tm->tm_hour;
        t[5] = (uint8_t)tm->tm_min;
        t[6] = (uint8_t)tm->tm_sec;
    }
    t[12] = 0xFF;                       /* EFI_UNSPECIFIED_TIMEZONE 0x07FF */
    t[13] = 0x07;
    if (c->a[1] && efi_mem_ok(e, c->a[1], 12)) {
        efi_wr(e, c->a[1], 1, 4);               /* resolution: 1 Hz */
        efi_wr(e, c->a[1] + 4, 50000000, 4);    /* accuracy: 50 ppm, in 1e-6 ppm */
        efi_wr(e, c->a[1] + 8, 0, 1);
    }
    c->status = EFI_SUCCESS;
}

/* A runtime address as the OS now sees it (pa itself outside the map). */
static bool to_virtual(EfiRun *r, uint64_t pa, uint64_t *va) {
    for (unsigned i = 0; i < r->n_vmap; i++)
        if (pa - r->vmap[i].pa < r->vmap[i].size) {
            *va = r->vmap[i].va + (pa - r->vmap[i].pa);
            return true;
        }
    return false;
}

static uint64_t virtual_of(GemuEfi *e, uint64_t pa) {
    uint64_t va;
    return to_virtual(&e->st.run, pa, &va) ? va : 0;
}

/* Rewrite the pointer stored at pa (8 bytes) for the virtual map. */
static void convert_at(GemuEfi *e, uint64_t pa) {
    uint64_t v = efi_rd(e, pa, 8), va;
    if (v && to_virtual(&e->st.run, EFI_PHYS(v), &va)) efi_wr(e, pa, va, 8);
}

/* SetVirtualAddressMap(MapSize, DescriptorSize, Version, VirtualMap): the
 * OS gives the runtime regions virtual addresses and from now on calls the
 * runtime services through them, with its own virtual pointers.  The
 * firmware's own pointers the OS follows move with it: the services'
 * function descriptors, the runtime services table, the system table's
 * pointers, the FPSWA interface.  The SAL system table and the
 * configuration tables keep physical addresses, as the OS maps them itself. */
void rt_set_virtual_map(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    uint64_t size = c->a[0], dsize = c->a[1];
    if (r->notifying != EFI_SVC_SetVirtualAddressMap) {
        if (r->virtual_mode || !r->exited) { c->status = EFI_UNSUPPORTED; return; }
        if (dsize < 40 || c->a[2] != 1 || size % dsize || !efi_mem_ok(e, c->a[3], size)) {
            c->status = EFI_INVALID_PARAMETER;
            return;
        }
        unsigned n = 0;
        for (uint64_t off = 0; off < size; off += dsize) {
            uint64_t d = c->a[3] + off;
            if (!(efi_rd(e, d + 32, 8) >> 63)) continue;        /* not EFI_MEMORY_RUNTIME */
            if (n == EFI_MAX_VMAP) { c->status = EFI_OUT_OF_RESOURCES; return; }
            r->vmap[n].pa = efi_rd(e, d + 8, 8);
            r->vmap[n].va = efi_rd(e, d + 16, 8);
            r->vmap[n].size = efi_rd(e, d + 24, 8) * EFI_PAGE;
            n++;
        }
        r->n_vmap = (uint8_t)n;     /* ConvertPointer works from here */
        /* Runtime drivers convert their pointers in their notify functions. */
        notify_start(e, EFI_SVC_SetVirtualAddressMap, EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE);
    }
    e->xlate = false;           /* the rest is the firmware's own, physical */
    if (notify_next(e, c)) return;
    r->virtual_mode = 1;
    efi_image_to_virtual(e, virtual_of);
    for (unsigned s = 0; s < EFI_SVC_COUNT; s++) convert_at(e, r->desc + (uint64_t)s * 16);
    for (unsigned i = 0; i < 11; i++) convert_at(e, r->rt + 24 + 8 * i);
    efi_table_crc(e, r->rt);
    convert_at(e, r->systab + 24);                              /* FirmwareVendor */
    convert_at(e, r->systab + 88);                              /* RuntimeServices */
    convert_at(e, r->systab + 112);                             /* ConfigurationTable */
    efi_table_crc(e, r->systab);
    if (r->fpswa) {
        convert_at(e, r->fpswa + 16);                           /* the entry, then */
        convert_at(e, r->fpswa + 8);                            /* its descriptor */
    }
    c->status = EFI_SUCCESS;
}

/* ConvertPointer(DebugDisposition, Address): for drivers converting their
 * own pointers - here only while SetVirtualAddressMap's map holds. */
void rt_convert_pointer(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    if (!r->n_vmap) { c->status = EFI_UNSUPPORTED; return; }
    if (!efi_mem_ok(e, c->a[1], 8)) { c->status = EFI_INVALID_PARAMETER; return; }
    uint64_t v = efi_rd(e, c->a[1], 8), va;
    if (!v && (c->a[0] & 1)) { c->status = EFI_SUCCESS; return; }   /* EFI_OPTIONAL_PTR */
    if (!to_virtual(r, EFI_PHYS(v), &va)) { c->status = EFI_NOT_FOUND; return; }
    efi_wr(e, c->a[1], va, 8);
    c->status = EFI_SUCCESS;
}

void rt_next_high_monotonic(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    r->monotonic += UINT64_C(1) << 32;
    c->status = efi_wr(e, c->a[0], (uint32_t)(r->monotonic >> 32), 4) ? EFI_SUCCESS
                                                                     : EFI_INVALID_PARAMETER;
}

void rt_reset_system(GemuEfi *e, EfiCall *c) {
    if (c->a[0] == 2) { if (e->p.power_off) e->p.power_off(e->p.ud); }
    else if (e->p.reset) e->p.reset(e->p.ud);
    c->status = EFI_SUCCESS;
}

/* Variables: records in r->vars - u32 size, u32 attributes, the GUID, u32
 * name length (CHAR16s, with the NUL), u32 data length, name, data. */

#define VAR_HDR 32u

static uint32_t rec_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static int var_find(GemuEfi *e, const uint8_t *guid, const uint16_t *name, uint32_t nlen) {
    EfiRun *r = &e->st.run;
    for (uint32_t off = 0; off < r->var_used; off += rec_u32(r->vars + off)) {
        const uint8_t *p = r->vars + off;
        if (rec_u32(p) < VAR_HDR) break;
        if (efi_guid_eq(p + 8, guid) && rec_u32(p + 24) == nlen &&
            !memcmp(p + VAR_HDR, name, nlen * 2))
            return (int)off;
    }
    return -1;
}

/* The non-volatile store: "GEMUNVAR", u32 version 1, u32 the records'
 * length, the NV variables' records (as in r->vars), u32 CRC-32 of all
 * before it. */
#define EFI_VARIABLE_NON_VOLATILE 1u
#define NV_MAGIC "GEMUNVAR"

static void nv_sync(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    e->nv_used = 0;
    for (uint32_t off = 0; off < r->var_used; off += rec_u32(r->vars + off)) {
        const uint8_t *p = r->vars + off;
        if (rec_u32(p) < VAR_HDR) break;
        if (!(rec_u32(p + 4) & EFI_VARIABLE_NON_VOLATILE)) continue;
        memcpy(e->nv + e->nv_used, p, rec_u32(p));
        e->nv_used += rec_u32(p);
    }
    if (!e->p.nvram_write) return;
    static uint8_t out[GEMU_EFI_NVRAM_MAX];
    uint32_t version = 1, crc;
    memcpy(out, NV_MAGIC, 8);
    memcpy(out + 8, &version, 4);
    memcpy(out + 12, &e->nv_used, 4);
    memcpy(out + 16, e->nv, e->nv_used);
    crc = efi_crc32(out, 16 + e->nv_used, 0);
    memcpy(out + 16 + e->nv_used, &crc, 4);
    e->p.nvram_write(e->p.ud, out, 16 + e->nv_used + 4);
}

bool gemu_efi_load_nvram(GemuEfi *e, const void *data, size_t len) {
    const uint8_t *d = data;
    uint32_t version, used, crc;
    if (len < 20 || len > GEMU_EFI_NVRAM_MAX || memcmp(d, NV_MAGIC, 8)) return false;
    memcpy(&version, d + 8, 4);
    memcpy(&used, d + 12, 4);
    if (version != 1 || used > EFI_VAR_STORE || len != 16u + used + 4u) return false;
    memcpy(&crc, d + 16 + used, 4);
    if (efi_crc32(d, 16 + used, 0) != crc) return false;
    for (uint32_t off = 0; off < used;) {           /* every record whole */
        const uint8_t *p = d + 16 + off;
        uint32_t size = used - off >= VAR_HDR ? rec_u32(p) : 0;
        if (size < VAR_HDR || size % 8 || size > used - off ||
            (uint64_t)rec_u32(p + 24) * 2 + rec_u32(p + 28) > size - VAR_HDR ||
            !(rec_u32(p + 4) & EFI_VARIABLE_NON_VOLATILE))
            return false;
        off += size;
    }
    memcpy(e->nv, d + 16, used);
    e->nv_used = used;
    return true;
}

static void var_delete(GemuEfi *e, int off) {
    EfiRun *r = &e->st.run;
    uint32_t size = rec_u32(r->vars + off);
    memmove(r->vars + off, r->vars + off + size, r->var_used - off - size);
    r->var_used -= size;
}

static bool var_put(GemuEfi *e, const uint8_t *guid, const uint16_t *name, uint32_t nlen,
                    uint32_t attrs, const void *data, uint32_t len) {
    EfiRun *r = &e->st.run;
    int old = var_find(e, guid, name, nlen);
    bool nv = attrs & EFI_VARIABLE_NON_VOLATILE;
    if (old >= 0) {
        nv |= rec_u32(r->vars + old + 4) & EFI_VARIABLE_NON_VOLATILE;
        var_delete(e, old);
    }
    if (!len || !attrs) {
        if (nv) nv_sync(e);
        return true;
    }
    uint32_t size = (VAR_HDR + nlen * 2 + len + 7) & ~7u;
    if (size > sizeof r->vars - r->var_used) return false;
    uint8_t *p = r->vars + r->var_used;
    memset(p, 0, size);
    memcpy(p, &size, 4);
    memcpy(p + 4, &attrs, 4);
    memcpy(p + 8, guid, 16);
    memcpy(p + 24, &nlen, 4);
    memcpy(p + 28, &len, 4);
    memcpy(p + VAR_HDR, name, nlen * 2);
    memcpy(p + VAR_HDR + nlen * 2, data, len);
    r->var_used += size;
    if (nv) nv_sync(e);
    return true;
}

static uint32_t name16(const char *s, uint16_t *out, size_t max) {
    uint32_t n = 0;
    while (*s && n + 1 < max) out[n++] = (uint8_t)*s++;
    out[n++] = 0;
    return n;
}

bool efi_var_set(GemuEfi *e, const uint8_t guid[16], const char *name, uint32_t attrs,
                 const void *data, uint32_t len) {
    uint16_t n[64];
    uint32_t nlen = name16(name, n, 64);
    return var_put(e, guid, n, nlen, attrs, data, len);
}

bool efi_var_get(GemuEfi *e, const uint8_t guid[16], const char *name, void *data,
                 uint32_t *len, uint32_t *attrs) {
    uint16_t n[64];
    uint32_t nlen = name16(name, n, 64);
    int off = var_find(e, guid, n, nlen);
    if (off < 0) return false;
    const uint8_t *p = e->st.run.vars + off;
    uint32_t dl = rec_u32(p + 28);
    if (attrs) *attrs = rec_u32(p + 4);
    if (data && *len >= dl) memcpy(data, p + VAR_HDR + nlen * 2, dl);
    *len = dl;
    return true;
}

/* A guest CHAR16 name: its length with the NUL, 0 if bad. */
static uint32_t guest_name(GemuEfi *e, uint64_t addr, uint16_t *out, uint32_t max) {
    for (uint32_t n = 0; n < max; n++) {
        if (!efi_mem_ok(e, addr + 2 * n, 2)) return 0;
        out[n] = (uint16_t)efi_rd(e, addr + 2 * n, 2);
        if (!out[n]) return n + 1;
    }
    return 0;
}

void rt_get_variable(GemuEfi *e, EfiCall *c) {
    uint16_t name[256];
    uint8_t guid[16];
    uint32_t nlen = guest_name(e, c->a[0], name, 256);
    if (!nlen || !efi_read_guid(e, c->a[1], guid) || !efi_mem_ok(e, c->a[3], 8)) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    int off = var_find(e, guid, name, nlen);
    if (off < 0) { c->status = EFI_NOT_FOUND; return; }
    const uint8_t *p = e->st.run.vars + off;
    uint32_t dl = rec_u32(p + 28);
    if (c->a[2]) efi_wr(e, c->a[2], rec_u32(p + 4), 4);
    uint64_t have = efi_rd(e, c->a[3], 8);
    efi_wr(e, c->a[3], dl, 8);
    if (have < dl) { c->status = EFI_BUFFER_TOO_SMALL; return; }
    uint8_t *d = efi_mem(e, c->a[4], dl);
    if (!d && dl) { c->status = EFI_INVALID_PARAMETER; return; }
    memcpy(d, p + VAR_HDR + nlen * 2, dl);
    c->status = EFI_SUCCESS;
}

void rt_get_next_variable(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    uint16_t name[256];
    uint8_t guid[16];
    uint32_t nlen = guest_name(e, c->a[1], name, 256);
    if (!nlen || !efi_read_guid(e, c->a[2], guid)) { c->status = EFI_INVALID_PARAMETER; return; }
    uint32_t off = 0;
    if (nlen > 1) {
        int at = var_find(e, guid, name, nlen);
        if (at < 0) { c->status = EFI_NOT_FOUND; return; }
        off = (uint32_t)at + rec_u32(r->vars + at);
    }
    if (off >= r->var_used) { c->status = EFI_NOT_FOUND; return; }
    const uint8_t *p = r->vars + off;
    uint32_t n = rec_u32(p + 24);
    uint64_t have = efi_rd(e, c->a[0], 8);
    efi_wr(e, c->a[0], (uint64_t)n * 2, 8);
    if (have < (uint64_t)n * 2) { c->status = EFI_BUFFER_TOO_SMALL; return; }
    uint8_t *d = efi_mem(e, c->a[1], (uint64_t)n * 2);
    uint8_t *g = efi_mem(e, c->a[2], 16);
    if (!d || !g) { c->status = EFI_INVALID_PARAMETER; return; }
    memcpy(d, p + VAR_HDR, (size_t)n * 2);
    memcpy(g, p + 8, 16);
    c->status = EFI_SUCCESS;
}

void rt_set_variable(GemuEfi *e, EfiCall *c) {
    uint16_t name[256];
    uint8_t guid[16];
    uint32_t nlen = guest_name(e, c->a[0], name, 256);
    uint64_t len = c->a[3];
    const uint8_t *d = len ? efi_mem(e, c->a[4], len) : NULL;
    if (nlen < 2 || !efi_read_guid(e, c->a[1], guid) || (len && !d) || len > 0x10000) {
        c->status = EFI_INVALID_PARAMETER;
        return;
    }
    c->status = var_put(e, guid, name, nlen, (uint32_t)c->a[2], d, (uint32_t)len)
                ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
}

/* ── The console ──────────────────────────────────────────────────────── */

static const struct { uint8_t cols, rows; } con_modes[] = { { 80, 25 }, { 0, 0 }, { 100, 37 } };
#define CON_MODES 3

/* A text mode is there if the screen's mode holds it (640x480: 80x25 only). */
static bool con_mode_ok(const GemuEfi *e, uint64_t m) {
    unsigned w, h;
    if (m >= CON_MODES || !con_modes[m].cols) return false;
    efi_gfx_size(efi_gfx_mode(e), &w, &h);
    return con_modes[m].cols * 8u <= w && con_modes[m].rows * 16u <= h;
}

static void con_mode_update(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    uint64_t m = r->con_mode_addr;
    efi_wr(e, m, CON_MODES, 4);
    efi_wr(e, m + 4, r->con_mode, 4);
    efi_wr(e, m + 8, e->st.attr & 0x7F, 4);
    efi_wr(e, m + 12, e->st.col, 4);
    efi_wr(e, m + 16, e->st.row, 4);
    efi_wr(e, m + 20, r->con_visible, 1);
}

static void con_set_mode(GemuEfi *e, unsigned mode) {
    EfiRun *r = &e->st.run;
    r->con_mode = (uint8_t)mode;
    efi_con_cursor(e, false);
    e->st.cols = con_modes[mode].cols;
    e->st.rows = con_modes[mode].rows;
    efi_con_attr(e, EFI_NORMAL);
    efi_con_clear(e);
    efi_con_cursor(e, r->con_visible);
    con_mode_update(e);
}

void efi_con_in_key(GemuEfi *e, int key) {
    EfiRun *r = &e->st.run;
    uint16_t scan = 0, ch = 0;
    switch (key) {
    case EFI_KEY_ENTER:     ch = 13; break;
    case EFI_KEY_BACKSPACE: ch = 8; break;
    case EFI_KEY_TAB:       ch = 9; break;
    case EFI_KEY_ESC:       scan = 0x17; break;
    case EFI_KEY_UP:        scan = 1; break;
    case EFI_KEY_DOWN:      scan = 2; break;
    case EFI_KEY_RIGHT:     scan = 3; break;
    case EFI_KEY_LEFT:      scan = 4; break;
    case EFI_KEY_HOME:      scan = 5; break;
    case EFI_KEY_END:       scan = 6; break;
    case EFI_KEY_DELETE:    scan = 8; break;
    case EFI_KEY_PGUP:      scan = 9; break;
    case EFI_KEY_PGDN:      scan = 10; break;
    default:
        if (key >= EFI_KEY_F1 && key < EFI_KEY_F1 + 10) scan = (uint16_t)(0x0B + key - EFI_KEY_F1);
        else if (key > 0 && key < 0x100) ch = (uint16_t)key;
        else return;
    }
    if (r->key_n >= EFI_KEY_QUEUE) return;
    unsigned at = (r->key_head + r->key_n) % EFI_KEY_QUEUE;
    r->keys[at][0] = scan;
    r->keys[at][1] = ch;
    r->key_n++;
}

void con_in_reset(GemuEfi *e, EfiCall *c) {
    e->st.run.key_n = 0;
    c->status = EFI_SUCCESS;
}

void con_in_read_key(GemuEfi *e, EfiCall *c) {
    EfiRun *r = &e->st.run;
    if (!r->key_n) { c->status = EFI_NOT_READY; return; }
    if (!efi_mem_ok(e, c->a[1], 4)) { c->status = EFI_INVALID_PARAMETER; return; }
    efi_wr(e, c->a[1], r->keys[r->key_head][0], 2);
    efi_wr(e, c->a[1] + 2, r->keys[r->key_head][1], 2);
    r->key_head = (uint16_t)((r->key_head + 1) % EFI_KEY_QUEUE);
    r->key_n--;
    c->status = EFI_SUCCESS;
}

void con_out_reset(GemuEfi *e, EfiCall *c) {
    con_set_mode(e, e->st.run.con_mode);
    c->status = EFI_SUCCESS;
}

void con_out_string(GemuEfi *e, EfiCall *c) {
    uint64_t s = c->a[1];
    for (unsigned n = 0; n < 65536; n++, s += 2) {
        if (!efi_mem_ok(e, s, 2)) { c->status = EFI_INVALID_PARAMETER; return; }
        uint16_t ch = (uint16_t)efi_rd(e, s, 2);
        if (!ch) break;
        if (ch == '\n') {               /* EFI: line feed only */
            unsigned col = e->st.col;
            efi_con_putc(e, '\n');
            efi_con_goto(e, e->st.row, col);
        } else {
            efi_con_putc16(e, ch);
        }
    }
    con_mode_update(e);
    c->status = EFI_SUCCESS;
}

void con_out_test_string(GemuEfi *e, EfiCall *c) { (void)e; c->status = EFI_SUCCESS; }

void con_out_query_mode(GemuEfi *e, EfiCall *c) {
    uint64_t m = c->a[1];
    if (!con_mode_ok(e, m)) { c->status = EFI_UNSUPPORTED; return; }
    efi_wr(e, c->a[2], con_modes[m].cols, 8);
    efi_wr(e, c->a[3], con_modes[m].rows, 8);
    e->st.con_asked = 1;            /* the geometry goes to the OS (ELILO's) */
    c->status = EFI_SUCCESS;
}

void con_out_set_mode(GemuEfi *e, EfiCall *c) {
    uint64_t m = c->a[1];
    if (!con_mode_ok(e, m)) { c->status = EFI_UNSUPPORTED; return; }
    con_set_mode(e, (unsigned)m);
    e->st.con_asked = 1;
    c->status = EFI_SUCCESS;
}

void con_out_set_attribute(GemuEfi *e, EfiCall *c) {
    efi_con_attr(e, (uint8_t)(c->a[1] & 0x7F));
    con_mode_update(e);
    c->status = EFI_SUCCESS;
}

void con_out_clear(GemuEfi *e, EfiCall *c) {
    efi_con_cursor(e, false);
    efi_con_clear(e);
    efi_con_cursor(e, e->st.run.con_visible);
    con_mode_update(e);
    c->status = EFI_SUCCESS;
}

void con_out_set_cursor(GemuEfi *e, EfiCall *c) {
    if (c->a[1] >= efi_con_cols(e) || c->a[2] >= efi_con_rows(e)) {
        c->status = EFI_UNSUPPORTED;
        return;
    }
    efi_con_goto(e, (unsigned)c->a[2], (unsigned)c->a[1]);
    con_mode_update(e);
    c->status = EFI_SUCCESS;
}

void con_out_enable_cursor(GemuEfi *e, EfiCall *c) {
    e->st.run.con_visible = c->a[1] != 0;
    efi_con_cursor(e, e->st.run.con_visible);
    con_mode_update(e);
    c->status = EFI_SUCCESS;
}

/* ── The screen: Graphics Output and UGA Draw ─────────────────────────
 * One block of boot services data on the console's handle:
 *   +0    EFI_GRAPHICS_OUTPUT_PROTOCOL  QueryMode SetMode Blt Mode
 *   +32   its mode: MaxMode Mode Info SizeOfInfo FrameBufferBase FrameBufferSize
 *   +72   each mode's information, 40 bytes apart (36 used)
 *   +232  EFI_UGA_DRAW_PROTOCOL  GetMode SetMode Blt
 * Pixels are the frame buffer's 32 bits: blue, green, red, reserved. */
#define GOP_MODE      32u
#define GOP_INFO      72u
#define GOP_INFO_STEP 40u
#define GOP_INFO_SIZE 36u
#define GOP_UGA       232u
#define GOP_SIZE      256u

static uint64_t gop_block(GemuEfi *e) {
    return e->st.run.conout_handle ? efi_find_proto(e, e->st.run.conout_handle, guid_gop) : 0;
}

/* Mode m's EFI_GRAPHICS_OUTPUT_MODE_INFORMATION at addr. */
static void gop_info(GemuEfi *e, uint64_t addr, unsigned m) {
    unsigned w, h, stride;
    efi_gfx_size(m, &w, &h);
    efi_gfx_pixels(e, &stride);
    efi_wr(e, addr, 0, 4);                              /* Version */
    efi_wr(e, addr + 4, w, 4);
    efi_wr(e, addr + 8, h, 4);
    efi_wr(e, addr + 12, 1, 4);         /* PixelBlueGreenRedReserved8BitPerColor */
    for (unsigned i = 0; i < 4; i++) efi_wr(e, addr + 16 + 4 * i, 0, 4);
    efi_wr(e, addr + 32, m == efi_gfx_mode(e) && stride ? stride : w, 4);
}

/* The protocol's Mode as the screen is now. */
static void gop_update(GemuEfi *e, uint64_t g) {
    unsigned m = efi_gfx_mode(e), w, h, stride;
    efi_gfx_size(m, &w, &h);
    efi_gfx_pixels(e, &stride);
    uint64_t info = g + GOP_INFO + (uint64_t)m * GOP_INFO_STEP;
    gop_info(e, info, m);
    efi_wr(e, g + GOP_MODE, EFI_GFX_MODES, 4);
    efi_wr(e, g + GOP_MODE + 4, m, 4);
    efi_wr(e, g + GOP_MODE + 8, info, 8);
    efi_wr(e, g + GOP_MODE + 16, GOP_INFO_SIZE, 8);
    efi_wr(e, g + GOP_MODE + 24, e->p.screen_base, 8);
    efi_wr(e, g + GOP_MODE + 32, (uint64_t)(stride ? stride : w) * h * 4, 8);
}

/* Installed on the console's handle when the guest can see the screen. */
static bool gop_install(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    if (!e->p.screen_base || !e->fb) return true;
    uint64_t g = efi_alloc_fw(e, GOP_SIZE, EfiBootServicesData);
    if (!g) return false;
    efi_wr(e, g, efi_fn(e, EFI_SVC_GopQueryMode), 8);
    efi_wr(e, g + 8, efi_fn(e, EFI_SVC_GopSetMode), 8);
    efi_wr(e, g + 16, efi_fn(e, EFI_SVC_GopBlt), 8);
    efi_wr(e, g + 24, g + GOP_MODE, 8);
    for (unsigned m = 0; m < EFI_GFX_MODES; m++)
        gop_info(e, g + GOP_INFO + (uint64_t)m * GOP_INFO_STEP, m);
    efi_wr(e, g + GOP_UGA, efi_fn(e, EFI_SVC_UgaGetMode), 8);
    efi_wr(e, g + GOP_UGA + 8, efi_fn(e, EFI_SVC_UgaSetMode), 8);
    efi_wr(e, g + GOP_UGA + 16, efi_fn(e, EFI_SVC_UgaBlt), 8);
    gop_update(e, g);
    return efi_install(e, r->conout_handle, guid_gop, g) &&
           efi_install(e, r->conout_handle, guid_uga_draw, g + GOP_UGA);
}

/* Switch modes for SetMode: the screen cleared, the protocol's Mode updated. */
static uint64_t gop_switch(GemuEfi *e, unsigned m) {
    if (!efi_gfx_set(e, m, false)) return EFI_DEVICE_ERROR;
    uint64_t g = gop_block(e);
    if (g) gop_update(e, g);
    return EFI_SUCCESS;
}

void gop_query_mode(GemuEfi *e, EfiCall *c) {
    uint64_t m = c->a[1] & 0xFFFFFFFFu;
    if (m >= EFI_GFX_MODES || !c->a[2] || !c->a[3]) { c->status = EFI_INVALID_PARAMETER; return; }
    uint64_t info = efi_alloc_pool(e, EfiBootServicesData, GOP_INFO_SIZE);
    if (!info) { c->status = EFI_OUT_OF_RESOURCES; return; }
    gop_info(e, info, (unsigned)m);
    efi_wr(e, c->a[2], GOP_INFO_SIZE, 8);
    efi_wr(e, c->a[3], info, 8);
    c->status = EFI_SUCCESS;
}

void gop_set_mode(GemuEfi *e, EfiCall *c) {
    uint64_t m = c->a[1] & 0xFFFFFFFFu;
    c->status = m < EFI_GFX_MODES ? gop_switch(e, (unsigned)m) : EFI_UNSUPPORTED;
}

void uga_get_mode(GemuEfi *e, EfiCall *c) {
    if (!c->a[1] || !c->a[2] || !c->a[3] || !c->a[4]) { c->status = EFI_INVALID_PARAMETER; return; }
    unsigned w, h;
    efi_gfx_size(efi_gfx_mode(e), &w, &h);
    efi_wr(e, c->a[1], w, 4);
    efi_wr(e, c->a[2], h, 4);
    efi_wr(e, c->a[3], 32, 4);
    efi_wr(e, c->a[4], 60, 4);
    c->status = EFI_SUCCESS;
}

void uga_set_mode(GemuEfi *e, EfiCall *c) {
    uint32_t w = (uint32_t)c->a[1], h = (uint32_t)c->a[2], depth = (uint32_t)c->a[3],
             refresh = (uint32_t)c->a[4];
    c->status = EFI_UNSUPPORTED;
    if (depth != 32 || (refresh && refresh != 60)) return;
    for (unsigned m = 0; m < EFI_GFX_MODES; m++) {
        unsigned mw, mh;
        efi_gfx_size(m, &mw, &mh);
        if (mw == w && mh == h) { c->status = gop_switch(e, m); return; }
    }
}

/* Blt (GOP's and UGA's alike): This, BltBuffer, operation, source x/y,
 * destination x/y, width, then height and Delta (the buffer's bytes a
 * row; 0: width x 4) on the stack.  Operations: 0 fill the video
 * rectangle with BltBuffer's first pixel, 1 video to buffer, 2 buffer to
 * video, 3 video to video (overlap allowed). */
void gop_blt(GemuEfi *e, EfiCall *c) {
    unsigned stride, w, h;
    uint32_t *fb = efi_gfx_pixels(e, &stride);
    efi_gfx_size(efi_gfx_mode(e), &w, &h);
    uint64_t buf = c->a[1], op = c->a[2], sx = c->a[3], sy = c->a[4], dx = c->a[5],
             dy = c->a[6], bw = c->a[7];
    uint64_t bh = efi_rd(e, c->sp + 16, 8), delta = efi_rd(e, c->sp + 24, 8);
    c->status = EFI_INVALID_PARAMETER;
    if (!fb || op > 3 || !bw || !bh || bw > w || bh > h) return;
    if (!delta) delta = bw * 4;
#define VIDEO_FITS(x, y) ((x) <= w - bw && (y) <= h - bh)
    /* The buffer's row `y`, from column `x`: NULL if outside guest RAM. */
#define BUF_ROW(x, y) ((x) > 0xFFFFFFu || (y) > 0xFFFFFFu || delta > 0xFFFFFFFFu ? NULL \
        : efi_mem(e, buf + ((y) * delta) + (x) * 4, bw * 4))
    switch (op) {
    case 0: {
        if (!VIDEO_FITS(dx, dy) || !efi_mem_ok(e, buf, 4)) return;
        uint32_t px = (uint32_t)efi_rd(e, buf, 4);
        for (uint64_t y = 0; y < bh; y++) {
            uint32_t *row = fb + (dy + y) * stride + dx;
            for (uint64_t x = 0; x < bw; x++) row[x] = px;
        }
        break;
    }
    case 1:
        if (!VIDEO_FITS(sx, sy)) return;
        for (uint64_t y = 0; y < bh; y++) {
            uint8_t *row = BUF_ROW(dx, dy + y);
            if (!row) return;
            memcpy(row, fb + (sy + y) * stride + sx, bw * 4);
        }
        break;
    case 2:
        if (!VIDEO_FITS(dx, dy)) return;
        for (uint64_t y = 0; y < bh; y++) {
            const uint8_t *row = BUF_ROW(sx, sy + y);
            if (!row) return;
            memcpy(fb + (dy + y) * stride + dx, row, bw * 4);
        }
        break;
    default:
        if (!VIDEO_FITS(sx, sy) || !VIDEO_FITS(dx, dy)) return;
        for (uint64_t i = 0; i < bh; i++) {
            uint64_t y = dy > sy ? bh - 1 - i : i;     /* moving down: bottom first */
            memmove(fb + (dy + y) * stride + dx, fb + (sy + y) * stride + sx, bw * 4);
        }
        break;
    }
#undef VIDEO_FITS
#undef BUF_ROW
    c->status = EFI_SUCCESS;
}

/* ── Setting up ───────────────────────────────────────────────────────── */

static const char vendor[] = "GEMU";

/* A configuration table (as InstallConfigurationTable). */
static bool config_add(GemuEfi *e, const uint8_t guid[16], uint64_t table) {
    EfiRun *r = &e->st.run;
    if (r->n_config >= EFI_MAX_CONFIG) return false;
    memcpy(efi_mem(e, r->config + 24u * r->n_config, 16), guid, 16);
    efi_wr(e, r->config + 24u * r->n_config + 16, table, 8);
    r->n_config++;
    efi_wr(e, r->systab + 104, r->n_config, 8);
    efi_table_crc(e, r->systab);
    return true;
}

/* The SAL system table (SAL 3.0): where PAL_PROC and SAL_PROC are - an OS
 * loader's first question - then the platform features (none) and how
 * processors are woken (none to wake). */
static bool sal_table(GemuEfi *e, uint64_t pal, uint64_t sal) {
    EfiRun *r = &e->st.run;
    const unsigned len = 96 + 48 + 16 + 16;
    uint64_t t = efi_alloc_fw(e, len, EfiRuntimeServicesData);
    uint8_t *p = t ? efi_mem(e, t, len) : NULL;
    if (!p) return false;
    memset(p, 0, len);
    memcpy(p, "SST_", 4);
    memcpy(p + 4, &len, 4);
    p[8] = 0x00; p[9] = 0x03;                   /* revision 3.0 */
    p[10] = 3;                                  /* entries */
    p[20] = 0x00; p[21] = 0x01;                 /* SAL_A 1.0 */
    p[22] = 0x00; p[23] = 0x01;                 /* SAL_B 1.0 */
    memcpy(p + 24, "GEMU", 4);                  /* OEM, then the product */
    snprintf((char *)p + 56, 32, "%s", e->p.machine ? e->p.machine : "IA-64");
    uint8_t *d = p + 96;
    d[0] = 0;                                   /* entry point descriptor */
    memcpy(d + 8, &pal, 8);
    memcpy(d + 16, &sal, 8);
    memcpy(d + 24, &r->desc, 8);                /* SAL's gp: unused by the stub */
    d += 48;
    d[0] = 2;                                   /* platform features: none */
    d += 16;
    d[0] = 5;                                   /* AP wake-up: */
    d[1] = 0;                                   /*   external interrupt */
    d[8] = 0xFF;                                /*   vector 0xFF */
    uint8_t sum = 0;
    for (unsigned i = 0; i < len; i++) sum = (uint8_t)(sum + p[i]);
    p[12] = (uint8_t)-sum;
    r->sal_table = t;
    return config_add(e, efi_guid_sal, t);
}

bool efi_run_init(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    if (!e->p.ram || !e->p.ram_range || !e->p.cpu_start || !e->p.cpu_get || !e->p.cpu_set)
        return false;
    memset(r, 0, sizeof *r);
    memcpy(r->vars, e->nv, e->nv_used);                 /* kept from before */
    r->var_used = e->nv_used;
    efi_mem_init(e);
    r->tpl = 4;                                         /* TPL_APPLICATION */

    /* Code: the vector table, the thunks, the routines. */
    uint64_t code_size = 0x18000;
    uint64_t code = efi_alloc_pages(e, EFI_ALLOC_ANY, EfiRuntimeServicesCode,
                                    code_size / EFI_PAGE, 0);
    if (!code) return false;
    r->ivt = (code + 0x7FFF) & ~UINT64_C(0x7FFF);
    r->code = r->ivt + 0x8000;
    uint8_t *m = efi_mem(e, code, code_size);
    if (!m) return false;
    memset(m, 0, code_size);
    efi_ia64_ivt(efi_mem(e, r->ivt, 0x8000), e->p.ram_size);
    uint64_t routine = r->code + (uint64_t)EFI_SVC_COUNT * EFI_THUNK_SIZE;
    for (unsigned s = 0; s < EFI_SVC_COUNT; s++) {
        uint64_t t = r->code + (uint64_t)s * EFI_THUNK_SIZE;
        efi_ia64_thunk(efi_mem(e, t, EFI_THUNK_SIZE), s, (int64_t)(routine - t));
    }
    efi_ia64_service_routine(efi_mem(e, routine, EFI_SERVICE_ROUTINE_SIZE), EFI_RETRY);
    r->start_image = routine + EFI_SERVICE_ROUTINE_SIZE;
    uint64_t at = r->start_image + efi_ia64_start_routine(efi_mem(e, r->start_image, 0x80));
    r->launch = at;
    at += efi_ia64_launch_routine(efi_mem(e, at, 0x70), at);
    r->ret_stub = at;
    at += efi_ia64_ret_stub(efi_mem(e, at, 0x10));
    efi_ia64_touch_routine(efi_mem(e, r->code + EFI_TOUCH_ROUTINE_OFF, 0x10));
    uint64_t pal = 0, sal = 0, fpswa = 0;
    if (e->p.pal_break && e->p.sal_break) {
        /* PAL_PROC in a PAL code region of its own: the OS maps it. */
        pal = efi_alloc_pages(e, EFI_ALLOC_ANY, EfiPalCode, 2, 0);
        if (!pal || !efi_mem(e, pal, 0x2000)) return false;
        memset(efi_mem(e, pal, 0x2000), 0, 0x2000);
        efi_ia64_pal_stub(efi_mem(e, pal, 0x30), e->p.pal_break);
        if (e->p.code_written) e->p.code_written(e->p.ud, pal, 0x2000);
        sal = at;
        at += efi_ia64_sal_stub(efi_mem(e, at, 0x10), e->p.sal_break);
    }
    if (e->p.fpswa_break) {                     /* same shape: break.m, br.ret */
        fpswa = at;
        at += efi_ia64_sal_stub(efi_mem(e, at, 0x10), e->p.fpswa_break);
    }
    if (at > code + code_size) return false;
    if (e->p.code_written) e->p.code_written(e->p.ud, code, code_size);

    /* Runtime data: the descriptors, the system table, the runtime services. */
    uint64_t rtd = efi_alloc_fw(e, (uint64_t)EFI_SVC_COUNT * 16 + 0x400, EfiRuntimeServicesData);
    if (!rtd) return false;
    r->desc = rtd;
    for (unsigned s = 0; s < EFI_SVC_COUNT; s++) {
        uint64_t entry = s == EFI_SVC_StartImage ? r->start_image
                                                 : r->code + (uint64_t)s * EFI_THUNK_SIZE;
        efi_wr(e, r->desc + (uint64_t)s * 16, entry, 8);
        efi_wr(e, r->desc + (uint64_t)s * 16 + 8, 0, 8);
    }
    r->systab = rtd + (uint64_t)EFI_SVC_COUNT * 16;
    r->rt = r->systab + 128;
    r->vendor = r->rt + 112;
    r->config = r->vendor + 16;
    for (unsigned i = 0; vendor[i]; i++) efi_wr(e, r->vendor + 2 * i, (uint8_t)vendor[i], 2);
    efi_wr(e, r->rt, UINT64_C(0x56524553544E5552), 8);          /* RUNTSERV */
    efi_wr(e, r->rt + 8, 0x0001000A, 4);
    efi_wr(e, r->rt + 12, 112, 4);
    for (unsigned i = 0; i < 11; i++)
        efi_wr(e, r->rt + 24 + 8 * i, efi_fn(e, EFI_SVC_GetTime + i), 8);
    efi_table_crc(e, r->rt);

    /* Boot services, handles, events, the console. */
    r->bs = efi_alloc_fw(e, 24 + 43 * 8, EfiBootServicesData);
    r->handles = efi_alloc_fw(e, EFI_MAX_HANDLES * 16, EfiBootServicesData);
    r->events = efi_alloc_fw(e, EFI_MAX_EVENTS * 16, EfiBootServicesData);
    r->conin = efi_alloc_fw(e, 24, EfiBootServicesData);
    r->conout = efi_alloc_fw(e, 80, EfiBootServicesData);
    r->con_mode_addr = efi_alloc_fw(e, 24, EfiBootServicesData);
    if (!r->bs || !r->handles || !r->events || !r->conin || !r->conout || !r->con_mode_addr)
        return false;
    efi_wr(e, r->bs, UINT64_C(0x56524553544F4F42), 8);          /* BOOTSERV */
    efi_wr(e, r->bs + 8, 0x0001000A, 4);
    efi_wr(e, r->bs + 12, 24 + 43 * 8, 4);         /* EFI 1.10: 43 services */
    for (unsigned i = 0; i < 43; i++)
        efi_wr(e, r->bs + 24 + 8 * i, efi_fn(e, EFI_SVC_RaiseTPL + i), 8);
    efi_table_crc(e, r->bs);

    uint64_t wait_key = event_new(e, 0x200, 8, 0, 0, EFI_EVENT_KEY);   /* EVT_NOTIFY_WAIT */
    efi_wr(e, r->conin, efi_fn(e, EFI_SVC_ConInReset), 8);
    efi_wr(e, r->conin + 8, efi_fn(e, EFI_SVC_ConInReadKeyStroke), 8);
    efi_wr(e, r->conin + 16, wait_key, 8);
    for (unsigned i = 0; i < 9; i++)
        efi_wr(e, r->conout + 8 * i, efi_fn(e, EFI_SVC_ConOutReset + i), 8);
    efi_wr(e, r->conout + 72, r->con_mode_addr, 8);
    r->conin_handle = r->conout_handle = efi_new_handle(e);
    efi_install(e, r->conin_handle, efi_guid_text_in, r->conin);
    efi_install(e, r->conout_handle, efi_guid_text_out, r->conout);
    if (!gop_install(e)) return false;
    if (!efi_pci_init(e)) return false;
    if (fpswa) {
        /* FPSWA: { revision 1.0, reserved, the entry's descriptor }, in
         * runtime data with the descriptor after it (the OS keeps both),
         * on a handle of its own as the loader finds it by protocol. */
        uint64_t iface = r->fpswa = r->systab + 0x300, h = efi_new_handle(e);
        efi_wr(e, iface, 0x00010000, 4);
        efi_wr(e, iface + 4, 0, 4);
        efi_wr(e, iface + 8, iface + 16, 8);
        efi_wr(e, iface + 16, fpswa, 8);
        efi_wr(e, iface + 24, 0, 8);
        if (!h || !efi_install(e, h, guid_fpswa, iface)) return false;
    }
    /* The console as it is: mode 2, the whole screen (mode 0 is 80x25). */
    r->con_visible = 0;
    r->con_mode = 2;
    e->st.cols = e->st.rows = 0;
    con_mode_update(e);

    /* The system table */
    uint64_t st = r->systab;
    efi_wr(e, st, UINT64_C(0x5453595320494249), 8);             /* IBI SYST */
    efi_wr(e, st + 8, 0x0001000A, 4);                           /* EFI 1.10 */
    efi_wr(e, st + 12, 120, 4);
    efi_wr(e, st + 24, r->vendor, 8);
    efi_wr(e, st + 32, 0x00030000, 4);                          /* GEMU EFI 0.3 */
    efi_wr(e, st + 40, r->conin_handle, 8);
    efi_wr(e, st + 48, r->conin, 8);
    efi_wr(e, st + 56, r->conout_handle, 8);
    efi_wr(e, st + 64, r->conout, 8);
    efi_wr(e, st + 72, r->conout_handle, 8);
    efi_wr(e, st + 80, r->conout, 8);
    efi_wr(e, st + 88, r->rt, 8);
    efi_wr(e, st + 96, r->bs, 8);
    efi_wr(e, st + 104, 0, 8);
    efi_wr(e, st + 112, r->config, 8);
    efi_table_crc(e, st);

    /* Stacks for the images: 256 KB of memory stack, 128 KB of registers. */
    uint64_t stack = efi_alloc_pages(e, EFI_ALLOC_ANY, EfiBootServicesData, 64, 0);
    uint64_t bsp = efi_alloc_pages(e, EFI_ALLOC_ANY, EfiBootServicesData, 32, 0);
    if (!stack || !bsp) return false;
    r->stack_top = stack + 64 * EFI_PAGE - 16;
    r->bsp = bsp;

    if (pal && !sal_table(e, pal, sal)) return false;
    /* The machine described: ACPI (2.0, and 1.0's pointer to it), SMBIOS. */
    uint64_t rsdp = efi_acpi_build(e), smbios = rsdp ? efi_smbios_build(e) : 0;
    if (rsdp && (!config_add(e, guid_acpi20, rsdp) || !config_add(e, guid_acpi10, rsdp)))
        return false;
    if (smbios && !config_add(e, guid_smbios, smbios)) return false;
    efi_scan_devices(e);
    efi_disk_init(e);
    static const char lang[] = "eng";
    efi_var_set(e, efi_guid_global, "Lang", 6, lang, 4);
    efi_import_options(e);
    r->active = 1;
    return true;
}

void efi_run_stop(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    r->active = 0;
    e->st.cols = e->st.rows = 0;
    /* Back from an image that picked a screen mode: the firmware's own. */
    if (!r->exited && efi_gfx_mode(e) != EFI_GFX_DEFAULT)
        efi_gfx_set(e, EFI_GFX_DEFAULT, true);
}

/* ── The call ─────────────────────────────────────────────────────────── */

static uint64_t reg(GemuEfi *e, unsigned n) {
    return e->p.cpu_get(e->p.ud, GEMU_EFI_REG_GR(n));
}

/* A runtime call that failed on a guest address it couldn't translate
 * (e->untranslated): the guest touches it - the touch routine, where the OS
 * takes the TLB miss or page fault - and the call runs again.  Once per
 * address: a second failure there is the call's answer.  Services make
 * their checks before they change anything, so running one again is safe;
 * not SetVirtualAddressMap, which runs notify functions itself. */
static void touch_untranslated(GemuEfi *e, unsigned id, EfiCall *c) {
    EfiRun *r = &e->st.run;
    uint64_t va = e->untranslated;
    if (!va || c->retry || c->status == EFI_SUCCESS || id == EFI_SVC_SetVirtualAddressMap ||
        va == e->touched) {
        e->touched = 0;
        return;
    }
    uint64_t pa = r->code + EFI_TOUCH_ROUTINE_OFF, entry = pa;
    uint8_t want[16];
    efi_ia64_touch_routine(want);
    const uint8_t *have = efi_mem(e, pa, sizeof want);
    if (!have || memcmp(have, want, sizeof want) ||
        (r->virtual_mode && !to_virtual(r, pa, &entry)))
        return;                                 /* a state from before it */
    e->touched = va;
    c->retry = true;
    c->call_entry = entry;
    c->call_arg[0] = va;
}

bool gemu_efi_call(GemuEfi *e, uint64_t imm) {
    if (imm != GEMU_EFI_BREAK || !e->st.run.active || !e->p.cpu_get || !e->p.cpu_set)
        return false;
    unsigned id = (unsigned)reg(e, 2);
    if (id >= EFI_ROUTINE_START) {
        efi_image_routine(e, id);
        return true;
    }
    if (id >= EFI_SVC_COUNT) return false;
    EfiCall c;
    memset(&c, 0, sizeof c);
    for (unsigned i = 0; i < 8; i++) c.a[i] = reg(e, 32 + i);
    c.sp = reg(e, 12);
    c.is_retry = reg(e, 9) == EFI_RETRY;
    c.status = EFI_UNSUPPORTED;
    /* The OS's runtime calls pass its pointers, virtual once it has turned
     * translation on. */
    e->xlate = e->st.run.exited && id >= EFI_SVC_GetTime && id < EFI_SVC_GetTime + 11;
    e->untranslated = 0;
    service_fns[id](e, &c);
    e->xlate = false;
    touch_untranslated(e, id, &c);
    static int trace = -1;
    if (trace < 0) trace = getenv("GEMU_EFI_TRACE") != NULL;
    if (trace && !(c.retry || c.is_retry))
        fprintf(stderr, "efi: %s(%#llx, %#llx, %#llx, %#llx, %#llx) = %#llx\n",
                service_names[id], (unsigned long long)c.a[0], (unsigned long long)c.a[1],
                (unsigned long long)c.a[2], (unsigned long long)c.a[3],
                (unsigned long long)c.a[4], (unsigned long long)c.status);
    if (trace && c.is_retry && !c.retry)
        fprintf(stderr, "efi: %s ... = %#llx\n", service_names[id],
                (unsigned long long)c.status);
    if (service_fns[id] == bs_unsupported || service_fns[id] == rt_unsupported) {
        static uint64_t warned[(EFI_SVC_COUNT + 63) / 64];
        if (!(warned[id / 64] >> (id % 64) & 1)) {
            warned[id / 64] |= UINT64_C(1) << (id % 64);
            fprintf(stderr, "GEMU EFI: %s isn't supported yet\n", service_names[id]);
        }
    }
    e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(8), c.status);
    e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(9), c.retry ? EFI_RETRY : 0);
    e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(10), c.retry && (c.call_fn || c.call_entry));
    if (c.retry && c.call_entry) {
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(14), c.call_entry);
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(15), reg(e, 1));
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(16), c.call_arg[0]);
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(17), 0);
    }
    if (c.retry && c.call_fn) {                 /* the service routine calls it */
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(14), efi_rd(e, c.call_fn, 8));
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(15), efi_rd(e, c.call_fn + 8, 8));
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(16), c.call_arg[0]);
        e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(17), c.call_arg[1]);
    }
    return true;
}
