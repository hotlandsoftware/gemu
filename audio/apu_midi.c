/* The 2A03 APU as MIDI - see apu_midi.h. */
#include "apu_midi.h"
#include "nes_sf2.h"
#include "gemu/util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CH_DRUMS 9

/* ── The messages: to the host output and the built-in synth ─────────────── */

/* The APU's stream position now: where a message made now lands. */
static int now_pos(const ApuMidi *m) { return m->apu ? m->apu->frame_n : 0; }

/* Into the built-in synth's queue, in order of pos (a message made later
 * may land earlier: APU_MIDI dates a change from the write that made it). */
static void synth_msg_at(ApuMidi *m, int pos, uint8_t st, uint8_t d1, uint8_t d2) {
    if (!m->synth) return;
    if (m->n_ev == (int)(sizeof m->ev / sizeof *m->ev)) {
        msynth_msg(m->synth, st, d1, d2);   /* full: now, a little early */
        return;
    }
    int i = m->n_ev++;
    for (; i > 0 && m->ev[i - 1].pos > pos; i--) m->ev[i] = m->ev[i - 1];
    m->ev[i] = (ApuMidiEvent){ pos, st, d1, d2 };
}

static void send_at(ApuMidi *m, int pos, uint8_t st, uint8_t d1, uint8_t d2) {
    if (m->out) {
        int ch = st & 15;
        switch (st & 0xF0) {
        case 0x90: midi_out_note_on(m->out, ch, d1, d2); break;
        case 0x80: midi_out_note_off(m->out, ch, d1); break;
        case 0xC0: midi_out_program(m->out, ch, d1); break;
        case 0xB0: midi_out_cc(m->out, ch, d1, d2); break;
        case 0xE0: midi_out_bend(m->out, ch, (d1 | d2 << 7) - 8192); break;
        }
    }
    synth_msg_at(m, pos, st, d1, d2);
}

static void send(ApuMidi *m, uint8_t st, uint8_t d1, uint8_t d2) {
    send_at(m, now_pos(m), st, d1, d2);
}

static void note_on(ApuMidi *m, int ch, int note, int vel) {
    send(m, (uint8_t)(0x90 | ch), (uint8_t)note, (uint8_t)vel);
}

static void note_off(ApuMidi *m, int ch, int note) {
    send(m, (uint8_t)(0x80 | ch), (uint8_t)note, 0);
}

/* ── midi-mariones: BasicNES's pAPUMidi.bas, line by line ──────────────────
 * Its names, its order, its quirks (the comments say where they're its). */

#define BN_SQUARE   80   /* SelectInstrument 0/1, 80 'Square wave */
#define BN_TRIANGLE 74   /* 'Triangle wave. Used recorder (like a flute */
#define BN_NOISE    127  /* 'Noise. Used gunshot. Sometimes inadequate. */

/* 'Lookup table used by nester. (length counter values, counted here in
 * frames) */
static const int32_t bn_vlengths[32] = {
    5, 127, 10, 1, 19, 2, 40, 3, 80, 4, 30, 5, 7, 6, 13, 7,
    6, 8, 12, 9, 24, 10, 48, 11, 96, 12, 36, 13, 8, 14, 16, 15,
};

/* VB's Double to Long: to nearest, halves to even */
static int32_t vb_clng(double x) { return (int32_t)lrint(x); }

static void bn_tone_on(ApuMidi *m, int ch, int32_t tone, int32_t vol) {
    if (tone < 0) tone = 0;
    if (tone > 127) tone = 127;
    note_on(m, ch, tone, vol & 127);
}

static void bn_tone_off(ApuMidi *m, int ch, int32_t tone) {
    if (tone < 0) tone = 0;
    if (tone > 127) tone = 127;
    note_off(m, ch, tone);
}

static void bn_play_tone(ApuMidi *m, int ch, int32_t tone, int32_t v) {
    if (tone != m->bn.tones[ch] || v < m->bn.volume[ch] - 3 || v > m->bn.volume[ch] || v == 0) {
        if (m->bn.tones[ch] != 0) {
            bn_tone_off(m, ch, m->bn.tones[ch]);
            m->bn.tones[ch] = 0;
            m->bn.volume[ch] = 0;
        }
        if (tone > 0 && tone <= 127 && v > 0) {
            m->bn.volume[ch] = v;
            m->bn.tones[ch] = tone;
            bn_tone_on(m, ch, tone, v * 8);
        }
    }
}

