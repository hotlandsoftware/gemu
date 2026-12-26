/* GEMU EFI's guest memory: reading and writing it, the memory map, and the
 * page and pool allocators the boot services hand out.  Allocations without
 * an address come from the top of RAM down, leaving low memory to images
 * that want to be at their link addresses. */
#include "efi_priv.h"
#include <string.h>

#define EFI_MEMORY_UC      UINT64_C(0x1)
#define EFI_MEMORY_WC      UINT64_C(0x2)
#define EFI_MEMORY_WT      UINT64_C(0x4)
#define EFI_MEMORY_WB      UINT64_C(0x8)
#define EFI_MEMORY_RUNTIME (UINT64_C(1) << 63)
#define RAM_ATTR (EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB)

#define POOL_MAGIC 0x4C4F4F50u          /* "POOL" */
#define POOL_HDR   16u

static uint8_t *ram(GemuEfi *e) {
    return e->p.ram ? e->p.ram(e->p.ud) : NULL;
}

/* A guest pointer as a physical address: as it is, or - in a runtime call
 * from the OS - through the processor's translation, page by page; the
 * range must be physically contiguous (UINT64_MAX if not, or unmapped). */
static uint64_t phys_of(GemuEfi *e, uint64_t addr, uint64_t len) {
    if (!e->xlate || !e->p.translate) return EFI_PHYS(addr);
    uint64_t pa, next;
    if (!e->p.translate(e->p.ud, addr, &pa)) {
        if (!e->untranslated) e->untranslated = addr;
        return UINT64_MAX;
    }
    for (uint64_t v = (addr | (EFI_PAGE - 1)) + 1; len && v - addr < len; v += EFI_PAGE) {
        if (!e->p.translate(e->p.ud, v, &next)) {
            if (!e->untranslated) e->untranslated = v;
            return UINT64_MAX;
        }
        if (next != pa + (v - addr)) return UINT64_MAX;
    }
    return pa;
}

bool efi_mem_ok(GemuEfi *e, uint64_t addr, uint64_t len) {
    uint64_t a = phys_of(e, addr, len);
    return ram(e) && a <= e->p.ram_size && len <= e->p.ram_size - a;
}

uint8_t *efi_mem(GemuEfi *e, uint64_t addr, uint64_t len) {
    uint64_t a = phys_of(e, addr, len);
    return ram(e) && a <= e->p.ram_size && len <= e->p.ram_size - a ? ram(e) + a : NULL;
}

uint64_t efi_rd(GemuEfi *e, uint64_t addr, unsigned size) {
    uint8_t *p = efi_mem(e, addr, size);
    uint64_t v = 0;
    if (p) memcpy(&v, p, size);
    return v;
}

bool efi_wr(GemuEfi *e, uint64_t addr, uint64_t v, unsigned size) {
    uint8_t *p = efi_mem(e, addr, size);
    if (!p) return false;
    memcpy(p, &v, size);
    return true;
}

bool efi_read_guid(GemuEfi *e, uint64_t addr, uint8_t guid[16]) {
    uint8_t *p = efi_mem(e, addr, 16);
    if (!p) return false;
    memcpy(guid, p, 16);
    return true;
}

bool efi_rd_str16(GemuEfi *e, uint64_t addr, char *out, size_t len) {
    size_t n = 0;
    for (;; addr += 2) {
        if (!efi_mem_ok(e, addr, 2)) {
            out[n] = '\0';
            return false;
        }
        uint16_t c = (uint16_t)efi_rd(e, addr, 2);
        if (!c) break;
        if (n + 1 < len) out[n++] = c < 0x80 ? (char)c : '?';
    }
    out[n] = '\0';
    return true;
}

/* ── The memory map ───────────────────────────────────────────────────── */

static uint64_t attr_of(uint32_t type) {
    return type == EfiRuntimeServicesCode || type == EfiRuntimeServicesData ||
           type == EfiPalCode ? RAM_ATTR | EFI_MEMORY_RUNTIME : RAM_ATTR;
}

static uint64_t map_end(const EfiMapEntry *m) {
    return m->start + m->pages * EFI_PAGE;
}

/* Join neighbours of one type. */
static void map_merge(EfiRun *r) {
    unsigned out = 0;
    for (unsigned i = 0; i < r->n_map; i++) {
        if (out && r->map[out - 1].type == r->map[i].type &&
            r->map[out - 1].attr == r->map[i].attr &&
            map_end(&r->map[out - 1]) == r->map[i].start)
            r->map[out - 1].pages += r->map[i].pages;
        else
            r->map[out++] = r->map[i];
    }
    r->n_map = (uint16_t)out;
}

static bool map_insert(EfiRun *r, unsigned at, EfiMapEntry m) {
    if (r->n_map >= EFI_MAX_MAP) return false;
    memmove(&r->map[at + 1], &r->map[at], (r->n_map - at) * sizeof r->map[0]);
    r->map[at] = m;
    r->n_map++;
    return true;
}

