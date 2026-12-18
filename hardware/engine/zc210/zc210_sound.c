/*
 * Zelda Classic 2.10's sounds and music (zc_sys.cpp's custom sound
 * system): a voice for each of sfx.dat's samples, started, looped, panned
 * and stopped as ZC does; and its MIDI tunes (zelda.dat's and the
 * quest's) through GEMU's SoundFont synth (audio/midisynth, audio/smf).
 *
 * What's playing, and where, is game state (G.voice, G.sel_music,
 * G.music_player), so a savestate has it; the synth's voices aren't: after
 * a load the sequencer puts the channels back as they were (smf_restore)
 * and the notes start again with the next ones.
 */
#include "gemu/util.h"
#include "zc210_int.h"
#include "sf2.h"
#include "midisynth.h"
#include "smf.h"
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(SmfPlayer) <= sizeof G.music_player, "G.music_player is too small");

#define SFX_VOL   255           /* (zc_sys.cpp's sfx_vol, music_vol: at full) */
#define MUSIC_VOL 255
#define PAN_STYLE 1             /* (ZC's default: "1/2") */

static struct {
    int        rate;            /* the output's */
    Sf2Bank   *bank;
    MidiSynth *synth;
    SmfSong   *songs[ZC_MAXMUSIC];   /* tunes[]: zelda.dat's, then the quest's */
    int        loaded_for;      /* the song G.sel_music was set up for (-1: none) */
    char       sf2_path[4096];
} S = { .rate = 48000, .loaded_for = -1 };

/* The synth, with the reverb the game's music has: a medium room, and
 * some on every tune (the built-in overworld one sets CC91 to 0) */
static MidiSynth *new_synth(int rate)
{
    MidiSynth *m = msynth_new(S.bank, rate);
    if (m) {
        msynth_set_reverb(m, 0.5f, 0.3f, 1.0f, 0.9f);
        msynth_set_reverb_send(m, 0.15f);
    }
    return m;
}

/* Netplay runs a copy of the game for each player: the one watched is
 * heard, the others' music and sounds go on in their G, silently.  (The
 * synth isn't the game's state: only the copy heard touches it.) */
ZcGame *zc_audible;

static bool audible(void)
{
    return !zc_audible || zc_g == zc_audible;
}

static MidiSynth *synth(void)
{
    return audible() ? S.synth : NULL;
}

void zc_sound_set_audible(ZcGame *g)
{
    if (g == zc_audible)
        return;
    zc_audible = g;
    S.loaded_for = -1;          /* (the synth's channels as that copy's music has them) */
    if (S.synth)
        msynth_reset(S.synth);
    /* what that copy started while unheard never moved on: only its loops
     * (the sea, the boss's roar) carry on (cosmetic: no hash, no logic) */
    if (g)
        for (int i = 0; i < SFX_COUNT; i++)
            if (!g->voice[i].loop)
                g->voice[i].on = 0;
}

static SmfPlayer *player(void)
{
    return (SmfPlayer *)(void *)G.music_player;
}

static const ZcTune *tune(int i)
{
    if (i < 0 || i >= ZC_MAXMUSIC)
        return NULL;
    return i < MUSIC_COUNT ? &zc_sys.music[i] : (Q ? &Q->tunes[i - MUSIC_COUNT] : NULL);
}

/* ── Sound effects ───────────────────────────────────────────────────────── */

static bool sfx_ok(int i)
{
    return i > 0 && i < SFX_COUNT && zc_sys.sfx[i].data;
}

/* sfx(index, pan, loop): from the start, whether or not it's playing */
void sfx_loop(int i, int pan, bool loop)
{
    if (!sfx_ok(i))
        return;
    G.voice[i].on = 1;
    G.voice[i].paused = 0;
    G.voice[i].loop = loop;
    G.voice[i].pan = (uint8_t)pan;
    G.voice[i].pos = G.voice[i].frac = 0;
}

/* cont_sfx: start it looping if it isn't playing; else leave it be */
void cont_sfx(int i)
{
    if (!sfx_ok(i))
        return;
    if (!G.voice[i].on || (G.voice[i].pos == 0 && G.voice[i].frac == 0)) {
        G.voice[i].on = 1;
        G.voice[i].paused = 0;
        G.voice[i].loop = 1;
        G.voice[i].pos = G.voice[i].frac = 0;
    }
}

void adjust_sfx(int i, int pan, bool loop)
{
    if (i <= 0 || i >= SFX_COUNT || !G.voice[i].on)
        return;
    G.voice[i].loop = loop;
    G.voice[i].pan = (uint8_t)pan;
}

void stop_sfx(int i)
{
    if (i > 0 && i < SFX_COUNT)
        G.voice[i].on = 0;
}

/* Allegro's voice_stop / voice_start: held where it is, then on again */
void pause_sfx(int i)
{
    if (i > 0 && i < SFX_COUNT && G.voice[i].on)
        G.voice[i].paused = 1;
}

