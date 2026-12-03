#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
/*
 * -M zclassic-2.10: Zelda Classic 2.10 as a GEMU machine, for now a quest
 * level viewer.  -rom QUEST.qst loads a quest; the arrow keys walk its
 * screens, Page Up/Down step through its DMaps (each a map with a level
 * number and palette), Home returns to where the quest starts.
 *
 * The engine (hardware/engine/zc210.c) draws the screen as the game would on arriving there: the combos, the
 * layers, the doors, animated combos moving.  The band above the playfield,
 * where the game has its passive subscreen, says where you are.
 *
 * The core machine: the engine is a device ("engine", type zc210) whose
 * state is what it shows - the DMap and the screen - and a 60 Hz timer
 * runs its frames; the board's screen is the picture.
 */
#include "engine.h"
#include "zc210.h"
#include "gemu/dev/device.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/state.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include "gemu/screendump.h"
#include "gemu/util.h"
#include "vgafont16.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FB_W ZC210_W
#define FB_H ZC210_H

enum {
    ACT_UP        = GEMU_ACTION(0),
    ACT_DOWN      = GEMU_ACTION(1),
    ACT_LEFT      = GEMU_ACTION(2),
    ACT_RIGHT     = GEMU_ACTION(3),
    ACT_DMAP_PREV = GEMU_ACTION(4),
    ACT_DMAP_NEXT = GEMU_ACTION(5),
    ACT_START     = GEMU_ACTION(6),
};
#define ACT_ALL (ACT_UP | ACT_DOWN | ACT_LEFT | ACT_RIGHT | ACT_DMAP_PREV | ACT_DMAP_NEXT | ACT_START)

static const GemuActionDef zc210_actions[] = {
    { "up",        ACT_UP,        "Up" },
    { "down",      ACT_DOWN,      "Down" },
    { "left",      ACT_LEFT,      "Left" },
    { "right",     ACT_RIGHT,     "Right" },
    { "dmap_prev", ACT_DMAP_PREV, "PageUp" },
    { "dmap_next", ACT_DMAP_NEXT, "PageDown" },
    { "start",     ACT_START,     "Home" },
};

/* A held key repeats after this many frames, then every REPEAT_RATE. */
#define REPEAT_DELAY 18
#define REPEAT_RATE  6

/* The engine device's state: what it shows, and the controls. */
typedef struct {
    int32_t  dmap, screen;
    uint32_t actions, prev_actions;
    uint32_t held;            /* frames the current keys have been held */
} Zc210Engine;

struct Zc210State {
    GemuMachine *machine;
    GemuDevice  *board, *engine;
    GemuTimer   *frame;
    GemuScreen  *screen;
    Zc210Engine *e;
    GemuDisplay *display;
    GemuMonitor *monitor;
    uint32_t     fb[FB_W * FB_H];
};

static void trim(char *dst, size_t n, const char *src);

/* ── The engine device ───────────────────────────────────────────────────── */

static void engine_show(Zc210Engine *e)
{
    zc210_view(e->dmap, e->screen);
    Zc210View v;
    zc210_view_info(&v);          /* clamped to what the quest has */
    e->dmap = v.dmap;
    e->screen = v.screen;
}

static void engine_go(Zc210Engine *e, int dmap, int screen)
{
    e->dmap = dmap;
    e->screen = screen;
    engine_show(e);
}

/* The keys pressed this frame, or repeating. */
static uint32_t engine_strobe(Zc210Engine *e)
{
    uint32_t now = e->actions & ACT_ALL;
    uint32_t pressed = now & ~e->prev_actions;
    if (now && now == e->prev_actions) {
        e->held++;
        if (e->held >= REPEAT_DELAY && (e->held - REPEAT_DELAY) % REPEAT_RATE == 0)
            pressed = now;
    } else {
        e->held = 0;
    }
    e->prev_actions = now;
    return pressed;
}

