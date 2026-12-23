/* GEMU EFI's images: loading IA-64 PE32+ images (EFI applications and
 * drivers) into guest memory, and starting them - StartImage's routine,
 * the boot manager's launch, and what happens when one faults. */
#include "efi_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOADED_IMAGE_SIZE 96u

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)u16(p) | (uint32_t)u16(p + 2) << 16; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

int efi_image_index(GemuEfi *e, uint64_t handle) {
    handle = EFI_PHYS(handle);
    for (int i = 0; i < EFI_MAX_IMAGES; i++)
        if (e->st.run.images[i].live && e->st.run.images[i].handle == handle) return i;
    return -1;
}

/* IMAGE_REL_BASED_* fixups for an image moved by `delta`. */
static bool relocate(uint8_t *img, uint32_t size, uint32_t rva, uint32_t len, uint64_t delta) {
    if (!rva || !len) return delta == 0;
    if (rva > size || len > size - rva) return false;
    for (uint32_t off = 0; off + 8 <= len;) {
        uint32_t page = u32(img + rva + off), block = u32(img + rva + off + 4);
        if (block < 8 || block > len - off) return false;
        for (uint32_t i = 8; i + 2 <= block; i += 2) {
            uint16_t ent = u16(img + rva + off + i);
            uint32_t at = page + (ent & 0xFFF);
            switch (ent >> 12) {
            case 0:                                     /* ABSOLUTE: padding */
                break;
            case 3: {                                   /* HIGHLOW */
                if (at > size - 4) return false;
                uint32_t v = u32(img + at) + (uint32_t)delta;
                memcpy(img + at, &v, 4);
                break;
            }
            case 10: {                                  /* DIR64 */
                if (at > size - 8) return false;
                uint64_t v = u64(img + at) + delta;
                memcpy(img + at, &v, 8);
                break;
            }
            case 9: {                                   /* IA64_IMM64: a movl */
                uint32_t b = at & ~15u;
                if (b > size - 16) return false;
                efi_ia64_movl_set(img + b, efi_ia64_movl_get(img + b) + delta);
                break;
            }
            default:
                return false;
            }
        }
        off += block;
    }
    return true;
}

/* SetVirtualAddressMap: a runtime driver's image runs at its new address
 * from now on, so its fixups move by as much - those still holding a
 * pointer into the image itself (the driver converted the others in its
 * notify function, or they never pointed there). */
void efi_image_to_virtual(GemuEfi *e, uint64_t (*va)(GemuEfi *e, uint64_t pa)) {
    EfiRun *r = &e->st.run;
    for (int k = 0; k < EFI_MAX_IMAGES; k++) {
        EfiImage *im = &r->images[k];
        uint64_t size = im->pages * EFI_PAGE, at = im->base, v = va(e, at);
        uint8_t *img = efi_mem(e, at, size);
        if (!im->live || im->subsystem != 12 || !v || !img || !im->rel_len ||
            im->rel_rva > size || im->rel_len > size - im->rel_rva)
            continue;
        const uint8_t *rel = img + im->rel_rva;
        for (uint32_t off = 0; off + 8 <= im->rel_len;) {
            uint32_t page = u32(rel + off), block = u32(rel + off + 4);
            if (block < 8 || block > im->rel_len - off) break;
            for (uint32_t i = 8; i + 2 <= block; i += 2) {
                uint16_t ent = u16(rel + off + i);
                uint64_t where = (uint64_t)page + (ent & 0xFFF), p;
                if ((ent >> 12) == 10 && where + 8 <= size) {           /* DIR64 */
                    p = u64(img + where);
                    if (p - at < size) { p += v - at; memcpy(img + where, &p, 8); }
                } else if ((ent >> 12) == 9 && (where & ~UINT64_C(15)) + 16 <= size) {
                    uint8_t *b = img + (where & ~UINT64_C(15));             /* IMM64 */
                    p = efi_ia64_movl_get(b);
                    if (p - at < size) efi_ia64_movl_set(b, p + (v - at));
                }
            }
            off += block;
        }
        if (e->p.code_written) e->p.code_written(e->p.ud, at, size);
    }
}

