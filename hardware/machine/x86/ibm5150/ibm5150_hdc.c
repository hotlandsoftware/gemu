/* The IBM Fixed Disk Adapter in a 5150 (-device ibm-fixed-disk): its ROM,
 * and the drives from -hda/-hdb, each jumpered to the drive type its
 * image is the size of. */
#include "ibm5150_board.h"
#include "gemu/sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* BIOSes from before 10/27/82 don't look for adapter ROMs, so the fixed
 * disk adapter's never runs under them. */
static void warn_old_bios(const Ibm5150State *s) {
    static const char *const no_rom_scan[] = {
        "a259306c47b43e14ef6378d7bdeff67331a2519d363bc36b3f354bc91a6874c8",  /* 24APR81 */
        "0932d30f91df12761e05bb0229508b4255329990e76264fdc8f1cdc3bf07c0e4",  /* 19OCT81 */
        "8aa2c24a4d342b77624cba34f4881ffee125e941900c45a186cf1c8af249cd1a",  /* 16AUG82 */
    };
    GemuSha256Ctx ctx;
    uint8_t digest[GEMU_SHA256_DIGEST_LEN];
    char hex[65];
    gemu_sha256_init(&ctx);
    gemu_sha256_update(&ctx, s->bios, IBM5150_BIOS_SIZE);
    gemu_sha256_final(&ctx, digest);
    gemu_sha256_hex(digest, hex);
    for (size_t i = 0; i < sizeof(no_rom_scan) / sizeof(no_rom_scan[0]); i++)
        if (strcmp(hex, no_rom_scan[i]) == 0)
            fprintf(stderr, "gemu: warning: this BIOS predates adapter ROM support, so the fixed "
                            "disk adapter's ROM won't run (it needs the 10/27/82 BIOS)\n");
}

/* The adapter's ROM holds the drive types its jumpers choose between: a
 * table of 16-byte entries (cylinders, heads, ...) that it points INT 41h
 * at with MOV WORD [0104h], table.  Returns the table's offset, or -1. */
static int hdc_drive_table(const Ibm5150State *s) {
    for (uint32_t i = 0; i + 6 <= s->hdc_rom_size; i++) {
        const uint8_t *p = &s->hdc_rom[i];
        if (p[0] == 0xC7 && p[1] == 0x06 && p[2] == 0x04 && p[3] == 0x01) {
            uint32_t t = p[4] | (uint32_t)p[5] << 8;
            if (t + 4 * 16 <= s->hdc_rom_size) return (int)t;
        }
    }
    return -1;
}

static uint64_t hdc_type_bytes(const uint8_t *e) {
    return (uint64_t)(e[0] | e[1] << 8) * e[2] * IBM_HDC_SPT * IBM_HDC_SECTOR;
}

/* -device ibm-fixed-disk[,romfile=FILE][,interleave=N][,irq=5|2][,rom=on|off]:
 * the card, its ROM
 * (romfile=, or the one the ROM scan found: 5000059 before 59X7291) and
 * the drives from -hda/-hdb, each one's type jumpered to the table entry
 * its image is the size of. */
