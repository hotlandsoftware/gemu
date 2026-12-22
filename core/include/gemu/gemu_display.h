#pragma once
/*
 * GemuDisplay - unified display + input interface for all GEMU emulators.
 *
 * DESIGN
 * ──────
 * Each machine describes its inputs as a flat table of named actions
 * (GemuActionDef[]). The display core maps physical keys to those actions
 * (defaults in the table, overrides from gemu.ini) and returns a uint32_t
 * bitmask each frame.  The machine never sees SDL keycodes, caca keycodes,
 * or GDK keysyms - only its own action bits.
 *
 * The machine always owns the run loop. gemu_display_poll() is non-blocking;
 * it drains the backend's event queue and returns the current action bitmask.
 *
 * All framebuffers are passed as ARGB8888 (0xAARRGGBB). Machines with
 * palette or monochrome framebuffers convert before calling
 * gemu_display_render().  The extra memcpy is negligible for the display
 * sizes these machines use.
 */

#include <stdint.h>
#include <stdbool.h>
#include "display.h"    /* GemuDisplayType, GemuRendererType */
#include "monitor.h"    /* GemuMonitor */

typedef struct GemuDisplay GemuDisplay;

/* ── Action table ────────────────────────────────────────────────────────────
 *
 * Machines declare an array of these at startup.  Each entry names one
 * logical action, assigns it a single bitmask position, and provides a
 * default key binding expressed as an SDL key name string (the same
 * vocabulary used in gemu.ini: "Z", "Return", "Up", "Left Shift", …).
 * gemu.ini overrides the default if a matching [ini_section] / name entry
 * exists.  Backends that don't use SDL (caca, ncurses) map the key name
 * to their own keycode on init.
 *
 * Maximum 32 actions per machine (one uint32_t bitmask).
 */
typedef struct {
    const char *name;        /* INI key and human label, e.g. "A", "p1_up"  */
    uint32_t    bit;         /* single power-of-two bit in the action mask   */
    const char *default_key; /* SDL_GetKeyFromName()-compatible default       */
} GemuActionDef;

/* Convenience: define action bits as sequential powers of two */
#define GEMU_ACTION(n) (1u << (n))

/* ── Pointer state (light-gun / mouse) ───────────────────────────────────── */
typedef struct {
    int  x, y;      /* position in logical (framebuffer) pixels; -1 if outside */
    int  rel_x, rel_y; /* relative motion accumulated during the latest poll */
    bool button;
    bool pressed;   /* true for one poll when the primary button went down */
    bool right_button;
    bool right_pressed; /* true for one poll when the secondary button went down */
} GemuPointerState;

/* ── GTK-specific extras ─────────────────────────────────────────────────────
 *
 * Fields only used by the GTK backend.  Other backends ignore them.
 * Pass NULL/0 when not building with GTK.
 */
typedef struct {
    GemuMonitor *monitor;
    void       (*hex_toggle_cb)(void *ud);
    void        *hex_toggle_ud;
} GemuDisplayGtkExtras;

/* ── Input page descriptor ───────────────────────────────────────────────────
 * Partitions actions[] into named pages shown in the input menu.
 * Pages are consecutive slices: pages[0] covers the first n_actions actions, etc. */
typedef struct {
    const char *name;      /* page heading, e.g. "nes-controller", "famicom-mic" */
    int         n_actions; /* count of consecutive actions belonging to this page */
} GemuInputPage;

