/* Audio output with fade-out on underrun on waveOut - see gemu/audio_out.h
 * and gemu/audio_out_win32.h.
 *
 * The same ring, fade and crossfade as audio_out.c, played with waveOut
 * instead of SDL's audio callback: PiXP's audio (it has no SDL), and the
 * audio of Windows builds whose SDL2.dll is missing.
 *
 * One producer (the emulator thread, gemu_audio_queue) and one consumer
 * (a playback thread) share a ring with free-running indices, so neither
 * ever waits for the other.  The playback thread keeps nbufs short waveOut
 * buffers in flight and refills each as it comes back (mix(), upstream's
 * callback), so the ring drains a little at a time, as SDL's callback
 * drains it, and run loops that pace themselves to gemu_waveout_queued()
 * keep only a few frames queued.
 *
 * Win32s (Windows 3.1) has no threads or events, and its driver may take
 * only 8-bit mono at 11 or 22 kHz (the Sound Blaster 1.5/2.0's).  There
 * (gemu_win_32s()) the device is opened in the first format it takes -
 * the rate halved or quartered, or 44.1/22.05/11.025 kHz, 16 or 8 bits,
 * the channels or mono - and fed resampled to it; with no callback, its
 * buffers are looked at whenever the emulator queues samples or asks how
 * many are queued (service()).  While Windows' start-up sound still has
 * the device (MMSYSERR_ALLOCATED) the open is tried again, and the
 * samples are dropped meanwhile.
 */
#include "gemu/audio_out.h"
#include "gemu/audio_out_win32.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include "gemu/win32_compat.h"   /* CreateEventW on 95/98/ME */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

/* For PiXP's GEMU_STATS (gemu_display_win32.c): the last device opened,
 * since the last call of pixp_audio_stats(). */
static volatile LONG st_dry, st_wakes, st_level_sum, st_max_gap_ms, st_ring_empty;
static volatile LONG st_open, st_rate, st_bufs, st_frames;

#ifdef GEMU_PIXP
static LARGE_INTEGER st_since;

void pixp_audio_stats(bool *open, double *queued_ms, long *dry, double *max_gap_ms, long *empty,
                      double *took_hz, int *bufs) {
    *open = st_open != 0;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    LONG frames = InterlockedExchange(&st_frames, 0);
    double secs = st_since.QuadPart ? (double)(now.QuadPart - st_since.QuadPart) / freq.QuadPart : 0;
    st_since = now;
    *took_hz = secs > 0 ? frames / secs : 0.0;   /* what the device really played per second */
    *bufs = st_bufs;
    LONG wakes = InterlockedExchange(&st_wakes, 0);
    LONG level = InterlockedExchange(&st_level_sum, 0);
    *queued_ms = wakes && st_rate ? 1000.0 * level / wakes / st_rate : 0.0;
    *dry = InterlockedExchange(&st_dry, 0);
    *max_gap_ms = InterlockedExchange(&st_max_gap_ms, 0);
    *empty = InterlockedExchange(&st_ring_empty, 0);
}
#endif

#define RING   (1u << 15)  /* samples: 0.7 s at 44.1 kHz, far above any run loop's queue */
#define FRAMES 512         /* sample frames per waveOut buffer (~12 ms at 44.1 kHz) */
#define MAX_BUFS 32        /* waveOut buffers in flight: GEMU_AUDIO_BUFS, default DEF_BUFS */
#define MIN_AHEAD 1        /* buffers the device keeps before one goes back short */
#ifdef GEMU_PIXP
#define DEF_BUFS 16        /* ~186 ms: the Pi's driver crackles with 93 ms queued, not 186 (tests/rdp/tone_test.c) */
#else
#define DEF_BUFS 6         /* ~70 ms */
#endif
#define W32S_BUFS 12       /* Win32s: ~140 ms - refilled only once a frame or so */
#define W32S_RETRY_MS 250  /* opening again while the start-up sound plays */
#define W32S_RETRY_FOR 15000

