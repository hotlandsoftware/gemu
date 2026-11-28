/*
 * The core device model: device types, a machine's tree of device
 * instances, and the type registry.  (.work/modular-devices, 2.1)
 *
 * A type is static data: a name, the size of its state and its hooks.  An
 * instance is a node in the machine's tree with a path like "isa/adlib";
 * its state (`priv`, `type->size` bytes) is allocated zeroed.
 *
 * Life cycle:
 *   gemu_machine_new()           an empty tree (the root has path "")
 *   gemu_device_add() ...        build the tree; nothing runs yet
 *   gemu_machine_init()          init every device, parents before children,
 *                                in the order they were added (each must
 *                                register its save state or be stateless);
 *                                they make their lines, timers, mappings
 *   (connect lines here)
 *   gemu_machine_start()         init if not done yet, then a power-on reset;
 *                                line callbacks run from here on
 *   gemu_device_add() later      (hot-plug) inits that device now, and
 *                                resets it if the machine is started
 *   gemu_machine_reset(kind)     reset hooks, pre-order, then
 *                                reset_after_children, post-order
 *   gemu_device_destroy()        children first (last added first), then the
 *                                device's own destroy hook
 *   gemu_machine_free()          destroys the whole tree
 *
 * Errors (a bad name, a duplicate, init failing) return NULL/false and leave
 * a message in gemu_machine_error().
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GemuMachine    GemuMachine;
typedef struct GemuDevice     GemuDevice;
typedef struct GemuDeviceType GemuDeviceType;
typedef struct GemuOptionDef  GemuOptionDef;     /* gemu/dev/option.h */
typedef struct GemuDeviceCore GemuDeviceCore;    /* the core's own per-device data */
typedef struct GemuMonitor    GemuMonitor;       /* gemu/monitor.h */

/* A monitor command a device type provides (gemu_monitor_attach_machine).
 * It is offered on machines that have a device of the type; with several,
 * the user picks one with "@path" as the first argument.  args are trimmed;
 * print with gemu_monitor_printf(). */
typedef struct GemuDeviceCmd {
    const char *name;
    const char *params;      /* synopsis, e.g. "[channel]" */
    const char *help;
    void (*fn)(GemuDevice *d, GemuMonitor *mon, const char *args);
} GemuDeviceCmd;

/* Power-on: everything to its initial state.  Hard: the reset line (RAM and
 * the like may survive).  Soft: a program-requested reset (a reset register,
 * a keyboard controller pulse).  Devices that don't distinguish ignore it. */
typedef enum {
    GEMU_RESET_POWER_ON,
    GEMU_RESET_HARD,
    GEMU_RESET_SOFT,
} GemuResetKind;

struct GemuDeviceType {
    const char *name;      /* "i8259": the data/device XML name */
    const char *desc;
    size_t      size;      /* bytes of instance state (priv), zeroed; may be 0 */
    const GemuOptionDef *options;   /* gemu/dev/option.h; NULL = none */
    const GemuDeviceCmd *commands;  /* ended by a NULL name; NULL = none */
    /* Has no state to save (a bus, a container).  Otherwise init must
     * register its state (gemu/dev/state.h) or the machine won't start. */
    bool        stateless;
    /* All hooks optional. */
    bool (*init)(GemuDevice *d);       /* false = fail (set gemu_device_error) */
    void (*reset)(GemuDevice *d, GemuResetKind kind);
    void (*reset_after_children)(GemuDevice *d, GemuResetKind kind);
    void (*destroy)(GemuDevice *d);    /* free what init made; priv is freed after */
    void (*describe)(GemuDevice *d, char *buf, size_t len);   /* monitor "info" */
    void (*pre_save)(GemuDevice *d);   /* bring the registered state up to date */
    void (*post_load)(GemuDevice *d);  /* rebuild what follows from it (mappings, pointers) */
};

#define GEMU_DEVICE_PATH_MAX 64

struct GemuDevice {
    const GemuDeviceType *type;     /* NULL only for the root */
    GemuMachine *machine;
    GemuDevice  *parent;            /* NULL only for the root */
    GemuDevice  *first_child, *last_child, *next_sibling, *prev_sibling;
    char         path[GEMU_DEVICE_PATH_MAX];   /* "isa/adlib"; "" for the root */
    const char  *name;              /* the last path component (points into path) */
    uint64_t     clock_hz;          /* 0 = the parent's (gemu_device_clock) */
    char        *opts;              /* the option string given to add, or NULL */
    GemuDeviceCore *core;           /* parsed options, state items, ... */
    void        *priv;              /* type->size zeroed bytes, or NULL */
    bool         started;           /* init has run */
};

