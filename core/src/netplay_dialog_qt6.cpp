/*
 * Netplay > Connect... / Lobby... for the Qt 6 window (see
 * gemu/netplay_dialog.h): netplay_dialog_gtk.c's two pages in Qt Widgets -
 * the connection form and the public servers while offline, the lobby
 * (games, users, Create / Join / Leave / Start, the chat) once connected.
 */
#ifdef GEMU_QT6
extern "C" {
#include "gemu/netplay_dialog.h"
}
#include <QCloseEvent>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_GAMES   512
#define MAX_USERS   512
#define MAX_LOG     300
#define MAX_SERVERS 400
#define NO_PING     999999      /* sorts after every real ping */
#define SORT_ROLE   (Qt::UserRole + 1)

namespace {

enum { G_NAME, G_EMULATOR, G_PLAYERS, G_STATUS, G_OWNER };
enum { U_NAME, U_PING };
enum { S_NAME, S_ADDRESS, S_USERS, S_GAMES, S_PING, S_LOCATION };

/* Kaillera names come in whatever encoding the server's people use
 * (Latin-1, Shift-JIS, GBK...): UTF-8 shows as it is, anything else with
 * '?' for its non-ASCII bytes, as in GTK's */
bool valid_utf8(const unsigned char *s) {
    while (*s) {
        int n = *s < 0x80 ? 0 : (*s & 0xE0) == 0xC0 ? 1 : (*s & 0xF0) == 0xE0 ? 2 : (*s & 0xF8) == 0xF0 ? 3 : -1;
        if (n < 0 || (n == 1 && *s < 0xC2)) return false;
        s++;
        for (int i = 0; i < n; i++, s++)
            if ((*s & 0xC0) != 0x80) return false;
    }
    return true;
}

QString text(const char *s) {
    if (valid_utf8((const unsigned char *)s)) return QString::fromUtf8(s);
    QByteArray b(s);
    for (char &c : b) if ((unsigned char)c >= 0x80) c = '?';
    return QString::fromLatin1(b);
}

/* A row whose columns sort by SORT_ROLE where one is set (numbers), else
 * by their text */
class Row : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &o) const override {
        int c = treeWidget() ? treeWidget()->sortColumn() : 0;
        QVariant a = data(c, SORT_ROLE), b = o.data(c, SORT_ROLE);
        if (a.isValid() && b.isValid()) return a.toInt() < b.toInt();
        return text(c).localeAwareCompare(o.text(c)) < 0;
    }
};

QTreeWidget *list(std::initializer_list<const char *> titles, int stretch) {
    QTreeWidget *t = new QTreeWidget;
    QStringList h;
    for (const char *s : titles) h << QString::fromLatin1(s);
    t->setHeaderLabels(h);
    t->setRootIsDecorated(false);
    t->setUniformRowHeights(true);
    t->setAllColumnsShowFocus(true);
    t->setSortingEnabled(true);
    t->header()->setStretchLastSection(false);
    t->header()->setSectionResizeMode(QHeaderView::Interactive);
    t->header()->setSectionResizeMode(stretch, QHeaderView::Stretch);
    return t;
}

QPlainTextEdit *log_view() {
    QPlainTextEdit *v = new QPlainTextEdit;
    v->setReadOnly(true);
    v->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    v->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    return v;
}

class NetplayWindow : public QWidget {
public:
    explicit NetplayWindow(Netplay *np);
    void reload();
    void show_it();
    void tick();

protected:
    void closeEvent(QCloseEvent *e) override { e->ignore(); hide(); }

private:
    Netplay        *np;
    uint32_t        seen_version = 0;
    NetplayInfo     info{};
    QStackedWidget *stack;
    QLabel         *status;
    QWidget        *connect_page, *lobby_page;
    QLineEdit      *name;                                   /* connect page */
    QComboBox      *server, *conn;
    QPushButton    *b_connect, *b_refresh;
    QTreeWidget    *servers;
    QPlainTextEdit *clog;
    int             n_servers_shown = -1;
    bool            busy_shown = false, fetched = false;
    QElapsedTimer   last_ping;
    QTreeWidget    *games, *users;                          /* lobby page */
    QLabel         *users_label;
    QPlainTextEdit *chat;
    QLineEdit      *say;
    QPushButton    *b_create, *b_join, *b_leave, *b_start;
    QStringList     log_shown;

