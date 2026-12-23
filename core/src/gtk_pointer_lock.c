/*
 * GTK display: locking the pointer on Wayland.
 *
 * GTK 3 can't warp the pointer on Wayland, and has no API for the protocols
 * that replace warping there, so this speaks them itself on GDK's connection:
 * zwp_pointer_constraints_v1 locks the pointer in place (and the compositor
 * releases it when the window loses focus), zwp_relative_pointer_v1 reports
 * how far the mouse moves.  The two protocols' interface tables are written
 * out here rather than generated (wayland-scanner), so the build needs only
 * wayland-client, which GDK's Wayland backend uses already.  Their objects
 * live on a queue of our own, dispatched each poll.
 */
#include "gtk_pointer_lock.h"

#include <stdlib.h>
#include <string.h>

#ifdef GEMU_GTK_WAYLAND
#include <gdk/gdkwayland.h>
#include <wayland-client.h>

/* ── relative-pointer-unstable-v1 and pointer-constraints-unstable-v1 ────── */

static const struct wl_interface relative_pointer_manager_iface;
static const struct wl_interface relative_pointer_iface;
static const struct wl_interface pointer_constraints_iface;
static const struct wl_interface locked_pointer_iface;
static const struct wl_interface confined_pointer_iface;

static const struct wl_interface *rel_types[] = {
    NULL, NULL, NULL, NULL, NULL, NULL,
    &relative_pointer_iface, &wl_pointer_interface,
};
static const struct wl_message relative_pointer_manager_requests[] = {
    { "destroy", "", rel_types + 0 },
    { "get_relative_pointer", "no", rel_types + 6 },
};
static const struct wl_interface relative_pointer_manager_iface = {
    "zwp_relative_pointer_manager_v1", 1, 2, relative_pointer_manager_requests, 0, NULL,
};
static const struct wl_message relative_pointer_requests[] = {
    { "destroy", "", rel_types + 0 },
};
static const struct wl_message relative_pointer_events[] = {
    { "relative_motion", "uuffff", rel_types + 0 },
};
static const struct wl_interface relative_pointer_iface = {
    "zwp_relative_pointer_v1", 1, 1, relative_pointer_requests, 1, relative_pointer_events,
};

static const struct wl_interface *con_types[] = {
    NULL, NULL,
    &locked_pointer_iface, &wl_surface_interface, &wl_pointer_interface,
    &wl_region_interface, NULL,
    &confined_pointer_iface, &wl_surface_interface, &wl_pointer_interface,
    &wl_region_interface, NULL,
    &wl_region_interface,
};
static const struct wl_message pointer_constraints_requests[] = {
    { "destroy", "", con_types + 0 },
    { "lock_pointer", "noo?ou", con_types + 2 },
    { "confine_pointer", "noo?ou", con_types + 7 },
};
static const struct wl_interface pointer_constraints_iface = {
    "zwp_pointer_constraints_v1", 1, 3, pointer_constraints_requests, 0, NULL,
};
static const struct wl_message locked_pointer_requests[] = {
    { "destroy", "", con_types + 0 },
    { "set_cursor_position_hint", "ff", con_types + 0 },
    { "set_region", "?o", con_types + 12 },
};
static const struct wl_message locked_pointer_events[] = {
    { "locked", "", con_types + 0 },
    { "unlocked", "", con_types + 0 },
};
static const struct wl_interface locked_pointer_iface = {
    "zwp_locked_pointer_v1", 1, 3, locked_pointer_requests, 2, locked_pointer_events,
};
static const struct wl_message confined_pointer_requests[] = {
    { "destroy", "", con_types + 0 },
    { "set_region", "?o", con_types + 12 },
};
static const struct wl_message confined_pointer_events[] = {
    { "confined", "", con_types + 0 },
    { "unconfined", "", con_types + 0 },
};
static const struct wl_interface confined_pointer_iface = {
    "zwp_confined_pointer_v1", 1, 2, confined_pointer_requests, 2, confined_pointer_events,
};

#define LIFETIME_ONESHOT 1

/* ── The lock ────────────────────────────────────────────────────────────── */

struct GtkPointerLock {
    GtkWidget          *toplevel;
    struct wl_display  *display;
    struct wl_event_queue *queue;
    struct wl_registry *registry;
    struct wl_proxy    *rel_manager;   /* zwp_relative_pointer_manager_v1 */
    struct wl_proxy    *constraints;   /* zwp_pointer_constraints_v1 */
    struct wl_proxy    *rel_pointer;   /* while locked */
    struct wl_proxy    *locked;
    void (*motion)(void *ud, double dx, double dy);
    void (*lost)(void *ud);
    void *ud;
};

static void destroy_request(struct wl_proxy *p) {
    if (p)
        wl_proxy_marshal_flags(p, 0, NULL, wl_proxy_get_version(p), WL_MARSHAL_FLAG_DESTROY);
}

static void on_global(void *data, struct wl_registry *reg, uint32_t name,
                      const char *iface, uint32_t version) {
    GtkPointerLock *l = data;
    (void)version;
    if (!strcmp(iface, relative_pointer_manager_iface.name) && !l->rel_manager)
        l->rel_manager = wl_registry_bind(reg, name, &relative_pointer_manager_iface, 1);
    else if (!strcmp(iface, pointer_constraints_iface.name) && !l->constraints)
        l->constraints = wl_registry_bind(reg, name, &pointer_constraints_iface, 1);
}

static void on_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener registry_listener = { on_global, on_global_remove };

