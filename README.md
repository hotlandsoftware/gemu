# GEMU (Generic EMUlator) README

> [!WARNING]
> GEMU is currently unstable and should not be used in production environments.

<img align="left" src="gemu.png" alt="GEMU Icon" /> GEMU is designed to be a fast, portable, accurate multi-machine emulator for a wide variety of different systems. The overall goal is to emulate every device and machine in existence, along with their peripherals, as accurately (and as fast!) as possible, while maintaining backwards compatibility with QEMU.

GEMU seeks to offer:
- full, accurate, low-level emulation of a wide variety of computers, machines, and devices
- a simple and easy to use UI to easily setup a machine
- full, backwards compatibility with QEMU, including monitor commands, command line options, and QMP support.
- a wide variety of debugging features for homebrew and other uses

GEMU offers emulation for over 40 different machines, and is currently in an **alpha** state.

# Supported Architectures
GEMU currently emulates the following architectures:

- [X] IA64 / Itanium
- [X] MOS
- [X] RCA
- [X] X86
- [X] Z80

# Targets & Documentation
see https://gemu.miraheze.org/

# Screenshots

| ![](imgs/nes.webp)   | ![](imgs/atari400.webp)  | ![](imgs/2600.webp)      |
|:--------------------:|:------------------------:|:------------------------:|
| NES/Famicom          | Atari 400                | Atari VCS/2600           |
| ![](imgs/chip8.webp) | ![](imgs/i2000.webp)     | ![](imgs/ibm5150.webp)   |
| CHIP-8               | HP i2000                 | IBM 5150                 |
| ![](imgs/lagonda.webp)| ![](imgs/pecom64.webp)  | ![](imgs/apple1.webp)    |
| Lagonda Car Dashboard | Pecom 64                | Apple I                  |

## Building
See [BUILDING.md](BUILDING.md)

# Variants
- [GEMU16](https://github.com/hotlandsoftware/gemu16) - GEMU for 16-bit operating systems
- [PiNTGEMU](https://github.com/hotlandsoftware/pintgemu) - GEMU for PiNT (ARM32 XP port)
- [WiiGEMU](https://github.com/hotlandsoftware/wiigemu) - GEMU for Nintendo GameCube/Wii

# Disclosure
This program is made pretty much entirely with AI (though I have enough programming experience to make it not completely unusable/horrible.) The emulator is mainly an experiment to see how many different machines AI agents can make an emulator with little reference (simply feeding it datasheets, manuals, expected behavior, etc.) If you are against AI developed software, you'll want to close the page now!