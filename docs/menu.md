# Window menu bar

Every GEMU window has a menu bar along the top, for every machine. With
`-display sdl` GEMU draws it itself, in the style of DOSBox-X. With
`-display gtk` it is a normal GTK menu bar, and with `-display qt6` a normal
Qt 6 menu bar (dialogs and tool windows are Qt's too). On macOS the default is
`-display mac`: the same window as `sdl`, with its menus in the menu bar at the
top of the screen and macOS's own file and list dialogs. The menus are never
part of the emulated picture:
VNC clients (`-vnc`) and `screendump` see just the emulated screen.

| Menu    | Items |
|---------|-------|
| Machine | Pause, Reset, Screenshot (`gemu-YYYYMMDD-HHMMSS.png`), Quit |
| Blocks  | Add drive... (machines with drive bays, such as the Atari 400/800's D1: to D8:: a drive plugged into a free bay); one submenu per drive (`floppy0: disk.img`): Change..., Eject, Flip disk, and Remove drive for a drive in a bay. An empty bay's drive isn't listed |
| Input   | Add device... (pick a device from a list, then the port when it fits more than one; what's in that port comes out first); one submenu per port (titled with what's plugged in): Change device... (a list of what that port takes), Controls... (remap its keys and controller; not for devices without bindings, such as the Zapper) and Unplug; one entry per input device not in a port to remap its keys ("Other: console" for the Atari 2600's, below the ports; just its name on a machine without ports); Reset bindings to defaults. Hidden when the machine has neither ports nor remappable input (SDL) |
| Debug   | Hex Editor (machines that have one); Game Genie... on the NES/Famicom: a code manager like FCE Ultra's - codes with on/off checkboxes, Name/Code/Address/Value/Compare fields that encode and decode as you type, Add/Update/Delete; codes are saved per game |
| View    | Zoom To Fit, Zoom In (Ctrl+Alt++), Zoom Out (Ctrl+Alt+-), Best Fit (Ctrl+Alt+0), as QEMU's - see below; which monitor the window shows, on machines with several (e.g. an IBM 5150 with CGA + MDA); Ctrl+Alt+1..9. Detach ... to new window gives the current monitor its own window (closing it brings the monitor back) |
| Netplay | NES/Famicom: Connect... and Lobby... open the netplay window (server, lobby, chat - see docs/netplay.md); Disconnect |
| Help    | About GEMU |

The window starts at `-scale N` times the machine's picture (1x by default), and you can resize it by dragging its edges.
With View > Zoom To Fit unchecked (the default) the picture stays at a whole-number zoom, centred with a black
border when the window is bigger, and the window follows the picture when the machine changes resolution.
Checked, the picture stretches to fill the window, keeping its shape. (A machine whose natural window size isn't
a whole multiple of its picture, such as the KIM-1's panel, starts with it checked.) Zoom In and Zoom Out step that zoom (1x to 8x)
and size the window to it; Best Fit goes back to 1x - the way back to a clean size after dragging the window.
These work in the SDL, GTK, Qt 6, Windows and macOS windows.

The menus run the matching monitor commands (`stop`/`cont`, `system_reset`,
`screendump`, `change`, `eject`). The Blocks menu therefore lists the same
devices as `info block`.

## Keyboard and controller

These are for the menu bar drawn in the window (`-display sdl`). With
`-display mac`, use macOS's own shortcut, Ctrl+F2.

- **Ctrl+Shift+Tab** opens the first menu. It works on every machine.
- **Tab** (or the controller's Menu button) also works on machines without a
  keyboard. On machines with a keyboard (such as the IBM 5150), Tab goes to
  the guest.
- Arrow keys move between items, Enter selects, and Esc closes the menu.

The Change... item opens a file browser. Use Enter or double-click to open a
file or directory, choose `..` to go up, and type a letter to jump to
the files that start with it.
