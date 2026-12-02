/* A SCSI disk / CD-ROM target on a GemuDrive: see scsi_target.h. */
#include "storage/scsi_target.h"
#include "gemu/drive.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* Sense keys and additional sense codes */
#define KEY_NOT_READY        0x02
#define KEY_MEDIUM_ERROR     0x03
#define KEY_ILLEGAL_REQUEST  0x05
#define KEY_DATA_PROTECT     0x07
#define ASC_INVALID_OPCODE   0x20
#define ASC_LBA_OUT_OF_RANGE 0x21
#define ASC_INVALID_FIELD    0x24
#define ASC_LUN_NOT_SUPPORTED 0x25
#define ASC_WRITE_PROTECTED  0x27
#define ASC_MEDIUM_NOT_PRESENT 0x3A
#define ASC_READ_ERROR       0x11

static unsigned block_size(const ScsiTarget *t) { return t->cdrom ? 2048u : 512u; }

static bool has_medium(const ScsiTarget *t) {
    return t->drive && gemu_drive_inserted(t->drive) && gemu_drive_size(t->drive) > 0;
}

static uint64_t blocks(const ScsiTarget *t) {
    return has_medium(t) ? gemu_drive_size(t->drive) / block_size(t) : 0;
}

void scsi_target_init(ScsiTarget *t, struct GemuDrive *drive, bool cdrom, uint8_t id) {
    memset(t, 0, sizeof(*t));
    t->drive = drive;
    t->cdrom = cdrom;
    t->id = id;
}

void scsi_target_reset(ScsiTarget *t) {
    t->dir = SCSI_DIR_NONE;
    t->len = t->pos = 0;
    t->media = t->discard = false;
    t->status = SCSI_STATUS_GOOD;
    t->sense_key = t->asc = t->ascq = 0;
}

bool scsi_target_present(const ScsiTarget *t) {
    return t->drive != NULL;
}

static void check(ScsiTarget *t, uint8_t key, uint8_t asc) {
    t->status = SCSI_STATUS_CHECK_CONDITION;
    t->sense_key = key;
    t->asc = asc;
    t->ascq = 0;
    t->dir = SCSI_DIR_NONE;
    t->len = 0;
}

/* Reply with `n` bytes of buf, cut to the allocation length. */
static void reply(ScsiTarget *t, uint32_t n, uint32_t alloc) {
    t->dir = SCSI_DIR_IN;
    t->len = n < alloc ? n : alloc;
}

static void be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static uint32_t get_be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t get_be64(const uint8_t *p) {
    return ((uint64_t)get_be32(p) << 32) | get_be32(p + 4);
}

static void inquiry(ScsiTarget *t, const uint8_t *cdb, unsigned lun) {
    uint32_t alloc = get_be16(cdb + 3);
    uint8_t *r = t->buf;
    memset(r, 0, sizeof(t->buf));
    if (cdb[1] & 1) {                           /* EVPD */
        if (lun) { check(t, KEY_ILLEGAL_REQUEST, ASC_LUN_NOT_SUPPORTED); return; }
        r[0] = t->cdrom ? 0x05 : 0x00;
        r[1] = cdb[2];
        switch (cdb[2]) {
        case 0x00:                              /* supported pages */
            r[3] = 3; r[4] = 0x00; r[5] = 0x80; r[6] = 0x83;
            reply(t, 7, alloc);
            return;
        case 0x80: {                            /* unit serial number */
            char sn[16];
            snprintf(sn, sizeof sn, "GEMU%04u", t->id);
            r[3] = (uint8_t)strlen(sn);
            memcpy(r + 4, sn, strlen(sn));
            reply(t, 4 + (uint32_t)strlen(sn), alloc);
            return;
        }
        case 0x83: {                            /* device identification: T10 vendor ID */
            char id[40];
            int n = snprintf(id, sizeof id, "GEMU    %s%u", t->cdrom ? "CDROM" : "DISK", t->id);
            r[4] = 0x02;                        /* ASCII */
            r[5] = 0x01;                        /* T10 vendor ID, LUN association */
            r[7] = (uint8_t)n;
            memcpy(r + 8, id, (size_t)n);
            r[3] = (uint8_t)(4 + n);
            reply(t, 8 + (uint32_t)n, alloc);
            return;
        }
        default:
            check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_FIELD);
            return;
        }
    }
    if (cdb[2]) { check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_FIELD); return; }
    if (lun) {
        r[0] = 0x7F;                            /* no device at this LUN */
    } else {
        r[0] = t->cdrom ? 0x05 : 0x00;
        r[1] = t->cdrom ? 0x80 : 0x00;          /* RMB */
    }
    r[2] = 0x02;                                /* SCSI-2 */
    r[3] = 0x02;                                /* response data format */
    r[4] = 31;                                  /* additional length */
    memcpy(r + 8, "GEMU    ", 8);
    memcpy(r + 16, t->cdrom ? "CD-ROM          " : "HARDDISK        ", 16);
    memcpy(r + 32, "1.0 ", 4);
    reply(t, 36, cdb[0] == 0x12 ? alloc : 36);
}