/* Make [addr, addr + pages) of entry i (which holds it) `type`. */
static bool map_carve(EfiRun *r, unsigned i, uint64_t addr, uint64_t pages, uint32_t type) {
    EfiMapEntry old = r->map[i];
    uint64_t end = addr + pages * EFI_PAGE, old_end = map_end(&old);
    if (r->n_map + 2 > EFI_MAX_MAP) return false;
    unsigned at = i;
    r->n_map--;
    memmove(&r->map[i], &r->map[i + 1], (r->n_map - i) * sizeof r->map[0]);
    if (addr > old.start) {
        EfiMapEntry lo = old;
        lo.pages = (addr - old.start) / EFI_PAGE;
        map_insert(r, at++, lo);
    }
    EfiMapEntry mid = { type, 0, addr, pages, attr_of(type) };
    map_insert(r, at++, mid);
    if (end < old_end) {
        EfiMapEntry hi = old;
        hi.start = end;
        hi.pages = (old_end - end) / EFI_PAGE;
        map_insert(r, at, hi);
    }
    map_merge(r);
    r->map_key++;
    return true;
}

/* The map's entries start and end on 8 KB, the OS's page: RAM rounded in
 * to it, and the firmware's own allocations made of whole 8 KB. */
#define MAP_ALIGN UINT64_C(0x2000)

/* A region the machine named that isn't RAM: in the map in its place, or
 * (reserved) the RAM it covers taken out. */
static void map_region(EfiRun *r, const GemuEfiRegion *g) {
    uint64_t s = g->base & ~(MAP_ALIGN - 1);
    uint64_t end = (g->base + g->size + MAP_ALIGN - 1) & ~(MAP_ALIGN - 1);
    if (!g->size || end <= s) return;
    if (g->kind == GEMU_EFI_REGION_RESERVED) {
        /* each carve reshapes the map: look again from the start */
        for (bool again = true; again;) {
            again = false;
            for (unsigned i = 0; i < r->n_map && !again; i++) {
                EfiMapEntry *m = &r->map[i];
                uint64_t a = s > m->start ? s : m->start, b = end < map_end(m) ? end : map_end(m);
                if (m->type == EfiConventionalMemory && a < b)
                    again = map_carve(r, i, a, (b - a) / EFI_PAGE, EfiReservedMemoryType);
            }
        }
        return;
    }
    unsigned at = 0;
    while (at < r->n_map && r->map[at].start < s) at++;
    if ((at && map_end(&r->map[at - 1]) > s) || (at < r->n_map && r->map[at].start < end))
        return;                                 /* it overlaps: the RAM wins */
    uint32_t type = g->kind == GEMU_EFI_REGION_IO_PORTS ? EfiMemoryMappedIOPortSpace
                                                        : EfiMemoryMappedIO;
    uint64_t attr = EFI_MEMORY_UC | (g->kind == GEMU_EFI_REGION_MMIO ? 0 : EFI_MEMORY_RUNTIME);
    map_insert(r, at, (EfiMapEntry){ type, 0, s, (end - s) / EFI_PAGE, attr });
}

void efi_mem_init(GemuEfi *e) {
    EfiRun *r = &e->st.run;
    r->n_map = 0;
    r->map_key = 1;
    r->pool = r->pool_left = 0;
    uint64_t base, size;
    for (unsigned i = 0; e->p.ram_range && e->p.ram_range(e->p.ud, i, &base, &size); i++) {
        uint64_t s = (base + MAP_ALIGN - 1) & ~(MAP_ALIGN - 1);
        uint64_t end = (base + size) & ~(MAP_ALIGN - 1);
        if (end > e->p.ram_size) end = e->p.ram_size & ~(MAP_ALIGN - 1);
        if (s == 0 && end > MAP_ALIGN && r->n_map < EFI_MAX_MAP) {
            /* Page 0 is never handed out (it is NULL), but it is described,
             * as reserved: Windows' HAL only lets VideoPortInt10 reach the
             * video BIOS when the map has an entry that starts at 0. */
            unsigned at = 0;
            while (at < r->n_map && r->map[at].start < s) at++;
            map_insert(r, at, (EfiMapEntry){ EfiReservedMemoryType, 0, 0, MAP_ALIGN / EFI_PAGE,
                                             RAM_ATTR });
            s = MAP_ALIGN;
        }
        if (end <= s || r->n_map >= EFI_MAX_MAP) continue;
        unsigned at = 0;
        while (at < r->n_map && r->map[at].start < s) at++;
        map_insert(r, at, (EfiMapEntry){ EfiConventionalMemory, 0, s, (end - s) / EFI_PAGE,
                                         RAM_ATTR });
    }
    map_merge(r);
    const GemuEfiHardware *hw = &e->p.hw;
    for (unsigned i = 0; i < hw->n_region && i < GEMU_EFI_MAX_REGIONS; i++)
        map_region(r, &hw->region[i]);
    map_merge(r);
}

