/* LSI53C895A PCI SCSI controller: see lsi53c895a.h.
 *
 * The SCRIPTS processor follows QEMU's hw/scsi/lsi53c895a.c (Copyright (c)
 * 2006 CodeSourcery, written by Paul Brook, LGPL), reduced to targets that
 * complete every command synchronously: the command, its data and its status
 * follow one another on a single connection, so there is no request queue,
 * no disconnection and no reselection. */
#include "storage/lsi53c895a.h"
#include "bus/pci.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define SCNTL0_START  0x20
#define SCNTL1_IARB   0x02
#define SCNTL1_RST    0x08
#define SCNTL1_CON    0x10
#define SCNTL1_SST    0x01
#define SCNTL2_WSR    0x01
#define SCNTL2_WSS    0x08

#define ISTAT0_DIP    0x01
#define ISTAT0_SIP    0x02
#define ISTAT0_INTF   0x04
#define ISTAT0_SIGP   0x20
#define ISTAT0_SRST   0x40
#define ISTAT0_ABRT   0x80
#define ISTAT1_SRUN   0x02

#define SSTAT0_RST    0x02
#define SSTAT0_WOA    0x04

#define SIST0_RST     0x02
#define SIST0_RSL     0x10
#define SIST0_SEL     0x20
#define SIST0_CMP     0x40
#define SIST0_MA      0x80
#define SIST1_HTH     0x01
#define SIST1_GEN     0x02
#define SIST1_STO     0x04

#define SOCL_ATN      0x08
#define SBCL_ATN      0x08
#define SBCL_BSY      0x20
#define SBCL_ACK      0x40
#define SBCL_REQ      0x80

#define DSTAT_IID     0x01
#define DSTAT_SIR     0x04
#define DSTAT_SSI     0x08
#define DSTAT_ABRT    0x10
#define DSTAT_DFE     0x80

#define DCNTL_COM     0x01
#define DCNTL_STD     0x04
#define DCNTL_SSM     0x10
#define DCNTL_PFF     0x40

#define DMODE_MAN     0x01

#define CTEST2_DACK   0x01
#define CTEST2_PCICIE 0x08
#define CTEST2_CM     0x10
#define CTEST2_SIGP   0x40

#define CCNTL0_PMJCTL 0x40
#define CCNTL0_ENPMJ  0x80
#define CCNTL1_EN64DBMV  0x01
#define CCNTL1_EN64TIBMV 0x02
#define CCNTL1_64TIMOD   0x04
#define CCNTL1_40BIT  (CCNTL1_EN64TIBMV | CCNTL1_64TIMOD)

#define SCID_RRE      0x60

#define PHASE_DO   0
#define PHASE_DI   1
#define PHASE_CMD  2
#define PHASE_ST   3
#define PHASE_MO   6
#define PHASE_MI   7
#define PHASE_MASK 7

#define TAG_VALID  (1u << 16)

enum { WAIT_NONE, WAIT_RESELECT, WAIT_SCRIPTS };
enum { MSG_ACTION_COMMAND, MSG_ACTION_DISCONNECT, MSG_ACTION_DOUT,
       MSG_ACTION_DIN, MSG_ACTION_STATUS };

/* PCI configuration */
#define CMD_IO     0x0001
#define CMD_MEM    0x0002
#define CMD_MASTER 0x0004

static uint16_t cfg16(const Lsi53c895a *s, unsigned r) {
    return (uint16_t)(s->pci[r] | (s->pci[r + 1] << 8));
}
static uint32_t cfg32(const Lsi53c895a *s, unsigned r) {
    return (uint32_t)cfg16(s, r) | ((uint32_t)cfg16(s, r + 2) << 16);
}
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

static uint32_t io_base(const Lsi53c895a *s)   { return cfg32(s, 0x10) & ~(LSI_IO_SIZE - 1u); }
static uint32_t mmio_base(const Lsi53c895a *s) { return cfg32(s, 0x14) & ~(LSI_MMIO_SIZE - 1u); }
static uint32_t ram_base(const Lsi53c895a *s)  { return cfg32(s, 0x18) & ~(LSI_RAM_SIZE - 1u); }
static bool io_on(const Lsi53c895a *s)  { return (cfg16(s, 4) & CMD_IO) && io_base(s); }
static bool mem_on(const Lsi53c895a *s) { return (cfg16(s, 4) & CMD_MEM) != 0; }

static uint8_t reg_readb(Lsi53c895a *s, unsigned offset);
static void reg_writeb(Lsi53c895a *s, unsigned offset, uint8_t val);
static void execute_script(Lsi53c895a *s);

/* ── Bus-master access ─────────────────────────────────────────────────── */

/* Which of the device's own windows covers addr: 1 registers, 2 RAM. */
static int own_window(const Lsi53c895a *s, uint64_t addr, uint32_t *off) {
    if (!mem_on(s)) return 0;
    uint64_t m = mmio_base(s), r = ram_base(s);
    if (m && addr >= m && addr < m + LSI_MMIO_SIZE) { *off = (uint32_t)(addr - m); return 1; }
    if (r && addr >= r && addr < r + LSI_RAM_SIZE)  { *off = (uint32_t)(addr - r); return 2; }
    return 0;
}

static bool overlaps_own(const Lsi53c895a *s, uint64_t addr, uint32_t len) {
    if (!mem_on(s)) return false;
    uint64_t m = mmio_base(s), r = ram_base(s);
    return (m && addr < m + LSI_MMIO_SIZE && addr + len > m) ||
           (r && addr < r + LSI_RAM_SIZE && addr + len > r);
}

static void mem_read(Lsi53c895a *s, uint64_t addr, void *buf, uint32_t len) {
    if (!overlaps_own(s, addr, len)) {
        if (!s->wiring.dma_read(s->wiring.opaque, addr, buf, len))
            memset(buf, 0xFF, len);
        return;
    }
    uint8_t *p = buf;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t off;
        switch (own_window(s, addr + i, &off)) {
        case 1:  p[i] = reg_readb(s, off & 0xFF); break;
        case 2:  p[i] = s->script_ram[off]; break;
        default: if (!s->wiring.dma_read(s->wiring.opaque, addr + i, p + i, 1)) p[i] = 0xFF;
        }
    }
}

