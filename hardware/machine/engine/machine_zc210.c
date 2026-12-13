#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
/*
 * -M zclassic-2.10: Zelda Classic 2.10 as a GEMU machine.  -rom QUEST.qst
 * loads a quest and plays it (hardware/engine/zc210/ is the engine).  ZC's
 * own fonts.dat, zelda.dat (the subscreen's font and colours, the built-in
 * tunes) and sfx.dat (the sound effects) are found with -L DIR, else beside
 * the quest; the music's SoundFont is -soundfont FILE, else
 * sf2/default.sf2 there.
 *
 * The core machine: the engine is a device ("engine", type zc210) whose
 * state is the game's, all of it; a 60 Hz timer runs its frames; the
 * board's screen is the picture, and a 48 kHz stereo stream the sound
 * (the engine's sfx voices and MIDI synth).  Page Up/Down (and the monitor's
 * warp) jump about the quest, for trying things; Home goes back to the
 * select screen.  Typed keys go to the engine for name entry.
 *
 * Netplay (Netplay > Connect..., or the monitor's netplay command): a game
 * of the quest for up to 8 players over Kaillera, each with their own Link
 * (zc210_net.c), which isn't in ZC.  Everyone needs the same quest file:
 * the game's name carries a hash of it, and a game of another quest (or of
 * another emulator - the NES's) can't be joined.  The player's own game is
 * kept aside meanwhile; the jumps, Home and the warp are off.
 */
#include "engine.h"
#include "zc210.h"
#include "gemu/dev/device.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"
#include "gemu/audio_out.h"
#include "gemu/gemu_display.h"
#include "gemu/monitor.h"
#include "gemu/netplay.h"
#include "gemu/netplay_dialog.h"
#include "gemu/sha256.h"
#include "gemu/gemu.h"
#include "gemu/screendump.h"
#include "gemu/util.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FB_W ZC210_W
#define FB_H ZC210_H

/* ZC's buttons, then the jumps about the quest */
enum {
    ACT_DMAP_PREV = GEMU_ACTION(11),
    ACT_DMAP_NEXT = GEMU_ACTION(12),
    ACT_RESTART   = GEMU_ACTION(13),
};
#define ACT_GAME (GEMU_ACTION(11) - 1)    /* bits 0-10: ZC210_UP ... ZC210_MAP */

static const GemuActionDef zc210_actions[] = {
    { "up",        ZC210_UP,      "Up" },
    { "down",      ZC210_DOWN,    "Down" },
    { "left",      ZC210_LEFT,    "Left" },
    { "right",     ZC210_RIGHT,   "Right" },
    { "a",         ZC210_A,       "x" },
    { "b",         ZC210_B,       "z" },
    { "start",     ZC210_START,   "Return" },
    { "select",    ZC210_SELECT,  "Space" },
    { "l",         ZC210_L,       "a" },
    { "r",         ZC210_R,       "s" },
    { "map",       ZC210_MAP,     "m" },
    { "dmap_prev", ACT_DMAP_PREV, "PageUp" },
    { "dmap_next", ACT_DMAP_NEXT, "PageDown" },
    { "restart",   ACT_RESTART,   "Home" },
};

#define AUDIO_HZ 48000
/* With sound, the run loop keeps this much queued (3 frames' worth): the
 * device never runs dry, and the game runs at the audio's clock */
#define AUDIO_QUEUE_MAX (3u * (AUDIO_HZ / 60) * 2 * (unsigned)sizeof(float))

/* The engine device: the buttons (the game's state is the engine's); its
 * sound (not state: the game's is) */
typedef struct {
    uint32_t actions, prev_actions;
    GemuStream *sound;
    uint32_t keys[16];          /* typed since the last frame (a name being registered) */
    int      nkeys;
} Zc210Engine;

struct Zc210State {
    GemuMachine *machine;
    GemuDevice  *board, *engine;
    GemuTimer   *frame;
    GemuScreen  *screen;
    Zc210Engine *e;
    GemuDisplay *display;
    GemuMonitor *monitor;
    GemuAudioOut *audio;
    uint32_t     fb[FB_W * FB_H];
};