uint64_t efi_alloc_pages(GemuEfi *e, int how, uint32_t type, uint64_t pages, uint64_t addr) {
    EfiRun *r = &e->st.run;
    if (!pages) return 0;
    uint64_t len = pages * EFI_PAGE;
    if (how == EFI_ALLOC_ADDRESS) {
        if (addr & (EFI_PAGE - 1)) return 0;
        for (unsigned i = 0; i < r->n_map; i++) {
            EfiMapEntry *m = &r->map[i];
            if (m->type == EfiConventionalMemory && addr >= m->start &&
                addr + len <= map_end(m) && addr + len > addr)
                return map_carve(r, i, addr, pages, type) ? addr : 0;
        }
        return 0;
    }
    /* Anywhere: the highest free 8 KB-aligned place, in whole 8 KB. */
    pages = (pages + 1) & ~UINT64_C(1);
    len = pages * EFI_PAGE;
    uint64_t limit = how == EFI_ALLOC_MAX ? addr : UINT64_MAX;
    for (unsigned i = r->n_map; i-- > 0;) {
        EfiMapEntry *m = &r->map[i];
        if (m->type != EfiConventionalMemory) continue;
        uint64_t top = map_end(m);
        if (limit != UINT64_MAX && top > ((limit + 1) & ~(uint64_t)(EFI_PAGE - 1)))
            top = (limit + 1) & ~(uint64_t)(EFI_PAGE - 1);
        if (top < m->start + len) continue;
        uint64_t at = (top - len) & ~(MAP_ALIGN - 1);
        if (at < m->start) continue;
        return map_carve(r, i, at, pages, type) ? at : 0;
    }
    return 0;
}

bool efi_free_pages(GemuEfi *e, uint64_t addr, uint64_t pages) {
    EfiRun *r = &e->st.run;
    uint64_t len = pages * EFI_PAGE;
    if (!pages || (addr & (EFI_PAGE - 1))) return false;
    for (unsigned i = 0; i < r->n_map; i++) {
        EfiMapEntry *m = &r->map[i];
        if (addr >= m->start && addr + len <= map_end(m))
            return m->type != EfiConventionalMemory &&
                   map_carve(r, i, addr, pages, EfiConventionalMemory);
    }
    return false;
}

/* ── Pools ────────────────────────────────────────────────────────────── */

uint64_t efi_alloc_fw(GemuEfi *e, uint64_t size, uint32_t type) {
    EfiRun *r = &e->st.run;
    size = (size + 15) & ~UINT64_C(15);
    if (type != EfiBootServicesData) {
        uint64_t a = efi_alloc_pages(e, EFI_ALLOC_ANY, type, (size + EFI_PAGE - 1) / EFI_PAGE, 0);
        uint8_t *p = a ? efi_mem(e, a, size) : NULL;
        if (p) memset(p, 0, size);
        return a;
    }
    if (size > r->pool_left) {
        uint64_t chunk = size > 0x10000 ? (size + EFI_PAGE - 1) & ~(uint64_t)(EFI_PAGE - 1)
                                        : 0x10000;
        uint64_t a = efi_alloc_pages(e, EFI_ALLOC_ANY, EfiBootServicesData, chunk / EFI_PAGE, 0);
        if (!a) return 0;
        r->pool = a;
        r->pool_left = chunk;
    }
    uint64_t a = r->pool;
    r->pool += size;
    r->pool_left -= size;
    uint8_t *p = efi_mem(e, a, size);
    if (p) memset(p, 0, size);
    return a;
}

/* Each pool allocation is pages of its own, with a header before it. */
uint64_t efi_alloc_pool(GemuEfi *e, uint32_t type, uint64_t size) {
    uint64_t pages = ((size + POOL_HDR + EFI_PAGE - 1) / EFI_PAGE + 1) & ~UINT64_C(1);
    if (size > UINT64_C(1) << 40) return 0;
    uint64_t a = efi_alloc_pages(e, EFI_ALLOC_ANY, type, pages, 0);
    if (!a) return 0;
    efi_wr(e, a, POOL_MAGIC, 4);
    efi_wr(e, a + 4, type, 4);
    efi_wr(e, a + 8, pages, 8);
    return a + POOL_HDR;
}

bool efi_free_pool(GemuEfi *e, uint64_t addr) {
    uint64_t a = EFI_PHYS(addr) - POOL_HDR;
    if ((a & (EFI_PAGE - 1)) || efi_rd(e, a, 4) != POOL_MAGIC) return false;
    uint64_t pages = efi_rd(e, a + 8, 8);
    efi_wr(e, a, 0, 4);
    return efi_free_pages(e, a, pages);
}