static void mem_write(Lsi53c895a *s, uint64_t addr, const void *buf, uint32_t len) {
    if (!overlaps_own(s, addr, len)) {
        s->wiring.dma_write(s->wiring.opaque, addr, buf, len);
        return;
    }
    const uint8_t *p = buf;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t off;
        switch (own_window(s, addr + i, &off)) {
        case 1:  reg_writeb(s, off & 0xFF, p[i]); break;
        case 2:  s->script_ram[off] = p[i]; break;
        default: s->wiring.dma_write(s->wiring.opaque, addr + i, p + i, 1);
        }
    }
}

static uint32_t read_dword(Lsi53c895a *s, uint64_t addr) {
    uint8_t b[4];
    mem_read(s, addr, b, 4);
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t sext24(uint32_t v) { return (int32_t)(v << 8) >> 8; }

/* ── Interrupts and phases ─────────────────────────────────────────────── */

static void update_irq(Lsi53c895a *s) {
    bool level = false;
    if (s->dstat) {
        if (s->dstat & s->dien) level = true;
        s->istat0 |= ISTAT0_DIP;
    } else {
        s->istat0 &= (uint8_t)~ISTAT0_DIP;
    }
    if (s->sist0 || s->sist1) {
        if ((s->sist0 & s->sien0) || (s->sist1 & s->sien1)) level = true;
        s->istat0 |= ISTAT0_SIP;
    } else {
        s->istat0 &= (uint8_t)~ISTAT0_SIP;
    }
    if (s->istat0 & ISTAT0_INTF) level = true;
    if (level != s->irq_level) {
        s->irq_level = level;
        if (s->debug)
            fprintf(stderr, "lsi: irq %d dstat=%02X sist0=%02X sist1=%02X\n",
                    level, s->dstat, s->sist0, s->sist1);
        s->wiring.irq(s->wiring.opaque, level);
    }
}

static void stop_script(Lsi53c895a *s) {
    s->istat1 &= (uint8_t)~ISTAT1_SRUN;
}

/* Stop SCRIPTS on a fatal or unmasked SCSI interrupt.  STO doesn't stop
 * them at once: the next instruction that touches the bus does. */
static void script_scsi_interrupt(Lsi53c895a *s, uint8_t stat0, uint8_t stat1) {
    s->sist0 |= stat0;
    s->sist1 |= stat1;
    uint8_t mask0 = (uint8_t)(s->sien0 | ~(SIST0_CMP | SIST0_SEL | SIST0_RSL));
    uint8_t mask1 = (uint8_t)((s->sien1 | ~(SIST1_GEN | SIST1_HTH)) & ~SIST1_STO);
    if ((s->sist0 & mask0) || (s->sist1 & mask1))
        stop_script(s);
    update_irq(s);
}

static void script_dma_interrupt(Lsi53c895a *s, uint8_t stat) {
    s->dstat |= stat;
    update_irq(s);
    stop_script(s);
}

static void set_phase(Lsi53c895a *s, unsigned phase) {
    s->sbcl = (uint8_t)((s->sbcl & ~PHASE_MASK) | phase | SBCL_REQ);
    s->sstat1 = (uint8_t)((s->sstat1 & ~PHASE_MASK) | phase);
}

/* A phase mismatch: a jump through PMJAD1/2, or an MA interrupt that stops
 * SCRIPTS (returns true). */
static bool bad_phase(Lsi53c895a *s, bool out, unsigned new_phase) {
    bool stop = false;
    if (s->ccntl0 & CCNTL0_ENPMJ) {
        if (s->ccntl0 & CCNTL0_PMJCTL)
            s->dsp = out ? s->pmjad1 : s->pmjad2;
        else
            s->dsp = (s->scntl2 & SCNTL2_WSR) ? s->pmjad2 : s->pmjad1;
    } else {
        script_scsi_interrupt(s, SIST0_MA, 0);
        stop_script(s);
        stop = true;
    }
    set_phase(s, new_phase);
    return stop;
}

static void disconnect(Lsi53c895a *s) {
    s->scntl1 &= (uint8_t)~SCNTL1_CON;
    s->sstat1 &= (uint8_t)~PHASE_MASK;
    s->sbcl = 0;
}

static void bad_selection(Lsi53c895a *s, unsigned id) {
    if (s->debug) fprintf(stderr, "lsi: selection of ID %u timed out\n", id);
    script_scsi_interrupt(s, 0, SIST1_STO);
    disconnect(s);
}

static ScsiTarget *target(const Lsi53c895a *s, unsigned id) {
    if (id >= LSI_MAX_TARGETS) return NULL;
    ScsiTarget *t = s->targets[id];
    return t && scsi_target_present(t) ? t : NULL;
}

static ScsiTarget *current_target(const Lsi53c895a *s) {
    return target(s, (s->select_tag >> 8) & 0xF);
}

static void add_msg_byte(Lsi53c895a *s, uint8_t b) {
    if (s->msg_len < sizeof(s->msg))
        s->msg[s->msg_len++] = b;
}

/* ── Phases ────────────────────────────────────────────────────────────── */

/* The data phase is over: the status phase follows, through a phase
 * mismatch if the block move asked for more than the target moved. */
static void command_done(Lsi53c895a *s, bool out, bool in_dma) {
    ScsiTarget *t = current_target(s);
    s->status = t ? scsi_target_status(t) : SCSI_STATUS_CHECK_CONDITION;
    s->dma_len = 0;
    if (in_dma && s->dbc != 0)
        bad_phase(s, out, PHASE_ST);
    else
        set_phase(s, PHASE_ST);
}

static void do_command(Lsi53c895a *s) {
    uint8_t cdb[16];
    if (s->dbc > 16) s->dbc = 16;
    mem_read(s, s->dnad, cdb, s->dbc);
    s->sfbr = cdb[0];
    unsigned id = (s->select_tag >> 8) & 0xF;
    ScsiTarget *t = target(s, id);
    if (!t) { bad_selection(s, id); return; }
    uint32_t len = 0;
    unsigned dir = scsi_target_command(t, s->current_lun, cdb, s->dbc, &len);
    s->connected_cmd = true;
    if (len && dir == SCSI_DIR_IN) {
        s->dma_len = len;
        set_phase(s, PHASE_DI);
    } else if (len && dir == SCSI_DIR_OUT) {
        s->dma_len = len;
        set_phase(s, PHASE_DO);
    } else {
        command_done(s, false, false);
    }
}

static uint64_t dma_addr(const Lsi53c895a *s) {
    uint64_t addr = s->dnad;
    if ((s->ccntl1 & CCNTL1_40BIT) == CCNTL1_40BIT || (s->ccntl1 & CCNTL1_EN64TIBMV))
        addr |= (uint64_t)s->dnad64 << 32;
    else if (s->dbms)
        addr |= (uint64_t)s->dbms << 32;
    else if (s->sbms)
        addr |= (uint64_t)s->sbms << 32;
    return addr;
}

static void do_dma(Lsi53c895a *s, bool out) {
    ScsiTarget *t = current_target(s);
    if (!s->connected_cmd || !s->dma_len || !t)
        return;
    uint32_t count = s->dbc < s->dma_len ? s->dbc : s->dma_len;
    uint64_t addr = dma_addr(s);
    s->csbc += count;
    s->dnad += count;
    s->dbc -= count;
    s->dma_len -= count;
    uint8_t buf[4096];
    while (count) {
        uint32_t n = count < sizeof buf ? count : (uint32_t)sizeof buf;
        if (out) {
            mem_read(s, addr, buf, n);
            scsi_target_data_out(t, buf, n);
        } else {
            uint32_t got = scsi_target_data_in(t, buf, n);
            if (got < n) memset(buf + got, 0, n - got);
            mem_write(s, addr, buf, n);
        }
        addr += n;
        count -= n;
    }
    if (!s->dma_len)
        command_done(s, out, true);
}

static void do_status(Lsi53c895a *s) {
    s->dbc = 1;
    uint8_t status = s->status;
    s->sfbr = status;
    mem_write(s, s->dnad, &status, 1);
    set_phase(s, PHASE_MI);
    s->msg_action = MSG_ACTION_DISCONNECT;
    add_msg_byte(s, 0);                         /* COMMAND COMPLETE */
    s->connected_cmd = false;
}

static void do_msgin(Lsi53c895a *s) {
    s->sfbr = s->msg[0];
    uint32_t len = s->msg_len;
    if (len > s->dbc) len = s->dbc;
    if (len) {
        mem_write(s, s->dnad, s->msg, len);
        s->sidl = s->msg[len - 1];              /* Linux reads the last byte here */
        s->msg_len = (uint8_t)(s->msg_len - len);
        if (s->msg_len) memmove(s->msg, s->msg + len, s->msg_len);
    }
    if (!s->msg_len) {
        switch (s->msg_action) {
        case MSG_ACTION_COMMAND:    set_phase(s, PHASE_CMD); break;
        case MSG_ACTION_DISCONNECT: disconnect(s); break;
        case MSG_ACTION_DOUT:       set_phase(s, PHASE_DO); break;
        case MSG_ACTION_DIN:        set_phase(s, PHASE_DI); break;
        default:                    set_phase(s, PHASE_ST); break;
        }
    }
}

static uint8_t get_msgbyte(Lsi53c895a *s) {
    uint8_t b;
    mem_read(s, s->dnad, &b, 1);
    s->dnad++;
    s->dbc--;
    return b;
}

static void do_msgout(Lsi53c895a *s) {
    bool negotiation_reply = false;
    uint8_t msg = 0;
    while (s->dbc) {
        msg = get_msgbyte(s);
        s->sfbr = msg;
        switch (msg) {
        case 0x04:                              /* DISCONNECT */
            disconnect(s);
            break;
        case 0x08:                              /* NO OPERATION */
            set_phase(s, PHASE_CMD);
            break;
        case 0x01: {                            /* extended message */
            if (s->dbc < 2) goto bad;
            uint8_t len = get_msgbyte(s);
            msg = get_msgbyte(s);
            switch (msg) {
            case 1: {                           /* SDTR */
                if (len != 3 || s->dbc < 2) goto bad;
                uint8_t period = get_msgbyte(s), offset = get_msgbyte(s);
                if (offset > 31) offset = 31;
                if (!period) offset = 0;
                add_msg_byte(s, 0x01); add_msg_byte(s, 0x03); add_msg_byte(s, 0x01);
                add_msg_byte(s, period); add_msg_byte(s, offset);
                negotiation_reply = true;
                break;
            }
            case 3: {                           /* WDTR */
                if (len != 2 || s->dbc < 1) goto bad;
                uint8_t width = get_msgbyte(s);
                if (width > 1) width = 1;
                add_msg_byte(s, 0x01); add_msg_byte(s, 0x02); add_msg_byte(s, 0x03);
                add_msg_byte(s, width);
                negotiation_reply = true;
                break;
            }
            case 4: {                           /* PPR */
                if (len != 6 || s->dbc < 5) goto bad;
                uint8_t period = get_msgbyte(s);
                (void)get_msgbyte(s);
                uint8_t offset = get_msgbyte(s), width = get_msgbyte(s);
                (void)get_msgbyte(s);
                if (offset > 31) offset = 31;
                if (width > 1) width = 1;
                if (!period) offset = 0;
                /* PPR's reply doesn't fit the 8-byte queue with anything
                 * else in it; it is the only message in flight here. */
                s->msg_len = 0;
                add_msg_byte(s, 0x01); add_msg_byte(s, 0x06); add_msg_byte(s, 0x04);
                add_msg_byte(s, period); add_msg_byte(s, 0x00); add_msg_byte(s, offset);
                add_msg_byte(s, width); add_msg_byte(s, 0x00);
                negotiation_reply = true;
                break;
            }
            default:
                goto bad;
            }
            break;
        }
        case 0x20: case 0x21: case 0x22:        /* SIMPLE / HEAD OF / ORDERED queue tag */
            s->select_tag = (s->select_tag & ~0xFFu) | get_msgbyte(s) | TAG_VALID;
            break;
        case 0x0d:                              /* ABORT TAG */
        case 0x06: case 0x0e: case 0x0c: {      /* ABORT, CLEAR QUEUE, BUS DEVICE RESET */
            ScsiTarget *t = current_target(s);
            if (t) scsi_target_reset(t);
            s->connected_cmd = false;
            s->dma_len = 0;
            disconnect(s);
            break;
        }
        default:
            if (!(msg & 0x80)) goto bad;
            s->current_lun = msg & 7;           /* IDENTIFY */
            set_phase(s, PHASE_CMD);
            break;
        }
    }
    if (negotiation_reply) {
        set_phase(s, PHASE_MI);
        s->msg_action = MSG_ACTION_COMMAND;
    }
    return;
bad:
    if (s->debug) fprintf(stderr, "lsi: rejected message %02X\n", msg);
    set_phase(s, PHASE_MI);
    add_msg_byte(s, 7);                         /* MESSAGE REJECT */
    s->msg_action = MSG_ACTION_COMMAND;
}

static void memcpy_bm(Lsi53c895a *s, uint32_t dest, uint32_t src, uint32_t count) {
    uint8_t buf[4096];
    while (count) {
        uint32_t n = count < sizeof buf ? count : (uint32_t)sizeof buf;
        mem_read(s, src, buf, n);
        mem_write(s, dest, buf, n);
        src += n;
        dest += n;
        count -= n;
    }
}

/* ── SCRIPTS ───────────────────────────────────────────────────────────── */

static uint32_t ti64_high(const Lsi53c895a *s, unsigned selector) {
    if (selector <= 0x0F) return s->scratch[2 + selector];
    switch (selector) {
    case 0x10: return s->mmrs;
    case 0x11: return s->mmws;
    case 0x12: return s->sfs;
    case 0x13: return s->drs;
    case 0x14: return s->sbms;
    case 0x15: return s->dbms;
    default:   return 0;
    }
}

static void block_move(Lsi53c895a *s, uint32_t insn, uint32_t addr) {
    uint32_t addr_high = 0;
    if (s->sist1 & SIST1_STO) {                 /* the delayed selection timeout */
        stop_script(s);
        return;
    }
    s->dbc = insn & 0xFFFFFF;
    s->rbc = s->dbc;
    s->ia = s->dsp - 8;
    if (insn & (1u << 29)) {                    /* indirect */
        addr = read_dword(s, addr);
    } else if (insn & (1u << 28)) {             /* table indirect */
        uint32_t ent0 = read_dword(s, (uint32_t)(s->dsa + (uint32_t)sext24(addr)));
        uint32_t ent1 = read_dword(s, (uint32_t)(s->dsa + (uint32_t)sext24(addr) + 4));
        s->dbc = ent0 & 0xFFFFFF;
        s->rbc = s->dbc;
        addr = ent1;
        if ((s->ccntl1 & CCNTL1_40BIT) == CCNTL1_40BIT)
            addr_high = ent0 >> 24;
        else if (s->ccntl1 & CCNTL1_EN64TIBMV)
            addr_high = ti64_high(s, (ent0 >> 24) & 0x1F);
    } else if (s->ccntl1 & CCNTL1_EN64DBMV) {   /* a third dword: address bits 63:32 */
        s->dbms = read_dword(s, s->dsp);
        s->dsp += 4;
        s->ia = s->dsp - 12;
    }
    if ((s->sstat1 & PHASE_MASK) != ((insn >> 24) & 7)) {
        script_scsi_interrupt(s, SIST0_MA, 0);
        return;
    }
    s->dnad = addr;
    s->dnad64 = addr_high;
    switch (s->sstat1 & PHASE_MASK) {
    case PHASE_DO:  do_dma(s, true); break;
    case PHASE_DI:  do_dma(s, false); break;
    case PHASE_CMD: do_command(s); break;
    case PHASE_ST:  do_status(s); break;
    case PHASE_MO:  do_msgout(s); break;
    case PHASE_MI:  do_msgin(s); break;
    default:        break;
    }
    s->dfifo = (uint8_t)s->dbc;
    s->ctest5 = (uint8_t)((s->ctest5 & 0xFC) | ((s->dbc >> 8) & 3));
    s->sbc = s->dbc;
    s->rbc -= s->dbc;
    s->ua = addr + s->dbc;
}

static void io_insn(Lsi53c895a *s, uint32_t insn, uint32_t addr) {
    unsigned opcode = (insn >> 27) & 7;
    if (opcode < 5) {
        uint32_t id = (insn & (1u << 25))
                    ? read_dword(s, (uint32_t)(s->dsa + (uint32_t)sext24(insn))) : insn;
        id = (id >> 16) & 0xF;
        if (insn & (1u << 26))
            addr = s->dsp + (uint32_t)sext24(addr);
        s->dnad = addr;
        switch (opcode) {
        case 0:                                 /* SELECT */
            s->sdid = (uint8_t)id;
            if (s->scntl1 & SCNTL1_CON) {       /* already reselected */
                s->dsp = s->dnad;
                break;
            }
            s->sstat0 |= SSTAT0_WOA;
            s->scntl1 &= (uint8_t)~SCNTL1_IARB;
            if (!target(s, id)) {
                bad_selection(s, id);
                break;
            }
            s->select_tag = id << 8;
            s->current_lun = 0;
            s->scntl1 |= SCNTL1_CON;
            if (insn & (1u << 3)) {
                s->socl |= SOCL_ATN;
                s->sbcl |= SBCL_ATN;
            }
            s->sbcl |= SBCL_BSY;
            set_phase(s, PHASE_MO);
            s->waiting = WAIT_NONE;
            break;
        case 1:                                 /* WAIT DISCONNECT */
            s->scntl1 &= (uint8_t)~SCNTL1_CON;
            break;
        case 2:                                 /* WAIT RESELECT */
            if (s->istat0 & ISTAT0_SIGP)
                s->dsp = s->dnad;
            else if (!((s->sien0 & SIST0_RSL) && (s->scid & SCID_RRE)) && !s->connected_cmd)
                s->waiting = WAIT_RESELECT;     /* no target ever reselects */
            break;
        case 3:                                 /* SET */
            if (insn & (1u << 3)) {
                s->socl |= SOCL_ATN;
                s->sbcl |= SBCL_ATN;
                set_phase(s, PHASE_MO);
            }
            if (insn & (1u << 6)) s->sbcl |= SBCL_ACK;
            if (insn & (1u << 10)) s->carry = 1;
            break;
        case 4:                                 /* CLEAR */
            if (insn & (1u << 3)) {
                s->socl &= (uint8_t)~SOCL_ATN;
                s->sbcl &= (uint8_t)~SBCL_ATN;
            }
            if (insn & (1u << 6)) s->sbcl &= (uint8_t)~SBCL_ACK;
            if (insn & (1u << 10)) s->carry = 0;
            break;
        }
        return;
    }

    /* Register moves */
    unsigned reg = ((insn >> 16) & 0x7F) | (insn & 0x80);
    uint8_t data8 = (uint8_t)(insn >> 8);
    unsigned op = (insn >> 24) & 7;
    uint8_t op0 = 0, op1 = 0;
    switch (opcode) {
    case 5:                                     /* from SFBR */
        op0 = s->sfbr;
        op1 = data8;
        break;
    case 6:                                     /* to SFBR */
        if (op) op0 = reg_readb(s, reg);
        op1 = data8;
        break;
    default:                                    /* read-modify-write */
        if (op) op0 = reg_readb(s, reg);
        op1 = (insn & (1u << 23)) ? s->sfbr : data8;
        break;
    }
    switch (op) {
    case 0: op0 = op1; break;
    case 1: op1 = op0 >> 7; op0 = (uint8_t)((op0 << 1) | s->carry); s->carry = op1; break;
    case 2: op0 |= op1; break;
    case 3: op0 ^= op1; break;
    case 4: op0 &= op1; break;
    case 5: op1 = op0 & 1; op0 = (uint8_t)((op0 >> 1) | (s->carry << 7)); s->carry = op1; break;
    case 6: op0 = (uint8_t)(op0 + op1); s->carry = op0 < op1; break;
    default:
        op0 = (uint8_t)(op0 + op1 + s->carry);
        s->carry = s->carry ? op0 <= op1 : op0 < op1;
        break;
    }
    if (opcode == 6) s->sfbr = op0;
    else reg_writeb(s, reg, op0);
}

static void transfer_control(Lsi53c895a *s, uint32_t insn, uint32_t addr) {
    if ((insn & 0x002E0000) == 0)               /* no condition tested: NOP */
        return;
    if (s->sist1 & SIST1_STO) {
        stop_script(s);
        return;
    }
    bool jmp = (insn & (1u << 19)) != 0, cond = jmp;
    if (cond == jmp && (insn & (1u << 21)))
        cond = s->carry != 0;
    if (cond == jmp && (insn & (1u << 17)))
        cond = (s->sstat1 & PHASE_MASK) == ((insn >> 24) & 7);
    if (cond == jmp && (insn & (1u << 18))) {
        uint8_t mask = (uint8_t)(~insn >> 8);
        cond = (s->sfbr & mask) == (insn & mask);
    }
    if (cond != jmp)
        return;
    if (insn & (1u << 23))
        addr = s->dsp + (uint32_t)sext24(addr);
    switch ((insn >> 27) & 7) {
    case 0:                                     /* JUMP */
        s->adder = addr;
        s->dsp = addr;
        break;
    case 1:                                     /* CALL */
        s->temp = s->dsp;
        s->dsp = addr;
        break;
    case 2:                                     /* RETURN */
        s->dsp = s->temp;
        break;
    case 3:                                     /* INT / INTFLY */
        if (insn & (1u << 20)) {
            s->istat0 |= ISTAT0_INTF;
            update_irq(s);
        } else {
            script_dma_interrupt(s, DSTAT_SIR);
        }
        break;
    default:
        script_dma_interrupt(s, DSTAT_IID);
        break;
    }
}

static void memory_insn(Lsi53c895a *s, uint32_t insn, uint32_t addr) {
    if (!(insn & (1u << 29))) {                 /* MEMORY MOVE */
        uint32_t dest = read_dword(s, s->dsp);
        s->dsp += 4;
        memcpy_bm(s, dest, addr, insn & 0xFFFFFF);
        return;
    }
    /* LOAD / STORE */
    uint8_t data[7];
    if (insn & (1u << 28))
        addr = s->dsa + (uint32_t)sext24(addr);
    unsigned n = insn & 7, reg = (insn >> 16) & 0xFF;
    if (insn & (1u << 24)) {
        mem_read(s, addr, data, n);
        for (unsigned i = 0; i < n; i++) reg_writeb(s, reg + i, data[i]);
    } else {
        for (unsigned i = 0; i < n; i++) data[i] = reg_readb(s, reg + i);
        mem_write(s, addr, data, n);
    }
}

/* Re-entered from a register write a script itself makes (a memory move
 * into the register window): the outer loop goes on instead. */
static int in_scripts;

static void execute_script(Lsi53c895a *s) {
    if (in_scripts) return;
    in_scripts = 1;
    if (s->waiting == WAIT_SCRIPTS) s->waiting = WAIT_NONE;
    s->istat1 |= ISTAT1_SRUN;
    unsigned budget = LSI_SCRIPTS_BUDGET;
    for (;;) {
        if (!budget--) {
            /* Probably polling memory the CPU must change: yield. */
            s->waiting = WAIT_SCRIPTS;
            break;
        }
        uint32_t insn = read_dword(s, s->dsp);
        if (!insn) {                            /* empty: skip one dword */
            s->dsp += 4;
            continue;
        }
        uint32_t addr = read_dword(s, s->dsp + 4);
        s->dsps = addr;
        s->dcmd = (uint8_t)(insn >> 24);
        s->dsp += 8;
        switch (insn >> 30) {
        case 0: block_move(s, insn, addr); break;
        case 1: io_insn(s, insn, addr); break;
        case 2: transfer_control(s, insn, addr); break;
        default: memory_insn(s, insn, addr); break;
        }
        if (!(s->istat1 & ISTAT1_SRUN) || s->waiting != WAIT_NONE)
            break;
        if (s->dcntl & DCNTL_SSM) {             /* single step */
            script_dma_interrupt(s, DSTAT_SSI);
            break;
        }
    }
    in_scripts = 0;
}

void lsi53c895a_poll(Lsi53c895a *s) {
    if (s->waiting == WAIT_SCRIPTS && (s->istat1 & ISTAT1_SRUN))
        execute_script(s);
}

/* ── Registers ─────────────────────────────────────────────────────────── */

#define GET32(v, base) case base: return (uint8_t)(v); case base + 1: return (uint8_t)((v) >> 8); \
                       case base + 2: return (uint8_t)((v) >> 16); case base + 3: return (uint8_t)((v) >> 24);
#define GET24(v, base) case base: return (uint8_t)(v); case base + 1: return (uint8_t)((v) >> 8); \
                       case base + 2: return (uint8_t)((v) >> 16);

static uint8_t reg_readb(Lsi53c895a *s, unsigned offset) {
    uint8_t ret;
    switch (offset) {
    case 0x00: return s->scntl0;
    case 0x01: return s->scntl1;
    case 0x02: return s->scntl2;
    case 0x03: return s->scntl3;
    case 0x04: return s->scid;
    case 0x05: return s->sxfer;
    case 0x06: return s->sdid;
    case 0x07: return 0x7F;                     /* GPREG0 */
    case 0x08: return s->sfbr;
    case 0x09: return s->socl;
    case 0x0a: return s->ssid;
    case 0x0b: return s->sbcl;
    case 0x0c:                                  /* DSTAT: read clears */
        ret = s->dstat | DSTAT_DFE;
        if (!(s->istat0 & ISTAT0_INTF)) s->dstat = 0;
        update_irq(s);
        return ret;
    case 0x0d: return s->sstat0;
    case 0x0e: return s->sstat1;
    case 0x0f: return (s->scntl1 & SCNTL1_CON) ? 0 : 2;  /* SSTAT2 */
    GET32(s->dsa, 0x10)
    case 0x14: return s->istat0;
    case 0x15: return s->istat1;
    case 0x16: return s->mbox0;
    case 0x17: return s->mbox1;
    case 0x18: return 0xFF;                     /* CTEST0 */
    case 0x19: return 0;                        /* CTEST1: FIFO empty */
    case 0x1a:
        ret = s->ctest2 | CTEST2_DACK | CTEST2_CM;
        if (s->istat0 & ISTAT0_SIGP) {
            s->istat0 &= (uint8_t)~ISTAT0_SIGP;
            ret |= CTEST2_SIGP;
        }
        return ret;
    case 0x1b: return s->ctest3;
    GET32(s->temp, 0x1c)
    case 0x20: return s->dfifo;
    case 0x21: return s->ctest4;
    case 0x22: return s->ctest5;
    case 0x23: return 0;
    GET24(s->dbc, 0x24)
    case 0x27: return s->dcmd;
    GET32(s->dnad, 0x28)
    GET32(s->dsp, 0x2c)
    GET32(s->dsps, 0x30)
    GET32(s->scratch[0], 0x34)
    case 0x38: return s->dmode;
    case 0x39: return s->dien;
    case 0x3a: return s->sbr;
    case 0x3b: return s->dcntl;
    GET32(s->adder, 0x3c)
    case 0x40: return s->sien0;
    case 0x41: return s->sien1;
    case 0x42:                                  /* SIST0: read clears */
        ret = s->sist0;
        s->sist0 = 0;
        update_irq(s);
        return ret;
    case 0x43:
        ret = s->sist1;
        s->sist1 = 0;
        update_irq(s);
        return ret;
    case 0x46: return 0x0F;                     /* MACNTL */
    case 0x47: return 0x0F;                     /* GPCNTL0 */
    case 0x48: return s->stime0;
    case 0x4a: return s->respid0;
    case 0x4b: return s->respid1;
    case 0x4d: return s->stest1;
    case 0x4e: return s->stest2;
    case 0x4f: return s->stest3;
    case 0x50: return s->sidl;
    case 0x52: return 0xE0;                     /* STEST4: LVD bus */
    case 0x56: return s->ccntl0;
    case 0x57: return s->ccntl1;
    case 0x58:                                  /* SBDL: the MSG IN byte on the bus */
        return (s->sstat1 & PHASE_MASK) == PHASE_MI && s->msg_len ? s->msg[0] : 0;
    case 0x59: return 0;
    GET32(s->mmrs, 0xa0)
    GET32(s->mmws, 0xa4)
    GET32(s->sfs, 0xa8)
    GET32(s->drs, 0xac)
    GET32(s->sbms, 0xb0)
    GET32(s->dbms, 0xb4)
    GET32(s->dnad64, 0xb8)
    GET32(s->pmjad1, 0xc0)
    GET32(s->pmjad2, 0xc4)
    GET32(s->rbc, 0xc8)
    GET32(s->ua, 0xcc)
    GET32(s->ia, 0xd4)
    GET32(s->sbc, 0xd8)
    GET32(s->csbc, 0xdc)
    default:
        if (offset >= 0x5c && offset < 0xa0)    /* SCRATCHB - SCRATCHR */
            return (uint8_t)(s->scratch[(offset - 0x58) >> 2] >> ((offset & 3) * 8));
        return 0xFF;
    }
}

#define SET32(v, base) case base: case base + 1: case base + 2: case base + 3: { \
        unsigned sh = (offset - (base)) * 8; (v) = ((v) & ~(0xFFu << sh)) | ((uint32_t)val << sh); break; }