uint64_t efi_image_load(GemuEfi *e, const uint8_t *d, uint64_t size, uint64_t parent,
                        uint64_t device, uint64_t file_path, uint64_t *st) {
    EfiRun *r = &e->st.run;
    *st = EFI_LOAD_ERROR;
    if (size < 0x40 || u16(d) != 0x5A4D) return 0;
    uint32_t pe = u32(d + 0x3C);
    if (pe > size - 24 || u32(d + pe) != 0x00004550) return 0;
    const uint8_t *fh = d + pe + 4;
    uint16_t machine = u16(fh), nsec = u16(fh + 2), optsz = u16(fh + 16);
    const uint8_t *opt = fh + 20;
    if (machine != 0x200) {
        *st = EFI_UNSUPPORTED;          /* not IA-64 (EBC isn't supported) */
        return 0;
    }
    if (optsz < 112 || (uint64_t)(opt - d) + optsz > size) return 0;
    uint16_t magic = u16(opt);
    uint32_t entry = u32(opt + 16);
    uint64_t base = magic == 0x20B ? u64(opt + 24) : u32(opt + 28);
    uint32_t align = u32(opt + 32), soi = u32(opt + 56), soh = u32(opt + 60);
    uint16_t subsystem = u16(opt + 68);
    /* IA-64 images keep the PE32+ data directory place even with PE32's magic. */
    uint32_t ndirs = u32(opt + 108);
    uint32_t rel_rva = 0, rel_len = 0;
    if (ndirs > 5 && optsz >= 112 + 6 * 8) {
        rel_rva = u32(opt + 112 + 5 * 8);
        rel_len = u32(opt + 112 + 5 * 8 + 4);
    }
    const uint8_t *sec = opt + optsz;
    if (!nsec || (uint64_t)(sec - d) + nsec * 40u > size || !soi || soh > size || soh > soi)
        return 0;
    for (unsigned i = 0; i < nsec; i++) {     /* SizeOfImage covers every section */
        const uint8_t *s = sec + 40 * i;
        uint32_t va = u32(s + 12), vs = u32(s + 8), rs = u32(s + 16);
        uint64_t end = (uint64_t)va + (vs > rs ? vs : rs);
        if (end > soi) soi = (uint32_t)((end + (align ? align : EFI_PAGE) - 1) &
                                        ~(uint64_t)((align ? align : EFI_PAGE) - 1));
    }
    if (entry > soi - 16) return 0;
    uint32_t code_type = subsystem == 12 ? EfiRuntimeServicesCode
                       : subsystem == 11 ? EfiBootServicesCode : EfiLoaderCode;
    uint32_t data_type = subsystem == 12 ? EfiRuntimeServicesData
                       : subsystem == 11 ? EfiBootServicesData : EfiLoaderData;
    uint64_t pages = ((uint64_t)soi + EFI_PAGE - 1) / EFI_PAGE;
    uint64_t at = 0;
    if (!(base & (EFI_PAGE - 1)))
        at = efi_alloc_pages(e, EFI_ALLOC_ADDRESS, code_type, pages, base);
    if (!at) {
        if (!rel_rva || !rel_len) return 0;     /* it can only run where it was linked */
        at = efi_alloc_pages(e, EFI_ALLOC_ANY, code_type, pages, 0);
    }
    uint8_t *img = at ? efi_mem(e, at, pages * EFI_PAGE) : NULL;
    if (!img) {
        *st = EFI_OUT_OF_RESOURCES;
        return 0;
    }
    memset(img, 0, pages * EFI_PAGE);
    memcpy(img, d, soh);
    for (unsigned i = 0; i < nsec; i++) {
        const uint8_t *s = sec + 40 * i;
        uint32_t va = u32(s + 12), vs = u32(s + 8), rs = u32(s + 16), rp = u32(s + 20);
        uint32_t n = vs && vs < rs ? vs : rs;
        if (!n) continue;
        if (rp > size || n > size - rp || va > soi || n > soi - va) {
            efi_free_pages(e, at, pages);
            return 0;
        }
        memcpy(img + va, d + rp, n);
    }
    if (!relocate(img, soi, rel_rva, rel_len, at - base)) {
        efi_free_pages(e, at, pages);
        return 0;
    }
    if (e->p.code_written) e->p.code_written(e->p.ud, at, pages * EFI_PAGE);

    int slot = -1;
    for (int i = 0; i < EFI_MAX_IMAGES && slot < 0; i++)
        if (!r->images[i].live) slot = i;
    uint64_t h = slot >= 0 ? efi_new_handle(e) : 0;
    uint64_t li = h ? efi_alloc_fw(e, LOADED_IMAGE_SIZE, EfiBootServicesData) : 0;
    if (!li) {
        efi_free_pages(e, at, pages);
        *st = EFI_OUT_OF_RESOURCES;
        return 0;
    }
    efi_wr(e, li, 0x1000, 4);
    efi_wr(e, li + 8, parent, 8);
    efi_wr(e, li + 16, r->systab, 8);
    efi_wr(e, li + 24, device, 8);
    efi_wr(e, li + 32, file_path, 8);
    efi_wr(e, li + 64, at, 8);
    efi_wr(e, li + 72, (uint64_t)soi, 8);
    efi_wr(e, li + 80, code_type, 4);
    efi_wr(e, li + 84, data_type, 4);
    efi_install(e, h, efi_guid_loaded_image, li);
    EfiImage *im = &r->images[slot];
    memset(im, 0, sizeof *im);
    im->live = 1;
    im->subsystem = subsystem;
    im->handle = h;
    im->base = at;
    im->pages = pages;
    im->entry = at + entry;
    im->loaded = li;
    im->rel_rva = rel_rva;
    im->rel_len = rel_len;
    *st = EFI_SUCCESS;
    if (getenv("GEMU_EFI_TRACE"))
        fprintf(stderr, "efi: image at %#llx (%llu pages, linked at %#llx), entry %#llx\n",
                (unsigned long long)at, (unsigned long long)pages, (unsigned long long)base,
                (unsigned long long)im->entry);
    return h;
}

