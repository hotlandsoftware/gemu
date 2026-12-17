#!/bin/sh
# Build gemu for macOS and package it as a zip that runs on any Mac with
# the same kind of CPU, with nothing to install.
#
#   tools/build-macos.sh                  # for this Mac's CPU
#   tools/build-macos.sh --arch x86_64    # Intel (builds on Apple Silicon too)
#   tools/build-macos.sh --arch arm64     # Apple Silicon
#   tools/build-macos.sh --check          # and run the unit tests (Intel's on
#                                         # Apple Silicon need Rosetta)
#
# Makes bin-macos-ARCH/gemu-macos-ARCH.zip.  GitHub Actions runs this for
# both CPUs and attaches the zips to the nightly release.  To build gemu for
# yourself, BUILDING.md's way (Homebrew's libraries) is quicker.
#
# Needs the Xcode Command Line Tools, ninja, python3 and pkg-config.
#
# SDL2, SDL2_ttf and OpenSSL are built from source, once, into
# build-macos-ARCH/deps and linked in statically.  Homebrew's are no use
# here: they need the macOS version they were built on, or newer, and gemu
# would look for them in Homebrew's folder.  What's left is macOS's own
# libraries, from MACOS_MIN (default 11.0, the first on Apple Silicon) on.
#
# The programs are signed ad hoc, which Apple Silicon needs to run them at
# all; they aren't notarized (that takes a paid Apple developer account), so
# macOS blocks a downloaded copy until the user allows it: see the README
# written into the zip.
#
# CONFIGURE_ARGS adds configure options (e.g. --target-list=chip8,mos).
set -e
cd "$(dirname "$0")/.."

ARCH=$(uname -m)
CHECK=
while [ $# -gt 0 ]; do
    case $1 in
        --arch)
            [ $# -ge 2 ] || { echo "build-macos: --arch needs arm64 or x86_64" >&2; exit 1; }
            ARCH=$2; shift ;;
        --check) CHECK=1 ;;
        *) echo "build-macos: unknown option $1" >&2; exit 1 ;;
    esac
    shift
done
case $ARCH in
    arm64)  HOST=aarch64-apple-darwin; OPENSSL_TARGET=darwin64-arm64-cc;  CPU="Apple Silicon" ;;
    x86_64) HOST=x86_64-apple-darwin;  OPENSSL_TARGET=darwin64-x86_64-cc; CPU="Intel" ;;
    *) echo "build-macos: --arch is arm64 or x86_64" >&2; exit 1 ;;
esac
[ "$(uname -s)" = Darwin ] || { echo "build-macos: this runs on macOS only" >&2; exit 1; }
for tool in clang ninja python3 pkg-config; do
    command -v $tool >/dev/null ||
        { echo "build-macos: $tool not found (see BUILDING.md)" >&2; exit 1; }
done

SDL_VER=2.32.10
SDL_SHA256=5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165
TTF_VER=2.24.0
TTF_SHA256=0b2bf1e7b6568adbdbc9bb924643f79d9dedafe061fa1ed687d1d9ac4e453bfd
OPENSSL_VER=3.5.10
OPENSSL_SHA256=809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03

MACOS_MIN=${MACOS_MIN:-11.0}
export MACOSX_DEPLOYMENT_TARGET="$MACOS_MIN"
ARCH_FLAGS="-arch $ARCH -mmacosx-version-min=$MACOS_MIN"
JOBS=$(sysctl -n hw.ncpu)
OUT=build-macos-$ARCH
BIN=bin-macos-$ARCH
ZIP=gemu-macos-$ARCH.zip
DEPS=$(pwd)/$OUT/deps
PREFIX=$DEPS/prefix-$MACOS_MIN
mkdir -p "$DEPS" "$PREFIX/lib/pkgconfig" "$PREFIX/licenses"

# only the libraries built here, never Homebrew's
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"
unset PKG_CONFIG_PATH CPATH LIBRARY_PATH CC CFLAGS LDFLAGS

fetch() {   # fetch NAME SHA256 URL: unpack a source release into $DEPS/NAME
    echo "fetching $1"
    curl -fsSL --retry 3 -o "$DEPS/$1.tar.gz" "$3"
    echo "$2  $DEPS/$1.tar.gz" | shasum -a 256 -c - >/dev/null ||
        { echo "build-macos: $1.tar.gz isn't the file expected (SHA-256)" >&2; exit 1; }
    tar -xzf "$DEPS/$1.tar.gz" -C "$DEPS"
}

logged() {   # logged LOG COMMAND...: show the log only if the command fails
    log=$1; shift
    "$@" >"$log" 2>&1 ||
        { tail -n 60 "$log" >&2; echo "build-macos: failed: $* ($(pwd)/$log)" >&2; exit 1; }
}

if [ ! -f "$PREFIX/.SDL2-$SDL_VER" ]; then
    fetch SDL2-$SDL_VER $SDL_SHA256 \
        "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL2-$SDL_VER.tar.gz"
    echo "building SDL2 $SDL_VER ($ARCH) - once"
    (cd "$DEPS/SDL2-$SDL_VER"
     logged configure.log ./configure --host=$HOST --prefix="$PREFIX" \
        --disable-shared --enable-static --disable-video-x11 \
        CC="clang $ARCH_FLAGS" CXX="clang++ $ARCH_FLAGS"
     logged make.log make -j"$JOBS"
     logged install.log make install)
    cp "$DEPS/SDL2-$SDL_VER/LICENSE.txt" "$PREFIX/licenses/SDL2.txt"
    touch "$PREFIX/.SDL2-$SDL_VER"
fi