#define SET24(v, base) case base: case base + 1: case base + 2: { \
        unsigned sh = (offset - (base)) * 8; (v) = ((v) & ~(0xFFu << sh)) | ((uint32_t)val << sh); break; }

static void soft_reset(Lsi53c895a *s);

static void reg_writeb(Lsi53c895a *s, unsigned offset, uint8_t val) {
    switch (offset) {
    case 0x00: s->scntl0 = val; break;
    case 0x01:
        s->scntl1 = val & (uint8_t)~SCNTL1_SST;
        if (val & SCNTL1_RST) {
            if (!(s->sstat0 & SSTAT0_RST)) {   /* SCSI bus reset */
                for (unsigned i = 0; i < LSI_MAX_TARGETS; i++)
                    if (s->targets[i]) scsi_target_reset(s->targets[i]);
                s->connected_cmd = false;
                s->dma_len = 0;
                s->sstat0 |= SSTAT0_RST;
                script_scsi_interrupt(s, SIST0_RST, 0);
            }
        } else {
            s->sstat0 &= (uint8_t)~SSTAT0_RST;
        }
        break;
    case 0x02: s->scntl2 = val & (uint8_t)~(SCNTL2_WSR | SCNTL2_WSS); break;
    case 0x03: s->scntl3 = val; break;
    case 0x04: s->scid = val; break;
    case 0x05: s->sxfer = val; break;
    case 0x06: s->sdid = val & 0x0F; break;
    case 0x07: break;
    case 0x08: s->sfbr = val; break;            /* SCRIPTS register moves only */
    case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f:
        break;                                  /* read only; drivers write them anyway */
    SET32(s->dsa, 0x10)
    case 0x14:                                  /* ISTAT0 */
        s->istat0 = (uint8_t)((s->istat0 & 0x0F) | (val & 0xF0));
        if (val & ISTAT0_SRST) {
            soft_reset(s);
            return;
        }
        if (val & ISTAT0_ABRT)
            script_dma_interrupt(s, DSTAT_ABRT);
        if (val & ISTAT0_INTF) {
            s->istat0 &= (uint8_t)~ISTAT0_INTF;
            update_irq(s);
        }
        if (s->waiting == WAIT_RESELECT && (val & ISTAT0_SIGP)) {
            s->waiting = WAIT_NONE;
            s->dsp = s->dnad;
            execute_script(s);
        }
        break;
    case 0x15: break;                           /* ISTAT1 */
    case 0x16: s->mbox0 = val; break;
    case 0x17: s->mbox1 = val; break;
    case 0x18: break;
    case 0x1a: s->ctest2 = val & CTEST2_PCICIE; break;
    case 0x1b: s->ctest3 = val & 0x0F; break;
    SET32(s->temp, 0x1c)
    case 0x21: s->ctest4 = val; break;
    case 0x22: s->ctest5 = val; break;
    SET24(s->dbc, 0x24)
    SET32(s->dnad, 0x28)
    case 0x2c: case 0x2d: case 0x2e: case 0x2f: {
        unsigned sh = (offset - 0x2c) * 8;
        s->dsp = (s->dsp & ~(0xFFu << sh)) | ((uint32_t)val << sh);
        /* Writing the top byte starts SCRIPTS, unless in manual mode. */
        if (offset == 0x2f && !(s->dmode & DMODE_MAN) && !(s->istat1 & ISTAT1_SRUN))
            execute_script(s);
        break;
    }
    SET32(s->dsps, 0x30)
    SET32(s->scratch[0], 0x34)
    case 0x38: s->dmode = val; break;
    case 0x39: s->dien = val; update_irq(s); break;
    case 0x3a: s->sbr = val; break;
    case 0x3b:
        s->dcntl = val & (uint8_t)~(DCNTL_PFF | DCNTL_STD);
        if ((val & DCNTL_STD) && !(s->istat1 & ISTAT1_SRUN))
            execute_script(s);
        break;
    case 0x40: s->sien0 = val; update_irq(s); break;
    case 0x41: s->sien1 = val; update_irq(s); break;
    case 0x47: break;
    case 0x48: s->stime0 = val; break;
    case 0x49:                                  /* STIME1: the general purpose timer */
        if (val & 0x0F)
            script_scsi_interrupt(s, 0, SIST1_GEN);
        break;
    case 0x4a: s->respid0 = val; break;
    case 0x4b: s->respid1 = val; break;
    case 0x4d: s->stest1 = val; break;
    case 0x4e: s->stest2 = val; break;
    case 0x4f: s->stest3 = val; break;
    case 0x56: s->ccntl0 = val; break;
    case 0x57: s->ccntl1 = val; break;
    SET32(s->mmrs, 0xa0)
    SET32(s->mmws, 0xa4)
    SET32(s->sfs, 0xa8)
    SET32(s->drs, 0xac)
    SET32(s->sbms, 0xb0)
    SET32(s->dbms, 0xb4)
    SET32(s->dnad64, 0xb8)
    SET32(s->pmjad1, 0xc0)
    SET32(s->pmjad2, 0xc4)
    SET32(s->rbc, 0xc8)
    SET32(s->ua, 0xcc)
    SET32(s->ia, 0xd4)
    SET32(s->sbc, 0xd8)
    SET32(s->csbc, 0xdc)
    default:
        if (offset >= 0x5c && offset < 0xa0) {
            unsigned n = (offset - 0x58) >> 2, sh = (offset & 3) * 8;
            s->scratch[n] = (s->scratch[n] & ~(0xFFu << sh)) | ((uint32_t)val << sh);
        }
        break;
    }
}

