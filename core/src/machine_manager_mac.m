/*
 * Machine Manager (see gemu/machine_manager.h), native macOS.
 *
 * The same program as machine_manager_gtk.c, made of Mac parts: the machines
 * in a sidebar, the selected one's details and live preview beside it, New,
 * Settings, Delete and Start in the toolbar and the menu bar, and everything
 * that edits something in a sheet.
 *
 * It reads and writes the files the GTK one does (<config>/machines/<id>.ini
 * and manager.ini, in GLib's key file format), and what the two know about
 * the machine types is shared: machine_manager_tables.h.
 *
 * Start runs the command line as a child gemu process.  The manager stays
 * open, passes the machine's stderr through to its own, and shows it in an
 * alert if the machine stops with an error.
 *
 * GEMU is a plain executable, not a .app: the menus, the icon and being a
 * foreground application are all set up here.  Runs on macOS 11 and later.
 */
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#include "gemu/machine_manager.h"
#include "machine_manager_tables.h"
#include "gemu_menubar_mac.h"
#include "gemu/gemu.h"
#include "gemu/util.h"
#include "gemu/sha256.h"
#include "gemu/screendump.h"
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static NSString *str(const char *s) { return s ? @(s) ?: @"" : @""; }

/* nil for "", which is how a machine says "the type's default" */
static NSString *or_nil(NSString *s) { return s.length ? [s copy] : nil; }

static NSString *trimmed(NSString *s) {
    return [s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

/* "a, b, c" -> its items */
static NSArray<NSString *> *list_items(const char *list) {
    NSMutableArray *a = [NSMutableArray array];
    for (NSString *part in [str(list) componentsSeparatedByString:@","])
        if (trimmed(part).length) [a addObject:trimmed(part)];
    return a;
}

/* devices.inc descriptions end in " [status]"; the lists don't need it */
static NSString *strip_status(const char *desc) {
    NSString *s = str(desc);
    NSRange b = [s rangeOfString:@" [" options:NSBackwardsSearch];
    return [s hasSuffix:@"]"] && b.location != NSNotFound && b.location > 0
        ? [s substringToIndex:b.location] : s;
}

static NSString *device_desc(NSString *name) {
    const GemuDevDesc3 *d = find_device(name.UTF8String);
    return d ? strip_status(d->desc) : name;
}

static bool is_category(const char *device, const char *category) {
    return strcmp(device_category(device), category) == 0;
}

/* ── Sizes ───────────────────────────────────────────────────────────────── */

/* For -m: the biggest unit that is exact. */
static NSString *size_arg(uint64_t b) {
    if (b >= (1ull << 30) && !(b & ((1ull << 30) - 1))) return [NSString stringWithFormat:@"%lluG", b >> 30];
    if (b >= (1ull << 20) && !(b & ((1ull << 20) - 1))) return [NSString stringWithFormat:@"%lluM", b >> 20];
    return [NSString stringWithFormat:@"%lluK", b >> 10];
}

static NSString *size_human(uint64_t b) {
    if (b >= (1ull << 30) && !(b & ((1ull << 30) - 1))) return [NSString stringWithFormat:@"%llu GB", b >> 30];
    if (b >= (1ull << 20) && !(b & ((1ull << 20) - 1))) return [NSString stringWithFormat:@"%llu MB", b >> 20];
    if (b >= (1ull << 30)) return [NSString stringWithFormat:@"%.1f GB", (double)b / (1ull << 30)];
    if (b >= (1ull << 20)) return [NSString stringWithFormat:@"%.1f MB", (double)b / (1ull << 20)];
    if (b >= (1ull << 10)) return [NSString stringWithFormat:@"%llu KB", b >> 10];
    return [NSString stringWithFormat:@"%llu bytes", b];
}

/* ── Key files ───────────────────────────────────────────────────────────── *
 * GLib's GKeyFile format, as far as the manager's files use it: [group]s of
 * key=value, with \s \t \n \r \\ escapes and ';'-terminated lists.  The lines
 * are kept as they are, so saving one key leaves the rest of a file alone. */

static NSString *ini_escape(NSString *v, BOOL in_list) {
    NSMutableString *o = [NSMutableString string];
    BOOL leading = YES;
    for (NSUInteger i = 0; i < v.length; i++) {
        unichar c = [v characterAtIndex:i];
        NSString *as = nil;
        if      (c == ' ' && leading)  as = @"\\s";
        else if (c == '\t' && leading) as = @"\\t";
        else if (c == '\n')            as = @"\\n";
        else if (c == '\r')            as = @"\\r";
        else if (c == '\\')            as = @"\\\\";
        else if (c == ';' && in_list)  as = @"\\;";
        [o appendString:as ?: [NSString stringWithCharacters:&c length:1]];
        if (c != ' ' && c != '\t') leading = NO;
    }
    return o;
}

/* The value's items: one, or with in_list as many as the ';'s end. */
static NSArray<NSString *> *ini_unescape(NSString *v, BOOL in_list) {
    NSMutableArray *items = [NSMutableArray array];
    NSMutableString *o = [NSMutableString string];
    for (NSUInteger i = 0; i < v.length; i++) {
        unichar c = [v characterAtIndex:i];
        if (c == ';' && in_list) {
            [items addObject:o];
            o = [NSMutableString string];
            continue;
        }
        if (c == '\\' && i + 1 < v.length) {
            c = [v characterAtIndex:++i];
            if      (c == 's') c = ' ';
            else if (c == 't') c = '\t';
            else if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
        }
        [o appendString:[NSString stringWithCharacters:&c length:1]];
    }
    if (!in_list || o.length) [items addObject:o];
    return items;
}

@interface GemuIni : NSObject
@property NSMutableArray<NSString *> *lines;
@end

@implementation GemuIni

- (instancetype)init {
    if ((self = [super init])) _lines = [NSMutableArray array];
    return self;
}

/* nil if there is no such file (or it isn't text) */
+ (instancetype)load:(NSString *)path {
    NSString *text = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:NULL];
    if (!text) return nil;
    GemuIni *ini = [GemuIni new];
    [text enumerateLinesUsingBlock:^(NSString *line, BOOL *stop) { (void)stop; [ini.lines addObject:line]; }];
    return ini;
}

- (BOOL)save:(NSString *)path error:(NSError **)e {
    NSString *dir = path.stringByDeletingLastPathComponent;
    if (![NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES
                                                  attributes:nil error:e])
        return NO;
    NSString *text = [[_lines componentsJoinedByString:@"\n"] stringByAppendingString:@"\n"];
    return [text writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:e];
}

/* The line key is on, or NSNotFound; *end = where the group's next line goes
 * (NSNotFound: no such group). */
- (NSUInteger)find:(NSString *)key in:(NSString *)group end:(NSUInteger *)end {
    NSUInteger at = NSNotFound;
    BOOL inside = NO;
    *end = NSNotFound;
    for (NSUInteger i = 0; i < _lines.count; i++) {
        NSString *l = trimmed(_lines[i]);
        if ([l hasPrefix:@"["]) {
            inside = [l isEqualToString:[NSString stringWithFormat:@"[%@]", group]];
            if (inside) *end = i + 1;
        } else if (inside && l.length) {
            *end = i + 1;
            NSRange eq = [l rangeOfString:@"="];
            if (![l hasPrefix:@"#"] && eq.location != NSNotFound &&
                [trimmed([l substringToIndex:eq.location]) isEqualToString:key])
                at = i;                             /* the last one counts */
        }
    }
    return at;
}

- (NSString *)raw:(NSString *)key in:(NSString *)group {
    NSUInteger end, at = [self find:key in:group end:&end];
    if (at == NSNotFound) return nil;
    NSString *l = _lines[at];
    NSString *v = [l substringFromIndex:[l rangeOfString:@"="].location + 1];
    NSUInteger n = 0;
    while (n < v.length && ([v characterAtIndex:n] == ' ' || [v characterAtIndex:n] == '\t')) n++;
    return [v substringFromIndex:n];
}

- (NSString *)get:(NSString *)key in:(NSString *)group {
    NSString *v = [self raw:key in:group];
    return v ? or_nil(ini_unescape(v, NO)[0]) : nil;
}

- (NSMutableArray<NSString *> *)list:(NSString *)key in:(NSString *)group {
    NSMutableArray *a = [NSMutableArray array];
    for (NSString *item in ini_unescape([self raw:key in:group] ?: @"", YES))
        if (item.length) [a addObject:[item copy]];
    return a;
}

- (void)setRaw:(NSString *)v for:(NSString *)key in:(NSString *)group {
    NSString *line = [NSString stringWithFormat:@"%@=%@", key, v];
    NSUInteger end, at = [self find:key in:group end:&end];
    if (at != NSNotFound) { _lines[at] = line; return; }
    if (end == NSNotFound) {
        if (_lines.count) [_lines addObject:@""];
        [_lines addObject:[NSString stringWithFormat:@"[%@]", group]];
        end = _lines.count;
    }
    [_lines insertObject:line atIndex:end];
}

/* nil and "" aren't written: they are the default */
- (void)set:(NSString *)v for:(NSString *)key in:(NSString *)group {
    if (v.length) [self setRaw:ini_escape(v, NO) for:key in:group];
}

- (void)setList:(NSArray<NSString *> *)items for:(NSString *)key in:(NSString *)group {
    if (!items.count) return;
    NSMutableString *v = [NSMutableString string];
    for (NSString *item in items) [v appendFormat:@"%@;", ini_escape(item, YES)];
    [self setRaw:v for:key in:group];
}
@end

static NSString *config_file(NSString *rel) {
    char path[1024];
    gemu_config_path(path, sizeof path, rel.UTF8String);
    return str(path);
}

static NSString *manager_get(NSString *key) {
    return [[GemuIni load:config_file(@"manager.ini")] get:key in:@"manager"];
}

static void manager_set(NSString *key, NSString *value) {
    NSString *path = config_file(@"manager.ini");
    GemuIni *ini = [GemuIni load:path] ?: [GemuIni new];
    [ini setRaw:ini_escape(value, NO) for:key in:@"manager"];
    [ini save:path error:NULL];
}

/* ── Machines ────────────────────────────────────────────────────────────── */

/* One of the user's machines.  Strings nil = the machine type's default. */
@interface GemuVm : NSObject
@property (copy) NSString *ident;                      /* <config>/machines/<ident>.ini */
@property (copy) NSString *name;
@property int type;                                    /* types[] index */
@property (copy) NSString *romDir;                     /* -rom DIR */
@property (copy) NSString *ram, *cpu, *accel, *sound;  /* -m, -cpu, -accel, -soundhw */
@property int cpuCount;                                /* not emulated yet: kept, not passed */
@property NSMutableDictionary<NSString *, NSString *> *media;      /* slot key -> image path */
@property NSMutableDictionary<NSString *, NSString *> *features;   /* -M setting -> value */
@property NSMutableArray<NSString *> *devices;         /* everything attached, the defaults included */
@property BOOL nicOff;                                 /* adapter 1: -nic none */
@property (copy) NSString *nicAttach, *nicIfname, *nicModel, *nicMac;
@property NSMutableArray<NSString *> *forwards;        /* hostfwd rules */
@property (copy) NSString *display, *extra;

@property pid_t pid;                                   /* 0 = not running */
@property NSImage *shot;                               /* its screen, from the preview pipe */
@end

@implementation GemuVm

- (instancetype)initWithIdent:(NSString *)ident name:(NSString *)name type:(int)type {
    if ((self = [super init])) {
        _ident = [ident copy];
        _name = [name copy];
        _type = type;
        _media = [NSMutableDictionary dictionary];
        _features = [NSMutableDictionary dictionary];
        _devices = [NSMutableArray array];
        _forwards = [NSMutableArray array];
    }
    return self;
}

- (const MachineType *)t { return &types[_type]; }
- (BOOL)running { return _pid != 0; }
- (BOOL)tap { return [_nicAttach isEqualToString:@"tap"]; }
- (NSString *)path {
    return config_file([NSString stringWithFormat:@"machines/%@.ini", _ident]);
}

/* Everything the Settings sheet can change: it edits a copy. */
- (void)takeSettings:(GemuVm *)o {
    self.name = o.name;
    self.romDir = o.romDir;
    self.ram = o.ram;
    self.cpu = o.cpu;
    self.accel = o.accel;
    self.sound = o.sound;
    self.cpuCount = o.cpuCount;
    self.media = [o.media mutableCopy];
    self.features = [o.features mutableCopy];
    self.devices = [o.devices mutableCopy];
    self.nicOff = o.nicOff;
    self.nicAttach = o.nicAttach;
    self.nicIfname = o.nicIfname;
    self.nicModel = o.nicModel;
    self.nicMac = o.nicMac;
    self.forwards = [o.forwards mutableCopy];
    self.display = o.display;
    self.extra = o.extra;
}

- (GemuVm *)editCopy {
    GemuVm *c = [[GemuVm alloc] initWithIdent:_ident name:_name type:_type];
    [c takeSettings:self];
    return c;
}

- (void)save {
    const MachineType *t = self.t;
    GemuIni *f = [GemuIni new];
    [f set:_name for:@"name" in:@"machine"];
    [f set:str(t->name) for:@"type" in:@"machine"];
    [f set:_romDir for:@"rom_dir" in:@"machine"];
    [f set:_ram for:@"ram" in:@"machine"];
    [f set:_cpu for:@"cpu" in:@"machine"];
    if (_cpuCount > 1) [f set:@(_cpuCount).stringValue for:@"cpus" in:@"machine"];
    [f set:_accel for:@"accel" in:@"machine"];
    [f set:_sound for:@"sound" in:@"machine"];
    [f set:_display for:@"display" in:@"machine"];
    [f set:_extra for:@"extra" in:@"machine"];
    [f setList:_devices for:@"devices" in:@"machine"];
    [f set:@"true" for:@"devices_include_defaults" in:@"machine"];
    /* the defaults this list was made from: one the type gains later is added on load */
    [f setRaw:ini_escape(str(t->devices), NO) for:@"known_defaults" in:@"machine"];
    for (NSString *k in [_media.allKeys sortedArrayUsingSelector:@selector(compare:)])
        [f set:_media[k] for:k in:@"media"];
    for (NSString *k in [_features.allKeys sortedArrayUsingSelector:@selector(compare:)])
        [f set:_features[k] for:k in:@"features"];
    if (_nicOff) [f set:@"false" for:@"enabled" in:@"network"];
    [f set:_nicAttach for:@"attach" in:@"network"];
    [f set:_nicIfname for:@"ifname" in:@"network"];
    [f set:_nicModel for:@"model" in:@"network"];
    [f set:_nicMac for:@"mac" in:@"network"];
    [f setList:_forwards for:@"forward" in:@"network"];
    NSError *e = nil;
    if (![f save:self.path error:&e])
        fprintf(stderr, "gemu: cannot save %s: %s\n", self.path.UTF8String, e.localizedDescription.UTF8String);
}

+ (GemuVm *)load:(NSString *)path {
    GemuIni *f = [GemuIni load:path];
    if (!f) return nil;
    NSString *ident = path.lastPathComponent.stringByDeletingPathExtension;
    NSString *type = [f get:@"type" in:@"machine"];
    int ti = type ? find_type(type.UTF8String) : -1;
    if (ti < 0) {
        fprintf(stderr, "gemu: %s: unknown machine type '%s', skipped\n", path.UTF8String,
                type ? type.UTF8String : "");
        return nil;
    }
    const MachineType *t = &types[ti];
    GemuVm *vm = [[GemuVm alloc] initWithIdent:ident name:[f get:@"name" in:@"machine"] ?: ident type:ti];
    vm.romDir   = [f get:@"rom_dir" in:@"machine"];
    vm.ram      = [f get:@"ram" in:@"machine"];
    vm.cpu      = [f get:@"cpu" in:@"machine"];
    vm.cpuCount = [f get:@"cpus" in:@"machine"].intValue;
    vm.accel    = [f get:@"accel" in:@"machine"];
    vm.sound    = [f get:@"sound" in:@"machine"];
    vm.display  = [f get:@"display" in:@"machine"];
    vm.extra    = [f get:@"extra" in:@"machine"];
    vm.devices  = [f list:@"devices" in:@"machine"];
    NSArray *defs = list_items(t->devices);
    if (![[f get:@"devices_include_defaults" in:@"machine"] isEqualToString:@"true"]) {
        /* saved before the list held the defaults: they were attached anyway */
        [vm.devices insertObjects:defs atIndexes:[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(0, defs.count)]];
    } else {
        /* defaults the type has gained since */
        NSString *known = [f get:@"known_defaults" in:@"machine"];
        NSUInteger at = 0;
        for (NSString *d in defs) {
            if (!(known && list_has(known.UTF8String, d.UTF8String)) && ![vm.devices containsObject:d])
                [vm.devices insertObject:d atIndex:MIN(at, vm.devices.count)];
            at++;
        }
    }
    Slot slots[MAX_SLOTS];
    int n = type_slots(t, slots);
    for (int i = 0; i < n; i++)
        vm.media[str(slots[i].info->key)] = [f get:str(slots[i].info->key) in:@"media"];
    const GemuOptionDef *sets[MAX_SETTINGS];
    n = machine_settings(t->name, sets);
    for (int i = 0; i < n; i++)
        vm.features[str(sets[i]->name)] = [f get:str(sets[i]->name) in:@"features"];
    vm.nicOff    = [[f get:@"enabled" in:@"network"] isEqualToString:@"false"];
    vm.nicAttach = [f get:@"attach" in:@"network"];
    vm.nicIfname = [f get:@"ifname" in:@"network"];
    vm.nicModel  = [f get:@"model" in:@"network"];
    vm.nicMac    = [f get:@"mac" in:@"network"];
    vm.forwards  = [f list:@"forward" in:@"network"];
    return vm;
}
@end

static NSMutableArray<GemuVm *> *load_vms(void) {
    NSMutableArray *vms = [NSMutableArray array];
    NSString *dir = config_file(@"machines");
    for (NSString *f in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:NULL]) {
        if (![f hasSuffix:@".ini"]) continue;
        GemuVm *vm = [GemuVm load:[dir stringByAppendingPathComponent:f]];
        if (vm) [vms addObject:vm];
    }
    return vms;
}

/* A file name for a new machine: its type, then -2, -3... */
static NSString *new_ident(NSArray<GemuVm *> *vms, const MachineType *t) {
    for (int n = 1; ; n++) {
        NSString *ident = n == 1 ? str(t->name) : [NSString stringWithFormat:@"%s-%d", t->name, n];
        GemuVm *probe = [[GemuVm alloc] initWithIdent:ident name:ident type:0];
        if (![[vms valueForKey:@"ident"] containsObject:ident] &&
            ![NSFileManager.defaultManager fileExistsAtPath:probe.path])
            return ident;
    }
}