struct GemuWaveOut {
    HWAVEOUT          wo;
    HANDLE            thread, wake;
    volatile LONG     quit;
    CRITICAL_SECTION  lock;            /* mix() against gemu_waveout_flush() */
    int               nbufs;
    FILE             *dump;            /* GEMU_AUDIO_DUMP: what went to the device, 16-bit raw */
    bool              busy[MAX_BUFS];  /* with the device */
    WAVEHDR           hdr[MAX_BUFS];
    int16_t           pcm[MAX_BUFS][FRAMES * 2];
    float             mixbuf[(FRAMES + 4) * 2];
    float             ring[RING];
    atomic_uint       r, w;            /* free-running: w - r samples are waiting */
    atomic_uint       underruns;
    /* the playback thread's own */
    unsigned          channels;
    float             last[2];         /* last sample per channel */
    float             tail[2];         /* faded level per channel */
    float             gain;            /* the stream's share of the mix: 0 after an underrun, ramping to 1 */
    float             fade, ramp;      /* per-sample decay and ramp step */
    bool              starved;
    /* Win32s (w32s): the device's own format, resampled to; no thread */
    bool              w32s;
    int               rate;            /* the emulator's */
    int               dev_rate;
    unsigned          dev_channels, dev_bits;
    unsigned          out_frames;      /* device frames per buffer */
    uint32_t          step, phase;     /* source frames per device frame, 16.16; carried */
    DWORD             retry_at, give_up_at;   /* opening again while the device is busy */
    DWORD             last_done;       /* refill()'s, when there's no thread */
};

static atomic_uint all_underruns;     /* every device's (gemu_waveout_underruns_all) */

