/* Machines' declared parts (stage H2): see gemu/dev/device.h. */
#include "dev_priv.h"
#include "gemu/dev/option.h"
#include "gemu/dev/registry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const GemuMachinePart *gemu_machine_parts(const char *machine, size_t *n) {
    *n = 0;
    if (!machine) return NULL;
    const GemuMachinePart *first = NULL;
    for (const GemuMachinePart *p = gemu_machine_part_table; p->machine; p++) {
        if (strcmp(p->machine, machine) != 0) {
            if (first) break;            /* grouped by machine */
            continue;
        }
        if (!first) first = p;
        (*n)++;
    }
    return first;
}

static const GemuMachinePart *part_at(const char *machine, const char *path) {
    size_t n;
    const GemuMachinePart *p = gemu_machine_parts(machine, &n);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(p[i].path, path)) return &p[i];
    return NULL;
}

/* ── -M settings ──────────────────────────────────────────────────────────── */

bool gemu_machine_set_settings(GemuMachine *m, const char *spec) {
    free(m->settings);
    m->settings = NULL;
    m->n_settings = 0;
    if (!spec || !*spec) return true;
    if (!(m->settings = strdup(spec))) return false;
    /* split into "name=value" tokens in place */
    for (char *p = m->settings; *p && m->n_settings < GEMU_SETTINGS_MAX;) {
        char *end = strchr(p, ',');
        if (end) *end = 0;
        if (*p) {
            GemuSetting *st = &m->setting[m->n_settings++];
            st->name = p;
            st->value = NULL;
            st->taken = false;
            char *nm = p;
            if (*p == '-' || *p == '+') { st->value = *p == '-' ? "off" : "on"; st->name = nm = p + 1; }
            char *eq = strchr(nm, '=');
            if (eq) { *eq = 0; st->value = eq + 1; }
        }
        if (!end) break;
        p = end + 1;
    }
    return true;
}

static bool type_has(const GemuDeviceType *t, const char *name) {
    for (const GemuOptionDef *o = t->options; o && o->name; o++)
        if (!strcmp(o->name, name)) return true;
    return false;
}

/* key of "key=value" or "key" in tok (length len), into k */
static void key_of(const char *tok, size_t len, char *k, size_t klen) {
    size_t n = strcspn(tok, "=");
    if (n > len) n = len;
    if (n >= klen) n = klen - 1;
    memcpy(k, tok, n);
    k[n] = 0;
}

/* Whether "key" (or "key=...") is among the comma-separated items of s. */
static bool has_key(const char *s, const char *key) {
    for (const char *p = s; p && *p;) {
        size_t len = strcspn(p, ",");
        char k[64];
        key_of(p, len, k, sizeof k);
        if (!strcmp(k, key)) return true;
        p += len;
        if (*p == ',') p++;
    }
    return false;
}

static void append(char *buf, size_t cap, const char *item, size_t len) {
    size_t at = strlen(buf);
    if (at + len + 2 >= cap) return;
    if (at) buf[at++] = ',';
    memcpy(buf + at, item, len);
    buf[at + len] = 0;
}

/* The option string a device at path gets: what the builder gave, then
 * the -M settings for it (settings parts), then the XML's defaults, each
 * only for keys not given already.  NULL = the builder's own (no part, or
 * nothing to add); else a string to free. */
char *gemu_parts_options(GemuMachine *m, const char *path, const GemuDeviceType *t,
                         const char *given) {
    const GemuMachinePart *part = part_at(m->name, path);
    if (!part) return NULL;
    char buf[1024] = "";
    if (given) snprintf(buf, sizeof buf, "%s", given);
    if (part->flags & GEMU_PART_SETTINGS)
        for (unsigned i = 0; i < m->n_settings; i++) {
            GemuSetting *st = &m->setting[i];
            if (st->taken || !type_has(t, st->name)) continue;
            st->taken = true;
            if (has_key(buf, st->name)) continue;     /* the builder's own wins */
            char item[256];
            int n = snprintf(item, sizeof item, "%s%s%s", st->name, st->value ? "=" : "",
                             st->value ? st->value : "");
            append(buf, sizeof buf, item, (size_t)n);
        }
    for (const char *p = part->options; p && *p;) {
        size_t len = strcspn(p, ",");
        char k[64];
        key_of(p, len, k, sizeof k);
        if (len && !has_key(buf, k)) append(buf, sizeof buf, p, len);
        p += len;
        if (*p == ',') p++;
    }
    if (!buf[0] && !given) return NULL;
    return strdup(buf);
}

/* ── The check at init ────────────────────────────────────────────────────── */

typedef struct { GemuMachine *m; bool ok; } CheckCtx;

static bool under_bus(const char *machine, const char *path) {
    size_t n;
    const GemuMachinePart *p = gemu_machine_parts(machine, &n);
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(p[i].path);
        if ((p[i].flags & GEMU_PART_BUS) && !strncmp(path, p[i].path, l) && path[l] == '/')
            return true;
    }
    return false;
}

static bool check_device(GemuDevice *d, void *ud) {
    CheckCtx *c = ud;
    if (!d->type || !c->ok || under_bus(c->m->name, d->path)) return true;
    const GemuMachinePart *part = part_at(c->m->name, d->path);
    if (!part) {
        gemu_machine_set_error(c->m, "%s (%s) isn't one of %s's parts (data/machine XML)",
                               d->path, d->type->name, c->m->name);
        c->ok = false;
    } else if (strcmp(part->type, d->type->name) != 0) {
        gemu_machine_set_error(c->m, "%s is a %s, but %s's XML says %s", d->path,
                               d->type->name, c->m->name, part->type);
        c->ok = false;
    }
    return true;
}

typedef struct { char *buf; size_t cap; bool any; } ListCtx;

static bool list_settings(GemuDevice *d, void *ud) {
    ListCtx *l = ud;
    if (!d->type) return true;
    const GemuMachinePart *part = part_at(d->machine->name, d->path);
    if (!part || !(part->flags & GEMU_PART_SETTINGS)) return true;
    for (const GemuOptionDef *o = d->type->options; o && o->name; o++) {
        size_t at = strlen(l->buf);
        snprintf(l->buf + at, l->cap - at, "%s %s", l->any ? "" : "this machine has:", o->name);
        l->any = true;
    }
    return true;
}

bool gemu_parts_check(GemuMachine *m) {
    for (unsigned i = 0; i < m->n_settings; i++) {
        if (m->setting[i].taken) continue;
        char list[512] = "";
        ListCtx l = { list, sizeof list, false };
        gemu_device_walk(&m->root, list_settings, &l);
        gemu_machine_set_error(m, "unknown -M setting '%s'; %s", m->setting[i].name,
                               l.any ? list : "this machine has no settings");
        return false;
    }
    size_t n;
    const GemuMachinePart *p = gemu_machine_parts(m->name, &n);
    if (!p) return true;
    CheckCtx c = { m, true };
    gemu_device_walk(&m->root, check_device, &c);
    if (!c.ok) return false;
    for (size_t i = 0; i < n; i++) {
        if (p[i].flags & GEMU_PART_OPTIONAL) continue;
        if (!gemu_device_find(m, p[i].path)) {
            gemu_machine_set_error(m, "%s's XML has a %s, %s, that wasn't added", m->name,
                                   p[i].type, p[i].path);
            return false;
        }
    }
    return true;
}