/* A type's description without its "(1977) (NTSC)" tail, for a default
 * name - the details show the whole description anyway. */
static NSString *short_name(const char *desc) {
    NSString *s = trimmed(str(desc));
    while ([s hasSuffix:@")"]) {
        NSUInteger open = [s rangeOfString:@"(" options:NSBackwardsSearch].location;
        if (open == NSNotFound || open == 0) break;
        s = trimmed([s substringToIndex:open]);
    }
    return s.length ? s : str(desc);
}

/* "Name", or "Name (2)" if the user already has one called that */
static NSString *unique_name(NSArray<GemuVm *> *vms, NSString *base) {
    for (int n = 1; ; n++) {
        NSString *name = n == 1 ? base : [NSString stringWithFormat:@"%@ (%d)", base, n];
        if (![[vms valueForKey:@"name"] containsObject:name]) return name;
    }
}

static NSString *type_subtitle(const MachineType *t) {
    const FamilyInfo *fi = family_info(t->family);
    NSMutableString *s = [NSMutableString stringWithFormat:@"%s  ·  %s", t->name, fi ? fi->label : t->family];
    if (t->status[0]) [s appendFormat:@"  ·  %s", t->status];
    if (t->alias[0]) [s appendFormat:@"  ·  variant of %s", t->alias];
    return s;
}

static NSString *sound_label(NSString *ids) {
    NSMutableArray *names = [NSMutableArray array];       /* "ay8910,msm6295": several chips */
    for (NSString *one in [ids componentsSeparatedByString:@","]) {
        NSString *label = one;
        for (int i = 0; i < N_SOUNDHW; i++)
            if (strcmp(soundhws[i].name, one.UTF8String) == 0) label = strip_status(soundhws[i].desc);
        [names addObject:label];
    }
    return [names componentsJoinedByString:@" + "];
}

/* The JIT makes x86-64 code: elsewhere everything is interpreted. */
static bool type_has_jit(const MachineType *t) {
#ifdef __x86_64__
    const FamilyInfo *fi = family_info(t->family);
    return fi && fi->jit;
#else
    (void)t;
    return false;
#endif
}

/* ── ROMs ────────────────────────────────────────────────────────────────── *
 * Machines find their ROMs by SHA-256 in the folder given as -rom DIR
 * (romdb_load_dir); the manager hashes the same files to show which of the
 * machine's known ROMs a folder has, and to find a folder by itself. */