/* ── Reset ─────────────────────────────────────────────────────────────── */

static void soft_reset(Lsi53c895a *s) {
    for (unsigned i = 0; i < LSI_MAX_TARGETS; i++)
        if (s->targets[i]) scsi_target_reset(s->targets[i]);
    s->carry = 0;
    s->status = 0;
    s->msg_action = MSG_ACTION_COMMAND;
    s->msg_len = 0;
    s->waiting = WAIT_NONE;
    s->current_lun = 0;
    s->select_tag = 0;
    s->connected_cmd = false;
    s->dma_len = 0;
    s->dsa = s->temp = s->dnad = s->dbc = 0;
    memset(s->scratch, 0, sizeof(s->scratch));
    s->istat0 = s->istat1 = 0;
    s->dcmd = 0x40;
    s->dstat = s->dien = s->sist0 = s->sist1 = s->sien0 = s->sien1 = 0;
    s->mbox0 = s->mbox1 = s->dfifo = 0;
    s->ctest2 = CTEST2_DACK;
    s->ctest3 = s->ctest4 = s->ctest5 = 0;
    s->ccntl0 = s->ccntl1 = 0;
    s->dsp = s->dsps = 0;
    s->dmode = s->dcntl = 0;
    s->scntl0 = 0xC0;
    s->scntl1 = s->scntl2 = s->scntl3 = 0;
    s->sstat0 = s->sstat1 = 0;
    s->scid = 7;
    s->sxfer = s->socl = s->sdid = s->ssid = s->sfbr = s->sbcl = 0;
    s->stest1 = s->stest2 = s->stest3 = 0;
    s->sidl = s->stime0 = 0;
    s->respid0 = 0x80;
    s->respid1 = 0;
    s->sbr = 0;
    s->mmrs = s->mmws = s->sfs = s->drs = s->sbms = s->dbms = s->dnad64 = 0;
    s->pmjad1 = s->pmjad2 = 0;
    s->rbc = s->ua = s->ia = s->sbc = s->csbc = s->adder = 0;
    update_irq(s);
}

