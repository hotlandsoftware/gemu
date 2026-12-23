/*
 * GTK display: locking the pointer on Wayland (relative-pointer and
 * pointer-constraints protocols), where GTK 3 has no way to grab and warp it.
 * Elsewhere (X11, Windows, macOS) gemu_display_gtk.c grabs and warps instead.
 */
#ifndef GEMU_GTK_POINTER_LOCK_H
#define GEMU_GTK_POINTER_LOCK_H

#include <stdbool.h>
#include <gtk/gtk.h>

typedef struct GtkPointerLock GtkPointerLock;

/* NULL unless the window is on a Wayland compositor with both protocols */
GtkPointerLock *gtk_pointer_lock_new(GtkWidget *toplevel,
                                     void (*motion)(void *ud, double dx, double dy),
                                     void (*lost)(void *ud), void *ud);
/* Lock the pointer where it is; motion() gets its movement until stop, and
 * lost() if the compositor ends the lock (the window lost focus) */
bool gtk_pointer_lock_start(GtkPointerLock *l);
void gtk_pointer_lock_stop(GtkPointerLock *l);
/* Deliver motion read since the last call (each poll) */
void gtk_pointer_lock_dispatch(GtkPointerLock *l);
void gtk_pointer_lock_free(GtkPointerLock *l);

#endif