/* SHA-256 of path, cached by its date and size; nil if it isn't a ROM-sized file. */
static NSString *file_hash(NSString *path) {
    static NSMutableDictionary<NSString *, NSArray *> *cache;    /* path -> date, size, hash */
    if (!cache) cache = [NSMutableDictionary dictionary];
    struct stat st;
    if (stat(path.fileSystemRepresentation, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (off_t)ROM_MAX_SIZE)
        return nil;
    NSArray *c = cache[path];
    if (c && [c[0] longLongValue] == st.st_mtime && [c[1] longLongValue] == st.st_size) return c[2];
    uint8_t digest[GEMU_SHA256_DIGEST_LEN];
    char hex[65];
    if (!gemu_sha256_file(path.fileSystemRepresentation, digest)) return nil;
    gemu_sha256_hex(digest, hex);
    cache[path] = @[ @(st.st_mtime), @(st.st_size), str(hex) ];
    return cache[path][2];
}

/* For each of the type's known ROMs, the name of the file in dir that is it
 * ("" = not there). */
static NSArray<NSString *> *scan_rom_dir(NSString *dir, const MachineType *t) {
    int idx[MAX_MACHINE_ROMS];
    int n = type_roms(t, idx, MAX_MACHINE_ROMS);
    NSMutableArray *found = [NSMutableArray array];
    for (int i = 0; i < n; i++) [found addObject:@""];
    NSArray *files = dir && n ? [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:NULL] : nil;
    for (NSString *name in [files sortedArrayUsingSelector:@selector(compare:)]) {
        if ([name hasPrefix:@"."]) continue;
        NSString *hash = file_hash([dir stringByAppendingPathComponent:name]);
        for (int i = 0; hash && i < n; i++)
            if (![found[i] length] && strcmp(roms[idx[i]].sha256, hash.UTF8String) == 0) found[i] = name;
    }
    return found;
}

static int count_found(NSArray<NSString *> *found) {
    int n = 0;
    for (NSString *f in found) n += f.length > 0;
    return n;
}

/* This executable, so a machine runs the same build as the manager. */
static NSString *self_exe(void) {
    char buf[4096];
    uint32_t size = sizeof buf;
    return _NSGetExecutablePath(buf, &size) == 0 ? str(buf) : NSProcessInfo.processInfo.arguments[0];
}

/* Where a type's ROMs probably are: <root>/<type>, <root>/<alias> and <root>
 * itself for each ROM root - the last one picked, ./roms, and roms next to
 * the executable.  nil if none of them has any. */
static NSString *find_rom_dir(const MachineType *t) {
    if (!has_known_roms(t)) return nil;
    NSString *bin = self_exe().stringByDeletingLastPathComponent;
    NSMutableArray *roots = [NSMutableArray array];
    NSString *last = manager_get(@"rom_root");
    if (last) [roots addObject:last];
    [roots addObject:[NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:@"roms"]];
    [roots addObject:[bin stringByAppendingPathComponent:@"../roms"]];
    [roots addObject:[bin stringByAppendingPathComponent:@"roms"]];
    for (NSString *root in roots) {
        NSMutableArray *dirs = [NSMutableArray arrayWithObject:[root stringByAppendingPathComponent:str(t->name)]];
        if (t->alias[0]) [dirs addObject:[root stringByAppendingPathComponent:str(t->alias)]];
        [dirs addObject:root];
        for (NSString *dir in dirs)
            if (count_found(scan_rom_dir(dir, t))) return dir.stringByStandardizingPath;
    }
    return nil;
}

/* ── Command line ────────────────────────────────────────────────────────── */

static const char *manager_prog;                        /* argv[0], for the preview */

/* Splits text as a shell would: spaces, quotes, backslashes.  nil and a
 * reason if a quote isn't closed. */
static NSArray<NSString *> *shell_split(NSString *text, NSString **err) {
    NSMutableArray *args = [NSMutableArray array];
    NSMutableString *word = nil;
    unichar quote = 0;
    for (NSUInteger i = 0; i < text.length; i++) {
        unichar c = [text characterAtIndex:i];
        BOOL space = c == ' ' || c == '\t' || c == '\n';
        if (!quote && space) {
            if (word) [args addObject:word];
            word = nil;
            continue;
        }
        if (!quote && !word && c == '#') break;                     /* a comment */
        if (!word) word = [NSMutableString string];
        if (quote ? c == quote : c == '\'' || c == '"') { quote = quote ? 0 : c; continue; }
        if (c == '\\' && quote != '\'') {
            if (i + 1 == text.length) { *err = @"nothing follows the last \\."; return nil; }
            unichar next = [text characterAtIndex:i + 1];
            /* between double quotes a \ is itself unless it's before one of these */
            if (!quote || (next < 128 && strchr("$`\"\\\n", next))) { c = next; i++; }
        }
        [word appendString:[NSString stringWithCharacters:&c length:1]];
    }
    if (quote) { *err = [NSString stringWithFormat:@"a %C isn't closed.", quote]; return nil; }
    if (word) [args addObject:word];
    return args;
}

/* Quoting only what needs it, so the common case reads naturally. */
static NSString *shell_join(NSArray<NSString *> *args) {
    NSCharacterSet *special = [NSCharacterSet characterSetWithCharactersInString:@" \t\n'\"\\$`*?[]{}()<>|&;#~!"];
    NSMutableArray *out = [NSMutableArray array];
    for (NSString *a in args) {
        if (a.length && [a rangeOfCharacterFromSet:special].location == NSNotFound) [out addObject:a];
        else [out addObject:[NSString stringWithFormat:@"'%@'",
                             [a stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"]]];
    }
    return [out componentsJoinedByString:@" "];
}

/* The -M argument: the type plus the settings changed from their defaults. */
static NSString *machine_arg(GemuVm *vm) {
    NSMutableString *s = [str(vm.t->name) mutableCopy];
    const GemuOptionDef *sets[MAX_SETTINGS];
    int n = machine_settings(vm.t->name, sets);
    for (int i = 0; i < n; i++) {
        NSString *v = vm.features[str(sets[i]->name)];
        if (!v.length || [v isEqualToString:str(setting_default(sets[i]))]) continue;
        if (sets[i]->kind == GEMU_OPT_BOOL && [v isEqualToString:@"off"]) [s appendFormat:@",-%s", sets[i]->name];
        else [s appendFormat:@",%s=%@", sets[i]->name, v];
    }
    return s;
}

/* The -nic argument for adapter 1, nil if the default (NAT, nothing set) does. */
static NSString *nic_arg(GemuVm *vm) {
    if (vm.nicOff) return @"none";
    if (!vm.tap && !vm.nicModel && !vm.nicMac && !vm.forwards.count) return nil;
    NSMutableString *s = [vm.tap ? @"tap" : @"user" mutableCopy];
    if (vm.tap && vm.nicIfname) [s appendFormat:@",ifname=%@", vm.nicIfname];
    if (vm.nicModel) [s appendFormat:@",model=%@", vm.nicModel];
    if (vm.nicMac) [s appendFormat:@",mac=%@", vm.nicMac];
    if (!vm.tap)
        for (NSString *rule in vm.forwards) [s appendFormat:@",hostfwd=%@", rule];
    return s;
}

/* vm's command line; nil (with a reason in *err) if it can't be run as it stands. */
static NSArray<NSString *> *build_argv(GemuVm *vm, NSString **err) {
    const MachineType *t = vm.t;
    NSMutableArray *a = [NSMutableArray arrayWithObjects:str(manager_prog), @"-M", machine_arg(vm), nil];
    if (vm.romDir && has_known_roms(t)) [a addObjectsFromArray:@[ @"-rom", vm.romDir ]];
    if (vm.ram && type_ram_settable(t)) [a addObjectsFromArray:@[ @"-m", vm.ram ]];
    if (vm.cpu) [a addObjectsFromArray:@[ @"-cpu", vm.cpu ]];
    if (vm.accel) [a addObjectsFromArray:@[ @"-accel", vm.accel ]];
    if (vm.sound && type_has_audio(t)) [a addObjectsFromArray:@[ @"-soundhw", vm.sound ]];

    Slot slots[MAX_SLOTS];
    int n = type_slots(t, slots);
    for (int i = 0; i < n; i++) {
        NSString *path = vm.media[str(slots[i].info->key)], *need = str(slots[i].need);
        if (!path) continue;
        if (need.length && ![vm.devices containsObject:need]) {
            *err = [NSString stringWithFormat:@"%s has an image, but it needs the %@ device (%@). "
                    "Add it on the Devices page or remove the image.",
                    slots[i].info->label, device_desc(need), need];
            return nil;
        }
        if (slots[i].info->opt[0]) [a addObject:str(slots[i].info->opt)];
        [a addObject:path];
    }

    /* Devices: nothing while the list is the type's defaults (the machine
     * attaches those itself); otherwise -device none and the whole list -
     * or, where the setup has no -device none, what's beyond the defaults. */
    NSMutableArray *defs = [list_items(t->devices) mutableCopy];
    if (![defs isEqualToArray:vm.devices]) {
        BOOL none = defs.count && family_device_none(t->family);
        if (none) [a addObjectsFromArray:@[ @"-device", @"none" ]];
        for (NSString *d in vm.devices) {
            NSUInteger k = none ? NSNotFound : [defs indexOfObject:d];
            if (k != NSNotFound) [defs removeObjectAtIndex:k];      /* attached anyway: once each */
            else [a addObjectsFromArray:@[ @"-device", d ]];
        }
    }

    const GemuDevDesc3 *nics[1];
    if (type_nics(t, nics, 1)) {
        if (vm.nicMac && !valid_mac(vm.nicMac.UTF8String)) {
            *err = [NSString stringWithFormat:@"The network adapter's MAC address '%@' isn't a unicast "
                    "xx:xx:xx:xx:xx:xx address.", vm.nicMac];
            return nil;
        }
        NSString *nic = nic_arg(vm);
        if (nic) [a addObjectsFromArray:@[ @"-nic", nic ]];
    }
    if (vm.display) [a addObjectsFromArray:@[ @"-display", vm.display ]];
    if (vm.extra) {
        NSString *why = nil;
        NSArray *extra = shell_split(vm.extra, &why);
        if (!extra) {
            *err = [@"Extra arguments: " stringByAppendingString:why];
            return nil;
        }
        [a addObjectsFromArray:extra];
    }
    return a;
}

/* ── Controls ────────────────────────────────────────────────────────────── *
 * AppKit's, made and laid out in code.  Their actions are blocks. */

/* A control's target and text delegate; the control keeps it. */
@interface GemuAction : NSObject <NSTextFieldDelegate>
@property (copy) void (^run)(id sender);
@property (copy) void (^ended)(id sender);                /* text fields: done typing */
@end

@implementation GemuAction
- (void)fire:(id)sender { if (_run) _run(sender); }
- (void)controlTextDidChange:(NSNotification *)n { if (_run) _run(n.object); }
- (void)controlTextDidEndEditing:(NSNotification *)n { if (_ended) _ended(n.object); }
@end

static GemuAction *on_action(NSControl *c, void (^run)(id sender)) {
    static char key;
    GemuAction *a = [GemuAction new];
    a.run = run;
    objc_setAssociatedObject(c, &key, a, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if ([c isKindOfClass:NSTextField.class]) ((NSTextField *)c).delegate = a;   /* as it's typed */
    else { c.target = a; c.action = @selector(fire:); }
    return a;
}

static NSImage *symbol(NSString *name, CGFloat size, NSFontWeight weight) {
    NSImage *im = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    return [im imageWithSymbolConfiguration:
            [NSImageSymbolConfiguration configurationWithPointSize:size weight:weight]] ?: im;
}

/* The SF Symbol for one of the tables' freedesktop.org icon lists. */
static NSString *symbol_for(const char *icons) {
    static NSDictionary *map;
    if (!map) map = @{
        @"computer":               @"desktopcomputer",
        @"input-gaming":           @"gamecontroller",
        @"input-mouse":            @"magicmouse",
        @"input-keyboard":         @"keyboard",
        @"audio-input-microphone": @"mic",
        @"video-display":          @"display",
        @"network-wired":          @"network",
        @"media-flash":            @"memorychip",
        @"media-tape":             @"recordingtape",
        @"media-floppy":           @"externaldrive",
        @"media-optical":          @"opticaldisc",
        @"drive-harddisk":         @"internaldrive",
        @"drive-removable-media":  @"externaldrive",
        @"utilities-terminal":     @"terminal",
        @"application-x-executable": @"doc",
    };
    return map[list_items(icons).firstObject] ?: @"puzzlepiece";
}

/* A white symbol on a coloured tile, as System Settings has them. */
static NSImage *tile(NSString *name, NSColor *color, CGFloat size) {
    return [NSImage imageWithSize:NSMakeSize(size, size) flipped:NO drawingHandler:^BOOL(NSRect r) {
        NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:size * 0.22 yRadius:size * 0.22];
        NSColor *top = [color blendedColorWithFraction:0.18 ofColor:NSColor.whiteColor] ?: color;
        [[[NSGradient alloc] initWithStartingColor:top endingColor:color] drawInBezierPath:p angle:-90];
        NSImage *glyph = symbol(name, size * 0.5, NSFontWeightMedium);
        NSSize gs = glyph.size;
        NSImage *white = [NSImage imageWithSize:gs flipped:NO drawingHandler:^BOOL(NSRect gr) {
            [glyph drawInRect:gr];
            [NSColor.whiteColor set];
            NSRectFillUsingOperation(gr, NSCompositingOperationSourceIn);
            return YES;
        }];
        [white drawInRect:NSMakeRect((size - gs.width) / 2, (size - gs.height) / 2, gs.width, gs.height)];
        return YES;
    }];
}

static NSImage *type_tile(const MachineType *t, CGFloat size) {
    BOOL game = strcmp(type_icon(t), "input-gaming") == 0;
    return tile(symbol_for(type_icon(t)), game ? NSColor.systemIndigoColor : NSColor.systemBlueColor, size);
}

static NSTextField *text(NSString *s) {
    NSTextField *l = [NSTextField labelWithString:s ?: @""];
    l.lineBreakMode = NSLineBreakByTruncatingTail;
    [l setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                forOrientation:NSLayoutConstraintOrientationHorizontal];
    return l;
}

/* Text that wraps at the width it gets, and can be selected and copied. */
static NSTextField *para(NSString *s) {
    NSTextField *l = [NSTextField wrappingLabelWithString:s ?: @""];
    [l setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                forOrientation:NSLayoutConstraintOrientationHorizontal];
    [l setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    return l;
}

/* Small grey explanation. */
static NSTextField *note(NSString *s) {
    NSTextField *l = para(s);
    l.selectable = NO;
    l.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    l.textColor = NSColor.secondaryLabelColor;
    return l;
}

static NSImageView *image_view(NSImage *im) {
    NSImageView *v = [NSImageView imageViewWithImage:im ?: [NSImage new]];
    [v setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    [v setContentCompressionResistancePriority:NSLayoutPriorityRequired
                                forOrientation:NSLayoutConstraintOrientationHorizontal];
    return v;
}

static NSButton *button(NSString *title, void (^run)(id sender)) {
    NSButton *b = [NSButton buttonWithTitle:title target:nil action:nil];
    on_action(b, run);
    return b;
}

static NSButton *icon_button(NSString *name, NSString *tip, void (^run)(id sender)) {
    NSButton *b = [NSButton buttonWithImage:symbol(name, 12, NSFontWeightRegular) target:nil action:nil];
    b.toolTip = tip;
    b.accessibilityLabel = tip;
    on_action(b, run);
    return b;
}

static NSButton *check(NSString *title, BOOL on, void (^changed)(BOOL on)) {
    NSButton *b = [NSButton checkboxWithTitle:title target:nil action:nil];
    b.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    b.lineBreakMode = NSLineBreakByTruncatingTail;
    on_action(b, ^(NSButton *s) { changed(s.state == NSControlStateValueOn); });
    return b;
}

static NSTextField *field(NSString *value, NSString *placeholder, void (^changed)(NSString *v)) {
    NSTextField *f = [NSTextField textFieldWithString:value ?: @""];
    f.placeholderString = placeholder;
    f.lineBreakMode = NSLineBreakByTruncatingTail;
    f.cell.scrollable = YES;
    [f setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    on_action(f, ^(NSTextField *s) { changed(s.stringValue); });
    return f;
}

/* A pop-up over (id, label) pairs; the id "" is the default, and nil in
 * changed() and current.  A current one that isn't among them - saved on
 * another system - is added, so that it shows and stays. */
static NSPopUpButton *popup(NSArray<NSArray<NSString *> *> *items, NSString *current,
                            void (^changed)(NSString *ident)) {
    NSPopUpButton *p = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    BOOL found = NO;
    for (NSArray *it in items) found |= [it[0] isEqualToString:current ?: @""];
    if (!found && current) items = [items arrayByAddingObject:@[ current, current ]];
    for (NSArray *it in items) {
        NSMenuItem *mi = [[NSMenuItem alloc] initWithTitle:it[1] action:nil keyEquivalent:@""];
        mi.representedObject = it[0];
        [p.menu addItem:mi];
        if ([it[0] isEqualToString:current ?: @""]) [p selectItem:mi];
    }
    [p setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                forOrientation:NSLayoutConstraintOrientationHorizontal];
    if (changed) on_action(p, ^(NSPopUpButton *s) { changed(or_nil(s.selectedItem.representedObject)); });
    return p;
}

static NSStackView *hstack(CGFloat gap, NSArray<NSView *> *views) {
    NSStackView *s = [NSStackView stackViewWithViews:views];
    s.spacing = gap;
    s.alignment = NSLayoutAttributeCenterY;
    s.distribution = NSStackViewDistributionFill;
    return s;
}

static NSStackView *vstack(CGFloat gap) {
    NSStackView *s = [NSStackView new];
    s.orientation = NSUserInterfaceLayoutOrientationVertical;
    s.alignment = NSLayoutAttributeLeading;
    s.spacing = gap;
    [s setHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationVertical];
    return s;
}

/* Adds v to the stack, as wide as it. */
static void add_wide(NSStackView *s, NSView *v) {
    [s addArrangedSubview:v];
    [v.widthAnchor constraintEqualToAnchor:s.widthAnchor].active = YES;
}

/* Puts v in parent, filling it but for the margin. */
static void fill(NSView *parent, NSView *v, CGFloat margin) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [parent addSubview:v];
    [NSLayoutConstraint activateConstraints:@[
        [v.leadingAnchor constraintEqualToAnchor:parent.leadingAnchor constant:margin],
        [v.trailingAnchor constraintEqualToAnchor:parent.trailingAnchor constant:-margin],
        [v.topAnchor constraintEqualToAnchor:parent.topAnchor constant:margin],
        [v.bottomAnchor constraintEqualToAnchor:parent.bottomAnchor constant:-margin],
    ]];
}

static void set_width(NSView *v, CGFloat w) { [v.widthAnchor constraintEqualToConstant:w].active = YES; }

/* "Label:  control", the label in a column of the given width; w is the whole
 * row with no label.  base is the part of w whose text the label lines up
 * with - w itself if nil. */
static NSTextField *add_row(NSStackView *form, NSString *label, NSView *w, NSView *base, CGFloat column,
                            NSTextAlignment align) {
    if (!label) { add_wide(form, w); return nil; }
    NSView *row = [NSView new];
    NSTextField *l = text(label);
    l.alignment = align;
    l.translatesAutoresizingMaskIntoConstraints = NO;
    w.translatesAutoresizingMaskIntoConstraints = NO;
    [row addSubview:l];
    [row addSubview:w];
    BOOL stretch = [w contentHuggingPriorityForOrientation:NSLayoutConstraintOrientationHorizontal] < 2 ||
                   [w isKindOfClass:NSStackView.class];
    [NSLayoutConstraint activateConstraints:@[
        [l.leadingAnchor constraintEqualToAnchor:row.leadingAnchor],
        [l.widthAnchor constraintEqualToConstant:column],
        [l.topAnchor constraintGreaterThanOrEqualToAnchor:row.topAnchor],
        [l.bottomAnchor constraintLessThanOrEqualToAnchor:row.bottomAnchor],
        [l.firstBaselineAnchor constraintEqualToAnchor:(base ?: w).firstBaselineAnchor],
        [w.leadingAnchor constraintEqualToAnchor:l.trailingAnchor constant:10],
        stretch ? [w.trailingAnchor constraintEqualToAnchor:row.trailingAnchor]
                : [w.trailingAnchor constraintLessThanOrEqualToAnchor:row.trailingAnchor],
        [w.topAnchor constraintGreaterThanOrEqualToAnchor:row.topAnchor],
        [w.bottomAnchor constraintLessThanOrEqualToAnchor:row.bottomAnchor],
    ]];
    NSLayoutConstraint *h = [row.heightAnchor constraintEqualToConstant:0];       /* no taller than needed */
    h.priority = NSLayoutPriorityDefaultLow;
    h.active = YES;
    add_wide(form, row);
    return l;
}

#define FORM_COLUMN 130
static NSTextField *form_row(NSStackView *form, NSString *label, NSView *w, NSView *base) {
    return add_row(form, label, w, base, FORM_COLUMN, NSTextAlignmentRight);
}

/* A control on its own, under the others rather than under their labels. */
static void form_under(NSStackView *form, NSView *w) { form_row(form, @"", w, nil); }

/* Content that starts at the top, as documents do. */
@interface GemuFlipped : NSView
@end
@implementation GemuFlipped
- (BOOL)isFlipped { return YES; }
@end

/* Scrolls content vertically, as wide as the view. */
static NSScrollView *scroll_of(NSView *content, CGFloat margin) {
    NSScrollView *s = [NSScrollView new];
    s.hasVerticalScroller = YES;
    s.autohidesScrollers = YES;
    s.drawsBackground = NO;
    GemuFlipped *doc = [GemuFlipped new];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    fill(doc, content, margin);
    s.documentView = doc;
    [NSLayoutConstraint activateConstraints:@[
        [doc.leadingAnchor constraintEqualToAnchor:s.contentView.leadingAnchor],
        [doc.trailingAnchor constraintEqualToAnchor:s.contentView.trailingAnchor],
        [doc.topAnchor constraintEqualToAnchor:s.contentView.topAnchor],
    ]];
    return s;
}

/* A bordered, scrolling list around a table. */
static NSScrollView *list_of(NSTableView *t) {
    NSScrollView *s = [NSScrollView new];
    s.documentView = t;
    s.hasVerticalScroller = YES;
    s.autohidesScrollers = YES;
    s.borderType = NSBezelBorder;
    return s;
}

static void one_column(NSTableView *t) {
    NSTableColumn *c = [[NSTableColumn alloc] initWithIdentifier:@"c"];
    c.resizingMask = NSTableColumnAutoresizingMask;
    [t addTableColumn:c];
    t.headerView = nil;
    t.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
}

/* The + and - under a list */
static NSSegmentedControl *plus_minus(NSString *add, NSString *remove, void (^run)(BOOL add)) {
    NSSegmentedControl *s = [NSSegmentedControl
        segmentedControlWithImages:@[ [NSImage imageNamed:NSImageNameAddTemplate],
                                      [NSImage imageNamed:NSImageNameRemoveTemplate] ]
                      trackingMode:NSSegmentSwitchTrackingMomentary target:nil action:nil];
    [s setToolTip:add forSegment:0];
    [s setToolTip:remove forSegment:1];
    on_action(s, ^(NSSegmentedControl *c) { run(c.selectedSegment == 0); });
    return s;
}

/* A list row: picture, name, and a smaller grey line under it.  It's the
 * cell view's textField that turns white when the row is selected. */
static NSTableCellView *two_line_cell(NSImage *im, NSString *title, NSString *sub, BOOL bold) {
    NSTableCellView *c = [NSTableCellView new];
    NSImageView *iv = image_view(im);
    NSTextField *a = text(title), *b = text(sub);
    if (bold) a.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    b.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    b.textColor = NSColor.secondaryLabelColor;
    NSStackView *v = vstack(1);
    [v addArrangedSubview:a];
    if (sub) [v addArrangedSubview:b];
    NSStackView *h = hstack(8, @[ iv, v ]);
    h.translatesAutoresizingMaskIntoConstraints = NO;
    [c addSubview:h];
    [NSLayoutConstraint activateConstraints:@[
        [h.leadingAnchor constraintEqualToAnchor:c.leadingAnchor constant:4],
        [h.trailingAnchor constraintLessThanOrEqualToAnchor:c.trailingAnchor constant:-4],
        [h.centerYAnchor constraintEqualToAnchor:c.centerYAnchor],
    ]];
    c.textField = a;
    c.imageView = iv;
    return c;
}

/* One line of text, for tables with columns */
static NSTableCellView *text_cell(NSTextField *f) {
    NSTableCellView *c = [NSTableCellView new];
    f.translatesAutoresizingMaskIntoConstraints = NO;
    [c addSubview:f];
    [NSLayoutConstraint activateConstraints:@[
        [f.leadingAnchor constraintEqualToAnchor:c.leadingAnchor constant:2],
        [f.trailingAnchor constraintEqualToAnchor:c.trailingAnchor constant:-2],
        [f.centerYAnchor constraintEqualToAnchor:c.centerYAnchor],
    ]];
    c.textField = f;
    return c;
}

/* "● working" */
static NSAttributedString *status_text(const char *status) {
    NSColor *c = strcmp(status, "working") == 0   ? NSColor.systemGreenColor
               : strcmp(status, "imperfect") == 0 ? NSColor.systemOrangeColor : NSColor.systemRedColor;
    NSMutableAttributedString *s = [[NSMutableAttributedString alloc]
        initWithString:@"● " attributes:@{ NSForegroundColorAttributeName: c }];
    [s appendAttributedString:[[NSAttributedString alloc] initWithString:str(status) attributes:@{
        NSForegroundColorAttributeName: NSColor.labelColor }]];
    [s addAttribute:NSFontAttributeName value:[NSFont systemFontOfSize:NSFont.systemFontSize]
              range:NSMakeRange(0, s.length)];
    return s;
}

/* A number with a stepper, kept within lo..hi */
@interface GemuNumber : NSStackView
@property NSTextField *field;
@property NSStepper *stepper;
@property (nonatomic) double value;
@end

@implementation GemuNumber
- (void)setValue:(double)v {
    _value = MAX(_stepper.minValue, MIN(_stepper.maxValue, v));
    _stepper.doubleValue = _value;
    _field.stringValue = [NSString stringWithFormat:@"%.0f", _value];
}
@end

static GemuNumber *number(double lo, double hi, double value, NSString *unit, void (^changed)(double v)) {
    GemuNumber *n = [GemuNumber new];
    n.spacing = 4;
    n.field = [NSTextField textFieldWithString:@""];
    n.field.alignment = NSTextAlignmentRight;
    set_width(n.field, 84);
    n.stepper = [NSStepper new];
    n.stepper.minValue = lo;
    n.stepper.maxValue = hi;
    n.stepper.increment = 1;
    n.stepper.valueWraps = NO;
    n.value = value;
    [n addArrangedSubview:n.field];
    [n addArrangedSubview:n.stepper];
    if (unit) [n addArrangedSubview:text(unit)];
    __weak GemuNumber *w = n;
    on_action(n.stepper, ^(NSStepper *s) { w.value = s.doubleValue; if (changed) changed(w.value); });
    /* while typing the text stays as typed; leaving the field tidies it */
    GemuAction *a = on_action(n.field, ^(NSTextField *f) {
        NSString *typed = f.stringValue;
        w.value = typed.doubleValue;
        f.stringValue = typed;
        if (changed) changed(w.value);
    });
    a.ended = ^(id f) { (void)f; w.value = w.value; };
    return n;
}

/* With GEMU's icon: an alert would take a plain executable's from the Finder. */
static NSAlert *new_alert(void) {
    NSAlert *a = [NSAlert new];
    a.icon = NSApp.applicationIconImage;
    return a;
}

static void show_alert(NSWindow *parent, NSAlertStyle style, NSString *title, NSString *why) {
    NSAlert *a = new_alert();
    a.alertStyle = style;
    a.messageText = title;
    a.informativeText = why ?: @"";
    [a beginSheetModalForWindow:parent completionHandler:nil];
}

/* Is it one of the files a slot takes?  A choice in the panel lets everything through. */
@interface GemuFileFilter : NSObject <NSOpenSavePanelDelegate>
@property NSSet<NSString *> *extensions;
@property BOOL all;
@end

@implementation GemuFileFilter
- (BOOL)panel:(id)sender shouldEnableURL:(NSURL *)url {
    (void)sender;
    NSNumber *dir = nil;
    [url getResourceValue:&dir forKey:NSURLIsDirectoryKey error:NULL];
    return _all || dir.boolValue || [_extensions containsObject:url.pathExtension.lowercaseString];
}
@end

/* ── Sheets ──────────────────────────────────────────────────────────────── */

/* A sheet with Cancel and a default button under its contents. */
@interface GemuSheet : NSObject
@property NSWindow *window;
@property NSView *body;                                 /* subclasses fill it */
@property NSStackView *bar;                             /* left of the buttons: what's there can grow */
@property NSButton *ok;
@property (copy) void (^accepted)(void);
@end

@implementation GemuSheet

- (instancetype)initWithSize:(NSSize)size min:(NSSize)min ok:(NSString *)ok {
    if (!(self = [super init])) return nil;
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, size.width, size.height)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable
                                            backing:NSBackingStoreBuffered defer:YES];
    _window.releasedWhenClosed = NO;
    _window.contentMinSize = min;
    NSView *root = _window.contentView;
    _body = [NSView new];
    _bar = hstack(8, @[]);
    [_bar setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    __weak GemuSheet *ws = self;
    NSButton *cancel = button(@"Cancel", ^(id s) { (void)s; [ws end:NSModalResponseCancel]; });
    cancel.keyEquivalent = @"\033";
    _ok = button(ok, ^(id s) { (void)s; [ws accept]; });
    _ok.keyEquivalent = @"\r";
    [_ok.widthAnchor constraintGreaterThanOrEqualToConstant:76].active = YES;
    [cancel.widthAnchor constraintGreaterThanOrEqualToConstant:76].active = YES;
    NSBox *line = [NSBox new];
    line.boxType = NSBoxSeparator;
    for (NSView *v in @[ _body, line, _bar, cancel, _ok ]) {
        v.translatesAutoresizingMaskIntoConstraints = NO;
        [root addSubview:v];
    }
    [NSLayoutConstraint activateConstraints:@[
        [_body.topAnchor constraintEqualToAnchor:root.topAnchor],
        [_body.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [_body.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [_body.bottomAnchor constraintEqualToAnchor:line.topAnchor],
        [line.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [line.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [line.heightAnchor constraintEqualToConstant:1],
        [line.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-52],
        [_ok.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-16],
        [_ok.centerYAnchor constraintEqualToAnchor:root.bottomAnchor constant:-26],
        [cancel.trailingAnchor constraintEqualToAnchor:_ok.leadingAnchor constant:-8],
        [cancel.centerYAnchor constraintEqualToAnchor:_ok.centerYAnchor],
        [_bar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:16],
        [_bar.trailingAnchor constraintEqualToAnchor:cancel.leadingAnchor constant:-16],
        [_bar.centerYAnchor constraintEqualToAnchor:_ok.centerYAnchor],
        [_bar.topAnchor constraintGreaterThanOrEqualToAnchor:line.bottomAnchor constant:4],
    ]];
    return self;
}

- (void)end:(NSModalResponse)r { [_window.sheetParent endSheet:_window returnCode:r]; }

/* The default button: subclasses check first */
- (void)accept { if (_ok.enabled) [self end:NSModalResponseOK]; }

- (void)runOn:(NSWindow *)parent accepted:(void (^)(void))accepted {
    self.accepted = accepted;
    [parent beginSheet:_window completionHandler:^(NSModalResponse r) {      /* keeps self until then */
        [self->_window orderOut:nil];
        void (^done)(void) = self.accepted;
        self.accepted = nil;
        if (r == NSModalResponseOK && done) done();
    }];
}
@end

/* ── Add Device ──────────────────────────────────────────────────────────── */

/* The devices that can be added: they fit the type, and aren't network
 * adapters (the Network page has those) or - unless they're input devices,
 * which can fill several ports - already attached. */
static NSArray<NSString *> *addable_devices(GemuVm *vm) {
    NSMutableArray *a = [NSMutableArray array];
    for (int i = 0; i < N_DEVICES; i++) {
        const GemuDevDesc3 *d = &devices[i];
        if (!fits(d->machines, vm.t) || strcmp(d->name, "none") == 0 || is_category(d->name, "network") ||
            ([vm.devices containsObject:str(d->name)] && !is_category(d->name, "input")))
            continue;
        [a addObject:str(d->name)];
    }
    return [a sortedArrayUsingComparator:^(NSString *x, NSString *y) {
        int d = cat_rank(x.UTF8String) - cat_rank(y.UTF8String);
        return d ? (d < 0 ? NSOrderedAscending : NSOrderedDescending) : [x compare:y];
    }];
}

static NSImage *device_image(NSString *name) {
    return tile(symbol_for(device_icon(name.UTF8String)), NSColor.systemGrayColor, 28);
}

@interface GemuAddDevice : GemuSheet <NSTableViewDataSource, NSTableViewDelegate>
@property GemuVm *vm;
@property NSMutableArray<NSString *> *rows;              /* "#Heading" or a device */
@property NSTableView *table;
@end

@implementation GemuAddDevice

- (instancetype)initWithVm:(GemuVm *)vm {
    if (!(self = [super initWithSize:NSMakeSize(460, 420) min:NSMakeSize(380, 280) ok:@"Add"])) return nil;
    _vm = vm;
    _rows = [NSMutableArray array];
    const char *cat = NULL;
    for (NSString *d in addable_devices(vm)) {
        const char *c = device_category(d.UTF8String);
        if (!cat || strcmp(c, cat) != 0)
            [_rows addObject:[@"#" stringByAppendingString:str(category_title(c))]];
        cat = c;
        [_rows addObject:d];
    }
    _table = [NSTableView new];
    one_column(_table);
    _table.dataSource = self;
    _table.delegate = self;
    _table.target = self;
    _table.doubleAction = @selector(accept);
    NSScrollView *list = list_of(_table);
    fill(self.body, list, 16);
    if (_rows.count > 1) [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:1] byExtendingSelection:NO];
    self.window.initialFirstResponder = _table;
    return self;
}

- (NSString *)device { return _table.selectedRow >= 0 ? _rows[_table.selectedRow] : nil; }
- (BOOL)heading:(NSInteger)row { return [_rows[row] hasPrefix:@"#"]; }

- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { (void)t; return _rows.count; }
- (BOOL)tableView:(NSTableView *)t isGroupRow:(NSInteger)row { (void)t; return [self heading:row]; }
- (BOOL)tableView:(NSTableView *)t shouldSelectRow:(NSInteger)row { (void)t; return ![self heading:row]; }
- (CGFloat)tableView:(NSTableView *)t heightOfRow:(NSInteger)row { (void)t; return [self heading:row] ? 24 : 42; }
- (void)tableViewSelectionDidChange:(NSNotification *)n { (void)n; self.ok.enabled = _table.selectedRow >= 0; }

- (NSView *)tableView:(NSTableView *)t viewForTableColumn:(NSTableColumn *)c row:(NSInteger)row {
    (void)t; (void)c;
    NSString *d = _rows[row];
    if ([self heading:row]) {
        NSTextField *f = text([d substringFromIndex:1]);
        f.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightSemibold];
        f.textColor = NSColor.secondaryLabelColor;
        return text_cell(f);
    }
    NSString *extra = [_vm.devices containsObject:d] ? @"  ·  adds another"
                    : is_default_device(_vm.t, d.UTF8String) ? @"  ·  standard on this machine" : @"";
    return two_line_cell(device_image(d), device_desc(d), [d stringByAppendingString:extra], NO);
}
@end

/* ── Port forwarding ─────────────────────────────────────────────────────── */

/* A table of host -> guest rules, for NAT. */
@interface GemuForwarding : GemuSheet <NSTableViewDataSource, NSTableViewDelegate>
@property NSMutableArray<NSMutableArray<NSString *> *> *rules;   /* protocol, host IP and port, guest IP and port */
@property NSTableView *table;
@property NSSegmentedControl *buttons;
@end

@implementation GemuForwarding

- (instancetype)initWithRules:(NSArray<NSString *> *)rules {
    if (!(self = [super initWithSize:NSMakeSize(620, 340) min:NSMakeSize(520, 260) ok:@"OK"])) return nil;
    _rules = [NSMutableArray array];
    for (NSString *r in rules) {
        /* [tcp|udp]:[hostaddr]:hostport-[guestaddr]:guestport */
        NSRange dash = [r rangeOfString:@"-"];
        if (dash.location == NSNotFound) continue;
        NSArray *h = [[r substringToIndex:dash.location] componentsSeparatedByString:@":"];
        NSArray *g = [[r substringFromIndex:dash.location + 1] componentsSeparatedByString:@":"];
        if (h.count != 3 || g.count != 2) continue;
        [_rules addObject:[@[ [h[0] length] ? h[0] : @"tcp", h[1], h[2], g[0], g[1] ] mutableCopy]];
    }
    _table = [NSTableView new];
    NSArray *titles = @[ @"Protocol", @"Host IP", @"Host Port", @"Guest IP", @"Guest Port" ];
    for (NSUInteger i = 0; i < titles.count; i++) {
        NSTableColumn *c = [[NSTableColumn alloc] initWithIdentifier:@(i).stringValue];
        c.title = titles[i];
        c.width = i == 0 ? 80 : 112;
        [_table addTableColumn:c];
    }
    _table.rowHeight = 26;
    _table.usesAlternatingRowBackgroundColors = YES;
    _table.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
    _table.dataSource = self;
    _table.delegate = self;
    __weak GemuForwarding *ws = self;
    _buttons = plus_minus(@"Add a rule", @"Remove the selected rule", ^(BOOL add) { [ws change:add]; });
    [_buttons setEnabled:NO forSegment:1];
    NSStackView *v = vstack(10);
    v.distribution = NSStackViewDistributionFill;
    add_wide(v, list_of(_table));
    [v addArrangedSubview:_buttons];
    add_wide(v, note(@"Connections to the host port reach the guest port. Leave the host IP empty for all "
                      "addresses and the guest IP empty for the guest’s DHCP address (10.0.2.15)."));
    fill(self.body, v, 16);
    return self;
}

- (void)change:(BOOL)add {
    [self.window makeFirstResponder:nil];                      /* the cell being edited is done */
    if (add) {
        [_rules addObject:[@[ @"tcp", @"", @"", @"", @"" ] mutableCopy]];
        [_table reloadData];
        NSInteger row = _rules.count - 1;
        [_table scrollRowToVisible:row];
        [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];
        [_table editColumn:2 row:row withEvent:nil select:YES];
    } else if (_table.selectedRow >= 0) {
        [_rules removeObjectAtIndex:_table.selectedRow];
        [_table reloadData];
    }
}

/* The rules as -nic takes them; nil and a reason if one isn't complete.
 * Rows with nothing in them are left out. */
- (NSMutableArray<NSString *> *)result:(NSString **)why {
    NSMutableArray *out = [NSMutableArray array];
    for (NSArray<NSString *> *r in _rules) {
        NSMutableArray<NSString *> *v = [NSMutableArray array];
        for (NSString *s in r) [v addObject:trimmed(s)];
        if (!v[1].length && !v[2].length && !v[3].length && !v[4].length) continue;
        if (!port_ok(v[2].UTF8String) || !port_ok(v[4].UTF8String)) {
            if (why) *why = [NSString stringWithFormat:@"“%@” → “%@”: the host and guest ports must be numbers "
                             "from 1 to 65535.", v[2], v[4]];
            return nil;
        }
        [out addObject:[NSString stringWithFormat:@"%@:%@:%@-%@:%@", v[0], v[1], v[2], v[3], v[4]]];
    }
    return out;
}

- (void)accept {
    NSString *why = nil;
    if ([self result:&why]) [super accept];
    else show_alert(self.window, NSAlertStyleWarning, @"A rule isn’t complete", why);
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { (void)t; return _rules.count; }
- (void)tableViewSelectionDidChange:(NSNotification *)n {
    (void)n;
    [_buttons setEnabled:_table.selectedRow >= 0 forSegment:1];
}

- (NSView *)tableView:(NSTableView *)t viewForTableColumn:(NSTableColumn *)c row:(NSInteger)row {
    (void)t;
    NSMutableArray *rule = _rules[row];
    int col = c.identifier.intValue;
    if (col == 0) {
        NSPopUpButton *p = popup(@[ @[ @"tcp", @"TCP" ], @[ @"udp", @"UDP" ] ], rule[0],
                                 ^(NSString *v) { rule[0] = v; });
        p.bordered = NO;
        return p;
    }
    NSTextField *f = field(rule[col], col == 1 ? @"All" : col == 3 ? @"DHCP" : @"", ^(NSString *v) { rule[col] = v; });
    f.bordered = NO;
    f.drawsBackground = NO;
    return text_cell(f);
}
@end

/* ── New Machine ─────────────────────────────────────────────────────────── */

@interface GemuPicker : GemuSheet <NSOutlineViewDataSource, NSOutlineViewDelegate, NSSearchFieldDelegate>
@property NSArray<GemuVm *> *vms;
@property int type;                                      /* types[] index, -1 = none */
@property BOOL named;                                    /* the user typed a name */
@property NSMutableArray<NSNumber *> *shown;             /* families, as -1 - index */
@property NSMutableDictionary<NSNumber *, NSArray<NSNumber *> *> *members;
@property NSSearchField *search;
@property NSOutlineView *tree;
@property NSImageView *icon;
@property NSTextField *title, *sub, *about, *name;
@end

@implementation GemuPicker

- (instancetype)initWithVms:(NSArray<GemuVm *> *)vms {
    if (!(self = [super initWithSize:NSMakeSize(880, 540) min:NSMakeSize(700, 380) ok:@"Create"])) return nil;
    _vms = vms;
    _type = -1;

    _search = [NSSearchField new];
    _search.placeholderString = @"Search machine types";
    _search.delegate = self;
    _search.target = self;                                /* its clear button */
    _search.action = @selector(searched:);
    _tree = [NSOutlineView new];
    NSArray *cols = @[ @[ @"Type", @150 ], @[ @"Description", @290 ], @[ @"Status", @90 ] ];
    for (NSArray *c in cols) {
        NSTableColumn *tc = [[NSTableColumn alloc] initWithIdentifier:c[0]];
        tc.title = c[0];
        tc.width = [c[1] doubleValue];
        tc.resizingMask = NSTableColumnUserResizingMask |
                          ([c[0] isEqualToString:@"Description"] ? NSTableColumnAutoresizingMask : 0);
        [_tree addTableColumn:tc];
    }
    _tree.outlineTableColumn = _tree.tableColumns[0];
    _tree.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
    _tree.rowHeight = 22;
    _tree.autosaveExpandedItems = NO;
    _tree.dataSource = self;
    _tree.delegate = self;
    _tree.target = self;
    _tree.doubleAction = @selector(doubleClicked:);

    _icon = image_view(nil);
    _title = para(nil);
    _title.font = [NSFont systemFontOfSize:15 weight:NSFontWeightSemibold];
    _sub = note(nil);
    _about = para(nil);
    NSStackView *info = vstack(8);
    [info addArrangedSubview:_icon];
    add_wide(info, _title);
    add_wide(info, _sub);
    add_wide(info, _about);
    NSScrollView *side = scroll_of(info, 4);

    NSScrollView *list = list_of(_tree);
    for (NSView *v in @[ _search, list, side ]) {
        v.translatesAutoresizingMaskIntoConstraints = NO;
        [self.body addSubview:v];
    }
    NSView *b = self.body;
    [NSLayoutConstraint activateConstraints:@[
        [_search.topAnchor constraintEqualToAnchor:b.topAnchor constant:16],
        [_search.leadingAnchor constraintEqualToAnchor:b.leadingAnchor constant:16],
        [_search.trailingAnchor constraintEqualToAnchor:list.trailingAnchor],
        [list.topAnchor constraintEqualToAnchor:_search.bottomAnchor constant:10],
        [list.leadingAnchor constraintEqualToAnchor:_search.leadingAnchor],
        [list.bottomAnchor constraintEqualToAnchor:b.bottomAnchor constant:-16],
        [side.topAnchor constraintEqualToAnchor:_search.topAnchor],
        [side.leadingAnchor constraintEqualToAnchor:list.trailingAnchor constant:16],
        [side.trailingAnchor constraintEqualToAnchor:b.trailingAnchor constant:-16],
        [side.bottomAnchor constraintEqualToAnchor:list.bottomAnchor],
        [side.widthAnchor constraintEqualToConstant:260],
    ]];

    __weak GemuPicker *ws = self;
    _name = field(@"", @"Name", ^(NSString *v) { (void)v; ws.named = YES; [ws check]; });
    NSTextField *l = [NSTextField labelWithString:@"Name:"];
    [self.bar addArrangedSubview:l];
    [self.bar addArrangedSubview:_name];
    self.window.initialFirstResponder = _search;

    [self filter:@""];
    [self pick:-1];
    int last = find_type((manager_get(@"last_type") ?: @"").UTF8String);
    if (last >= 0) [self select:last];
    else [self selectFirst];
    dispatch_async(dispatch_get_main_queue(), ^{             /* once the list has its size */
        [ws.tree scrollRowToVisible:0];
        [ws.tree scrollRowToVisible:ws.tree.selectedRow];
    });
    return self;
}

- (void)check { self.ok.enabled = _type >= 0 && trimmed(_name.stringValue).length; }

/* Shows a type on the right, and suggests a name until the user types one. */
- (void)pick:(int)type {
    _type = type;
    const MachineType *t = type >= 0 ? &types[type] : NULL;
    _icon.image = t ? type_tile(t, 44) : nil;
    _title.stringValue = t ? str(t->desc) : @"Choose a machine type";
    _sub.stringValue = t ? type_subtitle(t) : @"";
    _about.stringValue = t ? str(t->long_desc) : @"";
    if (t && !_named) _name.stringValue = unique_name(_vms, short_name(t->desc));
    [self check];
}

- (void)filter:(NSString *)q {
    _shown = [NSMutableArray array];
    _members = [NSMutableDictionary dictionary];
    for (int f = 0; f < N_FAMILIES; f++) {
        NSMutableArray *m = [NSMutableArray array];
        for (int i = 0; i < N_TYPES; i++) {
            const MachineType *t = &types[i];
            if (strcmp(t->family, families[f].family) != 0 || !type_installed(t)) continue;
            NSString *hay = [NSString stringWithFormat:@"%s %s %s %s", t->name, t->desc, t->status, families[f].label];
            if (!q.length || [hay localizedStandardContainsString:q]) [m addObject:@(i)];
        }
        if (!m.count) continue;
        [_shown addObject:@(-1 - f)];
        _members[@(-1 - f)] = m;
    }
    [_tree reloadData];
}

- (BOOL)select:(int)type {
    for (NSNumber *f in _shown)
        if ([_members[f] containsObject:@(type)]) {
            [_tree expandItem:f];
            NSInteger row = [_tree rowForItem:@(type)];
            [_tree selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];
            [_tree scrollRowToVisible:MIN(row + 4, _tree.numberOfRows - 1)];
            [_tree scrollRowToVisible:row];
            return YES;
        }
    return NO;
}

- (void)selectFirst {
    if (_shown.count) [self select:_members[_shown[0]][0].intValue];
    else [self pick:-1];
}

- (void)searched:(id)sender {
    (void)sender;
    NSString *q = trimmed(_search.stringValue);
    int named = find_type(q.lowercaseString.UTF8String), keep = named >= 0 ? named : _type;
    [self filter:q];
    if (q.length) [_tree expandItem:nil expandChildren:YES];
    if (keep < 0 || ![self select:keep]) [self selectFirst];
}

- (void)controlTextDidChange:(NSNotification *)n { if (n.object == _search) [self searched:nil]; }

/* Up and down go through the types without leaving the search field. */
- (BOOL)control:(NSControl *)c textView:(NSTextView *)tv doCommandBySelector:(SEL)sel {
    (void)tv;
    int by = sel == @selector(moveDown:) ? 1 : sel == @selector(moveUp:) ? -1 : 0;
    if (c != _search || !by) return NO;
    for (NSInteger row = _tree.selectedRow + by; row >= 0 && row < _tree.numberOfRows; row += by)
        if ([[_tree itemAtRow:row] intValue] >= 0) {
            [_tree selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];
            [_tree scrollRowToVisible:row];
            break;
        }
    return YES;
}

- (void)doubleClicked:(id)sender {
    (void)sender;
    NSNumber *it = _tree.clickedRow >= 0 ? [_tree itemAtRow:_tree.clickedRow] : nil;
    if (!it) return;
    if (it.intValue >= 0) [self accept];
    else if ([_tree isItemExpanded:it]) [_tree collapseItem:it];
    else [_tree expandItem:it];
}

- (NSInteger)outlineView:(NSOutlineView *)o numberOfChildrenOfItem:(id)item {
    (void)o;
    return item ? _members[item].count : _shown.count;
}
- (id)outlineView:(NSOutlineView *)o child:(NSInteger)i ofItem:(id)item {
    (void)o;
    return item ? _members[item][i] : _shown[i];
}
- (BOOL)outlineView:(NSOutlineView *)o isItemExpandable:(id)item { (void)o; return [item intValue] < 0; }

- (NSView *)outlineView:(NSOutlineView *)o viewForTableColumn:(NSTableColumn *)c item:(id)item {
    (void)o;
    int i = [item intValue];
    BOOL first = [c.identifier isEqualToString:@"Type"];
    NSTextField *f;
    if (i < 0) {
        f = text(first ? str(families[-1 - i].label) : @"");
        f.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    } else if ([c.identifier isEqualToString:@"Status"]) {
        f = text(@"");
        if (types[i].status[0]) f.attributedStringValue = status_text(types[i].status);
    } else {
        f = text(first ? str(types[i].name) : str(types[i].desc));
        f.toolTip = f.stringValue;
    }
    return text_cell(f);
}

- (void)outlineViewSelectionDidChange:(NSNotification *)n {
    (void)n;
    NSNumber *it = _tree.selectedRow >= 0 ? [_tree itemAtRow:_tree.selectedRow] : nil;
    [self pick:it && it.intValue >= 0 ? it.intValue : -1];
}
@end

/* ── Settings ────────────────────────────────────────────────────────────── *
 * The pages on the left, the page (some with tabs) on the right.  It changes
 * a copy of the machine; every change re-checks the command line, and what's
 * wrong shows at the bottom, OK waiting until it is put right. */

@interface GemuSettings : GemuSheet <NSTableViewDataSource, NSTableViewDelegate,
                                     NSOutlineViewDataSource, NSOutlineViewDelegate>
@property GemuVm *vm;                                    /* the copy */
@property NSTableView *nav;
@property NSArray<NSArray *> *pages;                     /* name, icon, view */
@property NSView *holder;
@property NSImageView *warnIcon;
@property NSTextField *warn;
/* ROMs */
@property NSTextField *romFolder, *romSummary;
@property NSStackView *romList;
/* Storage */
@property NSOutlineView *drives;
@property NSMutableArray<NSString *> *controllers;
@property NSMutableDictionary<NSString *, NSMutableArray<NSNumber *> *> *onController;   /* slot indexes */
@property NSView *driveInfo;
/* Devices */
@property NSTableView *attached;
@property NSSegmentedControl *attachButtons;
@end

@implementation GemuSettings

- (instancetype)initWithVm:(GemuVm *)vm {
    if (!(self = [super initWithSize:NSMakeSize(820, 540) min:NSMakeSize(700, 420) ok:@"OK"])) return nil;
    _vm = [vm editCopy];

    NSVisualEffectView *side = [NSVisualEffectView new];
    side.material = NSVisualEffectMaterialSidebar;
    _nav = [NSTableView new];
    one_column(_nav);
    _nav.style = NSTableViewStyleSourceList;
    _nav.rowHeight = 32;
    _nav.allowsEmptySelection = NO;
    _nav.dataSource = self;
    _nav.delegate = self;
    NSScrollView *ns = [NSScrollView new];
    ns.drawsBackground = NO;
    ns.documentView = _nav;
    ns.automaticallyAdjustsContentInsets = NO;
    ns.contentInsets = NSEdgeInsetsMake(8, 0, 8, 0);
    fill(side, ns, 0);
    _holder = [NSView new];
    for (NSView *v in @[ side, _holder ]) {
        v.translatesAutoresizingMaskIntoConstraints = NO;
        [self.body addSubview:v];
    }
    NSView *b = self.body;
    [NSLayoutConstraint activateConstraints:@[
        [side.leadingAnchor constraintEqualToAnchor:b.leadingAnchor],
        [side.topAnchor constraintEqualToAnchor:b.topAnchor],
        [side.bottomAnchor constraintEqualToAnchor:b.bottomAnchor],
        [side.widthAnchor constraintEqualToConstant:180],
        [_holder.leadingAnchor constraintEqualToAnchor:side.trailingAnchor],
        [_holder.trailingAnchor constraintEqualToAnchor:b.trailingAnchor],
        [_holder.topAnchor constraintEqualToAnchor:b.topAnchor],
        [_holder.bottomAnchor constraintEqualToAnchor:b.bottomAnchor],
    ]];

    _warnIcon = image_view(symbol(@"exclamationmark.triangle.fill", 16, NSFontWeightRegular));
    _warnIcon.contentTintColor = NSColor.systemYellowColor;
    _warn = para(@"");
    _warn.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    _warn.maximumNumberOfLines = 3;
    [self.bar addArrangedSubview:_warnIcon];
    [self.bar addArrangedSubview:_warn];

    _pages = @[
        @[ @"General", tile(@"gearshape.fill", NSColor.systemGrayColor, 22),        [self general] ],
        @[ @"System",  tile(@"cpu", NSColor.systemBlueColor, 22),                   [self system] ],
        @[ @"Storage", tile(@"internaldrive", NSColor.systemOrangeColor, 22),       [self storage] ],
        @[ @"Audio",   tile(@"speaker.wave.2.fill", NSColor.systemPinkColor, 22),   [self audio] ],
        @[ @"Network", tile(@"network", NSColor.systemTealColor, 22),               [self network] ],
        @[ @"Devices", tile(@"gamecontroller.fill", NSColor.systemIndigoColor, 22), [self devicesPage] ],
    ];
    [_nav reloadData];
    NSString *last = manager_get(@"settings_page");
    NSUInteger at = 0;
    for (NSUInteger i = 0; i < _pages.count; i++) if ([_pages[i][0] isEqualToString:last]) at = i;
    [_nav selectRowIndexes:[NSIndexSet indexSetWithIndex:at] byExtendingSelection:NO];
    [self show:at];
    [self changed];
    return self;
}

- (void)changed {
    NSString *why = nil;
    self.ok.enabled = build_argv(_vm, &why) != nil;
    _warn.stringValue = why ?: @"";
    _warnIcon.hidden = _warn.hidden = !why;
}

- (void)show:(NSUInteger)page {
    for (NSView *v in _holder.subviews.copy) [v removeFromSuperview];
    fill(_holder, _pages[page][2], 0);
    if (![manager_get(@"settings_page") isEqualToString:_pages[page][0]])
        manager_set(@"settings_page", _pages[page][0]);
}

/* A page of tabs: (title, form) pairs */
static NSView *tabs(NSArray<NSArray *> *items) {
    NSTabView *t = [NSTabView new];
    for (NSArray *it in items) {
        NSTabViewItem *ti = [[NSTabViewItem alloc] initWithIdentifier:it[0]];
        ti.label = it[0];
        ti.view = scroll_of(it[1], 14);
        [t addTabViewItem:ti];
    }
    NSView *v = [NSView new];
    fill(v, t, 14);
    return v;
}

/* ── General ── */

- (NSView *)general {
    __weak GemuSettings *ws = self;
    GemuVm *vm = _vm;
    const MachineType *t = vm.t;
    NSMutableArray *pages = [NSMutableArray array];

    /* Basic */
    NSStackView *f = vstack(10);
    form_row(f, @"Name:", field(vm.name, @"", ^(NSString *v) {
        if (trimmed(v).length) vm.name = trimmed(v);      /* keep the old one until there is a new one */
    }), nil);
    NSTextField *desc = para(str(t->desc));
    desc.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    form_row(f, @"Machine:", desc, nil);
    form_under(f, note(type_subtitle(t)));
    if (t->status[0]) {
        NSTextField *s = text(@"");
        s.attributedStringValue = status_text(t->status);
        form_row(f, @"Emulation:", s, nil);
    }
    if (t->long_desc[0]) form_row(f, @"Description:", para(str(t->long_desc)), nil);
    [pages addObject:@[ @"Basic", f ]];

    /* ROMs */
    if (has_known_roms(t)) {
        f = vstack(10);
        _romFolder = text(@"");
        _romFolder.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [_romFolder setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
        NSButton *choose = button(@"Choose…", ^(id s) { (void)s; [ws chooseRoms]; });
        form_row(f, @"Folder:", hstack(8, @[ _romFolder, choose ]), _romFolder);
        _romSummary = note(@"");
        form_under(f, _romSummary);
        _romList = vstack(4);
        [_romList setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
        form_row(f, @"Known ROMs:", _romList, _romList);
        [self showRoms];
        [pages addObject:@[ @"ROMs", f ]];
    }

    /* Features: how it runs, and the machine's -M settings */
    f = vstack(10);
    bool jit = type_has_jit(t);
    NSPopUpButton *accel = popup(jit ? @[ @[ @"", @"JIT recompiler (default)" ], @[ @"interpreter", @"Interpreter" ] ]
                                     : @[ @[ @"", @"Interpreter" ] ],
                                 vm.accel, ^(NSString *v) { vm.accel = v; [ws changed]; });
    accel.enabled = accel.numberOfItems > 1;
    form_row(f, @"Execution engine:", accel, nil);
    const FamilyInfo *fi = family_info(t->family);
    form_under(f, note(jit
        ? @"The JIT translates the machine’s code to the Mac’s own and is much faster; the interpreter runs "
           "one instruction at a time, which is handy for debugging."
        : fi && fi->jit ? @"This machine also has a JIT, but only for Intel Macs so far."
                        : @"This machine’s processor runs in the interpreter."));
    const GemuOptionDef *sets[MAX_SETTINGS];
    int n = machine_settings(t->name, sets);
    for (int i = 0; i < n; i++) {
        if (i == 0) {
            NSTextField *h = text(@"Machine settings");
            h.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
            [f setCustomSpacing:18 afterView:f.arrangedSubviews.lastObject];
            form_under(f, h);
        }
        [self setting:sets[i] in:f];
    }
    [pages addObject:@[ @"Features", f ]];

    /* Advanced */
    f = vstack(10);
    NSMutableArray *disp = [@[ @[ @"", @"Machine default" ], @[ @"mac", @"SDL window with macOS integrations" ],
                               @[ @"sdl", @"SDL window" ] ] mutableCopy];
#ifdef GEMU_GTK
    [disp addObject:@[ @"gtk", @"GTK window" ]];
#endif
    [disp addObject:@[ @"none", @"None (headless)" ]];
    form_row(f, @"Display:", popup(disp, vm.display, ^(NSString *v) { vm.display = v; [ws changed]; }), nil);
    form_row(f, @"Extra arguments:", field(vm.extra, @"e.g. -monitor stdio -scale 2", ^(NSString *v) {
        vm.extra = or_nil(v);
        [ws changed];
    }), nil);
    form_under(f, note(@"Anything else to pass to gemu, as you would type it. It goes after the options the "
                        "other pages make."));
    [pages addObject:@[ @"Advanced", f ]];
    return tabs(pages);
}

/* One of the machine's own settings, as its kind wants.  It is kept only
 * when it isn't the default. */
- (void)setting:(const GemuOptionDef *)o in:(NSStackView *)f {
    __weak GemuSettings *ws = self;
    GemuVm *vm = _vm;
    NSString *key = str(o->name), *def = str(setting_default(o)), *v = vm.features[key];
    void (^set)(NSString *) = ^(NSString *nv) {
        vm.features[key] = !nv.length || [nv isEqualToString:def] ? nil : nv;
        [ws changed];
    };
    if (o->kind == GEMU_OPT_BOOL) {
        BOOL on = [@[ @"on", @"yes", @"true", @"1" ] containsObject:v ?: def];
        NSButton *c = check(str(o->desc), on, ^(BOOL now) { set(now ? @"on" : @"off"); });
        c.toolTip = key;
        form_under(f, c);
        return;
    }
    NSView *w, *base = nil;
    if (o->kind == GEMU_OPT_CHOICE) {
        NSMutableArray *items = [NSMutableArray array];
        for (int k = 0; o->choices && o->choices[k]; k++) {
            NSString *c = str(o->choices[k]);
            [items addObject:@[ c, [c isEqualToString:def] ? [c stringByAppendingString:@" (default)"] : c ]];
        }
        w = popup(items, v ?: def, set);
    } else if (o->kind == GEMU_OPT_INT) {
        bool any = !o->min && !o->max;
        GemuNumber *num = number(any ? -2147483648.0 : (double)o->min, any ? 2147483647.0 : (double)o->max,
                                 (v ?: def).doubleValue, nil,
                                 ^(double nv) { set([NSString stringWithFormat:@"%.0f", nv]); });
        w = num;
        base = num.field;
    } else {
        w = field(v, def, set);
    }
    w.toolTip = key;
    NSTextField *l = form_row(f, [str(o->desc) stringByAppendingString:@":"], w, base);
    l.toolTip = [NSString stringWithFormat:@"%s (%@)", o->desc, key];
}

- (void)chooseRoms {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.message = @"Choose the folder that holds this machine’s ROMs.";
    p.canChooseFiles = NO;
    p.canChooseDirectories = YES;
    if (_vm.romDir) p.directoryURL = [NSURL fileURLWithPath:_vm.romDir isDirectory:YES];
    __weak GemuSettings *ws = self;
    [p beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
        if (r == NSModalResponseOK) [ws useRoms:p.URL.path];
    }];
}

- (void)useRoms:(NSString *)dir {
    _vm.romDir = dir;
    /* new machines look next to this one: .../roms/kim1 -> .../roms */
    NSString *base = dir.lastPathComponent;
    BOOL own = [base isEqualToString:str(_vm.t->name)] || (_vm.t->alias[0] && [base isEqualToString:str(_vm.t->alias)]);
    manager_set(@"rom_root", own ? dir.stringByDeletingLastPathComponent : dir);
    [self showRoms];
    [self changed];
}

- (void)showRoms {
    _romFolder.stringValue = _vm.romDir ? _vm.romDir.stringByAbbreviatingWithTildeInPath : @"Not set";
    _romFolder.textColor = _vm.romDir ? NSColor.labelColor : NSColor.secondaryLabelColor;
    _romFolder.toolTip = _vm.romDir;
    int idx[MAX_MACHINE_ROMS];
    int n = type_roms(_vm.t, idx, MAX_MACHINE_ROMS);
    NSArray<NSString *> *found = scan_rom_dir(_vm.romDir, _vm.t);
    int hits = count_found(found);
    for (NSView *v in _romList.arrangedSubviews.copy) [v removeFromSuperview];
    for (int i = 0; i < n; i++) {
        const KnownRom *r = &roms[idx[i]];
        BOOL have = found[i].length > 0;
        NSImageView *mark = image_view(symbol(have ? @"checkmark.circle.fill" : @"xmark.circle.fill", 12,
                                              NSFontWeightRegular));
        mark.contentTintColor = have ? NSColor.systemGreenColor : NSColor.systemRedColor;
        NSMutableString *extra = [NSMutableString string];
        if (r->region) [extra appendFormat:@"  %s", r->region];
        if (have && ![found[i] isEqualToString:str(r->label)]) [extra appendFormat:@"  ·  found as %@", found[i]];
        NSMutableAttributedString *s = [[NSMutableAttributedString alloc] initWithString:str(r->label) attributes:@{
            NSFontAttributeName: [NSFont systemFontOfSize:NSFont.systemFontSize],
            NSForegroundColorAttributeName: NSColor.labelColor }];
        [s appendAttributedString:[[NSAttributedString alloc] initWithString:extra attributes:@{
            NSFontAttributeName: [NSFont systemFontOfSize:NSFont.smallSystemFontSize],
            NSForegroundColorAttributeName: NSColor.secondaryLabelColor }]];
        NSTextField *l = text(@"");
        l.attributedStringValue = s;
        l.toolTip = [NSString stringWithFormat:@"SHA-256 %s", r->sha256];
        NSStackView *row = hstack(6, @[ mark, l ]);
        [_romList addArrangedSubview:row];
    }
    _romSummary.stringValue =
        !_vm.romDir ? @"Choose the folder that holds this machine’s ROMs. They are recognised by their contents, "
                       "so the file names don’t matter."
        : !hits     ? @"None of this machine’s ROMs are in that folder."
        : hits == n ? [NSString stringWithFormat:@"All %d found.", n]
                    : [NSString stringWithFormat:@"%d of %d found. Some machines need only one of them "
                                                  "(e.g. one BIOS version).", hits, n];
}

/* ── System ── */

- (NSView *)system {
    __weak GemuSettings *ws = self;
    GemuVm *vm = _vm;
    const MachineType *t = vm.t;

    /* Motherboard */
    NSStackView *mb = vstack(10);
    uint64_t unit = type_ram_unit(t), def = size_parse(t->ram, unit);
    if (type_ram_settable(t)) {
        uint64_t lo = size_parse(t->ram_min, unit), hi = size_parse(t->ram_max, unit);
        if (!lo) lo = 1024;
        uint64_t cur = vm.ram ? size_parse(vm.ram.UTF8String, unit) : def;
        if (!cur) cur = def ? def : lo;
        uint64_t shown = hi >= (16ull << 20) ? 1ull << 20 : 1024;       /* the field's unit: MB or KB */
        void (^set)(uint64_t) = ^(uint64_t bytes) {
            vm.ram = bytes == def ? nil : size_arg(bytes);
            [ws changed];
        };
        NSSlider *slider = [NSSlider new];                             /* goes by powers of two */
        slider.minValue = ceil(log2((double)lo));
        slider.maxValue = MAX(slider.minValue, floor(log2((double)hi)));
        slider.numberOfTickMarks = (NSInteger)(slider.maxValue - slider.minValue) + 1;
        slider.doubleValue = log2((double)cur);
        [slider setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
        __weak NSSlider *wsl = slider;
        GemuNumber *num = number((double)(lo / shown), (double)(hi / shown), (double)(cur / shown),
                                 shown == 1024 ? @"KB" : @"MB", ^(double v) {
            uint64_t bytes = (uint64_t)v * shown;
            wsl.doubleValue = bytes ? log2((double)bytes) : 0;
            set(bytes);
        });
        on_action(slider, ^(NSSlider *s) {
            uint64_t bytes = 1ull << (int)(s.doubleValue + 0.5);
            num.value = (double)(bytes / shown);
            set(bytes);
        });
        form_row(mb, @"Base memory:", hstack(12, @[ slider, num ]), num.field);
        form_under(mb, note([NSString stringWithFormat:@"From %@ to %@. The machine’s standard is %@.",
                             size_human(lo), size_human(hi), size_human(def)]));
    } else if (t->ram[0]) {
        form_row(mb, @"Base memory:", text([size_human(def) stringByAppendingString:@" (fixed)"]), nil);
    }
    if (t->chipset[0]) form_row(mb, @"Chipset:", text(str(t->chipset)), nil);
    if (!mb.arrangedSubviews.count)
        add_wide(mb, note(@"Nothing to set on this machine’s motherboard: its memory and chips are fixed."));

    /* Processor */
    NSStackView *pr = vstack(10);
    NSMutableArray *list = [NSMutableArray array];
    if (t->cpu[0]) [list addObject:@[ @"", [NSString stringWithFormat:@"%s (default)", cpu_desc(t->cpu)] ]];
    for (int i = 0; i < N_CPUS; i++)
        if (strcmp(cpus[i].family, t->family) == 0 && strcmp(cpus[i].id, t->cpu) != 0)
            [list addObject:@[ str(cpus[i].id), str(cpus[i].desc) ]];
    if (!list.count) [list addObject:@[ @"", @"Built in" ]];
    NSPopUpButton *cpu = popup(list, vm.cpu, ^(NSString *v) { vm.cpu = v; [ws changed]; });
    cpu.enabled = cpu.numberOfItems > 1;
    form_row(pr, @"Processor:", cpu, nil);
    if (list.count > 1)
        form_under(pr, note(@"Software written for the machine expects its own processor; another one is mostly "
                             "useful for testing."));
    if (strcmp(t->family, "ia64") == 0) {
        GemuNumber *num = number(1, MAX_CPU_COUNT, MAX(1, vm.cpuCount), nil, ^(double v) { vm.cpuCount = (int)v; });
        form_row(pr, @"Processors:", num, num.field);
        form_under(pr, note(@"Only one processor is emulated so far; this is kept for when SMP arrives and isn’t "
                             "passed to the machine yet."));
    }
    return tabs(@[ @[ @"Motherboard", mb ], @[ @"Processor", pr ] ]);
}

/* ── Storage ── */

- (NSView *)storage {
    Slot slots[MAX_SLOTS];
    if (!type_slots(_vm.t, slots)) {
        NSStackView *f = vstack(10);
        add_wide(f, note(@"This machine has no drives or slots: its software is in its ROMs."));
        return scroll_of(f, 20);
    }
    _drives = [NSOutlineView new];
    one_column(_drives);
    _drives.outlineTableColumn = _drives.tableColumns[0];
    _drives.indentationPerLevel = 8;
    _drives.allowsEmptySelection = NO;
    _drives.dataSource = self;
    _drives.delegate = self;
    NSScrollView *list = list_of(_drives);
    _driveInfo = [NSView new];
    NSView *v = [NSView new];
    for (NSView *x in @[ list, _driveInfo ]) {
        x.translatesAutoresizingMaskIntoConstraints = NO;
        [v addSubview:x];
    }
    [NSLayoutConstraint activateConstraints:@[
        [list.leadingAnchor constraintEqualToAnchor:v.leadingAnchor constant:16],
        [list.topAnchor constraintEqualToAnchor:v.topAnchor constant:16],
        [list.bottomAnchor constraintEqualToAnchor:v.bottomAnchor constant:-16],
        [list.widthAnchor constraintEqualToConstant:230],
        [_driveInfo.leadingAnchor constraintEqualToAnchor:list.trailingAnchor],
        [_driveInfo.trailingAnchor constraintEqualToAnchor:v.trailingAnchor],
        [_driveInfo.topAnchor constraintEqualToAnchor:v.topAnchor],
        [_driveInfo.bottomAnchor constraintEqualToAnchor:v.bottomAnchor],
    ]];
    [self fillDrives];
    return v;
}

- (int)slot {
    id it = _drives.selectedRow >= 0 ? [_drives itemAtRow:_drives.selectedRow] : nil;
    return [it isKindOfClass:NSNumber.class] ? [it intValue] : -1;
}

/* The list: controllers, and the drives on each with what's in them. */
- (void)fillDrives {
    if (!_drives) return;
    int keep = MAX(0, self.slot);
    _controllers = [NSMutableArray array];
    _onController = [NSMutableDictionary dictionary];
    Slot slots[MAX_SLOTS];
    int n = type_slots(_vm.t, slots);
    for (int i = 0; i < n; i++) {
        NSString *c = slots[i].need[0] ? device_desc(str(slots[i].need)) : str(slots[i].info->controller);
        if (!_onController[c]) {
            [_controllers addObject:c];
            _onController[c] = [NSMutableArray array];
        }
        [_onController[c] addObject:@(i)];
    }
    [_drives reloadData];
    [_drives expandItem:nil expandChildren:YES];
    NSInteger row = [_drives rowForItem:@(keep)];
    if (row >= 0) [_drives selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];
    [self showDrive];
}

/* The right side: the selected drive's image and what it is. */
- (void)showDrive {
    for (NSView *v in _driveInfo.subviews.copy) [v removeFromSuperview];
    Slot slots[MAX_SLOTS];
    int n = type_slots(_vm.t, slots), slot = self.slot;
    if (slot < 0 || slot >= n) return;
    const SlotInfo *info = slots[slot].info;
    NSString *need = str(slots[slot].need), *path = _vm.media[str(info->key)];
    __weak GemuSettings *ws = self;

    NSStackView *f = vstack(10);
    const CGFloat col = 64;
#define ROW(label, w, base) add_row(f, label, w, base, col, NSTextAlignmentRight)
    NSTextField *title = text(str(info->label));
    title.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    ROW(@"Drive:", title, nil);
    if (info->where[0] && !need.length) ROW(@"Position:", text(str(info->where)), nil);
    NSTextField *file = text(path ? path.lastPathComponent : info->disk ? @"No disk attached" : @"Empty");
    file.lineBreakMode = NSLineBreakByTruncatingMiddle;
    if (!path) file.textColor = NSColor.secondaryLabelColor;
    ROW(@"Image:", file, nil);
    if (path) {
        struct stat st;
        BOOL there = stat(path.fileSystemRepresentation, &st) == 0;
        ROW(@"Size:", text(!there ? @"The file is missing" : !S_ISREG(st.st_mode) ? @"Not a file"
                                                           : size_human((uint64_t)st.st_size)), nil);
        ROW(@"Location:", para(path.stringByAbbreviatingWithTildeInPath), nil);
    }
    NSButton *choose = button(@"Choose…", ^(id s) { (void)s; [ws chooseImage:slot]; });
    NSButton *eject = button(info->disk ? @"Remove" : @"Eject", ^(id s) { (void)s; [ws use:nil in:slot]; });
    eject.enabled = path != nil;
    ROW(@"", hstack(8, @[ choose, eject, [NSView new] ]), nil);
    if (info->disk) ROW(@"", button(@"Create New Disk Image…", ^(id s) { (void)s; [ws createDisk:slot]; }), nil);
    if (need.length)
        ROW(@"", note([NSString stringWithFormat:[_vm.devices containsObject:need]
                       ? @"This drive is on the %@ (%@)."
                       : @"This drive is on the %@ (%@), which isn’t attached: choosing an image adds it.",
                       device_desc(need), need]), nil);
#undef ROW
    fill(_driveInfo, scroll_of(f, 16), 0);
}

/* Puts an image in a drive (nil: takes it out), and adds the device the
 * drive needs. */
- (void)use:(NSString *)path in:(int)slot {
    Slot slots[MAX_SLOTS];
    type_slots(_vm.t, slots);
    NSString *need = str(slots[slot].need);
    _vm.media[str(slots[slot].info->key)] = path;
    if (path && need.length && ![_vm.devices containsObject:need]) {
        [_vm.devices addObject:need];
        [self fillDevices];
    }
    [self fillDrives];
    [self changed];
}

- (void)chooseImage:(int)slot {
    Slot slots[MAX_SLOTS];
    type_slots(_vm.t, slots);
    const SlotInfo *info = slots[slot].info;
    NSString *path = _vm.media[str(info->key)];
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.message = [NSString stringWithFormat:@"Choose an image for %s.", info->label];
    if (path) p.directoryURL = [NSURL fileURLWithPath:path.stringByDeletingLastPathComponent isDirectory:YES];
    GemuFileFilter *filter = [GemuFileFilter new];
    NSMutableSet *exts = [NSMutableSet set];
    for (NSString *pat in [str(info->patterns) componentsSeparatedByString:@";"])
        [exts addObject:pat.pathExtension.lowercaseString];
    filter.extensions = exts;
    p.delegate = filter;
    NSPopUpButton *show = popup(@[ @[ @"", str(info->what) ], @[ @"all", @"All files" ] ], nil, ^(NSString *v) {
        filter.all = v != nil;
        [p validateVisibleColumns];
    });
    NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 360, 44)];
    NSStackView *row = hstack(8, @[ [NSTextField labelWithString:@"Show:"], show ]);
    row.translatesAutoresizingMaskIntoConstraints = NO;
    [acc addSubview:row];
    [row.centerXAnchor constraintEqualToAnchor:acc.centerXAnchor].active = YES;
    [row.centerYAnchor constraintEqualToAnchor:acc.centerYAnchor].active = YES;
    p.accessoryView = acc;
    p.accessoryViewDisclosed = YES;
    __weak GemuSettings *ws = self;
    [p beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
        (void)filter;                                     /* the panel doesn't keep its delegate */
        if (r == NSModalResponseOK) [ws use:p.URL.path in:slot];
    }];
}

/* An empty raw disk image, put in the drive. */
- (void)createDisk:(int)slot {
    Slot slots[MAX_SLOTS];
    type_slots(_vm.t, slots);
    NSString *need = str(slots[slot].need);
    NSSavePanel *p = [NSSavePanel savePanel];
    p.title = @"Create a Hard Disk Image";
    p.message = @"Create an empty hard disk image.";
    p.prompt = @"Create";
    p.nameFieldStringValue = [_vm.ident stringByAppendingString:@".img"];

    NSMutableArray *presets = [NSMutableArray array];     /* a controller that knows only some sizes */
    for (int i = 0; i < N_DISK_PRESETS; i++)
        if ([need isEqualToString:str(disk_presets[i].device)])
            [presets addObject:@[ @(disk_presets[i].bytes).stringValue, str(disk_presets[i].label) ]];
    NSPopUpButton *preset = presets.count ? popup(presets, presets[presets.count > 1][0], nil) : nil;
    GemuNumber *mb = preset ? nil : number(1, 2 << 20, 8192, @"MB", nil);
    NSStackView *row = hstack(8, @[ [NSTextField labelWithString:@"Size:"], preset ?: mb ]);
    NSTextField *why = [NSTextField labelWithString:preset
        ? [NSString stringWithFormat:@"The drive types the %@ knows.", device_desc(need)]
        : @"The file takes no space until it is written to."];
    why.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    why.textColor = NSColor.secondaryLabelColor;
    NSStackView *v = vstack(6);
    v.alignment = NSLayoutAttributeCenterX;
    [v addArrangedSubview:row];
    [v addArrangedSubview:why];
    v.translatesAutoresizingMaskIntoConstraints = NO;
    NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 420, 72)];
    [acc addSubview:v];
    [v.centerXAnchor constraintEqualToAnchor:acc.centerXAnchor].active = YES;
    [v.centerYAnchor constraintEqualToAnchor:acc.centerYAnchor].active = YES;
    p.accessoryView = acc;
    __weak GemuSettings *ws = self;
    [p beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
        if (r != NSModalResponseOK) return;
        uint64_t bytes = preset ? (uint64_t)[preset.selectedItem.representedObject longLongValue]
                                : (uint64_t)mb.value << 20;
        [ws makeDisk:p.URL.path size:bytes for:slot];
    }];
}

- (void)makeDisk:(NSString *)path size:(uint64_t)bytes for:(int)slot {
    int fd = open(path.fileSystemRepresentation, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int bad = fd < 0 || ftruncate(fd, (off_t)bytes) != 0 ? errno : 0;
    if (fd >= 0 && close(fd) != 0 && !bad) bad = errno;
    if (!bad) { [self use:path in:slot]; return; }
    NSString *why = [NSString stringWithFormat:@"%@: %s", path, strerror(bad)];
    dispatch_async(dispatch_get_main_queue(), ^{             /* once the panel's sheet is gone */
        show_alert(self.window, NSAlertStyleWarning, @"Could not create the disk image", why);
    });
}

- (NSInteger)outlineView:(NSOutlineView *)o numberOfChildrenOfItem:(id)item {
    (void)o;
    return item ? _onController[item].count : _controllers.count;
}
- (id)outlineView:(NSOutlineView *)o child:(NSInteger)i ofItem:(id)item {
    (void)o;
    return item ? _onController[item][i] : _controllers[i];
}
- (BOOL)outlineView:(NSOutlineView *)o isItemExpandable:(id)item {
    (void)o;
    return [item isKindOfClass:NSString.class];
}
- (BOOL)outlineView:(NSOutlineView *)o shouldShowOutlineCellForItem:(id)item { (void)o; (void)item; return NO; }
- (BOOL)outlineView:(NSOutlineView *)o shouldCollapseItem:(id)item { (void)o; (void)item; return NO; }
- (BOOL)outlineView:(NSOutlineView *)o shouldSelectItem:(id)item {
    (void)o;
    return [item isKindOfClass:NSNumber.class];
}
- (CGFloat)outlineView:(NSOutlineView *)o heightOfRowByItem:(id)item {
    (void)o;
    return [item isKindOfClass:NSString.class] ? 24 : 42;
}
- (NSView *)outlineView:(NSOutlineView *)o viewForTableColumn:(NSTableColumn *)c item:(id)item {
    (void)o; (void)c;
    if ([item isKindOfClass:NSString.class]) {
        NSTextField *l = text(item);
        l.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightSemibold];
        l.textColor = NSColor.secondaryLabelColor;
        l.toolTip = item;
        return text_cell(l);
    }
    Slot slots[MAX_SLOTS];
    type_slots(_vm.t, slots);
    const SlotInfo *info = slots[[item intValue]].info;
    NSString *path = _vm.media[str(info->key)];
    return two_line_cell(tile(symbol_for(info->icon), path ? NSColor.systemOrangeColor : NSColor.systemGrayColor, 28),
                         str(info->label), path.lastPathComponent ?: @"Empty", NO);
}
- (void)outlineViewSelectionDidChange:(NSNotification *)n { (void)n; [self showDrive]; }

/* ── Audio ── */

- (NSView *)audio {
    __weak GemuSettings *ws = self;
    GemuVm *vm = _vm;
    const MachineType *t = vm.t;
    NSStackView *f = vstack(10);
    if (!type_has_audio(t)) {
        add_wide(f, note(@"This machine has no sound hardware GEMU can set up."));
        return scroll_of(f, 20);
    }
    BOOL on = ![vm.sound isEqualToString:@"none"];
    bool has_default = t->soundhw[0] && strcmp(t->soundhw, "none") != 0;
    NSMutableArray *items = [NSMutableArray array];
    if (has_default) [items addObject:@[ @"", [sound_label(str(t->soundhw)) stringByAppendingString:@" (default)"] ]];
    const GemuDevDesc3 *opts[16];
    int n = type_sound(t, opts, 16);
    for (int i = 0; i < n; i++)
        if (!(has_default && strcmp(opts[i]->name, t->soundhw) == 0))
            [items addObject:@[ str(opts[i]->name), strip_status(opts[i]->desc) ]];
    /* a machine with no sound of its own is silent until one is chosen */
    if (!has_default) [items insertObject:@[ @"", @"None" ] atIndex:0];
    NSPopUpButton *which = popup(items, on ? vm.sound : nil, ^(NSString *v) { vm.sound = v; [ws changed]; });
    which.enabled = on;
    form_under(f, check(@"Enable Audio", on, ^(BOOL now) {
        which.enabled = now;
        vm.sound = now ? or_nil(which.selectedItem.representedObject) : @"none";
        [ws changed];
    }));
    form_row(f, @"Audio controller:", which, nil);
    return scroll_of(f, 20);
}

/* ── Network ── */

- (NSView *)network {
    __weak GemuSettings *ws = self;
    GemuVm *vm = _vm;
    const GemuDevDesc3 *nics[8];
    int n = type_nics(vm.t, nics, 8);
    NSStackView *f = vstack(10);
    if (!n) {
        add_wide(f, note(@"This machine has no network adapter."));
        return scroll_of(f, 20);
    }
    NSMutableArray *attach = [@[ @[ @"", @"NAT" ] ] mutableCopy];
    if (vm.tap) [attach addObject:@[ @"tap", @"TAP interface (Linux only)" ]];
    NSString *now_on = [vm.nicAttach isEqualToString:@"user"] ? nil : vm.nicAttach;
    NSPopUpButton *to = popup(attach, now_on, ^(NSString *v) { vm.nicAttach = v; [ws changed]; });
    NSMutableArray *models = [@[ @[ @"", [strip_status(nics[0]->desc) stringByAppendingString:@" (default)"] ] ] mutableCopy];
    for (int i = 1; i < n; i++) [models addObject:@[ str(nics[i]->name), strip_status(nics[i]->desc) ]];
    NSString *model_now = [vm.nicModel isEqualToString:str(nics[0]->name)] ? nil : vm.nicModel;
    NSPopUpButton *model = popup(models, model_now, ^(NSString *v) { vm.nicModel = v; [ws changed]; });
    NSTextField *mac = field(vm.nicMac, @"Automatic", ^(NSString *v) {
        vm.nicMac = or_nil(trimmed(v).lowercaseString);
        [ws changed];
    });
    NSButton *fresh = icon_button(@"arrow.clockwise", @"Generate a new MAC address", ^(id s) {
        (void)s;
        uint32_t r = arc4random();                         /* QEMU's prefix, as gemu's own default addresses use */
        vm.nicMac = mac.stringValue = [NSString stringWithFormat:@"52:54:00:%02x:%02x:%02x",
                                       r & 255, r >> 8 & 255, r >> 16 & 255];
        [ws changed];
    });
    NSButton *fwd = button(@"Port Forwarding…", ^(id s) { (void)s; [ws editForwards]; });
    void (^enable)(BOOL) = ^(BOOL on) {
        to.enabled = on && to.numberOfItems > 1;
        model.enabled = on && model.numberOfItems > 1;
        mac.enabled = fresh.enabled = fwd.enabled = on;
    };
    enable(!vm.nicOff);
    form_under(f, check(@"Enable Network Adapter", !vm.nicOff, ^(BOOL on) {
        vm.nicOff = !on;
        enable(on);
        [ws changed];
    }));
    form_row(f, @"Attached to:", to, nil);
    form_under(f, note(@"NAT gives the guest a private network (10.0.2.x) that reaches the outside through "
                        "the Mac."));
    form_row(f, @"Adapter type:", model, nil);
    form_row(f, @"MAC address:", hstack(6, @[ mac, fresh ]), mac);
    form_under(f, fwd);
    return scroll_of(f, 20);
}

- (void)editForwards {
    GemuForwarding *sheet = [[GemuForwarding alloc] initWithRules:_vm.forwards];
    __weak GemuForwarding *wf = sheet;
    [sheet runOn:self.window accepted:^{
        self.vm.forwards = [wf result:NULL];
        [self changed];
    }];
}

/* ── Devices ── */

- (NSView *)devicesPage {
    _attached = [NSTableView new];
    one_column(_attached);
    _attached.rowHeight = 42;
    _attached.dataSource = self;
    _attached.delegate = self;
    __weak GemuSettings *ws = self;
    _attachButtons = plus_minus(@"Add a device", @"Remove the selected device", ^(BOOL add) {
        if (add) [ws addDevice];
        else [ws removeDevice];
    });
    NSStackView *v = vstack(10);
    v.distribution = NSStackViewDistributionFill;
    NSTextField *h = text(@"Attached devices");
    h.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    [v addArrangedSubview:h];
    add_wide(v, list_of(_attached));
    [v addArrangedSubview:_attachButtons];
    if (!family_device_none(_vm.t->family) && _vm.t->devices[0])
        add_wide(v, note(@"This machine’s standard devices are built in; they can’t be taken off."));
    NSView *page = [NSView new];
    fill(page, v, 16);
    [self fillDevices];
    return page;
}

- (void)fillDevices {
    [_attached reloadData];
    [_attachButtons setEnabled:NO forSegment:1];
    [_attachButtons setEnabled:addable_devices(_vm).count > 0 forSegment:0];
}

- (BOOL)removable:(NSInteger)row {
    return row >= 0 && (family_device_none(_vm.t->family) ||
                        !is_default_device(_vm.t, _vm.devices[row].UTF8String));
}

- (void)addDevice {
    GemuAddDevice *sheet = [[GemuAddDevice alloc] initWithVm:_vm];
    __weak GemuAddDevice *wa = sheet;
    [sheet runOn:self.window accepted:^{
        if (wa.device) [self.vm.devices addObject:wa.device];
        [self fillDevices];
        [self fillDrives];
        [self changed];
    }];
}

- (void)removeDevice {
    if (![self removable:_attached.selectedRow]) return;
    [_vm.devices removeObjectAtIndex:_attached.selectedRow];
    [self fillDevices];
    [self fillDrives];
    [self changed];
}

/* The pages list and the devices list */
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { return t == _nav ? _pages.count : _vm.devices.count; }

- (NSView *)tableView:(NSTableView *)t viewForTableColumn:(NSTableColumn *)c row:(NSInteger)row {
    (void)c;
    if (t == _nav) return two_line_cell(_pages[row][1], _pages[row][0], nil, NO);
    NSString *d = _vm.devices[row];
    BOOL std = is_default_device(_vm.t, d.UTF8String);
    return two_line_cell(device_image(d), device_desc(d),
                         [NSString stringWithFormat:@"%@  ·  %@", d, std ? @"standard" : @"added"], NO);
}

- (void)tableViewSelectionDidChange:(NSNotification *)n {
    if (n.object == _nav) { if (_nav.selectedRow >= 0) [self show:_nav.selectedRow]; }
    else [_attachButtons setEnabled:[self removable:_attached.selectedRow] forSegment:1];
}
@end

/* ── Details ─────────────────────────────────────────────────────────────── */

/* A rounded panel behind a section */
@interface GemuCard : NSView
@end
@implementation GemuCard
- (void)drawRect:(NSRect)r {
    (void)r;
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 0.5, 0.5) xRadius:8 yRadius:8];
    [NSColor.controlBackgroundColor set];
    [p fill];
    [NSColor.separatorColor set];
    [p stroke];
}
@end

/* A monitor showing the machine's screen, or its name. */
@interface GemuPreview : NSView
@property (nonatomic) GemuVm *vm;
@end

@implementation GemuPreview
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    NSRect b = self.bounds;
    CGFloat w = MIN(b.size.width - 2, 230), h = w * 0.72;
    NSRect frame = NSMakeRect((b.size.width - w) / 2, (b.size.height - h) / 2, w, h);
    NSBezierPath *bezel = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(frame, 0.5, 0.5) xRadius:8 yRadius:8];
    [[NSColor colorWithWhite:0.13 alpha:1] set];
    [bezel fill];
    [[NSColor colorWithWhite:0.5 alpha:0.6] set];
    [bezel stroke];
    NSRect screen = NSInsetRect(frame, 8, 8);
    NSImage *shot = _vm.running ? _vm.shot : nil;
    if (shot) {
        [NSColor.blackColor set];
        NSRectFill(screen);
        NSSize s = shot.size;
        CGFloat k = MIN(screen.size.width / s.width, screen.size.height / s.height);
        [NSGraphicsContext currentContext].imageInterpolation = NSImageInterpolationHigh;
        [shot drawInRect:NSMakeRect(NSMidX(screen) - s.width * k / 2, NSMidY(screen) - s.height * k / 2,
                                    s.width * k, s.height * k)
                fromRect:NSZeroRect operation:NSCompositingOperationCopy fraction:1];
        return;
    }
    [[[NSGradient alloc] initWithStartingColor:[NSColor colorWithWhite:0.2 alpha:1] endingColor:NSColor.blackColor]
        drawInRect:screen angle:-60];
    NSMutableParagraphStyle *mid = [NSMutableParagraphStyle new];
    mid.alignment = NSTextAlignmentCenter;
    NSMutableAttributedString *s = [[NSMutableAttributedString alloc] initWithString:_vm.name ?: @"" attributes:@{
        NSFontAttributeName: [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: NSColor.whiteColor, NSParagraphStyleAttributeName: mid }];
    if (_vm.running)
        [s appendAttributedString:[[NSAttributedString alloc] initWithString:@"\nRunning" attributes:@{
            NSFontAttributeName: [NSFont systemFontOfSize:11],
            NSForegroundColorAttributeName: NSColor.systemGreenColor, NSParagraphStyleAttributeName: mid }]];
    NSRect in = NSInsetRect(screen, 10, 6);
    CGFloat th = MIN(in.size.height, [s boundingRectWithSize:in.size
                                                     options:NSStringDrawingUsesLineFragmentOrigin].size.height);
    [s drawWithRect:NSMakeRect(in.origin.x, NSMidY(in) - th / 2, in.size.width, th)
            options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine];
}
@end

static NSString *display_name(NSString *d) {
    if (!d) return @"Machine default";
    if ([d isEqualToString:@"mac"]) return @"SDL window with macOS integrations";
    if ([d isEqualToString:@"sdl"]) return @"SDL window";
    if ([d isEqualToString:@"gtk"]) return @"GTK window";
    if ([d isEqualToString:@"none"]) return @"None (headless)";
    return d;
}

/* A titled card; its rows go in the stack returned. */
static NSStackView *section(NSStackView *parent, NSString *icon, NSString *title) {
    GemuCard *card = [GemuCard new];
    NSImageView *im = image_view(symbol(icon, 13, NSFontWeightMedium));
    im.contentTintColor = NSColor.controlAccentColor;
    NSTextField *l = text(title);
    l.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    NSStackView *all = vstack(8), *rows = vstack(4);
    [all addArrangedSubview:hstack(6, @[ im, l ])];
    add_wide(all, rows);
    /* at the top of the card, which can be taller: General is as tall as Preview */
    all.translatesAutoresizingMaskIntoConstraints = NO;
    [card addSubview:all];
    NSLayoutConstraint *snug = [all.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-12];
    snug.priority = NSLayoutPriorityDefaultLow - 50;         /* before its contents stretch */
    [NSLayoutConstraint activateConstraints:@[
        [all.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:12],
        [all.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-12],
        [all.topAnchor constraintEqualToAnchor:card.topAnchor constant:12],
        [all.bottomAnchor constraintLessThanOrEqualToAnchor:card.bottomAnchor constant:-12],
        snug,
    ]];
    add_wide(parent, card);
    return rows;
}

static NSTextField *detail(NSStackView *rows, NSString *key, NSString *value) {
    NSTextField *v = para(value);
    if (!key) { add_wide(rows, v); return v; }
    add_row(rows, key, v, nil, 120, NSTextAlignmentLeft).textColor = NSColor.secondaryLabelColor;
    return v;
}

/* What the machine is and how it is set up, down to the command line it adds
 * up to.  Read-only; Settings changes it. */
static NSView *details_view(GemuVm *vm, GemuPreview *preview) {
    const MachineType *t = vm.t;
    const FamilyInfo *fi = family_info(t->family);
    NSStackView *page = vstack(12);

    /* General (+ ROMs) beside the preview */
    NSStackView *left = vstack(0), *right = vstack(0);
    NSStackView *g = section(left, @"desktopcomputer", @"General");
    detail(g, @"Name", vm.name);
    detail(g, @"Machine", str(t->desc));
    detail(g, @"Type", [NSString stringWithFormat:@"%s (%s)", t->name, fi ? fi->label : t->family]);
    if (t->status[0]) detail(g, @"Emulation", @"").attributedStringValue = status_text(t->status);
    if (t->alias[0]) detail(g, @"Variant of", str(t->alias));
    if (has_known_roms(t)) {
        NSArray *found = scan_rom_dir(vm.romDir, t);
        int hits = count_found(found), total = (int)found.count;
        detail(g, @"ROM folder", vm.romDir ? vm.romDir.stringByAbbreviatingWithTildeInPath : @"Not set");
        detail(g, @"ROMs found", hits == total ? [NSString stringWithFormat:@"All %d known ROMs", total]
                                               : [NSString stringWithFormat:@"%d of %d known ROMs", hits, total]);
    }
    NSStackView *p = section(right, @"display", @"Preview");
    preview.vm = vm;
    preview.accessibilityLabel = @"Preview";
    [preview.widthAnchor constraintEqualToConstant:232].active = YES;
    [preview.heightAnchor constraintEqualToConstant:168].active = YES;
    [p addArrangedSubview:preview];
    NSView *top = [NSView new];
    for (NSView *v in @[ left, right ]) {
        v.translatesAutoresizingMaskIntoConstraints = NO;
        [top addSubview:v];
        [v.topAnchor constraintEqualToAnchor:top.topAnchor].active = YES;
        [v.bottomAnchor constraintLessThanOrEqualToAnchor:top.bottomAnchor].active = YES;
    }
    NSView *lcard = left.arrangedSubviews[0], *rcard = right.arrangedSubviews[0];
    NSLayoutConstraint *h = [top.heightAnchor constraintEqualToConstant:0];
    h.priority = NSLayoutPriorityDefaultLow;
    [NSLayoutConstraint activateConstraints:@[
        [left.leadingAnchor constraintEqualToAnchor:top.leadingAnchor],
        [right.leadingAnchor constraintEqualToAnchor:left.trailingAnchor constant:12],
        [right.trailingAnchor constraintEqualToAnchor:top.trailingAnchor],
        [right.widthAnchor constraintEqualToConstant:256],
        [lcard.heightAnchor constraintGreaterThanOrEqualToAnchor:rcard.heightAnchor],
        h,
    ]];
    add_wide(page, top);

    /* System */
    NSStackView *s = section(page, @"cpu", @"System");
    if (t->ram[0] || vm.ram)
        detail(s, @"Base memory", size_human(size_parse(vm.ram ? vm.ram.UTF8String : t->ram, type_ram_unit(t))));
    const char *cpu = vm.cpu ? vm.cpu.UTF8String : t->cpu;
    if (cpu[0])
        detail(s, @"Processor", vm.cpuCount > 1
               ? [NSString stringWithFormat:@"%s (%d configured, 1 emulated)", cpu_desc(cpu), vm.cpuCount]
               : str(cpu_desc(cpu)));
    detail(s, @"Execution engine", type_has_jit(t) && !vm.accel ? @"JIT recompiler" : @"Interpreter");
    if (t->chipset[0]) detail(s, @"Chipset", str(t->chipset));
    if (vm.features.count) {
        NSString *m = machine_arg(vm);
        NSUInteger comma = [m rangeOfString:@","].location;
        if (comma != NSNotFound) detail(s, @"Settings changed", [m substringFromIndex:comma + 1]);
    }

    /* Storage */
    Slot slots[MAX_SLOTS];
    int n = type_slots(t, slots);
    NSStackView *st = n ? section(page, @"internaldrive", @"Storage") : nil;
    for (int i = 0; i < n; i++) {
        NSString *path = vm.media[str(slots[i].info->key)];
        detail(st, str(slots[i].info->label), path.lastPathComponent ?: @"Empty").toolTip = path;
    }

    /* Audio */
    NSStackView *a = section(page, @"speaker.wave.2", @"Audio");
    BOOL silent = !type_has_audio(t) || (!vm.sound && (!t->soundhw[0] || strcmp(t->soundhw, "none") == 0));
    detail(a, @"Controller", silent ? @"None" : [vm.sound isEqualToString:@"none"] ? @"Disabled"
                             : sound_label(vm.sound ?: str(t->soundhw)));

    /* Network */
    const GemuDevDesc3 *nics[8];
    n = type_nics(t, nics, 8);
    if (n) {
        const GemuDevDesc3 *model = nics[0];
        for (int i = 0; i < n; i++)
            if ([vm.nicModel isEqualToString:str(nics[i]->name)]) model = nics[i];
        NSString *how = vm.tap ? [NSString stringWithFormat:@"TAP interface %@", vm.nicIfname ?: @""]
                               : vm.forwards.count ? @"NAT, port forwarding" : @"NAT";
        detail(section(page, @"network", @"Network"), @"Adapter 1",
               vm.nicOff ? @"Disabled" : [NSString stringWithFormat:@"%@ (%@)", strip_status(model->desc), trimmed(how)]);
    }

    /* Devices */
    NSMutableArray *names = [NSMutableArray array];
    for (NSString *d in vm.devices) [names addObject:device_desc(d)];
    detail(section(page, @"gamecontroller", @"Devices"), @"Attached",
           names.count ? [names componentsJoinedByString:@"\n"] : @"None");

    /* Display / options */
    NSStackView *o = section(page, @"macwindow", @"Display");
    detail(o, @"Display", display_name(vm.display));
    detail(o, @"Extra arguments", vm.extra ?: @"None");

    /* Command line */
    NSString *why = nil;
    NSArray *argv = build_argv(vm, &why);
    NSTextField *cl = detail(section(page, @"terminal", @"Command Line"), nil, argv ? shell_join(argv) : why);
    if (argv) cl.font = [NSFont monospacedSystemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightRegular];

    /* Description */
    if (t->long_desc[0]) detail(section(page, @"info.circle", @"Description"), nil, str(t->long_desc));
    return scroll_of(page, 16);
}

/* ── Running machines ────────────────────────────────────────────────────── */

#define ERR_KEEP  8192
#define ERR_LINES 15                                       /* of those, in the alert */

/* One machine the manager started. */
@interface GemuChild : NSObject
@property GemuVm *vm;
@property NSMutableData *err;                              /* the last ERR_KEEP bytes of its stderr */
@property NSMutableData *frames;
@property int errFd;
@property dispatch_source_t errSrc, prvSrc, exitSrc;
@property (copy) void (^drew)(GemuVm *vm);
@property (copy) void (^exited)(GemuChild *c, int status);
@end

@implementation GemuChild

/* Starts argv; nil and a reason if it can't. */
+ (GemuChild *)start:(NSArray<NSString *> *)argv vm:(GemuVm *)vm error:(int *)bad {
    /* it runs in its family's core (gemu-core-FAMILY), found as gemu finds it */
    const char *core = family_core(vm.t->family);
    if (!core) { *bad = ENOENT; return nil; }
    int err[2], prv[2];
    if (pipe(err) != 0) { *bad = errno; return nil; }
    if (pipe(prv) != 0) { *bad = errno; close(err[0]); close(err[1]); return nil; }

    /* it inherits stdin and stdout, so -monitor stdio works from a terminal;
     * the screen for the preview comes back on fd 3 (GEMU_PREVIEW_FD), and
     * nothing else of ours stays open in it */
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
    posix_spawn_file_actions_addinherit_np(&fa, 0);
    posix_spawn_file_actions_addinherit_np(&fa, 1);
    posix_spawn_file_actions_adddup2(&fa, err[1], 2);
    posix_spawn_file_actions_adddup2(&fa, prv[1], 3);

    NSMutableArray<NSString *> *env = [NSMutableArray arrayWithObject:@"GEMU_PREVIEW_FD=3"];
    for (char **e = environ; *e; e++)
        if (strncmp(*e, "GEMU_PREVIEW_FD=", 16) != 0 && str(*e).length) [env addObject:str(*e)];
    const char **cargv = calloc(argv.count + 1, sizeof *cargv), **cenv = calloc(env.count + 1, sizeof *cenv);
    for (NSUInteger i = 0; i < argv.count; i++) cargv[i] = argv[i].fileSystemRepresentation;
    for (NSUInteger i = 0; i < env.count; i++) cenv[i] = env[i].UTF8String;
    cargv[0] = core;
    pid_t pid = 0;
    *bad = posix_spawn(&pid, cargv[0], &fa, &at, (char *const *)cargv, (char *const *)cenv);
    free(cargv);
    free(cenv);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(err[1]);
    close(prv[1]);
    if (*bad) { close(err[0]); close(prv[0]); return nil; }

    GemuChild *c = [GemuChild new];
    c.vm = vm;
    c.err = [NSMutableData data];
    c.frames = [NSMutableData data];
    c.errFd = err[0];
    vm.pid = pid;
    [c watch:pid preview:prv[0]];
    return c;
}

- (void)watch:(pid_t)pid preview:(int)prv {
    dispatch_queue_t q = dispatch_get_main_queue();
    fcntl(_errFd, F_SETFL, O_NONBLOCK);
    fcntl(prv, F_SETFL, O_NONBLOCK);
    __weak GemuChild *w = self;
    _errSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)_errFd, 0, q);
    dispatch_source_set_event_handler(_errSrc, ^{ [w readErrors]; });
    int efd = _errFd;
    dispatch_source_set_cancel_handler(_errSrc, ^{ close(efd); });
    _prvSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)prv, 0, q);
    dispatch_source_set_event_handler(_prvSrc, ^{ [w readFrames:prv]; });
    dispatch_source_set_cancel_handler(_prvSrc, ^{ close(prv); });
    _exitSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)pid, DISPATCH_PROC_EXIT, q);
    dispatch_source_set_event_handler(_exitSrc, ^{ [w reap:pid]; });
    dispatch_resume(_errSrc);
    dispatch_resume(_prvSrc);
    dispatch_resume(_exitSrc);
}