/* MODE SENSE pages; returns the bytes written at p, 0 for an unknown page. */
static uint32_t mode_page(const ScsiTarget *t, unsigned page, uint8_t *p) {
    switch (page) {
    case 0x01:                                  /* read-write error recovery */
        p[0] = 0x01; p[1] = 0x0A;
        memset(p + 2, 0, 10);
        return 12;
    case 0x08:                                  /* caching: write cache off */
        if (t->cdrom) return 0;
        p[0] = 0x08; p[1] = 0x12;
        memset(p + 2, 0, 18);
        return 20;
    case 0x0A:                                  /* control mode */
        p[0] = 0x0A; p[1] = 0x0A;
        memset(p + 2, 0, 10);
        return 12;
    case 0x2A:                                  /* CD capabilities */
        if (!t->cdrom) return 0;
        memset(p, 0, 22);
        p[0] = 0x2A; p[1] = 0x14;
        p[2] = 0x01;                            /* reads CD-R */
        p[4] = 0x01;                            /* audio play */
        p[6] = 0x29;                            /* lock, eject, tray loading */
        be16(p + 8, 706);                       /* max speed, kB/s (4x) */
        be16(p + 10, 256);                      /* volume levels */
        be16(p + 12, 64);                       /* buffer, kB */
        be16(p + 14, 706);                      /* current speed */
        return 22;
    default:
        return 0;
    }
}

static void mode_sense(ScsiTarget *t, const uint8_t *cdb) {
    bool ten = cdb[0] == 0x5A;
    unsigned page = cdb[2] & 0x3F, pc = cdb[2] >> 6;
    uint32_t alloc = ten ? get_be16(cdb + 7) : cdb[4];
    bool dbd = (cdb[1] & 0x08) != 0;
    uint8_t *r = t->buf;
    memset(r, 0, sizeof(t->buf));
    if (pc == 3) { check(t, KEY_ILLEGAL_REQUEST, 0x39); return; } /* saving unsupported */
    uint32_t hdr = ten ? 8 : 4, n = hdr;
    uint8_t dev_spec = t->drive && gemu_drive_readonly(t->drive) ? 0x80 : 0x00;
    if (!dbd && !t->cdrom) {                    /* one block descriptor */
        uint8_t *b = r + n;
        uint64_t nb = blocks(t);
        be32(b, nb > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)nb);
        be32(b + 4, block_size(t));             /* density 0, block length */
        n += 8;
    }
    uint32_t bd_len = n - hdr;
    if (page == 0x3F) {
        static const uint8_t all[] = { 0x01, 0x08, 0x0A, 0x2A };
        for (unsigned i = 0; i < sizeof all; i++)
            n += mode_page(t, all[i], r + n);
    } else {
        uint32_t k = mode_page(t, page, r + n);
        if (!k) { check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_FIELD); return; }
        n += k;
    }
    if (pc == 1)                                /* changeable values: none */
        memset(r + hdr + bd_len + 2, 0, n - hdr - bd_len > 2 ? n - hdr - bd_len - 2 : 0);
    if (ten) {
        be16(r, n - 2);
        r[2] = t->cdrom ? 0x00 : 0x00;          /* medium type */
        r[3] = dev_spec;
        be16(r + 6, bd_len);
    } else {
        r[0] = (uint8_t)(n - 1);
        r[2] = dev_spec;
        r[3] = (uint8_t)bd_len;
    }
    reply(t, n, alloc);
}

