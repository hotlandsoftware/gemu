#pragma once
/* The PC's display adapters as core devices, each with a screen (stage D4):
 *   "cga"      IBM Color Graphics Adapter      ports 3D0h-3DFh, VRAM at B8000h
 *   "mda"      IBM Monochrome Display Adapter  ports 3B0h-3BBh, VRAM at B0000h
 *   "hercules" Hercules Graphics Card          ports 3B0h-3BBh and 3BFh
 *   "ega"      IBM Enhanced Graphics Adapter   ports 3C0h-3CFh and its CRTC at
 *              3Bxh or 3Dxh, VRAM in A0000h-BFFFFh; monitor=ecd|cd|mono,
 *              memory=64K|128K|256K; its BIOS is the machine's to map (C0000h)
 *   "vga"      VGA (as an 8-bit ISA card)      the EGA's ports and memory, and
 *              the DAC's at 3C6h-3C9h; 256K; its BIOS the machine's too
 * MDA and Hercules take phosphor=green|amber|white (the monitor).
 *
 * The cards keep their own beam counters, ticked in CPU clocks (that's what
 * software polls through the status ports): gemu_*_tick() advances them and
 * begins the screen's next frame when the card does (device-timed screens).
 * The screens: CGA 640x400 (scan lines doubled; already the picture's
 * shape), MDA and Hercules 720x350 shown at 4:3.  The machine decodes
 * video memory itself (cards can share B8000h) through gemu_cga() and
 * friends. */
#include "cga.h"
#include "ega.h"
#include "hercules.h"
#include "mda.h"
#include "gemu/dev/device.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"

extern const GemuDeviceType gemu_cga_type, gemu_mda_type, gemu_hercules_type, gemu_ega_type,
                            gemu_vga_type;
/* ud = the device; offsets from 3D0h (CGA), 3B0h (MDA, Hercules), 3BFh
 * (Hercules' configuration switch) */
extern const GemuHandlers gemu_cga_io, gemu_mda_io, gemu_hercules_io, gemu_hercules_cfg_io;
/* ud = the device, offsets from 3B0h: the EGA's (or VGA's) ports in 3B0h-3DFh */
extern const GemuHandlers gemu_ega_io;

CgaDevice      *gemu_cga(GemuDevice *d);
MdaDevice      *gemu_mda(GemuDevice *d);
HerculesDevice *gemu_hercules(GemuDevice *d);
EgaDevice      *gemu_ega(GemuDevice *d);              /* and the VGA's */
GemuScreen     *gemu_pc_video_screen(GemuDevice *d);   /* any of them */

/* Advance by `clocks` CPU clocks; true when the card began a frame. */
bool gemu_cga_tick(GemuDevice *d, uint32_t clocks);
bool gemu_mda_tick(GemuDevice *d, uint32_t clocks);
bool gemu_hercules_tick(GemuDevice *d, uint32_t clocks, uint32_t cpu_hz);
/* (and drives the EGA's irq2 line: its vertical interrupt) */
bool gemu_ega_tick(GemuDevice *d, uint32_t clocks, uint32_t cpu_hz);