    bool lobby() const { return info.state != NETPLAY_OFFLINE && info.state != NETPLAY_CONNECTING; }
    uint32_t selected_game() const {
        QTreeWidgetItem *it = games->currentItem();
        return it && it->isSelected() ? it->data(G_NAME, Qt::UserRole).toUInt() : 0;
    }
    void do_connect();
    void join() { if (uint32_t id = selected_game()) netplay_join_game(np, id); }
    void send() {
        netplay_chat(np, say->text().toUtf8().constData());
        say->clear();
    }
    QWidget *make_connect_page();
    QWidget *make_lobby_page();
};

void set_log(QPlainTextEdit *v, const QStringList &lines) {
    v->setPlainText(lines.join(QLatin1Char('\n')));
    v->verticalScrollBar()->setValue(v->verticalScrollBar()->maximum());
}

void NetplayWindow::reload() {
    static NetplayGame games_buf[MAX_GAMES];
    static NetplayUser users_buf[MAX_USERS];
    static NetplayServer sv[MAX_SERVERS];
    static char lines[MAX_LOG][NETPLAY_LINE_LEN];
    netplay_info(np, &info);
    seen_version = netplay_version(np);
    /* rows stay put while they're filled; sorted again at the end */
    for (QTreeWidget *t : { servers, games, users }) t->setSortingEnabled(false);

    stack->setCurrentWidget(lobby() ? lobby_page : connect_page);
    b_connect->setEnabled(info.state == NETPLAY_OFFLINE);
    b_connect->setText(info.state == NETPLAY_CONNECTING ? QStringLiteral("Connecting...")
                                                        : QStringLiteral("&Connect"));

    /* the public servers (only rebuilt when they change, keeping the selection) */
    int ns = netplay_servers(np, sv, MAX_SERVERS);
    bool busy = netplay_servers_busy(np);
    b_refresh->setEnabled(!busy);
    b_refresh->setText(busy ? QStringLiteral("Fetching...") : QStringLiteral("&Refresh list"));
    if (ns != n_servers_shown || busy != busy_shown) {
        n_servers_shown = ns;
        busy_shown = busy;
        servers->clear();
        for (int i = 0; i < ns; i++) {
            Row *r = new Row(servers);
            r->setText(S_NAME, text(sv[i].name));
            r->setText(S_ADDRESS, text(sv[i].address));
            r->setText(S_USERS, text(sv[i].users));
            r->setData(S_USERS, SORT_ROLE, atoi(sv[i].users));
            r->setText(S_GAMES, QString::number(sv[i].games));
            r->setData(S_GAMES, SORT_ROLE, sv[i].games);
            r->setText(S_LOCATION, text(sv[i].location));
            r->setData(S_PING, SORT_ROLE, NO_PING);
            r->setText(S_PING, QStringLiteral("-"));
        }
    }
    /* pings, in place, so the list doesn't jump */
    for (int r = 0; r < servers->topLevelItemCount(); r++) {
        QTreeWidgetItem *it = servers->topLevelItem(r);
        for (int i = 0; i < ns; i++)
            if (it->text(S_ADDRESS) == text(sv[i].address)) {
                it->setText(S_PING, sv[i].ping >= 0 ? QStringLiteral("%1 ms").arg(sv[i].ping) : QStringLiteral("-"));
                it->setData(S_PING, SORT_ROLE, sv[i].ping >= 0 ? sv[i].ping : NO_PING);
                break;
            }
    }

    /* games, keeping the selection */
    uint32_t keep = selected_game();
    int ng = netplay_games(np, games_buf, MAX_GAMES);
    static const char *const st[] = { "waiting", "playing", "syncing" };
    games->clear();
    for (int i = 0; i < ng; i++) {
        Row *r = new Row(games);
        r->setText(G_NAME, text(games_buf[i].name));
        r->setData(G_NAME, Qt::UserRole, games_buf[i].id);
        r->setText(G_EMULATOR, text(games_buf[i].emulator));
        r->setText(G_PLAYERS, text(games_buf[i].players));
        r->setData(G_PLAYERS, SORT_ROLE, atoi(games_buf[i].players));
        r->setText(G_STATUS, QString::fromLatin1(games_buf[i].status < 3 ? st[games_buf[i].status] : "?"));
        r->setText(G_OWNER, text(games_buf[i].owner));
        if (games_buf[i].id == keep) {
            games->setCurrentItem(r);
            r->setSelected(true);
        }
    }

    /* users: the server's, or the players in our game */
    bool room = info.state >= NETPLAY_ROOM;
    int nu = room ? netplay_room(np, users_buf, NETPLAY_MAX_PLAYERS) : netplay_users(np, users_buf, MAX_USERS);
    users->clear();
    for (int i = 0; i < nu; i++) {
        Row *r = new Row(users);
        r->setText(U_NAME, room ? QStringLiteral("P%1 %2").arg(i + 1).arg(text(users_buf[i].name))
                                : text(users_buf[i].name));
        r->setText(U_PING, QStringLiteral("%1 ms").arg(users_buf[i].ping));
        r->setData(U_PING, SORT_ROLE, (int)users_buf[i].ping);
    }
    users_label->setText(room ? QStringLiteral("In this game") : QStringLiteral("Users"));
    for (QTreeWidget *t : { servers, games, users }) t->setSortingEnabled(true);

    /* the log: only when it changed, so scrolling back isn't undone */
    int n = netplay_log(np, lines, MAX_LOG);
    QStringList now;
    for (int i = 0; i < n; i++) now << text(lines[i]);
    if (now != log_shown) {
        log_shown = now;
        set_log(chat, now);
        set_log(clog, now);
    }

    NetplayState s = info.state;
    b_create->setEnabled(s == NETPLAY_LOBBY);
    b_join->setEnabled(s == NETPLAY_LOBBY && selected_game());
    b_leave->setEnabled(s >= NETPLAY_ROOM);
    b_start->setEnabled(s == NETPLAY_ROOM && info.owner);

    const NetplayInfo *in = &info;
    QString msg;
    switch (s) {
    case NETPLAY_OFFLINE:    msg = QStringLiteral("Not connected.  This game: %1").arg(text(netplay_game_name(np))); break;
    case NETPLAY_CONNECTING: msg = QStringLiteral("Connecting to %1...").arg(text(in->server)); break;
    case NETPLAY_LOBBY:      msg = QStringLiteral("%1 on %2 - pick a game and Join, or Create Game")
                                   .arg(text(in->user), text(in->server)); break;
    case NETPLAY_ROOM:       msg = QStringLiteral("In game %1%2 - %3").arg(in->game_id)
                                   .arg(in->owner ? QStringLiteral(" (yours)") : QString())
                                   .arg(in->owner ? QStringLiteral("press Start when everyone's in")
                                                  : QStringLiteral("waiting for the owner to start")); break;
    case NETPLAY_STARTING:   msg = QStringLiteral("Starting - waiting for every player to be ready..."); break;
    case NETPLAY_PLAYING:    msg = QStringLiteral("Playing: player %1 of %2, delay %3 frames, frame %4")
                                   .arg(in->player).arg(in->players).arg(in->delay)
                                   .arg((unsigned long long)in->frame); break;
    default:                 break;
    }
    status->setText(msg);
}

