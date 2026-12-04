/* QEMU's and Bochs's standard VGA PCI card (Bochs VBE); see stdvga.h. */
#include "stdvga.h"
#include "bus/pci.h"

#include <string.h>

#define CMD_IO  0x1u
#define CMD_MEM 0x2u
#define LEGACY_MEM_BASE 0xA0000u
#define LEGACY_MEM_SIZE 0x20000u
#define VBE_PORT_INDEX  0x1CEu
#define VBE_PORT_DATA   0x1CFu     /* and 1D0h, as on QEMU */
#define VBE_BANK_SIZE   0x10000u
/* BAR2's blocks (QEMU's layout): the VGA ports 3C0-3DF, the VBE registers
 * a word each, QEMU's extended registers (their size and the frame buffer's
 * byte order). */
#define MMIO_VGA        0x400u
#define MMIO_VBE        0x500u
#define MMIO_QEXT       0x600u
#define QEXT_SIZE       8u
#define QEXT_LITTLE_ENDIAN 0x1e1e1e1eu

static uint16_t get_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t command(const StdVga *s) { return get_le16(s->cfg + 0x04); }
static bool valid_len(unsigned len) { return len == 1 || len == 2 || len == 4 || len == 8; }
/* An access of `len` bytes that nothing answers: all ones. */
static uint64_t ones(unsigned len) { return len >= 8 ? ~UINT64_C(0) : (UINT64_C(1) << (8 * len)) - 1; }

/* ---- VBE ------------------------------------------------------------------ */

static bool vbe_on(const StdVga *s) { return s->vbe[STDVGA_VBE_ENABLE] & STDVGA_VBE_ENABLED; }
static unsigned vbe_bpp(const StdVga *s) { return s->vbe[STDVGA_VBE_BPP]; }

/* Bytes a scan line takes in VRAM; for 4 bits a pixel, in each plane. */
static uint32_t vbe_line_bytes(const StdVga *s) {
    const uint32_t w = s->vbe[STDVGA_VBE_VIRT_WIDTH];
    return vbe_bpp(s) == 4 ? w / 8 : w * ((vbe_bpp(s) + 7) / 8);
}

static uint32_t vbe_start(const StdVga *s) {
    const uint32_t x = s->vbe[STDVGA_VBE_X_OFFSET], y = s->vbe[STDVGA_VBE_Y_OFFSET];
    return vbe_bpp(s) == 4 ? y * vbe_line_bytes(s) + x / 8
                           : y * vbe_line_bytes(s) + x * ((vbe_bpp(s) + 7) / 8);
}

static uint16_t vbe_read(const StdVga *s, unsigned idx) {
    const bool caps = s->vbe[STDVGA_VBE_ENABLE] & STDVGA_VBE_GETCAPS;
    switch (idx) {
    case STDVGA_VBE_XRES: return caps ? (uint16_t)s->wiring.max_w : s->vbe[idx];
    case STDVGA_VBE_YRES: return caps ? (uint16_t)s->wiring.max_h : s->vbe[idx];
    case STDVGA_VBE_BPP:  return caps ? 32 : s->vbe[idx];
    case STDVGA_VBE_VIDEO_MEMORY_64K: return (uint16_t)(s->vga->vram_size / VBE_BANK_SIZE);
    default: return idx < STDVGA_VBE_NREGS ? s->vbe[idx] : 0;
    }
}

