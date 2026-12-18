# GEMU - Generic EMUlator

`bin/gemu` is the launcher (`src/launcher.c`): `-M <machine>` runs that
machine's core, `bin/gemu-core-<family>` (`src/main.c` built once per family:
the shared objects, the family's, and the sources that read generated tables
compiled again against the family's own).  CPU
families: CHIP-8, MOS 6502 (NES/KIM-1/Atari 400), RCA CDP1802 (COSMAC VIP /
Studio II), Mitsubishi M58815P (Color TV-Game 6), IA-64 (HP i2000, skeleton).
Modeled after QEMU in CLI style.

---

## Build

```
./configure --target-list="chip8,mos,rca"
ninja
```

One core per configured family (`bin/gemu-core-chip8`, `bin/gemu-core-mos`,
`bin/gemu-core-rca` here); the launcher finds them beside itself, then on PATH
(`core/src/gemu_cores.c`).

`ninja check` builds and runs the unit tests (listed in `TESTS` in
`configure`, run by `tools/run_tests.py`); `ninja check-NAME` runs one.  Run
it before committing changes to anything a test covers.

---

## Machines

Run `./bin/gemu -M ?` for the full sorted list. Key entries:

| Machine    | Description                                  |
|------------|----------------------------------------------|
| `chip8`    | Generic CHIP-8 / SUPER-CHIP interpreter      |
| `i2000`    | HP i2000 Itanium workstation (skeleton)      |
| `nes`      | Nintendo Entertainment System (NTSC)         |
| `nespal`   | Nintendo Entertainment System (PAL)          |
| `famicom`  | Nintendo Family Computer (alias for nes)     |
| `kim1`     | MOS KIM-1 single-board computer              |
| `mos`      | Generic MOS 6502 flat 64 KB machine          |
| `vip`      | RCA COSMAC VIP                               |
| `studio2`  | RCA Studio II                                |
| `pecom32`  | Pecom 32 (Yugoslav CDP1802 home computer)    |
| `destroyer`| Cidelsa Destroyer arcade board               |

---

## Key flags

```
./bin/gemu -M <machine> [options] [rom]
```

- `-M ?` or `-M help` - list all machines (`-device`/`-soundhw` take `help` too)
- `-M <machine> -h` - machine-specific help and usage examples
- `-device ?` - list all attachable devices (all families, alphabetical)
- `-soundhw ?` - list all sound hardware options (all families)
- `-rom [ADDR:]FILE` - load ROM image (or directory for SHA-256 scan)
- `-cartridge FILE` - insert cartridge (NES .nes, Studio II)
- `-tape [ADDR:]FILE` - load cassette tape (KIM-1, COSMAC VIP)
- `-fda FILE` / `-drive file=FILE` - floppy image (5150 diskette, Famicom Disk System, Atari 810)
- `-m SIZE` - RAM size (e.g. `32K`, `1M`)
- `-display TYPE` - sdl | gtk | curses | none (also win32 on Windows, mac on macOS).  Default:
  gtk in a GTK build (where the family has it), else win32/mac/sdl.  A window that can't
  open (toolkit missing, no display server) falls back to the platform's, then none
  (`gemu_args_parse()`), so machines only see the display in use.
- `-scale N` - window scale factor

---

## Source layout

```
cpu/        CPU cores: chip8_cpu.c, mos6502.c, cdp1802.c, octo.c
vga/        Display chips: rp2c02.c (NES PPU), cdp1861.c, cdp1869.c
audio/      Sound: apu2a03.c (NES APU), tia_sound.c, okim6295.c; the PC speaker and CDP1802 tone are hardware/device/audio/ (pc_speaker.c, tone.c)
            Chips that produce samples queue them through core/src/audio_out.c
            (gemu_audio_*: ring buffer + SDL callback, fades out on underrun);
            don't call SDL_QueueAudio directly.  apu2a03_run/tia_sound_run run
            in batches (bit-exact with per-cycle ticking - from wiigemu)
hardware/   Machine glue, devices, ROM databases
  machine/  Machine implementations grouped by CPU family; NES cheats and Lua
            support live beside the NES machine in machine/mos/
  device/   Reusable hardware grouped into chipset/, controller/, input/,
            network/, serial/, storage/, terminal/, and timer/.  New hardware
            goes here (or vga/multi/ for video) as a self-contained device,
            never as fields in a machine's state struct: see docs/devices.md
  romdb.c   Shared ROM database support
window/     Host tool windows: hex editors (GTK/SDL/Win32), cheats, NES pins,
            and the ROB visualizer; these are separate from hardware models
src/        Entry points
  main.c          - global -M dispatch, -device ?/-soundhw ? listing
  chip8_setup.c   - CHIP-8 family setup
  ia64_setup.c    - IA-64 (HP i2000) family setup
  mos_setup.c     - MOS 6502 family setup
  rca_setup.c     - RCA CDP1802 family setup
core/       Shared infrastructure: args, monitor, VNC, display backends, TCG
```