/* audio_out.c's SDL audio callback: n samples from the ring into out. */
static void mix(GemuWaveOut *a, float *out, int n) {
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
                InterlockedIncrement(&st_ring_empty);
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

#ifndef _WIN64
/* Win32s: out_frames device frames into buffer i, from the source frames
 * they span (averaged: the rates go down), mono if the device is, in its
 * bits. */
static void submit_converted(GemuWaveOut *a, int i) {
    const unsigned ch = a->channels, dch = a->dev_channels;
    uint32_t end = a->phase + a->out_frames * a->step;
    unsigned need = end >> 16;                   /* source frames this buffer spans */
    if (need > FRAMES + 4) need = FRAMES + 4;
    EnterCriticalSection(&a->lock);
    mix(a, a->mixbuf, (int)(need * ch));
    LeaveCriticalSection(&a->lock);
    uint8_t *out8 = (uint8_t *)a->pcm[i];
    int16_t *out16 = a->pcm[i];
    uint32_t pos = a->phase;
    for (unsigned k = 0; k < a->out_frames; k++) {
        unsigned f0 = pos >> 16, f1 = (pos + a->step) >> 16;
        if (f1 <= f0) f1 = f0 + 1;
        if (f1 > need) f1 = need;
        if (f0 >= f1) f0 = f1 ? f1 - 1 : 0;
        float sum[2] = { 0, 0 };
        for (unsigned f = f0; f < f1; f++)
            for (unsigned c = 0; c < ch; c++) sum[c] += a->mixbuf[f * ch + c];
        float inv = 1.0f / (float)(f1 - f0);
        float v[2] = { sum[0] * inv, sum[1] * inv };
        if (dch == 1 && ch == 2) v[0] = (v[0] + v[1]) * 0.5f;
        else if (dch == 2 && ch == 1) v[1] = v[0];
        for (unsigned c = 0; c < dch; c++) {
            float s = v[c];
            if (s > 1.0f) s = 1.0f;
            if (s < -1.0f) s = -1.0f;
            if (a->dev_bits == 16) *out16++ = (int16_t)(s * 32767.0f);
            else *out8++ = (uint8_t)(int)(128.0f + s * 127.0f);
        }
        pos += a->step;
    }
    a->phase = end - (need << 16);
    if (a->dump) fwrite(a->pcm[i], 1, a->hdr[i].dwBufferLength, a->dump);
    a->hdr[i].dwFlags &= ~WHDR_DONE;
    a->busy[i] = true;
    if (waveOutWrite(a->wo, &a->hdr[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
        a->hdr[i].dwFlags |= WHDR_DONE;
        a->busy[i] = false;
    }
}
#endif

/* Mix into buffer i and hand it to waveOut. */
static void submit(GemuWaveOut *a, int i) {
    int n = FRAMES * (int)a->channels;
    unsigned waiting = atomic_load(&a->w) - atomic_load(&a->r);
    InterlockedExchangeAdd(&st_level_sum, (LONG)(waiting / a->channels));
    InterlockedIncrement(&st_wakes);
    InterlockedExchangeAdd(&st_frames, FRAMES);
#ifndef _WIN64
    if (a->w32s) {
        submit_converted(a, i);
        return;
    }
#endif
    EnterCriticalSection(&a->lock);
    mix(a, a->mixbuf, n);
    LeaveCriticalSection(&a->lock);
    for (int k = 0; k < n; k++) {
        float s = a->mixbuf[k];
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        a->pcm[i][k] = (int16_t)(s * 32767.0f);
    }
    if (a->dump) fwrite(a->pcm[i], 2, (size_t)n, a->dump);
    a->hdr[i].dwFlags &= ~WHDR_DONE;
    a->busy[i] = true;
    waveOutWrite(a->wo, &a->hdr[i], sizeof(WAVEHDR));
}

/* Buffers back from the device refilled.  The Pi's driver hands buffers
 * back in bursts (up to ~70 ms apart).  Refilled all at once they would
 * empty the ring - the gaps played as silence - and the emulator, paced to
 * the ring, would wait while it is full in between.  So a buffer goes back
 * only with a whole buffer's worth in the ring, unless the device is
 * nearly out. */
static void refill(GemuWaveOut *a, DWORD *last) {
    const unsigned whole = FRAMES * a->channels;
    int finished = 0, queued = 0;
    for (int i = 0; i < a->nbufs; i++) {
        if (!a->busy[i]) continue;
        if (a->hdr[i].dwFlags & WHDR_DONE) { a->busy[i] = false; finished++; }
        else queued++;
    }
    if (finished) {
        DWORD now = GetTickCount();
        if ((LONG)(now - *last) > st_max_gap_ms) st_max_gap_ms = (LONG)(now - *last);
        *last = now;
        if (!queued) InterlockedIncrement(&st_dry);   /* the device had nothing left */
    }
    for (int i = 0; i < a->nbufs && !a->quit; i++) {
        if (a->busy[i]) continue;
        unsigned waiting = atomic_load(&a->w) - atomic_load(&a->r);
        if (waiting < whole && queued >= MIN_AHEAD) break;
        submit(a, i);
        queued++;
    }
}

static DWORD WINAPI playback(void *ud) {
    GemuWaveOut *a = ud;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (int i = 0; i < a->nbufs; i++) submit(a, i);
    DWORD last = GetTickCount();
    while (!a->quit) {
        WaitForSingleObject(a->wake, 4);   /* the ring is looked at every few ms */
        refill(a, &last);
    }
    return 0;
}

#ifndef _WIN64
/* ── Win32s: no thread, the device's own format ──────────────────────────── */

static MMRESULT w32s_open_as(GemuWaveOut *a, int r, unsigned ch, unsigned bits, DWORD flags) {
    WAVEFORMATEX f = {
        .wFormatTag = WAVE_FORMAT_PCM, .nChannels = (WORD)ch, .nSamplesPerSec = (DWORD)r,
        .wBitsPerSample = (WORD)bits, .nBlockAlign = (WORD)(ch * bits / 8),
    };
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    return waveOutOpen(flags & WAVE_FORMAT_QUERY ? NULL : &a->wo, WAVE_MAPPER, &f, 0, 0, flags);
}

/* The first format the device takes: the emulator's rate, half, a quarter,
 * then the usual three; 16 bits then 8; its channels then mono.  (Asking
 * works while another program has the device.) */
static bool w32s_choose(GemuWaveOut *a) {
    const int rates[] = { a->rate, a->rate / 2, a->rate / 4, 44100, 22050, 11025 };
    const unsigned bitses[] = { 16, 8 }, chans[] = { a->channels, 1 };
    for (unsigned r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        if (rates[r] < 4000) continue;
        unsigned out_frames = (unsigned)((uint64_t)FRAMES * (unsigned)rates[r] / (unsigned)a->rate);
        if (!out_frames) continue;
        for (unsigned b = 0; b < 2; b++)
            for (unsigned c = 0; c < 2; c++) {
                if (c && chans[c] == chans[0]) continue;
                size_t bytes = (size_t)out_frames * chans[c] * bitses[b] / 8;
                if (bytes > sizeof a->pcm[0]) continue;
                if (w32s_open_as(a, rates[r], chans[c], bitses[b], WAVE_FORMAT_QUERY)) continue;
                a->dev_rate = rates[r];
                a->dev_channels = chans[c];
                a->dev_bits = bitses[b];
                a->out_frames = out_frames;
                a->step = (uint32_t)(((uint64_t)(unsigned)a->rate << 16) / (unsigned)rates[r]);
                for (int i = 0; i < a->nbufs; i++) {
                    a->hdr[i].lpData = (LPSTR)a->pcm[i];
                    a->hdr[i].dwBufferLength = (DWORD)bytes;
                }
                return true;
            }
    }
    return false;
}

/* Open in the format chosen; the buffers prepared and the first ones sent.
 * MMSYSERR_ALLOCATED: someone else has it (Windows' start-up sound) - try
 * again later. */
static MMRESULT w32s_try_open(GemuWaveOut *a) {
    MMRESULT mr = w32s_open_as(a, a->dev_rate, a->dev_channels, a->dev_bits, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR) {
        a->wo = NULL;
        return mr;
    }
    for (int i = 0; i < a->nbufs; i++) {
        waveOutPrepareHeader(a->wo, &a->hdr[i], sizeof(WAVEHDR));
        a->hdr[i].dwFlags |= WHDR_DONE;          /* free */
    }
    a->last_done = GetTickCount();
    for (int i = 0; i < a->nbufs; i++) submit(a, i);   /* the device starts with silence */
    st_open = 1;
    return mr;
}

/* What the playback thread does elsewhere, done when the emulator comes by:
 * buffers back from the device refilled, or the open tried again. */
static void service(GemuWaveOut *a) {
    if (a->wo) {
        refill(a, &a->last_done);
        return;
    }
    DWORD now = GetTickCount();
    if ((LONG)(now - a->retry_at) < 0 || (LONG)(now - a->give_up_at) >= 0) return;
    a->retry_at = now + W32S_RETRY_MS;
    if (w32s_try_open(a) == MMSYSERR_NOERROR) a->starved = true;
}

static bool w32s_open(GemuWaveOut *a, const char *who) {
    if (!w32s_choose(a)) {
        fprintf(stderr, "%s: no audio output (the device takes no 8- or 16-bit PCM format)\n", who);
        return false;
    }
    MMRESULT mr = w32s_try_open(a);
    if (mr == MMSYSERR_ALLOCATED) {          /* the start-up sound: once it's done */
        a->retry_at = GetTickCount() + W32S_RETRY_MS;
        a->give_up_at = GetTickCount() + W32S_RETRY_FOR;
    } else if (mr != MMSYSERR_NOERROR) {
        fprintf(stderr, "%s: no audio output (waveOutOpen failed: %u)\n", who, (unsigned)mr);
        return false;
    }
    return true;
}
#endif

/* What CALLBACK_EVENT does, for a winmm without it (NT 3.1): the event set
 * on open, on each buffer done and on close.  SetEvent is one of the few
 * calls a waveOut callback may make. */
static void CALLBACK wake_by_function(HWAVEOUT wo, UINT msg, DWORD_PTR event, DWORD_PTR p1,
                                      DWORD_PTR p2) {
    (void)wo; (void)msg; (void)p1; (void)p2;
    SetEvent((HANDLE)event);
}

GemuWaveOut *gemu_waveout_open(const char *who, int rate, unsigned channels) {
    if (rate <= 0 || (channels != 1 && channels != 2)) return NULL;
    GemuWaveOut *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->channels = channels;
    const char *dump = getenv("GEMU_AUDIO_DUMP");
    if (dump && *dump) a->dump = fopen(dump, "wb");
    const char *nb = getenv("GEMU_AUDIO_BUFS");
    a->nbufs = nb && atoi(nb) >= 2 ? atoi(nb) : DEF_BUFS;
    if (a->nbufs > MAX_BUFS) a->nbufs = MAX_BUFS;
    /* Fade with a ~3 ms time constant; crossfade back in over ~2 ms. */
    a->fade = 1.0f - 1.0f / (0.003f * (float)rate);
    a->ramp = 1.0f / (0.002f * (float)rate);
    a->starved = true;   /* the start isn't an underrun; it ramps in like one */
    InitializeCriticalSection(&a->lock);
#ifndef _WIN64
    if (gemu_win_32s()) {                    /* no thread, no event: service() */
        a->w32s = true;
        a->rate = rate;
        if (!(nb && atoi(nb) >= 2)) a->nbufs = W32S_BUFS;
        if (!w32s_open(a, who)) {
            DeleteCriticalSection(&a->lock);
            if (a->dump) fclose(a->dump);
            free(a);
            return NULL;
        }
        st_rate = rate;
        st_bufs = a->nbufs;
        return a;
    }
#endif
    a->wake = CreateEventW(NULL, FALSE, FALSE, NULL);

    WAVEFORMATEX fmt = {
        .wFormatTag = WAVE_FORMAT_PCM, .nChannels = (WORD)channels,
        .nSamplesPerSec = (DWORD)rate, .wBitsPerSample = 16,
        .nBlockAlign = (WORD)(2 * channels), .nAvgBytesPerSec = (DWORD)rate * 2 * channels,
    };
    MMRESULT mr = a->wake ? waveOutOpen(&a->wo, WAVE_MAPPER, &fmt, (DWORD_PTR)a->wake, 0,
                                        CALLBACK_EVENT)
                          : MMSYSERR_NOMEM;
    if (mr == MMSYSERR_INVALFLAG)    /* NT 3.1: no CALLBACK_EVENT - the same, by function */
        mr = waveOutOpen(&a->wo, WAVE_MAPPER, &fmt, (DWORD_PTR)wake_by_function,
                         (DWORD_PTR)a->wake, CALLBACK_FUNCTION);
    if (mr != MMSYSERR_NOERROR) {
        fprintf(stderr, "%s: no audio output (waveOutOpen failed: %u)\n", who, (unsigned)mr);
        if (a->wake) CloseHandle(a->wake);
        DeleteCriticalSection(&a->lock);
        free(a);
        return NULL;
    }
    for (int i = 0; i < a->nbufs; i++) {
        a->hdr[i].lpData = (LPSTR)a->pcm[i];
        a->hdr[i].dwBufferLength = FRAMES * 2 * channels;
        waveOutPrepareHeader(a->wo, &a->hdr[i], sizeof(WAVEHDR));
    }
    st_rate = rate;
    st_bufs = a->nbufs;
    st_open = 1;
    /* the thread id isn't wanted, but NT 3.1 writes it without checking
     * for NULL (later Windows allow NULL) */
    DWORD tid;
    a->thread = CreateThread(NULL, 0, playback, a, 0, &tid);
    if (!a->thread) {
        fprintf(stderr, "%s: no audio output (CreateThread failed)\n", who);
        gemu_waveout_close(a);
        return NULL;
    }
    return a;
}

void gemu_waveout_close(GemuWaveOut *a) {
    if (!a) return;
    if (a->w32s) {
        if (a->wo) {
            waveOutReset(a->wo);
            for (int i = 0; i < a->nbufs; i++)
                waveOutUnprepareHeader(a->wo, &a->hdr[i], sizeof(WAVEHDR));
            waveOutClose(a->wo);
        }
        DeleteCriticalSection(&a->lock);
        if (a->dump) fclose(a->dump);
        free(a);
        return;
    }
    a->quit = 1;
    if (a->thread) {
        SetEvent(a->wake);
        WaitForSingleObject(a->thread, INFINITE);
        CloseHandle(a->thread);
    }
    waveOutReset(a->wo);
    for (int i = 0; i < a->nbufs; i++)
        waveOutUnprepareHeader(a->wo, &a->hdr[i], sizeof(WAVEHDR));
    waveOutClose(a->wo);
    CloseHandle(a->wake);
    DeleteCriticalSection(&a->lock);
    if (a->dump) fclose(a->dump);
    free(a);
}

void gemu_waveout_flush(GemuWaveOut *a) {
    if (!a) return;
    EnterCriticalSection(&a->lock);
    atomic_store(&a->r, 0);
    atomic_store(&a->w, 0);
    a->last[0] = a->last[1] = a->tail[0] = a->tail[1] = a->gain = 0;
    a->starved = true;
    LeaveCriticalSection(&a->lock);
}

void gemu_waveout_queue(GemuWaveOut *a, const float *samples, size_t n) {
    if (!a) return;
#ifndef _WIN64
    if (a->w32s) {
        service(a);
        if (!a->wo) return;       /* not open (yet): nothing would play them */
    }
#endif
    unsigned w = atomic_load_explicit(&a->w, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&a->r, memory_order_acquire);
    size_t room = RING - (w - r);
    if (n > room) n = room;   /* full: a run loop that isn't pacing - drop the rest */
    n -= n % a->channels;
    for (size_t i = 0; i < n; i++) a->ring[w++ & (RING - 1)] = samples[i];
    atomic_store_explicit(&a->w, w, memory_order_release);
}

uint32_t gemu_waveout_queued(const GemuWaveOut *a) {
    if (!a) return 0;
#ifndef _WIN64
    if (a->w32s) service((GemuWaveOut *)a);   /* the emulator waits on this: keep it draining */
#endif
    unsigned w = atomic_load_explicit(&((GemuWaveOut *)a)->w, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&((GemuWaveOut *)a)->r, memory_order_acquire);
    return (uint32_t)((w - r) * sizeof(float));
}

uint32_t gemu_waveout_underruns(const GemuWaveOut *a) {
    return a ? atomic_load_explicit(&((GemuWaveOut *)a)->underruns, memory_order_relaxed) : 0;
}

uint32_t gemu_waveout_underruns_all(void) {
    return atomic_load_explicit(&all_underruns, memory_order_relaxed);
}

#ifdef GEMU_NO_SDL
/* No SDL (PiXP): gemu/audio_out.h is waveOut's */
GemuAudioOut *gemu_audio_open(const char *who, int rate) {
    return (GemuAudioOut *)gemu_waveout_open(who, rate, 1);
}
GemuAudioOut *gemu_audio_open_channels(const char *who, int rate, unsigned channels) {
    return (GemuAudioOut *)gemu_waveout_open(who, rate, channels);
}
void gemu_audio_close(GemuAudioOut *a) { gemu_waveout_close((GemuWaveOut *)a); }
void gemu_audio_flush(GemuAudioOut *a) { gemu_waveout_flush((GemuWaveOut *)a); }
void gemu_audio_queue(GemuAudioOut *a, const float *samples, size_t n) {
    gemu_waveout_queue((GemuWaveOut *)a, samples, n);
}
uint32_t gemu_audio_queued(const GemuAudioOut *a) { return gemu_waveout_queued((const GemuWaveOut *)a); }
uint32_t gemu_audio_underruns(const GemuAudioOut *a) {
    return gemu_waveout_underruns((const GemuWaveOut *)a);
}
uint32_t gemu_audio_underruns_all(void) { return gemu_waveout_underruns_all(); }
#endif