void NetplayWindow::do_connect() {
    char err[160];
    int c = conn->currentIndex() + NETPLAY_CONN_MIN;
    if (!netplay_connect(np, NETPLAY_MODE_KAILLERA, server->currentText().toUtf8().constData(),
                         name->text().toUtf8().constData(), c, err, sizeof(err)))
        netplay_note(np, "%s", err);
    reload();
}

QWidget *NetplayWindow::make_connect_page() {
    QWidget *page = new QWidget;
    QVBoxLayout *box = new QVBoxLayout(page);
    box->setContentsMargins(0, 0, 0, 0);
    QGridLayout *grid = new QGridLayout;

    QComboBox *mode = new QComboBox;
    for (int m = 0; m < NETPLAY_N_MODES; m++) mode->addItem(QString::fromUtf8(netplay_mode_name((NetplayMode)m)));
    grid->addWidget(new QLabel(QStringLiteral("Mode:")), 0, 0);
    grid->addWidget(mode, 0, 1);

    char user[NETPLAY_NAME_LEN];
    int last_conn;
    netplay_last_settings(user, sizeof(user), &last_conn);
    name = new QLineEdit(text(user));
    name->setMaxLength(NETPLAY_NAME_LEN - 1);
    grid->addWidget(new QLabel(QStringLiteral("Name:")), 1, 0);
    grid->addWidget(name, 1, 1);

    server = new QComboBox;
    server->setEditable(true);
    char recent[8][128];
    int n = netplay_recent_servers(recent, 8);
    for (int i = 0; i < n; i++) server->addItem(text(recent[i]));
    if (n) server->setCurrentIndex(0);
    server->lineEdit()->setPlaceholderText(QStringLiteral("host[:port]"));
    server->setMinimumContentsLength(40);
    connect(server->lineEdit(), &QLineEdit::returnPressed, this, [this]() { do_connect(); });
    grid->addWidget(new QLabel(QStringLiteral("Server:")), 2, 0);
    grid->addWidget(server, 2, 1);

    conn = new QComboBox;
    for (int c = NETPLAY_CONN_MIN; c <= NETPLAY_CONN_MAX; c++)
        conn->addItem(QStringLiteral("%1 (%2 frame%3 a packet)").arg(QString::fromUtf8(netplay_conn_name(c)))
                      .arg(c).arg(c == 1 ? "" : "s"));
    conn->setCurrentIndex(last_conn - NETPLAY_CONN_MIN);
    grid->addWidget(new QLabel(QStringLiteral("Connection:")), 3, 0);
    grid->addWidget(conn, 3, 1);
    grid->setColumnStretch(1, 1);
    box->addLayout(grid);

    QHBoxLayout *row = new QHBoxLayout;
    b_connect = new QPushButton(QStringLiteral("&Connect"));
    connect(b_connect, &QPushButton::clicked, this, [this]() { do_connect(); });
    QPushButton *close = new QPushButton(QStringLiteral("C&lose"));
    connect(close, &QPushButton::clicked, this, &QWidget::hide);
    row->addWidget(b_connect);
    row->addStretch(1);
    row->addWidget(close);
    box->addLayout(row);

    /* the public servers */
    QHBoxLayout *srow = new QHBoxLayout;
    srow->addWidget(new QLabel(QStringLiteral("Public servers (double-click to connect):")));
    srow->addStretch(1);
    b_refresh = new QPushButton(QStringLiteral("&Refresh list"));
    connect(b_refresh, &QPushButton::clicked, this, [this]() {
        netplay_refresh_servers(np);
        reload();
    });
    srow->addWidget(b_refresh);
    box->addLayout(srow);
    servers = list({ "Server", "Address", "Users", "Games", "Ping", "Location" }, S_NAME);
    servers->sortByColumn(S_USERS, Qt::DescendingOrder);   /* most users first */
    /* picking a public server puts its address in the Server box */
    connect(servers, &QTreeWidget::itemSelectionChanged, this, [this]() {
        QTreeWidgetItem *it = servers->currentItem();
        if (it && it->isSelected()) server->setEditText(it->text(S_ADDRESS));
    });
    connect(servers, &QTreeWidget::itemActivated, this, [this]() { do_connect(); });
    box->addWidget(servers, 1);

    clog = log_view();
    clog->setFixedHeight(90);
    box->addWidget(clog);
    return page;
}