/* the note off waits for the next update (ReallyStopTones) */
static void bn_stop_tone(ApuMidi *m, int ch) {
    if (m->bn.tones[ch] != 0) {
        m->bn.stop_tones[ch] = m->bn.tones[ch];
        m->bn.tones[ch] = 0;
        m->bn.volume[ch] = 0;
    }
}

static void bn_really_stop_tones(ApuMidi *m) {
    for (int i = 0; i < 4; i++)
        if (m->bn.stop_tones[i] != 0 && m->bn.stop_tones[i] != m->bn.tones[i]) {
            bn_tone_off(m, i, m->bn.stop_tones[i]);
            m->bn.stop_tones[i] = 0;
        }
}

/* 'Calculates a midi tone given an nes frequency. - freq is a Long, so the
 * frequency is whole Hz; the period is taken as a pulse's for all three */
static int32_t bn_get_tone(int32_t freq) {
    if (freq <= 0) return 0;
    freq = vb_clng(111861.0 / (freq + 1));
    return vb_clng(log(freq / 8.176) * 17.31234);
}

/* PlayRect, PlayTriangle, PlayNoise: the same but for the volume and the
 * frequency */
static void bn_play(ApuMidi *m, int ch) {
    const uint8_t *snd = m->bn.sound;
    if (m->bn.ctrl & (1u << ch)) {
        int32_t v = ch < 2 ? (snd[ch * 4] & 15) : 6;
        int32_t l = bn_vlengths[snd[ch * 4 + 3] / 8];
        if (v > 0) {
            int32_t f = ch < 3 ? snd[ch * 4 + 2] + (snd[ch * 4 + 3] & 7) * 256
                               : (snd[ch * 4 + 2] & 15) * 128;
            if (f > 1) {
                if (m->bn.chwrite[ch]) {   /* 'Ensures that a note doesn't replay unless memory written */
                    m->bn.chwrite[ch] = false;
                    m->bn.last_frame[ch] = m->bn.frames + l;
                    bn_play_tone(m, ch, bn_get_tone(f), v);
                }
            } else {
                bn_stop_tone(m, ch);
            }
        } else {
            bn_stop_tone(m, ch);
        }
    } else {
        m->bn.chwrite[ch] = true;
        bn_stop_tone(m, ch);
    }
    if (m->bn.frames >= m->bn.last_frame[ch]) bn_stop_tone(m, ch);
}

/* updateSounds: BasicNES's runs at scanlines 0 and 131; here at the APU's
 * half frames, also twice a frame, and Frames counts every second one */
static void bn_update(ApuMidi *m) {
    bn_really_stop_tones(m);
    for (int ch = 0; ch < 4; ch++) bn_play(m, ch);
    if (++m->bn.half == 2) {
        m->bn.half = 0;
        m->bn.frames++;
    }
}

static void mariones_tap(ApuMidi *m, uint16_t addr, uint8_t val) {
    if (addr >= 0x4000 && addr <= 0x4013) {
        m->bn.sound[addr - 0x4000] = val;
        int n = (addr - 0x4000) / 4;
        if (n < 4) m->bn.chwrite[n] = true;
    } else if (addr == 0x4015) {
        m->bn.ctrl = val;
    }
}

/* ── midi: the channels' state ──────────────────────────────────────────── */

enum { V_P1, V_P2, V_TRI, V_NOISE, V_DMC };
#define CH_TRI_STATE 8   /* the triangle's MIDI channel (pulses: 0-7) */
#define BEND_RANGE   12  /* semitones */

static double cpu_hz(const ApuMidi *m) {
    return m->apu->clock_pps * (double)APU2A03_SAMPLE_RATE;
}

/* NES volume 0-15 (linear amplitude) as CC11, whose loudness goes as the
 * square of its value */
static uint8_t expr_of(int vol) {
    return (uint8_t)lrint(127.0 * sqrt(vol / 15.0));
}

static void set_bend(ApuMidi *m, int pos, int ch, double semis) {
    int v = (int)lrint(semis / BEND_RANGE * 8192.0);
    v = v < -8192 ? -8192 : v > 8191 ? 8191 : v;
    if (m->bend[ch] == v + 8192) return;
    m->bend[ch] = (int16_t)(v + 8192);
    send_at(m, pos, (uint8_t)(0xE0 | ch), (uint8_t)((v + 8192) & 127), (uint8_t)((v + 8192) >> 7));
}

static void set_expr(ApuMidi *m, int pos, int ch, uint8_t e) {
    if (m->expr[ch] == e) return;
    m->expr[ch] = e;
    send_at(m, pos, (uint8_t)(0xB0 | ch), 11, e);
}

