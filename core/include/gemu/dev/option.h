/*
 * Device options: one schema type for -device name,key=val, the Machine
 * Manager's settings pages and the ported devices' configuration.
 * (.work/modular-devices, 2.7)
 *
 * A type lists its options (GemuDeviceType.options, ended by an entry with
 * a NULL name).  gemu_device_add() parses the option string against it:
 * "key=val,key=val"; ",," is a literal comma inside a value; a bare "key"
 * sets a bool option.  Options not given take their default.  Unknown keys,
 * bad values, numbers out of range and unknown choices make the add fail
 * with a message in gemu_machine_error().
 *
 * Values: int - decimal, 0x hex, 0 octal, optionally negative; bool -
 * on/off, yes/no, y/n, true/false, 1/0; size - an int with an optional K, M or G
 * (powers of 1024); choice - one of the listed words; string and file -
 * any text (file is a path, for the front end's benefit).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GemuDevice GemuDevice;

typedef enum {
    GEMU_OPT_INT,
    GEMU_OPT_BOOL,
    GEMU_OPT_CHOICE,
    GEMU_OPT_STRING,
    GEMU_OPT_FILE,
    GEMU_OPT_SIZE,
} GemuOptKind;

typedef struct GemuOptionDef {
    const char         *name;
    const char         *desc;
    GemuOptKind         kind;
    const char         *def;        /* the default, as text; NULL = 0 / off / "" / first choice */
    int64_t             min, max;   /* int and size: inclusive; both 0 = no limit */
    const char *const  *choices;    /* choice: NULL-terminated */
} GemuOptionDef;

/* The device's value of an option (its type must have it, of that kind:
 * asking for one it doesn't have is a bug, and aborts). */
int64_t     gemu_opt_int(const GemuDevice *d, const char *name);
bool        gemu_opt_bool(const GemuDevice *d, const char *name);
uint64_t    gemu_opt_size(const GemuDevice *d, const char *name);
const char *gemu_opt_str(const GemuDevice *d, const char *name);   /* string, file, choice */
int         gemu_opt_choice(const GemuDevice *d, const char *name); /* index into choices */
/* Whether the option string gave it (rather than the default). */
bool        gemu_opt_given(const GemuDevice *d, const char *name);

/* A machine's settings (-M machine,SETTINGS): comma-separated "-name"
 * (off), "+name" (on), "name" or "name=value", each to whichever of the n
 * types has an option of that name; out[i] gets the option string for
 * types[i] (for gemu_device_add(), which checks the values).  False, with
 * the reason in err (listing the settings there are), on a name none has. */
typedef struct GemuDeviceType GemuDeviceType;
#define GEMU_OPTS_ROUTE_LEN 256
bool gemu_opts_route(const char *spec, const GemuDeviceType *const *types, unsigned n,
                     char (*out)[GEMU_OPTS_ROUTE_LEN], char *err, size_t err_len);

/* A size: a number (decimal, 0x hex or 0 octal) and an optional B, K, M or G
 * suffix; a plain number counts in units of 1 << default_shift bytes (0:
 * bytes, 10: KiB, 20: MiB).  False for anything else or on overflow. */
bool gemu_parse_size(const char *s, unsigned default_shift, uint64_t *v);

/* A yes or no: on, yes, y, true or 1; off, no, n, false or 0 (case
 * ignored).  False for anything else. */
bool gemu_parse_bool(const char *s, bool *v);

/* The next item of an option string, "key=val,key,key=val" with ",," a
 * comma inside it, split in place: the key, with *val after its first '='
 * (NULL without one) and *p moved past the item; NULL at the end. */
char *gemu_opt_next(char **p, char **val);

/* A -device argument, "type,key=val,...": the type name and the rest.
 * Returns false if there's no type name. */
bool gemu_device_spec_split(const char *spec, char *type, unsigned type_len, const char **opts);
