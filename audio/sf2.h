#pragma once
/*
 * SoundFont 2 bank loader (and DLS, through dls.h).  A loaded bank is immutable, so one bank can be
 * shared by any number of synths (see midisynth.h).
 *
 * Loading resolves every preset into a flat list of zones: each zone is one
 * (preset zone x instrument zone) pair whose key and velocity ranges
 * intersect, with the SF2 generator rules already applied (instrument
 * generators: global zone sets defaults, local zone overrides; preset
 * generators: global then local, added to the instrument's values) and
 * clamped to the spec's ranges.  Units stay the SF2 ones (cents, timecents,
 * centibels, 0.1 %) so the synth can apply its modulators on top.
 *
 * The structs below are public for the synth; treat them as read-only.
 */
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  lokey, hikey, lovel, hivel;
    int8_t   fixed_key, fixed_vel;   /* keynum / velocity generators, -1 = off */
    uint8_t  loop_mode;              /* 0 none, 1 continuous, 3 loop until release */
    uint8_t  root_key;
    uint32_t start, end;             /* absolute indices into Sf2Bank.samples; */
    uint32_t loop_start, loop_end;   /*   end and loop_end are exclusive      */
    uint32_t sample_rate;
    int32_t  exclusive_class;        /* 0 = none */
    float    tune;                   /* cents: coarse*100 + fine + sample pitch correction */
    float    scale_tuning;           /* cents per key */
    float    attenuation;            /* initialAttenuation, cB */
    float    pan;                    /* -500 (left) .. 500 (right), 0.1 % */
    float    chorus_send, reverb_send;   /* 0.1 % */
    float    filter_fc, filter_q;    /* absolute cents, cB */
    /* volume envelope: timecents; sustain is cB of attenuation */
    float    vol_delay, vol_attack, vol_hold, vol_decay, vol_sustain, vol_release;
    float    vol_key_hold, vol_key_decay;   /* tc per key, relative to key 60 */
    /* modulation envelope: timecents; sustain is 0.1 % of decrease */
    float    mod_delay, mod_attack, mod_hold, mod_decay, mod_sustain, mod_release;
    float    mod_key_hold, mod_key_decay;
    float    modenv_to_pitch, modenv_to_fc; /* cents */
    float    vib_delay, vib_freq, vib_to_pitch; /* tc, abs cents, cents */
    float    mlfo_delay, mlfo_freq;             /* tc, abs cents */
    float    mlfo_to_pitch, mlfo_to_fc, mlfo_to_vol; /* cents, cents, cB */
} Sf2Zone;

typedef struct {
    char     name[21];
    uint16_t bank, program;
    uint32_t zone_first, zone_count;  /* into Sf2Bank.zones */
} Sf2Preset;

typedef struct Sf2Bank {
    int16_t   *samples;   /* nsamples, followed by zero padding */
    uint32_t   nsamples;
    Sf2Preset *presets;   /* sorted by (bank, program) */
    int        npresets;
    Sf2Zone   *zones;
    uint32_t   nzones;
} Sf2Bank;

/* On failure these return NULL and put a message in err (if errlen > 0). */
Sf2Bank *sf2_load_file(const char *path, char *err, size_t errlen);
Sf2Bank *sf2_load_mem(const void *data, size_t n, char *err, size_t errlen);
void     sf2_free(Sf2Bank *b);

/* Index of the preset (bank, program), or -1. */
int      sf2_find_preset(const Sf2Bank *b, int bank, int program);
