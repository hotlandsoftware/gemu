/* The Atari 400/800's SIO bus and its 810s (high level) - see a400_sio.h. */
#include "a400_sio.h"
#include "gemu/bytes.h"
#include <stdlib.h>
#include <string.h>

/* ── The ATR image ───────────────────────────────────────────────────────────
 * A sector dump with a 16-byte header.  In double-density images sectors
 * 1-3 remain 128 bytes; later sectors use the size in the header. */

#define ATR_HEADER 16u

void a400_drive_unload(A400Drive *dr) {
    if (dr->file) fclose(dr->file);
    free(dr->data);
    dr->file = NULL;
    dr->data = NULL;
    dr->size = 0;
    dr->sector_size = 0;
    dr->sectors = 0;
    dr->readonly = dr->snapshot = false;
}

void a400_sio_init(A400Sio *sio, int n_drives) {
    memset(sio, 0, sizeof *sio);
    for (int u = 0; u < MOS_ATARI_MAX_DRIVES; u++) {
        sio->drive[u].unit = u + 1;
        sio->drive[u].present = u < n_drives;
    }
}

void a400_sio_free(A400Sio *sio) {
    for (int u = 0; u < MOS_ATARI_MAX_DRIVES; u++) a400_drive_unload(&sio->drive[u]);
}

bool a400_sio_any_drive(const A400Sio *sio) {
    for (int u = 0; u < MOS_ATARI_MAX_DRIVES; u++)
        if (sio->drive[u].present) return true;
    return false;
}

/* Otherwise the file stays open for the sectors written back. */
bool a400_drive_load(A400Drive *dr, const char *path, bool readonly, bool snapshot) {
    bool writable = !readonly && !snapshot;
    FILE *f = fopen(path, writable ? "r+b" : "rb");
    if (!f && writable) {                       /* a read-only file: write-protected */
        f = fopen(path, "rb");
        writable = false;
        readonly = true;
    }
    if (!f) {
        fprintf(stderr, "atari400: D%d: cannot open floppy '%s'\n", dr->unit, path);
        return false;
    }
    uint8_t h[ATR_HEADER];
    if (fread(h, 1, sizeof(h), f) != sizeof(h) || h[0] != 0x96 || h[1] != 0x02) {
        fprintf(stderr, "atari400: D%d: '%s' is not an ATR floppy image\n", dr->unit, path);
        fclose(f);
        return false;
    }
    uint32_t paragraphs = gemu_get_le16(h + 2) | (uint32_t)gemu_get_le16(h + 6) << 16;
    size_t declared_bytes = (size_t)paragraphs * 16u;
    uint16_t sector_size = gemu_get_le16(h + 4);
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long file_size = ftell(f);
    if (file_size < (long)ATR_HEADER || fseek(f, ATR_HEADER, SEEK_SET) != 0) { fclose(f); return false; }
    size_t bytes = (size_t)file_size - ATR_HEADER;
    if ((sector_size != 128 && sector_size != 256) || bytes < 3u * 128u ||
        (sector_size == 128 && bytes % 128u != 0) ||
        (sector_size == 256 && (bytes - 3u * 128u) % 256u != 0)) {
        fprintf(stderr, "atari400: D%d: unsupported ATR geometry in '%s'\n", dr->unit, path);
        fclose(f);
        return false;
    }
    if (bytes != declared_bytes)
        fprintf(stderr, "atari400: D%d: warning: ATR header declares %zu bytes, "
                        "using %zu-byte file payload\n", dr->unit, declared_bytes, bytes);
    uint8_t *data = malloc(bytes);
    if (!data || fread(data, 1, bytes, f) != bytes) {
        fprintf(stderr, "atari400: D%d: truncated ATR image '%s'\n", dr->unit, path);
        free(data);
        fclose(f);
        return false;
    }
    if (!writable) {
        fclose(f);
        f = NULL;
    }
    a400_drive_unload(dr);
    dr->data = data;
    dr->size = bytes;
    dr->sector_size = sector_size;
    dr->sectors = sector_size == 128 ? (uint32_t)(bytes / 128u) :
                  3u + (uint32_t)((bytes - 3u * 128u) / sector_size);
    dr->file = f;
    dr->readonly = readonly;
    dr->snapshot = snapshot;
    printf("atari400: D%d: floppy '%s' (%u sectors, %u-byte density%s)\n",
           dr->unit, path, dr->sectors, sector_size,
           readonly ? ", write-protected" : snapshot ? ", snapshot" : "");
    return true;
}