static void voice_off(ApuMidi *m, int pos, int v) {
    if (m->v[v].key < 0) return;
    send_at(m, pos, (uint8_t)(0x80 | m->v[v].ch), (uint8_t)m->v[v].key, 0);
    m->v[v].key = -1;
}

/* A tonal channel (pulse or triangle) at `note` (fractional MIDI note) on
 * MIDI channel ch, loudness e - or silent (note < 0). */
static void tonal(ApuMidi *m, int v, int pos, bool restart, int ch, double note, uint8_t e) {
    if (note < 0 || note > 127) {
        voice_off(m, pos, v);
        return;
    }
    if (m->v[v].key >= 0 && !restart && m->v[v].ch == ch &&
        fabs(note - m->v[v].key) <= BEND_RANGE - 0.5) {
        set_bend(m, pos, ch, note - m->v[v].key);   /* a slide, vibrato */
        set_expr(m, pos, ch, e);
        return;
    }
    voice_off(m, pos, v);
    int key = (int)lrint(note);
    set_bend(m, pos, ch, note - key);
    set_expr(m, pos, ch, e);
    send_at(m, pos, (uint8_t)(0x90 | ch), (uint8_t)key, 100);
    m->v[v].key = (int8_t)key;
    m->v[v].ch = (int8_t)ch;
}

static double note_of(double hz) { return 69.0 + 12.0 * log2(hz / 440.0); }

static void look_pulse(ApuMidi *m, int i, int pos, bool restart) {
    const Apu2a03 *a = m->apu;
    const ApuPulse *p = &a->pulse[i];
    int vol = p->const_vol ? p->vol : p->env_dec;
    bool muted = p->timer_period < 8;
    if (!muted && a->sweep_enabled && !p->sweep_neg &&
        p->timer_period + (p->timer_period >> p->sweep_shift) > 0x7FF)
        muted = true;
    if (!a->ch_en[i] || p->len == 0 || muted || vol == 0) {
        voice_off(m, pos, i);
        return;
    }
    double hz = cpu_hz(m) / (16.0 * (p->timer_period + 1));
    tonal(m, i, pos, restart, i * 4 + p->duty, note_of(hz), expr_of(vol));
}

static void look_tri(ApuMidi *m, int pos, bool restart) {
    const ApuTri *t = &m->apu->tri;
    if (!m->apu->ch_en[2] || t->len == 0 || t->lin == 0 || t->timer_period < 2) {
        voice_off(m, pos, V_TRI);
        return;
    }
    double hz = cpu_hz(m) / (32.0 * (t->timer_period + 1));
    tonal(m, V_TRI, pos, restart, CH_TRI_STATE, note_of(hz), 127);
}

/* A drum each time the noise starts (a write to $400F, or its volume
 * jumping back up - games that make their own envelopes); off when it
 * goes quiet. */
static void look_noise(ApuMidi *m, int pos, bool restart) {
    const ApuNoise *n = &m->apu->noise;
    int vol = n->const_vol ? n->vol : n->env_dec;
    if (!m->apu->ch_en[3] || n->len == 0 || vol == 0) {
        voice_off(m, pos, V_NOISE);
        m->v[V_NOISE].level = 0;
        return;
    }
    bool hit = restart || m->v[V_NOISE].key < 0 || vol > m->v[V_NOISE].level + 3;
    m->v[V_NOISE].level = (uint8_t)vol;
    if (!hit) return;
    int idx = 0;
    static const uint16_t periods[16] = {
        4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068
    };
    while (idx < 15 && periods[idx] < n->period) idx++;
    int key = nes_sf2_noise_key[n->mode][idx];
    voice_off(m, pos, V_NOISE);
    send_at(m, pos, (uint8_t)(0x90 | CH_DRUMS), (uint8_t)key, expr_of(vol) < 1 ? 1 : expr_of(vol));
    m->v[V_NOISE].key = (int8_t)key;
    m->v[V_NOISE].ch = CH_DRUMS;
}

/* A DMC sample just started (not a looping one: those are music, not
 * drums): its drum. */
