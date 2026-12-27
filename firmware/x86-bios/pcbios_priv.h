#pragma once
/* GEMU's PC BIOS: its internals, shared by its files (not for machines).
 *   pcbios.c        the ROM image, the traps, POST, -boot, the boot menu,
 *                   INT 08h/11h/12h/14h/15h/17h/18h/19h/1Ah, the unexpected
 *                   interrupt
 *   pcbios_kbd.c    INT 09h and INT 16h: scan codes to characters
 *   pcbios_video.c  INT 10h for the MDA, Hercules, CGA, EGA and VGA
 *   pcbios_disk.c   INT 13h on diskette and hard disk images */
#include "pcbios.h"
#include <stdio.h>

/* ── The ROM (offsets in segment F000) ─────────────────────────────────────
 * IBM's fixed entry points, where software jumps or looks; the rest is
 * GEMU's.  The video tables below 4000h are the video option ROM's too
 * (at the same offsets in C000). */
#define ROM_POST        0xE05B  /* power-on self test, also the warm boot */
#define ROM_NMI         0xE2C3
#define ROM_INT19       0xE6F2
#define ROM_INT14       0xE739
#define ROM_INT16       0xE82E
#define ROM_INT09       0xE987
#define ROM_INT13       0xEC59
#define ROM_INT0E       0xEF57
#define ROM_DISKETTE_TABLE 0xEFC7  /* INT 1Eh */
#define ROM_INT17       0xEFD2
#define ROM_INT10       0xF065
#define ROM_VIDEO_TABLE 0xF0A4  /* INT 1Dh: the 6845 parameters */
#define ROM_INT12       0xF841
#define ROM_INT11       0xF84D
#define ROM_INT15       0xF859
#define ROM_FONT8_LOW   0xFA6E  /* the 8x8 font's characters 00h-7Fh */
#define ROM_INT1A       0xFE6E
#define ROM_INT08       0xFEA5
#define ROM_VECTORS     0xFEF3  /* IBM's table of INT 08h-1Fh's offsets */
#define ROM_D11         0xFF23  /* an unexpected interrupt */
#define ROM_IRET        0xFF53
#define ROM_INT05       0xFF54
#define ROM_RESET       0xFFF0
#define ROM_DATE        0xFFF5
#define ROM_MODEL       0xFFFE

#define ROM_FONT8       0x1300  /* all 256 8x8 characters (INT 43h, INT 1Fh) */
#define ROM_FONT8_HIGH  (ROM_FONT8 + 0x400)
#define ROM_FONT14      0x0400  /* the 8x14 font, 3584 bytes */
#define ROM_EGA_PARMS   0x1B00  /* the EGA's 23 64-byte mode entries */
#define ROM_EGA_SAVEPTR 0x2100  /* 40:A8's table: 7 far pointers */
#define ROM_FONT9_FIX   0x2120  /* 9x14 fix-ups: none (a lone 0) */
#define ROM_HD_TABLES   0x2200  /* INT 41h/46h: 16 bytes a hard disk */
#define ROM_INT18       0x2300
#define ROM_BANNER      0x2340
#define ROM_FONT16      0x2800  /* the VGA's 8x16 font, 4096 bytes */
#define ROM_VGA_PARMS   0x3800  /* the VGA's 29 64-byte mode entries (IBM's order) */
#define ROM_VGA_SAVEPTR 0x3F40  /* 40:A8's table for the VGA */
#define ROM_VGA_FUNC    0x3F60  /* INT 10h AH=1Bh's static functionality table */
/* The video option ROM's own (pcbios_configure_video_rom()) */
#define ROM_OPT_INIT    0x0003  /* called by POST */
#define ROM_OPT_NAME    0x0010
#define ROM_OPT_INT10   0x0040
#define ROM_COPYRIGHT   0x0000

