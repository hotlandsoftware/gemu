#pragma once
/* The IBM PCjr's video: the Video Gate Array, its 6845 and the page
 * register, as a core device (type "pcjr-video").  There is no video
 * memory of its own: the picture comes from system RAM, 16K or 32K of it
 * chosen by the CRT page, and the CPU reaches RAM through a window at
 * B8000h chosen by the CPU page.
 *
 * Ports (gemu_pcjr_video_io, sixteen bytes from 3D0h, ud = the device):
 *   3D4/3D5  the 6845 (index, data; only R12-R17 read back), mirrored at
 *            3D0-3D7 as on the CGA
 *   3DA      write: the gate array's address and data, alternately (reading
 *            3DA puts it back to address).  Registers: 0 mode control 1
 *            (01 high bandwidth, 02 graphics, 04 B&W, 08 video on, 10
 *            16-colour graphics), 1 palette mask, 2 border, 3 mode control 2
 *            (02 blink, 08 two-colour graphics), 4 reset, 10h-1Fh palette.
 *            read: status - 01 display enable (high while the beam draws),
 *            02 light pen trigger, 04 light pen switch (low = made), 08
 *            vertical retrace, 10 the video dot: the I/R/G/B bit (chosen by
 *            the gate array address's low two bits) of the dot under the beam
 *   3DF      the page register: bits 0-2 CRT page, 3-5 CPU page (16K units),
 *            6-7 address mode (00 text, 01 16K graphics: two banks on RA0,
 *            11 32K graphics: four banks on RA0-1, the pages taken even)
 *
 * The beam follows the 6845's registers (14.318 MHz dots, 3 a CPU clock;
 * a character is 8 dots at high bandwidth, else 16); with them unset it
 * runs the standard 912 x 262.  Output line irq: high through vertical
 * sync (IRQ 5 on the PCjr).  Its screen is 640x400 (the 200 lines
 * doubled), started at each vertical sync.  The machine gives it system
 * RAM and the character generator (8x8, 256 glyphs) and clocks it. */
#include "gemu/dev/device.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"
#include <stdbool.h>
#include <stdint.h>

extern const GemuDeviceType gemu_pcjr_video_type;
extern const GemuHandlers   gemu_pcjr_video_io;

void gemu_pcjr_video_set_ram(GemuDevice *d, const uint8_t *ram, uint32_t size);
void gemu_pcjr_video_set_font(GemuDevice *d, const uint8_t *font8x8);
/* Called after the page register changes (and after loading a state), for
 * the machine to move its CPU window. */
void gemu_pcjr_video_on_page(GemuDevice *d, void (*cb)(void *ud), void *ud);
uint8_t gemu_pcjr_video_page(GemuDevice *d);

/* Advance the beam by CPU clocks; true when a frame (vertical sync) began. */
bool     gemu_pcjr_video_tick(GemuDevice *d, uint32_t clocks);
/* CPU clocks until the next vertical sync edge (at least 1). */
uint32_t gemu_pcjr_video_quiet(GemuDevice *d);
GemuScreen *gemu_pcjr_video_screen(GemuDevice *d);
/* What the window shows, in a line: mode, pages. */
const char *gemu_pcjr_video_desc(GemuDevice *d);
