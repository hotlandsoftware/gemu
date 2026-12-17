#!/bin/sh
# Cross-compile gemu for SerenityOS (x86_64) and package it as a zip.
#
#   SERENITY_DIR=~/serenity tools/build-serenity.sh            # bin-serenity/ + the zip
#   SERENITY_DIR=~/serenity tools/build-serenity.sh --install  # and copy it into the
#                                       # Serenity root (~/gemu in the guest, next `ninja run`)
#   SERENITY_DIR=~/serenity tools/build-serenity.sh --upload   # and attach the zip to
#                                       # the nightly GitHub release (gh)
#
# Needs a SerenityOS checkout that has been built for x86_64 (its
# toolchain in Toolchain/Local/x86_64, its root in Build/x86_64/Root), the
# way `ninja -C Build/x86_64 run` leaves it.  GitHub Actions can't do this
# cheaply - the toolchain alone is an hour or more to build - so it's run
# by hand.  The first run builds Serenity's SDL2 port (Ports/SDL2) into
# that root.
#
# SDL2 is linked in statically, so the zip is gemu, the cores, gemu-img and
# libiconv.so.2 (SDL2's, found beside gemu through its $ORIGIN runpath):
# nothing to install.  SDL2 itself is built on Serenity's LibGUI, LibCore
# and LibGfx, which have no stable ABI, so a build runs on Serenity from
# about the commit it was built against (written into the zip's README);
# a much newer or older Serenity may refuse to load it.
#
# Built without OpenSSL (--disable-crypto: no VNC password authentication)
# and without SDL2_ttf.  The IA-64 JIT needs writable-and-executable memory,
# which Serenity allows only on a mount with wxallowed,axallowed: without
# that, gemu says so and uses the interpreter.
#
# CONFIGURE_ARGS adds configure options (e.g. --target-list=chip8,mos).
set -e
cd "$(dirname "$0")/.."

INSTALL=
UPLOAD=
for a in "$@"; do
    case $a in
        --install) INSTALL=1 ;;
        --upload)  UPLOAD=1 ;;
        *) echo "build-serenity: unknown option $a" >&2; exit 1 ;;
    esac
done

[ -z "$UPLOAD" ] || command -v gh >/dev/null ||
    { echo "build-serenity: --upload needs gh, the GitHub CLI (Arch: pacman -S github-cli; then gh auth login)" >&2; exit 1; }
[ -n "$SERENITY_DIR" ] ||
    { echo "build-serenity: set SERENITY_DIR to a SerenityOS checkout built for x86_64" >&2; exit 1; }
SERENITY_DIR=$(cd "$SERENITY_DIR" && pwd)
HOST=x86_64-serenity
TOOLCHAIN=$SERENITY_DIR/Toolchain/Local/x86_64/bin
ROOT=$SERENITY_DIR/Build/x86_64/Root
OUT=build-serenity
BIN=bin-serenity
ZIP=$BIN/gemu-serenity-x86_64.zip

[ -x "$TOOLCHAIN/$HOST-gcc" ] ||
    { echo "build-serenity: no $TOOLCHAIN/$HOST-gcc - build Serenity's toolchain first" >&2; exit 1; }
[ -d "$ROOT/usr/lib" ] ||
    { echo "build-serenity: no $ROOT - build Serenity first (ninja -C Build/x86_64)" >&2; exit 1; }
PATH=$TOOLCHAIN:$PATH
export PATH

# Serenity's SDL2 port, once
if [ ! -f "$ROOT/usr/local/lib/libSDL2.a" ]; then
    echo "building Serenity's SDL2 port (once)"
    (cd "$SERENITY_DIR/Ports/SDL2" && ./package.sh)
fi

# A private sdl2.pc: SDL2 static (-l:libSDL2.a, or ld takes the .so), the
# Serenity libraries it's built on dynamic.  The C++ runtime too: SDL's
# Serenity backend is C++.
mkdir -p $OUT/pkgconfig
sdl_cflags=$(PKG_CONFIG_LIBDIR=$ROOT/usr/local/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR=$ROOT \
             pkg-config --cflags sdl2)
cat > $OUT/pkgconfig/sdl2.pc <<EOF
Name: sdl2
Description: SDL2 for SerenityOS, linked statically (tools/build-serenity.sh)
Version: 2
Cflags: $sdl_cflags
Libs: -L$ROOT/usr/local/lib -l:libSDL2.a -lcorebasic -laudio -liconv -lipc -lgui -lgfx -lgl -lcore -lcoreminimal -lstdc++
EOF