/* READ TOC: one data track and the lead-out, LBA or MSF. */
static void read_toc(ScsiTarget *t, const uint8_t *cdb) {
    bool msf = (cdb[1] & 2) != 0;
    unsigned format = cdb[2] & 0x0F;
    if (!format && (cdb[9] & 0xC0)) format = cdb[9] >> 6;   /* old-style format */
    uint32_t alloc = get_be16(cdb + 7);
    uint8_t *r = t->buf;
    memset(r, 0, sizeof(t->buf));
    uint64_t nb = blocks(t);
    uint32_t leadout = nb > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)nb;
    if (format == 0) {
        unsigned start = cdb[6];
        if (start > 1 && start != 0xAA) { check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_FIELD); return; }
        uint32_t n = 4;
        const struct { uint8_t track; uint32_t lba; } e[2] = { { 1, 0 }, { 0xAA, leadout } };
        for (unsigned i = 0; i < 2; i++) {
            if (start == 0xAA && e[i].track != 0xAA) continue;
            uint8_t *d = r + n;
            d[1] = 0x14;                        /* ADR 1, data track */
            d[2] = e[i].track;
            if (msf) {
                uint32_t f = e[i].lba + 150;
                d[5] = (uint8_t)(f / (60 * 75)); d[6] = (uint8_t)(f / 75 % 60); d[7] = (uint8_t)(f % 75);
            } else {
                be32(d + 4, e[i].lba);
            }
            n += 8;
        }
        be16(r, n - 2);
        r[2] = 1; r[3] = 1;
        reply(t, n, alloc);
    } else if (format == 1) {                   /* session info: one session */
        be16(r, 10);
        r[2] = 1; r[3] = 1;
        r[5] = 0x14; r[6] = 1;
        if (msf) r[11] = 0, r[10] = 2;          /* 00:02:00 */
        reply(t, 12, alloc);
    } else {
        check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_FIELD);
    }
}

/* A READ/WRITE/VERIFY: lba and count in blocks. */
static void media_xfer(ScsiTarget *t, uint64_t lba, uint64_t count, bool write, bool data) {
    if (!has_medium(t)) { check(t, KEY_NOT_READY, ASC_MEDIUM_NOT_PRESENT); return; }
    if (lba > blocks(t) || count > blocks(t) - lba) {
        check(t, KEY_ILLEGAL_REQUEST, ASC_LBA_OUT_OF_RANGE);
        return;
    }
    if (write && (t->cdrom || gemu_drive_readonly(t->drive))) {
        check(t, KEY_DATA_PROTECT, ASC_WRITE_PROTECTED);
        return;
    }
    uint64_t bytes = count * block_size(t);
    if (!data || !bytes) return;
    if (bytes > 0xFFFFFFFFu) { check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_FIELD); return; }
    t->media = true;
    t->offset = lba * block_size(t);
    t->dir = write ? SCSI_DIR_OUT : SCSI_DIR_IN;
    t->len = (uint32_t)bytes;
}

static const char *op_name(uint8_t op) {
    switch (op) {
    case 0x00: return "TEST UNIT READY";
    case 0x03: return "REQUEST SENSE";
    case 0x08: return "READ(6)";
    case 0x0A: return "WRITE(6)";
    case 0x12: return "INQUIRY";
    case 0x15: return "MODE SELECT(6)";
    case 0x1A: return "MODE SENSE(6)";
    case 0x1B: return "START STOP UNIT";
    case 0x1E: return "PREVENT ALLOW";
    case 0x25: return "READ CAPACITY(10)";
    case 0x28: return "READ(10)";
    case 0x2A: return "WRITE(10)";
    case 0x2F: return "VERIFY(10)";
    case 0x35: return "SYNCHRONIZE CACHE";
    case 0x43: return "READ TOC";
    case 0x55: return "MODE SELECT(10)";
    case 0x5A: return "MODE SENSE(10)";
    case 0xA0: return "REPORT LUNS";
    case 0xA8: return "READ(12)";
    case 0xAA: return "WRITE(12)";
    default:   return "?";
    }
}