static void trim(char *dst, size_t n, const char *src);

/* ── Netplay ─────────────────────────────────────────────────────────────── */

#define NP_SYNC_FRAMES 300              /* compare the games every 5 s */

static Netplay       *g_np;
static NetplayDialog *g_np_dialog;
static uint64_t       g_np_frame;
static uint32_t       g_np_buttons[NETPLAY_MAX_PLAYERS];
static bool           g_np_have;        /* everyone's buttons for the next frame */

/* ZC's 11 buttons in Kaillera's 2 bytes: 0-7, then 8-10 above byte 1's
 * bit 0 (the session's reset bit, unused here) */
static void np_pack(uint32_t b, uint8_t out[NETPLAY_INPUT_BYTES])
{
    out[0] = (uint8_t)b;
    out[1] = (uint8_t)((b >> 8 & 7) << 1);
}

static uint32_t np_unpack(const uint8_t *in)
{
    return in[0] | (uint32_t)(in[1] >> 1 & 7) << 8;
}

static void np_begin(int player, int players)
{
    if (!zc210_np_begin(players, player - 1)) {
        netplay_note(g_np, "Couldn't start the game - leaving it");
        netplay_leave_game(g_np);
        return;
    }
    /* the names over the Links: the room's players, in order */
    NetplayUser u[NETPLAY_MAX_PLAYERS];
    NetplayInfo in;
    netplay_info(g_np, &in);
    int n = netplay_room(g_np, u, NETPLAY_MAX_PLAYERS);
    for (int p = 0; p < players; p++)
        zc210_np_set_name(p, p < n ? u[p].name : "");
    zc210_np_set_name(player - 1, in.user);
    g_np_frame = 0;
    g_np_have = false;
    netplay_note(g_np, "Quest started - player %d of %d", player, players);
    netplay_ready(g_np);
}

static void np_end(void)
{
    if (!zc210_np_active())
        return;
    zc210_np_end();
    g_np_have = false;
    netplay_note(g_np, "Netplay game over - back to your own game");
}

/* Before a frame: false while the others' buttons haven't come (run
 * nothing this time round).  Only once the last ones have been played: a
 * pass of the run loop needn't run a frame, and every machine has to play
 * every one of them */
static bool np_frame(uint32_t local)
{
    int player, players;
    if (g_np && netplay_take_start(g_np, &player, &players))
        np_begin(player, players);
    if (!zc210_np_active())
        return true;
    if (zc210_np_quit()) {              /* QUIT, when everyone was down */
        netplay_leave_game(g_np);
        np_end();
        return true;
    }
    uint8_t mine[NETPLAY_INPUT_BYTES], all[NETPLAY_MAX_PLAYERS * NETPLAY_INPUT_BYTES];
    np_pack(local, mine);
    int r = netplay_frame(g_np, mine, all, &players);
    if (r < 0) {
        np_end();
        return true;
    }
    if (r == 0)
        return false;
    for (int p = 0; p < NETPLAY_MAX_PLAYERS; p++)
        g_np_buttons[p] = p < players ? np_unpack(all + p * NETPLAY_INPUT_BYTES) : 0;
    g_np_have = true;
    return true;
}

static void np_run_frame(void)
{
    if (!g_np_have)
        return;
    g_np_have = false;
    zc210_np_frame(g_np_buttons);
    if (++g_np_frame % NP_SYNC_FRAMES == 0)
        netplay_sync_hash(g_np, g_np_frame, zc210_np_hash());
}

/* "the quest [hash]": what has to match for the games to stay in step */
static void np_game_name(const char *qst, char *out, size_t len)
{
    char base[256];
    const char *b = strrchr(qst, '/');
#ifdef _WIN32
    const char *b2 = strrchr(qst, '\\');
    if (b2 > b) b = b2;
#endif
    snprintf(base, sizeof base, "%s", b ? b + 1 : qst);
    char *dot = strrchr(base, '.');
    if (dot && dot != base) *dot = 0;
    uint8_t d[GEMU_SHA256_DIGEST_LEN] = { 0 };
    gemu_sha256_file(qst, d);
    snprintf(out, len, "%.100s [%02x%02x%02x%02x]", base, d[0], d[1], d[2], d[3]);
}