static void vbe_write(StdVga *s, unsigned idx, uint16_t v) {
    uint16_t *r = s->vbe;
    switch (idx) {
    case STDVGA_VBE_ID:
        if (v >= 0xB0C0 && v <= 0xB0C5)
            r[idx] = v;
        return;
    case STDVGA_VBE_XRES:
        r[idx] = v > s->wiring.max_w ? (uint16_t)s->wiring.max_w : (uint16_t)(v & ~7u);
        break;
    case STDVGA_VBE_YRES:
        r[idx] = v > s->wiring.max_h ? (uint16_t)s->wiring.max_h : v;
        break;
    case STDVGA_VBE_BPP:
        r[idx] = (v == 4 || v == 8 || v == 15 || v == 16 || v == 24 || v == 32) ? v : 8;
        break;
    case STDVGA_VBE_BANK:
        r[idx] = (uint16_t)(v & ((s->vga->vram_size / VBE_BANK_SIZE) - 1));
        return;
    case STDVGA_VBE_ENABLE:
        if ((v & STDVGA_VBE_ENABLED) && !vbe_on(s)) {
            /* A mode starts with the whole picture at the top of VRAM. */
            r[STDVGA_VBE_VIRT_WIDTH] = r[STDVGA_VBE_XRES];
            r[STDVGA_VBE_VIRT_HEIGHT] = r[STDVGA_VBE_YRES];
            r[STDVGA_VBE_X_OFFSET] = r[STDVGA_VBE_Y_OFFSET] = 0;
            r[STDVGA_VBE_BANK] = 0;
            if (!(v & STDVGA_VBE_NOCLEARMEM)) {
                memset(s->vga->vram, 0, s->vga->vram_size);
                vga_vram_written(s->vga, 0, (unsigned)s->vga->vram_size);
            }
        }
        r[idx] = v;
        break;
    case STDVGA_VBE_VIRT_WIDTH:
        if (v < r[STDVGA_VBE_XRES])
            return;
        r[idx] = v;
        if (vbe_line_bytes(s)) {
            const uint32_t h = (uint32_t)(s->vga->vram_size / vbe_line_bytes(s));
            r[STDVGA_VBE_VIRT_HEIGHT] = (uint16_t)(h > 0xFFFF ? 0xFFFF : h);
        }
        break;
    case STDVGA_VBE_VIRT_HEIGHT:
    case STDVGA_VBE_X_OFFSET:
    case STDVGA_VBE_Y_OFFSET:
        r[idx] = v;
        break;
    default:
        return;
    }
    vga_touch_all(s->vga);
}

/* ---- the VGA ports ---------------------------------------------------------- */

/* Input status 1 (3DA) of a 60 Hz frame: vertical retrace over its last
 * 6.3%, display disabled over its last 9.5% (as rage128.c). */
static uint8_t status1(const StdVga *s) {
    const uint64_t hz = s->wiring.clock_hz;
    const uint64_t frame = hz / 60 ? hz / 60 : 1;
    const uint64_t phase = (s->wiring.clock(s->wiring.opaque) % frame) * 19886u / frame;
    return (uint8_t)((phase >= 18636u ? 0x08 : 0) | (phase >= 18000u ? 0x01 : 0));
}

static bool dac8_mode(const StdVga *s) { return s->vbe[STDVGA_VBE_ENABLE] & STDVGA_VBE_8BIT_DAC; }

/* A byte at a VGA port.  The DAC ports are watched so the 8-bit DAC VBE
 * offers has its own copy of every entry; the core keeps 6 bits. */
static bool vga_port(StdVga *s, bool write, uint16_t port, uint8_t *v) {
    uint64_t val = *v;
    switch (port) {
    case 0x3C3:                      /* VGA enable: always on */
        if (!write) *v = 1;
        return true;
    case 0x3C7:
        if (write) { s->dac8_ridx = *v; s->dac8_rsub = 0; }
        break;
    case 0x3C8:
        if (write) { s->dac8_widx = *v; s->dac8_wsub = 0; }
        break;
    case 0x3C9:
        if (write) {
            const uint8_t b = dac8_mode(s) ? *v : (uint8_t)((*v & 0x3F) << 2 | (*v & 0x3F) >> 4);
            s->dac8[s->dac8_widx][s->dac8_wsub] = b;
            if (++s->dac8_wsub == 3) { s->dac8_wsub = 0; s->dac8_widx++; }
            if (dac8_mode(s)) val = *v >> 2;
        } else {
            const uint8_t b = s->dac8[s->dac8_ridx][s->dac8_rsub];
            if (++s->dac8_rsub == 3) { s->dac8_rsub = 0; s->dac8_ridx++; }
            if (!vga_io(s->vga, false, port, 1, &val)) return false;
            *v = dac8_mode(s) ? b : (uint8_t)val;
            return true;
        }
        break;
    case 0x3BA:
    case 0x3DA:
        if (!write) s->vga->retrace = status1(s);
        break;
    }
    if (!vga_io(s->vga, write, port, 1, &val))
        return false;
    if (!write) *v = (uint8_t)val;
    return true;
}