# configure writes ./build.ninja: keep the native one and park ours.
# '$$ORIGIN': $$ is ninja's $, the quotes keep the shell off it.
[ -f build.ninja ] && cp build.ninja $OUT/build.ninja.native
PKG_CONFIG_LIBDIR=$(pwd)/$OUT/pkgconfig \
    python3 configure --cross=$HOST --disable-crypto --disable-ttf $CONFIGURE_ARGS \
    --extra-ldflags="-Wl,-rpath,'\$\$ORIGIN'" \
    --build-dir=$OUT/obj --bindir=$BIN
mv build.ninja $OUT/build.ninja
[ -f $OUT/build.ninja.native ] && mv $OUT/build.ninja.native build.ninja
ninja -f $OUT/build.ninja
# gemu (the launcher), the cores (gemu-core-FAMILY) and gemu-img
EXES="gemu gemu-img $(cd $BIN && ls gemu-core-* | tr '\n' ' ')"

# what gemu needs beyond Serenity's own libraries: libiconv, and anything
# else the ports put in /usr/local/lib.  Serenity's are in its root's
# /usr/lib, or (libgcc_s) the toolchain's, which the image copies to /usr/lib.
rm -f $BIN/*.so*
for lib in $(for exe in $EXES; do $HOST-readelf -d $BIN/$exe; done |
             sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | sort -u); do
    if [ -e "$ROOT/usr/local/lib/$lib" ]; then
        cp -L "$ROOT/usr/local/lib/$lib" $BIN/
    elif [ ! -e "$ROOT/usr/lib/$lib" ] &&
         [ ! -e "$SERENITY_DIR/Toolchain/Local/x86_64/$HOST/lib/$lib" ]; then
        echo "build-serenity: gemu needs $lib, which isn't Serenity's or a port's" >&2
        exit 1
    fi
done

serenity_commit=$(git -C "$SERENITY_DIR" log -1 --format='%h (%cs)' 2>/dev/null || echo unknown)
gemu_commit=$(git log -1 --format='%h (%cs)' 2>/dev/null || echo unknown)
cat > $BIN/README-serenity.txt <<EOF
GEMU for SerenityOS (x86_64)

gemu $gemu_commit, built against SerenityOS $serenity_commit.

Unzip anywhere and run it from a Terminal:

    unzip gemu-serenity-x86_64.zip -d gemu
    cd gemu
    ./gemu -M nes -cartridge game.nes

gemu starts the machine's core (gemu-core-mos for the NES ...), which
stays beside it.  libiconv.so.2 must stay beside them.  Serenity's libraries have no stable
ABI: this build needs a SerenityOS from about the commit above.

Not in this build: VNC passwords (no OpenSSL), the GTK window, ALSA MIDI.
The IA-64 JIT needs a mount with wxallowed,axallowed (see Ports/qemu);
without one gemu uses the interpreter.
EOF

# the zip: Unix modes kept (Serenity's unzip restores them)
rm -f $ZIP
python3 -I - "$ZIP" "$BIN" $EXES <<'EOF'
import os, sys, zipfile
zip_path, bin_dir, exes = sys.argv[1], sys.argv[2], sys.argv[3:]
names = exes + ['README-serenity.txt'] + sorted(
    n for n in os.listdir(bin_dir) if '.so' in n)
with zipfile.ZipFile(zip_path, 'w', zipfile.ZIP_DEFLATED) as z:
    for n in names:
        p = os.path.join(bin_dir, n)
        info = zipfile.ZipInfo.from_file(p, n)
        info.create_system = 3                      # Unix, so the mode below counts
        info.external_attr = (0o100000 | (os.stat(p).st_mode & 0o777)) << 16
        info.compress_type = zipfile.ZIP_DEFLATED
        with open(p, 'rb') as f:
            z.writestr(info, f.read())
print(f'wrote {zip_path}: {", ".join(names)}')
EOF

if [ -n "$INSTALL" ]; then
    dest=$ROOT/home/anon/gemu
    mkdir -p "$dest"
    for exe in $EXES; do cp $BIN/$exe "$dest"/; done
    cp $BIN/README-serenity.txt $BIN/*.so* "$dest"/
    echo "installed into $dest (~/gemu in the guest after the next image build)"
fi

if [ -n "$UPLOAD" ]; then
    gh release upload nightly "$ZIP" --clobber
    echo "attached $(basename $ZIP) to the nightly release"
fi