/* ── Display config ──────────────────────────────────────────────────────── */
typedef struct {
    /* Window / framebuffer (the title comes from gemu_window_title()) */
    int                  fb_width, fb_height; /* logical pixel dimensions */
    int                  scale;               /* ignored by terminal backends */
    int                  window_width;        /* override window width  (0 = fb_width*scale) */
    int                  window_height;       /* override window height (0 = fb_height*scale) */
    int                  aspect_w, aspect_h;  /* shape the picture is shown at, e.g. 4:3
                                               * for a 720x350 MDA; 0 = square pixels */
    GemuRendererType     renderer;            /* SDL hint; ignored elsewhere */

    /* Action table */
    const GemuActionDef *actions;
    int                  n_actions;
    const char          *ini_section; /* gemu.ini section, e.g. "nes-controller" */
    bool                 no_rebind;   /* show menu but hide the Input/rebind page */
    bool                 no_menu;     /* keyboard machine: Tab belongs to the guest, so
                                        * the menu opens only with Ctrl+Shift+Tab
                                        * (machine XML's menu="disabled") */

    /* Optional per-device pages; NULL means all actions on one page (ini_section). */
    const GemuInputPage *pages;
    int                  n_pages;
    bool                 capture_pointer; /* SDL: VM-style relative mouse capture */
    bool                 terminal_text;   /* curses: plain selectable ANSI text */

    /* The machine's monitor: the window menus use it for Pause, Reset,
     * Screenshot and the Blocks menu.  NULL leaves those out. */
    GemuMonitor         *monitor;

    /* GTK extras - NULL for non-GTK builds / backends */
    const GemuDisplayGtkExtras *gtk;
} GemuDisplayConfig;

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

/*
 * gemu_display_create() reads gemu.ini for the given ini_section, builds the
 * key → action map, and opens the window / terminal.  Returns NULL on failure.
 */
GemuDisplay *gemu_display_create(GemuDisplayType type,
                                 const GemuDisplayConfig *cfg);

/* The kind of window d actually is, for picking the matching tool windows
 * (Game Genie, netplay...): GEMU_DISPLAY_WIN32 where -display sdl was asked
 * for without SDL2.dll, GEMU_DISPLAY_NONE for a VNC-only display or no
 * display. */
GemuDisplayType gemu_display_type(const GemuDisplay *d);

/* Whether gemu_display_create() will return a display for `type`: true for
 * any real backend, and for -display none when -vnc is serving the screen.
 * Machines that skip display work when headless should test this rather
 * than comparing against GEMU_DISPLAY_NONE. */
bool         gemu_display_wanted(GemuDisplayType type);
/* Whether a `type` window can open here: its toolkit loads and starts (on
 * Linux, a display server answers).  True for displays that need nothing
 * (none, curses, the native Win32 window).  gemu_args_parse() asks, and
 * falls back, before a machine sees the display. */
bool         gemu_display_available(GemuDisplayType type);
void         gemu_display_destroy(GemuDisplay *d);

/* ── Per-frame I/O ───────────────────────────────────────────────────────── */

/*
 * Push an ARGB8888 frame.  May be called with a NULL pixels pointer to signal
 * "nothing changed" (the backend may choose to skip redraw).
 * w and h must match cfg->fb_width / cfg->fb_height; they are accepted as
 * parameters to support machines that switch resolution mid-run (e.g. SCHIP).
 */
void gemu_display_render(GemuDisplay *d, const uint32_t *argb, int w, int h);
/*
 * A frame of palette indices instead: pixel i is pal[px[i] & mask].  For a
 * machine that keeps its frame that way, on a backend that draws it so
 * (gemu_display_can_render_indexed(); otherwise convert and call
 * gemu_display_render()) - a slow machine is spared making an ARGB frame
 * it may not even draw.  px and pal stay as they are until the next frame.
 */
bool gemu_display_can_render_indexed(const GemuDisplay *d);
void gemu_display_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                 unsigned mask, int w, int h);
/*
 * The picture changed size (a new video mode): frames from now on are w x h,
 * shown at aspect_w:aspect_h (0, 0 = square pixels).  The window keeps its
 * whole-number scale, so it grows or shrinks to fit the new picture.  No-op
 * when nothing changed; call it before rendering the first frame of the new
 * size.
 */
void gemu_display_set_size(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h);
void gemu_display_render_text(GemuDisplay *d, const char *text, int rows, int cols);
void gemu_display_set_paused(GemuDisplay *d, bool paused);

/* ── Debug menu ──────────────────────────────────────────────────────────────
 * Machine tools listed under the window's Debug menu (after Hex Editor),
 * e.g. the NES Game Genie manager. */
