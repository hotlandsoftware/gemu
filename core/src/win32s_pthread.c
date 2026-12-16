/*
 * win32s_pthread.c - winpthreads on Win32s (Windows 3.1): one thread only.
 *
 * Win32s has no threads, and no events or semaphores either: CreateThread,
 * CreateEvent and CreateSemaphore fail there (ERROR_CALL_NOT_IMPLEMENTED).
 * winpthreads makes its mutexes and condition variables with them, so on
 * Win32s pthread_mutex_init fails with EAGAIN, and unlocking such a mutex
 * - or one never initialised but by PTHREAD_MUTEX_INITIALIZER - crashes.
 *
 * gemu-nosse-crtdll.exe, the build Win32s runs (it has crtdll.dll, not
 * msvcrt.dll), is linked with --wrap for the pthread calls gemu makes
 * (configure), so they come here first: on Win32s, with one thread, a lock
 * has nothing to wait for, a condition no one to signal it, and
 * pthread_create fails (EAGAIN) - what gemu does when a thread can't start
 * (no network thread, no monitor); everywhere else, winpthreads' own.
 */
#if defined(_WIN32) && !defined(_WIN64) && defined(GEMU_CRTDLL)   /* the --wrap build only */
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include "gemu/win32_compat.h"

int __real_pthread_create(pthread_t *th, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);
int __real_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a);
int __real_pthread_mutex_destroy(pthread_mutex_t *m);
int __real_pthread_mutex_lock(pthread_mutex_t *m);
int __real_pthread_mutex_trylock(pthread_mutex_t *m);
int __real_pthread_mutex_unlock(pthread_mutex_t *m);
int __real_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a);
int __real_pthread_cond_destroy(pthread_cond_t *c);
int __real_pthread_cond_signal(pthread_cond_t *c);
int __real_pthread_cond_broadcast(pthread_cond_t *c);
int __real_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int __real_pthread_cond_timedwait32(pthread_cond_t *c, pthread_mutex_t *m, const struct _timespec32 *t);
int __real_pthread_cond_timedwait64(pthread_cond_t *c, pthread_mutex_t *m, const struct _timespec64 *t);

int __wrap_pthread_create(pthread_t *th, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    if (gemu_win_32s()) return EAGAIN;
    return __real_pthread_create(th, attr, fn, arg);
}

int __wrap_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) {
    return gemu_win_32s() ? 0 : __real_pthread_mutex_init(m, a);
}

int __wrap_pthread_mutex_destroy(pthread_mutex_t *m) {
    return gemu_win_32s() ? 0 : __real_pthread_mutex_destroy(m);
}

int __wrap_pthread_mutex_lock(pthread_mutex_t *m) {
    return gemu_win_32s() ? 0 : __real_pthread_mutex_lock(m);
}

int __wrap_pthread_mutex_trylock(pthread_mutex_t *m) {
    return gemu_win_32s() ? 0 : __real_pthread_mutex_trylock(m);
}

int __wrap_pthread_mutex_unlock(pthread_mutex_t *m) {
    return gemu_win_32s() ? 0 : __real_pthread_mutex_unlock(m);
}

int __wrap_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a) {
    return gemu_win_32s() ? 0 : __real_pthread_cond_init(c, a);
}

int __wrap_pthread_cond_destroy(pthread_cond_t *c) {
    return gemu_win_32s() ? 0 : __real_pthread_cond_destroy(c);
}

int __wrap_pthread_cond_signal(pthread_cond_t *c) {
    return gemu_win_32s() ? 0 : __real_pthread_cond_signal(c);
}

int __wrap_pthread_cond_broadcast(pthread_cond_t *c) {
    return gemu_win_32s() ? 0 : __real_pthread_cond_broadcast(c);
}

/* No other thread could signal it: a spurious wake-up (allowed), so the
 * caller looks at its condition again. */
int __wrap_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    return gemu_win_32s() ? 0 : __real_pthread_cond_wait(c, m);
}

int __wrap_pthread_cond_timedwait32(pthread_cond_t *c, pthread_mutex_t *m, const struct _timespec32 *t) {
    return gemu_win_32s() ? ETIMEDOUT : __real_pthread_cond_timedwait32(c, m, t);
}

int __wrap_pthread_cond_timedwait64(pthread_cond_t *c, pthread_mutex_t *m, const struct _timespec64 *t) {
    return gemu_win_32s() ? ETIMEDOUT : __real_pthread_cond_timedwait64(c, m, t);
}
#endif