QWidget *NetplayWindow::make_lobby_page() {
    QWidget *page = new QWidget;
    QVBoxLayout *box = new QVBoxLayout(page);
    box->setContentsMargins(0, 0, 0, 0);
    QSplitter *lists = new QSplitter(Qt::Horizontal);

    games = list({ "Game", "Emulator", "Players", "Status", "Owner" }, G_NAME);
    games->sortByColumn(G_PLAYERS, Qt::DescendingOrder);   /* most players first */
    connect(games, &QTreeWidget::itemActivated, this, [this]() { join(); });
    connect(games, &QTreeWidget::itemSelectionChanged, this, [this]() {
        b_join->setEnabled(info.state == NETPLAY_LOBBY && selected_game());
    });
    lists->addWidget(games);

    QWidget *ubox = new QWidget;
    QVBoxLayout *ul = new QVBoxLayout(ubox);
    ul->setContentsMargins(0, 0, 0, 0);
    ul->setSpacing(2);
    users_label = new QLabel(QStringLiteral("Users"));
    ul->addWidget(users_label);
    users = list({ "Name", "Ping" }, U_NAME);
    users->sortByColumn(U_NAME, Qt::AscendingOrder);
    ul->addWidget(users);
    lists->addWidget(ubox);
    lists->setStretchFactor(0, 1);
    lists->setSizes({ 600, 240 });
    box->addWidget(lists, 1);

    QHBoxLayout *row = new QHBoxLayout;
    b_create = new QPushButton(QStringLiteral("C&reate Game"));
    b_join   = new QPushButton(QStringLiteral("&Join"));
    b_leave  = new QPushButton(QStringLiteral("&Leave"));
    b_start  = new QPushButton(QStringLiteral("&Start"));
    QPushButton *b_disconnect = new QPushButton(QStringLiteral("&Disconnect"));
    connect(b_create, &QPushButton::clicked, this, [this]() { netplay_create_game(np); });
    connect(b_join, &QPushButton::clicked, this, [this]() { join(); });
    connect(b_leave, &QPushButton::clicked, this, [this]() { netplay_leave_game(np); });
    connect(b_start, &QPushButton::clicked, this, [this]() { netplay_start_game(np); });
    connect(b_disconnect, &QPushButton::clicked, this, [this]() { netplay_disconnect(np); });
    for (QPushButton *b : { b_create, b_join, b_leave, b_start }) row->addWidget(b);
    row->addStretch(1);
    row->addWidget(b_disconnect);
    box->addLayout(row);

    chat = log_view();
    box->addWidget(chat, 1);
    QHBoxLayout *sayrow = new QHBoxLayout;
    say = new QLineEdit;
    say->setMaxLength(120);
    connect(say, &QLineEdit::returnPressed, this, [this]() { send(); });
    QPushButton *b_send = new QPushButton(QStringLiteral("Se&nd"));
    connect(b_send, &QPushButton::clicked, this, [this]() { send(); });
    sayrow->addWidget(say, 1);
    sayrow->addWidget(b_send);
    box->addLayout(sayrow);
    return page;
}