/* An access at the VGA ports: the core takes an index port's 16-bit write
 * (index, then data) whole; everything else a byte at a time. */
static bool legacy_io(StdVga *s, bool write, uint16_t port, unsigned len, uint64_t *val) {
    if (len > 1 && write && (port == 0x3C4 || port == 0x3CE || port == 0x3B4 || port == 0x3D4))
        return vga_io(s->vga, true, port, len, val);
    uint64_t out = 0;
    for (unsigned i = 0; i < len; i++) {
        uint8_t b = (uint8_t)(*val >> (8 * i));
        if (!vga_port(s, write, (uint16_t)(port + i), &b))
            return false;
        out |= (uint64_t)b << (8 * i);
    }
    if (!write) *val = out;
    return true;
}

/* ---- memory --------------------------------------------------------------- */

static uint64_t bar_base(const StdVga *s, unsigned idx) {
    return get_le32(s->cfg + 0x10 + 4 * idx) & ~(uint32_t)0xF;
}

static bool rom_present(const StdVga *s) { return s->rom && s->rom_len; }

static bool rom_range(const StdVga *s, uint64_t *base) {
    const uint32_t raw = get_le32(s->cfg + 0x30);
    if (!(command(s) & CMD_MEM) || !rom_present(s) || !(raw & 1u) || !(raw & 0xFFFFF800u))
        return false;
    *base = raw & 0xFFFFF800u;
    return true;
}

/* VRAM bytes, little-endian; outside it reads ones and drops writes. */
static void vram_access(StdVga *s, bool write, uint64_t off, unsigned len, uint64_t *val) {
    Vga *vg = s->vga;
    if (off + len > vg->vram_size) {
        if (!write) *val = ones(len);
        return;
    }
    if (write) {
        for (unsigned i = 0; i < len; i++)
            vg->vram[off + i] = (uint8_t)(*val >> (8 * i));
        vga_vram_written(vg, off, len);
    } else {
        uint64_t out = 0;
        for (unsigned i = 0; i < len; i++)
            out |= (uint64_t)vg->vram[off + i] << (8 * i);
        *val = out;
    }
}

/* The 0xA0000 window: in a VBE mode above 4 bits a pixel, a 64 KiB bank of
 * VRAM (BANK selects which); otherwise the VGA core's planes. */
static void legacy_mem(StdVga *s, bool write, uint32_t off, unsigned len, uint64_t *val) {
    if (vbe_on(s) && vbe_bpp(s) > 4) {
        if (off + len > VBE_BANK_SIZE) {
            if (!write) *val = ones(len);
            return;
        }
        vram_access(s, write, (uint64_t)s->vbe[STDVGA_VBE_BANK] * VBE_BANK_SIZE + off, len, val);
        return;
    }
    if (write) {
        for (unsigned i = 0; i < len; i++)
            vga_mem_write(s->vga, off + i, (uint8_t)(*val >> (8 * i)));
    } else {
        uint64_t out = 0;
        for (unsigned i = 0; i < len; i++)
            out |= (uint64_t)vga_mem_read(s->vga, off + i) << (8 * i);
        *val = out;
    }
}

/* BAR2: the VGA ports, the VBE registers, QEMU's extended registers. */
static void mmio(StdVga *s, bool write, uint32_t off, unsigned len, uint64_t *val) {
    if (off >= MMIO_VGA && off + len <= MMIO_VGA + 0x20) {
        if (!legacy_io(s, write, (uint16_t)(0x3C0 + off - MMIO_VGA), len, val) && !write)
            *val = ones(len);
        return;
    }
    if (off >= MMIO_VBE && off < MMIO_VBE + 2 * (STDVGA_VBE_NREGS + 1) && len == 2 && !(off & 1)) {
        const unsigned idx = (off - MMIO_VBE) / 2;
        if (write) vbe_write(s, idx, (uint16_t)*val);
        else *val = vbe_read(s, idx);
        return;
    }
    if (off >= MMIO_QEXT && off < MMIO_QEXT + QEXT_SIZE && len == 4 && !write) {
        *val = off == MMIO_QEXT ? QEXT_SIZE : QEXT_LITTLE_ENDIAN;
        return;
    }
    if (!write) *val = 0;
}

