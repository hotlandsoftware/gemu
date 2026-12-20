#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "gemu/display.h"
#include "gemu/serial.h"
#include "mos6502.h"

#define MOS_ATARI_MAX_DRIVES 8   /* Atari 810s on the SIO bus: D1: to D8: */

typedef enum {
    MOS_MACHINE_GENERIC,
    MOS_MACHINE_APPLE1, /* Apple I */
    MOS_MACHINE_NES,    /* Nintendo Entertainment System */
    MOS_MACHINE_KIM1,   /* MOS KIM-1 single-board computer */
    MOS_MACHINE_5CLOWN,  /* IGS "Five Clown" arcade video poker (dual 6502) */
    MOS_MACHINE_MAGICFLY, /* misc/magicfly.cpp hardware: Magic Fly, 7 e Mezzo */
    MOS_MACHINE_UM6578,  /* UM6578/SH6578/NT6578 NES-clone-on-a-chip (plug & play TV games) */
    MOS_MACHINE_ATARI400, /* Atari 400 (6502 + ANTIC/GTIA/POKEY) */
    MOS_MACHINE_ATARI2600, /* Atari 2600 VCS (6507 + TIA + 6532 RIOT) */
} MosMachineType;

/* -device crt / -device cheap-crt (NES only, see crt/ntsc_decode.h). A
 * single selector rather than independent booleans, since exactly one
 * decode quality applies at a time.
 *
 *   MOS_CRT_CHEAP: single-line decode, no comb filter -- authentically
 *   "cheap TV" dot crawl. "cheap-crt" always selects this, permanently,
 *   by design -- it will not be upgraded if a nicer mode is added later.
 *
 *   MOS_CRT_COMB: 3-line comb filter (see crt/ntsc_decode.c for why 3
 *   lines, not the broadcast-TV-standard 2) -- measurably less dot
 *   crawl/fringing, at comb filtering's own authentic cost of some
 *   vertical luma softening. "crt" selects this: it always names
 *   whatever the best available decode quality is, so it upgrades to
 *   future MOS_CRT_* values the same way it upgraded from CHEAP to this. */
typedef enum {
    MOS_CRT_NONE,
    MOS_CRT_CHEAP,
    MOS_CRT_COMB,
} MosCrtType;

typedef enum {
    MOS_CPU_6502,
    MOS_CPU_2A03,   /* Ricoh 2A03: 6502 without decimal mode, built into NES */
    MOS_CPU_2A07,   /* Ricoh 2A07: PAL NES CPU/APU, no decimal mode */
    MOS_CPU_6501,   /* 6800-pinout predecessor; same ISA as 6502 */
    MOS_CPU_6507,   /* 28-pin 6502: 13 address pins (8 KB), no IRQ/NMI pins */
    MOS_CPU_UA6527P, /* UMC UA6527P: the Dendy's 2A03 clone (NTSC APU, clock /15) */
} MosCpuType;

/* Give a CPU core the pin and ALU differences of a -cpu choice. */
static inline void mos_cpu_apply(Mos6502 *cpu, MosCpuType type) {
    cpu->decimal_disable = type == MOS_CPU_2A03 || type == MOS_CPU_2A07 || type == MOS_CPU_UA6527P;
    cpu->addr_mask       = type == MOS_CPU_6507 ? 0x1FFFu : 0xFFFFu;
    cpu->no_int_pins     = type == MOS_CPU_6507;
}

typedef enum {
    MOS_VGA_NONE,
    MOS_VGA_RP2C02,  /* Ricoh RP2C02 - NES PPU */
    MOS_VGA_RP2C04_0004,  /* Ricoh RP2C04-0004 - VS. System RGB PPU */
    MOS_VGA_SH6578,       /* UM6578/SH6578 PPU - 256x256 pages, attribute-in-tile, no separate AT table */
} MosVgaType;

typedef enum {
    MOS_SOUND_NONE,
    MOS_SOUND_2A03,             /* Ricoh 2A03 built-in APU → SDL audio output */
    MOS_SOUND_2A03_MIDI,        /* Ricoh 2A03 built-in APU → MIDI output (or the built-in synth) */
    MOS_SOUND_2A03_MIDI_MARIONES, /* the same, the register writes as they come (apu_midi.h) */
    MOS_SOUND_PCSPK,            /* magicfly/7mezzo: 1-bit delta-sigma bitstream DAC */
    MOS_SOUND_TIA,              /* Atari 2600 TIA audio → SDL */
} MosSoundType;

/* Composable arcade sound cards (QEMU -soundhw-style: a comma-separated set
 * of independently present chips, ORed into MosConfig.sound_hw_mask - unlike
 * MosSoundType above, which is a single mutually-exclusive NES/Famicom APU
 * choice). Currently 5clown-only; both chips are stubbed (no synthesis). */
#define MOS_SOUNDHW_AY8910  0x01u
#define MOS_SOUNDHW_OKI6295 0x02u

/* Machine feature toggles used by -M machine,[-+]feature.  These are
 * intentionally low-level compatibility switches for emulator-behavior
 * profiles, not user-facing hardware devices. */

