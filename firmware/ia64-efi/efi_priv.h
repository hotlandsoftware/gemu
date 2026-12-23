#pragma once
/* GEMU EFI's internals, shared by its files (not for machines). */
#include "gemu_efi.h"
#include <stdarg.h>

#define EFI_VERSION "0.1"

#define EFI_COLS (GEMU_EFI_SCREEN_W / 8)        /* the 8x16 font: 100 x 37 */
#define EFI_ROWS (GEMU_EFI_SCREEN_H / 16)
#define EFI_LINE_MAX 120
#define EFI_MAX_DEVICES 16

/* Colours, as EFI's text attributes: foreground | background << 4. */
enum {
    EFI_BLACK, EFI_BLUE, EFI_GREEN, EFI_CYAN, EFI_RED, EFI_MAGENTA, EFI_BROWN,
    EFI_LIGHTGRAY, EFI_DARKGRAY, EFI_LIGHTBLUE, EFI_LIGHTGREEN, EFI_LIGHTCYAN,
    EFI_LIGHTRED, EFI_LIGHTMAGENTA, EFI_YELLOW, EFI_WHITE,
};
#define EFI_ATTR(fg, bg) ((uint8_t)((fg) | (bg) << 4))
#define EFI_NORMAL    EFI_ATTR(EFI_LIGHTGRAY, EFI_BLACK)
#define EFI_BRIGHT    EFI_ATTR(EFI_WHITE, EFI_BLACK)
#define EFI_TITLE     EFI_ATTR(EFI_WHITE, EFI_BLUE)
#define EFI_HIGHLIGHT EFI_ATTR(EFI_BLACK, EFI_LIGHTGRAY)
#define EFI_DIM       EFI_ATTR(EFI_DARKGRAY, EFI_BLACK)

/* Keys, as the firmware sees them. */
enum {
    EFI_KEY_NONE = 0,
    EFI_KEY_ENTER = 0x100, EFI_KEY_ESC, EFI_KEY_BACKSPACE, EFI_KEY_TAB,
    EFI_KEY_UP, EFI_KEY_DOWN, EFI_KEY_LEFT, EFI_KEY_RIGHT,
    EFI_KEY_HOME, EFI_KEY_END, EFI_KEY_PGUP, EFI_KEY_PGDN, EFI_KEY_DELETE,
    EFI_KEY_F1,                                 /* F1-F12 in order */
};

typedef enum {
    EFI_PHASE_MENU,         /* the boot manager */
    EFI_PHASE_MESSAGE,      /* boot messages: a key returns to the menu */
    EFI_PHASE_SHELL,
} EfiPhase;

typedef enum {
    EFI_MENU_MAIN,
    EFI_MENU_BOOT_FROM,
} EfiMenu;

typedef enum {
    EFI_TIMER_NONE,
    EFI_TIMER_AUTOBOOT,     /* the menu's countdown */
    EFI_TIMER_REBOOT,       /* -boot reboot-timeout after a failed boot */
} EfiTimer;

/* Everything that is state (saved with the machine): plain data only. */
typedef struct {
    uint32_t magic;             /* EFI_STATE_MAGIC: the layout's version */
    uint8_t  phase, menu, sel, timer;
    uint8_t  once_used;         /* -boot once= has had its power-on */
    uint8_t  cursor_on;         /* the shell's cursor is drawn */
    uint8_t  attr;
    uint8_t  n_seq;
    uint8_t  seq[3];            /* the boot order: GemuEfiMedia, best first */
    uint8_t  pad[3];
    uint16_t row, col;          /* the console's cursor */
    uint16_t line_len;
    uint64_t clock_ns;          /* the firmware's time: advances while polled */
    uint64_t timer_ns;          /* when the timer fires, on clock_ns */
    uint64_t timer_shown;       /* the seconds left last shown */
    char     line[EFI_LINE_MAX + 1];
    uint16_t cells[EFI_ROWS][EFI_COLS];         /* character | attribute << 8 */
} EfiState;
#define EFI_STATE_MAGIC 0x31494645u             /* "EFI1" */

struct GemuEfi {
    GemuEfiPlatform    p;
    GemuEfiBootOptions boot;
    EfiState           st;
    /* Host side, not state: */
    uint32_t *fb;
    unsigned  stride;
    uint64_t  last_ns;          /* the clock at the last poll; 0 = not yet */
    unsigned  n_dev;
    GemuEfiDevice dev[EFI_MAX_DEVICES];
    unsigned  dev_index[EFI_MAX_DEVICES];   /* the platform's number for each */
};

/* efi_console.c: a text console on the framebuffer. */
void efi_con_init(GemuEfi *e);
void efi_con_redraw(GemuEfi *e);
void efi_con_clear(GemuEfi *e);
void efi_con_attr(GemuEfi *e, uint8_t attr);
void efi_con_goto(GemuEfi *e, unsigned row, unsigned col);
void efi_con_putc(GemuEfi *e, char c);
void efi_con_puts(GemuEfi *e, const char *s);
void efi_con_printf(GemuEfi *e, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
/* Row `row` from column `col` to the end: blanks in `attr`, then `text`. */
void efi_con_line(GemuEfi *e, unsigned row, unsigned col, uint8_t attr, const char *text);
void efi_con_cursor(GemuEfi *e, bool on);

/* efi_bootmgr.c */
void efi_scan_devices(GemuEfi *e);
const char *efi_media_name(GemuEfiMedia m);
void efi_enter_menu(GemuEfi *e, bool countdown);

/* efi_shell.c */
void efi_shell_enter(GemuEfi *e);
void efi_shell_key(GemuEfi *e, int key);
