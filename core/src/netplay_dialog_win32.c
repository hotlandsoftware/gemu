/*
 * Netplay > Connect... / Lobby... for the native Win32 window, -display
 * win32 (see gemu/netplay_dialog.h): the two pages netplay_dialog_gtk.c
 * makes for GTK, in Win32 controls - the connection form and the public
 * servers while offline, the lobby (games, users, Create / Join / Leave /
 * Start, the chat) once connected.  Enter connects, or sends what's typed
 * in the chat; Esc closes the window (the session goes on).
 */
#ifdef _WIN32
#include "gemu/netplay_dialog.h"
#include "gemu/gemu_display.h"
#include "gemu/win32_ui.h"
#include <stdio.h>
#include <string.h>

#define MAX_GAMES   512
#define MAX_USERS   512
#define MAX_LOG     300
#define MAX_SERVERS 400

enum {
    ID_MODE = 100, ID_NAME, ID_SERVER, ID_CONN, ID_CONNECT, ID_CLOSE, ID_REFRESH,
    ID_SERVERS, ID_CLOG, ID_GAMES, ID_USERS, ID_CREATE, ID_JOIN, ID_LEAVE, ID_START,
    ID_DISCONNECT, ID_CHAT, ID_SAY, ID_SEND, ID_STATUS,
};

#define CLASS_NAME L"GemuNetplayWindow"

typedef struct {
    NetplayDialog base;
    Netplay      *np;
    uint32_t      seen_version;
    NetplayInfo   info;
    HWND          hwnd, status;
    /* connect page */
    HWND          l_mode, mode, l_name, name, l_server, server, l_conn, conn, connect, close;
    HWND          l_servers, refresh, servers, clog;
    char          server_addr[MAX_SERVERS][64];    /* the rows' addresses, in order */
    int           n_servers_shown;
    bool          busy_shown, fetched, page_lobby, page_set;
    DWORD         last_ping;
    /* lobby page */
    HWND          games, l_users, users, b_create, b_join, b_leave, b_start, b_disconnect;
    HWND          chat, say, send;
    char          log_shown[MAX_LOG][NETPLAY_LINE_LEN];
    int           n_log_shown;
} W32NetplayDialog;

static bool lobby(const W32NetplayDialog *d) {
    return d->info.state != NETPLAY_OFFLINE && d->info.state != NETPLAY_CONNECTING;
}

static uint32_t selected_game(W32NetplayDialog *d) {
    int row = gemu_win32_lv_selected(d->games);
    if (row < 0) return 0;
    LVITEMW it = { .mask = LVIF_PARAM, .iItem = row };
    SendMessageW(d->games, LVM_GETITEMW, 0, (LPARAM)&it);
    return (uint32_t)it.lParam;
}

static void set_log(HWND edit, char (*lines)[NETPLAY_LINE_LEN], int n) {
    size_t cap = (size_t)n * (NETPLAY_LINE_LEN + 2) + 1, len = 0;
    char *s = malloc(cap);
    if (!s) return;
    s[0] = 0;
    for (int i = 0; i < n; i++)
        len += (size_t)snprintf(s + len, cap - len, "%s%s", lines[i], i + 1 < n ? "\r\n" : "");
    int wn = (int)len + 1;
    wchar_t *w = malloc((size_t)wn * sizeof(*w));
    if (w) {
        gemu_win32_utf16(s, w, wn);
        SetWindowTextW(edit, w);
        int end = GetWindowTextLengthW(edit);
        SendMessageW(edit, EM_SETSEL, (WPARAM)end, (LPARAM)end);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
        free(w);
    }
    free(s);
}

static void show_page(W32NetplayDialog *d, bool lobby_page) {
    if (d->page_set && d->page_lobby == lobby_page) return;
    d->page_set = true;
    d->page_lobby = lobby_page;
    HWND conn_page[] = { d->l_mode, d->mode, d->l_name, d->name, d->l_server, d->server, d->l_conn,
                         d->conn, d->connect, d->close, d->l_servers, d->refresh, d->servers, d->clog };
    HWND lobby_page_w[] = { d->games, d->l_users, d->users, d->b_create, d->b_join, d->b_leave,
                            d->b_start, d->b_disconnect, d->chat, d->say, d->send };
    for (size_t i = 0; i < sizeof(conn_page) / sizeof(*conn_page); i++)
        ShowWindow(conn_page[i], lobby_page ? SW_HIDE : SW_SHOW);
    for (size_t i = 0; i < sizeof(lobby_page_w) / sizeof(*lobby_page_w); i++)
        ShowWindow(lobby_page_w[i], lobby_page ? SW_SHOW : SW_HIDE);
    if (IsWindowVisible(d->hwnd)) SetFocus(lobby_page ? d->say : d->server);
}