typedef enum {
    NES_DEVICE_NONE = 0,
    NES_DEVICE_CONTROLLER,  /* NES Standard Controller */
    NES_DEVICE_ZAPPER,      /* NES Zapper light gun */
    NES_DEVICE_KEYBOARD,    /* Famicom Keyboard */
    NES_DEVICE_ROB,         /* R.O.B. (Robotic Operating Buddy) */
    NES_DEVICE_ROB_FAMICOM, /* Family Computer Robot */
    NES_DEVICE_FC2_MIC,     /* Famicom Controller 2 with built-in microphone */
    NES_DEVICE_MOUSE,       /* UM6578/PS/2-compatible mouse (24-bit reply via standard $4016 shift register) */
    NES_DEVICE_SNES_CONTROLLER, /* Super NES controller through an adapter (input/snes_pad.h) */
} NesDeviceType;

/* Atari 2600 controller ports (-device cx40 / cx10 / cx30). */
typedef enum {
    A2600_CTRL_NONE = 0,
    A2600_CTRL_CX40,     /* CX40 joystick (1978) */
    A2600_CTRL_CX10,     /* CX10 joystick (1977) - electrically the same as a CX40 */
    A2600_CTRL_CX30,     /* CX30 paddle pair */
} A2600Controller;

#define A2600_PORTS 2

typedef enum {
    MOS_CG_AUTO,
    MOS_CG_CM2140,
    MOS_CG_CM2140_COMPAT,
} MosCharGenType;

#define NES_PORTS 2

#define MOS_MAX_ROM_LOADS 8

typedef struct {
    const char *path;
    const char *region;
    uint32_t    addr;
} MosRomLoad;

typedef struct MosConfig {
    MosRomLoad      roms[MOS_MAX_ROM_LOADS];
    int             n_roms;
    MosMachineType  machine;
    MosCpuType      cpu;
    MosVgaType      vga;
    GemuDisplayType display_type;
    GemuRendererType display_renderer;
    int             display_scale;
    bool            no_shutdown;
    bool            has_start_addr;
    uint16_t        start_addr;
    const char     *cart_path;   /* iNES .nes cartridge file (NES machine) */
    bool            fds_enabled; /* Famicom Disk System addon active        */
    bool            atari810;    /* Atari 810 SIO floppy drives attached    */
    int             atari810_given; /* -device atari810 given this many times */
    bool            axlon1056;   /* 48K base + 1008K Axlon-compatible RAM    */
    const char     *fda_path;    /* NES FDS disk image path (NULL = no disk) */
    /* Atari 810 drives D1:..D8: (with atari810): how many (0: just D1:),
     * and each one's disk at start - path NULL for none */
    int             atari_drives;
    struct { const char *path; bool readonly, snapshot; }
                    atari_disk[MOS_ATARI_MAX_DRIVES];
    MosCrtType      crt_type;    /* -device crt / cheap-crt: see MosCrtType above */
    MosSoundType    sound;
    bool            sound_explicit; /* user passed -soundhw; skip auto-default */
    uint32_t        sound_hw_mask; /* MOS_SOUNDHW_* bits (5clown: AY8910/OKI6295) */
    MosCharGenType  char_gen;
    bool            char_gen_explicit;
    NesDeviceType   ports[NES_PORTS]; /* devices on controller ports 1–2 */
    int             n_ports;          /* how many ports were explicitly assigned */
    bool            famicom_keyboard; /* Family BASIC keyboard on the expansion port */
    A2600Controller a2600_ports[A2600_PORTS]; /* Atari 2600 left/right controller jacks */
    int             n_a2600_ports;
    bool            is_secam;    /* SECAM TV (Atari 2600: 8-colour palette) */
    bool            ppu_debug;
    bool            is_pal;      /* a PAL TV (also set for the Dendy): 312 lines, 50 Hz */
    bool            is_dendy;   /* the Dendy Famiclone (the NES's timing: machine_nes.c's nes_regions) */
    bool            is_arcade;  /* NES-based arcade cabinet (VS. System, etc.) - coin-op, DIP switches */
    bool            is_7mezzo;  /* MOS_MACHINE_MAGICFLY game variant: "7 e Mezzo" vs Magic Fly */
    bool            devices_none;    /* -device none: suppress default input devices */
    bool            generic_keyboard; /* -device keyboard: host ASCII/QWERTY keyboard */
    const char     *machine_opts; /* -M NAME,OPTS: the OPTS (the NES's settings: machine_nes.c) */
    const char     *machine_name; /* the -M machine (an alias: its own name), NULL = the main one */
    bool            kim_keyboard; /* KIM-1: -device kim-keypad → visual keypad overlay */
    bool            want_wozmon;  /* -device wozmon → patch wozmon into KIM-1 ROM at $1AA0 */
    bool            a1ci;         /* Apple I Cassette Interface attached */
    const char     *tape_path;   /* KIM-1: cassette tape image (.kim binary), NULL = none */
    uint16_t        tape_addr;   /* Apple I/COSMAC helper load address for raw tapes */
    bool            tape_addr_explicit; /* Apple I: true if -tape gave ADDR:FILE explicitly */
    GemuSerial     *serial;      /* serial terminal attached to this machine (NULL = none) */
    uint32_t        mem_size;  /* generic machine RAM in bytes (0 = default 64KB) */
    const char     *soundfont; /* -soundfont FILE: the built-in MIDI synth's (NES) */
    const char     *lua_path;  /* -lua FILE: run an FCEUX-Lua-subset script (NES only) */
    const char     *symbols_path; /* -symbols FILE: assembler labels for the monitor */
} MosConfig;