static void dmc_hit(ApuMidi *m) {
    const ApuDmc *d = &m->apu->dmc;
    if (d->loop || d->start_len == 0) return;
    int i = 0;
    while (i < m->n_dmc && m->dmc_addr[i] != d->start_addr) i++;
    if (i == m->n_dmc) {
        if (m->n_dmc == NES_SF2_DMC_KEYS) i = NES_SF2_DMC_KEYS - 1;
        else m->dmc_addr[m->n_dmc++] = d->start_addr;
    }
    int pos = now_pos(m);
    voice_off(m, pos, V_DMC);
    send_at(m, pos, (uint8_t)(0x90 | CH_DRUMS), nes_sf2_dmc_key[i], 90);
    m->v[V_DMC].key = (int8_t)nes_sf2_dmc_key[i];
    m->v[V_DMC].ch = CH_DRUMS;
}

static void state_tap(ApuMidi *m, uint16_t addr, uint8_t val) {
    if (addr == 0x4015) {
        const ApuDmc *d = &m->apu->dmc;
        if ((val & 0x10) && d->bytes_rem == d->start_len && d->cur_addr == d->start_addr)
            dmc_hit(m);
        for (int c = 0; c < 4; c++)
            if (m->write_pos[c] < 0) m->write_pos[c] = now_pos(m);
        return;
    }
    if (addr < 0x4000 || addr > 0x400F) return;
    int c = (addr - 0x4000) >> 2;
    if ((addr & 3) == 3) m->restart |= (uint8_t)(1u << c);
    if (m->write_pos[c] < 0) m->write_pos[c] = now_pos(m);
}

/* Each frame counter step: the channels as they are now, a change from a
 * write dated from that write. */
void apu_midi_frame(void *ud, bool half) {
    ApuMidi *m = ud;
    if (!m->out && !m->synth) return;
    if (m->mode == APU_MIDI_MARIONES) {
        if (half) bn_update(m);
        return;
    }
    int now = now_pos(m);
    for (int c = 0; c < 4; c++) {
        int pos = m->write_pos[c] >= 0 ? m->write_pos[c] : now;
        bool restart = (m->restart >> c) & 1;
        if (c < 2) look_pulse(m, c, pos, restart);
        else if (c == 2) look_tri(m, pos, restart);
        else look_noise(m, pos, restart);
        m->write_pos[c] = -1;
    }
    m->restart = 0;
}

void apu_midi_tap(uint16_t addr, uint8_t val, void *ud) {
    ApuMidi *m = ud;
    if (!m->out && !m->synth) return;
    if (m->mode == APU_MIDI_MARIONES) mariones_tap(m, addr, val);
    else state_tap(m, addr, val);
}

/* ── Set-up ──────────────────────────────────────────────────────────────── */

static void cc_all(ApuMidi *m, int ch, uint8_t cc, uint8_t v) {
    send(m, (uint8_t)(0xB0 | ch), cc, v);
}

static void programs(ApuMidi *m) {
    int pos = now_pos(m);
    if (m->mode == APU_MIDI_MARIONES) {   /* pAPUinit */
        static const uint8_t prog[4] = { BN_SQUARE, BN_SQUARE, BN_TRIANGLE, BN_NOISE };
        for (int ch = 0; ch < 4; ch++) {
            send_at(m, pos, (uint8_t)(0xC0 | ch), prog[ch], 0);
            if (m->nes_bank) cc_all(m, ch, 91, 0);
        }
        return;
    }
    for (int ch = 0; ch <= CH_TRI_STATE; ch++) {
        int prog = ch < 8 ? nes_sf2_pulse_prog[ch & 3] : NES_SF2_TRI_PROG;
        send_at(m, pos, (uint8_t)(0xC0 | ch), (uint8_t)prog, 0);
        /* pitch bend range: RPN 0 */
        cc_all(m, ch, 101, 0); cc_all(m, ch, 100, 0);
        cc_all(m, ch, 6, BEND_RANGE); cc_all(m, ch, 38, 0);
        cc_all(m, ch, 101, 127); cc_all(m, ch, 100, 127);
        if (m->nes_bank) cc_all(m, ch, 91, 0);   /* the NES's sound is dry */
    }
    if (m->nes_bank) cc_all(m, CH_DRUMS, 91, 0);
    for (int ch = 0; ch <= CH_DRUMS; ch++)   /* the built-in synth's balance only */
        if (m->ch_vol[ch] && m->ch_vol[ch] != 100)
            synth_msg_at(m, pos, (uint8_t)(0xB0 | ch), 7, m->ch_vol[ch]);
    for (int ch = 0; ch < 16; ch++) m->bend[ch] = m->expr[ch] = -1;
}

