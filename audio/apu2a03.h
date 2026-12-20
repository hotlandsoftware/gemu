#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <SDL2/SDL.h>
#include "gemu/audio_out.h"

#define APU2A03_SAMPLE_RATE  44100u
#define APU2A03_CPU_CLOCK    1789773u  /* NTSC */

typedef struct {
    uint8_t  duty, seq;
    bool     halt, const_vol;
    uint8_t  vol;
    bool     sweep_en, sweep_neg, sweep_reload;
    uint8_t  sweep_period, sweep_shift, sweep_div;
    uint16_t timer_period, timer;
    uint8_t  len;
    uint8_t  env_div, env_dec;
    bool     env_start;
} ApuPulse;

typedef struct {
    bool     halt;
    uint8_t  lin_load, lin;
    bool     lin_reload;
    uint16_t timer_period, timer;
    uint8_t  seq, len;
} ApuTri;

typedef struct {
    bool     halt, const_vol;
    uint8_t  vol;
    bool     mode;
    uint16_t period, timer;
    uint16_t lfsr;
    uint8_t  len;
    uint8_t  env_div, env_dec;
    bool     env_start;
} ApuNoise;

typedef struct {
    bool     irq_en, loop;
    uint8_t  rate_idx;
    uint8_t  level;               /* 7-bit output DAC */
    uint16_t start_addr, start_len;
    uint16_t cur_addr, bytes_rem;
    uint8_t  sample_buf;
    bool     buf_empty;
    uint8_t  shift, bits_rem;
    bool     silence;
    uint16_t period, timer;
    bool     irq_flag;
    /* With dma_external, the reader asks the machine for each byte (a DMA
     * that halts the CPU) instead of reading it itself: */
    bool     dma_pending;         /* wants a byte: apu2a03_dmc_fill() answers */
    bool     dma_abort;           /* $4015 disabled the channel: drop a pending DMA */
    uint8_t  start_delay;         /* $4015 enable: cycles until the first fetch */
} ApuDmc;

typedef struct Apu2a03 {
    ApuPulse pulse[2];
    ApuTri   tri;
    ApuNoise noise;
    ApuDmc   dmc;

    bool     ch_en[5];            /* channel enables (written by 0x4015) */

    /* Frame counter */
    uint8_t  fc_mode;             /* 0=4-step, 1=5-step */
    bool     fc_irq_inhibit, fc_irq;
    uint32_t fc_div;              /* CPU cycles since the sequence began */
    uint8_t  fc_step;
    uint8_t  fc_write_delay;      /* a $4017 write takes effect 3 or 4 cycles later */
    uint8_t  fc_new;
    bool     fc_clear_pending;    /* a $4015 read clears the flag at the next get cycle */
    bool     dma_external;        /* the machine runs the DMC's DMA (see ApuDmc) */

    /* Timing */
    uint64_t cycle;               /* the CPU cycle last ticked; even = "get", odd = "put".
                                   * A machine syncing per access sets it (NES) */
    double   clock_pps;            /* cycles per output sample (CPU_HZ / SAMPLE_RATE) */
    bool     apu_clk;             /* toggles each CPU cycle */

    /* Sample generation */
    double   sample_acc;
    float    frame_buf[1024];
    int      frame_n;

    /* SDL audio */
    GemuAudioOut     *audio_dev;

    /* The board's mixer: what it adds to the chip's output (a cartridge's
     * or adapter's own sound - written before each tick by the machine),
     * and where it cuts the sound: the chip's channels before ext_in is
     * added, or the whole output after. */
    float    ext_in;
    bool     mute_chip;
    bool     mute_out;

    /* The model: false the 2A03 (NTSC), true the 2A07 (PAL) - its frame
     * counter, noise and DMC rates.  Set after apu2a03_init; kept by reset. */
    bool     pal;

    /* Compatibility switches */
    bool     sweep_enabled;
    bool     dmc_enabled;
    bool     frame_irq_enabled;

    /* DMC memory reader (set by the machine) */
    uint8_t (*mem_read)(uint16_t addr, void *ud);
    void    *mem_ud;

    /* Optional tap: called after every register write (NULL = disabled) */
    void (*write_tap)(uint16_t addr, uint8_t val, void *ud);
    void  *write_tap_ud;
    /* Optional: called at every frame counter step (240 Hz), after the
     * envelopes (and on half frames, 120 Hz, the sweeps and length
     * counters) were clocked; same ud */
    void (*frame_tap)(void *ud, bool half);
} Apu2a03;

bool    apu2a03_init   (Apu2a03 *a, uint32_t cpu_clock_hz);   /* opens SDL audio; returns false on failure */
/* The DMA the DMC asked for (dmc.dma_pending) delivers its byte. */
void    apu2a03_dmc_fill(Apu2a03 *a, uint8_t byte);
void    apu2a03_reset  (Apu2a03 *a);
void    apu2a03_destroy(Apu2a03 *a);

void    apu2a03_write  (Apu2a03 *a, uint16_t addr, uint8_t val);
uint8_t apu2a03_read   (Apu2a03 *a, uint16_t addr);

void    apu2a03_tick   (Apu2a03 *a);   /* call once per CPU cycle */
/* Tick up to and including CPU cycle `to` (a->cycle numbers the last one),
 * in batches between events, with the same result as apu2a03_tick(). */
void    apu2a03_run    (Apu2a03 *a, uint64_t to);
/* Cycles until the APU could next change something the CPU sees without
 * touching a register - the frame IRQ, or the DMC asking for a DMA - so a
 * machine may leave it unsynced until then.  0 = keep it in step. */
uint64_t apu2a03_until_event(const Apu2a03 *a);

/* The noise channel's periods (CPU cycles, NTSC) and the pulse channels'
 * duty sequences, for the MIDI renderers (apu_midi.c, nes_sf2.c). */
extern const uint16_t apu2a03_noise_periods[2][16];   /* [pal] */
#define apu2a03_noise_period (apu2a03_noise_periods[0])   /* the 2A03's */
extern const uint8_t  apu2a03_duty_seq[4][8];
