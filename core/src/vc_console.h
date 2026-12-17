#pragma once
/*
 * The monitor's console as a text screen (-monitor vc), for a display that
 * draws it in its window: what the monitor printed, then the "(gemu) "
 * prompt with the line being typed, drawn with the VGA font.  The display
 * feeds it keys and draws it when vc_console_sync() says it changed.
 */
#include <stdbool.h>
#include <stdint.h>

#define VC_CHAR_W 8
#define VC_CHAR_H 16

typedef struct VcConsole VcConsole;

typedef enum {
    VC_KEY_ENTER, VC_KEY_BACKSPACE, VC_KEY_DELETE,
    VC_KEY_LEFT, VC_KEY_RIGHT, VC_KEY_HOME, VC_KEY_END,
    VC_KEY_UP, VC_KEY_DOWN,                 /* the lines typed before */
    VC_KEY_SCROLL_UP, VC_KEY_SCROLL_DOWN,   /* Ctrl+Up/Down: a line */
    VC_KEY_PAGE_UP, VC_KEY_PAGE_DOWN,       /* Ctrl+PgUp/PgDn (and PgUp/PgDn): a screen */
    VC_KEY_KILL,                            /* Ctrl+U: the line typed so far */
} VcKey;

VcConsole *vc_console_new(void);
void       vc_console_free(VcConsole *c);
/* Takes in what the monitor printed since; true when the screen changed
 * (that, typing, scrolling or the cursor's blink; now_ms: any clock). */
bool       vc_console_sync(VcConsole *c, uint32_t now_ms);
void       vc_console_key(VcConsole *c, VcKey key);
void       vc_console_text(VcConsole *c, const char *utf8);
/* The screen, cols x rows characters, into argb (cols*8 x rows*16). */
void       vc_console_render(VcConsole *c, uint32_t *argb, int cols, int rows);