static GemuMonCmd cmd_netplay(GemuMonitor *mon, const char *args, void *ud)
{
    (void)ud;
    netplay_monitor(g_np, mon, args);
    return GEMU_MON_NONE;
}

static bool np_offline(void *ud)
{
    (void)ud;
    NetplayInfo in;
    netplay_info(g_np, &in);
    return in.state == NETPLAY_OFFLINE;
}

static bool np_online(void *ud) { return !np_offline(ud); }

static void np_show(void *ud)
{
    (void)ud;
    if (g_np_dialog) g_np_dialog->show(g_np_dialog);
}

static void np_disconnect(void *ud)
{
    (void)ud;
    netplay_disconnect(g_np);
}

/* ── The engine device ───────────────────────────────────────────────────── */

/* The game's sound to now (as it was since the last frame) */
static void engine_sound(void *ud, float *const *out, unsigned n)
{
    (void)ud;
    zc210_audio(out[0], out[1], n);
}

static void engine_frame(Zc210Engine *e)
{
    if (e->sound)
        gemu_stream_update(e->sound);
    uint32_t pressed = e->actions & ~e->prev_actions;
    e->prev_actions = e->actions;
    if (zc210_np_active()) {            /* (everyone's buttons, no jumps) */
        e->nkeys = 0;
        np_run_frame();
        return;
    }
    if (pressed & (ACT_DMAP_PREV | ACT_DMAP_NEXT)) {
        Zc210View v;
        zc210_info(&v);
        int d = v.dmap;
        if (pressed & ACT_DMAP_PREV) d = d > 0 ? d - 1 : v.dmaps - 1;
        if (pressed & ACT_DMAP_NEXT) d = d + 1 < v.dmaps ? d + 1 : 0;
        zc210_warp(d, -1);                /* the DMap's own starting screen */
    }
    if (pressed & ACT_RESTART)
        zc210_title();
    for (int i = 0; i < e->nkeys; i++)
        zc210_typed(e->keys[i]);
    e->nkeys = 0;
    zc210_frame(e->actions & ACT_GAME);
}

static bool engine_init(GemuDevice *d)
{
    Zc210Engine *e = d->priv;
    size_t n;
    void *game = zc210_state(&n);
    return GEMU_STATE_MEMBER(d, "", e, actions) && GEMU_STATE_MEMBER(d, "", e, prev_actions) &&
           gemu_state_add(d, "game", game, 1, n);
}

static void engine_reset(GemuDevice *d, GemuResetKind kind)
{
    Zc210Engine *e = d->priv;
    (void)kind;
    e->actions = e->prev_actions = 0;
    if (zc210_np_active())              /* (it'd be one player's only) */
        return;
    zc210_title();
}

static void engine_post_load(GemuDevice *d)
{
    (void)d;
    zc210_post_load();
}

static const char *const dmap_types[] = { "dungeon", "overworld", "cave", "BS overworld" };
static const char *const dirs[] = { "up", "down", "left", "right" };

static void engine_describe(GemuDevice *d, char *buf, size_t len)
{
    (void)d;
    Zc210View v;
    zc210_info(&v);
    snprintf(buf, len, "DMap %d of %d (map %d, level %d), screen %02X%s; Link at %d,%d facing %s%s",
             v.dmap, v.dmaps, v.map + 1, v.level, v.screen, v.valid ? "" : " (empty)",
             v.link_x, v.link_y, dirs[v.link_dir & 3], v.scrolling ? ", scrolling" : "");
}

