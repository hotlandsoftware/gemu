#pragma once
/*
 * 64-bit file positions on Windows (core/src/win32_compat.c), for disk
 * images and save states past 2 GiB: _fseeki64 and _ftelli64 - but in
 * gemu-nosse-crtdll.exe (GEMU_CRTDLL) its own, as crtdll.dll has 32-bit
 * positions only.  No <windows.h> here: the callers are portable code.
 */
#ifdef _WIN32
#include <stdio.h>

int       gemu_fseek64(FILE *f, long long offset, int whence);
long long gemu_ftell64(FILE *f);
#endif
