The GEMU monitor is made to give commands to the GEMU emulator. It is designed to be as backwards compatible as possible with the QEMU monitor, with a few additional commands.

Every machine has the same monitor: the same commands, the same `help` output, and the same syntax. Commands that only make sense on certain machines (Game Genie codes, DIP switches, coin slots, ...) are still listed by `help`, together with the machines they work on. Using one on another machine prints which machines support it, rather than "unknown command".

# Selecting a monitor
The monitor is enabled on stdio by default when stdin is an interactive
terminal:

> ``-monitor stdio``

Uses stdin/stdout for the monitor prompt.

> ``-monitor vc``

The monitor as a console of the machine's window, as in QEMU's graphical
displays: Ctrl+Alt+2 shows it, Ctrl+Alt+1 goes back to the machine. On a
machine with several monitors of its own (screens), the console comes after
them: with two, it is Ctrl+Alt+3. The View menu lists it too. In the console,
Up and Down go through the lines typed before, and Ctrl+Up/Down and
Ctrl+PgUp/PgDn scroll back through what was printed. With `-display sdl` and
`-display mac` it is drawn in the window; with `-display win32` it is a
window of its own, which also comes up when the monitor says something
between commands (a breakpoint hit). Other displays have no console for it
and use stdio.

> ``-monitor telnet:127.0.0.1:4444,server,nowait``

Starts a telnet monitor server on the given host and port. One client can be
connected at a time.

> ``-monitor gmp:127.0.0.1:4444`` / ``-monitor gmp-stdio``

Speaks GMP, GEMU's QMP-compatible JSON protocol, over TCP or stdio. As in QEMU,
the server sends a greeting, the client must send `qmp_capabilities` first, and
every reply echoes the request's `id`. Requests may span lines or share one.

| Command | Description |
|---------|-------------|
| `qmp_capabilities` | finish capabilities negotiation |
| `query-commands` | list the supported commands |
| `query-status` | whether emulation is running or paused |
| `query-version` | protocol/emulator version |
| `query-vnc` | VNC server status |
| `set_password`, `expire_password` | VNC password, as in QEMU (`"protocol": "vnc"`) |
| `human-monitor-command` | run any monitor command below (`"arguments": {"command-line": "..."}`) and return its output as a string |
| `stop`, `cont`, `system_reset`, `quit` | same as the monitor commands; the reply is sent once the command has taken effect |
| `blockdev-open-tray` | open a removable drive's tray (`"id"` or `"device"`: the name from `info block`); the medium stays in the tray but the machine sees an empty drive |
| `blockdev-close-tray` | close the tray, loading whatever medium is in it |
| `blockdev-remove-medium` | take the medium out of an open tray |
| `blockdev-add` | create a named node for an image: `{"driver": "file", "node-name": N, "filename": F}` or `{"driver": "raw", "node-name": N, "file": {"driver": "file", "filename": F}}` |
| `blockdev-insert-medium` | put a node (`"node-name"`) into an open, empty tray |
| `blockdev-del` | delete a node that isn't in a drive |
| `blockdev-change-medium` | swap the medium for `"filename"` in one step (`format`, `read-only-mode` and `force` are accepted and ignored) |
| `device_add` | plug a device into one of the machine's ports - an input device, or a drive into a drive bay: `{"driver": D}`, with `"id"` and `"bus"` (the port) optional |
| `device_del` | unplug a device (`"id"`: its id, its port, or its driver when only one is plugged in); a `DEVICE_DELETED` event follows the reply |

```
-> {"execute": "qmp_capabilities"}
<- {"return": {}}
-> {"execute": "human-monitor-command", "arguments": {"command-line": "info cpu"}, "id": 1}
<- {"return": "PC=C000 A=00 X=16 Y=00 SP=FA P=24 [..-..I..] insn=44 cyc=117\n", "id": 1}
```

Swapping a floppy the long way, as libvirt does:

```
-> {"execute": "blockdev-add", "arguments": {"driver": "raw", "node-name": "disk2", "file": {"driver": "file", "filename": "disk2.img"}}}
-> {"execute": "blockdev-open-tray", "arguments": {"id": "floppy0"}}
-> {"execute": "blockdev-remove-medium", "arguments": {"id": "floppy0"}}
-> {"execute": "blockdev-insert-medium", "arguments": {"id": "floppy0", "node-name": "disk2"}}
-> {"execute": "blockdev-close-tray", "arguments": {"id": "floppy0"}}
```

