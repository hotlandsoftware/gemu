#pragma once
/* The IBM 5150's board, shared by its files: machine_ibm5150.c (the board:
 * CPU, bus, ports, chips, scheduling, lifecycle) and the parts here -
 * ibm5150_kbd.c (the keyboard: XT scan codes, its reset and timing,
 * sendkey), ibm5150_switches.c (SW1/SW2), ibm5150_video.c (the CGA, MDA
 * and Hercules cards and their monitors) and ibm5150_hdc.c (the fixed disk
 * adapter).  What the CPU's bus does on every access stays inline here. */
#include "ibm5150.h"
#include "controller/i8255_dev.h"
#include "pc_video_dev.h"
#include <stdbool.h>
#include <stdint.h>

#define IBM5150_BASIC_BASE 0xF6000u
#define IBM5150_BIOS_BASE  0xFE000u
#define IBM5150_CGA_BASE   0xB8000u
#define IBM5150_CGA_END    0xBC000u /* B8000-BBFFF, 16K */
#define IBM5150_MDA_BASE   0xB0000u
#define IBM5150_MDA_END    0xB8000u /* 4K, mirrored through B7FFF */

/* The PIT runs at a quarter of the CPU clock (14.31818 MHz / 12). */
#define IBM5150_PIT_HZ ((IBM5150_CPU_HZ + 2) / 4)   /* 1193182 Hz */

/* The CGA's 640x200 picture with doubled scanlines (see cga_render()). */
#define IBM5150_CGA_FB_W 640
#define IBM5150_CGA_FB_H 400

/* Keyboard timing, in CPU clocks: the keyboard answers a reset with 0xAA a
 * few milliseconds after its clock line is released.  Scan codes are spaced
 * 8 ms apart - a fast typist's pace - so the BIOS's 15-key buffer keeps up
 * even with input injected by sendkey. */
#define KB_RESET_HOLD   (IBM5150_CPU_HZ / 1000 * 5)   /* clock low >= 5 ms resets */
#define KB_RESET_REPLY  (IBM5150_CPU_HZ / 1000 * 2)
#define KB_BYTE_GAP     (IBM5150_CPU_HZ / 1000 * 8)

/* A board device's machine (its priv holds the Ibm5150State pointer). */
static inline Ibm5150State *machine_of(GemuDevice *d) { return *(Ibm5150State **)d->priv; }

/* Adds a core device of a registered type; reports why not. */
GemuDevice *ibm5150_add_dev(Ibm5150State *s, const char *type, const char *name,
                            GemuDevice *parent, const char *opts);

/* ── Display adapters (-vga cga | mda, plus -device for the other) ────────
 *
 * The CGA and MDA decode different memory and ports, so a PC can have one of
 * each, each driving its own monitor (the BIOS starts on the one the DIP
 * switches name; DOS's MODE MONO / MODE CO80 switch between them). */

/* VRAM windows: MDA B0000-B7FFF (4K mirrored), CGA B8000-BBFFF, Hercules
 * B0000-B7FFF and, when configured for it, B8000-BFFFF.  A Hercules set to
 * its second page beside a CGA has both cards answering at B8000: the
 * writes reach both, and the CGA's reads are what comes back. */
static inline bool herc_mem(const Ibm5150State *s, uint32_t addr) {
    return s->has_herc && addr >= IBM5150_MDA_BASE &&
           hercules_mem_decoded(s->herc, addr - IBM5150_MDA_BASE);
}

/* The EGA: A0000-BFFFF, the part its graphics controller maps, under
 * the other cards' windows (a monochrome card beside a colour EGA). */
static inline bool ega_mem(const Ibm5150State *s, uint32_t addr) {
    return s->has_ega && addr >= 0xA0000u && addr < 0xC0000u && ega_mem_decoded(s->ega, addr);
}

/* peek: the monitor's look, which leaves the EGA's latches alone */
static inline bool video_mem_access(const Ibm5150State *s, uint32_t addr, uint8_t *val, bool peek) {
    if (herc_mem(s, addr) && !(s->has_cga && addr >= IBM5150_CGA_BASE && addr < IBM5150_CGA_END)) {
        *val = hercules_mem_read(s->herc, addr - IBM5150_MDA_BASE);
        return true;
    }
    if (s->has_mda && addr >= IBM5150_MDA_BASE && addr < IBM5150_MDA_END) {
        *val = mda_mem_read(s->mda, addr - IBM5150_MDA_BASE);
        return true;
    }
    if (s->has_cga && addr >= IBM5150_CGA_BASE && addr < IBM5150_CGA_END) {
        *val = cga_mem_read(s->cga, addr - IBM5150_CGA_BASE);
        return true;
    }
    if (ega_mem(s, addr)) {     /* a read loads the latches */
        *val = peek ? ega_mem_peek(s->ega, addr) : ega_mem_read(s->ega, addr);
        return true;
    }
    return false;
}
static inline bool video_mem_read(const Ibm5150State *s, uint32_t addr, uint8_t *val) {
    return video_mem_access(s, addr, val, false);
}

