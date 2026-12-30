#pragma once
/*
 * The IBM 5150's 8255 PPI as a core device (type "i8255-pc"): the plain
 * chip (ppi8255.h) and what the motherboard puts on its pins - ports
 * 0x60-0x63.
 *
 * Port A (in):  keyboard scan code, or DIP switch block SW1 when PB7 is set.
 * Port B (out): PB0 timer 2 gate, PB1 speaker data, PB2 selects what port C
 *               bits 0-3 show, PB3 cassette motor off, PB4/PB5 disable
 *               parity / I/O channel check, PB6 low holds the keyboard clock
 *               low (keyboard reset), PB7 clears the keyboard and selects SW1.
 * Port C (in):  PC0-3 SW2 switches 1-4 (PB2 set) or switch 5 on PC0 (PB2
 *               clear); PC4 cassette data in; PC5 timer 2 output; PC6 I/O
 *               channel check; PC7 RAM parity check.  With the cassette
 *               motor off, PC4 reads back timer 2 (the cassette wrap).
 *
 * The 5150 BIOS programs A-in/B-out/C-in (control 99h); reset leaves the
 * chip in that configuration too, so port B drives the board from power
 * on.  A mode write clears the outputs, as the chip does.  The keyboard
 * handshake driven by PB6/PB7 is the machine's job; it reads port B after
 * writes (i8255_pc_port_b()).
 *
 * Options: sw1, sw2 - the DIP switch blocks.  Lines: outputs pb0-pb7,
 * inputs pc4 (cassette data) and pc5 (timer 2's output).  Ports:
 * gemu_i8255_io, four bytes, ud = the device.  The keyboard interface puts
 * a scan code in with gemu_i8255_set_kbd().
 *
 * The IBM PCjr's (type "i8255-pcjr"): the same chip, which its BIOS sets
 * A and B out, C in (89h).  Port A is a latch only the BIOS reads back.
 * Port B: PB0 timer 2's gate, PB1 its sound to the beeper, PB2 text mode,
 * PB3 cassette motor off, PB4 the beeper off, PB5-6 the sound multiplexer
 * (00 the 8253, 01 the cassette, 10 the I/O channel, 11 the SN76496).
 * Port C: PC0 the keyboard's NMI latch, PC1 no modem, PC2 no diskette
 * adapter, PC3 no 64K memory and display expansion, PC4 cassette data in
 * (timer 2 wrapped back while the motor is off), PC5 timer 2's output, PC6
 * the keyboard's data, PC7 the keyboard cable (low: attached).
 *
 * Options: fdc, expansion, modem - what is fitted.  Lines: outputs pb0-pb7,
 * and what the board's gates make of port B: beeper (PB1 while the beeper
 * is on or the multiplexer takes the 8253) and sn76496 (the multiplexer on
 * the SN76496); inputs pc0 (the NMI latch), pc5 (timer 2's output), pc6
 * (the keyboard's data).  Ports: gemu_i8255_pcjr_io, four bytes.
 */
#include "controller/ppi8255.h"
#include "gemu/dev/device.h"
#include "gemu/dev/line.h"
#include "gemu/dev/space.h"

typedef struct {
    Ppi8255   chip;
    uint8_t   sw1;           /* SW1: floppy/8087/planar RAM/video/drives */
    uint8_t   sw2;           /* SW2: expansion RAM size in 32K blocks (bits 0-4) */
    uint8_t   kb_data;       /* keyboard shift register */
    bool      timer2_out;    /* PIT channel 2 output -> PC5 */
    bool      cassette_in;   /* cassette data -> PC4 */
    GemuLine *pb[8];
} I8255Pc;

extern const GemuDeviceType gemu_i8255_type;
extern const GemuHandlers   gemu_i8255_io;

I8255Pc *gemu_i8255(GemuDevice *d);
void     gemu_i8255_set_kbd(GemuDevice *d, uint8_t scan);
/* Port B's output latch. */
static inline uint8_t i8255_pc_port_b(const I8255Pc *p) { return p->chip.out[1]; }

typedef struct {
    Ppi8255   chip;
    bool      fdc, expansion, modem;           /* the options: what is fitted */
    bool      kb_latch, kb_data, timer2_out;   /* PC0, PC6, PC5 */
    GemuLine *pb[8];
    GemuLine *beeper, *sn76496;
} I8255Pcjr;

extern const GemuDeviceType gemu_i8255_pcjr_type;
extern const GemuHandlers   gemu_i8255_pcjr_io;
I8255Pcjr *gemu_i8255_pcjr(GemuDevice *d);