static int by_users_desc(const void *a, const void *b) {
    return atoi(((const NetplayServer *)b)->users) - atoi(((const NetplayServer *)a)->users);
}

static int by_players_desc(const void *a, const void *b) {
    return atoi(((const NetplayGame *)b)->players) - atoi(((const NetplayGame *)a)->players);
}

static void reload(W32NetplayDialog *d) {
    static NetplayGame games[MAX_GAMES];
    static NetplayUser users[MAX_USERS];
    static NetplayServer sv[MAX_SERVERS];
    static char lines[MAX_LOG][NETPLAY_LINE_LEN];
    netplay_info(d->np, &d->info);
    d->seen_version = netplay_version(d->np);

    show_page(d, lobby(d));
    EnableWindow(d->connect, d->info.state == NETPLAY_OFFLINE);
    gemu_win32_set_text(d->connect, d->info.state == NETPLAY_CONNECTING ? "Connecting..." : "&Connect");

    /* the public servers (only rebuilt when they change, keeping the selection) */
    int ns = netplay_servers(d->np, sv, MAX_SERVERS);
    bool busy = netplay_servers_busy(d->np);
    EnableWindow(d->refresh, !busy);
    gemu_win32_set_text(d->refresh, busy ? "Fetching..." : "&Refresh list");
    if (ns != d->n_servers_shown || busy != d->busy_shown) {
        d->n_servers_shown = ns;
        d->busy_shown = busy;
        qsort(sv, (size_t)ns, sizeof(*sv), by_users_desc);   /* most users first */
        SendMessageW(d->servers, WM_SETREDRAW, FALSE, 0);
        SendMessageW(d->servers, LVM_DELETEALLITEMS, 0, 0);
        for (int i = 0; i < ns; i++) {
            char games_s[16];
            snprintf(games_s, sizeof(games_s), "%d", sv[i].games);
            gemu_win32_lv_set(d->servers, i, 0, sv[i].name, i);
            gemu_win32_lv_set(d->servers, i, 1, sv[i].address, 0);
            gemu_win32_lv_set(d->servers, i, 2, sv[i].users, 0);
            gemu_win32_lv_set(d->servers, i, 3, games_s, 0);
            gemu_win32_lv_set(d->servers, i, 5, sv[i].location, 0);
            snprintf(d->server_addr[i], sizeof(d->server_addr[i]), "%s", sv[i].address);
        }
        SendMessageW(d->servers, WM_SETREDRAW, TRUE, 0);
    }
    /* pings, in place, so the list doesn't jump */
    for (int r = 0; r < d->n_servers_shown; r++)
        for (int i = 0; i < ns; i++)
            if (!strcmp(sv[i].address, d->server_addr[r])) {
                char ping[16];
                snprintf(ping, sizeof(ping), sv[i].ping >= 0 ? "%d ms" : "-", sv[i].ping);
                gemu_win32_lv_set(d->servers, r, 4, ping, 0);
                break;
            }

    /* games, keeping the selection */
    uint32_t keep = selected_game(d);
    int ng = netplay_games(d->np, games, MAX_GAMES);
    qsort(games, (size_t)ng, sizeof(*games), by_players_desc);   /* most players first */
    static const char *const st[] = { "waiting", "playing", "syncing" };
    SendMessageW(d->games, WM_SETREDRAW, FALSE, 0);
    SendMessageW(d->games, LVM_DELETEALLITEMS, 0, 0);
    for (int i = 0; i < ng; i++) {
        gemu_win32_lv_set(d->games, i, 0, games[i].name, (LPARAM)games[i].id);
        gemu_win32_lv_set(d->games, i, 1, games[i].emulator, 0);
        gemu_win32_lv_set(d->games, i, 2, games[i].players, 0);
        gemu_win32_lv_set(d->games, i, 3, games[i].status < 3 ? st[games[i].status] : "?", 0);
        gemu_win32_lv_set(d->games, i, 4, games[i].owner, 0);
        if (games[i].id == keep) gemu_win32_lv_select(d->games, i);
    }
    SendMessageW(d->games, WM_SETREDRAW, TRUE, 0);

    /* users: the server's, or the players in our game */
    bool room = d->info.state >= NETPLAY_ROOM;
    int nu = room ? netplay_room(d->np, users, NETPLAY_MAX_PLAYERS) : netplay_users(d->np, users, MAX_USERS);
    SendMessageW(d->users, WM_SETREDRAW, FALSE, 0);
    SendMessageW(d->users, LVM_DELETEALLITEMS, 0, 0);
    for (int i = 0; i < nu; i++) {
        char name[64], ping[16];
        if (room) snprintf(name, sizeof(name), "P%d %s", i + 1, users[i].name);
        else snprintf(name, sizeof(name), "%s", users[i].name);
        snprintf(ping, sizeof(ping), "%u ms", users[i].ping);
        gemu_win32_lv_set(d->users, i, 0, name, 0);
        gemu_win32_lv_set(d->users, i, 1, ping, 0);
    }
    SendMessageW(d->users, WM_SETREDRAW, TRUE, 0);
    gemu_win32_set_text(d->l_users, room ? "In this game" : "Users");

    /* the log: only when it changed, so scrolling back isn't undone */
    int n = netplay_log(d->np, lines, MAX_LOG);
    if (n != d->n_log_shown || (n && memcmp(lines[n - 1], d->log_shown[n - 1], NETPLAY_LINE_LEN))) {
        memcpy(d->log_shown, lines, (size_t)n * NETPLAY_LINE_LEN);
        d->n_log_shown = n;
        set_log(d->chat, lines, n);
        set_log(d->clog, lines, n);
    }

    NetplayState s = d->info.state;
    EnableWindow(d->b_create, s == NETPLAY_LOBBY);
    EnableWindow(d->b_join, s == NETPLAY_LOBBY && selected_game(d));
    EnableWindow(d->b_leave, s >= NETPLAY_ROOM);
    EnableWindow(d->b_start, s == NETPLAY_ROOM && d->info.owner);

    char status[200];
    const NetplayInfo *in = &d->info;
    switch (s) {
    case NETPLAY_OFFLINE:    snprintf(status, sizeof(status), "Not connected.  This game: %s", netplay_game_name(d->np)); break;
    case NETPLAY_CONNECTING: snprintf(status, sizeof(status), "Connecting to %s...", in->server); break;
    case NETPLAY_LOBBY:      snprintf(status, sizeof(status), "%s on %s - pick a game and Join, or Create Game", in->user, in->server); break;
    case NETPLAY_ROOM:       snprintf(status, sizeof(status), "In game %u%s - %s", in->game_id, in->owner ? " (yours)" : "",
                                      in->owner ? "press Start when everyone's in" : "waiting for the owner to start"); break;
    case NETPLAY_STARTING:   snprintf(status, sizeof(status), "Starting - waiting for every player to be ready..."); break;
    case NETPLAY_PLAYING:    snprintf(status, sizeof(status), "Playing: player %d of %d, delay %d frames, frame %llu",
                                      in->player, in->players, in->delay, (unsigned long long)in->frame); break;
    }
    gemu_win32_set_text(d->status, status);
}