The `eject` monitor command leaves the tray open and `change` closes it, as in QEMU.

Swapping a controller:

```
-> {"execute": "device_del", "arguments": {"id": "port2"}}
<- {"return": {}}
<- {"event": "DEVICE_DELETED", "data": {"path": "/machine/peripheral-anon/port2"}, "timestamp": {...}}
-> {"execute": "device_add", "arguments": {"driver": "zapper", "bus": "port2", "id": "gun"}}
<- {"return": {}}
```

> ``-monitor none``

Disables the interactive monitor.

# Syntax
- Addresses and byte values are hexadecimal, with or without a `0x` or `$` prefix (`break c000`, `poke 0x200 a9 01`).
- Once symbols are loaded (`symbols load`, or `-symbols FILE` on MOS machines), any address can also be a label, optionally with an offset (`break Kernel`, `x Score+2`).
- Counts and sizes are decimal unless prefixed with `0x` (`peek 200 32`, `memsave 0 0x800 ram.bin`).
- File names can be quoted if they contain spaces.
- `help <command>` describes a single command, including which machines support it.

# Commands available on every machine

## General
> ``help`` / ``?`` ``[command | all]``

Lists the commands the running machine supports (general ones first, then its own). `help <command>` describes any command, including which machines have it; `help all` lists every command, marking with `*` those available here.

> ``info <subcommand>``

| Subcommand | Shows |
|------------|-------|
| `info block` | media devices and the files inserted in them |
| `info breakpoints` / `info bp` | breakpoints and watchpoints |
| `info cpu` / `info registers` | CPU state (also `cpu`) |
| `info machine` | the emulated machine (`-M` name) |
| `info media` | media device status |
| `info roms` | loaded ROM images |
| `info status` | whether emulation is running or paused |
| `info vnc` | the VNC server's address, authentication and connected clients |

> ``quit`` / ``q``

Quits the emulator.

## Execution
> ``reset`` / ``system_reset``

Hard resets the machine (equivalent to pressing the reset button on a PC).

> ``reset keys``

Resets all input bindings to their defaults.

> ``stop`` / ``halt``

Halts emulation (does not quit).

> ``cont`` / ``c``

Resumes emulation if it was stopped or halted.

> ``step [count]`` / ``s``

Executes `count` instructions (default 1), then stops.

## Breakpoints
> ``break <addr>`` / ``b``

Sets an exec breakpoint.

> ``watch <addr>`` / ``awatch``, ``rwatch <addr>``, ``wwatch <addr>``

Sets a read+write, read or write watchpoint.

> ``delete [N]`` / ``del``

Deletes breakpoint N, or all breakpoints if N is omitted.

> ``symbols [load <file> | reload | list [text] | clear]`` / ``sym``

Loads the labels an assembler wrote: DASM `-s` symbol files, VICE/ca65 label files (`al C:F000 .name`) and plain `NAME = $addr` lists. Labels are then accepted wherever an address is, and shown in breakpoint hits and disassembly. `symbols reload` re-reads the same file after a rebuild.

## Memory
These use the machine's memory view, which reads RAM and ROM directly and never disturbs hardware registers. Bytes that can't be read safely (I/O registers whose reads have side effects) show as `--`.

> ``x [/fmt] <addr>`` / ``xp [/fmt] <addr>``

Examines memory. `fmt` is `[count][format][size]`: format is `x` (hex, default), `d`, `u`, `o` or `c`; size is `b` (byte, default), `h` (2 bytes), `w` (4 bytes) or `g` (8 bytes), in the machine's byte order. For example, `x /16xb 0200` or `x /4xw 8000`. `xp` is the same as `x` on machines without an MMU.

> ``peek <addr> [len]``

Hex dumps `len` bytes (default 16).

> ``poke <addr> <byte>...``

Writes bytes to memory, for example `poke 0300 a9 00 60`.

> ``memsave <addr> <size> <file>`` / ``pmemsave``

Saves `size` bytes of memory starting at `addr` to a file.

## Media
> ``change <device> <file>``

Inserts or changes media attached to a device. Device names depend
on the active machine (see `info block`), for example ``change cartridge game.bin`` on Studio II
or ``change tape program.bin`` on COSMAC VIP.