---

## Compile-time guards

`HAVE_CHIP8`, `HAVE_IA64`, `HAVE_MITSU`, `HAVE_MOS`, `HAVE_RCA` ... - each core's
`src/main.c` gets its own family's alone (the shared objects get all of
`--target-list`'s). Used only in `src/main.c`.

---

## Device / soundhw APIs

- `nes_device_list()` / `kim_device_list()` - `hardware/nes_devices.h`, `hardware/kim_devices.h`
- `rca_device_list()` / `rca_device_supported_machines()` - `hardware/vip_devices.h`
- Cross-family listing: `list_all_devices()` / `list_all_soundhw()` in `src/main.c`

---

## Architecture notes

- DCT (Dynamic Code Translation): guest instructions decoded into Translation
  Blocks (TBs) cached by PC. Future path: native JIT, then KVM.
- All sources share the include paths generated by `configure`, including
  `core/include`, `hardware/device`, `hardware/machine/mos`, and `window`.
  Device headers use category paths such as `chipset/i460gx.h` and
  `input/ps2_keyboard.h`; category directories are not added individually.
- Build system: Ninja, generated by Python `configure` script.
- Monitor: every command is declared once in `mon_cmds[]`
  (`core/src/monitor_cmds.c`), optionally restricted to a list of `-M` names.
  Machines never parse command lines: they `gemu_monitor_bind()` handlers to
  table names, print with `gemu_monitor_printf()`, and expose memory to
  `x`/`peek`/`poke`/`memsave` with `gemu_monitor_set_memory()` (side-effect
  free reads). `gemu_monitor_poll()` runs commands on the emulator thread.
  GMP/QMP is in `core/src/monitor_qmp.c` (blockdev tray/node model in `core/src/monitor_block.c`; input ports for device_add/device_del, registered by machines with `gemu_monitor_register_input_port`, in `core/src/monitor_input.c`) and uses the vendored cJSON
  (`core/third_party/cjson`) - don't hand-roll JSON. User docs: `docs/monitor.md`.
- Window titles are universal: "GEMU", "GEMU (name)" with `-name`, plus
  " [Paused]" - formatted by `gemu_window_title()` (gemu_display.h).
  `GemuDisplayConfig` has no title field; machines must not set titles.
  Secondary windows pass a role ("VT100 Terminal", "Hex Editor").
- VNC is universal (QEMU syntax, `core/src/vnc.c`): the display layer
  mirrors `gemu_display_render()` frames and merges VNC input into action
  bits / `is_key_held()` / raw keys / pointer (`core/src/gemu_display_vnc.c`).
  Machines must not contain VNC code; guard display creation with
  `gemu_display_wanted()` so `-display none -vnc` works.
- Disks: QEMU-compatible `-drive` / `-hda` / `-cdrom` / `-fda` / `-snapshot`
  live in `core/src/drive.c` (`gemu/drive.h`). Families opt in with
  `GemuArgsDef.block_devices`; machines claim drives with `gemu_drive_get()`,
  register them with `gemu_drive_attach_monitor()`, and setups call
  `gemu_drive_check_unclaimed()`. User docs: `docs/drive.md`.
- Netplay (core/src/netplay*.c, gemu/netplay.h): sessions with a backend per mode
  (netplay_kaillera.c: Kaillera 0.83 as EmuLinker-K speaks it), lockstep frame
  exchange, desync check via game chat; windows netplay_dialog_{sdl,gtk}.c.  The NES
  starts games from an in-memory power-on snapshot (docs/netplay.md).
- Window menu bar (Machine/Blocks/Input/Debug/View/Netplay/Help): one model,
  `gemu_display_build_menubar()` (`core/src/gemu_display_menu.c`, types in
  `gemu/menu.h`). SDL draws it inside the window above the picture
  (`gemu_menubar_sdl.c`, never on VNC); GTK turns it into a GtkMenuBar
  (`gtk_menu.c`); `-display mac` is the SDL backend with a native NSMenu bar
  and dialogs (`gemu_menubar_mac.m`; test for either with
  `gemu_display_is_sdl()`). Actions go through the monitor, so machines get it for free
  by passing `.monitor = s->monitor` in `GemuDisplayConfig`. Keyboard focus:
  Ctrl+Shift+Tab everywhere, plain Tab / controller "Menu" on machines without
  a keyboard (`no_menu`, XML `menu="disabled"`, makes Tab the guest's).
  User docs: `docs/menu.md`.
  `-vga NAME,opts` passes card options when `GemuArgsDef.vga_options` is set.
- `gemu` with no arguments opens the Machine Manager (`gemu/machine_manager.h`):
  `machine_manager_gtk.c`, or natively `machine_manager_mac.m` on macOS. Both
  keep machines in `~/.gemu/machines/*.ini` (GLib key files) and share what they
  know about machine types in `machine_manager_tables.h`; change features in both.