#define GEMU_DISPLAY_MAX_DEBUG_ITEMS 8
void gemu_display_add_debug_item(GemuDisplay *d, const char *label,
                                 void (*activate)(void *ud), void *ud);

/* ── Netplay menu ────────────────────────────────────────────────────────────
 * Items under a Netplay menu before Help, for machines that can play over
 * the network.  enabled (may be NULL) greys an item out while it's false. */
#define GEMU_DISPLAY_MAX_NETPLAY_ITEMS 6
void gemu_display_add_netplay_item(GemuDisplay *d, const char *label,
                                   void (*activate)(void *ud),
                                   bool (*enabled)(void *ud), void *ud);

/* ── Monitors ────────────────────────────────────────────────────────────────
 * A machine with several display adapters (e.g. an IBM PC with both an MDA
 * and a CGA) registers one head per monitor, head 0 being the one the
 * display was created with.  The window shows one head at a time, chosen
 * from the View menu (or Ctrl+Alt+1..9, as in QEMU); the machine renders
 * gemu_display_head() at that head's size. */
#define GEMU_DISPLAY_MAX_HEADS 8
typedef struct {
    const char *name;                 /* e.g. "Monitor 2 (MDA)" */
    int         width, height;        /* framebuffer size */
    int         aspect_w, aspect_h;   /* shown shape; 0 = square pixels */
} GemuDisplayHead;

void gemu_display_set_heads(GemuDisplay *d, const GemuDisplayHead *heads, int n);
int  gemu_display_head(const GemuDisplay *d);
void gemu_display_select_head(GemuDisplay *d, int head);

/* View > Detach: a monitor can also get a window of its own (closing it
 * brings the monitor back).  Machines with several heads render every head
 * gemu_display_head_shown() reports, each with gemu_display_render_head(). */
bool gemu_display_head_shown(const GemuDisplay *d, int head);
bool gemu_display_head_detached(const GemuDisplay *d, int head);
void gemu_display_render_head(GemuDisplay *d, int head, const uint32_t *argb, int w, int h);
bool gemu_display_detach_head(GemuDisplay *d, int head);

/* ── Window titles ───────────────────────────────────────────────────────────
 *
 * Titles are the same for every machine, like QEMU's: "GEMU", or
 * "GEMU (name)" when the user passed -name, with " [Paused]" appended while
 * the VM is paused (gemu_display_set_paused()).  Machines can't set their
 * own.  Secondary windows (terminals, tool windows) pass a role so they can
 * be told apart: "GEMU (name) - Hex Editor".
 */
void gemu_set_vm_name(const char *name);
const char *gemu_vm_name(void);   /* NULL when -name wasn't given */

/* -display sdl|gtk,show-menubar=off (as QEMU's GTK display): the window has
 * no menu bar.  Its functions stay reachable through the monitor and the
 * keyboard shortcuts. */
void gemu_display_set_show_menubar(bool show);
bool gemu_display_show_menubar(void);

/* Frame skip, on unless --no-frame-skips: when the machine is running
 * behind - the last frame took longer than 18 ms and it hasn't waited
 * (gemu_sleeps()) since - the window doesn't draw the next frame; never two
 * in a row, and one not drawn is drawn after 40 ms if no other comes.  On
 * a fast host it never happens; on a slow one drawing a big window can
 * cost as much as emulating a frame.
 *
 * GEMU_STATS=1 prints the speed every two seconds: frames a second, how
 * many were drawn, the time drawing took and how often the sound ran dry. */
void gemu_display_set_frame_skip(bool on);
void gemu_window_title(char *buf, size_t len, const char *role, bool paused);

/* A cartridge (or other media) loaded from an archive holding several
 * files (a .7z or .zip of a game's versions): once the window is up, ask
 * which one, current (the member loaded, "archive#member"'s part after
 * the '#') selected.  Picking another runs the monitor's "change
 * MEDIA archive#member"; the machine waits while the list is open.
 * Nothing in a window that can't show a list (-display none, curses...). */
void gemu_display_offer_archive(GemuDisplay *d, const char *media, const char *archive,
                                const char *current);

