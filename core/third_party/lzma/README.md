# LZMA SDK 26.06 (7z extraction only)

From the LZMA SDK by Igor Pavlov, <https://www.7-zip.org/sdk.html>
(release `lzma2606.7z` from <https://github.com/ip7z/7zip/releases/tag/26.06>),
directory `C/`. The SDK is in the **public domain**: its `DOC/lzma-sdk.txt`
says "LZMA SDK is written and placed in the public domain by Igor Pavlov."

GEMU uses it to open `.7z` ROM archives (`core/src/archive.c`). Only the
files the SDK's own 7z extractor (`C/Util/7z`) builds are here, less:

- `7zFile.c`: GEMU reads the archive into memory and gives the SDK its
  own stream (`archive.c`), so nothing here opens files;
- `CpuArch.c`: only the AES/SHA/ARM paths need CPU detection; leaving it
  out keeps `IsProcessorFeaturePresent` out of the Windows 95 build.

One change: `Precomp.h` defines `Z7_PPMD_SUPPORT` and `Z7_EXTRACT_ONLY`
(what `C/Util/7z/makefile.gcc` passes on the command line).

To update: replace these files with the same ones from a newer SDK's `C/`
and redo the `Precomp.h` change.