static inline bool video_mem_write(Ibm5150State *s, uint32_t addr, uint8_t val) {
    if (herc_mem(s, addr)) {
        hercules_mem_write(s->herc, addr - IBM5150_MDA_BASE, val);
        if (!(s->has_cga && addr >= IBM5150_CGA_BASE && addr < IBM5150_CGA_END)) return true;
    }
    if (s->has_mda && addr >= IBM5150_MDA_BASE && addr < IBM5150_MDA_END) {
        mda_mem_write(s->mda, addr - IBM5150_MDA_BASE, val);
        return true;
    }
    if (s->has_cga && addr >= IBM5150_CGA_BASE && addr < IBM5150_CGA_END) {
        cga_mem_write(s->cga, addr - IBM5150_CGA_BASE, val);
        return true;
    }
    if (ega_mem(s, addr)) {
        ega_mem_write(s->ega, addr, val);
        return true;
    }
    return false;
}

/* Both cards run; the primary's frames pace the machine. */
static inline bool video_tick(Ibm5150State *s, uint32_t clocks) {
    bool mda_frame = s->has_mda && gemu_mda_tick(s->dev_mda, clocks);
    bool herc_frame = s->has_herc && gemu_hercules_tick(s->dev_herc, clocks, IBM5150_CPU_HZ);
    bool cga_frame = s->has_cga && gemu_cga_tick(s->dev_cga, clocks);
    bool ega_frame = s->has_ega && gemu_ega_tick(s->dev_ega, clocks, IBM5150_CPU_HZ);
    return s->vga == X86_VGA_MDA ? mda_frame : s->vga == X86_VGA_HERCULES ? herc_frame
         : x86_vga_ega_like(s->vga) ? ega_frame : cga_frame;
}

/* ── Keyboard (ibm5150_kbd.c) ── */

static inline bool kb_enabled(const Ibm5150State *s) {
    return !(i8255_pc_port_b(s->ppi) & 0x80) && (i8255_pc_port_b(s->ppi) & 0x40);
}

extern const GemuDeviceType ibm5150_kbd_type;
void ibm5150_kb_service(Ibm5150State *s);
void ibm5150_kb_port_b_changed(Ibm5150State *s, uint8_t old, uint8_t val);
void ibm5150_kb_scan(Ibm5150State *s);
void ibm5150_kb_queue(Ibm5150State *s, uint8_t code);
bool ibm5150_ascii_to_scan(char ch, uint8_t *code, bool *shift);
GemuMonCmd ibm5150_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud);

/* ── DIP switches (ibm5150_switches.c) ── */

/* -M ibm5150,OPTS: DIP switch settings that override the ones worked out
 * from the configuration: the options of the board's "switches" part
 * (ibm5150-switches, a settings part in ibm5150.xml).  -1 = not given. */
typedef struct {
    int floppy;      /* SW1-1: diskette drives installed (0/1) */
    int floppies;    /* SW1-7/8: how many (1-4) */
    int display;     /* SW1-5/6: 0 none, 1 CGA 40x25, 2 CGA 80x25, 3 monochrome */
    long ram_kb;     /* SW1-3/4 + SW2: memory the switches claim */
    int fpu;         /* SW1-2: an 8087 fitted (0/1; -1 as there is one) */
} Ibm5150Switches;

extern const GemuDeviceType ibm5150_switches_type;
uint32_t ibm5150_configure_switches(Ibm5150State *s, uint32_t ram);
bool ibm5150_parse_switches(const char *opts, Ibm5150Switches *sw);
void ibm5150_apply_switches(Ibm5150State *s, const Ibm5150Switches *sw, bool report);

/* ── Display adapters (ibm5150_video.c) ── */

void ibm5150_video_config(Ibm5150State *s, const X86Config *cfg);
bool ibm5150_video_add(Ibm5150State *s, GemuDevice *isa);
void ibm5150_video_bind(Ibm5150State *s);
void ibm5150_video_open(Ibm5150State *s, const X86Config *cfg);
void ibm5150_video_present(Ibm5150State *s);
const char *ibm5150_video_desc(const Ibm5150State *s);
bool ibm5150_screendump(void *ud, const char *path);

/* ── Fixed disk adapter (ibm5150_hdc.c) ── */

bool ibm5150_attach_fixed_disk(Ibm5150State *s, const X86Config *cfg, const char *scanned_rom);