static void on_relative_motion(void *data, struct wl_proxy *p, uint32_t t_hi, uint32_t t_lo,
                               wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t udx, wl_fixed_t udy) {
    GtkPointerLock *l = data;
    (void)p; (void)t_hi; (void)t_lo; (void)udx; (void)udy;
    /* accelerated, as the desktop moves its own pointer (and SDL reports) */
    if (l->locked) l->motion(l->ud, wl_fixed_to_double(dx), wl_fixed_to_double(dy));
}

static const struct {
    void (*relative_motion)(void *, struct wl_proxy *, uint32_t, uint32_t,
                            wl_fixed_t, wl_fixed_t, wl_fixed_t, wl_fixed_t);
} relative_listener = { on_relative_motion };

static void on_locked(void *data, struct wl_proxy *p) { (void)data; (void)p; }

static void on_unlocked(void *data, struct wl_proxy *p) {
    GtkPointerLock *l = data;
    (void)p;
    /* a one-shot lock is over for good: the window lost focus */
    if (l->locked) l->lost(l->ud);
}

static const struct {
    void (*locked)(void *, struct wl_proxy *);
    void (*unlocked)(void *, struct wl_proxy *);
} locked_listener = { on_locked, on_unlocked };

GtkPointerLock *gtk_pointer_lock_new(GtkWidget *toplevel,
                                     void (*motion)(void *ud, double dx, double dy),
                                     void (*lost)(void *ud), void *ud) {
    GdkDisplay *gd = gtk_widget_get_display(toplevel);
    if (!motion || !lost || !GDK_IS_WAYLAND_DISPLAY(gd)) return NULL;
    GtkPointerLock *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    l->toplevel = toplevel;
    l->motion = motion;
    l->lost = lost;
    l->ud = ud;
    l->display = gdk_wayland_display_get_wl_display(gd);
    l->queue = wl_display_create_queue(l->display);
    if (!l->queue) { free(l); return NULL; }
    /* the registry (and so all it binds) on our queue, from the start */
    struct wl_display *wrapper = wl_proxy_create_wrapper(l->display);
    if (!wrapper) { wl_event_queue_destroy(l->queue); free(l); return NULL; }
    wl_proxy_set_queue((struct wl_proxy *)wrapper, l->queue);
    l->registry = wl_display_get_registry(wrapper);
    wl_proxy_wrapper_destroy(wrapper);
    if (l->registry) {
        wl_registry_add_listener(l->registry, &registry_listener, l);
        wl_display_roundtrip_queue(l->display, l->queue);
    }
    if (!l->rel_manager || !l->constraints) {
        gtk_pointer_lock_free(l);
        return NULL;
    }
    return l;
}

bool gtk_pointer_lock_start(GtkPointerLock *l) {
    if (!l || l->locked) return l && l->locked;
    GdkWindow *win = gtk_widget_get_window(l->toplevel);
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(l->toplevel));
    GdkDevice *dev = seat ? gdk_seat_get_pointer(seat) : NULL;
    struct wl_surface *surface = win ? gdk_wayland_window_get_wl_surface(win) : NULL;
    struct wl_pointer *pointer = dev ? gdk_wayland_device_get_wl_pointer(dev) : NULL;
    if (!surface || !pointer) return false;

    l->rel_pointer = wl_proxy_marshal_flags(l->rel_manager, 1, &relative_pointer_iface,
                                            wl_proxy_get_version(l->rel_manager), 0,
                                            NULL, pointer);
    l->locked = wl_proxy_marshal_flags(l->constraints, 1, &locked_pointer_iface,
                                       wl_proxy_get_version(l->constraints), 0,
                                       NULL, surface, pointer, NULL,
                                       (uint32_t)LIFETIME_ONESHOT);
    if (!l->rel_pointer || !l->locked) {
        gtk_pointer_lock_stop(l);
        return false;
    }
    wl_proxy_add_listener(l->rel_pointer, (void (**)(void))&relative_listener, l);
    wl_proxy_add_listener(l->locked, (void (**)(void))&locked_listener, l);
    wl_display_flush(l->display);
    return true;
}

void gtk_pointer_lock_stop(GtkPointerLock *l) {
    if (!l) return;
    destroy_request(l->locked);
    destroy_request(l->rel_pointer);
    l->locked = l->rel_pointer = NULL;
    wl_display_flush(l->display);
}

void gtk_pointer_lock_dispatch(GtkPointerLock *l) {
    if (l) wl_display_dispatch_queue_pending(l->display, l->queue);
}

void gtk_pointer_lock_free(GtkPointerLock *l) {
    if (!l) return;
    gtk_pointer_lock_stop(l);
    destroy_request(l->rel_manager);
    destroy_request(l->constraints);
    if (l->registry) wl_proxy_destroy((struct wl_proxy *)l->registry);
    wl_display_flush(l->display);
    wl_event_queue_destroy(l->queue);
    free(l);
}

#else /* no Wayland: the display grabs and warps */

GtkPointerLock *gtk_pointer_lock_new(GtkWidget *toplevel,
                                     void (*motion)(void *ud, double dx, double dy),
                                     void (*lost)(void *ud), void *ud) {
    (void)toplevel; (void)motion; (void)lost; (void)ud;
    return NULL;
}
bool gtk_pointer_lock_start(GtkPointerLock *l) { (void)l; return false; }
void gtk_pointer_lock_stop(GtkPointerLock *l) { (void)l; }
void gtk_pointer_lock_dispatch(GtkPointerLock *l) { (void)l; }
void gtk_pointer_lock_free(GtkPointerLock *l) { (void)l; }

#endif