static void image_unload(GemuEfi *e, int i) {
    EfiRun *r = &e->st.run;
    EfiImage *im = &r->images[i];
    efi_free_pages(e, im->base, im->pages);
    for (int k = r->n_protos; k-- > 0;)
        if (r->protos[k].handle == im->handle) {
            memmove(&r->protos[k], &r->protos[k + 1], (r->n_protos - k - 1) * sizeof r->protos[0]);
            r->n_protos--;
        }
    int hi = efi_handle_index(e, im->handle);
    if (hi >= 0) r->handle_live[hi] = 0;
    im->live = 0;
}

/* A device path's file part (its media file path nodes) as a path. */
static bool dp_file_path(const uint8_t *dp, size_t len, char *out, size_t out_len) {
    size_t o = 0;
    out[0] = '\0';
    for (size_t off = 0; off + 4 <= len;) {
        unsigned n = u16(dp + off + 2);
        if (n < 4 || off + n > len || dp[off] == 0x7F) break;
        if (dp[off] == 4 && dp[off + 1] == 4) {
            if (o && out[o - 1] != '\\' && dp[off + 4] != '\\' && o + 1 < out_len)
                out[o++] = '\\';
            for (unsigned i = 4; i + 1 < n; i += 2) {
                uint16_t c = u16(dp + off + i);
                if (!c) break;
                if (o + 1 < out_len) out[o++] = c < 0x80 ? (char)c : '?';
            }
        }
        off += n;
    }
    out[o] = '\0';
    return o > 0;
}

/* A guest copy of a device path's nodes from `rest`, with an end node. */
static uint64_t dp_tail_copy(GemuEfi *e, const uint8_t *dp, size_t len) {
    size_t n = 0;
    while (n + 4 <= len && dp[n] != 0x7F) {
        unsigned l = u16(dp + n + 2);
        if (l < 4 || n + l > len) break;
        n += l;
    }
    uint64_t a = efi_alloc_fw(e, n + 4, EfiBootServicesData);
    uint8_t *p = a ? efi_mem(e, a, n + 4) : NULL;
    if (!p) return 0;
    memcpy(p, dp, n);
    p[n] = 0x7F; p[n + 1] = 0xFF; p[n + 2] = 4; p[n + 3] = 0;
    return a;
}

/* Load the image at a device path (its partition, then its file). */
static uint64_t load_from_path(GemuEfi *e, const uint8_t *dp, size_t len, uint64_t parent,
                               uint64_t *st) {
    size_t rest;
    int k = efi_blk_from_path(e, dp, len, &rest);
    char path[256];
    *st = EFI_NOT_FOUND;
    if (k < 0 || !dp_file_path(dp + rest, len - rest, path, sizeof path)) return 0;
    uint8_t *data;
    uint64_t size;
    if (!efi_fat_load(e, k, path, &data, &size)) return 0;
    uint64_t fp = dp_tail_copy(e, dp + rest, len - rest);
    uint64_t h = efi_image_load(e, data, size, parent, e->st.run.blk[k].handle, fp, st);
    free(data);
    return h;
}