/* ── Actions ─────────────────────────────────────────────────────────────── */

static void on_connect(W32NetplayDialog *d) {
    if (d->info.state != NETPLAY_OFFLINE) return;
    char err[160], server[128], name[NETPLAY_NAME_LEN];
    gemu_win32_get_text(d->server, server, sizeof(server));
    gemu_win32_get_text(d->name, name, sizeof(name));
    int conn = (int)SendMessageW(d->conn, CB_GETCURSEL, 0, 0) + NETPLAY_CONN_MIN;
    if (!netplay_connect(d->np, NETPLAY_MODE_KAILLERA, server, name, conn, err, sizeof(err)))
        netplay_note(d->np, "%s", err);
    reload(d);
}

static void on_join(W32NetplayDialog *d) {
    uint32_t id = selected_game(d);
    if (id && d->info.state == NETPLAY_LOBBY) netplay_join_game(d->np, id);
}

static void on_say(W32NetplayDialog *d) {
    char text[256];
    gemu_win32_get_text(d->say, text, sizeof(text));
    if (*text) netplay_chat(d->np, text);
    SetWindowTextW(d->say, L"");
}

/* Picking a public server puts its address in the Server box. */
static void on_server_selected(W32NetplayDialog *d) {
    int row = gemu_win32_lv_selected(d->servers);
    if (row >= 0 && row < d->n_servers_shown) gemu_win32_set_text(d->server, d->server_addr[row]);
}

