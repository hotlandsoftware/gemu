#!/bin/sh
# Cross-compile gemu for Windows from Linux - gemu.exe, the launcher, and a
# gemu-core-FAMILY.exe per family - zip it, and optionally run it under Wine.
#
#   tools/build-windows.sh                  # bin-win/ (64-bit): gemu-windows-x86_64.zip
#   tools/build-windows.sh --32             # bin-win32/ (32-bit): gemu-windows-i686.zip,
#                                           # and bin-win32/crtdll/: gemu-windows-i486-crtdll.zip
#   tools/build-windows.sh run -M nes -cartridge roms/smb.nes
#
# Needs the MinGW-w64 cross compiler (Arch: pacman -S mingw-w64-gcc;
# Debian/Ubuntu: apt install gcc-mingw-w64-x86-64, or -i686 for --32) and,
# for "run", Wine.
#
# The 32-bit build (i686) is for 32-bit Windows on a CPU with SSE2, 98 and
# 2000 on (what newer Windows brought goes through core/src/win32_compat.c;
# 95 and NT 4 don't let programs use SSE).  With it comes the crtdll build, in
# bin-win32/crtdll: the same for the 486 without SSE and on crtdll.dll for
# its C runtime (every 95 and NT has it, and Win32s on Windows 3.1;
# msvcrt.dll came to 95 only with IE 4 and programs), with 8.3 names -
# gemu.exe, gcmos.exe, gcx86.exe ..., gemu-img.exe - for Windows 3.1 and
# NT 3.1 on FAT.  Both leave out the ia64 core (its CPU needs __int128,
# which only 64-bit compilers have).
#
# Which Windows it runs on depends on the compiler's C runtime.  Built
# against msvcrt.dll (Debian/Ubuntu's MinGW-w64, llvm-mingw's msvcrt
# releases) it runs on everything from Windows 95 (XP x64 Edition for
# the 64-bit build) on; against
# the Universal C Runtime (Arch's, api-ms-win-crt-*.dll) it needs Windows
# 10, or Vista SP2 to 8.1 with update KB2999226.  llvm-mingw's msvcrt
# build is used when there's one in ~/toolchains (or LLVM_MINGW=DIR).
#
# SDL2 and SDL2_ttf come from libsdl.org's official MinGW development
# packages, downloaded once into build-win/deps.  The build lives in
# build-win/ and bin-win/ (build-win32/ and bin-win32/ for --32) and leaves
# the native build.ninja alone.
#
# CONFIGURE_ARGS adds configure options (CI: the i686 job's --target-list).
#
# Built like the Windows CI job without GTK or OpenSSL (--disable-crypto:
# no VNC password authentication).  SDL2.dll and SDL2_ttf.dll are loaded on
# first use (configure's delay_load()), so gemu.exe also starts without
# them.  Its window is the native Win32 one (-display win32); SDL's is
# -display sdl.
set -e
cd "$(dirname "$0")/.."

HOST=x86_64-w64-mingw32
OUT=build-win
BIN=bin-win
EXTRA=
if [ "$1" = --32 ]; then
    shift
    HOST=i686-w64-mingw32
    OUT=build-win32
    BIN=bin-win32
    # the crtdll build too (bin-win32/crtdll): the launcher, the cores and
    # gemu-img for the 486 without SSE, on crtdll.dll (any 95 and NT has
    # it, and Win32s; not every 95 has msvcrt.dll), with 8.3 names
    EXTRA="--enable-crtdll"
fi
LLVM_MINGW=${LLVM_MINGW:-$(ls -d "$HOME"/toolchains/llvm-mingw-*-msvcrt-* 2>/dev/null | head -n 1)}
if [ -n "$LLVM_MINGW" ] && [ -x "$LLVM_MINGW/bin/$HOST-gcc" ]; then
    PATH="$LLVM_MINGW/bin:$PATH"