NetplayWindow::NetplayWindow(Netplay *np_) : np(np_) {
    setWindowTitle(QStringLiteral("GEMU - Netplay"));
    resize(860, 560);
    QVBoxLayout *box = new QVBoxLayout(this);
    stack = new QStackedWidget;
    connect_page = make_connect_page();
    lobby_page = make_lobby_page();
    stack->addWidget(connect_page);
    stack->addWidget(lobby_page);
    box->addWidget(stack, 1);
    status = new QLabel;
    box->addWidget(status);
    last_ping.start();
}

void NetplayWindow::show_it() {
    if (!fetched) {                     /* the public lists, the first time */
        fetched = true;
        netplay_refresh_servers(np);
    }
    reload();
    show();
    raise();
    activateWindow();
    if (lobby()) say->setFocus();
    else server->setFocus();
}

void NetplayWindow::tick() {
    if (!isVisible()) return;
    if (!lobby() && n_servers_shown > 0 && last_ping.elapsed() > 5000) {   /* every 5 s */
        last_ping.restart();
        netplay_ping_servers(np);
    }
    if (netplay_version(np) != seen_version) reload();
}

struct QtNetplayDialog {
    NetplayDialog  base;        /* first: the NetplayDialog * is this */
    NetplayWindow *w;
};

NetplayWindow *win(const NetplayDialog *b) { return ((const QtNetplayDialog *)b)->w; }
void qt_show(NetplayDialog *b) { win(b)->show_it(); }
void qt_hide(NetplayDialog *b) { win(b)->hide(); }
bool qt_visible(const NetplayDialog *b) { return win(b)->isVisible(); }
void qt_refresh(NetplayDialog *b) { win(b)->tick(); }
void qt_destroy(NetplayDialog *b) {
    if (!b) return;
    delete win(b);
    delete (QtNetplayDialog *)b;
}

} // namespace

extern "C" NetplayDialog *netplay_dialog_qt6_create(Netplay *np) {
    if (!np) return nullptr;
    QtNetplayDialog *d = new QtNetplayDialog;
    d->base = NetplayDialog{ qt_show, qt_hide, qt_visible, qt_refresh, qt_destroy };
    d->w = new NetplayWindow(np);
    return &d->base;
}
#endif /* GEMU_QT6 */
