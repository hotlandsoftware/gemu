#pragma once
/*
 * A SCSI target - a direct-access disk (512-byte blocks) or a CD-ROM
 * (2048-byte blocks, read only, removable) - backed by a GemuDrive, for a
 * host adapter to put on its bus.  One logical unit, LUN 0; the others
 * answer INQUIRY as "no device" and fail everything else.
 *
 * Commands complete synchronously: scsi_target_command() decodes a CDB and
 * says how much data the command moves and in which direction; the adapter
 * then moves it with scsi_target_data_in() / scsi_target_data_out() in
 * pieces of any size, and reads scsi_target_status() when the data phase is
 * over (or at once, for a command without one).  The target never
 * disconnects, so an adapter needs no reselection for it.
 *
 * Commands: TEST UNIT READY, REQUEST SENSE, INQUIRY (and VPD pages 00h, 80h,
 * 83h), MODE SENSE(6/10) (pages 01h, 08h, 0Ah; CD-ROM 2Ah), MODE
 * SELECT(6/10) (data accepted and ignored), READ CAPACITY(10/16), READ and
 * WRITE (6/10/12/16), WRITE AND VERIFY(10), VERIFY(10/16), SEEK(10), START
 * STOP UNIT, PREVENT ALLOW MEDIUM REMOVAL, SYNCHRONIZE CACHE(10),
 * RESERVE/RELEASE(6), REPORT LUNS; CD-ROM: READ TOC (formats 0 and 1).
 * Anything else is CHECK CONDITION, ILLEGAL REQUEST / INVALID COMMAND
 * OPERATION CODE.  A CD-ROM without a medium reports NOT READY / MEDIUM NOT
 * PRESENT to the medium commands.
 *
 * ScsiTarget is plain data apart from `drive`: snapshot it as bytes and
 * point `drive` back afterwards.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

struct GemuDrive;

enum { SCSI_DIR_NONE = 0, SCSI_DIR_IN = 1, SCSI_DIR_OUT = 2 };

/* Status bytes */
#define SCSI_STATUS_GOOD            0x00
#define SCSI_STATUS_CHECK_CONDITION 0x02

typedef struct ScsiTarget {
    struct GemuDrive *drive;    /* HOST POINTER; NULL: no device at this ID */
    bool     cdrom;             /* CD-ROM, not a disk */
    bool     debug;             /* log commands to stderr */
    uint8_t  id;                /* for the log */

    /* The command in progress (or just finished) */
    uint8_t  opcode;
    uint8_t  dir;               /* SCSI_DIR_* */
    uint8_t  status;
    bool     media;             /* data is the drive's bytes at `offset` */
    bool     discard;           /* data out is accepted and dropped */
    uint32_t len, pos;          /* bytes the data phase moves, moved so far */
    uint64_t offset;
    uint8_t  buf[256];          /* a non-media command's data */

    /* Sense data of the last CHECK CONDITION, for REQUEST SENSE */
    uint8_t  sense_key, asc, ascq;
} ScsiTarget;

void scsi_target_init(ScsiTarget *t, struct GemuDrive *drive, bool cdrom, uint8_t id);
/* A SCSI bus reset or BUS DEVICE RESET: abandons the command, clears sense. */
void scsi_target_reset(ScsiTarget *t);
bool scsi_target_present(const ScsiTarget *t);

/* Start a command: returns SCSI_DIR_* and sets *len to the bytes its data
 * phase moves (0 for none, when the status is final already). */
unsigned scsi_target_command(ScsiTarget *t, unsigned lun, const uint8_t *cdb,
                             unsigned cdb_len, uint32_t *len);
/* Move up to n bytes of the data phase; how many were moved. */
uint32_t scsi_target_data_in(ScsiTarget *t, uint8_t *buf, uint32_t n);
uint32_t scsi_target_data_out(ScsiTarget *t, const uint8_t *buf, uint32_t n);
/* Bytes of the data phase still to move. */
uint32_t scsi_target_remaining(const ScsiTarget *t);
uint8_t  scsi_target_status(const ScsiTarget *t);