/* Passes its stderr through, and keeps the end of it for the alert. */
- (void)readErrors {
    char buf[4096];
    ssize_t n;
    while ((n = read(_errFd, buf, sizeof buf)) > 0) {
        fwrite(buf, 1, (size_t)n, stderr);
        fflush(stderr);
        [_err appendBytes:buf length:(NSUInteger)n];
        if (_err.length > ERR_KEEP)
            [_err replaceBytesInRange:NSMakeRange(0, _err.length - ERR_KEEP) withBytes:NULL length:0];
    }
    if (n == 0) dispatch_source_cancel(_errSrc);            /* it closed it */
}

/* Frames from the preview pipe (see gemu/screendump.h): the newest one is
 * the machine's picture. */
- (void)readFrames:(int)fd {
    static uint8_t buf[65536];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) [_frames appendBytes:buf length:(NSUInteger)n];
    BOOL bad = n == 0;
    while (!bad && _frames.length >= 16) {
        const uint8_t *b = _frames.bytes;
        uint32_t w = OSReadLittleInt32(b, 8), h = OSReadLittleInt32(b, 12);
        if (memcmp(b, GEMU_PREVIEW_MAGIC, 8) != 0 || !w || !h || w > 4096 || h > 4096) { bad = YES; break; }
        NSUInteger len = 16 + (NSUInteger)w * h * 3;
        if (_frames.length < len) break;
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8 samplesPerPixel:3
                            hasAlpha:NO isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                         bytesPerRow:w * 3 bitsPerPixel:24];
        memcpy(rep.bitmapData, b + 16, len - 16);
        NSImage *im = [[NSImage alloc] initWithSize:NSMakeSize(w, h)];
        [im addRepresentation:rep];
        _vm.shot = im;
        [_frames replaceBytesInRange:NSMakeRange(0, len) withBytes:NULL length:0];
        if (_drew) _drew(_vm);
    }
    if (bad) dispatch_source_cancel(_prvSrc);               /* closed, or out of step */
}

