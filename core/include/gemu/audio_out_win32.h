#pragma once
/*
 * waveOut audio (core/src/audio_out_win32.c): gemu/audio_out.h's functions
 * on waveOut, for Windows.  Builds without SDL (PiXP) use it for all audio;
 * SDL builds hand over to it when SDL2.dll is missing (audio_out.c).
 * GEMU_AUDIO_BUFS sets how many ~12 ms buffers the device keeps;
 * GEMU_AUDIO_DUMP=FILE writes what it played, 16-bit raw (on Win32s, in
 * the device's own format: often 8-bit unsigned mono there).
 */
#ifdef _WIN32
#include <stddef.h>
#include <stdint.h>

typedef struct GemuWaveOut GemuWaveOut;

GemuWaveOut *gemu_waveout_open(const char *who, int rate, unsigned channels);
void         gemu_waveout_close(GemuWaveOut *a);
void         gemu_waveout_flush(GemuWaveOut *a);
void         gemu_waveout_queue(GemuWaveOut *a, const float *samples, size_t n);
uint32_t     gemu_waveout_queued(const GemuWaveOut *a);
uint32_t     gemu_waveout_underruns(const GemuWaveOut *a);
uint32_t     gemu_waveout_underruns_all(void);
#endif