/* ── Layout ──────────────────────────────────────────────────────────────── */

static void layout(W32NetplayDialog *d) {
    RECT r;
    GetClientRect(d->hwnd, &r);
    int w = r.right, h = r.bottom, m = 8, row = 22, bh = 25, lw = 76;
    int status_y = h - m - 18;
    MoveWindow(d->status, m, status_y, w - 2 * m, 18, TRUE);
    int bottom = status_y - 6;                  /* the pages end here */

    /* connect page */
    int y = m, fw = w - 2 * m - lw;
    if (fw > 420) fw = 420;
    HWND labels[] = { d->l_mode, d->l_name, d->l_server, d->l_conn };
    HWND fields[] = { d->mode, d->name, d->server, d->conn };
    for (int i = 0; i < 4; i++) {
        MoveWindow(labels[i], m, y + 3, lw, row, TRUE);
        /* a drop-down's height counts its list */
        bool combo = fields[i] != d->name;
        MoveWindow(fields[i], m + lw, y, fw, combo ? 200 : row, TRUE);
        y += row + 6;
    }
    MoveWindow(d->connect, m, y, 90, bh, TRUE);
    MoveWindow(d->close, w - m - 90, y, 90, bh, TRUE);
    y += bh + 10;
    MoveWindow(d->l_servers, m, y + 5, w - 2 * m - 120, row, TRUE);
    MoveWindow(d->refresh, w - m - 110, y, 110, bh, TRUE);
    y += bh + 4;
    int clog_h = 90;
    MoveWindow(d->servers, m, y, w - 2 * m, bottom - clog_h - 6 - y, TRUE);
    MoveWindow(d->clog, m, bottom - clog_h, w - 2 * m, clog_h, TRUE);

    /* lobby page */
    int users_w = 240, lists_h = (bottom - m) * 55 / 100;
    MoveWindow(d->games, m, m, w - 3 * m - users_w, lists_h, TRUE);
    MoveWindow(d->l_users, w - m - users_w, m, users_w, 16, TRUE);
    MoveWindow(d->users, w - m - users_w, m + 18, users_w, lists_h - 18, TRUE);
    y = m + lists_h + 6;
    HWND bs[] = { d->b_create, d->b_join, d->b_leave, d->b_start };
    for (int i = 0; i < 4; i++) MoveWindow(bs[i], m + i * 100, y, 94, bh, TRUE);
    MoveWindow(d->b_disconnect, w - m - 94, y, 94, bh, TRUE);
    y += bh + 6;
    MoveWindow(d->chat, m, y, w - 2 * m, bottom - row - 6 - y, TRUE);
    MoveWindow(d->say, m, bottom - row, w - 3 * m - 80, row, TRUE);
    MoveWindow(d->send, w - m - 80, bottom - row - 1, 80, bh - 1, TRUE);
}

/* ── Window ──────────────────────────────────────────────────────────────── */

static void w32_hide(NetplayDialog *base) {
    ShowWindow(((W32NetplayDialog *)base)->hwnd, SW_HIDE);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    W32NetplayDialog *d = (W32NetplayDialog *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!d) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        layout(d);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 640;
        mm->ptMinTrackSize.y = 420;
        return 0;
    }
    case WM_CLOSE:
        w32_hide(&d->base);
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED && LOWORD(wp) != IDOK && LOWORD(wp) != IDCANCEL) break;
        switch (LOWORD(wp)) {
        case ID_CONNECT:    on_connect(d); break;
        case ID_REFRESH:    netplay_refresh_servers(d->np); reload(d); break;
        case ID_CREATE:     netplay_create_game(d->np); break;
        case ID_JOIN:       on_join(d); break;
        case ID_LEAVE:      netplay_leave_game(d->np); break;
        case ID_START:      netplay_start_game(d->np); break;
        case ID_DISCONNECT: netplay_disconnect(d->np); break;
        case ID_SEND:       on_say(d); break;
        case IDOK:                                  /* Enter */
            if (lobby(d)) on_say(d);
            else on_connect(d);
            break;
        case ID_CLOSE: case IDCANCEL:               /* Esc */
            w32_hide(&d->base);
            break;
        }
        return 0;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (nm->code == NM_DBLCLK) {
            if (nm->idFrom == ID_SERVERS) { on_server_selected(d); on_connect(d); }
            else if (nm->idFrom == ID_GAMES) on_join(d);
            return 0;
        }
        if (nm->code == LVN_ITEMCHANGED) {
            NMLISTVIEW *lv = (NMLISTVIEW *)lp;
            bool picked = (lv->uChanged & LVIF_STATE) && (lv->uNewState & LVIS_SELECTED) &&
                          !(lv->uOldState & LVIS_SELECTED);
            if (picked && nm->idFrom == ID_SERVERS) on_server_selected(d);
            if (nm->idFrom == ID_GAMES)
                EnableWindow(d->b_join, d->info.state == NETPLAY_LOBBY && selected_game(d));
            return 0;
        }
        break;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ── NetplayDialog ───────────────────────────────────────────────────────── */

