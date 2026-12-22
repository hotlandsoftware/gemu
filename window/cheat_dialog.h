#pragma once
/* Debug > Game Genie: the window that edits a NesCheats list, in the style
 * of FCE Ultra's Cheats dialog - the codes with on/off checkboxes, and
 * Name / Code / Address / Value / Compare fields that encode and decode as
 * you type, with Add / Update / Delete.
 *
 * Four implementations: cheat_dialog_sdl.c (drawn with SDL; Linux and
 * Windows), cheat_dialog_gtk.c (GTK builds, used with -display gtk),
 * cheat_dialog_qt6.cpp (Qt builds, -display qt6) and cheat_dialog_win32.c
 * (Windows, with -display win32). */
#include "nes_cheats.h"
#include <stdbool.h>

typedef struct CheatDialog {
    void (*show)(struct CheatDialog *);
    void (*hide)(struct CheatDialog *);
    bool (*visible)(const struct CheatDialog *);
    void (*refresh)(struct CheatDialog *);     /* once per frame */
    void (*destroy)(struct CheatDialog *);
} CheatDialog;

CheatDialog *cheat_dialog_sdl_create(NesCheats *cheats);
#ifdef GEMU_GTK
CheatDialog *cheat_dialog_gtk_create(NesCheats *cheats);
#endif
#ifdef GEMU_QT6
CheatDialog *cheat_dialog_qt6_create(NesCheats *cheats);
#endif
#ifdef _WIN32
CheatDialog *cheat_dialog_win32_create(NesCheats *cheats);
#endif

static inline void cheat_dialog_toggle(CheatDialog *d) {
    if (!d) return;
    if (d->visible(d)) d->hide(d);
    else d->show(d);
}
