/* LSI53C895A + SCSI target: SCRIPTS programs, as a driver writes them,
 * run against a disk and a CD-ROM image. */
#include "storage/lsi53c895a.h"
#include "storage/scsi_target.h"
#include "gemu/drive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); } } while (0)

/* Host memory: 1 MiB at address 0 */
#define MEM_SIZE 0x100000u
static uint8_t mem[MEM_SIZE];
static bool irq_level;
static unsigned irq_edges;

static bool dma_read(void *o, uint64_t a, void *b, uint32_t n) {
    (void)o;
    if (a + n > MEM_SIZE) return false;
    memcpy(b, mem + a, n);
    return true;
}
static bool dma_write(void *o, uint64_t a, const void *b, uint32_t n) {
    (void)o;
    if (a + n > MEM_SIZE) return false;
    memcpy(mem + a, b, n);
    return true;
}
static void irq(void *o, bool level) {
    (void)o;
    if (level && !irq_level) irq_edges++;
    irq_level = level;
}

#define MMIO 0x10000000u
#define RAM  0x10002000u

static Lsi53c895a lsi;
static ScsiTarget disk, cd;

static uint8_t rd8(unsigned r) {
    uint64_t v = 0;
    lsi53c895a_mem_access(&lsi, false, MMIO + r, 1, &v);
    return (uint8_t)v;
}
static uint32_t rd32(unsigned r) {
    uint64_t v = 0;
    lsi53c895a_mem_access(&lsi, false, MMIO + r, 4, &v);
    return (uint32_t)v;
}
static void wr8(unsigned r, uint8_t v) {
    uint64_t x = v;
    lsi53c895a_mem_access(&lsi, true, MMIO + r, 1, &x);
}
static void wr32(unsigned r, uint32_t v) {
    uint64_t x = v;
    lsi53c895a_mem_access(&lsi, true, MMIO + r, 4, &x);
}
static void put32(uint32_t a, uint32_t v) { memcpy(mem + a, &v, 4); }

/* SCRIPTS assembler */
static uint32_t pc;
static void emit(uint32_t insn, uint32_t addr) { put32(pc, insn); put32(pc + 4, addr); pc += 8; }
#define P_DO 0
#define P_DI 1
#define P_CMD 2
#define P_ST 3
#define P_MO 6
#define P_MI 7
static void move(unsigned phase, uint32_t n, uint32_t addr) { emit(0x08000000u | phase << 24 | n, addr); }
static void select_atn(unsigned id, uint32_t alt) { emit(0x41000000u | id << 16 | 8u, alt); }
static void jump_if(unsigned phase, uint32_t addr) { emit(0x800A0000u | phase << 24, addr); }
static void jump(uint32_t addr) { emit(0x80080000u, addr); }
static void interrupt(uint32_t code) { emit(0x98080000u, code); }
static void clear_ack(void) { emit(0x60000040u, 0); }
static void wait_disconnect(void) { emit(0x48000000u, 0); }

/* Buffers */
#define SCRIPT  0x1000u
#define MSGOUT  0x3000u
#define CDB     0x3010u
#define STATUS  0x3020u
#define MSGIN   0x3030u
#define DATA    0x10000u

/* One command: select ID, IDENTIFY, CDB, an optional data phase of `len`
 * bytes, status, COMMAND COMPLETE, then INT 1 (or INT 0xBAD on a selection
 * that fails).  Assembled at SCRIPT in host memory for running at `org`. */
static void build_cmd(uint32_t org, unsigned id, const uint8_t *cdb, unsigned cdb_len,
                      unsigned data_phase, uint32_t len) {
    mem[MSGOUT] = 0x80;
    memcpy(mem + CDB, cdb, cdb_len);
    mem[STATUS] = 0xEE;
    mem[MSGIN] = 0xEE;
    pc = SCRIPT;
    uint32_t fail = org + 0x100;
    select_atn(id, fail);
    move(P_MO, 1, MSGOUT);
    move(P_CMD, cdb_len, CDB);
    uint32_t data = org + (pc - SCRIPT) + 16;
    jump_if(data_phase, data);
    jump(data + 8);
    move(data_phase, len, DATA);                /* data: */
    move(P_ST, 1, STATUS);
    move(P_MI, 1, MSGIN);
    clear_ack();
    wait_disconnect();
    interrupt(1);
    pc = SCRIPT + 0x100;
    interrupt(0xBAD);
}