bool ibm5150_attach_fixed_disk(Ibm5150State *s, const X86Config *cfg, const char *scanned_rom) {
    const char *romfile = scanned_rom;
    unsigned interleave = 6;   /* how IBM formatted these drives */
    int want_type[2] = { -1, -1 };
    bool rom_on = true;
    s->hdc_irq = 5;
    char opts[512];
    snprintf(opts, sizeof(opts), "%s", cfg->hdc_opts ? cfg->hdc_opts : "");
    for (char *o = strtok(opts, ","); o; o = strtok(NULL, ",")) {
        if (strncmp(o, "romfile=", 8) == 0) romfile = o + 8;
        else if ((strncmp(o, "type0=", 6) == 0 || strncmp(o, "type1=", 6) == 0) &&
                 o[6] >= '0' && o[6] <= '3' && !o[7]) {
            want_type[o[4] - '0'] = o[6] - '0';
        } else if (strncmp(o, "interleave=", 11) == 0) {
            interleave = (unsigned)atoi(o + 11);
            if (interleave < 1 || interleave >= IBM_HDC_SPT) {
                fprintf(stderr, "gemu: ibm-fixed-disk: interleave must be 1-16\n");
                return false;
            }
        } else if (strcmp(o, "irq=5") == 0 || strcmp(o, "irq=2") == 0) {
            s->hdc_irq = (uint8_t)(o[4] - '0');
        } else if (strcmp(o, "rom=on") == 0 || strcmp(o, "rom=off") == 0) {
            rom_on = strcmp(o, "rom=on") == 0;
        } else {
            fprintf(stderr, "gemu: ibm-fixed-disk: unknown option '%s' (romfile=, type0=0-3, "
                            "type1=0-3, interleave=, irq=5|2, rom=on|off)\n", o);
            return false;
        }
    }
    if (!romfile) {
        fprintf(stderr, "gemu: ibm-fixed-disk needs its BIOS ROM (5000059 or 59X7291): "
                        "-rom roms/ibm5150 to scan, or romfile=FILE\n");
        return false;
    }
    FILE *f = fopen(romfile, "rb");
    if (!f) { fprintf(stderr, "gemu: ibm-fixed-disk: cannot open '%s'\n", romfile); return false; }
    s->hdc_rom_size = (uint32_t)fread(s->hdc_rom, 1, IBM5150_HDC_ROM_MAX, f);
    fclose(f);
    int table = hdc_drive_table(s);
    if (s->hdc_rom_size < 3 || s->hdc_rom[0] != 0x55 || s->hdc_rom[1] != 0xAA || table < 0) {
        fprintf(stderr, "gemu: ibm-fixed-disk: '%s' isn't a fixed disk adapter ROM\n", romfile);
        return false;
    }

    IbmHdc *h = s->hdc;
    for (int u = 0; u < 2; u++) {
        GemuDrive *d = gemu_drive_get(GEMU_DRIVE_IF_IDE, 0, u);
        if (!d) continue;
        if (gemu_drive_media(d) != GEMU_DRIVE_MEDIA_DISK) {
            fprintf(stderr, "gemu: ibm-fixed-disk: %s is a CD-ROM; the adapter takes hard disks\n",
                    gemu_drive_name(d));
            return false;
        }
        uint64_t size = gemu_drive_size(d);
        /* the first type the size fits, unless typeN= picked one (59X7291's
         * 612x4 and 306x8 drives are the same size) */
        int type = -1;
        for (int t = 0; t < 4 && type < 0; t++)
            if (hdc_type_bytes(&s->hdc_rom[table + 16 * t]) == size &&
                (want_type[u] < 0 || want_type[u] == t)) type = t;
        if (type < 0) {
            fprintf(stderr, "gemu: ibm-fixed-disk: %s is %llu bytes, which isn't %s.  "
                            "The ROM's drive types (17 sectors of 512 bytes per track):\n",
                    gemu_drive_name(d), (unsigned long long)size,
                    want_type[u] < 0 ? "a drive this ROM knows" : "the drive type chosen");
            for (int t = 0; t < 4; t++) {
                const uint8_t *e = &s->hdc_rom[table + 16 * t];
                fprintf(stderr, "  type %d: %4u cylinders, %u heads: %llu bytes\n", t,
                        (unsigned)(e[0] | e[1] << 8), e[2], (unsigned long long)hdc_type_bytes(e));
            }
            fprintf(stderr, "Create an empty one with e.g. truncate -s %llu hd.img\n",
                    (unsigned long long)hdc_type_bytes(&s->hdc_rom[table + 16 * 0]));
            return false;
        }
        const uint8_t *e = &s->hdc_rom[table + 16 * type];
        h->drive[u] = d;
        h->geom[u] = (IbmHdcGeometry){ (uint16_t)(e[0] | e[1] << 8), e[2] };
        h->interleave[u] = (uint8_t)interleave;
        h->jumpers |= (uint8_t)(type << (u == 0 ? 2 : 0));
    }
    /* rom=off: the ROM jumper out.  The drive types still come from the
     * ROM's table - they're what the drive jumpers select. */
    s->hdc_rom_mapped = rom_on ? s->hdc_rom_size : 0;
    h->clock_hz = IBM5150_CPU_HZ;
    warn_old_bios(s);
    return true;
}
