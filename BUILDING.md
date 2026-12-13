# Building
## Linux
Install the required dependencies first:

**Debian / Ubuntu**
```
sudo apt-get install gcc make ninja-build python3 libsdl2-dev libsdl2-ttf-dev libncurses-dev libssl-dev
```
Optional: `libzip-dev` (`-rom FILE.zip`), `libsdl2-image-dev` (window icon), `libgtk-3-dev libepoxy-dev` (`--enable-gtk`), `libcaca-dev` (`-display curses` fallback), `libasound2-dev` (ALSA MIDI out).

**Arch Linux**
```
sudo pacman -S --needed base-devel ninja python sdl2 sdl2_ttf ncurses openssl
```
Optional: `libzip`, `sdl2_image`, `gtk3 libepoxy`, `libcaca`, `alsa-lib`.

Then configure and build:
```
python configure && ninja -j$(nproc)
python configure --enable-gtk && ninja -j$(nproc) # for GTK support
```

## Windows

**MSYS2**
Install [MSYS2](https://www.msys2.org/), then from an **MSYS2 MinGW64** shell (not the plain MSYS2 shell):
```
pacman -S --needed mingw-w64-x86_64-toolchain mingw-w64-x86_64-SDL2 mingw-w64-x86_64-ninja mingw-w64-x86_64-python
python configure && ninja
```
`mingw-w64-x86_64-SDL2_ttf`, `mingw-w64-x86_64-SDL2_image`, `mingw-w64-x86_64-libzip`, `mingw-w64-x86_64-gtk3` and `mingw-w64-x86_64-libepoxy` are optional, for VT100/window-icon/`-rom FILE.zip`/GTK support.

The 64-bit executable requires Windows XP Professional x64 Edition RTM or higher. 32-bit requires Windows NT 3.1 RTM or higher.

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
This will build Serenity's SDL2 port and creates a zip file containing `gemu`, `gemu-img` and `libiconv.so.2`. To copy them into the SerenityOS root:
```
SERENITY_DIR=~/serenity tools/build-serenity.sh --install
```
this will place the files in `~/gemu` on the next boot.