static void engine_frame(Zc210Engine *e)
{
    uint32_t p = engine_strobe(e);
    if (p) {
        Zc210View v;
        zc210_view_info(&v);
        int col = e->screen & 15, row = e->screen >> 4;
        if ((p & ACT_LEFT) && col > 0) col--;
        if ((p & ACT_RIGHT) && col < 15) col++;
        if ((p & ACT_UP) && row > 0) row--;
        if ((p & ACT_DOWN) && row < 7) row++;
        if (p & (ACT_DMAP_PREV | ACT_DMAP_NEXT | ACT_START)) {
            int d = e->dmap;
            if (p & ACT_DMAP_PREV) d = d > 0 ? d - 1 : v.dmaps - 1;
            if (p & ACT_DMAP_NEXT) d = d + 1 < v.dmaps ? d + 1 : 0;
            if (p & ACT_START) {
                Zc210Quest q;
                zc210_quest(&q);
                d = q.start_dmap;
            }
            engine_go(e, d, -1);      /* the DMap's own starting screen */
        } else if (row * 16 + col != e->screen) {
            engine_go(e, e->dmap, row * 16 + col);
        }
    }
    zc210_view_frame();
}

#define M(member) (ok &= GEMU_STATE_MEMBER(d, "", e, member))
static bool engine_init(GemuDevice *d)
{
    Zc210Engine *e = d->priv;
    bool ok = true;
    M(dmap); M(screen); M(actions); M(prev_actions); M(held);
    return ok;
}
#undef M

static void engine_reset(GemuDevice *d, GemuResetKind kind)
{
    Zc210Engine *e = d->priv;
    Zc210Quest q;
    (void)kind;
    zc210_quest(&q);
    e->actions = e->prev_actions = e->held = 0;
    engine_go(e, q.start_dmap, -1);
}

static void engine_post_load(GemuDevice *d)
{
    engine_show(d->priv);
}

static void engine_describe(GemuDevice *d, char *buf, size_t len)
{
    (void)d;
    Zc210View v;
    zc210_view_info(&v);
    snprintf(buf, len, "quest viewer: DMap %d of %d (map %d, level %d), screen %02X%s",
             v.dmap, v.dmaps, v.map + 1, v.level, v.screen, v.valid ? "" : " (empty)");
}

static const char *const dmap_types[] = { "dungeon", "overworld", "cave", "BS overworld" };

static void cmd_warp(GemuDevice *d, GemuMonitor *mon, const char *args)
{
    Zc210Engine *e = d->priv;
    char *end;
    long dmap = strtol(args, &end, 0);
    if (end == args) {
        gemu_monitor_printf(mon, "usage: warp <dmap> [screen, hex]\n");
        return;
    }
    long screen = -1;
    const char *p = end;
    while (*p == ' ') p++;
    if (*p) {
        screen = strtol(p, &end, 16);
        if (end == p || screen < 0 || screen > 0x7F) {
            gemu_monitor_printf(mon, "warp: screen is 00-7F (row, column)\n");
            return;
        }
    }
    engine_go(e, (int)dmap, (int)screen);
    char buf[160];
    engine_describe(d, buf, sizeof buf);
    gemu_monitor_printf(mon, "%s\n", buf);
}

static void cmd_quest(GemuDevice *d, GemuMonitor *mon, const char *args)
{
    (void)d; (void)args;
    Zc210Quest q;
    Zc210View v;
    zc210_quest(&q);
    zc210_view_info(&v);
    char title[80], author[80];
    trim(title, sizeof title, q.title);
    trim(author, sizeof author, q.author);
    gemu_monitor_printf(mon, "title   %s\nauthor  %s\nsaved   by Zelda Classic %x.%02x (build %d)\n"
                        "DMaps   %d, maps %d, starting DMap %d\n",
                        title, author, q.zelda_version >> 8, q.zelda_version & 0xFF,
                        q.build, v.dmaps, v.maps, q.start_dmap);
    gemu_monitor_printf(mon, "showing DMap %d \"%s\" (%s, map %d, level %d), screen %02X%s\n",
                        v.dmap, v.dmap_name, v.type < 4 ? dmap_types[v.type] : "?",
                        v.map + 1, v.level, v.screen, v.valid ? "" : " (empty)");
}

static const GemuDeviceCmd engine_cmds[] = {
    { "warp",  "<dmap> [screen]", "show a DMap's screen (hex 00-7F: row, column)", cmd_warp },
    { "quest", "",                "show the quest and where the viewer is",      cmd_quest },
    { NULL, NULL, NULL, NULL },
};

static const GemuDeviceType zc210_type = {
    .name = "zc210", .desc = "Zelda Classic 2.10 engine (quest viewer)",
    .size = sizeof(Zc210Engine), .commands = engine_cmds,
    .init = engine_init, .reset = engine_reset, .describe = engine_describe,
    .post_load = engine_post_load,
};

static const GemuDeviceType zc210_board_type = {
    .name = "zc210-board", .desc = "Zelda Classic screen (the picture)",
    .size = 0, .stateless = true,
};