/* The traps: FE FF nn. */
enum {
    T_POST = 0x01, T_OPTROM = 0x02, T_MENU = 0x03,
    T_INT05 = 0x05, T_INT08 = 0x08, T_INT09 = 0x09, T_PAUSE = 0x0A, T_D11 = 0x0B,
    T_INT0E = 0x0E, T_INT10 = 0x10, T_INT11 = 0x11, T_INT12 = 0x12, T_INT13 = 0x13,
    T_INT14 = 0x14, T_INT15 = 0x15, T_INT16 = 0x16, T_INT17 = 0x17, T_INT18 = 0x18,
    T_INT19 = 0x19, T_INT1A = 0x1A,
    T_VINIT = 0x20,         /* the video option ROM's initialisation */
};

/* The BIOS data area (segment 40h) - the offsets software knows. */
#define BDA 0x400u
enum {
    BDA_COM = 0x00, BDA_LPT = 0x08, BDA_EQUIP = 0x10, BDA_MEM = 0x13,
    BDA_KBFLAG = 0x17, BDA_KBFLAG1 = 0x18, BDA_ALTNUM = 0x19,
    BDA_KBHEAD = 0x1A, BDA_KBTAIL = 0x1C, BDA_KBBUF = 0x1E,
    BDA_SEEK = 0x3E, BDA_MOTOR = 0x3F, BDA_MOTOR_COUNT = 0x40, BDA_DISK_STATUS = 0x41,
    BDA_MODE = 0x49, BDA_COLS = 0x4A, BDA_PAGE_SIZE = 0x4C, BDA_PAGE_START = 0x4E,
    BDA_CURSOR = 0x50, BDA_CURSOR_TYPE = 0x60, BDA_PAGE = 0x62, BDA_CRTC = 0x63,
    BDA_MODE_REG = 0x65, BDA_PALETTE = 0x66,
    BDA_INTR_FLAG = 0x6B, BDA_TICKS = 0x6C, BDA_MIDNIGHT = 0x70, BDA_BREAK = 0x71,
    BDA_RESET_FLAG = 0x72, BDA_HD_STATUS = 0x74, BDA_HD_COUNT = 0x75,
    BDA_LPT_TIMEOUT = 0x78, BDA_COM_TIMEOUT = 0x7C,
    BDA_KBSTART = 0x80, BDA_KBEND = 0x82,
    BDA_ROWS = 0x84, BDA_CHAR_HEIGHT = 0x85, BDA_EGA_INFO = 0x87, BDA_EGA_SWITCHES = 0x88,
    BDA_VGA_FLAGS = 0x89, BDA_DCC = 0x8A,
    BDA_SAVE_PTR = 0xA8,
};

#define TICKS_PER_DAY 0x1800B0u

/* What survives a snapshot besides the guest's memory. */
typedef struct {
    uint8_t  phase;         /* POST's last steps: the menu, its countdown */
    uint8_t  once_used;     /* -boot once= has had its boot */
    int8_t   choice;        /* the boot menu's pick (index in the menu), -1: none */
    uint8_t  menu_count;
    uint32_t deadline;      /* the tick count a wait ends at */
    uint32_t beep_off;      /* INT 08h stops the speaker at this tick (0: on its own) */
    uint32_t retries;       /* a serial wait's count */
    uint16_t opt_seg;       /* the option ROM scan's next segment */
    uint8_t  pad[2];
} PcBiosSaved;

struct PcBios {
    PcBiosConfig cfg;
    X86Cpu      *cpu;
    uint16_t     seg;           /* the ROM's segment: F000h, or C000h for the video ROM */
    bool         video_rom;     /* the video option ROM alone */
    uint8_t      rom[PCBIOS_ROM_SIZE];
    /* -boot */
    char         order[17], once[17];
    bool         menu, strict;
    long         reboot_ms, splash_ms;
    /* the hard disks' geometry, from their images */
    struct { uint32_t cyls, heads, spt; uint64_t sectors; } hd[PCBIOS_MAX_HARD_DISKS];
    int          n_hd;
    PcBiosSaved  st;
};

/* ── The guest, from the host ──────────────────────────────────────────── */