fi
SDL_VER=2.30.9
TTF_VER=2.22.0
# the crtdll build's runtime: mingw-w64 at the commit llvm-mingw 20261202 is
# built from (its build-mingw-w64.sh), so it matches the compiler's headers
MINGW_W64_COMMIT=${MINGW_W64_COMMIT:-44440eafbd82db5accf0d0adb7ae07caf405a816}
# for the 486, which the crtdll build runs on
NOSSE_CPU=i486
NOSSE_FLAGS="-O2 -march=$NOSSE_CPU -mno-sse -mfpmath=387"
DEPS=build-win/deps
SYSROOT=$OUT/deps/$HOST
# Outside the source tree: a Wine prefix's z: drive links to /, which file
# watchers and searches in the tree would follow across the whole disk.
WINEPREFIX_DIR=${XDG_DATA_HOME:-$HOME/.local/share}/gemu/wineprefix

fetch() {   # fetch NAME URL: unpack a MinGW devel package into the sysroot
    [ -f "$SYSROOT/.$1" ] && return
    if [ ! -f "$DEPS/.$1" ]; then
        echo "fetching $1"
        mkdir -p "$DEPS"
        curl -fsSL "$2" | tar -xz -C "$DEPS"
        touch "$DEPS/.$1"
    fi
    cp -r "$DEPS"/"$1"*/"$HOST"/. "$SYSROOT"/
    touch "$SYSROOT/.$1"
}

# The crtdll build's C runtime and winpthreads, built without SSE: the
# compiler's are built for its default CPU (llvm-mingw's: the Pentium 4),
# with SSE2 in printf, pow, sin and the rest.  Once, into $OUT/nosse-rt.
nosse_runtime() {
    rt=$(pwd)/$OUT/nosse-rt
    stamp="$rt/.built-$MINGW_W64_COMMIT-$NOSSE_CPU"
    [ -f "$stamp" ] && { winpthreads_9x; return; }
    src=$(pwd)/$DEPS/mingw-w64-$MINGW_W64_COMMIT
    if [ ! -d "$src" ]; then
        echo "fetching mingw-w64 $MINGW_W64_COMMIT"
        mkdir -p "$DEPS"
        curl -fsSL "https://github.com/mingw-w64/mingw-w64/archive/$MINGW_W64_COMMIT.tar.gz" |
            tar -xz -C "$DEPS"
    fi
    # the compiler's C runtime, msvcrt.dll or the UCRT, as its headers say
    crt=msvcrt
    echo '#include <_mingw.h>' | $HOST-gcc -dM -E - | grep -q '__MSVCRT_VERSION__ 0x[eE]00' && crt=ucrt
    echo "building the no-SSE runtime ($crt) - once"
    rm -rf "$rt" "$OUT/nosse-rt-build"
    mkdir -p "$OUT/nosse-rt-build/crt" "$OUT/nosse-rt-build/winpthreads"
    (cd "$OUT/nosse-rt-build/crt" &&
        "$src/mingw-w64-crt/configure" --host=$HOST --prefix="$rt" --enable-lib32 --disable-lib64 \
            --with-default-msvcrt=$crt --enable-silent-rules \
            CFLAGS="$NOSSE_FLAGS" CCASFLAGS="$NOSSE_FLAGS" >configure.log &&
        make -j"$(nproc)" >make.log && make install >install.log)
    (cd "$OUT/nosse-rt-build/winpthreads" &&
        "$src/mingw-w64-libraries/winpthreads/configure" --host=$HOST --prefix="$rt" \
            --disable-shared --enable-static --enable-silent-rules CFLAGS="$NOSSE_FLAGS" >configure.log &&
        make -j"$(nproc)" >make.log && make install >install.log)
    touch "$stamp"
    winpthreads_9x
}