static bool mem_access(StdVga *s, bool write, uint64_t addr, unsigned len, uint64_t *val) {
    if (!valid_len(len) || !(command(s) & CMD_MEM))
        return false;
    uint64_t rom;
    if (rom_range(s, &rom) && addr - rom < STDVGA_ROM_BAR_SIZE) {
        if (!write) {
            uint64_t out = 0;
            for (unsigned k = 0; k < len; k++) {
                const uint64_t o = addr - rom + k;
                out |= (uint64_t)(o < s->rom_len ? s->rom[o] : 0xFFu) << (8 * k);
            }
            *val = out;
        }
        return true;
    }
    const uint64_t fb = bar_base(s, 0), regs = bar_base(s, 2);
    if (fb && addr - fb < s->vga->vram_size) {
        vram_access(s, write, addr - fb, len, val);
        return true;
    }
    if (regs && addr - regs < STDVGA_MMIO_BAR_SIZE) {
        mmio(s, write, (uint32_t)(addr - regs), len, val);
        return true;
    }
    if (addr >= LEGACY_MEM_BASE && addr < LEGACY_MEM_BASE + LEGACY_MEM_SIZE) {
        legacy_mem(s, write, (uint32_t)(addr - LEGACY_MEM_BASE), len, val);
        return true;
    }
    return false;
}

static bool io_access(StdVga *s, bool write, uint16_t port, unsigned len, uint64_t *val) {
    if (!valid_len(len) || !(command(s) & CMD_IO))
        return false;
    if (port == VBE_PORT_INDEX) {
        if (write) s->vbe_index = (uint16_t)*val;
        else *val = s->vbe_index;
        return true;
    }
    if (port == VBE_PORT_DATA || port == VBE_PORT_DATA + 1) {
        /* A word at 1CFh crosses a dword, so the bus splits it into bytes
         * at 1CFh and 1D0h: the low byte waits for the high one.  A word at
         * 1D0h (QEMU's alias) is whole. */
        if (len == 1) {
            const unsigned sh = port == VBE_PORT_DATA ? 0 : 8;
            if (write) {
                s->vbe_latch = (uint16_t)((s->vbe_latch & ~(0xFFu << sh)) | (*val & 0xFFu) << sh);
                if (sh)
                    vbe_write(s, s->vbe_index, s->vbe_latch);
            } else {
                *val = (vbe_read(s, s->vbe_index) >> sh) & 0xFFu;
            }
            return true;
        }
        if (write) vbe_write(s, s->vbe_index, (uint16_t)*val);
        else *val = vbe_read(s, s->vbe_index);
        return true;
    }
    if (port >= 0x3B0 && port <= 0x3DF)
        return legacy_io(s, write, port, len, val);
    return false;
}

/* ---- PCI configuration space ------------------------------------------------ */

static void cfg_poweron(StdVga *s) {
    uint8_t *c = s->cfg;
    memset(c, 0, sizeof s->cfg);
    put_le16(c + 0x00, STDVGA_VENDOR_ID);
    put_le16(c + 0x02, STDVGA_DEVICE_ID);
    c[0x08] = 0x02;                  /* revision, as QEMU's */
    c[0x0B] = 0x03;                  /* class: VGA-compatible display */
    c[0x10] = 0x08;                  /* BAR0: prefetchable memory */
    put_le16(c + 0x2C, 0x1AF4);      /* subsystem: QEMU's */
    put_le16(c + 0x2E, 0x1100);
}

static uint32_t bar_size(const StdVga *s, unsigned idx) {
    return idx == 0 ? (uint32_t)s->vga->vram_size : idx == 2 ? STDVGA_MMIO_BAR_SIZE : 0;
}

/* A write of any width within one dword: the header's writable bytes as
 * they are; a BAR or the ROM base as the dword it makes, with the bits
 * below the window's size (and the type bits) fixed - firmware enables the
 * ROM with a byte write to 30h. */