static void cmd_warp(GemuDevice *d, GemuMonitor *mon, const char *args)
{
    char *end;
    long dmap = strtol(args, &end, 0);
    if (end == args) {
        gemu_monitor_printf(mon, "usage: warp <dmap> [screen, hex]\n");
        return;
    }
    if (zc210_np_active()) {
        gemu_monitor_printf(mon, "warp: not during a netplay game\n");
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
    zc210_warp((int)dmap, (int)screen);
    char buf[200];
    engine_describe(d, buf, sizeof buf);
    gemu_monitor_printf(mon, "%s\n", buf);
}

static void cmd_quest(GemuDevice *d, GemuMonitor *mon, const char *args)
{
    (void)d; (void)args;
    Zc210Quest q;
    Zc210View v;
    zc210_quest(&q);
    zc210_info(&v);
    char title[80], author[80];
    trim(title, sizeof title, q.title);
    trim(author, sizeof author, q.author);
    gemu_monitor_printf(mon, "title   %s\nauthor  %s\nsaved   by Zelda Classic %x.%02x (build %d)\n"
                        "DMaps   %d, maps %d, starting DMap %d\n",
                        title, author, q.zelda_version >> 8, q.zelda_version & 0xFF,
                        q.build, q.dmaps, q.maps, q.start_dmap);
    gemu_monitor_printf(mon, "now     DMap %d \"%s\" (%s, map %d, level %d), screen %02X%s\n"
                        "Link    at %d,%d facing %s; life %d/%d hearts\n",
                        v.dmap, v.dmap_name, v.type < 4 ? dmap_types[v.type] : "?",
                        v.map + 1, v.level, v.screen, v.valid ? "" : " (empty)",
                        v.link_x, v.link_y, dirs[v.link_dir & 3], v.life / 16, v.maxlife / 16);
}

static const GemuDeviceCmd engine_cmds[] = {
    { "warp",  "<dmap> [screen]", "Link to a DMap's screen (hex 00-7F: row, column)", cmd_warp },
    { "quest", "",                "show the quest and where Link is",               cmd_quest },
    { NULL, NULL, NULL, NULL },
};

static const GemuDeviceType zc210_type = {
    .name = "zc210", .desc = "Zelda Classic 2.10 engine",
    .size = sizeof(Zc210Engine), .commands = engine_cmds,
    .init = engine_init, .reset = engine_reset, .describe = engine_describe,
    .post_load = engine_post_load,
};

static const GemuDeviceType zc210_board_type = {
    .name = "zc210-board", .desc = "Zelda Classic screen (the picture)",
    .size = 0, .stateless = true,
};

/* ── The picture ─────────────────────────────────────────────────────────── */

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
    char d[200];
    engine_describe(s->engine, d, sizeof d);
    snprintf(buf, len, "Zelda Classic 2.10 engine (no CPU)\n  %s\n", d);
}

static bool zc210_screendump(void *ud, const char *path)
{
    Zc210State *s = ud;
    render(s);
    return gemu_screendump_argb(path, s->fb, FB_W, FB_H);
}