# winpthreads makes its locks with CreateEventW and CreateMutexW, stubs that
# fail on 95/98/ME; always unnamed, so the ANSI calls are the same thing
# everywhere: its imports renamed to those.  Into nosse-rt/lib (for the
# crtdll build) and nosse-rt/pthread, winpthreads alone (for the i686 one).
winpthreads_9x() {
    rt=$(pwd)/$OUT/nosse-rt
    [ -f "$rt/.9x" ] && return
    for lib in libwinpthread.a libpthread.a; do
        $HOST-objcopy \
            --redefine-sym __imp__CreateEventW@16=__imp__CreateEventA@16 \
            --redefine-sym __imp__CreateMutexW@12=__imp__CreateMutexA@12 \
            "$rt/lib/$lib"
    done
    mkdir -p "$rt/pthread"
    cp "$rt/lib/libwinpthread.a" "$rt/lib/libpthread.a" "$rt/pthread/"
    touch "$rt/.9x"
}

# The crtdll build's C runtime: crtdll.dll's import library (with
# mingw-w64's additions) where the compiler driver looks for msvcrt's
crtdll_runtime() {
    rt=$(pwd)/$OUT/nosse-rt
    mkdir -p "$rt/crtdll"
    cp "$rt/lib/libcrtdll.a" "$rt/crtdll/libmsvcrt.a"
}

