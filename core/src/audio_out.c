/* Audio output with fade-out on underrun - see gemu/audio_out.h.
 *
 * One producer (the emulator thread, gemu_audio_queue) and one consumer
 * (SDL's audio callback) share a ring with free-running indices, so
 * neither ever waits for the other.
 *
 * Linux with ALSA, when SDL's audio won't start (no SDL module with
 * --enable-modules, or no SDL audio driver): a thread of our own runs the
 * same callback and writes what it makes to ALSA's default device. */
#include "gemu/audio_out.h"
#include <SDL2/SDL.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef GEMU_DELAY_SDL
/* Windows without SDL2.dll: waveOut (audio_out_win32.c) plays instead.
 * Whether it's there never changes, so every GemuAudioOut of the run is
 * really a GemuWaveOut then. */
#include "gemu/audio_out_win32.h"
#include "gemu/sdl_dll.h"
#define WAVEOUT() gemu_sdl_dll_missing(false)
#define WO(a) ((GemuWaveOut *)(a))
#endif

#if defined(HAVE_ALSA) && !defined(_WIN32)
#  define GEMU_AUDIO_ALSA
#  include <alsa/asoundlib.h>
#  include <pthread.h>
#  define ALSA_PERIOD 256          /* frames per write */
#  define ALSA_LATENCY_US 40000    /* the device's own buffer */
#endif

#define RING (1u << 15)   /* samples: 0.7 s at 44.1 kHz, far above any run loop's queue */

struct GemuAudioOut {
    SDL_AudioDeviceID dev;
    float             ring[RING];
    atomic_uint       r, w;            /* free-running: w - r samples are waiting */
    atomic_uint       underruns;
    /* the callback's own */
    unsigned          channels;
    float             last[2];         /* last sample per channel */
    float             tail[2];         /* faded level per channel */
    float             gain;            /* the stream's share of the mix: 0 after an underrun, ramping to 1 */
    float             fade, ramp;      /* per-sample decay and ramp step */
    bool              starved;
#ifdef GEMU_AUDIO_ALSA
    snd_pcm_t        *pcm;             /* non-NULL: ALSA, not SDL */
    pthread_t         thread;
    pthread_mutex_t   lock;            /* the callback's state, as SDL_LockAudioDevice */
    atomic_bool       stop;
#endif
};

static atomic_uint all_underruns;     /* every device's, for GEMU_STATS */

static void callback(void *ud, Uint8 *stream, int len) {
    GemuAudioOut *a = ud;
    float *out = (float *)stream;
    int n = len / (int)sizeof(float);
    unsigned r = atomic_load_explicit(&a->r, memory_order_relaxed);
    unsigned w = atomic_load_explicit(&a->w, memory_order_acquire);
    for (int i = 0; i < n; i += a->channels) {
        bool available = w - r >= a->channels;
        if (available) {
            a->starved = false;
            if (a->gain < 1.0f) {
                a->gain += a->ramp;
                if (a->gain > 1.0f) a->gain = 1.0f;
            }
        } else {
            if (!a->starved) {
                a->starved = true;
                atomic_fetch_add_explicit(&a->underruns, 1, memory_order_relaxed);
                atomic_fetch_add_explicit(&all_underruns, 1, memory_order_relaxed);
            }
            a->gain = 0.0f;
        }
        for (unsigned c = 0; c < a->channels; c++) {
            float s;
            if (available) {
                s = a->ring[r++ & (RING - 1)];
                a->tail[c] *= a->fade;
                s = s * a->gain + a->tail[c] * (1.0f - a->gain);
            } else {
                s = a->last[c] * a->fade;
                a->tail[c] = s;
            }
            out[i + c] = a->last[c] = s;
        }
    }
    atomic_store_explicit(&a->r, r, memory_order_release);
}

#ifdef GEMU_AUDIO_ALSA
static void *alsa_thread(void *ud) {
    GemuAudioOut *a = ud;
    float buf[ALSA_PERIOD * 2];
    while (!atomic_load(&a->stop)) {
        pthread_mutex_lock(&a->lock);
        callback(a, (Uint8 *)buf, (int)(ALSA_PERIOD * a->channels * sizeof(float)));
        pthread_mutex_unlock(&a->lock);
        snd_pcm_sframes_t r = snd_pcm_writei(a->pcm, buf, ALSA_PERIOD);
        if (r < 0 && snd_pcm_recover(a->pcm, (int)r, 1) < 0)
            break;
    }
    return NULL;
}

/* ALSA's default device for a (its callback state set), or false. */
static bool alsa_open(GemuAudioOut *a, const char *who, int rate) {
    snd_pcm_t *pcm = NULL;
    int e = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (e < 0) pcm = NULL;
    else e = snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT, SND_PCM_ACCESS_RW_INTERLEAVED,
                                (unsigned)a->channels, (unsigned)rate, 1, ALSA_LATENCY_US);
    if (e < 0) {
        fprintf(stderr, "%s: no audio (SDL: %s; ALSA: %s)\n", who, SDL_GetError(), snd_strerror(e));
        if (pcm) snd_pcm_close(pcm);
        return false;
    }
    a->pcm = pcm;
    pthread_mutex_init(&a->lock, NULL);
    atomic_init(&a->stop, false);
    if (pthread_create(&a->thread, NULL, alsa_thread, a) != 0) {
        fprintf(stderr, "%s: no audio (no thread for ALSA)\n", who);
        pthread_mutex_destroy(&a->lock);
        snd_pcm_close(pcm);
        a->pcm = NULL;
        return false;
    }
    return true;
}