- (void)reap:(pid_t)pid {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!dispatch_source_testcancel(_errSrc)) {
        [self readErrors];                                  /* whatever is left */
        dispatch_source_cancel(_errSrc);
    }
    dispatch_source_cancel(_prvSrc);
    dispatch_source_cancel(_exitSrc);
    _vm.pid = 0;
    _vm.shot = nil;
    if (_exited) _exited(self, status);
}
@end

/* ── Window ──────────────────────────────────────────────────────────────── */

@interface GemuManager : NSObject <NSApplicationDelegate, NSToolbarDelegate, NSUserInterfaceValidations,
                                   NSTableViewDataSource, NSTableViewDelegate, NSMenuDelegate>
@property NSMutableArray<GemuVm *> *vms;
@property GemuVm *sel;
@property BOOL canStart;                                   /* sel's command line adds up */
@property BOOL closing;                                    /* quitting: waiting for machines to exit */
@property BOOL filling;
@property NSMutableSet<GemuChild *> *children;
@property NSWindow *window;
@property NSTableView *list;
@property NSTextField *none;                               /* "No machines yet" */
@property NSView *right;
@property GemuPreview *preview;
@property NSArray<dispatch_source_t> *signals;
@end

@implementation GemuManager

/* ── Machine list ── */

- (void)sortAndSelect:(GemuVm *)vm {
    [_vms sortUsingComparator:^(GemuVm *a, GemuVm *b) { return [a.name localizedStandardCompare:b.name]; }];
    _filling = YES;
    [_list reloadData];
    NSUInteger at = vm ? [_vms indexOfObjectIdenticalTo:vm] : NSNotFound;
    if (at == NSNotFound) [_list deselectAll:nil];
    else {
        [_list selectRowIndexes:[NSIndexSet indexSetWithIndex:at] byExtendingSelection:NO];
        [_list scrollRowToVisible:at];
    }
    _filling = NO;
    _none.hidden = _vms.count > 0;
    [self select:at == NSNotFound ? nil : vm];
}