void bs_load_image(GemuEfi *e, EfiCall *c) {
    uint64_t st, h = 0;
    if (!efi_mem_ok(e, c->a[5], 8)) { c->status = EFI_INVALID_PARAMETER; return; }
    if (c->a[3]) {
        const uint8_t *src = efi_mem(e, c->a[3], c->a[4]);
        if (!src) { c->status = EFI_INVALID_PARAMETER; return; }
        uint8_t *copy = malloc(c->a[4] ? c->a[4] : 1);   /* it may load over its source */
        if (!copy) { c->status = EFI_OUT_OF_RESOURCES; return; }
        memcpy(copy, src, c->a[4]);
        size_t rest = 0;
        uint64_t dp_len = c->a[2] ? efi_dp_size(e, c->a[2]) : 0;
        const uint8_t *dp = dp_len ? efi_mem(e, c->a[2], dp_len) : NULL;
        int k = dp ? efi_blk_from_path(e, dp, dp_len, &rest) : -1;
        uint64_t fp = dp ? dp_tail_copy(e, dp + rest, dp_len - rest) : 0;
        h = efi_image_load(e, copy, c->a[4], c->a[1], k >= 0 ? e->st.run.blk[k].handle : 0,
                           fp, &st);
        free(copy);
    } else {
        uint64_t dp_len = c->a[2] ? efi_dp_size(e, c->a[2]) : 0;
        const uint8_t *dp = dp_len ? efi_mem(e, c->a[2], dp_len) : NULL;
        if (!dp) { c->status = EFI_INVALID_PARAMETER; return; }
        uint8_t *copy = malloc(dp_len);
        if (!copy) { c->status = EFI_OUT_OF_RESOURCES; return; }
        memcpy(copy, dp, dp_len);
        h = load_from_path(e, copy, dp_len, c->a[1], &st);
        free(copy);
    }
    if (h) efi_wr(e, c->a[5], h, 8);
    c->status = st;
}

void bs_unload_image(GemuEfi *e, EfiCall *c) {
    int i = efi_image_index(e, c->a[0]);
    if (i < 0) { c->status = EFI_INVALID_PARAMETER; return; }
    EfiImage *im = &e->st.run.images[i];
    if (im->started && im->subsystem == 10) { c->status = EFI_UNSUPPORTED; return; }
    image_unload(e, i);
    c->status = EFI_SUCCESS;
}

/* Exit: only the boot manager's own image can go back to it (an image
 * started by another can't be unwound to its StartImage yet). */
void bs_exit(GemuEfi *e, EfiCall *c) {
    int i = efi_image_index(e, c->a[0]);
    char why[96];
    snprintf(why, sizeof why, "The %s exited (status %#llx).", e->st.from_shell ? "program" : "boot loader",
             (unsigned long long)c->a[1]);
    if (i < 0 || e->st.run.n_starts > 1)
        snprintf(why, sizeof why, "An image called Exit (status %#llx) from inside another; "
                 "that isn't supported yet.", (unsigned long long)c->a[1]);
    efi_boot_ended(e, why);
    c->status = EFI_SUCCESS;
}

/* ── Starting ─────────────────────────────────────────────────────────── */

bool efi_image_launch(GemuEfi *e, uint64_t image) {
    EfiRun *r = &e->st.run;
    r->launch_image = image;
    r->n_starts = 0;
    e->st.con_asked = 0;            /* what this boot's loader asks */
    GemuEfiCpuStart s = { r->launch, r->stack_top, r->bsp, r->ivt };
    e->p.cpu_start(e->p.ud, &s);
    e->st.phase = EFI_PHASE_IMAGE;
    return true;
}

static const char *const vector_names[68] = {
    [0] = "VHPT Translation", [1] = "Instruction TLB", [2] = "Data TLB",
    [3] = "Alternate Instruction TLB", [4] = "Alternate Data TLB", [5] = "Data Nested TLB",
    [6] = "Instruction Key Miss", [7] = "Data Key Miss", [8] = "Dirty-Bit",
    [9] = "Instruction Access-Bit", [10] = "Data Access-Bit", [11] = "Break Instruction",
    [12] = "External Interrupt", [20] = "Page Not Present", [21] = "Key Permission",
    [22] = "Instruction Access Rights", [23] = "Data Access Rights",
    [24] = "General Exception", [25] = "Disabled FP-Register", [26] = "NaT Consumption",
    [27] = "Speculation", [29] = "Debug", [30] = "Unaligned Reference",
    [31] = "Unsupported Data Reference", [32] = "Floating-point Fault",
    [33] = "Floating-point Trap", [34] = "Lower-Privilege Transfer Trap",
    [35] = "Taken Branch Trap", [36] = "Single Step Trap", [45] = "IA-32 Exception",
    [46] = "IA-32 Intercept", [47] = "IA-32 Interrupt",
};