static void alsa_close(GemuAudioOut *a) {
    atomic_store(&a->stop, true);
    pthread_join(a->thread, NULL);
    snd_pcm_drop(a->pcm);
    snd_pcm_close(a->pcm);
    pthread_mutex_destroy(&a->lock);
}
#endif

GemuAudioOut *gemu_audio_open(const char *who, int rate) {
    return gemu_audio_open_channels(who, rate, 1);
}

GemuAudioOut *gemu_audio_open_channels(const char *who, int rate, unsigned channels) {
    if (rate <= 0 || (channels != 1 && channels != 2)) return NULL;
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) return (GemuAudioOut *)gemu_waveout_open(who, rate, channels);
#endif
    GemuAudioOut *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->channels = channels;
    /* Fade with a ~3 ms time constant; crossfade back in over ~2 ms. */
    a->fade = 1.0f - 1.0f / (0.003f * (float)rate);
    a->ramp = 1.0f / (0.002f * (float)rate);
    a->starved = true;   /* the start isn't an underrun; it ramps in like one */
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
#ifdef GEMU_AUDIO_ALSA
        if (alsa_open(a, who, rate)) return a;
#else
        fprintf(stderr, "%s: SDL audio init failed: %s\n", who, SDL_GetError());
#endif
        free(a);
        return NULL;
    }
    SDL_AudioSpec want = {
        .freq = rate, .format = AUDIO_F32SYS, .channels = channels, .samples = 512,
        .callback = callback, .userdata = a,
    }, have;
    a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!a->dev) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
#ifdef GEMU_AUDIO_ALSA
        if (alsa_open(a, who, rate)) return a;
#else
        fprintf(stderr, "%s: SDL_OpenAudioDevice failed: %s\n", who, SDL_GetError());
#endif
        free(a);
        return NULL;
    }
    SDL_PauseAudioDevice(a->dev, 0);
    return a;
}

void gemu_audio_close(GemuAudioOut *a) {
    if (!a) return;
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) { gemu_waveout_close(WO(a)); return; }
#endif
#ifdef GEMU_AUDIO_ALSA
    if (a->pcm) { alsa_close(a); free(a); return; }
#endif
    SDL_CloseAudioDevice(a->dev);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    free(a);
}

void gemu_audio_flush(GemuAudioOut *a) {
    if (!a) return;
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) { gemu_waveout_flush(WO(a)); return; }
#endif
#ifdef GEMU_AUDIO_ALSA
    if (a->pcm) pthread_mutex_lock(&a->lock);
    else
#endif
    SDL_LockAudioDevice(a->dev);
    atomic_store(&a->r, 0);
    atomic_store(&a->w, 0);
    a->last[0] = a->last[1] = a->tail[0] = a->tail[1] = a->gain = 0;
    a->starved = true;
#ifdef GEMU_AUDIO_ALSA
    if (a->pcm) pthread_mutex_unlock(&a->lock);
    else
#endif
    SDL_UnlockAudioDevice(a->dev);
}

void gemu_audio_queue(GemuAudioOut *a, const float *samples, size_t n) {
    if (!a) return;
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) { gemu_waveout_queue(WO(a), samples, n); return; }
#endif
    unsigned w = atomic_load_explicit(&a->w, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&a->r, memory_order_acquire);
    size_t room = RING - (w - r);
    if (n > room) n = room;   /* full: a run loop that isn't pacing - drop the rest */
    n -= n % a->channels;
    for (size_t i = 0; i < n; i++) a->ring[w++ & (RING - 1)] = samples[i];
    atomic_store_explicit(&a->w, w, memory_order_release);
}

void gemu_audio_sink_mono(void *ud, const float *samples, size_t frames) {
    gemu_audio_queue(ud, samples, frames);
}

uint32_t gemu_audio_queued(const GemuAudioOut *a) {
    if (!a) return 0;
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) return gemu_waveout_queued(WO(a));
#endif
    unsigned w = atomic_load_explicit(&((GemuAudioOut *)a)->w, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&((GemuAudioOut *)a)->r, memory_order_acquire);
    return (uint32_t)((w - r) * sizeof(float));
}

uint32_t gemu_audio_underruns(const GemuAudioOut *a) {
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) return gemu_waveout_underruns(WO(a));
#endif
    return a ? atomic_load_explicit(&((GemuAudioOut *)a)->underruns, memory_order_relaxed) : 0;
}

uint32_t gemu_audio_underruns_all(void) {
#ifdef GEMU_DELAY_SDL
    if (WAVEOUT()) return gemu_waveout_underruns_all();
#endif
    return atomic_load_explicit(&all_underruns, memory_order_relaxed);
}