static void cfg_write(StdVga *s, unsigned reg, unsigned len, uint32_t val) {
    const unsigned dw = reg & ~3u, sh = 8 * (reg & 3u);
    const uint32_t m = (len >= 4 ? 0xFFFFFFFFu : ((1u << (8 * len)) - 1)) << sh;
    const uint32_t nv = (get_le32(s->cfg + dw) & ~m) | ((val << sh) & m);
    if (dw >= 0x10 && dw <= 0x24) {
        const uint32_t size = bar_size(s, (dw - 0x10) / 4);
        if (size)
            put_le32(s->cfg + dw, (nv & ~(size - 1u)) | (get_le32(s->cfg + dw) & 0xFu));
        return;
    }
    if (dw == 0x30) {
        if (rom_present(s))
            put_le32(s->cfg + 0x30, (nv & ~(STDVGA_ROM_BAR_SIZE - 1u) & 0xFFFFF800u) | (nv & 1u));
        return;
    }
    for (unsigned i = 0; i < len; i++) {
        const unsigned b = reg + i;
        const uint8_t v = (uint8_t)(val >> (8 * i));
        if (b == 0x04)
            s->cfg[b] = v & (CMD_IO | CMD_MEM);
        else if (b == 0x0C || b == 0x0D || b == 0x3C)
            s->cfg[b] = v;
    }
}

static uint32_t cfg_read(const StdVga *s, unsigned reg, unsigned len) {
    uint32_t v = 0;
    for (unsigned i = 0; i < len && reg + i < sizeof s->cfg; i++)
        v |= (uint32_t)s->cfg[reg + i] << (8 * i);
    return v;
}

/* ---- the card -------------------------------------------------------------- */

void stdvga_init(StdVga *s, Vga *vga, const StdVgaWiring *wiring) {
    memset(s, 0, sizeof *s);
    s->vga = vga;
    s->wiring = *wiring;
    stdvga_reset(s);
}

void stdvga_reset(StdVga *s) {
    cfg_poweron(s);
    memset(s->vbe, 0, sizeof s->vbe);
    s->vbe[STDVGA_VBE_ID] = 0xB0C5;
    s->vbe[STDVGA_VBE_BPP] = 8;
    s->vbe_index = 0;
    s->vbe_latch = 0;
    memset(s->dac8, 0, sizeof s->dac8);
    s->dac8_widx = s->dac8_wsub = s->dac8_ridx = s->dac8_rsub = 0;
    vga_reset(s->vga);
    vga_touch_all(s->vga);
}

void stdvga_set_rom(StdVga *s, const uint8_t *rom, uint32_t len) {
    s->rom = rom;
    s->rom_len = len > STDVGA_ROM_BAR_SIZE ? STDVGA_ROM_BAR_SIZE : len;
}

/* The colour of an 8-bit pixel: the DAC through the pixel mask, at the
 * width VBE's DAC control chose. */
static void palette(const StdVga *s, uint32_t *argb) {
    const Vga *vg = s->vga;
    for (unsigned i = 0; i < 256; i++) {
        const unsigned idx = i & vg->pixel_mask;
        uint32_t c = 0xFF000000u;
        for (unsigned k = 0; k < 3; k++) {
            uint32_t v;
            if (dac8_mode(s)) {
                v = s->dac8[idx][k];
            } else {
                const uint32_t v6 = vg->dac[idx * 3u + k] & 0x3Fu;
                v = (v6 << 2) | (v6 >> 4);
            }
            c |= v << (16 - 8 * k);
        }
        argb[i] = c;
    }
}