/* ── Declared parts (stage H2) ────────────────────────────────────────────
 * A machine's XML (data/machine) lists its parts:
 *   <part name="apu" type="rp2a03-apu" [options="k=v,..."] [optional="yes"]
 *         [settings="yes"] [bus="yes"]/>
 * name is the device's path, type its type's name.  The core uses them:
 *   - options are the part's defaults: gemu_device_add() merges them under
 *     the machine's -M settings and the option string the builder gives
 *     (the builder's wins, then -M, then the XML);
 *   - settings="yes": the part's options are the machine's -M settings
 *     (gemu_machine_set_settings()), and the Machine Manager's settings page;
 *   - gemu_machine_init() checks the machine built is the one declared:
 *     every device declared, with its type; every part not optional="yes"
 *     there.  Devices under a bus="yes" part (cards from -device) aren't
 *     checked.  A machine with no <part>s isn't checked.
 * GEMU_DUMP_PARTS=1 prints each machine's tree as <part>s at init. */
enum {
    GEMU_PART_OPTIONAL = 1,
    GEMU_PART_SETTINGS = 2,
    GEMU_PART_BUS      = 4,
};
typedef struct GemuMachinePart {
    const char *machine;   /* the XML machine name */
    const char *path;
    const char *type;
    const char *options;   /* NULL = none */
    unsigned    flags;
} GemuMachinePart;

/* The parts machine declares (n of them), or NULL if none. */
const GemuMachinePart *gemu_machine_parts(const char *machine, size_t *n);

/* ── Machine ──────────────────────────────────────────────────────────────── */

GemuMachine *gemu_machine_new(const char *name);
void         gemu_machine_free(GemuMachine *m);
const char  *gemu_machine_name(const GemuMachine *m);
GemuDevice  *gemu_machine_root(GemuMachine *m);
bool         gemu_machine_init(GemuMachine *m);
bool         gemu_machine_start(GemuMachine *m);
bool         gemu_machine_started(const GemuMachine *m);
void         gemu_machine_reset(GemuMachine *m, GemuResetKind kind);
const char  *gemu_machine_error(const GemuMachine *m);   /* "" when none */
/* The machine's -M settings ("-name", "+name", "name", "name=value", comma
 * separated), for its settings="yes" parts: each goes to the first such
 * part, as it is added, whose type has an option of that name.  One that
 * none took fails gemu_machine_init() (naming the settings there are). */
bool         gemu_machine_set_settings(GemuMachine *m, const char *spec);

/* ── Devices ──────────────────────────────────────────────────────────────── */

/* Add a device of type t called `name` under parent (NULL = the root).  The
 * name is one path component: letters, digits, '_', '-' and '.'.  opts is
 * parsed against the type's options (gemu/dev/option.h); NULL for none. */
GemuDevice *gemu_device_add(GemuMachine *m, const GemuDeviceType *t,
                            const char *name, GemuDevice *parent, const char *opts);
/* The same, with the type looked up in the registry by name. */
GemuDevice *gemu_device_add_type(GemuMachine *m, const char *type_name,
                                 const char *name, GemuDevice *parent, const char *opts);

/* By full path ("isa/adlib"; "" is the root), or relative to a device:
 * "child/grandchild", ".." for the parent, "../sibling". */
GemuDevice *gemu_device_find(GemuMachine *m, const char *path);
GemuDevice *gemu_device_lookup(GemuDevice *from, const char *rel);

/* Start (init) d now instead of after its parent's init: for a device a
 * parent adds in its own init hook and needs at once - 86Box's device_add()
 * returns the new device's private data.  True if d is started; on false
 * d is gone (removed and freed) and the machine's error says why. */
bool gemu_device_start_now(GemuDevice *d);

/* Reset d and everything under it. */
void gemu_device_reset(GemuDevice *d, GemuResetKind kind);
/* Remove d and everything under it.  Not the root. */
void gemu_device_destroy(GemuDevice *d);

/* d's clock, or the nearest ancestor's that has one (0 if none). */
uint64_t gemu_device_clock(const GemuDevice *d);
void     gemu_device_set_clock(GemuDevice *d, uint64_t hz);

/* The type's describe hook, or "<type>: <desc>". */
void gemu_device_describe(GemuDevice *d, char *buf, size_t len);

/* Pre-order walk of the tree under d (d included).  Return false from cb to
 * stop; the walk then returns false. */
bool gemu_device_walk(GemuDevice *d, bool (*cb)(GemuDevice *d, void *ud), void *ud);

/* For hooks: report why init failed ("pic: no such parent" style messages
 * get the device path prefixed). */
void gemu_device_error(GemuDevice *d, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* ── Type registry ────────────────────────────────────────────────────────── */
/* Generated by configure from the <type> elements in data/device/ XML: the
 * types whose source is linked into this binary (or test), sorted by name. */

const GemuDeviceType *gemu_device_type_find(const char *name);
size_t                gemu_device_type_count(void);
const GemuDeviceType *gemu_device_type_at(size_t i);