/*
 * Drain the backend's event queue (non-blocking).  Must be called once per
 * emulated frame.  Returns the bitmask of all currently-held action bits.
 *
 * For GTK: pumps pending GLib events.
 * For SDL: processes the SDL event queue.
 * For caca: polls caca_get_event with timeout=0.
 */
uint32_t gemu_display_poll(GemuDisplay *d);

/*
 * Action bit of the most recently newly-pressed key this frame (up→down
 * transition since the previous poll).  Returns 0 if no key was newly
 * pressed.  Use for CHIP-8 LD Vx,K and RCA wait-for-key semantics.
 *
 * The value is valid only immediately after gemu_display_poll().
 */
uint32_t gemu_display_last_pressed(const GemuDisplay *d);

/* ── Pointer (light-gun / mouse) ─────────────────────────────────────────── */

/*
 * Returns mouse/pointer state in framebuffer pixel coordinates.
 * x/y are -1 when the pointer is outside the emulator window.
 * The state is updated by gemu_display_poll(); query after polling.
 */
GemuPointerState gemu_display_get_pointer(const GemuDisplay *d);

/* ── Flags ───────────────────────────────────────────────────────────────── */

bool gemu_display_should_quit(const GemuDisplay *d);
bool gemu_display_reset_requested(const GemuDisplay *d);

/*
 * Clear quit/reset flags after acting on them.  Call at the start of the
 * machine's reset handling so a re-triggered reset during reset is not lost.
 */
void gemu_display_clear_flags(GemuDisplay *d);

/* ── Raw key queue (VP-601 / full keyboard mode) ─────────────────────────── */

/*
 * Returns the next Unicode codepoint from the raw key queue, or 0 if empty.
 * Call in a loop to drain all keys pressed since the last poll().
 * Backends produce UTF-32 values: printable characters are their Unicode
 * codepoint; common specials map as follows:
 *   Return → '\r'   Backspace → '\b'   Escape → 0x1b
 *   Tab    → '\t'   Delete    → 0x7f
 * Arrow and function keys are not enqueued (use the action bitmask instead).
 * Only populated for machines that request raw key input; always empty
 * for machines that use the action-bitmask model exclusively.
 */
uint32_t gemu_display_pop_raw_key(GemuDisplay *d);

/* ── Key state query (full-keyboard machines) ───────────────────────────── */

/*
 * Returns true if the named key is currently held down.  The key_name uses
 * the same SDL key-name vocabulary as GemuActionDef.default_key ("a", "Return",
 * "Left Shift", "Home", "Escape", …).
 *
 * SDL backend: queries SDL_GetKeyboardState() - always accurate after poll().
 * Other backends: return false (they don't support arbitrary key queries).
 *
 * Intended for machines with large keyboards that don't fit in 32 action bits
 * (e.g. Pecom 32).  Machines using the standard action-bitmask model do not
 * need this.
 */
bool gemu_display_is_key_held(GemuDisplay *d, const char *key_name);

/* ── Input bindings ────────────────────────────────────── */

void gemu_display_reset_input_bindings(GemuDisplay *d);
void gemu_display_reset_input_bindings_ud(void *d);

/* The machine's input devices changed while it runs (device_add/device_del,
 * the Input menu): new actions, ini_section and pages, read from cfg as
 * gemu_display_create() reads them (also no_rebind and capture_pointer;
 * every other field is ignored).  The Input menu, the key and controller
 * bindings and the held keys follow.  cfg's tables must stay valid, as at
 * creation. */
void gemu_display_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg);

#ifdef GEMU_GTK
/* A yes/no question in a modal GTK message box (gemu_display_gtk.c, in the
 * "gtk" module with --enable-modules): true for Yes.  For a GTK display. */
bool gemu_gtk_ask_yes_no(const char *title, const char *question);
#endif
#ifdef GEMU_QT6
/* The same in a Qt message box (gemu_display_qt6.cpp, the "qt6" module).
 * For a Qt 6 display. */
bool gemu_qt6_ask_yes_no(const char *title, const char *question);
#endif