void lsi53c895a_reset(Lsi53c895a *s) {
    memset(s->pci, 0, sizeof(s->pci));
    put16(s->pci + 0x00, LSI_VENDOR_ID);
    put16(s->pci + 0x02, LSI_DEVICE_ID);
    put16(s->pci + 0x06, 0x0200);               /* DEVSEL medium */
    s->pci[0x08] = 0x00;                        /* revision */
    s->pci[0x0b] = 0x01;                        /* mass storage: SCSI */
    s->pci[0x0d] = 0xFF;                        /* latency timer */
    put32(s->pci + 0x10, 0x00000001);           /* BAR0: I/O */
    put16(s->pci + 0x2c, LSI_VENDOR_ID);        /* subsystem */
    put16(s->pci + 0x2e, 0x1000);
    s->pci[0x3d] = 0x01;                        /* INTA# */
    s->pci[0x3e] = 0x11;                        /* MIN_GNT */
    s->pci[0x3f] = 0x40;                        /* MAX_LAT */
    memset(s->script_ram, 0, sizeof(s->script_ram));
    soft_reset(s);
}

void lsi53c895a_init(Lsi53c895a *s, const LsiWiring *w) {
    memset(s, 0, sizeof(*s));
    s->wiring = *w;
    lsi53c895a_reset(s);
}