static void w32_show(NetplayDialog *base) {
    W32NetplayDialog *d = (W32NetplayDialog *)base;
    if (!d->fetched) {                  /* the public lists, the first time */
        d->fetched = true;
        netplay_refresh_servers(d->np);
    }
    reload(d);
    gemu_win32_present(d->hwnd);
    SetFocus(lobby(d) ? d->say : d->server);
}

static bool w32_visible(const NetplayDialog *base) {
    return IsWindowVisible(((const W32NetplayDialog *)base)->hwnd) != 0;
}

static void w32_refresh(NetplayDialog *base) {
    W32NetplayDialog *d = (W32NetplayDialog *)base;
    if (!w32_visible(base)) return;
    DWORD now = GetTickCount();
    if (!lobby(d) && d->n_servers_shown && now - d->last_ping > 5000) {   /* every 5 s */
        d->last_ping = now;
        netplay_ping_servers(d->np);
    }
    if (netplay_version(d->np) != d->seen_version) reload(d);
}

static void w32_destroy(NetplayDialog *base) {
    W32NetplayDialog *d = (W32NetplayDialog *)base;
    if (!d) return;
    gemu_win32_dialog_remove(d->hwnd);
    SetWindowLongPtrW(d->hwnd, GWLP_USERDATA, 0);
    DestroyWindow(d->hwnd);
    free(d);
}

static HWND list_view(W32NetplayDialog *d, int id) {
    HWND lv = gemu_win32_control(d->hwnd, WS_EX_CLIENTEDGE, WC_LISTVIEWW, "",
                                 WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, id);
    SendMessageW(lv, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT);
    return lv;
}

static HWND log_edit(W32NetplayDialog *d, int id) {
    HWND e = gemu_win32_control(d->hwnd, WS_EX_CLIENTEDGE, L"EDIT", "",
                                ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, id);
    SendMessageW(e, WM_SETFONT, (WPARAM)GetStockObject(ANSI_FIXED_FONT), TRUE);
    return e;
}

static HWND label(W32NetplayDialog *d, const char *text) {
    return gemu_win32_control(d->hwnd, 0, L"STATIC", text, SS_LEFTNOWORDWRAP, -1);
}

static HWND push(W32NetplayDialog *d, const char *text, int id) {
    return gemu_win32_control(d->hwnd, 0, L"BUTTON", text, WS_TABSTOP | BS_PUSHBUTTON, id);
}