bool stdvga_scanout(StdVga *s, uint32_t *fb, uint32_t fb_w, uint32_t fb_h,
                    uint32_t *out_w, uint32_t *out_h) {
    if (!vbe_on(s))
        return false;
    const Vga *vg = s->vga;
    uint32_t w = s->vbe[STDVGA_VBE_XRES], h = s->vbe[STDVGA_VBE_YRES];
    if (w > fb_w) w = fb_w;
    if (h > fb_h) h = fb_h;
    *out_w = w;
    *out_h = h;
    const unsigned bpp = vbe_bpp(s);
    const uint32_t line = vbe_line_bytes(s), start = vbe_start(s);
    uint32_t pal[256];
    if (bpp <= 8) {
        palette(s, pal);
        if (bpp == 4)            /* the planar colours go through the attributes */
            for (unsigned i = 0; i < 16; i++)
                pal[i] = pal[vg->attr[i] & 0x3Fu];
    }
    const unsigned bytes = (bpp + 7) / 8;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t *o = &fb[y * fb_w];
        const uint64_t row = (uint64_t)start + (uint64_t)y * line;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t rgb;
            if (bpp == 4) {
                const uint64_t a = row + x / 8;
                const unsigned bit = 7 - (x & 7);
                unsigned c = 0;
                if (a < VGA_PLANE_SIZE)
                    for (unsigned p = 0; p < 4; p++)
                        c |= ((vg->plane[p][a] >> bit) & 1u) << p;
                o[x] = pal[c];
                continue;
            }
            const uint64_t a = row + (uint64_t)x * bytes;
            if (a + bytes > vg->vram_size) {
                o[x] = 0xFF000000u;
                continue;
            }
            const uint8_t *p = vg->vram + a;
            switch (bpp) {
            case 8:
                o[x] = pal[p[0]];
                continue;
            case 15: {
                const uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8;
                const uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
                rgb = (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
                break;
            }
            case 16: {
                const uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8;
                const uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
                rgb = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
                break;
            }
            default:                 /* 24 and 32: blue, green, red */
                rgb = (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
                break;
            }
            o[x] = 0xFF000000u | rgb;
        }
    }
    (void)vga_vram_take_any(s->vga);
    return true;
}

/* ---- the PCI function -------------------------------------------------------- */

static bool mem_claims(const StdVga *s, uint64_t addr) {
    if (!(command(s) & CMD_MEM))
        return false;
    if (addr >= LEGACY_MEM_BASE && addr < LEGACY_MEM_BASE + LEGACY_MEM_SIZE)
        return true;
    const uint64_t fb = bar_base(s, 0), regs = bar_base(s, 2);
    uint64_t rom;
    return (fb && addr - fb < s->vga->vram_size) ||
           (regs && addr - regs < STDVGA_MMIO_BAR_SIZE) ||
           (rom_range(s, &rom) && addr - rom < STDVGA_ROM_BAR_SIZE);
}

/* Its BARs, the ROM and the fixed ports.  (The legacy memory window is the
 * machine's to place: it lies over RAM.) */
static unsigned pci_windows_op(const void *d, PciWindow *w) {
    const StdVga *s = d;
    unsigned n = 0;
    if (command(s) & CMD_MEM) {
        const uint64_t fb = bar_base(s, 0), regs = bar_base(s, 2);
        uint64_t rom;
        if (fb) w[n++] = (PciWindow){ false, fb, s->vga->vram_size };
        if (regs) w[n++] = (PciWindow){ false, regs, STDVGA_MMIO_BAR_SIZE };
        if (rom_range(s, &rom)) w[n++] = (PciWindow){ false, rom, STDVGA_ROM_BAR_SIZE };
    }
    if (command(s) & CMD_IO) {
        w[n++] = (PciWindow){ true, 0x3B0, 0x30 };
        w[n++] = (PciWindow){ true, VBE_PORT_INDEX, 3 };
    }
    return n;
}
static uint32_t pci_cfg_read_op(const void *d, unsigned reg, unsigned size) {
    return cfg_read(d, reg, size);
}
static void pci_cfg_write_op(void *d, unsigned reg, unsigned size, uint32_t val) {
    cfg_write(d, reg, size, val);
}
static bool pci_mem_claims_op(const void *d, uint64_t addr) {
    return mem_claims(d, addr);
}
static bool pci_mem_access_op(void *d, bool write, uint64_t addr, unsigned size, uint64_t *val) {
    return mem_access(d, write, addr, size, val);
}
static bool pci_io_access_op(void *d, bool write, uint16_t port, unsigned size, uint64_t *val) {
    return io_access(d, write, port, size, val);
}
const PciFunctionOps stdvga_pci_ops = {
    .name = "standard VGA", .cfg_read = pci_cfg_read_op, .cfg_write = pci_cfg_write_op,
    .mem_claims = pci_mem_claims_op, .mem_access = pci_mem_access_op,
    .io_access = pci_io_access_op, .windows = pci_windows_op,
};