void lsi53c895a_rebind(Lsi53c895a *s, const LsiWiring *w) {
    s->wiring = *w;
}

void lsi53c895a_assign(Lsi53c895a *s, uint32_t io, uint32_t mmio, uint32_t ram,
                       uint8_t irq_line) {
    if (io) put32(s->pci + 0x10, (io & ~(LSI_IO_SIZE - 1u)) | 1u);
    if (mmio) put32(s->pci + 0x14, mmio & ~(LSI_MMIO_SIZE - 1u));
    if (ram) put32(s->pci + 0x18, ram & ~(LSI_RAM_SIZE - 1u));
    s->pci[0x3c] = irq_line;
    put16(s->pci + 0x04, (uint16_t)(cfg16(s, 4) | CMD_IO | CMD_MEM | CMD_MASTER));
}

/* ── PCI function ──────────────────────────────────────────────────────── */

uint32_t lsi53c895a_cfg_read(const Lsi53c895a *s, unsigned reg, unsigned size) {
    uint32_t v = 0;
    for (unsigned i = 0; i < size && reg + i < 256; i++)
        v |= (uint32_t)s->pci[reg + i] << (8 * i);
    return v;
}

static void cfg_write_byte(Lsi53c895a *s, unsigned r, uint8_t b) {
    switch (r) {
    case 0x04: s->pci[r] = b & 0x47; break;     /* I/O, memory, master, parity */
    case 0x05: s->pci[r] = b & 0x01; break;     /* SERR# */
    case 0x06: break;
    case 0x07: s->pci[r] &= (uint8_t)~(b & 0xF9); break;   /* write one to clear */
    case 0x0c: case 0x0d: case 0x3c: s->pci[r] = b; break;
    case 0x10: s->pci[r] = 0x01; break;         /* I/O BAR: 256 bytes */
    case 0x11: case 0x12: case 0x13: s->pci[r] = b; break;
    case 0x14: s->pci[r] = 0x00; break;         /* register BAR: 1 KiB */
    case 0x15: s->pci[r] = b & 0xFC; break;
    case 0x16: case 0x17: s->pci[r] = b; break;
    case 0x18: s->pci[r] = 0x00; break;         /* RAM BAR: 8 KiB */
    case 0x19: s->pci[r] = b & 0xE0; break;
    case 0x1a: case 0x1b: s->pci[r] = b; break;
    default: break;                             /* read only */
    }
}