void resume_sfx(int i)
{
    if (i > 0 && i < SFX_COUNT)
        G.voice[i].paused = 0;
}

void kill_sfx(void)
{
    for (int i = 0; i < SFX_COUNT; i++)
        G.voice[i].on = 0;
}

static int vbound(int x, int lo, int hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

int pan(int x)
{
    switch (PAN_STYLE) {
    case 1:  return vbound((x >> 1) + 68, 0, 255);
    case 2:  return vbound(((x * 3) >> 2) + 36, 0, 255);
    case 3:  return vbound(x, 0, 255);
    default: return 128;
    }
}

/* maps.cpp's: the screen's sea, or its boss roaring */
void map_bkgsfx(void)
{
    if (G.tmpscr0.flags & fSEA)
        cont_sfx(SFX_SEA);
    if ((G.tmpscr0.flags & fROAR) && !(G.lvlitems[G.level] & liBOSS)) {
        if (G.tmpscr0.flags3 & fDODONGO)
            cont_sfx(SFX_DODONGO);
        else if (G.tmpscr0.flags2 & fVADER)
            cont_sfx(SFX_VADER);
        else
            cont_sfx(SFX_ROAR);
    }
}

/* The voices, added in: Allegro's mixer's way, the nearest sample, each
 * side 2 x its share of the pan (clipped at full) */
static void mix_sfx(float *l, float *r, unsigned n)
{
    for (int i = 1; i < SFX_COUNT; i++) {
        if (!G.voice[i].on || G.voice[i].paused)
            continue;
        const ZcSample *z = &zc_sys.sfx[i];
        if (!z->data || !z->len) {
            G.voice[i].on = 0;
            continue;
        }
        float vol = SFX_VOL / 255.0f / 32768.0f * 0.5f;
        int p = G.voice[i].pan;
        float lv = vol * fminf(1.0f, (255 - p) * 2 / 255.0f);
        float rv = vol * fminf(1.0f, p * 2 / 255.0f);
        uint64_t step = ((uint64_t)z->freq << 16) / (uint64_t)S.rate;
        uint64_t at = (uint64_t)G.voice[i].pos << 16 | G.voice[i].frac;
        uint64_t end = (uint64_t)z->len << 16;
        for (unsigned k = 0; k < n; k++) {
            if (at >= end) {
                if (!G.voice[i].loop) {
                    G.voice[i].on = 0;
                    break;
                }
                at %= end;
            }
            uint32_t f = (uint32_t)(at >> 16);
            float sl, sr;
            if (z->stereo) {
                sl = z->data[2 * f];
                sr = z->data[2 * f + 1];
            } else {
                sl = sr = z->data[f];
            }
            l[k] += sl * lv;
            r[k] += sr * rv;
            at += step;
        }
        G.voice[i].pos = (uint32_t)(at >> 16);
        G.voice[i].frac = (uint32_t)(at & 0xFFFF);
    }
}

/* ── Music ───────────────────────────────────────────────────────────────── */

static SmfSong *song(int i)
{
    if (i < 0 || i >= ZC_MAXMUSIC)
        return NULL;
    if (!S.songs[i]) {
        const ZcTune *t = tune(i);
        if (!t || !t->smf)
            return NULL;
        char err[200];
        S.songs[i] = smf_parse(t->smf, t->smf_len, err, sizeof err);
    }
    return S.songs[i];
}

/* the tune's beats, in its ticks (-1 stays -1) */
static int32_t beats(const SmfSong *s, int32_t b)
{
    return b < 0 ? -1 : b * smf_ppqn(s);
}

void music_stop(void)
{
    if (G.music_on && (S.synth || G.np_players))
        smf_stop(player(), synth());
    G.music_on = 0;
}

bool zc_music_playing(void)
{
    if (G.np_players) {
        /* netplay: by the frames since it started, not by what's been heard
         * (the same on every player's machine, with or without the synth) */
        if (!G.music_on)
            return false;
        const ZcTune *t = tune(G.sel_music);
        SmfSong *s = song(G.sel_music);
        if (!t || !s)
            return false;
        if (t->loop)
            return true;
        uint64_t from = t->start > 0 ? smf_us_at(s, (uint32_t)beats(s, t->start)) : 0;
        uint64_t len = smf_us_at(s, smf_length_ticks(s));
        uint64_t played = (uint64_t)(uint32_t)(G.frame - G.music_start) * 1000000u / 60u;
        return from + played < len;
    }
    return G.music_on && smf_playing(player());
}

/* jukebox: a tune, from its start (or where it starts), unless it's
 * already playing */
bool zc_has_tune(int index)
{
    return song(index) != NULL;
}

void jukebox(int index)
{
    if (index < 0)
        index = ZC_MAXMUSIC - 1;
    if (index >= ZC_MAXMUSIC)
        index = 0;
    if (index == G.sel_music && zc_music_playing())
        return;
    G.sel_music = index;
    music_stop();
    SmfSong *s = song(index);
    const ZcTune *t = tune(index);
    if (!s || !t)
        return;
    smf_play(player(), s, S.rate, t->loop, beats(s, t->loop_start), beats(s, t->loop_end));
    if (t->start > 0 && (S.synth || G.np_players))
        smf_seek(player(), s, synth(), (uint32_t)beats(s, t->start));
    G.music_on = 1;
    G.music_start = G.frame;
    if (audible())
        S.loaded_for = index;
}

void play_DmapMusic(void)
{
    int m = Q->dmaps[G.dmap].midi;
    switch (m) {
    case 1:  jukebox(MUSIC_OVERWORLD); break;
    case 2:  jukebox(MUSIC_DUNGEON); break;
    case 3:  jukebox(MUSIC_LEVEL9); break;
    default:
        if (m >= 4 && m < 4 + ZC_MAXMIDIS)
            jukebox(m - 4 + MUSIC_COUNT);
        else
            music_stop();
    }
}

static void mix_music(float *l, float *r, unsigned n)
{
    if (!G.music_on || !S.synth)
        return;
    SmfSong *s = song(G.sel_music);
    const ZcTune *t = tune(G.sel_music);
    if (!s || !t) {
        G.music_on = 0;
        return;
    }
    if (S.loaded_for != G.sel_music) {   /* (after a load) */
        smf_restore(player(), s, S.synth);
        S.loaded_for = G.sel_music;
    }
    float buf[2 * 256];
    float vol = (float)((t->volume < 255 ? t->volume : 255) * MUSIC_VOL >> 8) / 255.0f;
    while (n) {
        unsigned k = n < 256 ? n : 256;
        smf_render(player(), s, S.synth, buf, (int)k);
        for (unsigned j = 0; j < k; j++) {
            l[j] += buf[2 * j] * vol;
            r[j] += buf[2 * j + 1] * vol;
        }
        l += k;
        r += k;
        n -= k;
    }
    if (!smf_playing(player()) && !G.np_players)   /* (netplay: zc_music_playing's frames say) */
        G.music_on = 0;
}

/* ── The engine's side ───────────────────────────────────────────────────── */

/* Find the SoundFont: given, else sf2/default.sf2 (or default.sf2) in the
 * system directory, beside the quest, in the current directory */
static Sf2Bank *find_sf2(const char *given, const char *dir, const char *qst, char *warn, size_t wl)
{
    char err[300] = "";
    if (given && *given) {
        Sf2Bank *b = sf2_load_file(given, err, sizeof err);
        if (!b)
            snprintf(warn, wl, "%s", err);
        return b;
    }
    char qdir[4096] = ".";
    size_t qdir_len = qst ? (size_t)(gemu_path_base(qst) - qst) : 0;
    if (qdir_len)   /* the quest's directory, '\' too on Windows */
        snprintf(qdir, sizeof qdir, "%.*s", (int)(qdir_len - 1), qst);
    const char *dirs[3] = { dir, qdir, "." };
    for (int i = 0; i < 3; i++) {
        if (!dirs[i])
            continue;
        static const char *const names[] = { "sf2/default.sf2", "default.sf2" };
        for (int k = 0; k < 2; k++) {
            snprintf(S.sf2_path, sizeof S.sf2_path, "%s/%s", dirs[i], names[k]);
            FILE *f = fopen(S.sf2_path, "rb");
            if (!f)
                continue;
            fclose(f);
            Sf2Bank *b = sf2_load_file(S.sf2_path, err, sizeof err);
            if (b)
                return b;
        }
    }
    snprintf(warn, wl, "no SoundFont (sf2/default.sf2 in the -L directory or beside the quest); "
             "no music");
    return NULL;
}

void zc_sound_load(const char *sf2, const char *dir, const char *qst, char *warn, size_t wl)
{
    zc_sound_unload();
    warn[0] = 0;
    if ((S.bank = find_sf2(sf2, dir, qst, warn, wl)))
        S.synth = new_synth(S.rate);
}

void zc_sound_unload(void)
{
    for (int i = 0; i < ZC_MAXMUSIC; i++) {
        smf_free(S.songs[i]);
        S.songs[i] = NULL;
    }
    msynth_free(S.synth);
    sf2_free(S.bank);
    S.synth = NULL;
    S.bank = NULL;
    S.loaded_for = -1;
}

/* After a state's loaded: the music's channels as they were */
void zc_sound_post_load(void)
{
    S.loaded_for = -1;
    if (S.synth)
        msynth_reset(S.synth);
}

void zc210_audio_rate(int rate)
{
    if (rate <= 0 || rate == S.rate)
        return;
    S.rate = rate;
    if (S.bank) {
        msynth_free(S.synth);
        S.synth = new_synth(rate);
        S.loaded_for = -1;
    }
}

void zc210_audio(float *l, float *r, unsigned n)
{
    memset(l, 0, n * sizeof *l);
    memset(r, 0, n * sizeof *r);
    if (!Q || G.viewer)
        return;
    mix_music(l, r, n);
    mix_sfx(l, r, n);
}