# with the FreeType and HarfBuzz in its release.  SDL_LIBS and LIBS empty, or
# libtool puts libSDL2.a itself inside libSDL2_ttf.a, which ld then can't
# read; no noinst_PROGRAMS, its demos.
if [ ! -f "$PREFIX/.SDL2_ttf-$TTF_VER" ]; then
    fetch SDL2_ttf-$TTF_VER $TTF_SHA256 \
        "https://github.com/libsdl-org/SDL_ttf/releases/download/release-$TTF_VER/SDL2_ttf-$TTF_VER.tar.gz"
    echo "building SDL2_ttf $TTF_VER ($ARCH) - once"
    (cd "$DEPS/SDL2_ttf-$TTF_VER"
     logged configure.log ./configure --host=$HOST --prefix="$PREFIX" \
        --disable-shared --enable-static --disable-sdltest \
        --enable-freetype-builtin --enable-harfbuzz-builtin \
        --with-sdl-prefix="$PREFIX" \
        CC="clang $ARCH_FLAGS" CXX="clang++ $ARCH_FLAGS"
     logged make.log make -j"$JOBS" SDL_LIBS= LIBS= noinst_PROGRAMS=
     logged install.log make install SDL_LIBS= LIBS= noinst_PROGRAMS=)
    cp "$DEPS/SDL2_ttf-$TTF_VER/LICENSE.txt" "$PREFIX/licenses/SDL2_ttf.txt"
    cp "$DEPS/SDL2_ttf-$TTF_VER/external/freetype/docs/FTL.TXT" "$PREFIX/licenses/FreeType.txt"
    cp "$DEPS/SDL2_ttf-$TTF_VER/external/harfbuzz/COPYING" "$PREFIX/licenses/HarfBuzz.txt"
    touch "$PREFIX/.SDL2_ttf-$TTF_VER"
fi

# --openssldir: macOS's own /etc/ssl/cert.pem, for wss:// networking
if [ ! -f "$PREFIX/.openssl-$OPENSSL_VER" ]; then
    fetch openssl-$OPENSSL_VER $OPENSSL_SHA256 \
        "https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VER/openssl-$OPENSSL_VER.tar.gz"
    echo "building OpenSSL $OPENSSL_VER ($ARCH) - once"
    (cd "$DEPS/openssl-$OPENSSL_VER"
     logged configure.log ./Configure $OPENSSL_TARGET \
        no-shared no-module no-tests no-apps no-docs \
        --prefix="$PREFIX" --libdir=lib --openssldir=/etc/ssl -mmacosx-version-min="$MACOS_MIN"
     logged make.log make -j"$JOBS"
     logged install.log make install_dev)
    cp "$DEPS/openssl-$OPENSSL_VER/LICENSE.txt" "$PREFIX/licenses/OpenSSL.txt"
    touch "$PREFIX/.openssl-$OPENSSL_VER"
fi

# macOS's own ncurses (wide characters and all), which has no .pc file
cat > "$PREFIX/lib/pkgconfig/ncursesw.pc" <<EOF
Name: ncursesw
Description: macOS's ncurses (tools/build-macos.sh)
Version: 5.4
Libs: -lncurses
EOF

# configure writes ./build.ninja: keep the native one and park ours.
# --static: the libraries' own dependencies too (pkg-config --static)
restore() { if [ -f $OUT/build.ninja.native ]; then mv $OUT/build.ninja.native build.ninja; fi; }
trap restore EXIT
[ ! -f build.ninja ] || mv build.ninja $OUT/build.ninja.native
python3 configure --cc=clang --static $CONFIGURE_ARGS \
    --extra-cflags="$ARCH_FLAGS" --extra-ldflags="$ARCH_FLAGS" \
    --build-dir=$OUT/obj --bindir=$BIN
mv build.ninja $OUT/build.ninja
restore
ninja -f $OUT/build.ninja
[ -z "$CHECK" ] || ninja -f $OUT/build.ninja check

# gemu (the launcher), the cores (gemu-core-FAMILY) and gemu-img
EXES="gemu gemu-img $(cd $BIN && ls gemu-core-* | tr '\n' ' ')"

# nothing but macOS's own libraries, or it won't start on another Mac
for exe in $EXES; do
    others=$(otool -L "$BIN/$exe" | sed 1d | awk '{print $1}' |
             grep -vE '^(/usr/lib/|/System/Library/)' || true)
    [ -z "$others" ] || { echo "build-macos: $exe needs $others" >&2; exit 1; }
done

STAGE=$OUT/package
mkdir -p $STAGE/licenses
rm -f $STAGE/gemu-*             # a core left from an earlier build
for exe in $EXES; do cp $BIN/$exe $STAGE/; done
cp LICENSE $STAGE/
cp "$PREFIX"/licenses/*.txt $STAGE/licenses/
(cd $STAGE && strip -x $EXES && codesign --force --sign - $EXES)

gemu_commit=$(git log -1 --format='%h (%cs)' 2>/dev/null || echo unknown)
cat > $STAGE/README-macos.txt <<EOF
GEMU for macOS $MACOS_MIN or newer ($CPU, $ARCH)

gemu $gemu_commit.  Nothing to install.

macOS blocks downloaded programs that Apple hasn't checked, this one
included.  To allow it, in a Terminal, in the folder this was unpacked to:

    xattr -dr com.apple.quarantine .

and then, for example:

    ./gemu -M nes -cartridge game.nes

gemu starts the machine's core (gemu-core-mos for the NES ...), which
stays beside it: a core left out takes its family's machines with it.

Not in this build: the GTK window, MIDI out (the built-in synth plays).
licenses/ has the licences of the libraries built in.
EOF

# -y: links stay links; -FS: an older zip is brought up to date
(cd $STAGE && zip -FSqry "../../$BIN/$ZIP" .)
echo "wrote $BIN/$ZIP"
