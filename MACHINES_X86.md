# X86 machines emulated by GEMU

## CPUs

| Name | Full name | Status | Notes |
|------|-----------|--------|-------|
| `8086` | Intel 8086 | imperfect | full instruction set incl. undocumented aliases; instruction-table timing, no prefetch queue |
| `8088` | Intel 8088 | imperfect | as 8086, plus the 8-bit bus's extra cycles per word access |

## Math coprocessor

`-device 8087` fits an Intel 8087 in the socket beside the 8088 (on the
ibm5150 SW1-2 then says so; the generic-8086 has one unless `-nodefaults`).
It takes the ESC instructions (D8h-DFh) from the CPU's stream, runs them
while the CPU carries on, and the CPU's `WAIT` waits for it: each
instruction takes its typical time from the 8087 data sheet, so a `WAIT`
after `FDIV` costs about 200 clocks.

- Exact arithmetic: add, subtract, multiply, divide, square root,
  remainder, scale, round, and the loads and stores of every memory format
  (16/32/64-bit integers, short/long/temporary real, 18-digit packed
  decimal) are computed without loss and rounded once, to the precision
  (24/53/64 bits) and rounding the control word asks for; denormals,
  overflow and underflow (with the exponent wrapped by 24576 when unmasked)
  as the chip.
- What makes it an 8087: projective infinity by default (+inf and -inf
  are one, compare equal, and a comparison with a finite number is
  invalid; `IC=1` for affine), one kind of NaN (any NaN operand is an
  invalid operation), the interrupt-enable mask with `FENI`/`FDISI`, 20-bit
  physical instruction and operand pointers in `FSTENV`/`FSAVE`, and the
  8087's instruction set (none of the 80287's `FSTSW AX` and `FSETPM`, nor
  the 80387's additions).
- Unmasked exceptions raise its INT pin, wired as on the PC to the 8088's
  NMI through the mask at port A0h (both BIOSes leave NMI on), so a
  program's INT 2 handler sees them.
- Not exact: the transcendentals (`FPTAN`, `FPATAN`, `F2XM1`, `FYL2X`,
  `FYL2XP1`) are computed with the host's `long double` (the 8087's own
  format on x86 hosts) and can differ from the chip's microcode in the last
  bit; outside the 8087's stated operand ranges they give the mathematical
  result where the chip's is undefined.  Denormal and unnormal operands are
  used at their value, as the 80387 does, where the 8087 can carry
  unnormal results through; the status word's busy bit always reads 0.

`info board/fpu` in the monitor shows its registers.

## Machines

| Name | Full name | Status | Notes |
|------|-----------|--------|-------|
| `ibm5150` | IBM 5150 (1981) | imperfect | boots the 19OCT81 BIOS from diskette or into Cassette BASIC; CGA, MDA (`-vga mda`), Hercules (`-vga hercules`), EGA (`-vga ega`) or VGA (`-vga std`), or a colour and a monochrome card on two monitors (`-device`), keyboard, speaker, floppy drives, IBM Fixed Disk Adapter (`-device ibm-fixed-disk`), serial ports and the Microsoft Mouse (`-device msmouse`), the 8087 (`-device 8087`), the AdLib, the Sound Blaster 1.0-2.0 and the Game Blaster (`-device adlib|sb|sb2.0|cms`, or `-soundhw`), the NE1000 network card (`-device ne1000`, `-nic`), option ROM boards (`-device isarom`); `savevm`/`loadvm`. No cassette, printer yet |
| `generic-8086` | Generic IBM PC-compatible (1982) | imperfect | the 5150's board on GEMU's own BIOS ("GEMU Generic 8086 BIOS", no ROM needed): 640K by default, boots by `-boot` like SeaBIOS with a boot menu, serves `-hda`..`-hdd` without an adapter card; an 8087; CGA, MDA, Hercules, EGA or VGA, or two monitors; the 5150's cards. No ROM BASIC, real-time clock, printer or CD-ROM |
| `ibmpcjr` | IBM PCjr (1984) | imperfect | boots DOS 3.30 from diskette or Cassette BASIC 1.20; 64K or 128K, the Video Gate Array (every PCjr mode, 16 colours, 32K graphics), the infrared keyboard as if on its cable, the SN76496 and the beeper, one diskette drive on the non-DMA controller, the serial port; `savevm`/`loadvm`. No cartridges, cassette, joysticks, light pen, internal modem or sidecars |