static void zc210_sound_out(void *ud, const float *samples, size_t frames)
{
    gemu_audio_queue(ud, samples, frames * 2);   /* (interleaved stereo: samples, not frames) */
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
        zc210_audio_rate(AUDIO_HZ);
        ok = (s->e->sound = gemu_stream_new(s->engine, "sound", 2, AUDIO_HZ, engine_sound, NULL)) != NULL;
    }
    if (ok) {
        gemu_mixer_set_output(s->machine, AUDIO_HZ, 2, s->audio ? zc210_sound_out : NULL, s->audio);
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
    zc210_set_soundfont(cfg->soundfont);
    /* the quest's save files: zclassic-2.10/QUEST.sav in GEMU's directory */
    {
        char path[1024], base[256];
        const char *b = strrchr(cfg->rom, '/');
#ifdef _WIN32
        const char *b2 = strrchr(cfg->rom, '\\');
        if (b2 > b) b = b2;
#endif
        snprintf(base, sizeof base, "%s", b ? b + 1 : cfg->rom);
        char *dot = strrchr(base, '.');
        if (dot && dot != base) *dot = 0;
        gemu_config_path(path, sizeof path, "x");
        gemu_ensure_parent_dir(path);      /* (GEMU's own directory first) */
        char sav[300];
        snprintf(sav, sizeof sav, "zclassic-2.10/%s.sav", base);
        gemu_config_path(path, sizeof path, sav);
        gemu_ensure_parent_dir(path);
        zc210_set_save_path(path);
    }
    if (!zc210_load(cfg->rom, cfg->sysdir, err, sizeof err)) {
        fprintf(stderr, "gemu: %s\n", err);
        return NULL;
    }
    if (zc210_warning())
        fprintf(stderr, "gemu: %s\n", zc210_warning());
    Zc210State *s = calloc(1, sizeof(*s));
    if (!s) {
        zc210_unload();
        return NULL;
    }
    if (gemu_display_wanted(cfg->display_type))
        s->audio = gemu_audio_open_channels("zclassic-2.10", AUDIO_HZ, 2);
    if (!zc210_core_build(s)) {
        gemu_audio_close(s->audio);
        gemu_machine_free(s->machine);
        zc210_unload();
        free(s);
        return NULL;
    }
    zc210_title();
    Zc210Quest q;
    zc210_quest(&q);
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
    /* netplay: GEMU's ZClassic only (not its NES, nor other emulators) */
    char game[NETPLAY_GAME_LEN];
    np_game_name(cfg->rom, game, sizeof game);
    g_np = netplay_create("GEMU " GEMU_VERSION_STR " ZClassic 2.10", game);
    if (g_np) {
        gemu_monitor_bind(s->monitor, "netplay", cmd_netplay, s);
#ifdef GEMU_GTK
        if (s->display && cfg->display_type == GEMU_DISPLAY_GTK) g_np_dialog = netplay_dialog_gtk_create(g_np);
#endif
#ifdef _WIN32
        if (gemu_display_type(s->display) == GEMU_DISPLAY_WIN32) g_np_dialog = netplay_dialog_win32_create(g_np);
        else
#endif
        if (s->display && gemu_display_is_sdl(cfg->display_type)) g_np_dialog = netplay_dialog_sdl_create(g_np);
        if (g_np_dialog) {
            gemu_display_add_netplay_item(s->display, "Connect...", np_show, np_offline, s);
            gemu_display_add_netplay_item(s->display, "Lobby...", np_show, np_online, s);
            gemu_display_add_netplay_item(s->display, "Disconnect", np_disconnect, np_online, s);
        }
    }
    return s;
}

void engine_zc210_destroy(Zc210State *s)
{
    if (!s)
        return;
    np_end();
    if (g_np_dialog) {
        g_np_dialog->destroy(g_np_dialog);
        g_np_dialog = NULL;
    }
    netplay_destroy(g_np);
    g_np = NULL;
    gemu_display_destroy(s->display);
    gemu_monitor_destroy(s->monitor);
    gemu_machine_free(s->machine);
    gemu_audio_close(s->audio);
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
            uint32_t c;
            while ((c = gemu_display_pop_raw_key(s->display)) != 0)
                if (s->e->nkeys < (int)(sizeof s->e->keys / sizeof s->e->keys[0]))
                    s->e->keys[s->e->nkeys++] = c;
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
        /* netplay: everyone's buttons for this frame, or wait for them
         * (paused: everyone waits) */
        bool np_waiting = !paused && !g_np_have && !np_frame(actions & ACT_GAME);
        if (!paused && !np_waiting) {
            s->e->actions = actions;
            gemu_machine_run_until(s->machine, gemu_timer_expires(s->frame));
            gemu_mixer_run(s->machine);
        }
        if (s->display) {
            gemu_display_set_paused(s->display, paused);
            const GemuBitmap *b = gemu_screen_render(s->screen);
            gemu_display_render(s->display, b->pix, b->width, b->height);
        }
        if (g_np_dialog)
            g_np_dialog->refresh(g_np_dialog);
        if (np_waiting) {
            gemu_sleep_ms(1);           /* (the network sets the pace) */
            gemu_machine_pace_reset(s->machine);
        } else if (!paused && s->audio) {
            while (gemu_audio_queued(s->audio) > AUDIO_QUEUE_MAX)
                gemu_sleep_ms(1);
        } else if (!paused) {
            gemu_machine_pace(s->machine, 0);
        } else {
            gemu_machine_pace_reset(s->machine);
            gemu_sleep_ms(1000 / 60);
        }
    }
    gemu_monitor_stop(s->monitor);
}