unsigned scsi_target_command(ScsiTarget *t, unsigned lun, const uint8_t *cdb,
                             unsigned cdb_len, uint32_t *len) {
    uint8_t op = cdb_len ? cdb[0] : 0xFF;
    t->opcode = op;
    t->dir = SCSI_DIR_NONE;
    t->len = t->pos = 0;
    t->media = t->discard = false;
    t->status = SCSI_STATUS_GOOD;
    uint8_t *r = t->buf;

    /* Every command but REQUEST SENSE replaces the sense data. */
    if (op != 0x03) t->sense_key = t->asc = t->ascq = 0;

    if (lun && op != 0x12 && op != 0x03 && op != 0xA0) {
        check(t, KEY_ILLEGAL_REQUEST, ASC_LUN_NOT_SUPPORTED);
        goto out;
    }

    switch (op) {
    case 0x00:                                  /* TEST UNIT READY */
    case 0x1B:                                  /* START STOP UNIT */
        if (t->cdrom && !has_medium(t) && op == 0x00)
            check(t, KEY_NOT_READY, ASC_MEDIUM_NOT_PRESENT);
        break;
    case 0x1E:                                  /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x35:                                  /* SYNCHRONIZE CACHE(10) */
    case 0x16: case 0x17:                       /* RESERVE / RELEASE(6) */
    case 0x2B:                                  /* SEEK(10) */
        break;
    case 0x03: {                                /* REQUEST SENSE */
        memset(r, 0, 18);
        r[0] = 0x70;
        r[2] = lun ? KEY_ILLEGAL_REQUEST : t->sense_key;
        r[7] = 10;
        r[12] = lun ? ASC_LUN_NOT_SUPPORTED : t->asc;
        r[13] = lun ? 0 : t->ascq;
        t->sense_key = t->asc = t->ascq = 0;
        reply(t, 18, cdb[4]);
        break;
    }
    case 0x12:                                  /* INQUIRY */
        inquiry(t, cdb, lun);
        break;
    case 0x1A: case 0x5A:                       /* MODE SENSE(6/10) */
        mode_sense(t, cdb);
        break;
    case 0x15: case 0x55: {                     /* MODE SELECT(6/10) */
        uint32_t n = op == 0x15 ? cdb[4] : get_be16(cdb + 7);
        if (n) { t->dir = SCSI_DIR_OUT; t->len = n; t->discard = true; }
        break;
    }
    case 0x25: {                                /* READ CAPACITY(10) */
        if (!has_medium(t)) { check(t, KEY_NOT_READY, ASC_MEDIUM_NOT_PRESENT); break; }
        uint64_t last = blocks(t) - 1;
        be32(r, last > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)last);
        be32(r + 4, block_size(t));
        reply(t, 8, 8);
        break;
    }
    case 0x9E: {                                /* SERVICE ACTION IN(16) */
        if ((cdb[1] & 0x1F) != 0x10) { check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_OPCODE); break; }
        if (!has_medium(t)) { check(t, KEY_NOT_READY, ASC_MEDIUM_NOT_PRESENT); break; }
        memset(r, 0, 32);
        uint64_t last = blocks(t) - 1;
        be32(r, (uint32_t)(last >> 32)); be32(r + 4, (uint32_t)last);
        be32(r + 8, block_size(t));
        reply(t, 32, get_be32(cdb + 10));
        break;
    }
    case 0x08: case 0x0A: {                     /* READ / WRITE(6) */
        uint64_t lba = ((uint64_t)(cdb[1] & 0x1F) << 16) | get_be16(cdb + 2);
        media_xfer(t, lba, cdb[4] ? cdb[4] : 256, op == 0x0A, true);
        break;
    }
    case 0x28: case 0x2A: case 0x2E:            /* READ / WRITE / WRITE AND VERIFY(10) */
        media_xfer(t, get_be32(cdb + 2), get_be16(cdb + 7), op != 0x28, true);
        break;
    case 0xA8: case 0xAA:                       /* READ / WRITE(12) */
        media_xfer(t, get_be32(cdb + 2), get_be32(cdb + 6), op == 0xAA, true);
        break;
    case 0x88: case 0x8A:                       /* READ / WRITE(16) */
        media_xfer(t, get_be64(cdb + 2), get_be32(cdb + 10), op == 0x8A, true);
        break;
    case 0x2F:                                  /* VERIFY(10): BYTCHK data is compared, unchecked */
        media_xfer(t, get_be32(cdb + 2), get_be16(cdb + 7), false, false);
        if (t->status == SCSI_STATUS_GOOD && (cdb[1] & 2) && get_be16(cdb + 7)) {
            t->dir = SCSI_DIR_OUT;
            t->len = get_be16(cdb + 7) * block_size(t);
            t->discard = true;
        }
        break;
    case 0x8F:                                  /* VERIFY(16) */
        media_xfer(t, get_be64(cdb + 2), get_be32(cdb + 10), false, false);
        break;
    case 0x43:                                  /* READ TOC */
        if (!t->cdrom) { check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_OPCODE); break; }
        if (!has_medium(t)) { check(t, KEY_NOT_READY, ASC_MEDIUM_NOT_PRESENT); break; }
        read_toc(t, cdb);
        break;
    case 0xA0:                                  /* REPORT LUNS: LUN 0 */
        memset(r, 0, 16);
        be32(r, 8);
        reply(t, 16, get_be32(cdb + 6));
        break;
    default:
        check(t, KEY_ILLEGAL_REQUEST, ASC_INVALID_OPCODE);
        break;
    }