/* ── The picture ─────────────────────────────────────────────────────────── */

static void draw_text(uint32_t *fb, int x, int y, const char *s, uint32_t fg)
{
    for (; *s && x + 8 <= FB_W; s++, x += 8) {
        const uint8_t *g = &vgafont16[(uint8_t)*s * FONT_HEIGHT];
        for (int r = 0; r < FONT_HEIGHT && y + r < FB_H; r++)
            for (int c = 0; c < 8; c++)
                if (g[r] & (0x80 >> c))
                    fb[(y + r) * FB_W + x + c] = fg;
    }
}

/* Trailing (and, for titles centred with spaces, leading) blanks off. */
static void trim(char *dst, size_t n, const char *src)
{
    while (*src == ' ') src++;
    snprintf(dst, n, "%s", src);
    size_t l = strlen(dst);
    while (l && dst[l - 1] == ' ') dst[--l] = 0;
}

static void render(Zc210State *s)
{
    uint32_t pal[256];
    zc210_palette(pal);
    const uint8_t *px = zc210_pixels();
    if (!px) {
        memset(s->fb, 0, sizeof s->fb);
        return;
    }
    for (int i = 0; i < FB_W * FB_H; i++)
        s->fb[i] = pal[px[i]];

    /* where you are, in the subscreen's band */
    Zc210View v;
    zc210_view_info(&v);
    char line[64], name[32];
    snprintf(line, sizeof line, "DMap %03d/%03d  Map %d  Scr %02X", v.dmap, v.dmaps - 1,
             v.map + 1, v.screen);
    draw_text(s->fb, 4, 2, line, 0xFFFFFFFF);
    trim(name, sizeof name, v.dmap_name[0] ? v.dmap_name : v.dmap_title);
    char kind[24];
    if (v.level)
        snprintf(kind, sizeof kind, "Level %d", v.level);
    else
        snprintf(kind, sizeof kind, "%s", v.type < 4 ? dmap_types[v.type] : "?");
    if (strcmp(name, kind) == 0)      /* "Level 1" named "Level 1" */
        name[0] = 0;
    snprintf(line, sizeof line, "%s%s%s", kind, name[0] ? "  " : "", name);
    draw_text(s->fb, 4, 20, line, 0xFFC0C0C0);
    if (!v.valid)
        draw_text(s->fb, 4, 38, "(no screen here)", 0xFFFF8080);
    else
        draw_text(s->fb, 4, 38, "\x18\x19\x1B\x1A screen  PgUp/Dn DMap", 0xFF808080);
}

static void zc210_tick(void *ud, int param)
{
    (void)param;
    engine_frame(((Zc210State *)ud)->e);
}

static void zc210_screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip)
{
    Zc210State *s = ud;
    render(s);
    for (int y = clip->y0; y < clip->y1; y++)
        memcpy(bmp->pix + (size_t)y * (size_t)bmp->stride, s->fb + (size_t)y * FB_W,
               FB_W * sizeof(uint32_t));
}

static void zc210_cpu_state(void *ud, char *buf, size_t len)
{
    Zc210State *s = ud;
    char d[160];
    engine_describe(s->engine, d, sizeof d);
    snprintf(buf, len, "Zelda Classic 2.10 engine (no CPU)\n  %s\n", d);
}

static bool zc210_screendump(void *ud, const char *path)
{
    Zc210State *s = ud;
    render(s);
    return gemu_screendump_argb(path, s->fb, FB_W, FB_H);
}

/* ── The machine ─────────────────────────────────────────────────────────── */

static bool zc210_core_build(Zc210State *s)
{
    if (!(s->machine = gemu_machine_new("zclassic-2.10"))) return false;
    bool ok = (s->board = gemu_device_add(s->machine, &zc210_board_type, "board", NULL, NULL)) &&
              (s->engine = gemu_device_add(s->machine, &zc210_type, "engine", NULL, NULL)) &&
              (s->frame = gemu_timer_new(s->engine, zc210_tick, s)) &&
              gemu_machine_init(s->machine);
    if (ok) {
        s->e = s->engine->priv;
        ok = (s->screen = gemu_screen_new(s->board, "screen")) &&
             gemu_screen_set_size(s->screen, FB_W, FB_H);
    }
    if (ok) {
        gemu_screen_set_update(s->screen, zc210_screen_update, s);
        ok = gemu_machine_start(s->machine);
    }
    if (ok) gemu_timer_start_clocks(s->frame, 60, 1, 1, 0);
    else fprintf(stderr, "gemu-engine: core machine: %s\n", gemu_machine_error(s->machine)[0]
                 ? gemu_machine_error(s->machine) : "a device couldn't be added");
    return ok;
}