/* Sector `sec` (1-based): where it is in the payload and how long; false
 * for a sector the disk hasn't got. */
static bool drive_sector(const A400Drive *dr, uint32_t sec, size_t *off, size_t *len) {
    if (sec == 0 || sec > dr->sectors) return false;
    *len = sec <= 3 ? 128u : dr->sector_size;
    *off = sec <= 3 ? (size_t)(sec - 1u) * 128u : 3u * 128u + (size_t)(sec - 4u) * dr->sector_size;
    return *off + *len <= dr->size;
}

/* Payload bytes [off, off + len) to the image file, as the drive writes
 * them (nothing to do with snapshot=on: they stay in memory). */
static bool drive_write_back(A400Drive *dr, size_t off, size_t len) {
    if (!dr->file) return true;
    if (fseek(dr->file, (long)(ATR_HEADER + off), SEEK_SET) == 0 &&
        fwrite(dr->data + off, 1, len, dr->file) == len && fflush(dr->file) == 0)
        return true;
    fprintf(stderr, "atari400: D%d: writing to the image failed\n", dr->unit);
    return false;
}

/* ── The bays and media slots ───────────────────────────────────────────── */

static const char *floppy_name(const A400Drive *dr) {   /* its slot: floppy0 is D1: */
    static const char *const names[MOS_ATARI_MAX_DRIVES] = {
        "floppy0", "floppy1", "floppy2", "floppy3",
        "floppy4", "floppy5", "floppy6", "floppy7",
    };
    return names[dr->unit - 1];
}

GemuMediaResult a400_drive_change(void *ud, const char *arg, char *err, size_t err_len) {
    A400Drive *dr = ud;
    if (!dr->present) {
        snprintf(err, err_len, "no drive D%d: (device_add atari810,bus=d%d)", dr->unit, dr->unit);
        return GEMU_MEDIA_ERR;
    }
    if (!arg || !arg[0]) {
        snprintf(err, err_len, "missing floppy path");
        return GEMU_MEDIA_ERR;
    }
    /* (the monitor's change: no -drive options; a file that can't be
     * written is write-protected) */
    if (!a400_drive_load(dr, arg, false, false)) {
        snprintf(err, err_len, "failed to load '%s'", arg);
        return GEMU_MEDIA_ERR;
    }
    return GEMU_MEDIA_OK;
}

static GemuMediaResult drive_eject(void *ud, char *err, size_t err_len) {
    (void)err; (void)err_len;
    a400_drive_unload(ud);
    return GEMU_MEDIA_OK;
}

void a400_drive_status(void *ud, char *buf, size_t buf_len) {
    const A400Drive *dr = ud;
    if (!dr->present)
        snprintf(buf, buf_len, "D%d: no drive", dr->unit);
    else if (!dr->data)
        snprintf(buf, buf_len, "D%d: no disk", dr->unit);
    else
        snprintf(buf, buf_len, "D%d: %u sectors, %u bytes/sector%s", dr->unit,
                 dr->sectors, dr->sector_size,
                 dr->readonly ? ", write-protected" : dr->snapshot ? ", snapshot" : "");
}

/* A drive bay (d1-d8): an 810 plugged in (driver "atari810") or out
 * (NULL: its disk goes with it).  The OS sees it the next time it asks. */