## IBM 5150 hardware

| Chip | Status |
|------|--------|
| 8253 PIT | all six modes, gates, latching; IRQ0, DRAM refresh and speaker wired up |
| 8259 PIC | edge/level triggering, masking, EOI, auto-EOI, IRR/ISR/poll reads |
| 8237 DMA | registers and page registers; channel 0 refresh cycles; channels 2 (diskette) and 3 (fixed disk) |
| 8255 PPI | 5150 wiring: SW1/SW2 DIP switches, keyboard handshake and reset, speaker |
| CGA | 40/80-column text, 320x200 4-color, 640x200 2-color; retrace timing |
| MDA | 80x25 monochrome text in 9x14 cells (720x350, 4:3); monitor phosphor `-vga mda,phosphor=green|amber|white` (default green, the IBM 5151); underline/intense/reverse/blink attributes; 50 Hz timing |
| Hercules | MDA-compatible text plus 720x348 graphics; 64K in two pages (the second at B8000 only when 3BFh enables it), configuration switch, vertical retrace in status bit 7; timing from the CRTC (9 or 16 dots per character), so graphics mode runs at ~50.9 Hz; same phosphors as the MDA |
| EGA | IBM Enhanced Graphics Adapter running its own BIOS (the 10/27/82 BIOS starts it): text in 8x8 (200-line) or 8x14/9x14 (350-line) cells with loadable fonts, the CGA's graphics modes, 16-colour planar graphics; 64K-256K (`memory=`); write modes 0-2, read modes 0-1, latches, rotate/logic ops, bit mask; panning, line compare, split fonts; the vertical interrupt on IRQ2; the diagnostic feedback bits its self-test reads; timing from the CRTC at 14.318/16.257 MHz. `monitor=ecd` (5154, 64 colours in 350-line modes, the default), `cd` (5153) or `mono` (5151, mode 7) |
| VGA | `-vga std`: the EGA grown into a VGA, as an 8-bit ISA card (like IBM's PS/2 Display Adapter) with GEMU's own video BIOS: 256K; every register readable; the DAC (256 of 262144 colours, pixel mask); 9x16 text in 720x400, 640x480 in 16 colours, 320x200 in 256 (chain 4, doubleword addressing); write mode 3, the colour select register, eight font maps, the CRTC's tenth bits and write protect, double scan, the cursor's off bit; timing at 25.175/28.322 MHz (70 Hz in 400 lines, 60 in 480) |
| NE1000 | Novell's 8-bit Ethernet card: a DP8390 (all three register pages, remote DMA, receive ring with header and FCS, physical/broadcast/multicast-hash/promiscuous filtering, tally counters, loopback through the FIFO) with 8K of buffer RAM and the station address PROM; frames at 10 Mbit/s pace; `base=` 300h-360h, `irq=` 2-5 |
| uPD765 FDC | diskette adapter with up to 4 drives via `-drive if=floppy` / `-fda` (see docs/drive.md); DMA channel 2, IRQ6. Without any, drive A: is there and empty (as QEMU's PC has an empty `floppy0`), so a diskette can be inserted later with `change floppy0 FILE` or Blocks → Change...; `-nodefaults` leaves the adapter out |
| INS8250 UART | asynchronous communications adapter: COM1 (3F8h, IRQ4) / COM2 (2F8h, IRQ3), all registers, interrupts through OUT2, loopback, character timing from the divisor |
| Fixed disk adapter | IBM's Xebec card: two drives via `-hda` / `-hdb`, ports 320h-323h, ROM at C8000h, DMA channel 3, IRQ5; the adapter's command set, drive timing (below) |

The DIP switches follow `-m` (64K default). The 19OCT81 BIOS can use up to
544K, but POST's memory test then takes about 50 seconds; Cassette BASIC
only uses 64K either way.

```
./bin/gemu -M ibm5150 -rom roms/
```

GEMU sets the motherboard's DIP switches from the configuration: memory
from `-m`, the display from `-vga`, the diskette drives from `-fda`/`-drive`.
`-M ibm5150,KEY=VALUE,...` sets them differently, as you would on the
board. The BIOS reads them at power-on.

| Option | Switches | Effect |
|--------|----------|--------|
| `floppy=on\|off` | SW1-1 | diskette drives installed; off, POST skips them and boots Cassette BASIC |
| `floppies=1-4` | SW1-7/8 | number of diskette drives; drives you haven't given are added empty |
| `display=none\|cga40\|cga80\|mono` | SW1-5/6 | the display POST starts on: `cga40` boots in 40 columns |
| `ram-switch=SIZE` | SW1-3/4, SW2 | memory the switches claim, 16K-544K, while `-m` stays what's fitted. Less makes POST faster; more fails POST's memory test |
| `fpu=on\|off` | SW1-2 | an 8087 fitted; by default as `-device 8087` is given. On without one, software that trusts the switch gets nonsense: nothing runs its ESC instructions |

```
./bin/gemu -M ibm5150,display=cga40,floppies=2 -rom roms/ -fda dos.img
```

Two monitors: like the real machine, the 5150 can have a CGA and an MDA at
once - they use different memory (B8000 vs B0000) and ports (3Dx vs 3Bx).
`-vga` picks the primary card (the DIP switches, so POST starts on it) and
`-device` adds the other:

```
./bin/gemu -M ibm5150 -rom roms/ -vga cga -device mda,phosphor=amber
```

The monochrome card can also be a Hercules Graphics Card (`-vga hercules` or
`-device hercules`, with the same `phosphor=` option).  It's an MDA until a
program enables graphics through its configuration port; with the second
page enabled it also decodes B8000, where it collides with a CGA, as on
real hardware (GEMU sends writes to both cards and returns the CGA's
reads).  The MDA and the Hercules share ports, so only one fits.

The EGA (`-vga ega`) needs its BIOS ROM, IBM 6277356
(`ibm_6277356_ega_card_u44_27128.bin`, 16K) in the ROM set or a `-rom`
directory, and the 10/27/82 motherboard BIOS: that one looks for a video
ROM at C0000h at POST, which the earlier ones don't. The DIP switches then
say "no display" and the EGA's BIOS takes over. Its own switches follow
`monitor=`: an Enhanced Color Display (`ecd`, the default) gives 80x25 text
in 8x14 cells and 640x350 in 16 of 64 colours; a Color Display (`cd`) the
CGA's 200-line modes; a monochrome display (`mono`) MDA text on ports 3Bx.
The window follows the mode, at 4:3. An EGA can be the colour card beside
an MDA or Hercules, or with `monitor=mono` the monochrome one beside a CGA:

```
./bin/gemu -M ibm5150 -rom roms/ -vga ega -device mda
./bin/gemu -M ibm5150 -rom roms/ -vga ega,monitor=mono,memory=64K -device cga
```

The VGA (`-vga std`) needs no ROM: GEMU's video BIOS is its option ROM at
C0000h (16K, ROMless like the generic-8086's BIOS), which the 10/27/82
BIOS starts as it starts the EGA's; the earlier BIOSes don't, and leave
the screen dark. The switches say "no display", as for the EGA. Its BIOS
is the generic-8086's INT 10h with the VGA's modes and services (below),
and it serves an MDA or Hercules card beside it:

```
./bin/gemu -M ibm5150 -rom roms/ -vga std -device mda
```

The window shows one monitor at a time: **View → Monitor 1 / Monitor 2**, or
Ctrl+Alt+1 / Ctrl+Alt+2 as in QEMU.  **View → Detach ... to new window** puts
the current monitor in a window of its own, so both are on screen at once;
close that window (or View → Close ... window) to bring it back.  DOS's `MODE MONO` / `MODE CO80` move the
console between them.

## Hard disks

The 5150's own BIOS has no hard disk support: from the 10/27/82 revision it
runs adapter ROMs, and the IBM Fixed Disk Adapter's ROM adds the disk to
INT 13h and boots from it.  `-device ibm-fixed-disk` fits the card, `-hda`
and `-hdb` are its two drives, and `-rom roms/ibm5150` finds its ROM:
5000059 (the original, preferred) or 59X7291 (1985); `romfile=FILE` picks
one.  The older BIOSes never run the ROM, and GEMU warns about them.

The card's jumpers choose each drive's type from a table of four in the
ROM, and GEMU sets them from the image's size (17 sectors of 512 bytes per
track):

| ROM | Type 0 | Type 1 | Type 2 | Type 3 |
|-----|--------|--------|--------|--------|
| 5000059 | 153x4, 5,326,848 bytes | 375x8, 26,112,000 | 306x6, 15,980,544 | 306x4, 10,653,696 |
| 59X7291 | 306x4, 10,653,696 | 612x4, 21,307,392 | 615x4, 21,411,840 | 306x8, 21,307,392 |

`type0=N` / `type1=N` pick between two types of the same size.  The card's
other jumpers are `irq=5|2` (IBM's ROM only works with 5, its default) and
`rom=off`, which takes the ROM off the bus; the drive types still come from
its table.  To set up
a new disk, make an empty image of one of these sizes, then boot DOS from a
diskette and run FDISK and `FORMAT C: /S`:

```
truncate -s 10653696 hd.img
./bin/gemu -M ibm5150 -rom roms/ibm5150 -m 640K -device ibm-fixed-disk \
    -hda hd.img -fda dos330/DISK01.IMG
```

Once it's formatted, leave out `-fda` and the PC boots from the hard disk.
The drives run at real speed: 3600 rpm, with sectors where the interleave put
them (`interleave=N`, default 6 as IBM formatted these drives; a low-level
format sets it), and seeks of 3 ms plus 0.66 ms a cylinder, as the ST-412's
are.  FORMAT's surface check of a 10 MB disk takes about three minutes, as
it did on an XT.  On a cold boot the ROM sets the BIOS clock ahead by about
23 s while it waits for a second drive, so DOS's time starts there.

## Mouse

`-device msmouse` connects a Microsoft serial mouse, with the serial adapter
it plugs into, on COM1 (`-device msmouse,port=com2` for COM2).  It's the
mouse Windows 1.01 Setup calls "Microsoft Mouse (Bus/Serial)", and the
serial mouse DOS mouse drivers find.  The mouse runs on the power it draws
from DTR and RTS, answers 'M' when they come up, and reports in
three-byte packets at 1200 baud.

Click the window to capture the host mouse; Ctrl+Alt+G (as in QEMU) or
Ctrl+middle-click releases it.
The monitor's `mouse_move DX DY` and `mouse_button STATE` (1 left, 4 right)
work as in QEMU.

## Sound

The speaker, and sound cards from 86Box (through GEMU's 86Box layer,
`compat/86box`), all mixed to the same output:

- `-device adlib`: the AdLib Music Synthesizer Card, an OPL2 (YM3812) at
  388h-389h (the Nuked OPL2 core).
- `-device sb2.0`, `sb1.5` or `sb`: the Sound Blaster 2.0, 1.5 or 1.0 -
  the DSP (2.01 or 1.05: 8-bit digitised sound by DMA on channel 1,
  auto-init on the 2.0) and an OPL2, at `base=` 220h (210h-260h)
  on `irq=` 5 (the 2.0) or 7 (the others); the 1.0 has the Game Blaster's
  two SAA1099s too (`cms=on` on the 1.5 and 2.0).
- `-device cms`: the Creative Music System / Game Blaster, two Philips
  SAA1099s at `base=` 220h.

`-soundhw sb,adlib` adds cards by name with their defaults, as QEMU does
(`-M ibm5150 -soundhw ?` lists them); `-device NAME,key=value` sets their
options.

`wavcapture FILE` in the monitor records the lot.

## Network

`-device ne1000` fits a Novell NE1000, the 8-bit Ethernet card, plugged
into a QEMU-style `-netdev` (`user`: NAT with DHCP and DNS, when built with
libslirp; `tap`; `wss`: an Ethernet-over-WebSocket relay). It needs no ROM: the PROM on the card only holds its MAC
address (`mac=`, default 52:54:00:12:34:56), and its boot ROM socket is left
empty. The 5150 has no network card unless one is asked for.

```
./bin/gemu -M ibm5150 -rom roms/ -m 640K -fda dos.img -nic user,model=ne1000
./bin/gemu -M ibm5150 -rom roms/ -netdev user,id=n0 \
           -device ne1000,netdev=n0,base=0x320,irq=5,mac=02:00:00:00:00:01
```

`base=` (300h, 320h, 340h or 360h) and `irq=` (3, 2, 4 or 5) are the card's
jumpers; 320h is free unless the fixed disk adapter is fitted. In DOS, the
Crynwr packet driver `NE1000 0x60 3 0x300` (software interrupt, IRQ, base)
finds it, and mTCP's DHCP, PING, HTGET and the rest work through it with
user-mode networking. A second card needs another base and IRQ; it appears
as `isa/ne1000-2`. `info isa/ne1000` shows its registers and frame counts,
`info network` the backend, `set_link ne1000.0 off` pulls the cable.

At 4.77 MHz the 8088 takes about 12 ms to copy a full frame out of the card,
ten times as long as the frame takes on the wire, and the 8K buffer holds
four. A burst of more than that loses frames, as it did on a real XT; TCP
recovers, slowly with some stacks (mTCP behind user-mode networking stalls
on its retransmit timer after a loss, so big downloads crawl).

## Generic PC

`-M generic-8086` is an IBM-compatible PC of about 1982 that isn't any one
model: the 5150's board (8088, PIT, PIC, DMA, PPI, keyboard, speaker,
diskette adapter and slots) running GEMU's own BIOS, "GEMU Generic 8086
BIOS" (firmware/x86-bios), so it needs no ROM at all.  640K by default
(`-m` 32K-640K), an 8087 (`-nodefaults` leaves it out, along with the
empty diskette drive), the XT's model byte (FEh).

```
./bin/gemu -M generic-8086 -fda dos.img
./bin/gemu -M generic-8086 -vga ega -hda dos.vhd -boot c
```

The BIOS's services run in GEMU (in the ROM, each is a 3-byte trap the
8088 doesn't otherwise use), with the IBM entry points and tables where
software looks for them (F000:E05B, the diskette and video parameters, the
8x8 font at F000:FA6E, INT 1Fh and INT 43h fonts).  It keeps its state in
the BIOS data area, as IBM's does:

| Service | Status |
|---------|--------|
| POST | the chips, vectors and data area; option ROMs at C0000h-EFFFFh (55 AAh, length, checksum: an `isarom` card's); the banner and memory; Ctrl+Alt+Del's warm boot |
| INT 08h/1Ah | the tick count and midnight flag, INT 1Ch; no real-time clock (functions 2-7 return CF) |
| INT 09h/16h | the 83-key keyboard's characters, shift and lock states, Alt+keypad codes, Pause, Ctrl+Break, Shift+PrtSc; functions 00h-02h and 05h |
| INT 10h | modes 0-7 on the CGA, MDA and Hercules (its text mode; its graphics are the program's), 0-7 and 0Dh-10h on the EGA from the IBM EGA's register values, 0-7 (in 400 lines) and 0Dh-13h on the VGA from the IBM VGA's, with its default DAC colours; cursor, pages, scrolling, characters and pixels in every mode, teletype, palettes; the EGA's functions 10h (palette), 11h (fonts, 43 lines with the 8x8 font), 12h BL=10h (its configuration) and 13h; the VGA's 10h DAC functions (07h-09h, 10h, 12h, 13h, 15h, 17h-1Bh), 11h's 8x16 font (04h, 14h, 24h, 30h), 12h BL=10h and 30h-36h, 1Ah and 1Bh |
| INT 13h | the images themselves, no controller: diskettes (geometry from the image's size, 160K-2.88M; read, write, verify, format, parameters, drive type - no change line, as an XT) and hard disks 80h-83h (geometry from the partition table, else 16 heads x 63 sectors as SeaBIOS translates; the extensions' LBA calls 41h-48h) |
| INT 11h/12h/14h/15h | equipment, memory, the serial ports (8250s on `-device msmouse`'s adapter), no AT services (86h) |
| INT 17h/05h | no printer: nothing printed |
| INT 18h | no ROM BASIC: "No bootable device." |

`-boot` takes QEMU's options: `[order=]DRIVES` (`a`, `b` the diskettes, `c`
the first hard disk; default `ac`), `once=DRIVES` (the first boot only),
`menu=on|off`, `strict=on|off` (off: the other drives after the listed
ones), `reboot-timeout=MS` (after "No bootable device.", reboot; -1, the
default, waits for Ctrl+Alt+Del) and `splash-time=MS`.  Without `-boot`,
POST says "Press ESC for boot menu." and waits 2.5 seconds, like SeaBIOS
with its menu on (`splash-time=` sets the wait); ESC lists the drives to
boot from.  A `-boot` without `menu=on` boots straight away, as QEMU's does.
The monitor's `boot_set DRIVES` (QEMU's) sets the order from the next reset
on (`system_reset`, Ctrl+Alt+Del), over a `once=` not yet used; QEMU has no
QMP command for it, so QMP clients send it with `human-monitor-command`.  An empty
diskette drive is passed over.  A diskette's boot sector needs no
signature (DOS 1.x's have none); a hard disk's must have 55 AAh.

The display goes by the mode, as DOS's `MODE MONO` / `MODE CO80` expect:
mode 7 (and the EGA's 0Fh) on the monochrome card, the others on the colour
one; POST starts on the `-vga` card.  The EGA has no BIOS of its own here,
so no EGA ROM is needed.  The VGA does mode 7 itself when there's no
monochrome card.  What the VGA's BIOS doesn't do: 200- and 350-line text
(AH=12h BL=30h is kept, but text is always 400 lines), video state save
(AH=1Ch), the VESA modes; the hardware has no monitor sense bit
(input status 0 bit 4 reads 0) and shows 256 colours past the attribute
palette, as QEMU does.

Not here: ROM BASIC, a real-time clock, the printer, a CD-ROM (`-cdrom` is
refused), the IBM Fixed Disk Adapter (the BIOS serves the hard disks
itself).  Later: an Intel Inboard 386.

## IBM PCjr

`-M ibmpcjr` is the 4860 PCjr: an 8088 at 4.77 MHz on the 64K ROM (BIOS
and Cassette BASIC 1.20, `bios.rom`) and, if it's there, the character
ROM (`cga.chr`, its first 2K; else GEMU's 8x8 font).  `-rom roms/ibmpcjr`
or `-rom roms/ibmpcjr.zip`.  The BIOS that the PCjr BIOS transcription's
sources build is byte-for-byte this `bios.rom`, so it is found the same way.

```
./bin/gemu -M ibmpcjr -rom roms/ibmpcjr -fda dos330.img
./bin/gemu -M ibmpcjr -rom roms/ibmpcjr -m 64K -nodefaults   # Cassette BASIC
```

| Part | Status |
|------|--------|
| Memory | 64K on the board (repeating at 10000h), 128K (the default) with the 64K memory and display expansion; the video RAM is the system RAM, shown through the page register (3DFh) and the B8000h window, 32K from an even page. No sidecars, no video-contention wait states |
| Video Gate Array | the 6845's timing and every PCjr mode: 40/80-column text, 160x200x16, 320x200x4/x16, 640x200x2/x4, the palette and its mask, border, blink, the status port's display-enable, vsync and video-dot bits; IRQ5 at vsync |
| Keyboard | the 62-key keyboard's serial stream into the NMI (each bit 440 us, start bit and parity), timer 1 clocked by timer 0's output as the BIOS decodes it; Fn is `sendkey fn`. As if on its cable: no infrared link, and a key waits while the NMI is masked rather than being lost |
| Sound | the SN76496 (port C0h, three tones and noise) and the 8253's beeper, through the audio mux (port 61h bits 5-6) |
| Diskette | one drive on the uPD765 without DMA (the BIOS moves each byte itself, polling the main status register) and the controller's watchdog timer (IRQ6). Seek times are not the drive's |
| Serial | the 8250 at 2F8h on IRQ3 (not gated by OUT2, as on the PCjr), clocked at 1.8432 MHz rather than the PCjr's 1.7895 MHz |

POST runs every test with no error letter.  The game port reads as empty;
the printers, COM1/the modem slot, E2h and 2F0h-2F7h (written by
COMMAND.COM) read FFh quietly.  Not here: cartridges, the cassette, the
light pen, joysticks, the internal modem, the parallel-port and other
sidecars, the 8087 (it has no socket) and any card (`-vga`, `-device` cards
and `-hda` are refused).

## Option ROMs

`-device isarom,bios_fn=FILE,bios_addr=0xD0000` fits 86Box's generic ISA ROM
board: a socket with a ROM image at an address from C0000h to EE000h (8K
steps; `bios_size=` 4K-64K, default 8K).  `isarom_dual` and `isarom_quad`
have two and four sockets (`bios_fn2=`, `bios_addr2=`, ...).  The 10/27/82
BIOS (`-rom roms/ibm5150`) scans C8000h-F4000h at POST and runs every ROM it
finds there (55 AAh, the length, a good checksum); the earlier BIOSes don't
look.  `rom_writes_enabled=on` makes a socket a flash part: writes stick,
are part of `savevm`, and are kept between runs in `~/.gemu/86box/`.

## Saving the machine

The monitor's `savevm FILE` saves the whole PC - the CPU, RAM, every chip
and card, the keyboard and mouse - and `loadvm FILE` puts it back, exactly
where it was: the same instructions follow, to the clock.  Load it in a later
run with the same configuration (the same `-M`, `-m`, `-vga` and `-device`
options and the same disk images); a state that doesn't fit is refused and
the machine carries on untouched:

```
(gemu) loadvm dos.gemu
loadvm: state: isa/fdc: floppy0: 'other.img' is 737280 bytes; the state's disk ('DISK01.IMG') was 368640
```

The disks' contents are part of the state only with `-snapshot` (or
`snapshot=on`): then the guest's writes are kept in the file, and loading it
brings them back.  Without it the writes go to the image, so a state loaded
after the guest has written more finds the newer disk (GEMU warns when the
image changed since the save) - use `-snapshot` to come back to a state more
than once.

## CPU test suite

The 8088 core is checked against the [SingleStepTests 8088 V2](https://github.com/SingleStepTests/8088)
suite: about 3 million single-instruction tests captured from a real AMD
D8088, with register, flag and memory results.  Put the suite's `v2/*.json.gz`
and `metadata.json` in `roms/tests/8088/`, then:

```
ninja x86-sst
./bin/x86-sst roms/tests/8088            # all opcodes
./bin/x86-sst roms/tests/8088 F6.7 27    # just these (-v: every failure)
```

Every documented opcode passes.  Flags the 8088 leaves undefined are masked
using `metadata.json`, and opcodes it marks undefined are skipped; `-undef`
checks those too.  Bus cycles and the prefetch queue aren't compared - the
core isn't cycle-exact.