Zc210State *engine_zc210_create(const EngineConfig *cfg)
{
    if (!cfg->rom) {
        fprintf(stderr, "gemu: zclassic-2.10 needs a quest (-rom QUEST.qst)\n");
        return NULL;
    }
    char err[1024];
    if (!zc210_load(cfg->rom, err, sizeof err)) {
        fprintf(stderr, "gemu: %s\n", err);
        return NULL;
    }
    Zc210State *s = calloc(1, sizeof(*s));
    if (!s) {
        zc210_unload();
        return NULL;
    }
    if (!zc210_core_build(s)) {
        gemu_machine_free(s->machine);
        zc210_unload();
        free(s);
        return NULL;
    }
    Zc210Quest q;
    zc210_quest(&q);
    engine_go(s->e, q.start_dmap, -1);
    char title[80];
    trim(title, sizeof title, q.title);
    printf("gemu-engine: Zelda Classic 2.10: \"%s\" (saved by %x.%02x)\n", title,
           q.zelda_version >> 8, q.zelda_version & 0xFF);

    s->monitor = gemu_monitor_create();
    gemu_monitor_set_cpu_state_cb(s->monitor, zc210_cpu_state, s);
    gemu_monitor_set_screendump_cb(s->monitor, zc210_screendump, s);
    gemu_monitor_attach_machine(s->monitor, s->machine, NULL);
    if (gemu_display_wanted(cfg->display_type)) {
        GemuDisplayConfig dc = {
            .fb_width = FB_W,
            .fb_height = FB_H,
            .aspect_w = 4, .aspect_h = 3,     /* as the game's 320x240-ish window */
            .scale = cfg->display_scale,
            .monitor = s->monitor,
            .actions = zc210_actions,
            .n_actions = (int)(sizeof zc210_actions / sizeof *zc210_actions),
            .ini_section = "zclassic-2.10",
        };
        s->display = gemu_display_create(cfg->display_type, &dc);
        if (!s->display) {
            engine_zc210_destroy(s);
            return NULL;
        }
    }
    return s;
}

void engine_zc210_destroy(Zc210State *s)
{
    if (!s)
        return;
    gemu_display_destroy(s->display);
    gemu_monitor_destroy(s->monitor);
    gemu_machine_free(s->machine);
    zc210_unload();
    free(s);
}

void engine_zc210_run(Zc210State *s, const EngineConfig *cfg)
{
    gemu_monitor_start(s->monitor);
    bool running = true;
    while (running) {
        uint32_t actions = 0;
        if (s->display) {
            actions = gemu_display_poll(s->display);
            if (gemu_display_should_quit(s->display)) {
                if (cfg->no_shutdown)
                    actions = 0;
                else
                    running = false;
            }
            if (gemu_display_reset_requested(s->display)) {
                gemu_machine_reset(s->machine, GEMU_RESET_HARD);
                gemu_display_clear_flags(s->display);
            }
        }
        GemuMonCmd cmd;
        while ((cmd = gemu_monitor_poll(s->monitor)) != GEMU_MON_NONE) {
            if (cmd == GEMU_MON_QUIT) {
                if (cfg->no_shutdown) gemu_monitor_shutdown_or_pause(s->monitor, true);
                else { running = false; break; }
            } else if (cmd == GEMU_MON_RESET) {
                gemu_machine_reset(s->machine, GEMU_RESET_HARD);
            } else if (cmd == GEMU_MON_STEP) {
                engine_frame(s->e);
            }
        }
        if (!running)
            break;
        bool paused = gemu_monitor_is_paused(s->monitor);
        if (!paused) {
            s->e->actions = actions;
            gemu_machine_run_until(s->machine, gemu_timer_expires(s->frame));
        }
        if (s->display) {
            gemu_display_set_paused(s->display, paused);
            const GemuBitmap *b = gemu_screen_render(s->screen);
            gemu_display_render(s->display, b->pix, b->width, b->height);
        }
        if (!paused) {
            gemu_machine_pace(s->machine, 0);
        } else {
            gemu_machine_pace_reset(s->machine);
            gemu_sleep_ms(1000 / 60);
        }
    }
    gemu_monitor_stop(s->monitor);
}