static bool bay_plug(void *ud, int arg, const char *driver, char *err, size_t err_len) {
    (void)err; (void)err_len;
    A400Sio *sio = ud;
    A400Drive *dr = &sio->drive[arg];
    if (!driver) {
        a400_drive_unload(dr);
        GemuMediaDevice *slot = gemu_monitor_find_media(dr->monitor, floppy_name(dr));
        if (slot) slot->file[0] = '\0';
    }
    dr->present = driver != NULL;
    return true;
}

void a400_sio_register(A400Sio *sio, GemuMonitor *mon, const char *const paths[MOS_ATARI_MAX_DRIVES]) {
    /* (Blocks > Add drive...; the menus leave out an empty bay's slot) */
    static const char *const bay_names[MOS_ATARI_MAX_DRIVES] = {
        "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8",
    };
    static const char *const bay_labels[MOS_ATARI_MAX_DRIVES] = {
        "D1:", "D2:", "D3:", "D4:", "D5:", "D6:", "D7:", "D8:",
    };
    static const char *const bay_devs[] = { "atari810", NULL };
    for (int u = 0; u < MOS_ATARI_MAX_DRIVES; u++) {
        A400Drive *dr = &sio->drive[u];
        dr->monitor = mon;
        GemuInputPort bay = {
            .name = bay_names[u], .label = bay_labels[u], .drivers = bay_devs,
            .ud = sio, .arg = u, .plug = bay_plug,
            .storage = true, .media = floppy_name(dr),
        };
        snprintf(bay.driver, sizeof bay.driver, "%s", dr->present ? "atari810" : "");
        gemu_monitor_register_input_port(mon, &bay);
        GemuMediaDevice floppy_dev = {
            .name = floppy_name(dr), .kind = "atari810", .ud = dr,
            .change = a400_drive_change, .eject = drive_eject,
            .status = a400_drive_status,
        };
        if (dr->data && paths[u])
            snprintf(floppy_dev.file, sizeof(floppy_dev.file), "%s", paths[u]);
        gemu_monitor_register_media(mon, &floppy_dev);
    }
}

/* ── The trap on the OS's SIO vector ─────────────────────────────────────────
 * The request in the OS's device control block, done on the drive's disk,
 * the status back - without pretending a bare Atari 400 contains the
 * drives' electronics.  Disk device $31, units 1-8 (D1: to D8:; an 810's
 * switches only go to 4 - D5: to D8: are third-party drives' numbers, which
 * MyDOS and SpartaDOS use and Atari DOS doesn't).  Commands as the 810's:
 * read 'R', write 'W' / put 'P', status 'S' and format '!'.  Statuses as
 * the OS's: $01 done, $8A timeout (no such drive, or no disk in it), $8B
 * NAK (a command it hasn't), $90 device error (no such sector,
 * write-protected).  An empty drive doesn't answer, as a switched-off one:
 * the OS gives up booting from it and starts the cartridge, BASIC or Memo
 * Pad (a real 810 with its door open answers, and the OS tries to boot
 * forever). */

#define SIO_VECTOR  0xE459u   /* the OS's SIOV: JSR here to do a request */
/* The device control block (DCB) */
#define DDEVIC      0x0300u   /* device: $31 disk */
#define DUNIT       0x0301u
#define DCOMND      0x0302u
#define DSTATS      0x0303u   /* the status, back */
#define DBUFLO      0x0304u   /* the buffer, a word */
#define DBYTLO      0x0308u   /* its length, a word */
#define DAUX1       0x030Au   /* the sector, a word */

#define SIO_DISK    0x31u
#define SIO_DONE    0x01u
#define SIO_TIMEOUT 0x8Au
#define SIO_NAK     0x8Bu
#define SIO_DEVERR  0x90u

#define SIO_TRAP_CYCLES 200u  /* keep the trap from being free */

static uint16_t rd16(const A400SioBus *b, uint16_t addr) {
    return (uint16_t)(b->read(addr, b->ud) | (uint16_t)b->read((uint16_t)(addr + 1u), b->ud) << 8);
}