> ``change <device> <addr>:<file>``

Passes an address-qualified file argument to devices that support it, for example the COSMAC VIP tape: ``change tape 0x0200:program.bin``.

> ``eject <device>``

Ejects media from a device.

> ``flip <device>``

Flips disk media to the next side, useful for e.g. Famicom floppies or dual-sided DVDs.

## Input devices
Machines with sockets for input devices (controller ports, an expansion port) list them as buses in `info qtree`, and devices can be plugged in and out while the machine runs, as in QEMU. Only the devices that fit the machine's ports are accepted. The window's Input menu has the same choices, one submenu per port.

| Machine | Ports (bus) | Devices |
|---------|-------------|---------|
| NES, Famicom | `port1` | `nes-controller`, `snes-controller`, `zapper` |
| | `port2` | `nes-controller`, `snes-controller`, `zapper`, `famicom-mic`, `rob` (and `rob-famicom` on the Famicom) |
| Famicom | `expansion` | `famicom-keyboard` |
| Atari 2600 | `left`, `right` | `cx40`, `cx10`, `cx30` |
| UM6578 | `port1` | `nes-controller`, `subor-mouse` |
| Atari 400/800 | `keyboard` | `keyboard` |
| COSMAC VIP | `keypad`, `keyboard` | `vip-keypad`, `vp601` |

Devices that the guest finds only when it boots (the IBM 5150's serial mouse, the i2000's PS/2 mouse) are still chosen with `-device` at startup.

> ``device_add <driver>[,id=<id>][,bus=<port>]``

Plugs a device in: into the named port, or the first free one it fits - an input device, or a drive into a drive bay (`device_add atari810,bus=d5` on an Atari 400/800 adds D5:). `device_add help` lists the devices this machine takes.

> ``device_del <id>``

Unplugs a device, named by its id, its port, or its driver when only one of that kind is plugged in (devices plugged in with `-device` have no id).

## VNC
Every machine can be shown over VNC with `-vnc`, using QEMU's syntax: `-vnc :1` (all interfaces, port 5901), `-vnc localhost:1`, `-vnc unix:/path`, with options `password=on`, `to=L` and `share=`. Without `-display`, `-vnc` runs with no local window. See `-vnc ?`.

> ``change vnc password``

Prompts for a new VNC password. Like QEMU, passwords only work when the server was started with `password=on`; until one is set, clients are refused.

> ``set_password vnc <password>``

Sets the VNC password without prompting.

> ``expire_password vnc now|never``

Expires the password immediately (clients are refused until a new one is set), or leaves it valid.

## Screen and input
> ``screendump <file>[.png]``

Saves a screenshot (PPM, or PNG if the name ends in `.png`).

# Commands that need machine support
These are available on every machine that implements them; `help` marks the ones the current machine doesn't support.

> ``savevm <file>`` / ``loadvm <file>``

Saves or restores the full machine state.  On machines built from core
devices (the IBM 5150) a load checks the whole file against the machine
first - the same devices, RAM and disks - and if anything doesn't fit it
says what and changes nothing.

> ``sendkey <keys>``

Presses keys or buttons on the machine's input device. The key names depend on the machine (e.g. `sendkey start` on the NES, `sendkey up-fire` or `sendkey reset` on the Atari 2600, `sendkey HELLO enter` on the Apple I).

> ``hexeditor``

Toggles the hex editor window (the same as Debug > Hex Editor).

