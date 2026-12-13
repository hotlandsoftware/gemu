/*
 * gemu_menubar_mac.m - the window menu model (gemu/menu.h) as the native
 * macOS menu bar, and the dialogs its menus open.  See gemu_menubar_mac.h;
 * gemu_menubar_win32.c, gtk_menu.c and gemu_menubar_sdl.c are the Win32,
 * GTK and SDL ones.  Compiled with ARC (configure).
 */
#import <Cocoa/Cocoa.h>
#include <SDL2/SDL.h>
#include <string.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include "gemu_menubar_mac.h"
#include "gemu_display_priv.h"
#include "gemu/menu.h"
#include "gemu/gemu.h"

#define TITLES_REFRESH_MS 250

static NSString *str(const char *s) {
    /* a file name needn't be UTF-8 */
    NSString *u = [NSString stringWithUTF8String:s ? s : ""];
    return u ? u : [NSString stringWithCString:s encoding:NSISOLatin1StringEncoding];
}

/* What an item does, copied out of the model so that can be freed. */
@interface GemuMacCommand : NSObject {
@public
    void (*activate)(void *ud, int arg);
    void  *ud;
    int    arg;
}
@end
@implementation GemuMacCommand
@end

/* ── The bar ─────────────────────────────────────────────────────────────── */

@interface GemuMacBar : NSObject <NSMenuDelegate> {
@public
    GemuDisplay *d;
}
@property (strong) NSMutableArray<NSMenuItem *> *tops;   /* ours, in the main menu */
@property (copy)   NSString *titles;                     /* what they say */
@property (strong) GemuMacCommand *picked;               /* run by the next poll */
@end

@implementation GemuMacBar

- (void)pick:(NSMenuItem *)item {
    self.picked = item.representedObject;
}

- (void)about:(id)sender {
    (void)sender;
    gemu_mac_about();
}

/* "Ctrl+Alt+1", shown in macOS's symbols.  Shown only: the keys are the SDL
 * window's to handle (menuHasKeyEquivalent: below). */
static void set_shortcut(NSMenuItem *item, const char *shortcut) {
    NSEventModifierFlags mods = 0;
    const char *key = shortcut;
    for (const char *plus; (plus = strchr(key, '+')) && plus[1]; key = plus + 1) {
        size_t n = (size_t)(plus - key);
        if      (n == 4 && strncmp(key, "Ctrl", 4) == 0)  mods |= NSEventModifierFlagControl;
        else if (n == 3 && strncmp(key, "Alt", 3) == 0)   mods |= NSEventModifierFlagOption;
        else if (n == 5 && strncmp(key, "Shift", 5) == 0) mods |= NSEventModifierFlagShift;
    }
    if (strlen(key) != 1) return;
    item.keyEquivalent = str(key).lowercaseString;
    item.keyEquivalentModifierMask = mods;
}

- (void)fill:(NSMenu *)menu from:(const GemuMenu *)m {
    [menu removeAllItems];
    menu.autoenablesItems = NO;
    for (int i = 0; m && i < m->n; i++) {
        const GemuMenuItem *it = &m->items[i];
        if (it->type == GEMU_MENU_SEPARATOR) {
            [menu addItem:[NSMenuItem separatorItem]];
            continue;
        }
        NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:str(it->label) action:NULL
                                               keyEquivalent:@""];
        if (it->type == GEMU_MENU_SUBMENU) {
            NSMenu *sub = [[NSMenu alloc] initWithTitle:item.title];
            [self fill:sub from:it->submenu];
            item.submenu = sub;
        } else {
            if (it->activate) {
                GemuMacCommand *c = [GemuMacCommand new];
                c->activate = it->activate;
                c->ud = it->ud;
                c->arg = it->arg;
                item.representedObject = c;
                item.target = self;
                item.action = @selector(pick:);
            }
            item.enabled = it->activate && gemu_menu_item_enabled(it);
            if (it->type != GEMU_MENU_ACTION && gemu_menu_item_checked(it))
                item.state = NSControlStateValueOn;
            if (it->shortcut[0]) set_shortcut(item, it->shortcut);
        }
        [menu addItem:item];
    }
}

/* A menu is about to open: fill it again, as things are now. */
- (void)menuNeedsUpdate:(NSMenu *)menu {
    GemuMenu *model = gemu_display_build_menubar(d);
    for (int i = 0; i < model->n; i++) {
        const GemuMenuItem *it = &model->items[i];
        if (it->type == GEMU_MENU_SUBMENU && [menu.title isEqualToString:str(it->label)]) {
            [self fill:menu from:it->submenu];
            break;
        }
    }
    gemu_menu_free(model);
}

/* The machine's keys are its own: none is looked up in GEMU's menus (which
 * would also fill them all again at every key). */
- (BOOL)menuHasKeyEquivalent:(NSMenu *)menu forEvent:(NSEvent *)event
                      target:(id *)target action:(SEL *)action {
    (void)menu; (void)event; (void)target; (void)action;
    return NO;
}

