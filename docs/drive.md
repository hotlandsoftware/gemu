Disk images are attached the same way as in QEMU: with `-drive`, or with QEMU's shorthand options.

The NES's Famicom Disk System (`-device fds`) and the Atari 810 (`-device atari810`) take `-drive`, `-fda` and `-floppy` too. They read their own image formats (.fds, .atr), so `format=` isn't checked, and they keep their own write behaviour: FDS writes go to the game's save file; Atari writes go to the .atr as they happen (kept in memory with `snapshot=on`, refused on a `readonly=on` or read-only file, as a write-protected disk refuses them).

# -drive
```
-drive [file=PATH][,if=ide|floppy|scsi|...][,bus=N][,unit=N][,index=N]
       [,media=disk|cdrom][,readonly=on|off][,snapshot=on|off][,format=raw][,id=NAME]
```
- `if=` defaults to the machine's default interface (IDE on PC-class machines).
- `index=N` picks a position on the interface: IDE has two units per bus, so index 0/1 are `ide0` master/slave and index 2/3 are `ide1`. Without `index`, `bus` or `unit`, a drive takes the next free unit.
- A CD-ROM or floppy drive can be given without `file=` to start empty; insert media later from the monitor.
- `media=cdrom` is always read-only. `readonly=on` makes writes fail as on write-protected media.
- `snapshot=on` keeps every write in memory and discards it on exit; `-snapshot` does this for all drives.
- Only raw images are supported (make a blank one with `gemu-img create`, below; convert others with `qemu-img convert -O raw`). Write a comma inside a value as `,,`.
- QEMU keys with no meaning here (`cache=`, `aio=`, `discard=`, `werror=`, ...) are accepted and ignored.

# Shorthand
| Option | Same as |
|--------|---------|
| `-hda`..`-hdd FILE` | `-drive file=FILE,index=0..3,media=disk` |
| `-cdrom FILE` | `-drive file=FILE,index=2,media=cdrom` |
| `-fda`/`-fdb FILE` (also `-floppy`) | `-drive file=FILE,index=0..1,if=floppy` |
| `-snapshot` | `snapshot=on` on every drive |

As in QEMU, a machine can have default drives: the IBM 5150's drive A: (`floppy0`) is there and empty when no floppy drive is given, so you can insert a diskette later. `-nodefaults` turns default drives off.

A drive the machine has no device for is an error ("machine type does not support if=...,bus=...,unit=..."), as in QEMU.

# Making images: gemu-img
`bin/gemu-img` makes blank disk images, as `qemu-img create` does:
```
gemu-img create [-f raw|file] FILE SIZE
gemu-img create [-f raw|file] FILE [-ss BYTES] -chs C,H,S
gemu-img create [-f raw|file] FILE -type N
```
- `SIZE` is read as qemu-img reads it: bytes, or `K` `M` `G` `T` `P` `E` (powers of 1024, either case; `1.5G` works), or `0x` hex. The image is rounded up to whole sectors, as qemu-img rounds to 512: `gemu-img create a.img 10G` makes the same 20,971,520 sectors.
- `-chs C,H,S` gives the geometry instead, as MAME's chdman does: C x H x S sectors of `-ss` bytes (default 512). `-ss` takes a power of two from 128 to 65536.
- `-type N` is an IBM AT / PS/2 BIOS fixed disk type (the number in CMOS): `-type 1` is 306 cylinders, 4 heads, 17 sectors, the original 10 MB drive; `-type 2` the AT's standard 20 MB. Types 1-33 are IBM's (type 15 is reserved); `gemu-img create -type ?` lists them with their precompensation and landing zone. The table is IBM's PS/2 and PC BIOS Interface Technical Reference, figure 4-2 (1991).
- Formats: `raw` (the default) allocates all the space on the disk now, so the guest can never run out of host disk mid-write; `file` is a plain file of that size, sparse where the file system allows, taking space as it is written. Both are the bare sectors: any `-drive`/`-hda` takes either.
- An image is only its sectors: the geometry isn't stored in it. The machine (or its BIOS setup) is told the drive type or geometry as on real hardware.
- As with qemu-img, an existing `FILE` is overwritten.

# Monitor
Drives have QEMU's names - `ide0-hd0`, `ide1-cd0`, `floppy0`, ... or their `id=`:
```
(gemu) info block
floppy0: dos.img (raw)
    Removable device: not locked, tray closed
(gemu) change floppy0 disk2.img
(gemu) eject ide1-cd0
```

# Machines
| Machine | Drives |
|---------|--------|
| `ibm5150` | up to four diskette drives (`if=floppy`, 160K/180K/320K/360K images). The diskette adapter is installed when a floppy drive is given; POST then boots from A:. No IDE. |
| `generic-8088` | up to four diskette drives (`if=floppy`, 160K-2.88M images; A: is there, empty, by default) and four hard disks, `-hda`..`-hdd` (80h-83h), which its BIOS serves itself (no adapter card; geometry from the partition table, else 16 heads x 63 sectors). No CD-ROM. `-boot a|b|c` picks the boot drive. |
| `atari400` (`atari400a`, `atari800`) | up to eight Atari 810s, D1: to D8: (`floppy0` to `floppy7`, `.atr` images, single or double density). D1: is there by default (`-device none` removes it); each `-device atari810` is a drive, and a disk given for a later one (`-fdb`, `-drive if=floppy,index=N`) adds the drives up to it. Atari DOS 2.0S/2.5 use D1: to D4: (an 810's switches go to 4); MyDOS and SpartaDOS use all eight. The 810's read, write, status and format commands. An empty drive doesn't answer (as a switched-off one), so the machine boots the cartridge, BASIC or Memo Pad. While it runs, drives plug into the bays `d1` to `d8` and out again: `device_add atari810,bus=d5` / `device_del d5`, or Blocks > Add drive... / Remove drive; a removed drive's disk comes out with it. |
| `i2000` | `ide0-hd0` ATA hard disk (`-hda`), `ide1-cd0` ATAPI CD-ROM (`-cdrom`). |
| `generic-ia64` | `ide0-hd0` hard disk, `ide1-cd0` CD-ROM. |