# Machine-specific commands
Run `help` on any machine for the authoritative list: it shows the commands that machine provides, in their own section, and `help all` every command (with `*` on this machine's).  The monitor itself knows no machines: a command is there when the running machine provides it, and elsewhere says "not supported on this machine".  The Machines column below is for reference.

| Command | Machines | Description |
|---------|----------|-------------|
| `gamegenie add <code> [name]` / `list` / `on <code>` / `off <code>` / `delete <code>` | nes, nespal, famicom, dendy | manage Game Genie codes (the same list as Debug > Game Genie, saved per game in `<config>/<game>.cht`) |
| `cartpin [list]` / `cartpin <pin> good\|open\|flaky` / `cartpin tilt <deg>` / `cartpin reinsert` / `cartpin clock <Hz>\|default` | nes, nespal, famicom, dendy | tilt the cartridge (-5 to 5 degrees; + lifts the pin 30 end), fault cartridge connector contacts (by number or label, e.g. `cartpin m2 open`, `cartpin ppu_d3 flaky`) and set the CPU clock; the same as Debug > Cartridge Pins (see MACHINES_MOS.md) |
| `ppudump`, `mapperdump` | NES family, VS. System (`mapperdump` also Atari 2600) | show PPU state / mapper registers |
| `dipswitch [list \| <switch> <value>]` / `dip` | vssmb, vsskatekids, 5clown, magicfly, 7mezzo, destroyer, altair2, atari2600 | list or set DIP switches (Atari 2600: the console's Color/B&W and difficulty switches) |
| `coin [slot]` | vssmb, vsskatekids, 5clown, magicfly, 7mezzo | insert a coin |
| `service` | vssmb, vsskatekids | press the service button |
| `mouse`, `mousemove`, `mouseclear`, `mousestate` | um6578, asobou, czdf1 (`mousemove`, `mousestate` also i2000) | drive a synthetic mouse |
| `key`, `trace`, `history`, `calls`, `dump`, `vhptstats`, `faultstats` | i2000, generic-ia64 | IA-64 debugging |
| `atapistate` | i2000, generic-ia64 | ATAPI CD-ROM state (the device's own) |
| `vgareg`, `vgapeek` | i2000, generic-ia64 | VGA registers / plane bytes (on the i2000, the display card's VGA core: the Rage 128's or, with `-vga std`, the standard VGA's) |
| `input` | i2000, generic-ia64 | keyboard controller and key backlog (i2000: also PIT) |
| `panel`, `mousekick`, `iosapic`, `audio` | i2000 | i2000 debugging: front panel; I/O SAPIC, PIC and CPU interrupt state; sound card and host audio |
| `irqs` | i2000 | the interrupt lines: each one's 8259 input, GSI, I/O SAPIC entry, current route (sapic, legacy, none), legacy latch and last edge sent, plus the 8259 registers |
| `regpoke` | generic-ia64 | generic IA-64 debugging |
| `battery_set <percent>`, `battery_state plugged\|unplugged\|charging\|idle\|removed\|inserted`, `battery_sim off\|<drain-min> [charge-min]`, `battery_info` | generic-ia64 with `-device battery` | the laptop battery and AC adapter (ACPI): set the charge; plug or unplug AC, hold off charging, take the battery out or put it back; drain on battery and charge on AC over these minutes (run flat with no AC, the machine loses power); show the state. Options: `-device battery[,percent=N][,state=unplugged\|plugged\|idle][,present=off][,capacity=mWh][,drain=min][,charge=min]` |
| `disas [addr] [count]` / `u` | atari2600 | disassemble, with TIA/RIOT register names and symbols |
| `tia`, `riot` | atari2600 | chip state: registers, object positions, collisions; timer and ports |
| `frame [n]`, `scanline [n]`, `breakline <n> \| off` | atari2600 | run n frames / scanlines then stop; stop when the beam reaches a scanline |
| `trace <file> \| off` | atari2600 | log every instruction with frame, scanline and cycle |
| `frameinfo [watch on \| off]` | atari2600 | scanline counts, VSYNC and picture lines of recent frames; report changes |
| `debugcolors [on \| off]`, `hide <p0 p1 m0 m1 bl pf \| none>` | atari2600 | fixed object colours; leave objects out of the picture |
| `view [tv \| full]` | atari2600 | the TV picture or the full-frame debug view (also View menu) |
| `reload`, `autoreload [on \| off]` | atari2600 | reload the cartridge (and symbols) now / whenever the file changes |

# Adding commands (for developers)
GMP lives in `core/src/monitor_qmp.c` (the tray and node model behind `blockdev-*` is in `core/src/monitor_block.c`) and uses the bundled [cJSON](https://github.com/DaveGamble/cJSON) (`core/third_party/cjson`, MIT) for all JSON parsing and generation; add QMP commands to its `qmp_cmds[]` table.

All commands are declared in the `mon_cmds[]` table in `core/src/monitor_cmds.c`; `help` is generated from it. Machines implement the ones the core can't with `gemu_monitor_bind()`, and provide a memory view with `gemu_monitor_set_memory()`. See the comment at the top of `monitor_cmds.c` and `core/include/gemu/monitor.h`.
