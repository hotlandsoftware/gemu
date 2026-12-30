#pragma once
/* The IBM PCjr's board, shared by its files: machine_ibmpcjr.c (the board:
 * memory, ports, the chips, their clocking, lifecycle) and the parts here -
 * pcjr_kbd.c (the NMI register at A0h and the serial keyboard: its bits on
 * PC6, the host's keys, sendkey) and pcjr_fdc.c (the diskette adapter's
 * control register at F2h and its watchdog).  The chips are devices of
 * their own: the 8259, 8253, the PCjr's 8255 (i8255-pcjr), the SN76496,
 * the Video Gate Array (pcjr-video), the uPD765 and the 8250. */
#include "ibmpcjr.h"
#include "x86_run.h"
#include "controller/i8259.h"
#include "serial/ins8250.h"
#include "storage/upd765.h"
#include "timer/i8253.h"
#include "gemu/audio_out.h"
#include "gemu/dev/device.h"
#include "gemu/dev/line.h"
#include "gemu/dev/space.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include <stdbool.h>
#include <stdint.h>

#define PCJR_CPU_HZ   4772727u              /* 14.31818 MHz / 3 */
#define PCJR_PIT_HZ   ((PCJR_CPU_HZ + 2) / 4)

#define PCJR_ROM_SIZE 0x10000u             /* F0000h-FFFFFh: BIOS and Cassette BASIC */
#define PCJR_IOLOG_N  128

struct PcjrState {
    X86Cpu   cpu;
    X86Run   run;             /* the 8088 on the scheduler, the chips caught up lazily */
    uint64_t cycles;          /* CPU clocks since power-on */
    unsigned pit_phase;       /* CPU clocks not yet turned into PIT clocks */
    uint8_t *ram;
    uint32_t ram_size;
    uint8_t  rom[PCJR_ROM_SIZE];
    uint8_t  font[2048];
    bool     font_rom;        /* the character generator ROM (else GEMU's CGA font) */

    GemuMachine  *machine;
    GemuSpace    *io;
    GemuDevice   *dev_pic, *dev_pit, *dev_ppi, *dev_sound, *dev_video, *dev_fdc, *dev_com;
    I8259   *pic;
    I8253   *pit;
    Upd765  *fdc;
    Ins8250 *com;
    bool     has_fdc;
    GemuDrive *floppy;

    /* A0h (pcjr_kbd.c): 80 NMI enable, 40 IR test, 20 PIT 1 from PIT 0,
     * 10 video HRQ off; the keyboard's start bit latched until A0h is read */
    uint8_t   nmi_reg;
    bool      nmi_latch;
    bool      nmi_line;
    GemuLine *nmi_latch_out;  /* to the 8255's PC0 */

    /* the keyboard (pcjr_kbd.c): scan codes waiting, and the one on the line */
    uint8_t   kbq[256];
    int       kbq_len;
    bool      tx_active;
    uint8_t   tx_byte;
    uint64_t  tx_start;
    uint64_t  kb_next_at;
    bool      key_down[128];
    GemuLine *kb_data;        /* to the 8255's PC6 */

    /* F2h (pcjr_fdc.c): 80 not reset, 40 watchdog strobe, 20 watchdog
     * enable, 01 drive 0's motor; the watchdog */
    uint8_t   fdc_ctl;
    uint64_t  wd_at;          /* when the watchdog fires (0: not running) */
    bool      wd_fired;
    GemuLine *wd_irq;

    struct { uint16_t port; bool write; } iolog[PCJR_IOLOG_N];
    int       iolog_n;

    /* The 8088 samples INTR at the end of an instruction, before an OUT's
     * write reaches the 8259: a request that write lets through (an
     * unmask, an EOI) is taken after the next instruction.  POST relies on
     * it (unmasking IRQ 5, then clearing the flag its handler sets).  The
     * instruction count of the last write to the 8259. */
    uint64_t pic_write_insn;

    GemuMonitor  *monitor;
    GemuDisplay  *display;
    GemuAudioOut *audio;
    bool halted_for_debug;
};

/* A board part's machine (its priv holds the PcjrState pointer). */
static inline PcjrState *pcjr_of(GemuDevice *d) { return *(PcjrState **)d->priv; }

/* ── The NMI register and the keyboard (pcjr_kbd.c) ── */

extern const GemuHandlers   pcjr_nmi_io;          /* A0h */
extern const GemuDeviceType pcjr_kbd_type;        /* "pcjr-keyboard" */
void pcjr_nmi_state(PcjrState *s, GemuDevice *board);   /* the board's: A0h and the latch */
void pcjr_nmi_reset(PcjrState *s);
void pcjr_nmi_post_load(PcjrState *s);
void pcjr_kb_service(PcjrState *s);
uint64_t pcjr_kb_quiet(const PcjrState *s);      /* CPU clocks before the keyboard acts */
void pcjr_kb_scan(PcjrState *s);
GemuMonCmd pcjr_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud);

/* ── The diskette adapter's control register and watchdog (pcjr_fdc.c) ── */

extern const GemuHandlers   pcjr_fdc_ctl_io;      /* F2h */
extern const GemuDeviceType pcjr_fdc_ctl_type;    /* "pcjr-diskette-control" */
void pcjr_fdc_ctl_service(PcjrState *s);
uint64_t pcjr_fdc_ctl_quiet(const PcjrState *s);
