/*
 * 64-bit file positions on Windows (gemu/win32_file.h), for disk images and
 * save states past 2 GiB.  Apart from win32_compat.c because the device
 * core (core/src/dev/state.c) uses them, and the device tests link that
 * core without the rest of GEMU.  Nothing elsewhere.
 */
#ifdef _WIN32
#include "gemu/win32_file.h"
#include <errno.h>
#include <io.h>
#include <limits.h>
#include <stdio.h>

#ifndef GEMU_CRTDLL
int gemu_fseek64(FILE *f, long long offset, int whence) { return _fseeki64(f, offset, whence); }
long long gemu_ftell64(FILE *f) { return _ftelli64(f); }
#else
/* crtdll.dll has fseek and ftell, with long (32-bit) positions, and
 * nothing longer; mingw-w64 makes _fseeki64 of its fgetpos and fsetpos,
 * which Wine's crtdll gets wrong (it hands them to msvcrt's, with 64-bit
 * positions).  So: fseek and ftell below 2 GiB; past it, the FILE emptied
 * (fseek to 0 writes out and drops its buffer) and the handle moved with
 * _lseeki64, and the position worked out as the C runtimes' ftell does. */
long long gemu_ftell64(FILE *f) {
    long long at = _lseeki64(_fileno(f), 0, SEEK_CUR);
    if (at < 0) return -1;
    if (f->_flag & _IOREAD)                        /* read ahead, not yet taken */
        at -= f->_cnt;
    else if ((f->_flag & (_IOWRT | _IORW)) && f->_base)
        at += f->_ptr - f->_base;                  /* written, not yet out */
    return at;
}

int gemu_fseek64(FILE *f, long long offset, int whence) {
    if (whence == SEEK_CUR) {
        long long at = gemu_ftell64(f);
        if (at < 0) return -1;
        offset += at;
    } else if (whence == SEEK_END) {
        /* the handle's end (mingw-w64's _filelengthi64 for crtdll stops
         * at 2 GiB), and the handle put back */
        if (fflush(f)) return -1;
        int fd = _fileno(f);
        long long at = _lseeki64(fd, 0, SEEK_CUR);
        long long size = at < 0 ? -1 : _lseeki64(fd, 0, SEEK_END);
        if (size < 0 || _lseeki64(fd, at, SEEK_SET) < 0) return -1;
        offset += size;
    } else if (whence != SEEK_SET) {
        errno = EINVAL;
        return -1;
    }
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    }
    if (offset <= LONG_MAX) return fseek(f, (long)offset, SEEK_SET);
    if (fseek(f, 0, SEEK_SET)) return -1;
    return _lseeki64(_fileno(f), offset, SEEK_SET) < 0 ? -1 : 0;
}
#endif
#else
typedef int gemu_win32_file_unused;   /* ISO C: no empty files */
#endif