void lsi53c895a_cfg_write(Lsi53c895a *s, unsigned reg, unsigned size, uint32_t val) {
    for (unsigned i = 0; i < size && reg + i < 256; i++)
        cfg_write_byte(s, reg + i, (uint8_t)(val >> (8 * i)));
}

bool lsi53c895a_mem_claims(const Lsi53c895a *s, uint64_t addr) {
    uint32_t off;
    return own_window(s, addr, &off) != 0;
}

static uint64_t regs_access(Lsi53c895a *s, bool write, unsigned off, unsigned size, uint64_t val) {
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++) {
        unsigned r = (off + i) & 0xFF;
        if (write) reg_writeb(s, r, (uint8_t)(val >> (8 * i)));
        else       v |= (uint64_t)reg_readb(s, r) << (8 * i);
    }
    return v;
}

bool lsi53c895a_mem_access(Lsi53c895a *s, bool write, uint64_t addr, unsigned size, uint64_t *val) {
    uint32_t off;
    switch (own_window(s, addr, &off)) {
    case 1:
        if (write) regs_access(s, true, off, size, *val);
        else *val = regs_access(s, false, off, size, 0);
        return true;
    case 2:
        if (off + size > LSI_RAM_SIZE) return false;
        if (write) {
            for (unsigned i = 0; i < size; i++) s->script_ram[off + i] = (uint8_t)(*val >> (8 * i));
        } else {
            uint64_t v = 0;
            for (unsigned i = 0; i < size; i++) v |= (uint64_t)s->script_ram[off + i] << (8 * i);
            *val = v;
        }
        return true;
    default:
        return false;
    }
}

