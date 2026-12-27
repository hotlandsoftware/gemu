/* GEMU's PC BIOS: INT 13h on the drives' images - diskettes A:-D: (their
 * geometry from the image's size) and hard disks 80h-83h (a geometry from
 * the partition table, or a translation like SeaBIOS's), with the
 * extensions' LBA calls.  No controller is involved: a transfer is done
 * at once. */
#include "pcbios_priv.h"
#include <string.h>

/* INT 1Eh at F000:EFC7: the diskette parameters (IBM's, for a 360K drive). */
static const uint8_t diskette_table[11] = {
    0xDF, 0x02, 0x25, 0x02, 0x09, 0x2A, 0xFF, 0x50, 0xF6, 0x0F, 0x02,
};

typedef struct { unsigned cyls, heads, spt, type; } Geom;

static Geom floppy_geom(uint64_t size) {
    static const struct { uint32_t size; Geom g; } t[] = {
        { 163840,  { 40, 1, 8, 1 } },  { 184320,  { 40, 1, 9, 1 } },
        { 327680,  { 40, 2, 8, 1 } },  { 368640,  { 40, 2, 9, 1 } },
        { 737280,  { 80, 2, 9, 3 } },  { 1228800, { 80, 2, 15, 2 } },
        { 1474560, { 80, 2, 18, 4 } }, { 2949120, { 80, 2, 36, 5 } },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (size == t[i].size) return t[i].g;
    if (size > 368640) return (Geom){ 80, 2, 18, 4 };
    return (Geom){ 40, 2, 9, 1 };
}

static GemuDrive *floppy(PcBios *b, unsigned unit) {
    return unit < PCBIOS_MAX_FLOPPIES ? b->cfg.floppy[unit] : NULL;
}

bool pcbios_floppy_inserted(PcBios *b, int unit) {
    GemuDrive *d = floppy(b, (unsigned)unit);
    return d && gemu_drive_inserted(d) && gemu_drive_size(d) > 0;
}

/* Sectors between the guest's memory at seg:off and the image at lba. */
static bool transfer(PcBios *b, GemuDrive *d, uint64_t lba, unsigned n, uint16_t seg,
                     uint16_t off, bool write) {
    uint8_t buf[512];
    uint32_t a = lin(seg, off);
    for (unsigned s = 0; s < n; s++, lba++) {
        if (write) {
            for (unsigned i = 0; i < 512; i++) buf[i] = rd8(b, a + s * 512u + i);
            if (!gemu_drive_write(d, lba * 512u, buf, 512)) return false;
        } else {
            if (!gemu_drive_read(d, lba * 512u, buf, 512)) return false;
            for (unsigned i = 0; i < 512; i++) wr8(b, a + s * 512u + i, buf[i]);
        }
    }
    return true;
}

int pcbios_read_boot_sector(PcBios *b, uint8_t dl) {
    GemuDrive *d;
    if (dl < 0x80) {
        if (!pcbios_floppy_inserted(b, dl)) return 0x80;
        d = floppy(b, dl);
    } else {
        if (dl - 0x80 >= b->n_hd) return 0x01;
        d = b->cfg.hard_disk[dl - 0x80];
    }
    return transfer(b, d, 0, 1, 0, 0x7C00, false) ? 0 : 0x04;
}

/* Result codes: an INT 13h status, or one of these. */
#define KEEP_AH -1      /* AH set by the function, CF clear */

static int fd_rwv(PcBios *b, GemuDrive *d, uint8_t fn) {
    X86Cpu *c = b->cpu;
    Geom g = floppy_geom(gemu_drive_size(d));
    unsigned cyl = CH(c), sec = CL(c) & 0x3F, head = DH(c), count = AL(c);
    AL(c) = 0;
    if (!count) return 0x01;
    if (!sec || sec > g.spt || head >= g.heads || cyl >= g.cyls) return 0x04;
    if (fn == 0x03 && gemu_drive_readonly(d)) return 0x03;
    /* the 765's multi-track read: on to head 1, not past the cylinder */
    unsigned max = g.spt - sec + 1 + (head == 0 && g.heads == 2 ? g.spt : 0);
    unsigned n = count < max ? count : max;
    uint64_t lba = ((uint64_t)cyl * g.heads + head) * g.spt + sec - 1;
    if (fn != 0x04 && !transfer(b, d, lba, n, c->es, c->bx.x, fn == 0x03)) return 0x04;
    AL(c) = (uint8_t)n;
    return n < count ? 0x04 : 0;
}

static int fd_format(PcBios *b, GemuDrive *d) {
    X86Cpu *c = b->cpu;
    Geom g = floppy_geom(gemu_drive_size(d));
    if (gemu_drive_readonly(d)) return 0x03;
    uint32_t tab = lin(rd16(b, 0x1E * 4 + 2), rd16(b, 0x1E * 4));
    uint8_t fill[512];
    memset(fill, rd8(b, tab + 8), sizeof fill);
    uint32_t list = lin(c->es, c->bx.x);
    for (unsigned i = 0; i < AL(c); i++) {
        unsigned cyl = rd8(b, list + 4 * i), head = rd8(b, list + 4 * i + 1);
        unsigned sec = rd8(b, list + 4 * i + 2);
        if (!sec || sec > g.spt || head >= g.heads || cyl >= g.cyls) continue;
        uint64_t lba = ((uint64_t)cyl * g.heads + head) * g.spt + sec - 1;
        if (!gemu_drive_write(d, lba * 512u, fill, sizeof fill)) return 0x04;
    }
    return 0;
}

static int floppy_fn(PcBios *b) {
    X86Cpu *c = b->cpu;
    unsigned unit = DL(c);
    GemuDrive *d = floppy(b, unit);
    int ndrives = 0;
    for (int u = 0; u < PCBIOS_MAX_FLOPPIES; u++)
        if (b->cfg.floppy[u]) ndrives = u + 1;
    switch (AH(c)) {
    case 0x00:
        return 0;
    case 0x01: {
        uint8_t st = bda8(b, BDA_DISK_STATUS);
        AH(c) = st;
        pcbios_ret_flag(b, X86_FLAG_CF, st != 0);
        return -2;
    }
    case 0x02: case 0x03: case 0x04:
        if (!d) return 0x80;
        if (!pcbios_floppy_inserted(b, (int)unit)) { AL(c) = 0; return 0x80; }
        return fd_rwv(b, d, AH(c));
    case 0x05:
        if (!d) return 0x80;
        if (!pcbios_floppy_inserted(b, (int)unit)) return 0x80;
        return fd_format(b, d);
    case 0x08: {
        if (!d) return 0x01;
        Geom g = pcbios_floppy_inserted(b, (int)unit) ? floppy_geom(gemu_drive_size(d))
                                                      : floppy_geom(368640);
        c->ax.x = 0;
        BH(c) = 0;
        BL(c) = (uint8_t)g.type;
        CH(c) = (uint8_t)(g.cyls - 1);
        CL(c) = (uint8_t)g.spt;
        DH(c) = (uint8_t)(g.heads - 1);
        DL(c) = (uint8_t)ndrives;
        c->es = 0xF000;
        c->di = ROM_DISKETTE_TABLE;
        return KEEP_AH;
    }
    case 0x15:          /* a diskette drive with no change line, as the XT's */
        AH(c) = d ? 0x01 : 0x00;
        return KEEP_AH;
    case 0x17:
        return d ? 0 : 0x80;
    case 0x18:
        if (!d) return 0x80;
        c->es = 0xF000;
        c->di = ROM_DISKETTE_TABLE;
        return 0;
    default:
        return 0x01;
    }
}

/* ── Hard disks ─────────────────────────────────────────────────────────── */

void pcbios_hd_geometry(PcBios *b) {
    b->n_hd = 0;
    for (int u = 0; u < PCBIOS_MAX_HARD_DISKS && b->cfg.hard_disk[u]; u++) {
        GemuDrive *d = b->cfg.hard_disk[u];
        uint64_t sectors = gemu_drive_size(d) / 512u;
        unsigned heads = 0, spt = 0;
        uint8_t mbr[512];
        if (sectors && gemu_drive_read(d, 0, mbr, sizeof mbr) && mbr[510] == 0x55 && mbr[511] == 0xAA) {
            /* the partition table's ends say what geometry it was made for */
            for (int i = 0; i < 4; i++) {
                const uint8_t *e = mbr + 446 + 16 * i;
                if (!e[4] || (e[0] & 0x7F)) continue;
                if ((e[6] & 0x3F) && e[5]) {
                    heads = e[5] + 1u;
                    spt = e[6] & 0x3Fu;
                    break;
                }
            }
        }
        if (!heads) {
            spt = 63;
            heads = 16;
            static const unsigned big[] = { 32, 64, 128, 255 };
            for (int i = 0; i < 4 && sectors > 1024ull * heads * spt; i++) heads = big[i];
            if (sectors < (uint64_t)heads * spt) {      /* tiny: one cylinder */
                heads = 1;
                spt = sectors < 63 ? (unsigned)(sectors ? sectors : 1) : 63;
            }
        }
        uint64_t cyls = sectors / ((uint64_t)heads * spt);
        if (cyls > 1024) cyls = 1024;
        if (!cyls) cyls = 1;
        b->hd[u].cyls = (uint32_t)cyls;
        b->hd[u].heads = heads;
        b->hd[u].spt = spt;
        b->hd[u].sectors = sectors;
        b->n_hd = u + 1;
    }
}

void pcbios_disk_rom(PcBios *b) {
    memcpy(b->rom + ROM_DISKETTE_TABLE, diskette_table, sizeof diskette_table);
    for (int u = 0; u < b->n_hd && u < 2; u++) {
        uint8_t *t = b->rom + ROM_HD_TABLES + 16 * u;
        memset(t, 0, 16);
        t[0] = (uint8_t)b->hd[u].cyls;
        t[1] = (uint8_t)(b->hd[u].cyls >> 8);
        t[2] = (uint8_t)b->hd[u].heads;
        t[5] = 0xFF; t[6] = 0xFF;   /* no write precompensation */
        t[8] = b->hd[u].heads > 8 ? 0x08 : 0x00;
        t[12] = t[0]; t[13] = t[1];
        t[14] = (uint8_t)b->hd[u].spt;
    }
}

void pcbios_disk_init(PcBios *b) {
    bda_w8(b, BDA_HD_COUNT, (uint8_t)b->n_hd);
    if (b->n_hd > 0) {
        wr16(b, 0x41 * 4, ROM_HD_TABLES);
        wr16(b, 0x41 * 4 + 2, 0xF000);
    }
    if (b->n_hd > 1) {
        wr16(b, 0x46 * 4, ROM_HD_TABLES + 16);
        wr16(b, 0x46 * 4 + 2, 0xF000);
    }
}

static int hd_chs(PcBios *b, unsigned u, uint8_t fn) {
    X86Cpu *c = b->cpu;
    unsigned cyl = CH(c) | (CL(c) & 0xC0u) << 2, sec = CL(c) & 0x3Fu, head = DH(c);
    unsigned count = AL(c);
    AL(c) = 0;
    if (!count || count > 128) return 0x01;
    if (!sec || sec > b->hd[u].spt || head >= b->hd[u].heads || cyl >= b->hd[u].cyls) return 0x04;
    uint64_t lba = ((uint64_t)cyl * b->hd[u].heads + head) * b->hd[u].spt + sec - 1;
    unsigned n = count;
    if (lba + n > b->hd[u].sectors) n = lba < b->hd[u].sectors ? (unsigned)(b->hd[u].sectors - lba) : 0;
    GemuDrive *d = b->cfg.hard_disk[u];
    if (fn == 0x03 && gemu_drive_readonly(d)) return 0x03;
    if (fn != 0x04 && !transfer(b, d, lba, n, c->es, c->bx.x, fn == 0x03)) return 0x04;
    AL(c) = (uint8_t)n;
    return n < count ? 0x04 : 0;
}

/* The extensions' disk address packet at DS:SI. */
static int hd_ext(PcBios *b, unsigned u, uint8_t fn) {
    X86Cpu *c = b->cpu;
    uint32_t p = lin(c->ds, c->si);
    if (rd8(b, p) < 16) return 0x01;
    unsigned count = rd16(b, p + 2);
    uint16_t off = rd16(b, p + 4), seg = rd16(b, p + 6);
    uint64_t lba = rd32(b, p + 8) | (uint64_t)rd32(b, p + 12) << 32;
    if (fn == 0x47) return lba < b->hd[u].sectors ? 0 : 0x04;
    unsigned n = count;
    if (lba >= b->hd[u].sectors) n = 0;
    else if (lba + n > b->hd[u].sectors) n = (unsigned)(b->hd[u].sectors - lba);
    GemuDrive *d = b->cfg.hard_disk[u];
    if (fn == 0x43 && gemu_drive_readonly(d)) { wr16(b, p + 2, 0); return 0x03; }
    if (fn != 0x44 && !transfer(b, d, lba, n, seg, off, fn == 0x43)) { wr16(b, p + 2, 0); return 0x04; }
    wr16(b, p + 2, (uint16_t)n);
    return n < count ? 0x04 : 0;
}

static int hard_disk_fn(PcBios *b) {
    X86Cpu *c = b->cpu;
    unsigned u = DL(c) - 0x80u;
    bool here = u < (unsigned)b->n_hd;
    if (AH(c) == 0x15) {
        if (!here) { AH(c) = 0; return KEEP_AH; }
        AH(c) = 0x03;
        c->cx.x = (uint16_t)(b->hd[u].sectors >> 16);
        c->dx.x = (uint16_t)b->hd[u].sectors;
        return KEEP_AH;
    }
    if (!here) return 0x01;
    switch (AH(c)) {
    case 0x00: case 0x05: case 0x09: case 0x0C: case 0x0D: case 0x10: case 0x11: case 0x14:
        return 0;
    case 0x01: {
        uint8_t st = bda8(b, BDA_HD_STATUS);
        AH(c) = st;
        pcbios_ret_flag(b, X86_FLAG_CF, st != 0);
        return -2;
    }
    case 0x02: case 0x03: case 0x04:
        return hd_chs(b, u, AH(c));
    case 0x08: {
        unsigned mc = b->hd[u].cyls - 1;
        c->ax.x = 0;
        CH(c) = (uint8_t)mc;
        CL(c) = (uint8_t)(b->hd[u].spt | (mc >> 2 & 0xC0));
        DH(c) = (uint8_t)(b->hd[u].heads - 1);
        DL(c) = (uint8_t)b->n_hd;
        return KEEP_AH;
    }
    case 0x41:
        if (c->bx.x != 0x55AA) return 0x01;
        c->bx.x = 0xAA55;
        AH(c) = 0x01;
        c->cx.x = 0x0001;       /* the fixed disk access calls */
        return KEEP_AH;
    case 0x42: case 0x43: case 0x44: case 0x47:
        return hd_ext(b, u, AH(c));
    case 0x48: {
        uint32_t p = lin(c->ds, c->si);
        if (rd16(b, p) < 26) return 0x01;
        wr16(b, p, 26);
        wr16(b, p + 2, 0x0002);
        wr32(b, p + 4, b->hd[u].cyls);
        wr32(b, p + 8, b->hd[u].heads);
        wr32(b, p + 12, b->hd[u].spt);
        wr32(b, p + 16, (uint32_t)b->hd[u].sectors);
        wr32(b, p + 20, (uint32_t)(b->hd[u].sectors >> 32));
        wr16(b, p + 24, 512);
        return 0;
    }
    default:
        return 0x01;
    }
}

void pcbios_int13(PcBios *b) {
    X86Cpu *c = b->cpu;
    bool hd = DL(c) & 0x80;
    int st = hd ? hard_disk_fn(b) : floppy_fn(b);
    if (st == -2) return;           /* get status: as it was */
    if (st == KEEP_AH) {
        pcbios_ret_flag(b, X86_FLAG_CF, false);
        return;
    }
    AH(c) = (uint8_t)st;
    bda_w8(b, hd ? BDA_HD_STATUS : BDA_DISK_STATUS, (uint8_t)st);
    pcbios_ret_flag(b, X86_FLAG_CF, st != 0);
}