- (void)select:(GemuVm *)vm {
    if (vm && vm != _sel) manager_set(@"selected", vm.ident);
    _sel = vm;
    [self showDetails];
}

- (void)showDetails {
    NSString *why = nil;
    _canStart = _sel && build_argv(_sel, &why);
    for (NSView *v in _right.subviews.copy) [v removeFromSuperview];
    _preview = nil;
    if (_sel) {
        _preview = [GemuPreview new];
        NSView *d = details_view(_sel, _preview);
        fill(_right, d, 0);
    } else {
        NSView *e = [self emptyView];
        e.translatesAutoresizingMaskIntoConstraints = NO;
        [_right addSubview:e];
        [e.centerXAnchor constraintEqualToAnchor:_right.centerXAnchor].active = YES;
        [e.centerYAnchor constraintEqualToAnchor:_right.centerYAnchor].active = YES;
    }
    [_window.toolbar validateVisibleItems];
}

- (NSView *)emptyView {
    NSImageView *im = image_view(symbol(@"desktopcomputer", 52, NSFontWeightLight));
    im.contentTintColor = NSColor.tertiaryLabelColor;
    NSTextField *t = text(@"No Machine Selected");
    t.font = [NSFont systemFontOfSize:17 weight:NSFontWeightSemibold];
    NSTextField *s = note(@"Create a machine, give it its ROMs and media, and start it whenever you like.");
    s.font = [NSFont systemFontOfSize:NSFont.systemFontSize];
    s.alignment = NSTextAlignmentCenter;
    set_width(s, 300);
    NSButton *b = [NSButton buttonWithTitle:@"New Machine…" target:self action:@selector(newMachine:)];
    b.controlSize = NSControlSizeLarge;
    b.keyEquivalent = @"\r";
    NSStackView *v = vstack(12);
    v.alignment = NSLayoutAttributeCenterX;
    for (NSView *x in @[ im, t, s, b ]) [v addArrangedSubview:x];
    return v;
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { (void)t; return _vms.count; }

- (NSView *)tableView:(NSTableView *)t viewForTableColumn:(NSTableColumn *)c row:(NSInteger)row {
    (void)t; (void)c;
    GemuVm *vm = _vms[row];
    NSTableCellView *cell = two_line_cell(type_tile(vm.t, 32), vm.name, vm.running ? @"Running" : @"Powered Off", YES);
    cell.toolTip = str(vm.t->desc);
    return cell;
}

- (void)tableViewSelectionDidChange:(NSNotification *)n {
    (void)n;
    if (!_filling) [self select:_list.selectedRow >= 0 ? _vms[_list.selectedRow] : nil];
}

/* A machine started or stopped. */
- (void)stateChanged:(GemuVm *)vm {
    NSUInteger at = [_vms indexOfObjectIdenticalTo:vm];
    if (at != NSNotFound)
        [_list reloadDataForRowIndexes:[NSIndexSet indexSetWithIndex:at] columnIndexes:[NSIndexSet indexSetWithIndex:0]];
    if (vm == _sel) _preview.needsDisplay = YES;
    [_window.toolbar validateVisibleItems];
}

/* The list's context menu is about the row it was opened on. */
- (void)menuNeedsUpdate:(NSMenu *)menu {
    [menu removeAllItems];
    NSInteger row = _list.clickedRow;
    if (row < 0) {
        [menu addItemWithTitle:@"New Machine…" action:@selector(newMachine:) keyEquivalent:@""].target = self;
        return;
    }
    if (row != _list.selectedRow) [_list selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];
    [menu addItemWithTitle:@"Start" action:@selector(start:) keyEquivalent:@""].target = self;
    [menu addItemWithTitle:@"Settings…" action:@selector(settings:) keyEquivalent:@""].target = self;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"Delete…" action:@selector(deleteMachine:) keyEquivalent:@""].target = self;
}