NetplayDialog *netplay_dialog_win32_create(Netplay *np) {
    if (!np) return NULL;
    HINSTANCE inst = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    if (!InitCommonControlsEx(&icc)) {          /* NT 3.5: no Netplay menu */
        gemu_needs_comctl32(NULL, "Netplay's window", false);
        return NULL;
    }
    static bool registered;
    if (!registered) {
        WNDCLASSW wc = {
            .lpfnWndProc = wndproc, .hInstance = inst, .lpszClassName = CLASS_NAME,
            .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
            .hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)),
            .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
        };
        registered = RegisterClassW(&wc) != 0;
        if (!registered) return NULL;
    }
    W32NetplayDialog *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->base = (NetplayDialog){ w32_show, w32_hide, w32_visible, w32_refresh, w32_destroy };
    d->np = np;

    char title[200];
    gemu_window_title(title, sizeof(title), "Netplay", false);
    wchar_t wt[200];
    gemu_win32_utf16(title, wt, 200);
    RECT r = { 0, 0, 860, 560 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    d->hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, CLASS_NAME, wt, WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                              NULL, NULL, inst, NULL);
    if (!d->hwnd) { free(d); return NULL; }

    /* connect page */
    d->l_mode = label(d, "Mode:");
    d->mode = gemu_win32_control(d->hwnd, 0, L"COMBOBOX", "", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, ID_MODE);
    for (int m = 0; m < NETPLAY_N_MODES; m++) {
        wchar_t w[64];
        gemu_win32_utf16(netplay_mode_name((NetplayMode)m), w, 64);
        SendMessageW(d->mode, CB_ADDSTRING, 0, (LPARAM)w);
    }
    SendMessageW(d->mode, CB_SETCURSEL, 0, 0);

    char user[NETPLAY_NAME_LEN];
    int conn;
    netplay_last_settings(user, sizeof(user), &conn);
    d->l_name = label(d, "Name:");
    d->name = gemu_win32_control(d->hwnd, WS_EX_CLIENTEDGE, L"EDIT", user, WS_TABSTOP | ES_AUTOHSCROLL, ID_NAME);
    SendMessageW(d->name, EM_SETLIMITTEXT, NETPLAY_NAME_LEN - 1, 0);

    d->l_server = label(d, "Server:");
    d->server = gemu_win32_control(d->hwnd, 0, L"COMBOBOX", "",
                                   WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, ID_SERVER);
    char recent[8][128];
    int n = netplay_recent_servers(recent, 8);
    for (int i = 0; i < n; i++) {
        wchar_t w[128];
        gemu_win32_utf16(recent[i], w, 128);
        SendMessageW(d->server, CB_ADDSTRING, 0, (LPARAM)w);
    }
    if (n) SendMessageW(d->server, CB_SETCURSEL, 0, 0);

    d->l_conn = label(d, "Connection:");
    d->conn = gemu_win32_control(d->hwnd, 0, L"COMBOBOX", "", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, ID_CONN);
    for (int c = NETPLAY_CONN_MIN; c <= NETPLAY_CONN_MAX; c++) {
        char text[64];
        wchar_t w[64];
        snprintf(text, sizeof(text), "%s (%d frame%s a packet)", netplay_conn_name(c), c, c == 1 ? "" : "s");
        gemu_win32_utf16(text, w, 64);
        SendMessageW(d->conn, CB_ADDSTRING, 0, (LPARAM)w);
    }
    SendMessageW(d->conn, CB_SETCURSEL, (WPARAM)(conn - NETPLAY_CONN_MIN), 0);

    d->connect = push(d, "&Connect", ID_CONNECT);
    d->close = push(d, "C&lose", ID_CLOSE);
    d->l_servers = label(d, "Public servers (double-click to connect):");
    d->refresh = push(d, "&Refresh list", ID_REFRESH);
    d->servers = list_view(d, ID_SERVERS);
    static const char *const s_cols[] = { "Server", "Address", "Users", "Games", "Ping", "Location" };
    static const int s_w[] = { 260, 170, 60, 55, 60, 160 };
    for (int i = 0; i < 6; i++) gemu_win32_lv_column(d->servers, i, s_cols[i], s_w[i]);
    d->clog = log_edit(d, ID_CLOG);

    /* lobby page */
    d->games = list_view(d, ID_GAMES);
    static const char *const g_cols[] = { "Game", "Emulator", "Players", "Status", "Owner" };
    static const int g_w[] = { 230, 130, 55, 60, 100 };
    for (int i = 0; i < 5; i++) gemu_win32_lv_column(d->games, i, g_cols[i], g_w[i]);
    d->l_users = label(d, "Users");
    d->users = list_view(d, ID_USERS);
    gemu_win32_lv_column(d->users, 0, "Name", 160);
    gemu_win32_lv_column(d->users, 1, "Ping", 60);
    d->b_create = push(d, "C&reate Game", ID_CREATE);
    d->b_join = push(d, "&Join", ID_JOIN);
    d->b_leave = push(d, "&Leave", ID_LEAVE);
    d->b_start = push(d, "&Start", ID_START);
    d->b_disconnect = push(d, "&Disconnect", ID_DISCONNECT);
    d->chat = log_edit(d, ID_CHAT);
    d->say = gemu_win32_control(d->hwnd, WS_EX_CLIENTEDGE, L"EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL, ID_SAY);
    SendMessageW(d->say, EM_SETLIMITTEXT, 120, 0);
    d->send = push(d, "Se&nd", ID_SEND);

    d->status = label(d, "");

    SetWindowLongPtrW(d->hwnd, GWLP_USERDATA, (LONG_PTR)d);
    layout(d);
    show_page(d, false);
    gemu_win32_dialog_add(d->hwnd);
    return &d->base;
}
#endif /* _WIN32 */
