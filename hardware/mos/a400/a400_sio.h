#pragma once
#include "mos6502.h"
#include "mos6502cfg.h"
#include "gemu/monitor.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * The Atari 400/800's SIO bus and the Atari 810s on it (D1: to D8:),
 * emulated at a high level: a trap on the OS's SIO vector ($E459) does the
 * request in the OS's device control block on the drive's disk (an ATR
 * image) and returns to the caller with the status, as the OS's SIO routine
 * would.  POKEY's serial port isn't involved (pokey.c answers SEROUT on
 * its own as if nothing were attached).
 *
 * The machine owns an A400Sio, registers its bays and media slots with the
 * monitor (a400_sio_register()), and calls a400_sio_trap() before each
 * instruction; that is all it knows of the drives.
 */

/* An Atari 810: its disk, an ATR image held in memory.  Sector writes go to
 * the image's file as they happen - not with snapshot=on, nor to a
 * write-protected disk, which refuses them as the drive does. */
typedef struct {
    int       unit;           /* 1-8: D1: to D8: */
    bool      present;        /* an 810 in this bay (-device atari810, device_add) */
    uint8_t  *data;           /* ATR payload (the 16-byte header stripped); NULL: no disk */
    size_t    size;
    uint16_t  sector_size;    /* 128, or 256 (double density) */
    uint32_t  sectors;
    FILE     *file;           /* the image, to write sectors back to; NULL: they aren't */
    bool      readonly;       /* write-protected: readonly=on, or a file that can't be written */
    bool      snapshot;       /* snapshot=on: writes stay in memory */
    GemuMonitor *monitor;     /* its media slot's (a400_sio_register()) */
} A400Drive;

typedef struct {
    A400Drive drive[MOS_ATARI_MAX_DRIVES];   /* the bays D1: to D8: */
} A400Sio;

/* How the trap reaches the machine's memory (no watchpoints: these aren't
 * the CPU's accesses), and the top of RAM buffers must fit under. */
typedef struct {
    uint8_t (*read)(uint16_t addr, void *ud);
    void    (*write)(uint16_t addr, uint8_t v, void *ud);
    void     *ud;
    uint32_t  ram_top;
} A400SioBus;

/* The bays numbered, the first n_drives with an 810 in them. */
void a400_sio_init(A400Sio *sio, int n_drives);
void a400_sio_free(A400Sio *sio);
bool a400_sio_any_drive(const A400Sio *sio);

/* Put the image at path in the drive.  readonly and snapshot: the -drive
 * options; a file that can't be opened for writing write-protects the disk
 * too. */
bool a400_drive_load(A400Drive *dr, const char *path, bool readonly, bool snapshot);
void a400_drive_unload(A400Drive *dr);

/* The bays d1-d8 (device_add atari810,bus=d5) and their media slots
 * floppy0-floppy7, by -drive's names; paths[u]: the disk given at start
 * for D(u+1):, or NULL. */
void a400_sio_register(A400Sio *sio, GemuMonitor *mon, const char *const paths[MOS_ATARI_MAX_DRIVES]);
/* The media slot's change (the monitor's "change floppyN path"). */
GemuMediaResult a400_drive_change(void *drive, const char *path, char *err, size_t err_len);
/* "D1: 720 sectors, 128 bytes/sector", "D2: no disk", "D3: no drive". */
void a400_drive_status(void *drive, char *buf, size_t len);

/* With the CPU at the OS's SIO vector and a drive on the bus: does the
 * request and returns from the OS's SIO call (status in DSTATS, Y and the
 * flags); true.  Otherwise false, nothing done. */
bool a400_sio_trap(A400Sio *sio, Mos6502 *cpu, const A400SioBus *bus);