/* ── Commands ── */

- (BOOL)validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)item {
    if (_window.attachedSheet || _closing) return item.action == @selector(about:);
    if (item.action == @selector(start:)) return _canStart && !_sel.running;
    if (item.action == @selector(settings:)) return _sel != nil;
    if (item.action == @selector(deleteMachine:)) return _sel && !_sel.running;
    return YES;
}

- (void)about:(id)sender { (void)sender; gemu_mac_about(); }

- (void)newMachine:(id)sender {
    (void)sender;
    if (_window.attachedSheet) return;
    GemuPicker *p = [[GemuPicker alloc] initWithVms:_vms];
    __weak GemuPicker *wp = p;
    [p runOn:_window accepted:^{
        const MachineType *t = &types[wp.type];
        GemuVm *vm = [[GemuVm alloc] initWithIdent:new_ident(self.vms, t) name:trimmed(wp.name.stringValue) type:wp.type];
        [vm.devices addObjectsFromArray:list_items(t->devices)];
        vm.romDir = find_rom_dir(t);
        [vm save];
        manager_set(@"last_type", str(t->name));
        [self.vms addObject:vm];
        [self sortAndSelect:vm];
    }];
}

- (void)settings:(id)sender {
    (void)sender;
    if (!_sel || _window.attachedSheet) return;
    GemuVm *vm = _sel;
    GemuSettings *s = [[GemuSettings alloc] initWithVm:vm];
    __weak GemuSettings *ws = s;
    [s runOn:_window accepted:^{
        [vm takeSettings:ws.vm];
        [vm save];
        [self sortAndSelect:vm];
    }];
}

