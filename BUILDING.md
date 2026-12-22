# Building
## Linux
Install the required dependencies first:

**Debian / Ubuntu**
```
sudo apt-get install gcc make ninja-build python3 libsdl2-dev libsdl2-ttf-dev libncurses-dev libssl-dev
```
Optional: `libzip-dev` (`-rom FILE.zip`), `libsdl2-image-dev` (window icon), `libgtk-3-dev libepoxy-dev` (`--enable-gtk`), `qt6-base-dev` (`--enable-qt6`), `libcaca-dev` (`-display curses` fallback), `libasound2-dev` (ALSA MIDI out).

**Arch Linux**
```
sudo pacman -S --needed base-devel ninja python sdl2 sdl2_ttf ncurses openssl
```
Optional: `libzip`, `sdl2_image`, `gtk3 libepoxy`, `qt6-base`, `libcaca`, `alsa-lib`.

Then configure and build:
```
python configure && ninja -j$(nproc)
python configure --enable-gtk && ninja -j$(nproc) # for GTK support
python configure --enable-qt6 && ninja -j$(nproc) # for Qt 6 support
```

`--enable-qt6` adds `-display qt6`: the same window and menus as `-display gtk`, made with Qt 6 Widgets (it needs a C++17 compiler: `g++` beside `gcc`, or `--cxx=`). With both `--enable-gtk` and `--enable-qt6`, GTK is the default display; with only Qt 6, `qt6` is. Add `--enable-modules` to build each toolkit as a run-time module (`gemu-module-qt6.so` ...), so gemu still starts on a system without Qt or GTK. `gemu` with no arguments opens the Machine Manager (GTK's when built, else Qt's); `gemu -display qt6` or `gemu -display gtk` opens that one.

**KaOS**
```
sudo pacman -S --needed base-devel ninja python sdl2 sdl2_ttf openssl qt6-base
python configure --enable-qt6 && ninja -j$(nproc)
```
`qt6-wayland` lets it run as a native Wayland window (without it, Qt uses XWayland). `packaging/kaos/PKGBUILD` builds a KaOS package of the Qt 6 build: `makepkg -si` in that folder.

## The launcher and the cores
Every machine family is its own program, a *core*: `gemu-core-mos` (NES, Atari, KIM-1 ...), `gemu-core-x86`, `gemu-core-rca`, `gemu-core-chip8`, `gemu-core-z80`, `gemu-core-ia64`, `gemu-core-mitsu`, `gemu-core-other` and `gemu-core-engine`. `gemu` is the launcher: `gemu -M nes ...` runs `gemu-core-mos -M nes ...`, and `gemu -M ?` lists the machines of the cores it finds - beside itself, then on `PATH`. A core can be left out, or installed later, on its own; its machines come and go with it. A core also runs by itself, with the same command line.

`./configure --target-list=mos,x86` builds just those cores (all of them by default); `ninja gemu-core-mos` builds one.

## Windows

**MSYS2**
Install [MSYS2](https://www.msys2.org/), then from an **MSYS2 MinGW64** shell (not the plain MSYS2 shell):
```
pacman -S --needed mingw-w64-x86_64-toolchain mingw-w64-x86_64-SDL2 mingw-w64-x86_64-ninja mingw-w64-x86_64-python
python configure && ninja
```
`mingw-w64-x86_64-SDL2_ttf`, `mingw-w64-x86_64-SDL2_image`, `mingw-w64-x86_64-libzip`, `mingw-w64-x86_64-gtk3` and `mingw-w64-x86_64-libepoxy` are optional, for VT100/window-icon/`-rom FILE.zip`/GTK support.

SDL's and GTK's DLLs are loaded on first use: gemu starts without them, says which is missing, and opens the native Win32 window instead (`libepoxy-0.dll` is the exception: a GTK build needs it beside gemu.exe).

The 64-bit executable requires Windows XP Professional x64 Edition RTM or higher.

From Linux, `tools/build-windows.sh` cross-compiles with MinGW-w64 and makes the zips the nightly builds have:
- `gemu-windows-x86_64.zip` (`tools/build-windows.sh`): 64-bit Windows, XP x64 Edition or higher.
- `gemu-windows-i686.zip` (`tools/build-windows.sh --32`): 32-bit Windows on a CPU with SSE2, 98 or 2000 and higher.
- `gemu-windows-i486-crtdll.zip` (also `--32`): any 486 or newer without SSE, on Windows NT 3.1, 95 and higher, and Windows 3.1 with Win32s 1.30c. Its files have 8.3 names: `GEMU.EXE`, the cores as `GCMOS.EXE`, `GCX86.EXE`, `GCCHIP8.EXE` ..., and `GEMU-IMG.EXE`. On Windows 3.1, run the core itself (`GCMOS.EXE -M nes -cartridge GAME.NES`): Win32s can't start one program from another. GEMU writes its messages to `GEMU.LOG` beside it there.

The 32-bit builds have no IA-64 core (its CPU needs `__int128`, which only 64-bit compilers have).

**Cygwin**
TODO

**Visual Studio**
TODO

## MacOS
Install the Xcode Command Line Tools (for the compiler) and [Homebrew](https://brew.sh/), then the required dependencies:
```
xcode-select --install
brew install ninja python pkgconf sdl2 sdl2_ttf openssl
```
Optional: `libzip` (`-rom FILE.zip`), `sdl2_image` (window icon), `libslirp` (`-netdev user`), `gtk+3 libepoxy` (`--enable-gtk`, untested on MacOS), `libcaca` (`-display curses` fallback).

Then configure and build:
```
python3 configure && ninja
```

To make a zip that runs on other Macs (MacOS 11 or newer) without Homebrew, as the nightly builds do:
```
tools/build-macos.sh                # for this Mac's CPU
tools/build-macos.sh --arch x86_64  # for Intel Macs
tools/build-macos.sh --arch arm64   # for Apple Silicon Macs
```
This needs only `ninja`, `python` and `pkgconf` from Homebrew: it builds SDL2, SDL2_ttf and OpenSSL itself the first time.

Limitations:
- ALSA MIDI out is not available on MacOS. MIDI plays through the built-in synth only.

## SerenityOS
The SerenityOS port of GEMU has a few limitations:
- VNC password authentication does not work
- Only display type is `sdl` (no GTK, curses, etc)
- ALSA MIDI does not work
otherwise, the port is functionally identical to other versions of the emulator.

To build:
The current build setup is cross-compiled from Linux for x86_64. Other architectures are untested but should work.

Build SerenityOS normally via its [its build instructions](https://github.com/SerenityOS/serenity/blob/master/Documentation/BuildInstructions.md) and verify its toolchain (`Toolchain/Local/x86_64`) and root (`Build/x86_64/Root`) exist. Then, from the room GEMU folder, run:
```
SERENITY_DIR=~/serenity tools/build-serenity.sh
```
This will build Serenity's SDL2 port and creates a zip file containing `gemu`, the cores, `gemu-img` and `libiconv.so.2`. To copy them into the SerenityOS root:
```
SERENITY_DIR=~/serenity tools/build-serenity.sh --install
```
this will place the files in `~/gemu` on the next boot.