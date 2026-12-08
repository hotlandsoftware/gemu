#!/bin/sh
# Cross-compile gemu.exe for 64-bit Windows from Linux, and optionally run
# it under Wine.
#
#   tools/build-windows.sh                  # build bin-win/gemu.exe
#   tools/build-windows.sh run -M nes -cartridge roms/smb.nes
#
# Needs the MinGW-w64 cross compiler (Arch: pacman -S mingw-w64-gcc;
# Debian/Ubuntu: apt install gcc-mingw-w64-x86-64) and, for "run", Wine.
#
# Which Windows it runs on depends on the compiler's C runtime.  Built
# against msvcrt.dll (Debian/Ubuntu's MinGW-w64, llvm-mingw's msvcrt
# releases) it runs on everything from Windows XP x64 Edition on; against
# the Universal C Runtime (Arch's, api-ms-win-crt-*.dll) it needs Windows
# 10, or Vista SP2 to 8.1 with update KB2999226.  llvm-mingw's msvcrt
# build is used when there's one in ~/toolchains (or LLVM_MINGW=DIR).
#
# SDL2 and SDL2_ttf come from libsdl.org's official MinGW development
# packages, downloaded once into build-win/deps.  The build lives in
# build-win/ and bin-win/ and leaves the native build.ninja alone.
#
# Built like the Windows CI job without GTK or OpenSSL (--disable-crypto:
# no VNC password authentication).  SDL2.dll and SDL2_ttf.dll are loaded on
# first use (configure's delay_load()), so gemu.exe also starts without
# them.  Its window is the native Win32 one (-display win32); SDL's is
# -display sdl.
set -e
cd "$(dirname "$0")/.."

HOST=x86_64-w64-mingw32
LLVM_MINGW=${LLVM_MINGW:-$(ls -d "$HOME"/toolchains/llvm-mingw-*-msvcrt-* 2>/dev/null | head -n 1)}
if [ -n "$LLVM_MINGW" ] && [ -x "$LLVM_MINGW/bin/$HOST-gcc" ]; then
    PATH="$LLVM_MINGW/bin:$PATH"
fi
SDL_VER=2.30.9
TTF_VER=2.22.0
DEPS=build-win/deps
SYSROOT=$DEPS/$HOST
# Outside the source tree: a Wine prefix's z: drive links to /, which file
# watchers and searches in the tree would follow across the whole disk.
WINEPREFIX_DIR=${XDG_DATA_HOME:-$HOME/.local/share}/gemu/wineprefix

fetch() {   # fetch NAME URL: unpack a MinGW devel package into the sysroot
    [ -f "$DEPS/.$1" ] && return
    echo "fetching $1"
    mkdir -p "$DEPS"
    curl -fsSL "$2" | tar -xz -C "$DEPS"
    cp -r "$DEPS"/"$1"*/"$HOST"/. "$SYSROOT"/
    touch "$DEPS/.$1"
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

    # configure writes ./build.ninja: keep the native one and park ours
    [ -f build.ninja ] && cp build.ninja build-win/build.ninja.native
    PKG_CONFIG_LIBDIR="$sysroot_abs/lib/pkgconfig" \
        python3 configure --cross=$HOST --disable-crypto \
        --build-dir=build-win/obj --bindir=bin-win
    mv build.ninja build-win/build.ninja
    [ -f build-win/build.ninja.native ] && mv build-win/build.ninja.native build.ninja
    ninja -f build-win/build.ninja

    # the DLLs gemu.exe imports that aren't part of Windows, beside it -
    # and those it loads on first use (configure's delay_load()), which
    # objdump doesn't list as imports
    copy_dlls bin-win/gemu.exe
    copy_dlls bin-win/gemu-img.exe
    copy_dll SDL2.dll
    copy_dll SDL2_ttf.dll
    echo "built bin-win/gemu.exe and bin-win/gemu-img.exe"
    if $HOST-objdump -p bin-win/gemu.exe bin-win/libwinpthread-1.dll 2>/dev/null |
       grep -qi 'DLL Name: api-ms-win-crt'; then
        echo "note: built against the Universal C Runtime - it needs Windows 10, or Vista" \
             "SP2 to 8.1 with KB2999226; an msvcrt compiler (llvm-mingw msvcrt) makes" \
             "one for XP x64 on"
    fi
}

copy_dlls() {   # follow import tables through the SDL sysroot and MinGW runtime
    for dll in $($HOST-objdump -p "$1" | awk '/DLL Name:/ {print $3}'); do
        copy_dll "$dll"
    done
}

copy_dll() {    # one DLL (if it isn't Windows') and what it imports
    [ -f "bin-win/$1" ] && return
    # the compiler's own runtime DLLs (libwinpthread-1.dll) first
    cc_dlls=$(dirname "$(command -v $HOST-gcc)")/../$HOST/bin
    for dir in "$SYSROOT/bin" "$cc_dlls" /usr/$HOST/bin /usr/$HOST/lib; do
        if [ -f "$dir/$1" ]; then
            cp "$dir/$1" bin-win/
            copy_dlls "bin-win/$1"
            return
        fi
    done
}

case "$1" in
run)
    shift
    [ -f bin-win/gemu.exe ] || build
    command -v wine >/dev/null || { echo "build-windows: wine not found" >&2; exit 1; }
    # a prefix of its own, so nothing touches ~/.wine; no Mono/Gecko prompts
    mkdir -p "$(dirname "$WINEPREFIX_DIR")"
    export WINEPREFIX="$WINEPREFIX_DIR" WINEDLLOVERRIDES="mscoree,mshtml=" WINEDEBUG=-all
    exec wine bin-win/gemu.exe "$@"
    ;;
""|build)
    build
    ;;
*)
    echo "usage: tools/build-windows.sh [build | run GEMU-ARGS...]" >&2
    exit 2
    ;;
esac