bool lsi53c895a_io_access(Lsi53c895a *s, bool write, uint16_t port, unsigned size, uint64_t *val) {
    if (!io_on(s) || port < io_base(s) || port >= io_base(s) + LSI_IO_SIZE)
        return false;
    unsigned off = port - io_base(s);
    if (write) regs_access(s, true, off, size, *val);
    else *val = regs_access(s, false, off, size, 0);
    return true;
}

static unsigned pci_windows_op(const void *d, PciWindow *w) {
    const Lsi53c895a *s = d;
    unsigned k = 0;
    if (io_on(s)) w[k++] = (PciWindow){ true, io_base(s), LSI_IO_SIZE };
    if (mem_on(s) && mmio_base(s)) w[k++] = (PciWindow){ false, mmio_base(s), LSI_MMIO_SIZE };
    if (mem_on(s) && ram_base(s)) w[k++] = (PciWindow){ false, ram_base(s), LSI_RAM_SIZE };
    return k;
}
static uint32_t pci_cfg_read_op(const void *d, unsigned reg, unsigned size) {
    return lsi53c895a_cfg_read(d, reg, size);
}
static void pci_cfg_write_op(void *d, unsigned reg, unsigned size, uint32_t val) {
    lsi53c895a_cfg_write(d, reg, size, val);
}
static bool pci_mem_claims_op(const void *d, uint64_t addr) {
    return lsi53c895a_mem_claims(d, addr);
}
static bool pci_mem_access_op(void *d, bool write, uint64_t addr, unsigned size, uint64_t *val) {
    return lsi53c895a_mem_access(d, write, addr, size, val);
}
static bool pci_io_access_op(void *d, bool write, uint16_t port, unsigned size, uint64_t *val) {
    return lsi53c895a_io_access(d, write, port, size, val);
}

const PciFunctionOps lsi53c895a_pci_ops = {
    .name = "lsi53c895a",
    .cfg_read = pci_cfg_read_op,
    .cfg_write = pci_cfg_write_op,
    .mem_claims = pci_mem_claims_op,
    .mem_access = pci_mem_access_op,
    .io_access = pci_io_access_op,
    .windows = pci_windows_op,
};