build() {
    command -v $HOST-gcc >/dev/null ||
        { echo "build-windows: $HOST-gcc not found - install mingw-w64-gcc" >&2; exit 1; }
    echo "compiler: $(command -v $HOST-gcc)"
    mkdir -p "$SYSROOT"
    fetch SDL2-$SDL_VER \
        "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL2-devel-$SDL_VER-mingw.tar.gz"
    fetch SDL2_ttf-$TTF_VER \
        "https://github.com/libsdl-org/SDL_ttf/releases/download/release-$TTF_VER/SDL2_ttf-devel-$TTF_VER-mingw.tar.gz"
    # the packages' .pc files name the prefix they were built in
    sysroot_abs=$(cd "$SYSROOT" && pwd)
    sed -i "s|^prefix=.*|prefix=$sysroot_abs|" "$SYSROOT"/lib/pkgconfig/*.pc

    [ -n "$EXTRA" ] && { nosse_runtime; crtdll_runtime; EXTRA="$EXTRA --nosse-runtime=$OUT/nosse-rt"; }

    # configure writes ./build.ninja: keep the native one and park ours
    [ -f build.ninja ] && cp build.ninja $OUT/build.ninja.native
    PKG_CONFIG_LIBDIR="$sysroot_abs/lib/pkgconfig" \
        python3 configure --cross=$HOST --disable-crypto $EXTRA $CONFIGURE_ARGS \
        --build-dir=$OUT/obj --bindir=$BIN
    mv build.ninja $OUT/build.ninja
    [ -f $OUT/build.ninja.native ] && mv $OUT/build.ninja.native build.ninja
    ninja -f $OUT/build.ninja

    # the old one-exe build's, gone: gemu-nosse.exe and friends
    rm -f $BIN/gemu-nosse.exe $BIN/gemu-nosse-crtdll.exe $BIN/gemu-img-crtdll.exe
    # the DLLs afresh: one left from an earlier build may be for another
    # C runtime (a UCRT libwinpthread-1.dll beside an msvcrt gemu.exe)
    rm -f $BIN/*.dll
    # the DLLs the launcher and the cores import that aren't part of
    # Windows, beside them - and those they load on first use (configure's
    # delay_load()), which objdump doesn't list as imports
    for exe in $BIN/*.exe; do copy_dlls $BIN "$exe"; done
    copy_dll $BIN SDL2.dll
    copy_dll $BIN SDL2_ttf.dll
    # the R.O.B. window's model (it looks in mdl/rob, then beside gemu.exe)
    mkdir -p $BIN/mdl/rob
    cp mdl/rob/ROB.gltf mdl/rob/ROB.bin $BIN/mdl/rob/
    package $BIN gemu-windows-$([ $HOST = i686-w64-mingw32 ] && echo i686 || echo x86_64).zip
    echo "built $BIN: gemu.exe (the launcher), $(cd $BIN && ls gemu-core-*.exe | tr '\n' ' ')gemu-img.exe"
    if [ -d $BIN/crtdll ]; then
        # the crtdll build needs nothing but Windows' own DLLs (SDL2.dll,
        # which XP and later could load, isn't for the PCs it's for)
        rm -f $BIN/crtdll/*.dll
        for exe in $BIN/crtdll/*.exe; do copy_dlls $BIN/crtdll "$exe"; done
        mkdir -p $BIN/crtdll/mdl/rob
        cp mdl/rob/ROB.gltf mdl/rob/ROB.bin $BIN/crtdll/mdl/rob/
        package $BIN/crtdll gemu-windows-i486-crtdll.zip
        echo "built $BIN/crtdll: $(cd $BIN/crtdll && ls *.exe | tr '\n' ' ')"
    fi
    if $HOST-objdump -p $BIN/gemu.exe $BIN/libwinpthread-1.dll 2>/dev/null |
       grep -qi 'DLL Name: api-ms-win-crt'; then
        echo "note: built against the Universal C Runtime - it needs Windows 10, or Vista" \
             "SP2 to 8.1 with KB2999226; an msvcrt compiler (llvm-mingw msvcrt) makes" \
             "one for 95 (32-bit) or XP x64 on"
    fi
}

copy_dlls() {   # copy_dlls DIR EXE: follow import tables through the SDL sysroot and MinGW runtime
    for dll in $($HOST-objdump -p "$2" | awk '/DLL Name:/ {print $3}'); do
        copy_dll "$1" "$dll"
    done
}

copy_dll() {    # copy_dll DIR DLL: one DLL (if it isn't Windows') and what it imports, into DIR
    [ -f "$1/$2" ] && return
    # the compiler's own runtime DLLs (libwinpthread-1.dll) first
    cc_dlls=$(dirname "$(command -v $HOST-gcc)")/../$HOST/bin
    for dir in "$SYSROOT/bin" "$cc_dlls" /usr/$HOST/bin /usr/$HOST/lib; do
        if [ -f "$dir/$2" ]; then
            cp "$dir/$2" "$1/"
            # without the debug info libsdl.org's DLLs carry (SDL2_ttf.dll:
            # 65 of its 67 MB); the code is the same
            $HOST-strip --strip-debug "$1/$2"
            copy_dlls "$1" "$1/$2"
            return
        fi
    done
}

package() {     # package DIR ZIP: DIR's files (not its subfolders but mdl) into DIR/ZIP
    rm -f "$1/$2"
    python3 - "$1" "$2" <<'PY'
import os, sys, zipfile
d, name = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(os.path.join(d, name), 'w', zipfile.ZIP_DEFLATED) as z:
    for root, dirs, files in os.walk(d):
        rel = os.path.relpath(root, d)
        if rel != '.' and rel.split(os.sep)[0] != 'mdl':
            continue
        for f in sorted(files):
            if f.endswith('.zip'):
                continue
            path = os.path.join(root, f)
            z.write(path, os.path.normpath(os.path.join(rel, f)))
PY
    echo "packaged $1/$2"
}

case "$1" in
run)
    shift
    [ -f $BIN/gemu.exe ] || build
    command -v wine >/dev/null || { echo "build-windows: wine not found" >&2; exit 1; }
    # a prefix of its own, so nothing touches ~/.wine; no Mono/Gecko prompts
    mkdir -p "$(dirname "$WINEPREFIX_DIR")"
    export WINEPREFIX="$WINEPREFIX_DIR" WINEDLLOVERRIDES="mscoree,mshtml=" WINEDEBUG=-all
    exec wine $BIN/gemu.exe "$@"
    ;;
""|build)
    build
    ;;
*)
    echo "usage: tools/build-windows.sh [--32] [build | run GEMU-ARGS...]" >&2
    exit 2
    ;;
esac