/* ── The built-in synth's balance (APU_MIDI) ───────────────────────────────
 * SoundFonts differ a lot in how loud each instrument is (gm.dls's are up
 * to several times FluidR3's, and not by the same amount).  So each
 * channel's instrument is measured in the bank and in the generated NES
 * one, whose levels follow the APU's mix, and the channel's volume (CC7,
 * for the built-in synth only) brings it to the NES one's; the synth's gain
 * then makes the loudest of them fit. */

/* RMS of a preset: velocity 100 at a few keys, 0.25 s each after the attack */
static double preset_level(const Sf2Bank *b, int ch, int prog, const int *keys, int nk) {
    MidiSynth *s = msynth_new(b, (int)APU2A03_SAMPLE_RATE);
    if (!s) return 0;
    static float buf[2 * 11025];
    double sum = 0;
    for (int k = 0; k < nk; k++) {
        msynth_reset(s);
        msynth_msg(s, (uint8_t)(0xC0 | ch), (uint8_t)prog, 0);
        msynth_msg(s, (uint8_t)(0x90 | ch), (uint8_t)keys[k], 100);
        msynth_render(s, buf, 2205);
        msynth_render(s, buf, 11025);
        for (int i = 0; i < 2 * 11025; i++) sum += (double)buf[i] * buf[i];
    }
    msynth_free(s);
    return sqrt(sum / (2.0 * 11025 * nk));
}

#define NES_GAIN 2.4f   /* the generated bank's: as loud as the APU (SMB, SMB3) */

/* the channels' volume stays at most GM's default 100 (the gains were
 * measured with it) */
static float balance(ApuMidi *m) {
    for (int ch = 0; ch < 16; ch++) m->ch_vol[ch] = 100;
    if (m->nes_bank) return NES_GAIN;
    Sf2Bank *ref = nes_sf2_bank(cpu_hz(m));
    if (!ref) return NES_GAIN;
    static const int pulse_keys[] = { 57, 69, 81 }, tri_keys[] = { 33, 45, 57 },
                     drum_keys[] = { 35, 38, 42 };
    struct { int ch, prog; const int *keys; } v[] = {
        { 0, nes_sf2_pulse_prog[0], pulse_keys }, { 1, nes_sf2_pulse_prog[1], pulse_keys },
        { 2, nes_sf2_pulse_prog[2], pulse_keys }, { 3, nes_sf2_pulse_prog[3], pulse_keys },
        { CH_TRI_STATE, NES_SF2_TRI_PROG, tri_keys }, { CH_DRUMS, 0, drum_keys },
    };
    double r[6], rmax = 0;
    for (int i = 0; i < 6; i++) {
        double have = preset_level(m->bank, v[i].ch, v[i].prog, v[i].keys, 3);
        double want = preset_level(ref, v[i].ch, v[i].prog, v[i].keys, 3);
        r[i] = have > 1e-6 && want > 1e-6 ? want / have : 0;
        if (r[i] > rmax) rmax = r[i];
    }
    sf2_free(ref);
    if (rmax <= 0) return NES_GAIN;
    for (int i = 0; i < 6; i++) {
        uint8_t vol = r[i] > 0 ? (uint8_t)lrint(100.0 * sqrt(r[i] / rmax)) : 100;
        if (vol < 1) vol = 1;
        if (v[i].ch < 4) m->ch_vol[v[i].ch] = m->ch_vol[v[i].ch + 4] = vol;   /* both pulses */
        else m->ch_vol[v[i].ch] = vol;
    }
    return NES_GAIN * (float)rmax;
}

/* ── The built-in synth's SoundFont ─────────────────────────────────────── */

static Sf2Bank *load_sf2(const char *path, bool must) {
    char err[256];
    if (!must) {
        FILE *f = fopen(path, "rb");
        if (!f) return NULL;
        fclose(f);
    }
    Sf2Bank *b = sf2_load_file(path, err, sizeof err);
    if (b) fprintf(stderr, "midi: built-in synth, SoundFont %s\n", path);
    else fprintf(stderr, "midi: SoundFont %s: %s\n", path, err);
    return b;
}