- (void)deleteMachine:(id)sender {
    (void)sender;
    GemuVm *vm = _sel;
    if (!vm || vm.running || _window.attachedSheet) return;
    NSAlert *a = new_alert();
    a.alertStyle = NSAlertStyleWarning;
    a.messageText = [NSString stringWithFormat:@"Delete “%@”?", vm.name];
    a.informativeText = @"Only its settings are removed. ROMs, disk images and other files it uses are left alone.";
    NSButton *del = [a addButtonWithTitle:@"Delete"];
    del.hasDestructiveAction = YES;
    del.keyEquivalent = @"";                                /* Return isn't enough for this */
    [a addButtonWithTitle:@"Cancel"].keyEquivalent = @"\033";
    [a beginSheetModalForWindow:_window completionHandler:^(NSModalResponse r) {
        if (r == NSAlertFirstButtonReturn) [self remove:vm];
    }];
}

- (void)remove:(GemuVm *)vm {
    if (unlink(vm.path.fileSystemRepresentation) != 0 && errno != ENOENT) {
        NSString *why = [NSString stringWithFormat:@"%@: %s", vm.path, strerror(errno)];
        dispatch_async(dispatch_get_main_queue(), ^{         /* once the question's sheet is gone */
            show_alert(self.window, NSAlertStyleWarning, @"Could not delete the machine", why);
        });
        return;
    }
    [_vms removeObjectIdenticalTo:vm];
    [self sortAndSelect:_vms.firstObject];
}

- (void)start:(id)sender {
    (void)sender;
    GemuVm *vm = _sel;
    if (!vm || _window.attachedSheet) return;
    if (vm.running) {                                       /* double-clicked: here it is */
        [[NSRunningApplication runningApplicationWithProcessIdentifier:vm.pid]
            activateWithOptions:NSApplicationActivateAllWindows];
        return;
    }
    NSString *why = nil;
    NSArray *argv = build_argv(vm, &why);
    if (!argv) return;
    int bad = 0;
    GemuChild *c = [GemuChild start:argv vm:vm error:&bad];
    if (!c) {
        show_alert(_window, NSAlertStyleCritical, [NSString stringWithFormat:@"Could not start %@", vm.name],
                   str(strerror(bad)));
        return;
    }
    __weak GemuManager *w = self;
    c.drew = ^(GemuVm *v) { if (v == w.sel) w.preview.needsDisplay = YES; };
    c.exited = ^(GemuChild *ch, int status) { [w exited:ch status:status]; };
    [_children addObject:c];
    [self stateChanged:vm];
}

- (void)exited:(GemuChild *)c status:(int)status {
    [_children removeObject:c];
    if (_closing) {
        if (!_children.count) [NSApp replyToApplicationShouldTerminate:YES];
        return;
    }
    [self stateChanged:c.vm];
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
    NSString *said = trimmed([[NSString alloc] initWithData:c.err encoding:NSUTF8StringEncoding]
                             ?: [[NSString alloc] initWithData:c.err encoding:NSISOLatin1StringEncoding]);
    /* the end is what matters, and an alert doesn't scroll */
    NSArray *lines = [said componentsSeparatedByString:@"\n"];
    if (lines.count > ERR_LINES)
        said = [@"…\n" stringByAppendingString:[[lines subarrayWithRange:
                NSMakeRange(lines.count - ERR_LINES, ERR_LINES)] componentsJoinedByString:@"\n"]];
    if (!said.length)
        said = WIFSIGNALED(status) ? [NSString stringWithFormat:@"It was stopped by signal %d (%s).",
                                      WTERMSIG(status), strsignal(WTERMSIG(status))]
                                   : [NSString stringWithFormat:@"It exited with code %d.", WEXITSTATUS(status)];
    show_alert(_window, NSAlertStyleCritical, [NSString stringWithFormat:@"%@ stopped with an error", c.vm.name], said);
}

/* ── Application ── */

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { (void)a; return YES; }

/* Machines still running go on without the window; the process waits for
 * them, as their stderr comes through it, and closing that pipe under them
 * would kill them with SIGPIPE. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a {
    (void)a;
    _closing = YES;
    if (!_children.count) return NSTerminateNow;
    [_window orderOut:nil];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];       /* leaves the Dock */
    return NSTerminateLater;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)a hasVisibleWindows:(BOOL)any {
    (void)a; (void)any;
    [_window makeKeyAndOrderFront:nil];
    return YES;
}

/* main() installed the monitor's SIGINT/SIGTERM handlers, which only set a
 * flag nothing here looks at: quit instead, dropping any sheet first (a
 * window with one can't go).  The machines get Ctrl+C themselves, being in
 * the same process group. */
- (void)watchSignals {
    NSMutableArray *a = [NSMutableArray array];
    for (NSNumber *sig in @[ @(SIGINT), @(SIGTERM) ]) {
        dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, sig.unsignedLongValue, 0,
                                                     dispatch_get_main_queue());
        dispatch_source_set_event_handler(s, ^{
            if (self.closing) return;
            NSWindow *w = self.window;
            while (w.attachedSheet) w = w.attachedSheet;
            for (NSWindow *parent; (parent = w.sheetParent); w = parent) [parent endSheet:w];
            [NSApp performSelector:@selector(terminate:) withObject:nil afterDelay:0];
        });
        dispatch_resume(s);
        [a addObject:s];
    }
    _signals = a;
}

static NSMenu *add_menu(NSMenu *bar, NSString *title) {
    NSMenu *m = [[NSMenu alloc] initWithTitle:title];
    [bar addItemWithTitle:title action:nil keyEquivalent:@""].submenu = m;
    return m;
}

- (void)buildMenus {
    NSMenu *bar = [NSMenu new];
    const NSEventModifierFlags cmd = NSEventModifierFlagCommand;

    NSMenu *app = add_menu(bar, @"GEMU");
    [app addItemWithTitle:@"About GEMU" action:@selector(about:) keyEquivalent:@""].target = self;
    [app addItem:NSMenuItem.separatorItem];
    NSMenu *services = [NSMenu new];
    [app addItemWithTitle:@"Services" action:nil keyEquivalent:@""].submenu = services;
    NSApp.servicesMenu = services;
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Hide GEMU" action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:)
            keyEquivalent:@"h"].keyEquivalentModifierMask = cmd | NSEventModifierFlagOption;
    [app addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Quit GEMU" action:@selector(terminate:) keyEquivalent:@"q"];

    NSMenu *file = add_menu(bar, @"File");
    [file addItemWithTitle:@"New Machine…" action:@selector(newMachine:) keyEquivalent:@"n"].target = self;
    [file addItem:NSMenuItem.separatorItem];
    [file addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];

    NSMenu *edit = add_menu(bar, @"Edit");
    [edit addItemWithTitle:@"Undo" action:NSSelectorFromString(@"undo:") keyEquivalent:@"z"];
    [edit addItemWithTitle:@"Redo" action:NSSelectorFromString(@"redo:") keyEquivalent:@"Z"];
    [edit addItem:NSMenuItem.separatorItem];
    [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];

    NSMenu *view = add_menu(bar, @"View");
    [view addItemWithTitle:@"Show Sidebar" action:@selector(toggleSidebar:)
             keyEquivalent:@"s"].keyEquivalentModifierMask = cmd | NSEventModifierFlagControl;
    [view addItemWithTitle:@"Enter Full Screen" action:@selector(toggleFullScreen:)
             keyEquivalent:@"f"].keyEquivalentModifierMask = cmd | NSEventModifierFlagControl;

    NSMenu *machine = add_menu(bar, @"Machine");
    [machine addItemWithTitle:@"Start" action:@selector(start:) keyEquivalent:@"r"].target = self;
    [machine addItemWithTitle:@"Settings…" action:@selector(settings:) keyEquivalent:@"s"].target = self;
    [machine addItem:NSMenuItem.separatorItem];
    [machine addItemWithTitle:@"Delete…" action:@selector(deleteMachine:) keyEquivalent:@"\b"].target = self;

    NSMenu *win = add_menu(bar, @"Window");
    [win addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [win addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [win addItem:NSMenuItem.separatorItem];
    [win addItemWithTitle:@"Bring All to Front" action:@selector(arrangeInFront:) keyEquivalent:@""];
    NSApp.windowsMenu = win;
    NSApp.mainMenu = bar;
}

static NSString *const TB_NEW = @"new", *const TB_SETTINGS = @"settings", *const TB_DELETE = @"delete",
                *const TB_START = @"start";

- (NSArray<NSToolbarItemIdentifier> *)toolbarDefaultItemIdentifiers:(NSToolbar *)t {
    (void)t;
    return @[ NSToolbarFlexibleSpaceItemIdentifier, TB_NEW, NSToolbarSidebarTrackingSeparatorItemIdentifier,
              NSToolbarFlexibleSpaceItemIdentifier, TB_SETTINGS, TB_DELETE, TB_START ];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarAllowedItemIdentifiers:(NSToolbar *)t {
    return [self toolbarDefaultItemIdentifiers:t];
}

- (NSToolbarItem *)toolbar:(NSToolbar *)t itemForItemIdentifier:(NSToolbarItemIdentifier)ident
 willBeInsertedIntoToolbar:(BOOL)flag {
    (void)t; (void)flag;
    NSDictionary *items = @{
        TB_NEW:      @[ @"New",      @"plus",      @"Create a machine",    NSStringFromSelector(@selector(newMachine:)) ],
        TB_SETTINGS: @[ @"Settings", @"gearshape", @"Change this machine", NSStringFromSelector(@selector(settings:)) ],
        TB_DELETE:   @[ @"Delete",   @"trash",     @"Delete this machine", NSStringFromSelector(@selector(deleteMachine:)) ],
        TB_START:    @[ @"Start",    @"play.fill", @"Start this machine",  NSStringFromSelector(@selector(start:)) ],
    };
    NSArray *d = items[ident];
    if (!d) return nil;
    NSToolbarItem *it = [[NSToolbarItem alloc] initWithItemIdentifier:ident];
    it.label = it.paletteLabel = d[0];
    it.image = [NSImage imageWithSystemSymbolName:d[1] accessibilityDescription:d[0]];
    it.toolTip = d[2];
    it.target = self;
    it.action = NSSelectorFromString(d[3]);
    it.bordered = YES;
    return it;
}

- (void)buildWindow {
    _list = [NSTableView new];
    one_column(_list);
    _list.style = NSTableViewStyleSourceList;
    _list.rowHeight = 48;
    _list.allowsEmptySelection = YES;
    _list.dataSource = self;
    _list.delegate = self;
    _list.target = self;
    _list.doubleAction = @selector(doubleClicked:);
    _list.menu = [NSMenu new];
    _list.menu.delegate = self;
    NSScrollView *ls = [NSScrollView new];
    ls.documentView = _list;
    ls.drawsBackground = NO;
    ls.hasVerticalScroller = YES;
    ls.autohidesScrollers = YES;
    _none = [NSTextField labelWithString:@"No machines yet"];
    _none.textColor = NSColor.secondaryLabelColor;
    _none.translatesAutoresizingMaskIntoConstraints = NO;
    NSViewController *side = [NSViewController new], *main = [NSViewController new];
    side.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 250, 600)];
    fill(side.view, ls, 0);
    [side.view addSubview:_none];
    [_none.centerXAnchor constraintEqualToAnchor:side.view.centerXAnchor].active = YES;
    [_none.centerYAnchor constraintEqualToAnchor:side.view.centerYAnchor].active = YES;
    _right = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 750, 600)];
    main.view = _right;

    NSSplitViewController *split = [NSSplitViewController new];
    NSSplitViewItem *si = [NSSplitViewItem sidebarWithViewController:side];
    si.minimumThickness = 200;
    si.maximumThickness = 400;
    NSSplitViewItem *mi = [NSSplitViewItem splitViewItemWithViewController:main];
    mi.minimumThickness = 560;
    split.splitViewItems = @[ si, mi ];

    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1000, 660)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                    NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                                                    NSWindowStyleMaskFullSizeContentView
                                            backing:NSBackingStoreBuffered defer:YES];
    _window.releasedWhenClosed = NO;
    _window.restorable = NO;
    _window.title = @"GEMU Machine Manager";
    _window.toolbarStyle = NSWindowToolbarStyleUnified;
    _window.contentViewController = split;
    [_window setContentSize:NSMakeSize(1000, 660)];
    _window.contentMinSize = NSMakeSize(780, 420);
    NSToolbar *tb = [[NSToolbar alloc] initWithIdentifier:@"manager"];
    tb.delegate = self;
    tb.displayMode = NSToolbarDisplayModeIconAndLabel;
    _window.toolbar = tb;
    [_window center];
    [_window setFrameAutosaveName:@"MachineManager"];
}

- (void)doubleClicked:(id)sender { if (_list.clickedRow >= 0) [self start:sender]; }

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    (void)n;
    gemu_mac_set_icon();                                    /* launching sets the plain one */
    [self buildWindow];
    NSString *last = manager_get(@"selected");
    GemuVm *pick = nil;
    for (GemuVm *vm in _vms) if ([vm.ident isEqualToString:last]) pick = vm;
    [self sortAndSelect:pick];
    if (!pick) [self sortAndSelect:_vms.firstObject];
    [_window makeKeyAndOrderFront:nil];
    [_window makeFirstResponder:_list];
    [NSApp activateIgnoringOtherApps:YES];
}
@end

bool gemu_machine_manager_run(const char *prog) {
    @autoreleasepool {
        /* nobody logged in at this Mac's screen, as over ssh: no windows */
        NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
        if (!session) return false;
        manager_prog = prog;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow.allowsAutomaticWindowTabbing = NO;
        GemuManager *mg = [GemuManager new];
        mg.vms = load_vms();
        mg.children = [NSMutableSet set];
        NSApp.delegate = mg;
        [mg buildMenus];
        [mg watchSignals];
        [NSApp run];                                        /* quitting ends the process */
    }
    return true;
}