/* SDL doesn't see a key go up while a menu is open: let go of them all. */
- (void)trackingBegan:(NSNotification *)note {
    if (note.object == NSApp.mainMenu) {
#if SDL_VERSION_ATLEAST(2, 24, 0)
        SDL_ResetKeyboard();
#endif
    }
}

- (void)removeTops {
    for (NSMenuItem *item in self.tops)
        if (item.menu) [item.menu removeItem:item];
    [self.tops removeAllObjects];
}

/* Rebuild the bar if its top-level menus aren't the model's. */
- (void)refresh {
    GemuMenu *model = gemu_display_build_menubar(d);
    NSMutableString *titles = [NSMutableString string];
    for (int i = 0; i < model->n; i++) [titles appendFormat:@"%@\n", str(model->items[i].label)];
    if (![titles isEqualToString:self.titles]) {
        self.titles = titles;
        [self removeTops];
        NSMenu *bar = NSApp.mainMenu;
        if (!bar) NSApp.mainMenu = bar = [NSMenu new];
        for (int i = 0; i < model->n; i++) {
            const GemuMenuItem *it = &model->items[i];
            if (it->type != GEMU_MENU_SUBMENU) continue;
            NSMenuItem *top = [[NSMenuItem alloc] initWithTitle:str(it->label) action:NULL
                                                  keyEquivalent:@""];
            NSMenu *menu = [[NSMenu alloc] initWithTitle:top.title];
            [self fill:menu from:it->submenu];
            menu.delegate = self;
            top.submenu = menu;
            /* before SDL's Window menu; Help goes last, as everywhere on macOS */
            NSInteger at = bar.numberOfItems;
            if (strcmp(it->label, "Help") == 0) {
                NSApp.helpMenu = menu;
            } else if (NSApp.windowsMenu) {
                NSInteger w = [bar indexOfItemWithSubmenu:NSApp.windowsMenu];
                if (w >= 0) at = w;
            }
            [bar insertItem:top atIndex:at];
            [self.tops addObject:top];
        }
    }
    gemu_menu_free(model);
}

/* "About gemu" in SDL's application menu: GEMU's own box, or SDL's again. */
- (void)takeAbout:(BOOL)ours {
    NSMenu *app = NSApp.mainMenu.numberOfItems ? [NSApp.mainMenu itemAtIndex:0].submenu : nil;
    SEL standard = @selector(orderFrontStandardAboutPanel:);
    for (NSMenuItem *item in app.itemArray) {
        if (ours && item.action == standard) {
            item.target = self;
            item.action = @selector(about:);
        } else if (!ours && item.target == self) {
            item.target = nil;
            item.action = standard;
        }
    }
}

@end

struct GemuMenubarMac {
    CFTypeRef bar;          /* the GemuMacBar, retained */
    Uint32    refreshed;
};

bool gemu_menubar_mac_available(void) {
    const char *driver = SDL_GetCurrentVideoDriver();
    return driver && strcmp(driver, "cocoa") == 0;
}

void gemu_mac_set_icon(void) {
    unsigned long size = 0;
    const uint8_t *png = getsectiondata(&_mh_execute_header, "__TEXT", "__gemu_icon", &size);
    if (!png || !size) return;
    @autoreleasepool {
        NSImage *icon = [[NSImage alloc] initWithData:[NSData dataWithBytes:png length:size]];
        if (icon) NSApp.applicationIconImage = icon;
    }
}

GemuMenubarMac *gemu_menubar_mac_create(GemuDisplay *d) {
    GemuMenubarMac *mb = calloc(1, sizeof(*mb));
    if (!mb) return NULL;
    @autoreleasepool {
        GemuMacBar *bar = [GemuMacBar new];
        bar->d = d;
        bar.tops = [NSMutableArray array];
        mb->bar = CFBridgingRetain(bar);
        [bar refresh];
        [bar takeAbout:YES];
        [NSNotificationCenter.defaultCenter addObserver:bar selector:@selector(trackingBegan:)
                                                   name:NSMenuDidBeginTrackingNotification
                                                 object:nil];
    }
    return mb;
}

void gemu_menubar_mac_destroy(GemuMenubarMac *mb) {
    if (!mb) return;
    @autoreleasepool {
        GemuMacBar *bar = CFBridgingRelease(mb->bar);
        [NSNotificationCenter.defaultCenter removeObserver:bar];
        [bar takeAbout:NO];
        [bar removeTops];
    }
    free(mb);
}

void gemu_menubar_mac_poll(GemuMenubarMac *mb) {
    if (!mb) return;
    GemuMacBar *bar = (__bridge GemuMacBar *)mb->bar;
    if (bar.picked) {
        @autoreleasepool {
            GemuMacCommand *c = bar.picked;
            bar.picked = nil;
            c->activate(c->ud, c->arg);
        }
    }
    Uint32 now = SDL_GetTicks();
    if (now - mb->refreshed < TITLES_REFRESH_MS) return;
    mb->refreshed = now;
    @autoreleasepool {
        [bar refresh];
    }
}