/* Return from the OS's SIO call with status: DSTATS, Y and N/Z as the OS's
 * routine leaves them, then an RTS. */
static void sio_return(Mos6502 *cpu, const A400SioBus *b, uint8_t status) {
    b->write(DSTATS, status, b->ud);
    cpu->Y = status;
    cpu->P = (uint8_t)((cpu->P & ~(MOS6502_P_N | MOS6502_P_Z)) |
                       (status & MOS6502_P_N) | (status == 0 ? MOS6502_P_Z : 0));
    cpu->SP++;
    uint8_t lo = b->read((uint16_t)(0x0100u | cpu->SP), b->ud);
    cpu->SP++;
    uint8_t hi = b->read((uint16_t)(0x0100u | cpu->SP), b->ud);
    cpu->PC = (uint16_t)((((uint16_t)hi << 8) | lo) + 1u);
    cpu->cycle_count += SIO_TRAP_CYCLES;
    cpu->insn_count++;
}

bool a400_sio_trap(A400Sio *sio, Mos6502 *cpu, const A400SioBus *b) {
    if (cpu->PC != SIO_VECTOR || !a400_sio_any_drive(sio)) return false;

    uint8_t device = b->read(DDEVIC, b->ud), unit = b->read(DUNIT, b->ud);
    uint8_t command = b->read(DCOMND, b->ud);
    uint16_t buffer = rd16(b, DBUFLO), count = rd16(b, DBYTLO), aux = rd16(b, DAUX1);
    uint8_t status = SIO_DONE;

    if (device != SIO_DISK || unit < 1 || unit > MOS_ATARI_MAX_DRIVES ||
        !sio->drive[unit - 1].present || !sio->drive[unit - 1].data) {
        sio_return(cpu, b, SIO_TIMEOUT);   /* nothing answers */
        return true;
    }
    A400Drive *dr = &sio->drive[unit - 1];
    size_t off, len;
    bool fits = (uint32_t)buffer + count <= b->ram_top;

    switch (command) {
    case 'R':                              /* read sector */
        if (!drive_sector(dr, aux, &off, &len) || count < len || !fits) {
            status = SIO_DEVERR;
            break;
        }
        for (size_t i = 0; i < len; i++)
            b->write((uint16_t)(buffer + i), dr->data[off + i], b->ud);
        break;
    case 'W':                              /* write sector, verified */
    case 'P':                              /* put sector */
        if (dr->readonly || !drive_sector(dr, aux, &off, &len) || count < len || !fits) {
            status = SIO_DEVERR;
            break;
        }
        for (size_t i = 0; i < len; i++)
            dr->data[off + i] = b->read((uint16_t)(buffer + i), b->ud);
        if (!drive_write_back(dr, off, len)) status = SIO_DEVERR;
        break;
    case 'S':                              /* drive status */
        if (count < 4 || !fits) {
            status = SIO_DEVERR;
            break;
        }
        /* command status (motor on; write-protected), the controller's
         * (inverted: no error), the format timeout, and an unused byte */
        b->write(buffer + 0u, (uint8_t)(0x10 | (dr->readonly ? 0x08 : 0)), b->ud);
        b->write(buffer + 1u, 0xFF, b->ud);
        b->write(buffer + 2u, dr->sector_size == 256 ? 0xA0 : 0xE0, b->ud);
        b->write(buffer + 3u, 0x00, b->ud);
        break;
    case '!':                              /* format: blank every sector */
        if (dr->readonly || count < 128 || !fits) {
            status = SIO_DEVERR;
            break;
        }
        memset(dr->data, 0, dr->size);
        if (!drive_write_back(dr, 0, dr->size)) status = SIO_DEVERR;
        for (unsigned i = 0; i < 128; i++)  /* the bad sector list: none ($FFFF) */
            b->write((uint16_t)(buffer + i), 0xFF, b->ud);
        break;
    default:
        status = SIO_NAK;                  /* command not implemented */
        break;
    }
    sio_return(cpu, b, status);
    return true;
}