out:
    if (t->debug)
        fprintf(stderr, "scsi%u: lun %u %02X %s -> %s %u bytes, status %02X sense %X/%02X\n",
                t->id, lun, op, op_name(op),
                t->dir == SCSI_DIR_IN ? "in" : t->dir == SCSI_DIR_OUT ? "out" : "no data",
                t->len, t->status, t->sense_key, t->asc);
    *len = t->len;
    return t->dir;
}

uint32_t scsi_target_remaining(const ScsiTarget *t) {
    return t->len - t->pos;
}

uint8_t scsi_target_status(const ScsiTarget *t) {
    return t->status;
}

uint32_t scsi_target_data_in(ScsiTarget *t, uint8_t *buf, uint32_t n) {
    if (t->dir != SCSI_DIR_IN) return 0;
    if (n > t->len - t->pos) n = t->len - t->pos;
    if (!n) return 0;
    if (t->media) {
        if (!gemu_drive_read(t->drive, t->offset + t->pos, buf, n)) {
            memset(buf, 0, n);
            check(t, KEY_MEDIUM_ERROR, ASC_READ_ERROR);
            t->dir = SCSI_DIR_IN;               /* the phase still ends normally */
            t->len = t->pos + n;
        }
    } else {
        memcpy(buf, t->buf + t->pos, n);
    }
    t->pos += n;
    return n;
}

uint32_t scsi_target_data_out(ScsiTarget *t, const uint8_t *buf, uint32_t n) {
    if (t->dir != SCSI_DIR_OUT) return 0;
    if (n > t->len - t->pos) n = t->len - t->pos;
    if (!n) return 0;
    if (t->media && !gemu_drive_write(t->drive, t->offset + t->pos, buf, n)) {
        t->status = SCSI_STATUS_CHECK_CONDITION;
        t->sense_key = KEY_MEDIUM_ERROR;
        t->asc = 0x0C;                          /* write error */
    }
    t->pos += n;
    return n;
}