/* ── Dialogs ─────────────────────────────────────────────────────────────── */

void gemu_mac_about(void) {
    @autoreleasepool {
        /* the first line is the name and version, which the panel has itself */
        const char *text = gemu_display_about_text();
        const char *rest = strchr(text, '\n');
        while (rest && *rest == '\n') rest++;
        NSMutableParagraphStyle *centred = [NSMutableParagraphStyle new];
        centred.alignment = NSTextAlignmentCenter;
        NSAttributedString *credits = [[NSAttributedString alloc]
            initWithString:str(rest)
                attributes:@{ NSFontAttributeName: [NSFont systemFontOfSize:NSFont.smallSystemFontSize],
                              NSForegroundColorAttributeName: NSColor.labelColor,
                              NSParagraphStyleAttributeName: centred }];
        [NSApp activateIgnoringOtherApps:YES];
        [NSApp orderFrontStandardAboutPanelWithOptions:@{
            NSAboutPanelOptionApplicationName:    @"GEMU",
            NSAboutPanelOptionApplicationVersion: @GEMU_VERSION_STR,
            NSAboutPanelOptionVersion:            @"",
            NSAboutPanelOptionCredits:            credits,
        }];
    }
}

/* After a modal dialog the keys go back to the window they came from. */
static void refocus(NSWindow *win) {
    if (win.visible) [win makeKeyAndOrderFront:nil];
}

void gemu_mac_choose_file(const char *title, void (*done)(void *ud, const char *path), void *ud) {
    char path[4096] = "";
    @autoreleasepool {
        NSWindow *win = NSApp.keyWindow;
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.message = str(title);
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        if ([panel runModal] == NSModalResponseOK && panel.URL.fileURL)
            strlcpy(path, panel.URL.fileSystemRepresentation, sizeof(path));
        refocus(win);
    }
    if (path[0]) done(ud, path);
}

@interface GemuMacList : NSObject <NSTableViewDataSource, NSTableViewDelegate>
@property (strong) NSArray<NSString *> *items;
@end

@implementation GemuMacList
- (NSInteger)numberOfRowsInTableView:(NSTableView *)table {
    (void)table;
    return (NSInteger)self.items.count;
}
- (id)tableView:(NSTableView *)table objectValueForTableColumn:(NSTableColumn *)column
            row:(NSInteger)row {
    (void)table; (void)column;
    return self.items[(NSUInteger)row];
}
/* typing jumps to the items that start so */
- (NSString *)tableView:(NSTableView *)table typeSelectStringForTableColumn:(NSTableColumn *)column
                    row:(NSInteger)row {
    (void)table; (void)column;
    return self.items[(NSUInteger)row];
}
- (void)accept:(NSTableView *)table {       /* a double-click */
    if (table.clickedRow >= 0) [NSApp stopModalWithCode:NSAlertFirstButtonReturn];
}
@end

int gemu_mac_choose_item(const char *title, const char *prompt, const char *accept,
                         char *const *items, int n, int sel) {
    if (n <= 0) return -1;
    @autoreleasepool {
        NSWindow *win = NSApp.keyWindow;
        GemuMacList *list = [GemuMacList new];
        NSMutableArray<NSString *> *names = [NSMutableArray array];
        for (int i = 0; i < n; i++) [names addObject:str(items[i])];
        list.items = names;

        int rows = n < 4 ? 4 : n > 12 ? 12 : n;
        NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 420, rows * 20 + 24)];
        scroll.hasVerticalScroller = YES;
        scroll.borderType = NSBezelBorder;
        NSTableView *table = [[NSTableView alloc] initWithFrame:scroll.bounds];
        NSTableColumn *column = [[NSTableColumn alloc] initWithIdentifier:@"item"];
        column.width = 380;
        column.editable = NO;
        [column.dataCell setLineBreakMode:NSLineBreakByTruncatingMiddle];
        [table addTableColumn:column];
        table.headerView = nil;
        table.rowHeight = 18;
        table.allowsEmptySelection = NO;
        table.dataSource = list;
        table.delegate = list;
        table.target = list;
        table.doubleAction = @selector(accept:);
        scroll.documentView = table;
        [table reloadData];
        NSUInteger row = sel >= 0 && sel < n ? (NSUInteger)sel : 0;
        [table selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];

        NSAlert *alert = [NSAlert new];
        alert.messageText = str(title);
        alert.informativeText = str(prompt);
        [alert addButtonWithTitle:str(accept ? accept : "Load")];
        [alert addButtonWithTitle:@"Cancel"];
        alert.accessoryView = scroll;
        [alert layout];
        alert.window.initialFirstResponder = table;
        [table scrollRowToVisible:(NSInteger)row];

        NSModalResponse r = [alert runModal];
        NSInteger picked = table.selectedRow;
        [alert.window orderOut:nil];
        refocus(win);
        return r == NSAlertFirstButtonReturn ? (int)picked : -1;
    }
}