static void set(GemuEfi *e, unsigned r, uint64_t v) {
    e->p.cpu_set(e->p.ud, GEMU_EFI_REG_GR(r), v);
}

void efi_image_routine(GemuEfi *e, unsigned id) {
    EfiRun *r = &e->st.run;
    uint64_t (*get)(void *, unsigned) = e->p.cpu_get;
    switch (id) {
    case EFI_ROUTINE_START: {
        uint64_t h = get(e->p.ud, GEMU_EFI_REG_GR(32));
        int i = efi_image_index(e, h);
        bool ok = i >= 0 && !r->images[i].started && r->n_starts < EFI_MAX_STARTS;
        uint64_t eds = get(e->p.ud, GEMU_EFI_REG_GR(33)), ed = get(e->p.ud, GEMU_EFI_REG_GR(34));
        if (eds) efi_wr(e, eds, 0, 8);
        if (ed) efi_wr(e, ed, 0, 8);
        if (ok) {
            EfiImage *im = &r->images[i];
            im->started = 1;
            set(e, 14, efi_rd(e, im->entry, 8));
            set(e, 15, efi_rd(e, im->entry + 8, 8));
            set(e, 2, im->handle);
            set(e, 3, r->systab);
        } else {
            set(e, 14, r->ret_stub);
            set(e, 15, 0);
            set(e, 8, EFI_INVALID_PARAMETER);
        }
        if (r->n_starts < EFI_MAX_STARTS) {
            r->starts[r->n_starts].image = (uint8_t)(i < 0 ? 0xFF : i);
            r->starts[r->n_starts].ok = ok;
            r->n_starts++;
        }
        if (getenv("GEMU_EFI_TRACE"))
            fprintf(stderr, "efi: StartImage(%#llx)%s\n", (unsigned long long)h,
                    ok ? "" : " - can't");
        break;
    }
    case EFI_ROUTINE_START_DONE: {
        uint64_t status = get(e->p.ud, GEMU_EFI_REG_GR(8));
        if (!r->n_starts) break;
        EfiStart s = r->starts[--r->n_starts];
        if (getenv("GEMU_EFI_TRACE"))
            fprintf(stderr, "efi: StartImage returned %#llx\n", (unsigned long long)status);
        if (s.ok && s.image < EFI_MAX_IMAGES) {
            EfiImage *im = &r->images[s.image];
            /* An application, or a driver that failed, goes when it returns. */
            if (im->live && (im->subsystem == 10 || (status >> 63)) &&
                im->handle != r->launch_image)
                image_unload(e, s.image);
        }
        break;
    }
    case EFI_ROUTINE_LAUNCH:
        set(e, 2, r->launch_image);
        set(e, 14, r->start_image);
        break;
    case EFI_ROUTINE_LAUNCH_DONE: {
        if (e->st.driver_running) {
            efi_boot_driver_done(e, get(e->p.ud, GEMU_EFI_REG_GR(8)));
            break;
        }
        char why[96];
        snprintf(why, sizeof why, "The %s returned (status %#llx).", e->st.from_shell ? "program" : "boot loader",
                 (unsigned long long)get(e->p.ud, GEMU_EFI_REG_GR(8)));
        efi_boot_ended(e, why);
        break;
    }
    default:
        if (id >= EFI_ROUTINE_VECTOR && id < EFI_ROUTINE_VECTOR + 68) {
            unsigned v = id - EFI_ROUTINE_VECTOR;
            char why[200];
            snprintf(why, sizeof why,
                     "Unexpected interruption: %s (vector %u)\n"
                     "  iip %016llx  ifa %016llx  isr %016llx", vector_names[v]
                     ? vector_names[v] : "reserved", v,
                     (unsigned long long)get(e->p.ud, GEMU_EFI_REG_CR(19)),
                     (unsigned long long)get(e->p.ud, GEMU_EFI_REG_CR(20)),
                     (unsigned long long)get(e->p.ud, GEMU_EFI_REG_CR(17)));
            fprintf(stderr, "GEMU EFI: %s\n", why);
            efi_boot_ended(e, why);
        }
        break;
    }
}