static Sf2Bank *find_sf2(ApuMidi *m, const char *given) {
    Sf2Bank *b = NULL;
    if (given && strcmp(given, "nes") != 0) {
        if ((b = load_sf2(given, true))) return b;
    } else if (!given) {
        char path[1024];
        gemu_config_path(path, sizeof path, "sf2/default.sf2");
        b = load_sf2(path, false);
#ifndef _WIN32
        /* Arch and Fedora (soundfont-fluid / fluid-soundfont-gm), Debian and
         * Ubuntu (fluid-soundfont-gm, its default-GM.sf2 alternative) */
        static const char *const sys[] = {
            "/usr/share/soundfonts/default.sf2",
            "/usr/share/soundfonts/FluidR3_GM.sf2",
            "/usr/share/sounds/sf2/default-GM.sf2",
            "/usr/share/sounds/sf2/FluidR3_GM.sf2",
        };
        for (size_t i = 0; !b && i < sizeof sys / sizeof *sys; i++)
            b = load_sf2(sys[i], false);
#endif
        if (b) return b;
    }
    double hz = m->apu ? m->apu->clock_pps * (double)APU2A03_SAMPLE_RATE : 1789773.0;
    if ((b = nes_sf2_bank(hz))) {
        m->nes_bank = true;
        fprintf(stderr, "midi: built-in synth, the NES's own waves (-soundfont nes)\n");
    }
    return b;
}

void apu_midi_open(ApuMidi *m, ApuMidiMode mode, const char *soundfont, const Apu2a03 *apu) {
    memset(m, 0, sizeof *m);
    m->mode = mode;
    m->apu = apu;
    memset(&m->bn, 0, sizeof m->bn);
    for (int i = 0; i < 5; i++) m->v[i].key = -1;
    for (int i = 0; i < 4; i++) m->write_pos[i] = -1;
    m->out = midi_out_open();
    if (!(midi_out_listened(m->out) && !soundfont)) {
        if ((m->bank = find_sf2(m, soundfont)) &&
            !(m->synth = msynth_new(m->bank, (int)APU2A03_SAMPLE_RATE))) {
            sf2_free(m->bank);
            m->bank = NULL;
        }
        /* about as loud as the APU's own channels (measured: SMB, SMB3) */
        if (m->synth)
            msynth_set_gain(m->synth, mode == APU_MIDI ? balance(m) : 3.0f);
    }
    programs(m);
}

void apu_midi_close(ApuMidi *m) {
    if (m->out) {
        midi_out_all_off(m->out);
        midi_out_close(m->out);
    }
    msynth_free(m->synth);
    sf2_free(m->bank);
    memset(m, 0, sizeof *m);
}

void apu_midi_silence(ApuMidi *m) {
    if (m->out) midi_out_all_off(m->out);
    if (m->synth) msynth_reset(m->synth);
    memset(&m->bn, 0, sizeof m->bn);
    for (int i = 0; i < 5; i++) m->v[i].key = -1;
    for (int i = 0; i < 4; i++) m->write_pos[i] = -1;
    m->restart = 0;
    m->n_ev = 0;
    programs(m);
}

/* ── Rendering ───────────────────────────────────────────────────────────── */

/* Whether something else plays the notes is looked at every ~0.1 s. */
#define KNEE 0.75f

/* Above the knee, rounded off towards 1 instead of clipping (a GM
 * instrument loud at some pitch). */
static float soft_clip(float x) {
    float a = fabsf(x);
    if (a <= KNEE) return x;
    float y = KNEE + (1.0f - KNEE) * tanhf((a - KNEE) / (1.0f - KNEE));
    return x < 0 ? -y : y;
}

#define CHECK_EVERY 4410u

void apu_midi_render(ApuMidi *m, float *out, unsigned n, unsigned used) {
    if (!m->synth) {
        memset(out, 0, n * sizeof *out);
        return;
    }
    if (m->until_check <= n) {
        m->quiet = midi_out_listened(m->out);
        m->until_check = CHECK_EVERY;
    } else m->until_check -= n;

    float st[2 * 256];
    unsigned done = 0;
    int e = 0;
    while (done < n) {
        while (e < m->n_ev && m->ev[e].pos <= (int)done) {
            msynth_msg(m->synth, m->ev[e].status, m->ev[e].d1, m->ev[e].d2);
            e++;
        }
        unsigned end = e < m->n_ev && (unsigned)m->ev[e].pos < n ? (unsigned)m->ev[e].pos : n;
        if (end - done > 256) end = done + 256;
        msynth_render(m->synth, st, (int)(end - done));
        for (unsigned i = done; i < end; i++) {
            const float *f = st + 2 * (i - done);
            out[i] = m->quiet ? 0.0f : soft_clip((f[0] + f[1]) * 0.5f);
        }
        done = end;
    }
    int k = 0;
    for (; e < m->n_ev; e++, k++) {
        m->ev[k] = m->ev[e];
        m->ev[k].pos = m->ev[k].pos > (int)used ? m->ev[k].pos - (int)used : 0;
    }
    m->n_ev = k;
}