/* Start SCRIPTS at dsp; DSPS of the INT they stopped at, 0 for none. */
static uint32_t start(uint32_t dsp) {
    wr32(0x2c, dsp);                            /* DSP: starts SCRIPTS */
    uint8_t istat = rd8(0x14);
    if (!(istat & 0x01)) return 0;              /* no DMA interrupt */
    uint8_t dstat = rd8(0x0c);
    return (dstat & 0x04) ? rd32(0x30) : 0;
}

static uint32_t run_cmd(uint32_t org, unsigned id, const uint8_t *cdb, unsigned cdb_len,
                        unsigned data_phase, uint32_t len) {
    (void)org;
    build_cmd(SCRIPT, id, cdb, cdb_len, data_phase, len);
    return start(SCRIPT);
}

int main(void) {
    /* Images: a 64-sector disk with a pattern, a 16-sector CD */
    FILE *f = fopen("lsi-disk.img", "w+b");
    for (unsigned i = 0; i < 64 * 512; i++) fputc((int)((i * 7 + i / 512) & 0xFF), f);
    fclose(f);
    f = fopen("lsi-cd.iso", "w+b");
    for (unsigned i = 0; i < 16 * 2048; i++) fputc((int)((i / 2048) ^ 0x5A), f);
    fclose(f);
    if (!gemu_drive_add("file=lsi-disk.img,if=scsi,unit=0,format=raw") ||
        !gemu_drive_add("file=lsi-cd.iso,if=scsi,unit=3,media=cdrom,format=raw")) {
        fprintf(stderr, "lsi53c895a: cannot add drives\n");
        return 1;
    }
    GemuDrive *dd = gemu_drive_get(GEMU_DRIVE_IF_SCSI, 0, 0);
    GemuDrive *cdd = gemu_drive_get(GEMU_DRIVE_IF_SCSI, 0, 3);
    CHECK(dd && cdd);
    scsi_target_init(&disk, dd, false, 0);
    scsi_target_init(&cd, cdd, true, 3);

    LsiWiring w = { .irq = irq, .dma_read = dma_read, .dma_write = dma_write };
    lsi53c895a_init(&lsi, &w);
    lsi.targets[0] = &disk;
    lsi.targets[3] = &cd;

    /* PCI identity and BAR sizing */
    CHECK(lsi53c895a_cfg_read(&lsi, 0, 4) == 0x00121000u);
    CHECK(lsi53c895a_cfg_read(&lsi, 8, 4) >> 8 == 0x010000u);
    lsi53c895a_cfg_write(&lsi, 0x14, 4, 0xFFFFFFFFu);
    CHECK(lsi53c895a_cfg_read(&lsi, 0x14, 4) == 0xFFFFFC00u);
    lsi53c895a_cfg_write(&lsi, 0x18, 4, 0xFFFFFFFFu);
    CHECK(lsi53c895a_cfg_read(&lsi, 0x18, 4) == 0xFFFFE000u);
    lsi53c895a_cfg_write(&lsi, 0x10, 4, 0xFFFFFFFFu);
    CHECK(lsi53c895a_cfg_read(&lsi, 0x10, 4) == 0xFFFFFF01u);
    CHECK(!lsi53c895a_mem_claims(&lsi, MMIO));  /* memory decode off */
    lsi53c895a_assign(&lsi, 0x1000, MMIO, RAM, 16);
    CHECK(lsi53c895a_mem_claims(&lsi, MMIO) && lsi53c895a_mem_claims(&lsi, RAM + 0x1FFF));
    CHECK(rd8(0x04) == 7);                      /* SCID after reset */
    uint64_t v = 0;
    CHECK(lsi53c895a_io_access(&lsi, false, 0x1004, 1, &v) && v == 7);

    /* INQUIRY: exactly 36 bytes */
    uint8_t inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    CHECK(run_cmd(0, 0, inq, 6, P_DI, 36) == 1);
    CHECK(mem[STATUS] == 0 && mem[MSGIN] == 0);
    CHECK(mem[DATA] == 0x00 && memcmp(mem + DATA + 8, "GEMU    ", 8) == 0);

    /* READ(10) of sectors 5-6 */
    uint8_t r10[10] = { 0x28, 0, 0, 0, 0, 5, 0, 0, 2, 0 };
    memset(mem + DATA, 0, 1024);
    CHECK(run_cmd(0, 0, r10, 10, P_DI, 1024) == 1);
    CHECK(mem[STATUS] == 0);
    uint8_t expect[1024];
    CHECK(gemu_drive_read(dd, 5 * 512, expect, 1024));
    CHECK(memcmp(mem + DATA, expect, 1024) == 0);

    /* WRITE(10) of sector 9 */
    uint8_t w10[10] = { 0x2A, 0, 0, 0, 0, 9, 0, 0, 1, 0 };
    for (unsigned i = 0; i < 512; i++) mem[DATA + i] = (uint8_t)(0xA5 ^ i);
    CHECK(run_cmd(0, 0, w10, 10, P_DO, 512) == 1);
    CHECK(mem[STATUS] == 0);
    uint8_t got[512];
    CHECK(gemu_drive_read(dd, 9 * 512, got, 512));
    CHECK(memcmp(got, mem + DATA, 512) == 0);

    /* Reading past the end: CHECK CONDITION, then REQUEST SENSE says why */
    uint8_t bad[10] = { 0x28, 0, 0, 0, 0, 63, 0, 0, 2, 0 };
    CHECK(run_cmd(0, 0, bad, 10, P_DI, 1024) == 1);
    CHECK(mem[STATUS] == SCSI_STATUS_CHECK_CONDITION);
    uint8_t rs[6] = { 0x03, 0, 0, 0, 18, 0 };
    CHECK(run_cmd(0, 0, rs, 6, P_DI, 18) == 1);
    CHECK(mem[DATA + 2] == 0x05 && mem[DATA + 12] == 0x21);

    /* A block move asking for more than the target sends: phase mismatch
     * (MA), SCRIPTS stopped, and DBC holds the residue */
    uint8_t inq_big[6] = { 0x12, 0, 0, 0, 255, 0 };
    lsi.sien0 = 0x80;                           /* MA enabled */
    CHECK(run_cmd(0, 0, inq_big, 6, P_DI, 200) == 0);
    CHECK(irq_level);
    CHECK(rd8(0x14) & 0x02);                    /* SIP */
    CHECK(rd8(0x42) & 0x80);                    /* SIST0.MA, read clears */
    CHECK(!irq_level);
    CHECK((rd32(0x24) & 0xFFFFFF) == 200 - 36);
    CHECK((rd8(0x0e) & 7) == P_ST);             /* the target moved on to status */
    lsi.sien0 = 0;
    /* ...and with CCNTL0.ENPMJ the mismatch jumps through PMJAD instead */
    wr8(0x14, 0x40);                            /* ISTAT SRST */
    lsi53c895a_assign(&lsi, 0x1000, MMIO, RAM, 16);
    wr8(0x56, 0x80);                            /* ENPMJ */
    pc = 0x2000; move(P_ST, 1, STATUS); move(P_MI, 1, MSGIN); clear_ack(); wait_disconnect(); interrupt(2);
    wr32(0xc0, 0x2000);                         /* PMJAD1 */
    wr32(0xc4, 0x2000);                         /* PMJAD2 */
    CHECK(run_cmd(0, 0, inq_big, 6, P_DI, 200) == 2);
    CHECK(mem[STATUS] == 0 && mem[MSGIN] == 0);
    wr8(0x56, 0);

    /* No target at ID 5: selection timeout (STO), and the next bus
     * instruction stops SCRIPTS */
    lsi.sien1 = 0x04;
    unsigned edges = irq_edges;
    CHECK(run_cmd(0, 5, inq, 6, P_DI, 36) == 0);
    CHECK(irq_edges == edges + 1);
    CHECK(rd8(0x43) & 0x04);                    /* SIST1.STO */
    CHECK(!(rd8(0x15) & 0x02));                 /* ISTAT1.SRUN clear */
    lsi.sien1 = 0;

    /* The CD-ROM: READ CAPACITY, READ TOC, READ(10) */
    uint8_t rc[10] = { 0x25 };
    CHECK(run_cmd(0, 3, rc, 10, P_DI, 8) == 1);
    CHECK(mem[DATA + 3] == 15 && mem[DATA + 6] == 0x08);   /* last LBA 15, 2048 */
    uint8_t toc[10] = { 0x43, 0, 0, 0, 0, 0, 0, 0, 20, 0 };
    CHECK(run_cmd(0, 3, toc, 10, P_DI, 20) == 1);
    CHECK(mem[DATA + 1] == 18 && mem[DATA + 6] == 1 && mem[DATA + 14] == 0xAA && mem[DATA + 19] == 16);
    uint8_t rcd[10] = { 0x28, 0, 0, 0, 0, 3, 0, 0, 1, 0 };
    CHECK(run_cmd(0, 3, rcd, 10, P_DI, 2048) == 1);
    CHECK(mem[DATA] == (3 ^ 0x5A) && mem[DATA + 2047] == (3 ^ 0x5A));
    uint8_t wcd[10] = { 0x2A, 0, 0, 0, 0, 3, 0, 0, 1, 0 };
    CHECK(run_cmd(0, 3, wcd, 10, P_DO, 2048) == 1);
    CHECK(mem[STATUS] == SCSI_STATUS_CHECK_CONDITION);  /* write protected */

    /* SCRIPTS fetched from on-chip RAM (copied in through BAR2) */
    build_cmd(RAM, 0, r10, 10, P_DI, 1024);
    for (unsigned i = 0; i < 0x200; i += 4) {
        uint64_t x = 0;
        memcpy(&x, mem + SCRIPT + i, 4);
        CHECK(lsi53c895a_mem_access(&lsi, true, RAM + i, 4, &x));
    }
    memset(mem + DATA, 0, 1024);
    memset(mem + SCRIPT, 0, 0x200);             /* not run from host memory */
    CHECK(start(RAM) == 1);
    CHECK(memcmp(mem + DATA, expect, 1024) == 0);

    /* Table indirect data move: count and address from DSA + 0x10 */
    mem[MSGOUT] = 0x80;
    memcpy(mem + CDB, r10, 10);
    put32(0x5010, 1024);
    put32(0x5014, DATA + 0x800);
    pc = SCRIPT;
    select_atn(0, SCRIPT + 0x100);
    move(P_MO, 1, MSGOUT);
    move(P_CMD, 10, CDB);
    emit(0x18000000u | P_DI << 24, 0x10);       /* MOVE FROM 0x10, WHEN DATA_IN */
    move(P_ST, 1, STATUS); move(P_MI, 1, MSGIN); clear_ack(); wait_disconnect(); interrupt(3);
    wr32(0x10, 0x5000);                         /* DSA */
    wr32(0x2c, SCRIPT);
    CHECK((rd8(0x0c) & 0x04) && rd32(0x30) == 3);
    CHECK(memcmp(mem + DATA + 0x800, expect, 1024) == 0);

    /* LOAD/STORE and MEMORY MOVE */
    put32(0x6000, 0x11223344);
    pc = SCRIPT;
    emit(0xE1340004u, 0x6000);                  /* LOAD SCRATCHA, 4, 0x6000 */
    emit(0xE0340004u, 0x6008);                  /* STORE SCRATCHA, 4, 0x6008 */
    emit(0xC0000010u, 0x6000); put32(pc, 0x6100); pc += 4;  /* MEMORY MOVE 16 */
    interrupt(4);
    wr32(0x2c, SCRIPT);
    CHECK((rd8(0x0c) & 0x04) && rd32(0x30) == 4);
    CHECK(rd32(0x34) == 0x11223344);
    CHECK(memcmp(mem + 0x6008, mem + 0x6000, 4) == 0 && memcmp(mem + 0x6100, mem + 0x6000, 16) == 0);

    /* DMA interrupts: SIR enabled raises INTA#, the DSTAT read drops it */
    wr8(0x39, 0x04);                            /* DIEN.SIR */
    pc = SCRIPT; interrupt(5);
    wr32(0x2c, SCRIPT);
    CHECK(irq_level);
    CHECK(rd8(0x0c) & 0x04);
    CHECK(!irq_level);
    /* INTFLY: interrupt without stopping, cleared through ISTAT */
    pc = SCRIPT; emit(0x98180000u, 0); interrupt(6);
    wr32(0x2c, SCRIPT);
    CHECK(rd8(0x14) & 0x04);                    /* INTF */
    wr8(0x14, 0x04);
    CHECK(!(rd8(0x14) & 0x04));
    rd8(0x0c);

    /* SCSI bus reset */
    lsi.sien0 = 0x02;
    wr8(0x01, 0x08);
    CHECK(irq_level && (rd8(0x42) & 0x02));
    wr8(0x01, 0x00);
    CHECK(!irq_level);

    remove("lsi-disk.img");
    remove("lsi-cd.iso");
    if (failures) {
        fprintf(stderr, "lsi53c895a: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("lsi53c895a: %d checks passed\n", checks);
    return 0;
}