static inline uint8_t rd8(PcBios *b, uint32_t a) {
    return b->cpu->mem_read8(a & 0xFFFFFu, b->cpu->bus_ud);
}
static inline void wr8(PcBios *b, uint32_t a, uint8_t v) {
    b->cpu->mem_write8(a & 0xFFFFFu, v, b->cpu->bus_ud);
}
static inline uint16_t rd16(PcBios *b, uint32_t a) {
    return (uint16_t)(rd8(b, a) | rd8(b, a + 1) << 8);
}
static inline void wr16(PcBios *b, uint32_t a, uint16_t v) {
    wr8(b, a, (uint8_t)v);
    wr8(b, a + 1, (uint8_t)(v >> 8));
}
static inline uint32_t rd32(PcBios *b, uint32_t a) {
    return rd16(b, a) | (uint32_t)rd16(b, a + 2) << 16;
}
static inline void wr32(PcBios *b, uint32_t a, uint32_t v) {
    wr16(b, a, (uint16_t)v);
    wr16(b, a + 2, (uint16_t)(v >> 16));
}
static inline uint8_t inb(PcBios *b, uint16_t p) { return b->cpu->io_read8(p, b->cpu->bus_ud); }
static inline void outb(PcBios *b, uint16_t p, uint8_t v) { b->cpu->io_write8(p, v, b->cpu->bus_ud); }

static inline uint8_t bda8(PcBios *b, unsigned o)              { return rd8(b, BDA + o); }
static inline uint16_t bda16(PcBios *b, unsigned o)            { return rd16(b, BDA + o); }
static inline void bda_w8(PcBios *b, unsigned o, uint8_t v)    { wr8(b, BDA + o, v); }
static inline void bda_w16(PcBios *b, unsigned o, uint16_t v)  { wr16(b, BDA + o, v); }

static inline uint32_t lin(uint16_t seg, uint16_t off) { return ((uint32_t)seg << 4) + off; }

/* The registers' halves. */
#define AH(c) ((c)->ax.b.hi)
#define AL(c) ((c)->ax.b.lo)
#define BH(c) ((c)->bx.b.hi)
#define BL(c) ((c)->bx.b.lo)
#define CH(c) ((c)->cx.b.hi)
#define CL(c) ((c)->cx.b.lo)
#define DH(c) ((c)->dx.b.hi)
#define DL(c) ((c)->dx.b.lo)

/* The flags the INT pushed: a stub's service returns CF and ZF in them
 * (the stub's IRET pops them).  The stubs push nothing before the trap. */
void pcbios_ret_flag(PcBios *b, uint16_t flag, bool set);
/* Have the CPU do INT n, returning to where it is now. */
void pcbios_soft_int(PcBios *b, uint8_t n);
/* Run this trap again once an interrupt has come (the guest waits in HLT
 * with interrupts on). */
void pcbios_wait(PcBios *b);
uint32_t pcbios_ticks(PcBios *b);
void pcbios_beep(PcBios *b);

/* ── The parts ──────────────────────────────────────────────────────────── */

/* pcbios_kbd.c */
void pcbios_int09(PcBios *b);
void pcbios_pause(PcBios *b);
void pcbios_int16(PcBios *b);
/* The next key in the buffer (scan << 8 | ASCII), taking it; -1: none. */
int  pcbios_key_get(PcBios *b);

/* pcbios_video.c */
void pcbios_video_rom(PcBios *b);   /* the tables and fonts in the ROM */
void pcbios_video_rom_init(PcBios *b);  /* the video option ROM's POST: vectors, then init */
void pcbios_video_init(PcBios *b);  /* POST: the adapters, the start mode */
void pcbios_int10(PcBios *b);
void pcbios_putc(PcBios *b, char ch);           /* teletype on the active page */
void pcbios_puts(PcBios *b, const char *s);
void pcbios_printf(PcBios *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* pcbios_disk.c */
void pcbios_disk_init(PcBios *b);   /* POST: the BDA, INT 41h/46h tables */
void pcbios_disk_rom(PcBios *b);
void pcbios_int13(PcBios *b);
void pcbios_hd_geometry(PcBios *b);
/* Read sector 0 of BIOS drive dl to 0000:7C00; 0 or an INT 13h status. */
int  pcbios_read_boot_sector(PcBios *b, uint8_t dl);
bool pcbios_floppy_inserted(PcBios *b, int unit);
