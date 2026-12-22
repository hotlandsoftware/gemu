/*
 * Machine Manager (see gemu/machine_manager.h), Qt 6 Widgets.
 *
 * machine_manager_gtk.c in Qt, for desktops built on Qt (KDE Plasma) and
 * builds without GTK: the same window, dialogs and files.  The user's
 * machines are kept in <config>/machines/<id>.ini and the manager's own
 * choices in <config>/manager.ini, in GLib's key-file format, so GTK's
 * manager and this one read and write each other's machines; the command
 * line a machine adds up to is the same one, byte for byte.
 *
 * Laid out like a VM manager: menu bar and toolbar (New, Settings, Delete,
 * Start), the machines on the left, the selected one's details on the
 * right down to its command line.  Settings edits a copy of the machine in
 * pages (General, System, Storage, Audio, Network, Devices); OK keeps the
 * changes, Cancel drops them.  New picks a type from every installed
 * machine, grouped by family and searchable.  Start runs the machine in
 * its family's core as a child process: stderr is passed through to the
 * manager's and shown in a dialog if the machine stops with an error, and
 * its screen comes back on a pipe for the preview (gemu/screendump.h).
 *
 * The tables come from machine_manager_tables.h, shared with the GTK and
 * macOS managers.  No GLib: the key files are read and written here (Ini),
 * and the extra arguments are split as g_shell_parse_argv() does.  No moc
 * either: lambdas connect the signals.
 */
#ifdef GEMU_QT6
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <clocale>
#include <functional>
#include <string>
#include <vector>

extern "C" {
#include "gemu/dev/device.h"
#include "gemu/dev/option.h"
#include "gemu/args.h"
#include "gemu/cores.h"
#include "gemu/gemu.h"
#include "gemu/machine_manager.h"
#include "gemu/screendump.h"
#include "gemu/sha256.h"
#include "gemu/util.h"
#include "gemu/vhd.h"
}

/* The tables header is C: its malloc()s convert from void * implicitly,
 * which C++ won't do.  Its few allocations go through this instead. */
namespace {
struct VoidPtr {
    void *p;
    template <class T> operator T *() const { return static_cast<T *>(p); }
};
}
#define malloc(n)     (VoidPtr{ std::malloc(n) })
#define calloc(n, s)  (VoidPtr{ std::calloc(n, s) })
#define realloc(p, n) (VoidPtr{ std::realloc(p, n) })
extern "C" {
#include "machine_manager_tables.h"
}
#undef malloc
#undef calloc
#undef realloc

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QListWidget>
#include <QMainWindow>
#include <QMap>
#include <QMenu>
#include <QMenuBar>
#include <QEvent>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QScrollArea>
#include <QShortcut>
#include <QSlider>
#include <QSocketNotifier>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

extern char **environ;

/* ── Strings ─────────────────────────────────────────────────────────────── */

static QString S(const char *s) { return QString::fromUtf8(s ? s : ""); }

/* A QString as a C string, for the length of the expression it is in. */
struct C8 {
    QByteArray b;
    explicit C8(const QString &s) : b(s.toUtf8()) {}
    operator const char *() const { return b.constData(); }
};

/* devices.inc descriptions end in " [status]"; the lists don't need it */
static QString strip_status(const char *desc) {
    return QString::fromUtf8(desc, (qsizetype)desc_len(desc));
}

static QString device_desc(const QString &name) {
    const GemuDevDesc3 *d = find_device(C8(name));
    return d ? strip_status(d->desc) : name;
}

static QString size_arg(uint64_t b) {
    char s[32];
    size_arg_text(b, s, sizeof s);
    return S(s);
}

static QString size_human(uint64_t b) {
    char s[32];
    size_human_text(b, s, sizeof s);
    return S(s);
}

static QString type_subtitle(const MachineType *t) {
    char s[256];
    type_subtitle_text(t, s, sizeof s);
    return S(s);
}

static QString short_name(const char *desc) {
    char s[256];
    short_name_text(desc, s, sizeof s);
    return S(s);
}

static QString sound_label(const QString &id) {
    char s[512];
    sound_label_text(C8(id), s, sizeof s);
    return S(s);
}

static const char *status_color(const char *s) {
    if (strcmp(s, "working") == 0)   return "#2e8b3d";
    if (strcmp(s, "imperfect") == 0) return "#b8860b";
    return "#c0392b";
}

static QString esc(const QString &s) { return s.toHtmlEscaped(); }

/* GTK's v[strspn(v, " ")]: anything but spaces */
static bool has_nonspace(const QString &s) {
    for (QChar c : s)
        if (c != ' ') return true;
    return false;
}

/* GTK's "_Name:" mnemonics are Qt's "&Name:" */
static QString mnemonic(const char *label) {
    QString s = S(label);
    int u = (int)s.indexOf('_');
    if (u >= 0) s[u] = '&';
    return s;
}

/* ── Icons ───────────────────────────────────────────────────────────────── */

/* The first of a comma-separated list of freedesktop names the theme has. */
static QIcon theme_icon(const char *names) {
    const QStringList v = S(names).split(',', Qt::SkipEmptyParts);
    for (const QString &n : v)
        if (QIcon::hasThemeIcon(n.trimmed())) return QIcon::fromTheme(n.trimmed());
    return v.isEmpty() ? QIcon() : QIcon::fromTheme(v[0].trimmed());
}

static QLabel *icon_label(const char *names, int px) {
    QLabel *l = new QLabel;
    l->setPixmap(theme_icon(names).pixmap(px, px));
    l->setFixedSize(px, px);
    return l;
}

/* Outside a Qt desktop (no platform theme) Qt looks only in hicolor, which
 * has no action icons: use an installed theme that has them. */
static void pick_icon_theme(void) {
    if (QIcon::hasThemeIcon(QStringLiteral("list-add"))) return;
    static const char *const themes[] = { "breeze", "Adwaita", "oxygen", "elementary", "HighContrast" };
    const QString was = QIcon::themeName();
    for (const char *t : themes) {
        QIcon::setThemeName(S(t));
        if (QIcon::hasThemeIcon(QStringLiteral("list-add"))) return;
    }
    QIcon::setThemeName(was);
}

/* ── Labels ──────────────────────────────────────────────────────────────── */

static QWidget *dim(QWidget *w) {
    QPalette p = w->palette();
    QColor c = p.color(QPalette::WindowText);
    c.setAlphaF(0.6f);
    p.setColor(QPalette::WindowText, c);
    w->setPalette(p);
    return w;
}

static QLabel *wrap_label(const QString &text = QString()) {
    QLabel *l = new QLabel(text);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    return l;
}

static QLabel *note(const QString &text) {
    QLabel *l = wrap_label(text);
    dim(l);
    return l;
}

static QLabel *value_label(const QString &text) {
    QLabel *l = wrap_label(text);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}

static QLabel *bold_label(const QString &text) {
    QLabel *l = new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    QFont f = l->font();
    f.setBold(true);
    l->setFont(f);
    return l;
}

static QLabel *markup_label(const QString &html) {
    QLabel *l = new QLabel(html);
    l->setTextFormat(Qt::RichText);
    l->setWordWrap(true);
    return l;
}

static QFrame *separator(bool vertical) {
    QFrame *f = new QFrame;
    f->setFrameShape(vertical ? QFrame::VLine : QFrame::HLine);
    f->setFrameShadow(QFrame::Sunken);
    return f;
}

/* A widget holding a layout with no margins. */
static QWidget *boxed(QBoxLayout *l) {
    QWidget *w = new QWidget;
    l->setContentsMargins(0, 0, 0, 0);
    w->setLayout(l);
    return w;
}

/* Take every widget out of a layout.  Later, not now: one of them may be
 * the button whose click is still being handled. */
static void clear_layout(QLayout *l) {
    while (QLayoutItem *it = l->takeAt(0)) {
        if (QWidget *w = it->widget()) { w->hide(); w->deleteLater(); }
        delete it;
    }
}

/* ── Combo boxes over (id, label) pairs ── */

static void combo_add(QComboBox *c, const QString &id, const QString &label) {
    c->addItem(label, id);
}

/* As gtk_combo_box_set_active_id: false (and nothing active) without it. */
static bool combo_set_id(QComboBox *c, const QString &id) {
    int i = c->findData(id);
    c->setCurrentIndex(i);
    return i >= 0;
}

static QString combo_id(QComboBox *c) {
    return c->currentIndex() < 0 ? QString() : c->currentData().toString();
}

/* ── Key files ───────────────────────────────────────────────────────────── *
 * GLib's GKeyFile format, as far as the manager's files use it: [group]s of
 * key=value, with \s \t \n \r \\ escapes and ';'-terminated lists.  The lines
 * are kept as they are, so saving one key leaves the rest of a file alone. */

static QString ini_escape(const QString &v, bool in_list) {
    QString o;
    bool leading = true;
    for (QChar c : v) {
        if      (c == ' ' && leading)   o += QLatin1String("\\s");
        else if (c == '\t' && leading)  o += QLatin1String("\\t");
        else if (c == '\n')             o += QLatin1String("\\n");
        else if (c == '\r')             o += QLatin1String("\\r");
        else if (c == '\\')             o += QLatin1String("\\\\");
        else if (c == ';' && in_list)   o += QLatin1String("\\;");
        else                            o += c;
        if (c != ' ' && c != '\t') leading = false;
    }
    return o;
}

/* The value's items: one, or with in_list as many as the ';'s end. */
static QStringList ini_unescape(const QString &v, bool in_list) {
    QStringList items;
    QString o;
    for (qsizetype i = 0; i < v.size(); i++) {
        QChar c = v[i];
        if (c == ';' && in_list) {
            items << o;
            o.clear();
            continue;
        }
        if (c == '\\' && i + 1 < v.size()) {
            c = v[++i];
            if      (c == 's') c = ' ';
            else if (c == 't') c = '\t';
            else if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
        }
        o += c;
    }
    if (!in_list || !o.isEmpty()) items << o;
    return items;
}

class Ini {
public:
    QStringList lines;

    /* false if there is no such file */
    bool load(const QString &path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return false;
        lines = QString::fromUtf8(f.readAll()).split('\n');
        if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
        for (QString &l : lines)
            if (l.endsWith('\r')) l.chop(1);
        return true;
    }

    bool save(const QString &path, QString *err = nullptr) const {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile f(path);
        bool ok = f.open(QIODevice::WriteOnly);
        if (ok) {
            QByteArray data = lines.join('\n').toUtf8();
            data += '\n';
            ok = f.write(data) == data.size() && f.commit();
        }
        if (!ok && err) *err = f.errorString();
        return ok;
    }

    /* The line key is on, or -1; *end = where the group's next line goes
     * (-1: no such group). */
    int find(const QString &group, const QString &key, int *end) const {
        int at = -1;
        bool inside = false;
        const QString head = '[' + group + ']';
        *end = -1;
        for (int i = 0; i < lines.size(); i++) {
            const QString l = lines[i].trimmed();
            if (l.startsWith('[')) {
                inside = l == head;
                if (inside) *end = i + 1;
            } else if (inside && !l.isEmpty()) {
                *end = i + 1;
                int eq = (int)l.indexOf('=');
                if (!l.startsWith('#') && eq >= 0 && l.left(eq).trimmed() == key)
                    at = i;                         /* the last one counts */
            }
        }
        return at;
    }

    bool raw(const QString &group, const QString &key, QString *out) const {
        int end, at = find(group, key, &end);
        if (at < 0) return false;
        const QString &l = lines[at];
        QString v = l.mid(l.indexOf('=') + 1);
        int n = 0;
        while (n < v.size() && (v[n] == ' ' || v[n] == '\t')) n++;
        *out = v.mid(n);
        return true;
    }

    bool get(const QString &group, const QString &key, QString *out) const {
        QString v;
        if (!raw(group, key, &v)) return false;
        *out = ini_unescape(v, false).value(0);
        return true;
    }

    /* "" for a key that isn't there or is empty: the managers' "not set" */
    QString str(const char *group, const char *key) const {
        QString v;
        return get(S(group), S(key), &v) ? v : QString();
    }

    QStringList list(const char *group, const char *key) const {
        QString v;
        QStringList out;
        if (raw(S(group), S(key), &v))
            for (const QString &item : ini_unescape(v, true))
                if (!item.isEmpty()) out << item;
        return out;
    }

    /* GKeyFile's: true or 1, false or 0; *ok false for anything else */
    bool boolean(const char *group, const char *key, bool *ok) const {
        QString v;
        *ok = false;
        if (!get(S(group), S(key), &v)) return false;
        v = v.trimmed();
        if (v == QLatin1String("true") || v == QLatin1String("1")) { *ok = true; return true; }
        if (v == QLatin1String("false") || v == QLatin1String("0")) { *ok = true; return false; }
        return false;
    }

    int integer(const char *group, const char *key) const {
        QString v;
        bool ok = false;
        int n = get(S(group), S(key), &v) ? v.trimmed().toInt(&ok) : 0;
        return ok ? n : 0;
    }

    void setRaw(const QString &group, const QString &key, const QString &v) {
        const QString line = key + '=' + v;
        int end, at = find(group, key, &end);
        if (at >= 0) { lines[at] = line; return; }
        if (end < 0) {
            if (!lines.isEmpty()) lines << QString();
            lines << '[' + group + ']';
            end = (int)lines.size();
        }
        lines.insert(end, line);
    }
};

/* The same format written from scratch, as g_key_file_to_data() lays it
 * out: groups in the order they were first set, keys in theirs, an empty
 * line between groups. */
class KeyFileWriter {
public:
    void set(const char *group, const char *key, const QString &escaped) {
        for (Group &g : groups)
            if (g.name == group) {
                for (auto &kv : g.keys)
                    if (kv.first == key) { kv.second = escaped; return; }
                g.keys.push_back({ S(key), escaped });
                return;
            }
        groups.push_back({ S(group), { { S(key), escaped } } });
    }
    void str(const char *group, const char *key, const QString &v) { set(group, key, ini_escape(v, false)); }
    void opt(const char *group, const char *key, const QString &v) { if (!v.isEmpty()) str(group, key, v); }
    void list(const char *group, const char *key, const QStringList &v) {
        QString s;
        for (const QString &item : v) s += ini_escape(item, true) + ';';
        set(group, key, s);
    }
    QByteArray data() const {
        QString out;
        for (const Group &g : groups) {
            if (out.size() >= 2 && out[out.size() - 2] != '\n') out += '\n';
            out += '[' + g.name + "]\n";
            for (const auto &kv : g.keys) out += kv.first + '=' + kv.second + '\n';
        }
        return out.toUtf8();
    }
private:
    struct Group { QString name; std::vector<std::pair<QString, QString>> keys; };
    std::vector<Group> groups;
};

static QString config_file(const char *rel) {
    char path[1024];
    gemu_config_path(path, sizeof path, rel);
    return S(path);
}

static QString machines_dir(void) { return config_file("machines"); }

/* false if manager.ini doesn't have it */
static bool ini_get(const char *key, QString *out) {
    Ini ini;
    return ini.load(config_file("manager.ini")) && ini.get(QStringLiteral("manager"), S(key), out);
}

static void ini_set(const char *key, const QString &value) {
    const QString path = config_file("manager.ini");
    Ini ini;
    ini.load(path);
    ini.setRaw(QStringLiteral("manager"), S(key), ini_escape(value, false));
    ini.save(path);
}

/* ── Shell words ─────────────────────────────────────────────────────────── *
 * The extra arguments are split as g_shell_parse_argv() splits them, so a
 * machine runs the same from either manager: blanks separate words, quotes
 * and backslashes as sh has them, # at the start of a word to the end of
 * the line is a comment.  Each word is found first, then unquoted. */

static bool shell_unquote(const std::string &in, std::string *out, QString *err) {
    out->clear();
    size_t i = 0, n = in.size();
    while (i < n) {
        while (i < n && in[i] != '"' && in[i] != '\'') {
            if (in[i] == '\\') {                    /* anything escaped; \newline goes */
                if (++i < n) {
                    if (in[i] != '\n') *out += in[i];
                    i++;
                }
            } else {
                *out += in[i++];
            }
        }
        if (i >= n) break;
        char q = in[i++];
        bool closed = false;
        while (i < n && !closed) {
            char c = in[i];
            if (c == q) { closed = true; i++; break; }
            if (q == '"' && c == '\\') {
                i++;
                if (i < n && (in[i] == '"' || in[i] == '\\' || in[i] == '`' || in[i] == '$' || in[i] == '\n')) {
                    *out += in[i++];
                } else {
                    *out += '\\';
                }
                continue;
            }
            *out += c;
            i++;
        }
        if (!closed) {
            *err = QStringLiteral("Unmatched quotation mark in command line or other shell-quoted text");
            return false;
        }
    }
    return true;
}

static bool shell_parse_argv(const QString &text, QStringList *argv, QString *err) {
    const std::string s = text.toStdString();
    std::vector<std::string> tokens;
    std::string tok;
    bool have = false, quoted = false;
    char quote = 0;
    auto delimit = [&]() {
        if (have) tokens.push_back(tok);
        tok.clear();
        have = false;
    };
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (quote == '\\') {
            if (c != '\n') { tok += '\\'; tok += c; have = true; }
            quote = 0;
        } else if (quote == '#') {
            while (i < s.size() && s[i] != '\n') i++;
            quote = 0;
            if (i >= s.size()) break;
            c = s[i];
        } else if (quote) {
            if (c == quote && !(quote == '"' && quoted)) quote = 0;
            tok += c;
            have = true;
        } else {
            switch (c) {
            case '\n':
                delimit();
                break;
            case ' ':
            case '\t':
                if (have && !tok.empty()) delimit();
                break;
            case '\'':
            case '"':
                tok += c;
                have = true;
                quote = c;
                break;
            case '\\':
                quote = c;
                break;
            case '#':
                if (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\n') quote = c;
                else { tok += c; have = true; }
                break;
            default:
                tok += c;
                have = true;
                break;
            }
        }
        quoted = c == '\\' ? !quoted : false;
    }
    delimit();
    if (quote == '\\') {
        *err = QStringLiteral("Text ended just after a “\\” character. (The text was “%1”)").arg(text);
        return false;
    }
    if (quote && quote != '#') {
        *err = QStringLiteral("Text ended before matching quote was found for %1. (The text was “%2”)")
               .arg(QChar(quote), text);
        return false;
    }
    if (tokens.empty()) {
        *err = QStringLiteral("Text was empty (or contained only whitespace)");
        return false;
    }
    argv->clear();
    for (const std::string &t : tokens) {
        std::string u;
        if (!shell_unquote(t, &u, err)) return false;
        *argv << QString::fromStdString(u);
    }
    return true;
}

/* g_shell_quote(): in single quotes, a ' as '\'' */
static QString shell_quote(const QString &s) {
    QString o = QStringLiteral("'");
    for (QChar c : s) {
        if (c == '\'') o += QLatin1String("'\\''");
        else o += c;
    }
    return o + '\'';
}

/* ── State ───────────────────────────────────────────────────────────────── */

/* One of the user's machines.  Strings "" = the machine type's default. */
struct Vm {
    QString     id;                              /* <config>/machines/<id>.ini */
    QString     name;
    int         type = 0;                        /* types[] index */
    QString     rom_dir;                         /* -rom DIR */
    QMap<QString, QString> media;                /* slot key -> image path */
    QStringList devices;                         /* attached -device names */
    QString     ram, cpu, accel, sound;          /* -m, -cpu, -accel, -soundhw */
    int         cpu_count = 0;                   /* not emulated yet: kept, not passed */
    QMap<QString, QString> features;             /* -M setting -> "off" or a value */
    bool        nic_off = false;                 /* adapter 1: -nic none */
    QString     nic_attach, nic_ifname, nic_model, nic_mac;
    QStringList nic_fwd;                         /* hostfwd rules */
    QString     display, extra;

    bool        running = false;
    QImage      shot;                            /* its screen, from the preview pipe */
};

/* A machine's device list holds everything attached, its type's default
 * <device>s included: a new machine starts with those. */
static void vm_attach_defaults(Vm *vm) {
    int at = 0;                                     /* in front of any already there */
    for (const QString &d : S(types[vm->type].devices).split(',')) {
        QString t = d.trimmed();
        if (!t.isEmpty()) vm->devices.insert(at++, t);
    }
}

static QString vm_path(const QString &id) {
    return machines_dir() + '/' + id + QStringLiteral(".ini");
}

static void vm_save(const Vm *vm) {
    const MachineType *t = &types[vm->type];
    KeyFileWriter kf;
    kf.str("machine", "name", vm->name);
    kf.str("machine", "type", S(t->name));
    kf.opt("machine", "rom_dir", vm->rom_dir);
    kf.opt("machine", "ram", vm->ram);
    kf.opt("machine", "cpu", vm->cpu);
    if (vm->cpu_count > 1) kf.set("machine", "cpus", QString::number(vm->cpu_count));
    kf.opt("machine", "accel", vm->accel);
    kf.opt("machine", "sound", vm->sound);
    kf.opt("machine", "display", vm->display);
    kf.opt("machine", "extra", vm->extra);
    if (!vm->devices.isEmpty()) kf.list("machine", "devices", vm->devices);
    kf.set("machine", "devices_include_defaults", QStringLiteral("true"));
    /* the defaults this list was made from: one the type gains later is added on load */
    kf.str("machine", "known_defaults", S(t->devices));
    for (auto it = vm->media.cbegin(); it != vm->media.cend(); ++it)
        kf.str("media", C8(it.key()), it.value());
    for (auto it = vm->features.cbegin(); it != vm->features.cend(); ++it)
        kf.str("features", C8(it.key()), it.value());
    if (vm->nic_off) kf.set("network", "enabled", QStringLiteral("false"));
    kf.opt("network", "attach", vm->nic_attach);
    kf.opt("network", "ifname", vm->nic_ifname);
    kf.opt("network", "model", vm->nic_model);
    kf.opt("network", "mac", vm->nic_mac);
    if (!vm->nic_fwd.isEmpty()) kf.list("network", "forward", vm->nic_fwd);

    QDir().mkpath(machines_dir());
    const QString path = vm_path(vm->id);
    QSaveFile f(path);
    QByteArray data = kf.data();
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit())
        fprintf(stderr, "gemu: cannot save %s: %s\n", C8(path).b.constData(), C8(f.errorString()).b.constData());
}

static Vm *vm_load(const QString &path, const QString &id) {
    Ini kf;
    if (!kf.load(path)) return nullptr;
    const QString type = kf.str("machine", "type");
    int ti = find_type(C8(type));
    if (ti < 0) {
        fprintf(stderr, "gemu: %s: unknown machine type '%s', skipped\n", C8(path).b.constData(),
                C8(type).b.constData());
        return nullptr;
    }
    Vm *vm = new Vm;
    vm->id = id;
    const QString name = kf.str("machine", "name");
    vm->name = name.isEmpty() ? id : name;
    vm->type = ti;
    vm->rom_dir = kf.str("machine", "rom_dir");
    vm->ram     = kf.str("machine", "ram");
    vm->cpu     = kf.str("machine", "cpu");
    vm->cpu_count = kf.integer("machine", "cpus");
    vm->accel   = kf.str("machine", "accel");
    vm->sound   = kf.str("machine", "sound");
    vm->display = kf.str("machine", "display");
    vm->extra   = kf.str("machine", "extra");
    vm->devices = kf.list("machine", "devices");
    bool ok;
    /* saved before the list held the defaults: they were attached anyway */
    if (!kf.boolean("machine", "devices_include_defaults", &ok)) {
        vm_attach_defaults(vm);
    } else {
        /* defaults the type has gained since (e.g. the NES's controller,
         * attached by its code all along but listed in its XML later) */
        QString known;
        bool have_known = kf.get(QStringLiteral("machine"), QStringLiteral("known_defaults"), &known);
        int at = 0;
        for (const QString &d0 : S(types[ti].devices).split(',')) {
            const QString d = d0.trimmed();
            if (d.isEmpty()) continue;
            if (!(have_known && list_has(C8(known), C8(d))) && !vm->devices.contains(d))
                vm->devices.insert(at, d);
            at++;
        }
    }

    Slot sv[MAX_SLOTS];
    int n = type_slots(&types[ti], sv);
    for (int i = 0; i < n; i++) {
        QString p = kf.str("media", sv[i].info->key);
        if (!p.isEmpty()) vm->media[S(sv[i].info->key)] = p;
    }
    const GemuOptionDef *sets[MAX_SETTINGS];
    int nsets = machine_settings(types[ti].name, sets);
    for (int i = 0; i < nsets; i++) {
        QString v = kf.str("features", sets[i]->name);
        if (!v.isEmpty()) vm->features[S(sets[i]->name)] = v;
    }
    bool on = kf.boolean("network", "enabled", &ok);
    vm->nic_off = ok && !on;
    vm->nic_attach = kf.str("network", "attach");
    vm->nic_ifname = kf.str("network", "ifname");
    vm->nic_model  = kf.str("network", "model");
    vm->nic_mac    = kf.str("network", "mac");
    vm->nic_fwd    = kf.list("network", "forward");
    return vm;
}

/* dst takes src's settings, keeping its own identity and running state. */
static void vm_apply(Vm *dst, const Vm &src) {
    const QString id = dst->id;
    const bool running = dst->running;
    const QImage shot = dst->shot;
    *dst = src;
    dst->id = id;
    dst->running = running;
    dst->shot = shot;
}

/* The -M argument: the type plus the settings changed from their defaults. */
static QString machine_arg(const Vm *vm) {
    const MachineType *t = &types[vm->type];
    QString s = S(t->name);
    const GemuOptionDef *sets[MAX_SETTINGS];
    int n = machine_settings(t->name, sets);
    for (int i = 0; i < n; i++) {
        const QString v = vm->features.value(S(sets[i]->name));
        if (v.isEmpty() || v == S(setting_default(sets[i]))) continue;
        if (sets[i]->kind == GEMU_OPT_BOOL && v == QLatin1String("off"))
            s += QStringLiteral(",-%1").arg(S(sets[i]->name));
        else
            s += QStringLiteral(",%1=%2").arg(S(sets[i]->name), v);
    }
    return s;
}

/* The -nic argument for adapter 1, "" if the default (NAT, nothing set) does. */
static QString nic_arg(const Vm *vm) {
    if (vm->nic_off) return QStringLiteral("none");
    bool tap = vm->nic_attach == QLatin1String("tap");
    if (!tap && vm->nic_model.isEmpty() && vm->nic_mac.isEmpty() && vm->nic_fwd.isEmpty()) return QString();
    QString s = tap ? QStringLiteral("tap") : QStringLiteral("user");
    if (tap && !vm->nic_ifname.isEmpty()) s += ",ifname=" + vm->nic_ifname;
    if (!vm->nic_model.isEmpty()) s += ",model=" + vm->nic_model;
    if (!vm->nic_mac.isEmpty()) s += ",mac=" + vm->nic_mac;
    for (int i = 0; !tap && i < vm->nic_fwd.size(); i++) s += ",hostfwd=" + vm->nic_fwd[i];
    return s;
}

/* ── The manager ─────────────────────────────────────────────────────────── */

#define ERR_KEEP 8192

/* One machine the manager started. */
struct Child {
    Vm              *vm = nullptr;
    pid_t            pid = -1;
    int              err_fd = -1, prv_fd = -1;
    QSocketNotifier *err_n = nullptr, *prv_n = nullptr;
    QByteArray       err_text;                   /* the last ERR_KEEP bytes of its stderr */
    QByteArray       prv_buf;
};

/* The Settings dialog's widgets, while it is open. */
struct SettingsUi {
    QDialog        *dialog = nullptr;
    QLabel         *title = nullptr, *warn = nullptr;
    QStackedWidget *stack = nullptr;
    QWidget        *warn_box = nullptr;
    QPushButton    *ok = nullptr;
    QLineEdit      *name = nullptr;
    QPushButton    *rom_folder = nullptr;
    QVBoxLayout    *rom_list = nullptr;
    QLabel         *rom_summary = nullptr;
    QSlider        *ram_scale = nullptr;
    QSpinBox       *ram_spin = nullptr;
    uint64_t        ram_unit = 1024;
    QTreeWidget    *st_tree = nullptr;
    QScrollArea    *st_attr = nullptr;
    QListWidget    *dev_list = nullptr;
    QPushButton    *dev_add = nullptr, *dev_remove = nullptr;
    QComboBox      *sound_combo = nullptr;
    QWidget        *nic_box = nullptr;
    QLineEdit      *nic_ifname = nullptr, *nic_mac = nullptr;
    QLabel         *nic_ifname_label = nullptr;
    QPushButton    *nic_fwd = nullptr;
    bool            syncing = false;
};

/* A grid of "Label:  widget" rows, as GTK's form_row(). */
struct Form {
    QWidget     *w = nullptr;
    QGridLayout *g = nullptr;
    int          row = 0;

    /* label NULL: the widget spans both columns */
    QLabel *add(const char *label, QWidget *field, bool top = false) {
        if (!label) {
            g->addWidget(field, row++, 0, 1, 2);
            return nullptr;
        }
        QLabel *l = new QLabel(mnemonic(label));
        l->setAlignment(Qt::AlignRight | (top ? Qt::AlignTop : Qt::AlignVCenter));
        if (top) l->setContentsMargins(0, 2, 0, 0);
        l->setBuddy(field);
        g->addWidget(l, row, 0);
        g->addWidget(field, row++, 1);
        return l;
    }
};

static Form grid_form(int margin) {
    Form f;
    f.w = new QWidget;
    QVBoxLayout *v = new QVBoxLayout(f.w);
    v->setContentsMargins(margin, margin, margin, margin);
    f.g = new QGridLayout;
    f.g->setVerticalSpacing(8);
    f.g->setHorizontalSpacing(12);
    f.g->setColumnStretch(1, 1);
    v->addLayout(f.g);
    v->addStretch(1);
    return f;
}

static QScrollArea *scrolled(QWidget *w) {
    QScrollArea *s = new QScrollArea;
    s->setWidget(w);
    s->setWidgetResizable(true);
    s->setFrameShape(QFrame::NoFrame);
    s->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    return s;
}

/* A tab of a notebook: a padded grid for form rows. */
static Form tab(QTabWidget *nb, const char *title) {
    Form f = grid_form(14);
    nb->addTab(scrolled(f.w), mnemonic(title));
    return f;
}

static QGroupBox *framed(const QString &title, QWidget *child) {
    QGroupBox *g = new QGroupBox(title);
    QFont f = g->font();
    f.setBold(true);
    g->setFont(f);
    child->setFont(QApplication::font());
    QVBoxLayout *l = new QVBoxLayout(g);
    l->addWidget(child);
    return g;
}

class MainWindow : public QMainWindow {
public:
    std::function<void(QCloseEvent *)> on_close;
protected:
    void closeEvent(QCloseEvent *e) override {
        if (on_close) on_close(e);
        else QMainWindow::closeEvent(e);
    }
};

/* A platform theme's own message box (KDE's) ignores the default button:
   keep Qt's for questions whose default is the safe answer. */
static void no_native(QMessageBox &b)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    b.setOption(QMessageBox::Option::DontUseNativeDialog);
#else
    (void)b;
#endif
}

struct Manager;

/* A monitor showing the machine's screen, or its name. */
class Preview : public QWidget {
public:
    explicit Preview(Manager *m) : mg(m) {
        setMinimumSize(250, 160);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    Manager *mg;
};

struct Manager {
    QString            prog;
    std::vector<Vm *>  vms;
    Vm                *sel = nullptr;
    bool               closing = false;          /* window gone: waiting for machines to exit */
    int                running = 0;
    std::vector<Child *> children;
    struct CachedHash { qint64 mtime; qint64 size; QString hex; };
    QHash<QString, CachedHash> hash_cache;       /* path -> SHA-256 */
    QStringList        argv;                     /* the selected machine's command line */
    QEventLoop        *loop = nullptr;

    MainWindow        *window = nullptr;
    QListWidget       *list = nullptr;
    QStackedWidget    *stack = nullptr;
    QScrollArea       *details = nullptr;
    Preview           *preview = nullptr;
    QAction           *tb_settings = nullptr, *tb_delete = nullptr, *tb_start = nullptr;
    QAction           *mi_settings = nullptr, *mi_delete = nullptr, *mi_start = nullptr;

    Vm                *edit = nullptr;           /* the copy Settings changes */
    SettingsUi        *ui = nullptr;

    /* ── Files ── */

    void load_vms() {
        const QString dir = machines_dir();
        DIR *d = opendir(C8(dir));
        if (!d) return;
        while (struct dirent *e = readdir(d)) {
            const QString f = QString::fromLocal8Bit(e->d_name);
            if (!f.endsWith(QLatin1String(".ini")) || f == QLatin1String(".") || f == QLatin1String("..")) continue;
            Vm *vm = vm_load(dir + '/' + f, f.left(f.size() - 4));
            if (vm) vms.push_back(vm);
        }
        closedir(d);
    }

    /* A file name for a new machine: its type, then -2, -3... */
    QString new_vm_id(const char *type) {
        for (int n = 1; ; n++) {
            QString id = n == 1 ? S(type) : QStringLiteral("%1-%2").arg(S(type)).arg(n);
            bool taken = false;
            for (Vm *vm : vms) taken = taken || vm->id == id;
            if (!taken) taken = QFileInfo::exists(vm_path(id));
            if (!taken) return id;
        }
    }

    /* "Name", or "Name (2)" if the user already has one called that */
    QString unique_name(const QString &base) {
        for (int n = 1; ; n++) {
            QString name = n == 1 ? base : QStringLiteral("%1 (%2)").arg(base).arg(n);
            bool taken = false;
            for (Vm *vm : vms) taken = taken || vm->name == name;
            if (!taken) return name;
        }
    }

    /* This executable, so ROMs next to it are found. */
    QString self_exe() {
        char buf[4096];
        ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
        if (n > 0) {
            buf[n] = '\0';
            QString link = QString::fromLocal8Bit(buf);
            /* rebuilt while the manager ran: argv[0] finds the new binary */
            if (!link.endsWith(QLatin1String(" (deleted)"))) return link;
        }
        return prog;
    }

    /* ── ROMs ── *
     * Machines find their ROMs by SHA-256 in the folder given as -rom DIR
     * (romdb_load_dir); the manager hashes the same files to show which of
     * the machine's known ROMs a folder has, and to find a folder by itself. */

    /* SHA-256 of path, cached by mtime and size; false if it isn't a ROM-sized file. */
    bool file_hash(const QString &path, QString *hex) {
        struct stat st;
        if (stat(C8(path), &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > ROM_MAX_SIZE)
            return false;
        auto it = hash_cache.constFind(path);
        if (it != hash_cache.constEnd() && it->mtime == (qint64)st.st_mtime && it->size == (qint64)st.st_size) {
            *hex = it->hex;
            return true;
        }
        uint8_t digest[GEMU_SHA256_DIGEST_LEN];
        if (!gemu_sha256_file(C8(path), digest)) return false;
        char h[65];
        gemu_sha256_hex(digest, h);
        hash_cache.insert(path, { (qint64)st.st_mtime, (qint64)st.st_size, S(h) });
        *hex = S(h);
        return true;
    }

    /* found[i] = file name in dir holding the type's i-th known ROM (or "");
     * returns how many were found. */
    int scan_rom_dir(const QString &dir, const MachineType *t, const int *idx, int n, QStringList *found) {
        *found = QStringList();
        for (int i = 0; i < n; i++) *found << QString();
        DIR *d = dir.isEmpty() ? nullptr : opendir(C8(dir));
        if (!d) return 0;
        int hits = 0;
        while (struct dirent *e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            const QString name = QString::fromLocal8Bit(e->d_name);
            QString hex;
            if (file_hash(dir + '/' + name, &hex))
                for (int i = 0; i < n; i++)
                    if ((*found)[i].isEmpty() && hex == S(roms[idx[i]].sha256) &&
                        strcmp(roms[idx[i]].machine, t->name) == 0) {
                        (*found)[i] = name;
                        hits++;
                    }
        }
        closedir(d);
        return hits;
    }

    /* Where a type's ROMs probably are: <root>/<type>, <root>/<alias> and
     * <root> itself for each ROM root - the last one picked, ./roms, and roms
     * next to the executable.  "" if none of them has any. */
    QString find_rom_dir(const MachineType *t) {
        int idx[MAX_MACHINE_ROMS];
        int n = type_roms(t, idx, MAX_MACHINE_ROMS);
        if (!n) return QString();
        QStringList rootv;
        QString last;
        if (ini_get("rom_root", &last) && !last.isEmpty()) rootv << last;
        rootv << QDir::currentPath() + QStringLiteral("/roms");
        const QString bin = QFileInfo(self_exe()).path();
        rootv << bin + QStringLiteral("/../roms") << bin + QStringLiteral("/roms");
        for (const QString &root : rootv) {
            QStringList cands = { root + '/' + S(t->name) };
            if (t->alias[0]) cands << root + '/' + S(t->alias);
            cands << root;
            for (const QString &c : cands) {
                QStringList found;
                if (QFileInfo(c).isDir() && scan_rom_dir(c, t, idx, n, &found))
                    return QDir::cleanPath(QFileInfo(c).absoluteFilePath());
            }
        }
        return QString();
    }

    /* How many of the machine's known ROMs its folder has (*total = known). */
    int roms_found(const Vm *vm, int *total) {
        const MachineType *t = &types[vm->type];
        int idx[MAX_MACHINE_ROMS];
        *total = type_roms(t, idx, MAX_MACHINE_ROMS);
        QStringList found;
        return scan_rom_dir(vm->rom_dir, t, idx, *total, &found);
    }

    /* ── Command line ── */

    /* vm's command line into out; false (with a reason in *err) if it can't
     * be run as it stands. */
    bool build_argv(const Vm *vm, QStringList *out, QString *err) {
        out->clear();
        err->clear();
        if (!vm) { *err = QStringLiteral("No machine selected."); return false; }
        const MachineType *t = &types[vm->type];

        *out << prog << QStringLiteral("-M") << machine_arg(vm);
        if (!vm->rom_dir.isEmpty() && has_known_roms(t)) *out << QStringLiteral("-rom") << vm->rom_dir;
        if (!vm->ram.isEmpty() && type_ram_settable(t)) *out << QStringLiteral("-m") << vm->ram;
        if (!vm->cpu.isEmpty()) *out << QStringLiteral("-cpu") << vm->cpu;
        if (!vm->accel.isEmpty()) *out << QStringLiteral("-accel") << vm->accel;
        if (!vm->sound.isEmpty() && type_has_audio(t)) *out << QStringLiteral("-soundhw") << vm->sound;

        Slot sv[MAX_SLOTS];
        int n = type_slots(t, sv);
        for (int i = 0; i < n; i++) {
            const QString path = vm->media.value(S(sv[i].info->key));
            if (path.isEmpty()) continue;
            if (sv[i].need[0] && !vm->devices.contains(S(sv[i].need))) {
                *err = QStringLiteral("%1 has an image, but it needs the %2 device (%3). "
                                      "Add it on the Devices page or remove the image.")
                       .arg(S(sv[i].info->label), device_desc(S(sv[i].need)), S(sv[i].need));
                return false;
            }
            if (sv[i].info->opt[0]) *out << S(sv[i].info->opt);
            *out << path;
        }
        /* Devices: nothing while the list is the type's defaults (the machine
         * attaches those itself); otherwise -device none and the whole list -
         * or, where the setup has no -device none, what's beyond the defaults. */
        Vm d0;
        d0.type = vm->type;
        vm_attach_defaults(&d0);
        QStringList defs = d0.devices;
        if (defs != vm->devices) {
            bool none = !defs.isEmpty() && family_device_none(t->family);
            if (none) *out << QStringLiteral("-device") << QStringLiteral("none");
            for (const QString &d : vm->devices) {
                if (!none && defs.removeOne(d)) continue;      /* attached anyway: once each */
                *out << QStringLiteral("-device") << d;
            }
        }
        const GemuDevDesc3 *nics[4];
        if (type_nics(t, nics, 4)) {
            if (!vm->nic_mac.isEmpty() && !valid_mac(C8(vm->nic_mac))) {
                *err = QStringLiteral("The network adapter's MAC address '%1' isn't a unicast "
                                      "xx:xx:xx:xx:xx:xx address.").arg(vm->nic_mac);
                return false;
            }
            const QString nic = nic_arg(vm);
            if (!nic.isEmpty()) *out << QStringLiteral("-nic") << nic;
        }
        if (!vm->display.isEmpty()) *out << QStringLiteral("-display") << vm->display;
        int blank = 0;
        while (blank < vm->extra.size() && (vm->extra[blank] == ' ' || vm->extra[blank] == '\t')) blank++;
        if (blank < vm->extra.size()) {
            QStringList words;
            QString e;
            if (!shell_parse_argv(vm->extra, &words, &e)) {
                *err = QStringLiteral("Extra arguments: %1").arg(e);
                return false;
            }
            *out << words;
        }
        return true;
    }

    /* The command line as it would be typed: quoting only what needs it, so
     * the common case reads naturally.  "" (and *err set) if it can't run. */
    QString cmdline_text(const Vm *vm, QString *err) {
        QStringList a;
        if (!build_argv(vm, &a, err)) return QString();
        static const QString special = QStringLiteral(" \t\n'\"\\$`*?[]{}()<>|&;#~!");
        QString s;
        for (int i = 0; i < a.size(); i++) {
            const QString &arg = a[i];
            if (i) s += ' ';
            bool plain = !arg.isEmpty();
            for (QChar c : arg) plain = plain && !special.contains(c);
            s += plain ? arg : shell_quote(arg);
        }
        return s;
    }

    void update_buttons() {
        Vm *vm = sel;
        QString err;
        bool ok = vm && build_argv(vm, &argv, &err);
        tb_start->setEnabled(ok && !vm->running);
        mi_start->setEnabled(ok && !vm->running);
        tb_settings->setEnabled(vm != nullptr);
        mi_settings->setEnabled(vm != nullptr);
        tb_delete->setEnabled(vm && !vm->running);
        mi_delete->setEnabled(vm && !vm->running);
    }

    void message(QWidget *parent, QMessageBox::Icon icon, const QString &title, const QString &text) {
        QMessageBox *b = new QMessageBox(icon, QStringLiteral("GEMU"), title, QMessageBox::Close,
                                         parent ? parent : window);
        b->setInformativeText(text);
        b->setAttribute(Qt::WA_DeleteOnClose);
        b->open();
    }

    /* ── Machine list ── */

    QWidget *vm_row(Vm *vm) {
        QWidget *row = new QWidget;
        QHBoxLayout *h = new QHBoxLayout(row);
        h->setContentsMargins(6, 6, 6, 6);
        h->setSpacing(10);
        h->addWidget(icon_label(type_icon(&types[vm->type]), 40));
        QVBoxLayout *v = new QVBoxLayout;
        v->setSpacing(2);
        v->addWidget(bold_label(vm->name));
        QHBoxLayout *st = new QHBoxLayout;
        st->setSpacing(4);
        st->addWidget(icon_label(vm->running ? "media-playback-start" : "system-shutdown", 16));
        st->addWidget(new QLabel(vm->running ? QStringLiteral("Running") : QStringLiteral("Powered Off")), 1);
        v->addLayout(st);
        h->addLayout(v, 1);
        row->setToolTip(S(types[vm->type].desc));
        return row;
    }

    /* The rows, sorted by name, with sel selected. */
    void fill_list() {
        std::stable_sort(vms.begin(), vms.end(), [](const Vm *a, const Vm *b) {
            return QString::localeAwareCompare(a->name, b->name) < 0;
        });
        QSignalBlocker block(list);
        list->clear();
        for (Vm *vm : vms) {
            QListWidgetItem *it = new QListWidgetItem(list);
            it->setData(Qt::UserRole, QVariant::fromValue((void *)vm));
            QWidget *w = vm_row(vm);
            it->setSizeHint(w->sizeHint());
            list->setItemWidget(it, w);
            if (vm == sel) list->setCurrentItem(it);
        }
        if (vms.empty()) {
            QListWidgetItem *it = new QListWidgetItem(QStringLiteral("No machines yet"), list);
            it->setFlags(Qt::NoItemFlags);
            it->setTextAlignment(Qt::AlignCenter);
        }
    }

    Vm *item_vm(QListWidgetItem *it) {
        return it ? static_cast<Vm *>(it->data(Qt::UserRole).value<void *>()) : nullptr;
    }

    void on_row_selected() {
        if (closing) return;
        sel = item_vm(list->currentItem());
        if (sel) ini_set("selected", sel->id);
        show_details();
        update_buttons();
    }

    void select_vm(Vm *vm) {
        {
            QSignalBlocker block(list);
            int row = -1;
            for (int i = 0; i < list->count() && vm; i++)
                if (item_vm(list->item(i)) == vm) row = i;
            list->setCurrentRow(row);
        }
        on_row_selected();
    }

    void update_row(Vm *vm) {
        (void)vm;
        fill_list();
    }

    /* ── Settings dialog ── *
     * A category list on the left, the category's page (tabs) on the right,
     * OK / Cancel below.  It changes edit, a copy of the machine; every
     * change re-checks the command line and shows what's wrong at the bottom. */

    void edit_changed() {
        if (!ui || ui->syncing) return;
        QStringList a;
        QString err;
        bool ok = build_argv(edit, &a, &err);
        ui->warn->setText(err);
        ui->warn_box->setVisible(!ok);
        ui->ok->setEnabled(ok);                                /* as VirtualBox */
    }

    /* ── General ── */

    void show_roms() {
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        int idx[MAX_MACHINE_ROMS];
        int n = type_roms(t, idx, MAX_MACHINE_ROMS);
        QStringList found;
        int hits = scan_rom_dir(vm->rom_dir, t, idx, n, &found);

        clear_layout(ui->rom_list);
        for (int i = 0; i < n; i++) {
            const KnownRom *r = &roms[idx[i]];
            QString mark = !found[i].isEmpty() ? QStringLiteral("<span style='color:#2e8b3d'><b>✓</b></span>")
                                               : QStringLiteral("<span style='color:#c0392b'><b>✗</b></span>");
            QString region = r->region ? QStringLiteral("(%1) ").arg(S(r->region)) : QString();
            QString dimtext = !found[i].isEmpty() && found[i] != S(r->label)
                ? QStringLiteral("%1- found as %2").arg(region, found[i]) : region;
            QLabel *l = new QLabel(QStringLiteral("%1&nbsp;&nbsp;%2 <span style='color:%3'>%4</span>")
                                   .arg(mark, esc(S(r->label)),
                                        QApplication::palette().color(QPalette::PlaceholderText).name(),
                                        esc(dimtext)));
            l->setTextFormat(Qt::RichText);
            l->setToolTip(S(r->sha256));
            ui->rom_list->addWidget(l);
        }

        QString sum;
        if (vm->rom_dir.isEmpty())
            sum = QStringLiteral("Choose the folder that holds this machine's ROMs. They are "
                                 "recognised by their contents, so the file names don't matter.");
        else if (!hits)
            sum = QStringLiteral("None of this machine's ROMs are in that folder.");
        else if (hits == n)
            sum = QStringLiteral("All %1 found.").arg(n);
        else
            sum = QStringLiteral("%1 of %2 found. Some machines need only one of them "
                                 "(e.g. one BIOS version).").arg(hits).arg(n);
        ui->rom_summary->setText(sum);
        ui->rom_folder->setText(vm->rom_dir.isEmpty() ? QStringLiteral("(None)")
                                                      : QFileInfo(vm->rom_dir).fileName());
        ui->rom_folder->setToolTip(vm->rom_dir);
    }

    void on_rom_folder() {
        Vm *vm = edit;
        QString dir = QFileDialog::getExistingDirectory(ui->dialog, QStringLiteral("Choose the ROM folder"),
                                                        vm->rom_dir);
        if (dir.isEmpty()) return;
        vm->rom_dir = QDir::cleanPath(dir);
        /* new machines look next to this one: .../roms/kim1 -> .../roms */
        const MachineType *t = &types[vm->type];
        QFileInfo fi(vm->rom_dir);
        const QString base = fi.fileName();
        const QString root = base == S(t->name) || (t->alias[0] && base == S(t->alias)) ? fi.path() : vm->rom_dir;
        ini_set("rom_root", root);
        show_roms();
        edit_changed();
    }

    /* A setting's new value: kept only when it isn't the default. */
    void setting_set(const GemuOptionDef *o, const QString &v) {
        if (v.isEmpty() || v == S(setting_default(o))) edit->features.remove(S(o->name));
        else edit->features[S(o->name)] = v;
        edit_changed();
    }

    /* A bool setting's current state, from a stored value or the default. */
    static bool setting_on(const GemuOptionDef *o, const QString &v) {
        bool on;
        return gemu_parse_bool(v.isEmpty() ? setting_default(o) : C8(v).b.constData(), &on) && on;
    }

    QWidget *page_general() {
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        QTabWidget *nb = new QTabWidget;

        /* Basic */
        Form g = tab(nb, "_Basic");
        ui->name = new QLineEdit(vm->name);
        QObject::connect(ui->name, &QLineEdit::textChanged, [this](const QString &v) {
            if (has_nonspace(v)) {
                edit->name = v;                     /* keep the old name until there is a new one */
                ui->dialog->setWindowTitle(QStringLiteral("%1 - Settings").arg(v));
            }
            edit_changed();
        });
        g.add("_Name:", ui->name);

        QHBoxLayout *tb = new QHBoxLayout;
        tb->setSpacing(10);
        QLabel *ic = icon_label(type_icon(t), 32);
        tb->addWidget(ic, 0, Qt::AlignTop);
        QVBoxLayout *tv = new QVBoxLayout;
        tv->setSpacing(2);
        QLabel *tt = bold_label(S(t->desc));
        tt->setWordWrap(true);
        tt->setTextInteractionFlags(Qt::TextSelectableByMouse);
        tv->addWidget(tt);
        tv->addWidget(dim(value_label(type_subtitle(t))));
        tb->addLayout(tv, 1);
        g.add("Machine:", boxed(tb), true);
        if (t->status[0]) {
            QLabel *st = markup_label(QStringLiteral("<span style='color:%1'>%2</span>")
                                      .arg(S(status_color(t->status)), esc(S(t->status))));
            st->setTextInteractionFlags(Qt::TextSelectableByMouse);
            g.add("Emulation:", st);
        }
        if (t->long_desc[0]) {
            QLabel *d = value_label(S(t->long_desc));
            d->setContentsMargins(0, 6, 0, 0);
            QLabel *l = g.add("Description:", d, true);
            l->setContentsMargins(0, 8, 0, 0);
        }

        /* ROMs */
        if (has_known_roms(t)) {
            g = tab(nb, "_ROMs");
            ui->rom_folder = new QPushButton(theme_icon("folder"), QString());
            ui->rom_folder->setStyleSheet(QStringLiteral("text-align: left; padding: 4px 8px;"));
            QObject::connect(ui->rom_folder, &QPushButton::clicked, [this]() { on_rom_folder(); });
            g.add("_Folder:", ui->rom_folder);
            ui->rom_summary = note(QString());
            g.add(nullptr, ui->rom_summary);
            QWidget *rl = new QWidget;
            ui->rom_list = new QVBoxLayout(rl);
            ui->rom_list->setContentsMargins(0, 0, 0, 0);
            ui->rom_list->setSpacing(3);
            g.add("Known ROMs:", rl, true);
            show_roms();
        }

        /* Features: how it runs, and the machine's -M switches */
        g = tab(nb, "_Features");
        const FamilyInfo *fi = family_info(t->family);
        QComboBox *accel = new QComboBox;
        if (fi && fi->jit) {
            combo_add(accel, QStringLiteral("default"), QStringLiteral("JIT recompiler (default)"));
            combo_add(accel, QStringLiteral("interpreter"), QStringLiteral("Interpreter"));
        } else {
            combo_add(accel, QStringLiteral("default"), QStringLiteral("Interpreter"));
            accel->setEnabled(false);
        }
        combo_set_id(accel, vm->accel.isEmpty() ? QStringLiteral("default") : vm->accel);
        QObject::connect(accel, &QComboBox::currentIndexChanged, [this, accel](int) {
            const QString id = combo_id(accel);
            edit->accel = id != QLatin1String("default") ? id : QString();
            edit_changed();
        });
        g.add("_Execution engine:", accel);
        g.add(nullptr, note(fi && fi->jit
            ? QStringLiteral("The JIT translates guest code to host code (x86-64 hosts) and is much faster; "
                             "the interpreter runs one instruction at a time, which is handy for debugging.")
            : QStringLiteral("This machine's processor runs in the interpreter.")));
        const GemuOptionDef *sets[MAX_SETTINGS];
        int n_sets = machine_settings(t->name, sets);
        for (int i = 0; i < n_sets; i++) {
            const GemuOptionDef *o = sets[i];
            if (i == 0) {
                QLabel *h = bold_label(QStringLiteral("Machine settings"));
                h->setContentsMargins(0, 10, 0, 0);
                g.add(nullptr, h);
            }
            const QString v = vm->features.value(S(o->name));
            if (o->kind == GEMU_OPT_BOOL) {
                QCheckBox *cb = new QCheckBox(S(o->desc));
                cb->setChecked(setting_on(o, v));
                QObject::connect(cb, &QCheckBox::toggled, [this, o](bool on) {
                    setting_set(o, on ? QStringLiteral("on") : QStringLiteral("off"));
                });
                cb->setToolTip(S(o->name));
                g.add(nullptr, cb);
                continue;
            }
            QWidget *w;
            const QString cur = v.isEmpty() ? S(setting_default(o)) : v;
            if (o->kind == GEMU_OPT_CHOICE) {
                QComboBox *c = new QComboBox;
                for (int k = 0; o->choices && o->choices[k]; k++) {
                    bool is_def = !strcmp(o->choices[k], setting_default(o));
                    combo_add(c, S(o->choices[k]),
                              is_def ? QStringLiteral("%1 (default)").arg(S(o->choices[k])) : S(o->choices[k]));
                }
                combo_set_id(c, cur);
                QObject::connect(c, &QComboBox::currentIndexChanged, [this, o, c](int) { setting_set(o, combo_id(c)); });
                w = c;
            } else if (o->kind == GEMU_OPT_INT) {
                QSpinBox *sb = new QSpinBox;
                qint64 lo = o->min || o->max ? o->min : INT32_MIN, hi = o->min || o->max ? o->max : INT32_MAX;
                sb->setRange((int)std::clamp<qint64>(lo, INT32_MIN, INT32_MAX), (int)std::clamp<qint64>(hi, INT32_MIN, INT32_MAX));
                sb->setValue((int)strtod(C8(cur), nullptr));
                QObject::connect(sb, &QSpinBox::valueChanged, [this, o](int n) { setting_set(o, QString::number(n)); });
                w = sb;
            } else {
                QLineEdit *e = new QLineEdit(v);
                e->setPlaceholderText(S(setting_default(o)));
                QObject::connect(e, &QLineEdit::textChanged, [this, o](const QString &s) { setting_set(o, s); });
                w = e;
            }
            QByteArray lab = QByteArray(o->desc) + ':';
            QLabel *fl = g.add(lab.constData(), w);
            fl->setText(S(o->desc) + ':');          /* no mnemonic in a description */
            fl->setToolTip(S(o->name));
        }

        /* Advanced */
        g = tab(nb, "_Advanced");
        QComboBox *disp = new QComboBox;
        combo_add(disp, QStringLiteral("default"), QStringLiteral("Machine default"));
        combo_add(disp, QStringLiteral("sdl"), QStringLiteral("SDL window"));
#ifdef GEMU_GTK
        combo_add(disp, QStringLiteral("gtk"), QStringLiteral("GTK window"));
#endif
        combo_add(disp, QStringLiteral("qt6"), QStringLiteral("Qt window"));
        combo_add(disp, QStringLiteral("none"), QStringLiteral("None (headless)"));
        combo_set_id(disp, vm->display.isEmpty() ? QStringLiteral("default") : vm->display);
        QObject::connect(disp, &QComboBox::currentIndexChanged, [this, disp](int) {
            const QString id = combo_id(disp);
            edit->display = id != QLatin1String("default") ? id : QString();
            edit_changed();
        });
        g.add("_Display:", disp);
        QLineEdit *extra = new QLineEdit(vm->extra);
        extra->setPlaceholderText(QStringLiteral("e.g. -monitor stdio -scale 2"));
        QObject::connect(extra, &QLineEdit::textChanged, [this](const QString &s) {
            edit->extra = s;
            edit_changed();
        });
        g.add("E_xtra arguments:", extra);
        g.add(nullptr, note(QStringLiteral("Anything else to pass to gemu, as you would type it. "
                                           "They go after the options the other pages make.")));
        return nb;
    }

    /* ── System ── */

    void ram_sync_scale(uint64_t bytes) {
        bool was = ui->syncing;
        ui->syncing = true;
        ui->ram_scale->setValue(bytes ? (int)std::lround(std::log2((double)bytes)) : 0);
        ui->syncing = was;
    }

    void ram_set(uint64_t bytes) {
        const MachineType *t = &types[edit->type];
        uint64_t def = size_parse(t->ram, type_ram_unit(t));
        edit->ram = bytes == def ? QString() : size_arg(bytes);
        edit_changed();
    }

    QWidget *page_system() {
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        QTabWidget *nb = new QTabWidget;

        /* Motherboard */
        Form g = tab(nb, "_Motherboard");
        bool any = false;
        uint64_t unit = type_ram_unit(t);
        if (type_ram_settable(t)) {
            uint64_t lo = size_parse(t->ram_min, unit), hi = size_parse(t->ram_max, unit);
            uint64_t def = size_parse(t->ram, unit);
            if (!lo) lo = 1024;
            uint64_t cur = !vm->ram.isEmpty() ? size_parse(C8(vm->ram), unit) : def;
            if (!cur) cur = def ? def : lo;
            ui->ram_unit = hi >= (16ull << 20) ? (1ull << 20) : 1024;

            QHBoxLayout *row = new QHBoxLayout;
            row->setSpacing(10);
            QVBoxLayout *sbox = new QVBoxLayout;
            sbox->setSpacing(0);
            int llo = (int)std::ceil(std::log2((double)lo)), lhi = (int)std::floor(std::log2((double)hi));
            ui->ram_scale = new QSlider(Qt::Horizontal);
            ui->ram_scale->setRange(llo, lhi);
            ui->ram_scale->setPageStep(1);
            ui->ram_scale->setTickPosition(QSlider::TicksBelow);
            ui->ram_scale->setTickInterval(1);
            ui->ram_scale->setMinimumWidth(280);
            sbox->addWidget(ui->ram_scale);
            QHBoxLayout *ends = new QHBoxLayout;
            ends->addWidget(dim(new QLabel(size_human(lo))));
            ends->addStretch(1);
            ends->addWidget(dim(new QLabel(size_human(hi))));
            sbox->addLayout(ends);
            row->addLayout(sbox, 1);
            ui->ram_spin = new QSpinBox;
            ui->ram_spin->setRange((int)(lo / ui->ram_unit), (int)(hi / ui->ram_unit));
            ui->ram_spin->setValue((int)(cur / ui->ram_unit));
            row->addWidget(ui->ram_spin, 0, Qt::AlignTop);
            QLabel *u = new QLabel(ui->ram_unit == 1024 ? QStringLiteral("KB") : QStringLiteral("MB"));
            u->setContentsMargins(0, 4, 0, 0);
            row->addWidget(u, 0, Qt::AlignTop);
            ram_sync_scale(cur);
            QObject::connect(ui->ram_scale, &QSlider::valueChanged, [this](int v) {
                if (ui->syncing) return;
                uint64_t bytes = 1ull << v;
                ui->syncing = true;
                ui->ram_spin->setValue((int)(bytes / ui->ram_unit));
                ui->syncing = false;
                ram_set(bytes);
            });
            QObject::connect(ui->ram_spin, &QSpinBox::valueChanged, [this](int v) {
                if (ui->syncing) return;
                uint64_t bytes = (uint64_t)v * ui->ram_unit;
                ram_sync_scale(bytes);
                ram_set(bytes);
            });
            QLabel *l = g.add("Base _Memory:", boxed(row), true);
            l->setBuddy(ui->ram_spin);
            l->setContentsMargins(0, 4, 0, 0);
            g.add(nullptr, note(QStringLiteral("The machine's standard is %1.").arg(size_human(def))));
            any = true;
        } else if (t->ram[0]) {
            g.add("Base Memory:", value_label(QStringLiteral("%1 (fixed)").arg(size_human(size_parse(t->ram, unit)))));
            any = true;
        }
        if (t->chipset[0]) {
            QComboBox *c = new QComboBox;
            combo_add(c, QStringLiteral("c"), S(t->chipset));
            c->setEnabled(false);
            g.add("_Chipset:", c);
            any = true;
        }
        if (!any) g.add(nullptr, note(QStringLiteral("Nothing to set on this machine's motherboard: "
                                                     "its memory and chips are fixed.")));

        /* Processor */
        g = tab(nb, "_Processor");
        QComboBox *cpu = new QComboBox;
        int n = 0;
        if (t->cpu[0]) {
            combo_add(cpu, QStringLiteral("default"), QStringLiteral("%1 (default)").arg(S(cpu_desc(t->cpu))));
            n++;
        }
        for (int i = 0; i < N_CPUS; i++)
            if (strcmp(cpus[i].family, t->family) == 0 && strcmp(cpus[i].id, t->cpu) != 0) {
                combo_add(cpu, S(cpus[i].id), S(cpus[i].desc));
                n++;
            }
        if (!n) combo_add(cpu, QStringLiteral("default"), QStringLiteral("Built in"));
        if (!combo_set_id(cpu, vm->cpu.isEmpty() ? QStringLiteral("default") : vm->cpu)) cpu->setCurrentIndex(0);
        cpu->setEnabled(n > 1);
        QObject::connect(cpu, &QComboBox::currentIndexChanged, [this, cpu](int) {
            const QString id = combo_id(cpu);
            edit->cpu = id != QLatin1String("default") ? id : QString();
            edit_changed();
        });
        g.add("P_rocessor:", cpu);
        if (n > 1)
            g.add(nullptr, note(QStringLiteral("Software written for the machine expects its own processor; "
                                               "another one is mostly useful for testing.")));
        if (strcmp(t->family, "ia64") == 0) {
            QSpinBox *count = new QSpinBox;
            count->setRange(1, MAX_CPU_COUNT);
            count->setValue(vm->cpu_count > 1 ? vm->cpu_count : 1);
            QObject::connect(count, &QSpinBox::valueChanged, [this](int v) {
                edit->cpu_count = v;
                edit_changed();
            });
            QHBoxLayout *cb = new QHBoxLayout;
            cb->addWidget(count);
            cb->addStretch(1);
            QLabel *l = g.add("Processor(_s):", boxed(cb));
            l->setBuddy(count);
            g.add(nullptr, note(QStringLiteral("Only one processor is emulated so far; this is kept for "
                                               "when SMP arrives and isn't passed to the machine yet.")));
        }
        return nb;
    }

    /* ── Storage ── */

    int selected_slot() {
        QTreeWidgetItem *it = ui->st_tree ? ui->st_tree->currentItem() : nullptr;
        return it ? it->data(0, Qt::UserRole).toInt() : -1;
    }

    /* A slot got an image: also add the device its drive needs. */
    void media_set(int slot, const QString &path) {
        Vm *vm = edit;
        Slot sv[MAX_SLOTS];
        type_slots(&types[vm->type], sv);
        if (path.isEmpty()) vm->media.remove(S(sv[slot].info->key));
        else vm->media[S(sv[slot].info->key)] = path;
        if (!path.isEmpty() && sv[slot].need[0] && !vm->devices.contains(S(sv[slot].need))) {
            vm->devices << S(sv[slot].need);
            devices_fill();
        }
        storage_fill();
        edit_changed();
    }

    /* A disk image's size: a VHD's disk, and how much of the file it takes */
    static bool fd_read_at(void *ud, uint64_t off, void *buf, size_t len) {
        return pread(*(int *)ud, buf, len, (off_t)off) == (ssize_t)len;
    }
    QString image_size(const QString &path, uint64_t file_len) {
        int fd = open(C8(path), O_RDONLY);
        GemuVhd *v = nullptr;
        if (fd >= 0) {
            GemuVhdIo io = { fd_read_at, nullptr, &fd };
            char err[256];
            gemu_vhd_open(&io, file_len, &v, err, sizeof err);
            close(fd);
        }
        if (!v) return size_human(file_len);
        QString s = QStringLiteral("%1 (VHD, %2; the file: %3)").arg(size_human(gemu_vhd_size(v)),
            gemu_vhd_dynamic(v) ? QStringLiteral("dynamic") : QStringLiteral("fixed"), size_human(file_len));
        gemu_vhd_close(v);
        return s;
    }

    /* Create an empty disk image - raw, or a dynamic VHD - and put it in
     * the slot. */
    void on_media_create(int slot) {
        Slot sv[MAX_SLOTS];
        type_slots(&types[edit->type], sv);
        const char *need = sv[slot].need;
        QDialog d(ui->dialog);
        d.setWindowTitle(QStringLiteral("Create a Hard Disk Image"));
        QVBoxLayout *v = new QVBoxLayout(&d);
        Form f = grid_form(0);
        v->addWidget(f.w);
        QHBoxLayout *fr = new QHBoxLayout;
        QLineEdit *file = new QLineEdit(QDir::current().absoluteFilePath(edit->id + QStringLiteral(".img")));
        file->setMinimumWidth(360);
        QPushButton *browse = new QPushButton(QStringLiteral("&Browse…"));
        fr->addWidget(file, 1);
        fr->addWidget(browse);
        QLabel *fl = f.add("_File:", boxed(fr));
        fl->setBuddy(file);
        QObject::connect(browse, &QPushButton::clicked, [&d, file]() {
            QString p = QFileDialog::getSaveFileName(&d, QStringLiteral("Create a Hard Disk Image"), file->text());
            if (!p.isEmpty()) file->setText(p);
        });
        QComboBox *fmt = new QComboBox;
        combo_add(fmt, QStringLiteral("raw"), QStringLiteral("Raw image (.img)"));
        combo_add(fmt, QStringLiteral("vhd"), QStringLiteral("VHD image, dynamic (.vhd)"));
        QHBoxLayout *fmr = new QHBoxLayout;
        fmr->addWidget(fmt);
        fmr->addStretch(1);
        f.add("F_ormat:", boxed(fmr))->setBuddy(fmt);
        /* the name follows the format */
        QObject::connect(fmt, QOverload<int>::of(&QComboBox::currentIndexChanged), [fmt, file](int) {
            QString t = file->text();
            const QString ext = fmt->currentData().toString() == QStringLiteral("vhd") ? QStringLiteral(".vhd")
                                                                                     : QStringLiteral(".img");
            if (t.endsWith(QStringLiteral(".img"), Qt::CaseInsensitive) ||
                t.endsWith(QStringLiteral(".vhd"), Qt::CaseInsensitive))
                file->setText(t.left(t.size() - 4) + ext);
        });
        QHBoxLayout *sr = new QHBoxLayout;
        QComboBox *preset = nullptr;
        QSpinBox *size = nullptr;
        for (int i = 0; i < N_DISK_PRESETS; i++) {
            if (strcmp(disk_presets[i].device, need) != 0) continue;
            if (!preset) preset = new QComboBox;
            combo_add(preset, QString::number((qulonglong)disk_presets[i].bytes), S(disk_presets[i].label));
        }
        QWidget *sizew;
        if (preset) {
            preset->setCurrentIndex(preset->count() > 1 ? 1 : 0);
            sr->addWidget(preset);
            sr->addWidget(dim(new QLabel(QStringLiteral("(the drive types the %1 knows)").arg(device_desc(S(need))))));
            sizew = preset;
        } else {
            size = new QSpinBox;
            size->setRange(1, 2 << 20);
            size->setSingleStep(1);
            size->setValue(8192);
            sr->addWidget(size);
            sr->addWidget(new QLabel(QStringLiteral("MB")));
            sr->addWidget(dim(new QLabel(QStringLiteral("(a sparse file: it takes no space until written)"))));
            sizew = size;
        }
        sr->addStretch(1);
        QLabel *sl = f.add("_Size:", boxed(sr));
        sl->setBuddy(sizew);
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton *create = bb->addButton(QStringLiteral("C&reate"), QDialogButtonBox::AcceptRole);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        QObject::connect(bb, &QDialogButtonBox::accepted, [&d, file]() {
            const QString p = file->text().trimmed();
            if (p.isEmpty()) return;
            if (QFileInfo::exists(p)) {
                QMessageBox q(QMessageBox::Question, QStringLiteral("GEMU"),
                              QStringLiteral("A file named “%1” already exists. Do you want to replace it?")
                              .arg(QFileInfo(p).fileName()),
                              QMessageBox::Cancel | QMessageBox::Yes, &d);
                q.setDefaultButton(QMessageBox::Cancel);
                no_native(q);
                if (q.exec() != QMessageBox::Yes) return;
            }
            d.accept();
        });
        v->addWidget(bb);
        create->setDefault(true);                   /* once it is in the dialog: its default then */
        if (d.exec() != QDialog::Accepted) return;
        const QString path = QFileInfo(file->text().trimmed()).absoluteFilePath();
        uint64_t bytes = preset ? preset->currentData().toString().toULongLong()
                                : (uint64_t)size->value() << 20;
        if (fmt->currentData().toString() == QStringLiteral("vhd")) {
            char err[600];
            if (gemu_vhd_create_dynamic(QFile::encodeName(path).constData(), bytes, err, sizeof err))
                media_set(slot, path);
            else
                message(ui->dialog, QMessageBox::Critical, QStringLiteral("Could not create the disk image"),
                        QString::fromLocal8Bit(err));
            return;
        }
        QFile out(path);
        bool ok = out.open(QIODevice::WriteOnly | QIODevice::Truncate) && out.resize((qint64)bytes);
        QString why = out.errorString();
        out.close();
        if (ok) media_set(slot, path);
        else message(ui->dialog, QMessageBox::Critical, QStringLiteral("Could not create the disk image"),
                     why.isEmpty() ? path : why);
    }

    /* The tree: controllers, and the drives on each with what's in them. */
    void storage_fill() {
        if (!ui->st_tree) return;
        Vm *vm = edit;
        int keep = selected_slot();
        Slot sv[MAX_SLOTS];
        int n = type_slots(&types[vm->type], sv);
        QTreeWidgetItem *pick = nullptr;
        {
            QSignalBlocker block(ui->st_tree);
            ui->st_tree->clear();
            for (int i = 0; i < n; i++) {
                const QString ctrl = sv[i].need[0] ? device_desc(S(sv[i].need)) : S(sv[i].info->controller);
                QTreeWidgetItem *parent = nullptr;
                for (int k = 0; k < ui->st_tree->topLevelItemCount() && !parent; k++)
                    if (ui->st_tree->topLevelItem(k)->text(0) == ctrl) parent = ui->st_tree->topLevelItem(k);
                if (!parent) {
                    parent = new QTreeWidgetItem(ui->st_tree, QStringList(ctrl));
                    QFont f = parent->font(0);
                    f.setBold(true);
                    parent->setFont(0, f);
                    parent->setIcon(0, theme_icon(sv[i].need[0] ? device_icon(sv[i].need) : "drive-removable-media"));
                    parent->setData(0, Qt::UserRole, -1);
                }
                const QString path = vm->media.value(S(sv[i].info->key));
                QTreeWidgetItem *it = new QTreeWidgetItem(parent, QStringList(
                    S(sv[i].info->label) + '\n' + (path.isEmpty() ? QStringLiteral("Empty") : QFileInfo(path).fileName())));
                it->setIcon(0, theme_icon(sv[i].info->icon));
                it->setData(0, Qt::UserRole, i);
                it->setToolTip(0, path);
                if (i == (keep >= 0 ? keep : 0)) pick = it;
            }
            ui->st_tree->expandAll();
            if (pick) ui->st_tree->setCurrentItem(pick);
        }
        storage_show(selected_slot());
    }

    /* The right side: the selected drive's image and what it is. */
    void storage_show(int slot) {
        Vm *vm = edit;
        QWidget *old = ui->st_attr->takeWidget();
        if (old) { old->hide(); old->deleteLater(); }
        Slot sv[MAX_SLOTS];
        int n = type_slots(&types[vm->type], sv);
        Form g = grid_form(10);
        ui->st_attr->setWidget(g.w);
        g.w->setAutoFillBackground(false);
        if (slot < 0 || slot >= n) {
            g.add(nullptr, note(QStringLiteral("Choose a drive on the left to put an image in it.")));
            return;
        }
        const Slot *s = &sv[slot];
        const QString path = vm->media.value(S(s->info->key));
        g.add(nullptr, bold_label(QStringLiteral("Attributes")));
        g.add("Drive:", value_label(S(s->info->label)));
        if (s->info->where[0] && !s->need[0]) g.add("Position:", value_label(S(s->info->where)));

        QHBoxLayout *row = new QHBoxLayout;
        row->setSpacing(6);
        QPushButton *file = new QPushButton(theme_icon("document-open"),
                                            path.isEmpty() ? QStringLiteral("(None)") : QFileInfo(path).fileName());
        file->setStyleSheet(QStringLiteral("text-align: left; padding: 4px 8px;"));
        file->setToolTip(path);
        QString what = S(s->info->what), pats;
        for (const QString &p : S(s->info->patterns).split(';', Qt::SkipEmptyParts))
            pats += (pats.isEmpty() ? QString() : QStringLiteral(" ")) + p + ' ' + p.toUpper();
        const QString filter = QStringLiteral("%1 (%2);;All files (*)").arg(what, pats);
        QObject::connect(file, &QPushButton::clicked, [this, slot, path, filter]() {
            QString p = QFileDialog::getOpenFileName(ui->dialog, QStringLiteral("Choose an image"), path, filter);
            if (!p.isEmpty()) media_set(slot, p);
        });
        row->addWidget(file, 1);
        QToolButton *eject = new QToolButton;
        eject->setIcon(theme_icon("media-eject"));
        eject->setToolTip(s->info->disk ? QStringLiteral("Remove the disk image") : QStringLiteral("Eject"));
        eject->setEnabled(!path.isEmpty());
        QObject::connect(eject, &QToolButton::clicked, [this, slot]() { media_set(slot, QString()); });
        row->addWidget(eject);
        QLabel *l = g.add("_Image:", boxed(row));
        l->setBuddy(file);
        if (s->info->disk) {
            QPushButton *create = new QPushButton(QStringLiteral("&Create New Disk Image…"));
            QObject::connect(create, &QPushButton::clicked, [this, slot]() { on_media_create(slot); });
            QHBoxLayout *cr = new QHBoxLayout;
            cr->addWidget(create);
            cr->addStretch(1);
            g.add("", boxed(cr));
        }

        QLabel *info = bold_label(QStringLiteral("Information"));
        info->setContentsMargins(0, 8, 0, 0);
        g.add(nullptr, info);
        if (!path.isEmpty()) {
            struct stat st;
            bool there = stat(C8(path), &st) == 0;
            g.add("Size:", value_label(!there ? QStringLiteral("The file is missing")
                                       : !S_ISREG(st.st_mode) ? QStringLiteral("Not a file")
                                       : image_size(path, (uint64_t)st.st_size)));
            g.add("Location:", value_label(path));
        } else {
            g.add(nullptr, note(s->info->disk ? QStringLiteral("No disk attached.") : QStringLiteral("Empty.")));
        }
        if (s->need[0]) {
            const QString dd = device_desc(S(s->need));
            g.add(nullptr, note(vm->devices.contains(S(s->need))
                ? QStringLiteral("This drive is on the %1 (%2).").arg(dd, S(s->need))
                : QStringLiteral("This drive is on the %1 (%2), which isn't attached: "
                                 "choosing an image adds it.").arg(dd, S(s->need))));
        }
    }

    QWidget *page_storage() {
        Slot sv[MAX_SLOTS];
        if (!type_slots(&types[edit->type], sv)) {
            Form f = grid_form(14);
            f.add(nullptr, note(QStringLiteral("This machine has no drives or sv: its software is in its ROMs.")));
            return f.w;
        }
        QSplitter *paned = new QSplitter(Qt::Horizontal);
        paned->setChildrenCollapsible(false);
        ui->st_tree = new QTreeWidget;
        ui->st_tree->setHeaderHidden(true);
        ui->st_tree->setIconSize(QSize(24, 24));
        ui->st_tree->setMinimumWidth(250);
        ui->st_tree->setTextElideMode(Qt::ElideRight);
        QObject::connect(ui->st_tree, &QTreeWidget::currentItemChanged, [this]() {
            if (!ui->syncing) storage_show(selected_slot());
        });
        paned->addWidget(framed(QStringLiteral("Storage Devices"), ui->st_tree));
        ui->st_attr = new QScrollArea;
        ui->st_attr->setWidgetResizable(true);
        ui->st_attr->setFrameShape(QFrame::NoFrame);
        ui->st_attr->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        ui->st_attr->viewport()->setAutoFillBackground(false);
        paned->addWidget(ui->st_attr);
        paned->setStretchFactor(0, 0);
        paned->setStretchFactor(1, 1);
        storage_fill();
        return paned;
    }

    /* ── Audio ── */

    QWidget *page_audio() {
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        Form g = grid_form(14);
        if (!type_has_audio(t)) {
            g.add(nullptr, note(QStringLiteral("This machine has no sound hardware GEMU can set up.")));
            return g.w;
        }
        bool on = vm->sound != QLatin1String("none");
        QCheckBox *en = new QCheckBox(QStringLiteral("&Enable Audio"));
        en->setChecked(on);
        g.add(nullptr, en);
        ui->sound_combo = new QComboBox;
        bool has_default = t->soundhw[0] && strcmp(t->soundhw, "none") != 0;
        if (has_default)
            combo_add(ui->sound_combo, QStringLiteral("default"),
                      QStringLiteral("%1 (default)").arg(sound_label(S(t->soundhw))));
        const GemuDevDesc3 *opts[16];
        int n = type_sound(t, opts, 16);
        for (int i = 0; i < n; i++) {
            if (has_default && strcmp(opts[i]->name, t->soundhw) == 0) continue;
            combo_add(ui->sound_combo, S(opts[i]->name), strip_status(opts[i]->desc));
        }
        if (!combo_set_id(ui->sound_combo, !vm->sound.isEmpty() && on ? vm->sound : QStringLiteral("default")))
            ui->sound_combo->setCurrentIndex(0);
        ui->sound_combo->setEnabled(on);
        QObject::connect(ui->sound_combo, &QComboBox::currentIndexChanged, [this](int) {
            const QString id = combo_id(ui->sound_combo);
            edit->sound = id != QLatin1String("default") ? id : QString();
            edit_changed();
        });
        QObject::connect(en, &QCheckBox::toggled, [this](bool on) {
            ui->sound_combo->setEnabled(on);
            if (!on) edit->sound = QStringLiteral("none");
            else {
                const QString id = combo_id(ui->sound_combo);
                edit->sound = id != QLatin1String("default") ? id : QString();
            }
            edit_changed();
        });
        QLabel *l = g.add("Audio _Controller:", ui->sound_combo);
        l->setContentsMargins(24, 0, 0, 0);
        return g.w;
    }

    /* ── Network ── */

    void nic_sync() {
        Vm *vm = edit;
        ui->nic_box->setEnabled(!vm->nic_off);
        bool tap = vm->nic_attach == QLatin1String("tap");
        ui->nic_ifname->setVisible(tap);
        ui->nic_ifname_label->setVisible(tap);
        ui->nic_fwd->setEnabled(!tap);
    }

    /* Port forwarding: a table of host -> guest rules, user mode (NAT) only. */
    void on_nic_forwarding() {
        Vm *vm = edit;
        QDialog d(ui->dialog);
        d.setWindowTitle(QStringLiteral("Port Forwarding Rules"));
        d.resize(620, 320);
        QVBoxLayout *v = new QVBoxLayout(&d);
        QHBoxLayout *hb = new QHBoxLayout;
        QTableWidget *tv = new QTableWidget(0, 5);
        tv->setHorizontalHeaderLabels({ QStringLiteral("Protocol"), QStringLiteral("Host IP"), QStringLiteral("Host Port"),
                                        QStringLiteral("Guest IP"), QStringLiteral("Guest Port") });
        tv->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        tv->verticalHeader()->hide();
        tv->setSelectionBehavior(QAbstractItemView::SelectRows);
        tv->setSelectionMode(QAbstractItemView::SingleSelection);
        auto add_row = [tv](const QStringList &cells) {
            int r = tv->rowCount();
            tv->insertRow(r);
            QComboBox *proto = new QComboBox;
            proto->addItems({ QStringLiteral("tcp"), QStringLiteral("udp") });
            proto->setCurrentText(cells[0]);
            tv->setCellWidget(r, 0, proto);
            for (int c = 1; c < 5; c++) tv->setItem(r, c, new QTableWidgetItem(cells[c]));
            return r;
        };
        for (const QString &rule : vm->nic_fwd) {
            /* [tcp|udp]:[hostaddr]:hostport-[guestaddr]:guestport */
            int dash = (int)rule.indexOf('-');
            if (dash < 0) continue;
            QStringList h = rule.left(dash).split(':'), gv = rule.mid(dash + 1).split(':');
            if (h.size() > 3) h = { h[0], h[1], h.mid(2).join(':') };
            if (gv.size() > 2) gv = { gv[0], gv.mid(1).join(':') };
            if (h.size() == 3 && gv.size() == 2)
                add_row({ h[0].isEmpty() ? QStringLiteral("tcp") : h[0], h[1], h[2], gv[0], gv[1] });
        }
        hb->addWidget(tv, 1);
        QVBoxLayout *side = new QVBoxLayout;
        QToolButton *add = new QToolButton;
        add->setIcon(theme_icon("list-add"));
        add->setToolTip(QStringLiteral("Add a rule"));
        QObject::connect(add, &QToolButton::clicked, [tv, add_row]() {
            int r = add_row({ QStringLiteral("tcp"), QString(), QString(), QString(), QString() });
            tv->setCurrentCell(r, 2);
            tv->editItem(tv->item(r, 2));
        });
        QToolButton *rem = new QToolButton;
        rem->setIcon(theme_icon("list-remove"));
        rem->setToolTip(QStringLiteral("Remove the selected rule"));
        QObject::connect(rem, &QToolButton::clicked, [tv]() {
            if (tv->currentRow() >= 0) tv->removeRow(tv->currentRow());
        });
        side->addWidget(add);
        side->addWidget(rem);
        side->addStretch(1);
        hb->addLayout(side);
        v->addLayout(hb, 1);
        v->addWidget(note(QStringLiteral("Connections to the host port reach the guest port. Leave the "
                                         "host IP empty for all addresses and the guest IP empty for the "
                                         "guest's DHCP address (10.0.2.15).")));
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        v->addWidget(bb);

        while (d.exec() == QDialog::Accepted) {
            QStringList rules;
            QString bad;
            for (int r = 0; r < tv->rowCount() && bad.isEmpty(); r++) {
                QString c[5];
                c[0] = static_cast<QComboBox *>(tv->cellWidget(r, 0))->currentText();
                for (int k = 1; k < 5; k++) c[k] = tv->item(r, k) ? tv->item(r, k)->text().trimmed() : QString();
                if (c[2].isEmpty() && c[4].isEmpty() && c[1].isEmpty() && c[3].isEmpty()) continue;   /* an empty row */
                if (!port_ok(C8(c[2])) || !port_ok(C8(c[4])))
                    bad = QStringLiteral("“%1” → “%2”: the host and guest ports must be numbers "
                                         "from 1 to 65535.").arg(c[2], c[4]);
                else
                    rules << QStringLiteral("%1:%2:%3-%4:%5").arg(c[0], c[1], c[2], c[3], c[4]);
            }
            if (!bad.isEmpty()) {
                QMessageBox b(QMessageBox::Warning, QStringLiteral("GEMU"), QStringLiteral("A rule isn't complete"),
                              QMessageBox::Close, &d);
                b.setInformativeText(bad);
                b.exec();
                continue;
            }
            vm->nic_fwd = rules;
            break;
        }
        edit_changed();
    }

    QWidget *page_network() {
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        const GemuDevDesc3 *nics[8];
        int n = type_nics(t, nics, 8);
        if (!n) {
            Form f = grid_form(14);
            f.add(nullptr, note(QStringLiteral("This machine has no network adapter.")));
            return f.w;
        }
        QTabWidget *nb = new QTabWidget;
        Form g = tab(nb, "Adapter _1");
        QCheckBox *en = new QCheckBox(QStringLiteral("&Enable Network Adapter"));
        en->setChecked(!vm->nic_off);
        QObject::connect(en, &QCheckBox::toggled, [this](bool on) {
            edit->nic_off = !on;
            nic_sync();
            edit_changed();
        });
        g.add(nullptr, en);

        Form box;
        box.w = ui->nic_box = new QWidget;
        box.g = new QGridLayout(box.w);
        box.g->setContentsMargins(24, 0, 0, 0);
        box.g->setVerticalSpacing(8);
        box.g->setHorizontalSpacing(12);
        box.g->setColumnStretch(1, 1);
        g.add(nullptr, box.w);
        QComboBox *attach = new QComboBox;
        combo_add(attach, QStringLiteral("user"), QStringLiteral("NAT"));
#ifdef __linux__
        combo_add(attach, QStringLiteral("tap"), QStringLiteral("TAP interface"));
#endif
        if (!combo_set_id(attach, vm->nic_attach.isEmpty() ? QStringLiteral("user") : vm->nic_attach))
            attach->setCurrentIndex(0);
        QObject::connect(attach, &QComboBox::currentIndexChanged, [this, attach](int) {
            edit->nic_attach = combo_id(attach) == QLatin1String("tap") ? QStringLiteral("tap") : QString();
            nic_sync();
            edit_changed();
        });
        box.add("_Attached to:", attach);
        ui->nic_ifname = new QLineEdit(vm->nic_ifname);
        ui->nic_ifname->setPlaceholderText(QStringLiteral("e.g. tap0"));
        QObject::connect(ui->nic_ifname, &QLineEdit::textChanged, [this](const QString &s) {
            edit->nic_ifname = s.trimmed();
            edit_changed();
        });
        ui->nic_ifname_label = box.add("_Name:", ui->nic_ifname);

        /* the "Advanced" expander */
        QToolButton *exp = new QToolButton;
        exp->setText(QStringLiteral("A&dvanced"));
        exp->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        exp->setArrowType(Qt::DownArrow);
        exp->setCheckable(true);
        exp->setChecked(true);
        exp->setAutoRaise(true);
        box.add(nullptr, exp);
        Form adv;
        adv.w = new QWidget;
        adv.g = new QGridLayout(adv.w);
        adv.g->setContentsMargins(16, 0, 0, 0);
        adv.g->setVerticalSpacing(8);
        adv.g->setHorizontalSpacing(12);
        adv.g->setColumnStretch(1, 1);
        box.add(nullptr, adv.w);
        QObject::connect(exp, &QToolButton::toggled, [exp, adv](bool on) {
            exp->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
            adv.w->setVisible(on);
        });
        QComboBox *model = new QComboBox;
        combo_add(model, QStringLiteral("default"), QStringLiteral("%1 (default)").arg(strip_status(nics[0]->desc)));
        for (int i = 1; i < n; i++) combo_add(model, S(nics[i]->name), strip_status(nics[i]->desc));
        if (!combo_set_id(model, vm->nic_model.isEmpty() ? QStringLiteral("default") : vm->nic_model))
            model->setCurrentIndex(0);
        model->setEnabled(n > 1);
        QObject::connect(model, &QComboBox::currentIndexChanged, [this, model](int) {
            const QString id = combo_id(model);
            edit->nic_model = id != QLatin1String("default") ? id : QString();
            edit_changed();
        });
        adv.add("Adapter _Type:", model);
        QHBoxLayout *macrow = new QHBoxLayout;
        macrow->setSpacing(6);
        ui->nic_mac = new QLineEdit(vm->nic_mac);
        ui->nic_mac->setPlaceholderText(QStringLiteral("Automatic"));
        ui->nic_mac->setMaxLength(17);
        ui->nic_mac->setFixedWidth(ui->nic_mac->fontMetrics().horizontalAdvance('0') * 22);
        QObject::connect(ui->nic_mac, &QLineEdit::textChanged, [this](const QString &s) {
            edit->nic_mac = s.toLower().trimmed();
            edit_changed();
        });
        macrow->addWidget(ui->nic_mac);
        QToolButton *regen = new QToolButton;
        regen->setIcon(theme_icon("view-refresh"));
        regen->setToolTip(QStringLiteral("Generate a new MAC address"));
        QObject::connect(regen, &QToolButton::clicked, [this]() {
            /* QEMU's prefix, as gemu's own default addresses use */
            QRandomGenerator *r = QRandomGenerator::global();
            ui->nic_mac->setText(QString::asprintf("52:54:00:%02x:%02x:%02x", r->bounded(256), r->bounded(256),
                                                   r->bounded(256)));
        });
        macrow->addWidget(regen);
        macrow->addStretch(1);
        QLabel *l = adv.add("_MAC Address:", boxed(macrow));
        l->setBuddy(ui->nic_mac);
        ui->nic_fwd = new QPushButton(QStringLiteral("&Port Forwarding…"));
        QObject::connect(ui->nic_fwd, &QPushButton::clicked, [this]() { on_nic_forwarding(); });
        QHBoxLayout *fr = new QHBoxLayout;
        fr->addWidget(ui->nic_fwd);
        fr->addStretch(1);
        adv.add("", boxed(fr));
        g.add(nullptr, note(QStringLiteral("NAT gives the guest a private network (10.0.2.x) that reaches "
                                           "the outside through the host. A TAP interface puts it on a host "
                                           "network interface you've set up (ip tuntap add NAME mode tap user $USER).")));
        return nb;
    }

    /* ── Devices ── */

    static QWidget *device_row(const QString &name, const QString &sub) {
        QWidget *row = new QWidget;
        QHBoxLayout *h = new QHBoxLayout(row);
        h->setContentsMargins(5, 5, 5, 5);
        h->setSpacing(10);
        h->addWidget(icon_label(device_icon(C8(name)), 32));
        QVBoxLayout *v = new QVBoxLayout;
        v->setSpacing(1);
        v->addWidget(bold_label(device_desc(name)));
        v->addWidget(dim(new QLabel(sub)));
        h->addLayout(v, 1);
        return row;
    }

    /* The devices that can be added: they fit the type, and aren't network
     * adapters (the Network page has those) or - unless they're input
     * devices, which can fill several ports - already attached. */
    int addable_devices(const Vm *vm, const GemuDevDesc3 **out, int max) {
        const MachineType *t = &types[vm->type];
        int n = 0;
        for (int i = 0; i < N_DEVICES && n < max; i++) {
            const GemuDevDesc3 *d = &devices[i];
            if (!fits(d->machines, t) || strcmp(d->name, "none") == 0 ||
                strcmp(device_category(d->name), "network") == 0 ||
                /* a second controller goes in the next port; other things come once */
                (vm->devices.contains(S(d->name)) && strcmp(device_category(d->name), "input") != 0))
                continue;
            out[n++] = d;
        }
        return n;
    }

    void devices_fill() {
        if (!ui->dev_list) return;
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        ui->dev_list->clear();
        for (int i = 0; i < vm->devices.size(); i++) {
            const QString &d = vm->devices[i];
            bool dflt = is_default_device(t, C8(d));
            bool fixed = dflt && !family_device_none(t->family);
            QListWidgetItem *it = new QListWidgetItem(ui->dev_list);
            QWidget *w = device_row(d, QStringLiteral("%1  ·  %2").arg(d, dflt ? QStringLiteral("standard")
                                                                               : QStringLiteral("added")));
            it->setSizeHint(w->sizeHint());
            it->setData(Qt::UserRole, i);
            it->setData(Qt::UserRole + 1, !fixed);                      /* removable */
            if (fixed) w->setToolTip(QStringLiteral("Built into this machine; it can't be taken off."));
            ui->dev_list->setItemWidget(it, w);
        }
        if (vm->devices.isEmpty()) {
            QListWidgetItem *it = new QListWidgetItem(QStringLiteral("No devices attached."), ui->dev_list);
            it->setFlags(Qt::NoItemFlags);
            it->setTextAlignment(Qt::AlignCenter);
        }
        ui->dev_remove->setEnabled(false);
        const GemuDevDesc3 *any[1];
        bool can_add = addable_devices(vm, any, 1) > 0;
        ui->dev_add->setEnabled(can_add);
        ui->dev_add->setToolTip(can_add ? QString() : QStringLiteral("No other devices fit this machine."));
    }

    void on_dev_add() {
        Vm *vm = edit;
        const MachineType *t = &types[vm->type];
        const GemuDevDesc3 *cand[64];
        int n = addable_devices(vm, cand, 64);
        if (!n) return;
        std::stable_sort(cand, cand + n, [](const GemuDevDesc3 *a, const GemuDevDesc3 *b) {
            int d = cat_rank(a->name) - cat_rank(b->name);
            return d ? d < 0 : strcmp(a->name, b->name) < 0;
        });
        QDialog d(ui->dialog);
        d.setWindowTitle(QStringLiteral("Add Device"));
        d.resize(460, 420);
        QVBoxLayout *v = new QVBoxLayout(&d);
        QListWidget *list = new QListWidget;
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        QListWidgetItem *first = nullptr;
        const char *prev = nullptr;
        for (int i = 0; i < n; i++) {
            const char *cat = device_category(cand[i]->name);
            if (!prev || strcmp(prev, cat) != 0) {
                QListWidgetItem *h = new QListWidgetItem(S(category_title(cat)), list);
                QFont f = h->font();
                f.setBold(true);
                h->setFont(f);
                h->setFlags(Qt::NoItemFlags);
                h->setForeground(QApplication::palette().color(QPalette::WindowText));
                prev = cat;
            }
            bool dflt = is_default_device(t, cand[i]->name);
            bool again = vm->devices.contains(S(cand[i]->name));
            QListWidgetItem *it = new QListWidgetItem(list);
            QWidget *w = device_row(S(cand[i]->name),
                                    S(cand[i]->name) + (again ? QStringLiteral("  ·  adds another")
                                                       : dflt ? QStringLiteral("  ·  standard on this machine") : QString()));
            it->setSizeHint(w->sizeHint());
            it->setData(Qt::UserRole, S(cand[i]->name));
            list->setItemWidget(it, w);
            if (!first) first = it;
        }
        list->setCurrentItem(first);
        QObject::connect(list, &QListWidget::itemDoubleClicked, [&d](QListWidgetItem *it) {
            if (it->flags() & Qt::ItemIsSelectable) d.accept();
        });
        v->addWidget(list, 1);
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton *addb = bb->addButton(QStringLiteral("&Add"), QDialogButtonBox::AcceptRole);
        QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        v->addWidget(bb);
        addb->setDefault(true);
        if (d.exec() == QDialog::Accepted) {
            QListWidgetItem *r = list->currentItem();
            if (r && (r->flags() & Qt::ItemIsSelectable)) {
                vm->devices << r->data(Qt::UserRole).toString();
                devices_fill();
                storage_fill();
                edit_changed();
            }
        }
    }

    void on_dev_remove() {
        QListWidgetItem *r = ui->dev_list->currentItem();
        if (!r || !r->data(Qt::UserRole + 1).toBool()) return;
        edit->devices.removeAt(r->data(Qt::UserRole).toInt());
        devices_fill();
        storage_fill();
        edit_changed();
    }

    QWidget *page_devices() {
        QWidget *box = new QWidget;
        QVBoxLayout *v = new QVBoxLayout(box);
        v->setContentsMargins(10, 10, 10, 10);
        v->setSpacing(8);
        ui->dev_list = new QListWidget;
        ui->dev_list->setSelectionMode(QAbstractItemView::SingleSelection);
        QObject::connect(ui->dev_list, &QListWidget::currentItemChanged, [this](QListWidgetItem *it) {
            ui->dev_remove->setEnabled(it && it->data(Qt::UserRole + 1).toBool());
        });
        v->addWidget(framed(QStringLiteral("Attached Devices"), ui->dev_list), 1);
        QHBoxLayout *bb = new QHBoxLayout;
        ui->dev_add = new QPushButton(theme_icon("list-add"), QStringLiteral("&Add Device…"));
        QObject::connect(ui->dev_add, &QPushButton::clicked, [this]() { on_dev_add(); });
        ui->dev_remove = new QPushButton(theme_icon("list-remove"), QStringLiteral("&Remove Device"));
        QObject::connect(ui->dev_remove, &QPushButton::clicked, [this]() { on_dev_remove(); });
        bb->addWidget(ui->dev_add);
        bb->addWidget(ui->dev_remove);
        bb->addStretch(1);
        v->addLayout(bb);
        devices_fill();
        return box;
    }

    /* ── The dialog ── */

    void open_settings() {
        if (!sel || ui) return;
        Vm *vm = sel;
        SettingsUi sui;
        ui = &sui;
        Vm copy = *vm;
        copy.shot = QImage();
        edit = &copy;

        QDialog dialog(window);
        sui.dialog = &dialog;
        dialog.setWindowTitle(QStringLiteral("%1 - Settings").arg(vm->name));
        dialog.resize(900, 600);
        QVBoxLayout *content = new QVBoxLayout(&dialog);
        content->setContentsMargins(0, 0, 0, 0);
        content->setSpacing(0);

        QHBoxLayout *hb = new QHBoxLayout;
        hb->setSpacing(0);
        QListWidget *nav = new QListWidget;
        nav->setIconSize(QSize(24, 24));
        nav->setFixedWidth(180);
        nav->setFrameShape(QFrame::NoFrame);
        nav->setSpacing(2);
        hb->addWidget(nav);
        hb->addWidget(separator(true));
        QVBoxLayout *right = new QVBoxLayout;
        right->setContentsMargins(10, 10, 10, 10);
        right->setSpacing(6);
        sui.title = new QLabel;
        QFont tf = sui.title->font();
        tf.setBold(true);
        tf.setPointSizeF(tf.pointSizeF() * 1.2);
        sui.title->setFont(tf);
        right->addWidget(sui.title);
        sui.stack = new QStackedWidget;
        right->addWidget(sui.stack, 1);
        hb->addLayout(right, 1);
        content->addLayout(hb, 1);

        content->addWidget(separator(false));
        QHBoxLayout *wb = new QHBoxLayout;
        wb->setContentsMargins(8, 8, 8, 8);
        wb->setSpacing(8);
        wb->addWidget(icon_label("dialog-warning", 24), 0, Qt::AlignTop);
        sui.warn = wrap_label();
        wb->addWidget(sui.warn, 1);
        sui.warn_box = boxed(wb);
        static_cast<QBoxLayout *>(sui.warn_box->layout())->setContentsMargins(8, 8, 8, 8);
        content->addWidget(sui.warn_box);
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok);
        bb->setContentsMargins(10, 4, 10, 10);
        sui.ok = bb->button(QDialogButtonBox::Ok);
        QObject::connect(bb, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        content->addWidget(bb);
        sui.ok->setDefault(true);

        sui.syncing = true;                  /* building: the widgets' first values aren't changes */
        struct { const char *page, *icon; QWidget *(Manager::*build)(); } pages[] = {
            { "General", "computer",                                    &Manager::page_general },
            { "System",  "preferences-system,applications-system",      &Manager::page_system },
            { "Storage", "drive-harddisk",                              &Manager::page_storage },
            { "Audio",   "audio-card,audio-speakers,audio-volume-high", &Manager::page_audio },
            { "Network", "network-wired,network-workgroup",             &Manager::page_network },
            { "Devices", "input-gaming,input-keyboard",                 &Manager::page_devices },
        };
        for (const auto &p : pages) {
            sui.stack->addWidget((this->*p.build)());
            QListWidgetItem *it = new QListWidgetItem(theme_icon(p.icon), S(p.page), nav);
            it->setSizeHint(QSize(170, 36));
        }
        sui.syncing = false;
        QObject::connect(nav, &QListWidget::currentRowChanged, [this, nav](int row) {
            if (row < 0) return;
            const QString page = nav->item(row)->text();
            ui->stack->setCurrentIndex(row);
            ui->title->setText(page);
            ini_set("settings_page", page);
        });
        if (sui.nic_box) nic_sync();
        edit_changed();

        QString last;
        int pick = 0;
        if (ini_get("settings_page", &last))
            for (int i = 0; i < nav->count(); i++)
                if (nav->item(i)->text() == last) pick = i;
        nav->setCurrentRow(pick);

        int resp = dialog.exec();
        ui = nullptr;
        edit = nullptr;
        if (resp == QDialog::Accepted) {
            vm_apply(vm, copy);
            vm_save(vm);
            update_row(vm);
        }
        if (closing) return;
        show_details();
        update_buttons();
    }

    /* ── New machine ── */

    void new_machine() {
        struct Picker {
            QDialog     *dialog;
            QLineEdit   *search, *name;
            QTreeWidget *tree;
            QLabel      *title, *sub, *desc;
            QPushButton *create;
            int          type = -1;
            bool         name_edited = false;
        } p;
        QDialog dialog(window);
        p.dialog = &dialog;
        dialog.setWindowTitle(QStringLiteral("New Machine"));
        dialog.resize(900, 560);
        QVBoxLayout *content = new QVBoxLayout(&dialog);
        content->setContentsMargins(0, 0, 0, 0);
        content->setSpacing(0);
        QSplitter *paned = new QSplitter(Qt::Horizontal);
        paned->setChildrenCollapsible(false);

        QWidget *left = new QWidget;
        QVBoxLayout *lv = new QVBoxLayout(left);
        lv->setContentsMargins(8, 8, 8, 8);
        lv->setSpacing(6);
        p.search = new QLineEdit;
        p.search->setPlaceholderText(QStringLiteral("Search machine types"));
        p.search->setClearButtonEnabled(true);
        p.search->addAction(theme_icon("edit-find,system-search"), QLineEdit::LeadingPosition);
        lv->addWidget(p.search);
        p.tree = new QTreeWidget;
        p.tree->setHeaderLabels({ QStringLiteral("Type"), QStringLiteral("Description"), QStringLiteral("Status") });
        p.tree->setRootIsDecorated(true);
        p.tree->setUniformRowHeights(true);
        p.tree->header()->setStretchLastSection(false);
        p.tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        p.tree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        p.tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        p.tree->setTextElideMode(Qt::ElideRight);
        for (int f = 0; f < N_FAMILIES; f++) {
            QTreeWidgetItem *fam = nullptr;
            for (int i = 0; i < N_TYPES; i++) {
                const MachineType *t = &types[i];
                if (strcmp(t->family, families[f].family) != 0 || !type_installed(t)) continue;
                if (!fam) {
                    fam = new QTreeWidgetItem(p.tree, QStringList(S(families[f].label)));
                    QFont bf = fam->font(0);
                    bf.setBold(true);
                    fam->setFont(0, bf);
                    fam->setData(0, Qt::UserRole, -1);
                }
                QTreeWidgetItem *it = new QTreeWidgetItem(fam, { S(t->name), S(t->desc), S(t->status) });
                it->setData(0, Qt::UserRole, i);
                it->setData(0, Qt::UserRole + 1, QStringLiteral("%1 %2 %3 %4").arg(S(t->name), S(t->desc), S(t->status),
                                                                                    S(families[f].label)).toCaseFolded());
                if (t->status[0]) it->setForeground(2, QColor(S(status_color(t->status))));
                it->setToolTip(1, S(t->desc));
            }
        }
        lv->addWidget(p.tree, 1);
        paned->addWidget(left);

        QWidget *right = new QWidget;
        right->setMinimumWidth(300);
        QVBoxLayout *rv = new QVBoxLayout(right);
        rv->setContentsMargins(12, 12, 12, 12);
        rv->setSpacing(6);
        p.title = wrap_label();
        QFont tf = p.title->font();
        tf.setBold(true);
        tf.setPointSizeF(tf.pointSizeF() * 1.2);
        p.title->setFont(tf);
        rv->addWidget(p.title);
        p.sub = wrap_label();
        dim(p.sub);
        rv->addWidget(p.sub);
        p.desc = wrap_label();
        p.desc->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        p.desc->setContentsMargins(0, 6, 0, 0);
        QWidget *dw = new QWidget;
        QVBoxLayout *dv = new QVBoxLayout(dw);
        dv->setContentsMargins(0, 0, 0, 0);
        dv->addWidget(p.desc);
        dv->addStretch(1);
        rv->addWidget(scrolled(dw), 1);
        paned->addWidget(right);
        paned->setStretchFactor(0, 1);
        paned->setStretchFactor(1, 0);
        paned->setSizes({ 560, 340 });
        content->addWidget(paned, 1);

        content->addWidget(separator(false));
        QHBoxLayout *nb = new QHBoxLayout;
        nb->setContentsMargins(8, 8, 8, 8);
        nb->setSpacing(8);
        QLabel *nl = new QLabel(QStringLiteral("&Name"));
        nb->addWidget(nl);
        p.name = new QLineEdit;
        nl->setBuddy(p.name);
        nb->addWidget(p.name, 1);
        content->addLayout(nb);
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
        bb->setContentsMargins(8, 0, 8, 8);
        p.create = bb->addButton(QStringLiteral("C&reate"), QDialogButtonBox::AcceptRole);
        QObject::connect(bb, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(bb, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        content->addWidget(bb);
        p.create->setDefault(true);

        auto update = [&p]() {
            p.create->setEnabled(p.type >= 0 && has_nonspace(p.name->text()));
        };
        auto show = [&p, update, this](int type) {
            p.type = type;
            if (type < 0) {
                p.title->setText(QStringLiteral("Choose a machine type"));
                p.sub->setText(QString());
                p.desc->setText(QString());
            } else {
                const MachineType *t = &types[type];
                p.title->setText(S(t->desc));
                p.sub->setText(type_subtitle(t));
                p.desc->setText(S(t->long_desc));
                if (!p.name_edited) {               /* suggest a name until the user types one */
                    QSignalBlocker block(p.name);
                    p.name->setText(unique_name(short_name(t->desc)));
                }
            }
            update();
        };
        /* Select the type called name ("" = the first one shown); true if found. */
        auto select = [&p](const QString &name) {
            for (int f = 0; f < p.tree->topLevelItemCount(); f++) {
                QTreeWidgetItem *fam = p.tree->topLevelItem(f);
                if (fam->isHidden()) continue;
                for (int c = 0; c < fam->childCount(); c++) {
                    QTreeWidgetItem *it = fam->child(c);
                    int index = it->data(0, Qt::UserRole).toInt();
                    if (it->isHidden() || index < 0) continue;
                    if (name.isEmpty() || S(types[index].name) == name) {
                        fam->setExpanded(true);
                        p.tree->setCurrentItem(it);
                        p.tree->scrollToItem(it, QAbstractItemView::PositionAtCenter);
                        return true;
                    }
                }
            }
            return false;
        };
        QObject::connect(p.tree, &QTreeWidget::currentItemChanged, [&p, show](QTreeWidgetItem *it) {
            show(it ? it->data(0, Qt::UserRole).toInt() : -1);
        });
        QObject::connect(p.tree, &QTreeWidget::itemDoubleClicked, [&p](QTreeWidgetItem *it) {
            if (it->data(0, Qt::UserRole).toInt() >= 0 && p.create->isEnabled()) p.dialog->accept();
        });
        QObject::connect(p.name, &QLineEdit::textEdited, [&p]() { p.name_edited = true; });
        QObject::connect(p.name, &QLineEdit::textChanged, update);
        QObject::connect(p.search, &QLineEdit::textChanged, [&p, select, show](const QString &q) {
            const QString keep = p.type >= 0 ? S(types[p.type].name) : QString();
            const QString needle = q.toCaseFolded();
            for (int f = 0; f < p.tree->topLevelItemCount(); f++) {
                QTreeWidgetItem *fam = p.tree->topLevelItem(f);
                bool any = false;
                for (int c = 0; c < fam->childCount(); c++) {
                    QTreeWidgetItem *it = fam->child(c);
                    bool vis = needle.isEmpty() || it->data(0, Qt::UserRole + 1).toString().contains(needle);
                    it->setHidden(!vis);
                    any = any || vis;
                }
                fam->setHidden(!any);
            }
            if (!needle.isEmpty()) p.tree->expandAll();
            if (!(!keep.isEmpty() && select(keep)) && !select(QString())) {
                p.tree->setCurrentItem(nullptr);
                show(-1);
            }
        });

        show(-1);
        QString last;
        if (!(ini_get("last_type", &last) && !last.isEmpty() && select(last))) select(QString());
        p.search->setFocus();

        if (dialog.exec() != QDialog::Accepted || p.type < 0 || closing) return;
        const MachineType *t = &types[p.type];
        Vm *vm = new Vm;
        vm->id = new_vm_id(t->name);
        vm->name = p.name->text().trimmed();
        vm->type = p.type;
        vm_attach_defaults(vm);
        vm->rom_dir = find_rom_dir(t);
        vm_save(vm);
        vms.push_back(vm);
        ini_set("last_type", S(t->name));
        sel = vm;
        fill_list();
        select_vm(vm);
    }

    /* ── Delete ── */

    void delete_machine() {
        Vm *vm = sel;
        if (!vm || vm->running) return;
        QMessageBox d(QMessageBox::Question, QStringLiteral("GEMU"),
                      QStringLiteral("Delete “%1”?").arg(vm->name), QMessageBox::NoButton, window);
        d.setInformativeText(QStringLiteral("Only its settings are removed. ROMs, disk images and other "
                                            "files it uses are left alone."));
        QPushButton *cancel = d.addButton(QMessageBox::Cancel);
        QPushButton *del = d.addButton(QStringLiteral("&Delete"), QMessageBox::DestructiveRole);
        d.setDefaultButton(cancel);       /* Enter is Cancel's, as in GTK */
        no_native(d);
        d.exec();
        if (d.clickedButton() != del || closing) return;

        const QString path = vm_path(vm->id);
        if (!QFile::remove(path) && QFileInfo::exists(path)) {
            message(nullptr, QMessageBox::Critical, QStringLiteral("Could not delete the machine"), path);
            return;
        }
        sel = nullptr;
        vms.erase(std::find(vms.begin(), vms.end(), vm));
        delete vm;
        fill_list();
        if (!vms.empty()) select_vm(vms[0]);
        else { sel = nullptr; show_details(); update_buttons(); }
    }

    /* ── Start ── */

    /* A machine started or stopped. */
    void update_running(Vm *vm) {
        update_row(vm);
        if (sel == vm) {
            update_buttons();
            if (preview) preview->update();
        }
    }

    /* Pass the machine's stderr through and keep its tail for the error
     * dialog; false at EOF or on an error. */
    bool child_stderr(Child *c) {
        char buf[4096];
        for (;;) {
            ssize_t n = read(c->err_fd, buf, sizeof buf);
            if (n > 0) {
                fwrite(buf, 1, (size_t)n, stderr);
                fflush(stderr);
                c->err_text.append(buf, (qsizetype)n);
                if (c->err_text.size() > ERR_KEEP) c->err_text.remove(0, c->err_text.size() - ERR_KEEP);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            return n < 0 && errno == EAGAIN;
        }
    }

    /* Frames from the machine's preview pipe (see gemu/screendump.h): keep
     * the newest as its screenshot; false to stop reading. */
    bool child_preview(Child *c) {
        char buf[65536];
        bool open = true;
        for (;;) {
            ssize_t n = read(c->prv_fd, buf, sizeof buf);
            if (n > 0) { c->prv_buf.append(buf, (qsizetype)n); continue; }
            if (n < 0 && errno == EINTR) continue;
            open = n < 0 && errno == EAGAIN;
            break;
        }
        QByteArray &b = c->prv_buf;
        while (b.size() >= 16) {
            if (memcmp(b.constData(), GEMU_PREVIEW_MAGIC, 8) != 0) {      /* out of step: give up */
                b.clear();
                return false;
            }
            const uchar *h = reinterpret_cast<const uchar *>(b.constData());
            uint32_t w = h[8] | h[9] << 8 | h[10] << 16 | (uint32_t)h[11] << 24;
            uint32_t ht = h[12] | h[13] << 8 | h[14] << 16 | (uint32_t)h[15] << 24;
            if (!w || !ht || w > 4096 || ht > 4096) return false;
            qsizetype len = 16 + (qsizetype)w * ht * 3;
            if (b.size() < len) break;
            c->vm->shot = QImage(h + 16, (int)w, (int)ht, (qsizetype)w * 3, QImage::Format_RGB888).copy();
            b.remove(0, len);
            if (sel == c->vm && preview) preview->update();
        }
        return open;
    }

    void child_exit(Child *c, int status) {
        if (c->prv_n) { delete c->prv_n; c->prv_n = nullptr; }
        if (c->prv_fd >= 0) close(c->prv_fd);
        c->vm->shot = QImage();
        if (c->err_n) { child_stderr(c); delete c->err_n; c->err_n = nullptr; }   /* whatever is left */
        close(c->err_fd);
        children.erase(std::find(children.begin(), children.end(), c));

        running--;
        c->vm->running = false;
        if (!closing) {
            update_running(c->vm);
            QString why;
            if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
                why = QStringLiteral("Child process exited with code %1").arg(WEXITSTATUS(status));
            else if (WIFSIGNALED(status))
                why = QStringLiteral("Child process killed by signal %1").arg(WTERMSIG(status));
            else if (WIFSTOPPED(status))
                why = QStringLiteral("Child process stopped by signal %1").arg(WSTOPSIG(status));
            else if (!WIFEXITED(status))
                why = QStringLiteral("Child process exited abnormally");
            if (!why.isEmpty()) {
                const QString tail = QString::fromUtf8(c->err_text).trimmed();
                message(nullptr, QMessageBox::Critical, QStringLiteral("%1 stopped with an error").arg(c->vm->name),
                        tail.isEmpty() ? why : tail);
            }
        } else if (!running && loop) {
            loop->quit();
        }
        delete c;
    }

    void reap() {
        for (size_t i = 0; i < children.size(); ) {
            Child *c = children[i];
            int status = 0;
            pid_t r = waitpid(c->pid, &status, WNOHANG);
            if (r == c->pid || (r < 0 && errno == ECHILD)) child_exit(c, status);
            else i++;
        }
    }

    void start() {
        Vm *vm = sel;
        QString err;
        if (!vm || vm->running || !build_argv(vm, &argv, &err)) return;

        /* run it in its family's core (gemu-core-FAMILY), found as gemu finds it */
        const char *core = family_core(types[vm->type].family);
        if (!core) {
            char name[64];
            message(nullptr, QMessageBox::Critical, QStringLiteral("Could not start %1").arg(vm->name),
                    QStringLiteral("Its core, %1, isn't installed.")
                    .arg(S(gemu_core_name(types[vm->type].family, name, sizeof name))));
            return;
        }
        std::vector<QByteArray> args;
        args.push_back(QByteArray(core));
        for (int i = 1; i < argv.size(); i++) args.push_back(argv[i].toUtf8());
        std::vector<char *> cargv;
        for (QByteArray &a : args) cargv.push_back(a.data());
        cargv.push_back(nullptr);
        /* the screen for the preview comes back on fd 3 (GEMU_PREVIEW_FD) */
        std::vector<QByteArray> envs;
        for (char **e = environ; *e; e++)
            if (strncmp(*e, "GEMU_PREVIEW_FD=", 16) != 0) envs.push_back(QByteArray(*e));
        envs.push_back(QByteArray("GEMU_PREVIEW_FD=3"));
        std::vector<char *> cenv;
        for (QByteArray &e : envs) cenv.push_back(e.data());
        cenv.push_back(nullptr);

        int errp[2], prv[2] = { -1, -1 };
        if (pipe2(errp, O_CLOEXEC) != 0) {
            message(nullptr, QMessageBox::Critical, QStringLiteral("Could not start %1").arg(vm->name),
                    S(strerror(errno)));
            return;
        }
        bool have_prv = pipe2(prv, O_CLOEXEC) == 0;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        /* stdin and stdout stay the manager's, so -monitor stdio works from a terminal */
        posix_spawn_file_actions_adddup2(&fa, errp[1], 2);
        if (have_prv) posix_spawn_file_actions_adddup2(&fa, prv[1], 3);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
        posix_spawn_file_actions_addclosefrom_np(&fa, have_prv ? 4 : 3);
#endif
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        sigset_t none;
        sigemptyset(&none);
        posix_spawnattr_setsigmask(&attr, &none);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
        pid_t pid;
        int rc = posix_spawn(&pid, core, &fa, &attr, cargv.data(), have_prv ? cenv.data() : environ);
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&fa);
        close(errp[1]);
        if (have_prv) close(prv[1]);
        if (rc != 0) {
            close(errp[0]);
            if (have_prv) close(prv[0]);
            message(nullptr, QMessageBox::Critical, QStringLiteral("Could not start %1").arg(vm->name),
                    QStringLiteral("Failed to execute child process “%1” (%2)").arg(S(core), S(strerror(rc))));
            return;
        }

        Child *c = new Child;
        c->vm = vm;
        c->pid = pid;
        c->err_fd = errp[0];
        fcntl(c->err_fd, F_SETFL, fcntl(c->err_fd, F_GETFL) | O_NONBLOCK);
        c->err_n = new QSocketNotifier(c->err_fd, QSocketNotifier::Read);
        QObject::connect(c->err_n, &QSocketNotifier::activated, [this, c]() {
            if (!child_stderr(c)) c->err_n->setEnabled(false);
        });
        if (have_prv) {
            c->prv_fd = prv[0];
            fcntl(c->prv_fd, F_SETFL, fcntl(c->prv_fd, F_GETFL) | O_NONBLOCK);
            c->prv_n = new QSocketNotifier(c->prv_fd, QSocketNotifier::Read);
            QObject::connect(c->prv_n, &QSocketNotifier::activated, [this, c]() {
                if (!child_preview(c)) c->prv_n->setEnabled(false);
            });
        }
        children.push_back(c);
        vm->running = true;
        running++;
        update_running(vm);
        reap();                                     /* it may be gone already */
    }

    /* ── Details ── *
     * The right pane: what the selected machine is and how it is set up, in
     * sections of "key: value" rows.  Read-only; Settings changes it. */

    struct Section { QGridLayout *g; int row; };

    /* A section: icon + bold title, then a grid for detail_row(). */
    static Section detail_section(QVBoxLayout *parent, const char *icon, const char *title, QVBoxLayout **box_out = nullptr) {
        QVBoxLayout *box = new QVBoxLayout;
        box->setContentsMargins(8, 8, 8, 8);
        box->setSpacing(4);
        QHBoxLayout *head = new QHBoxLayout;
        head->setSpacing(6);
        head->addWidget(icon_label(icon, 16));
        head->addWidget(bold_label(S(title)), 1);
        box->addLayout(head);
        QGridLayout *grid = new QGridLayout;
        grid->setHorizontalSpacing(16);
        grid->setVerticalSpacing(2);
        grid->setContentsMargins(22, 0, 0, 0);
        grid->setColumnStretch(1, 1);
        box->addLayout(grid);
        parent->addLayout(box);
        parent->addWidget(separator(false));
        if (box_out) *box_out = box;
        return { grid, 0 };
    }

    static QLabel *detail_row(Section &s, const char *key, const QString &value) {
        QLabel *v = new QLabel(value);
        v->setTextFormat(Qt::PlainText);
        v->setWordWrap(true);
        v->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        v->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QSizePolicy sp(QSizePolicy::Ignored, QSizePolicy::Preferred);
        sp.setHeightForWidth(true);                 /* the wrapped text's height, at the width it gets */
        v->setSizePolicy(sp);
        if (key) {
            QString k = S(key);
            if (!k.endsWith(':')) k += ':';
            QLabel *kl = new QLabel(k);
            kl->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            s.g->addWidget(kl, s.row, 0);
            s.g->addWidget(v, s.row++, 1);
        } else {
            s.g->addWidget(v, s.row++, 0, 1, 2);
        }
        return v;
    }

    static QString display_name(const QString &d) {
        if (d.isEmpty()) return QStringLiteral("Machine default");
        if (d == QLatin1String("sdl")) return QStringLiteral("SDL window");
        if (d == QLatin1String("gtk")) return QStringLiteral("GTK window");
        if (d == QLatin1String("qt6")) return QStringLiteral("Qt window");
        if (d == QLatin1String("none")) return QStringLiteral("None (headless)");
        return d;
    }

    void show_details() {
        Vm *vm = sel;
        stack->setCurrentIndex(vm ? 1 : 0);
        preview = nullptr;
        QWidget *old = details->takeWidget();
        if (old) { old->hide(); old->deleteLater(); }
        if (!vm) return;
        const MachineType *t = &types[vm->type];
        const FamilyInfo *fi = family_info(t->family);
        QWidget *page = new QWidget;
        QVBoxLayout *pv = new QVBoxLayout(page);
        pv->setContentsMargins(0, 0, 0, 0);
        pv->setSpacing(0);

        /* General (+ ROMs) beside the preview */
        QHBoxLayout *top = new QHBoxLayout;
        top->setSpacing(0);
        QVBoxLayout *left = new QVBoxLayout;
        left->setSpacing(0);
        Section g = detail_section(left, "computer", "General");
        detail_row(g, "Name", vm->name);
        detail_row(g, "Machine", S(t->desc));
        detail_row(g, "Type", QStringLiteral("%1 (%2)").arg(S(t->name), S(fi ? fi->label : t->family)));
        if (t->status[0]) {
            QLabel *st = detail_row(g, "Emulation", QString());
            st->setTextFormat(Qt::RichText);
            st->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(S(status_color(t->status)), esc(S(t->status))));
        }
        if (t->alias[0]) detail_row(g, "Variant of", S(t->alias));
        if (has_known_roms(t)) {
            int total = 0, hits = roms_found(vm, &total);
            detail_row(g, "ROM folder", vm->rom_dir.isEmpty() ? QStringLiteral("Not set") : vm->rom_dir);
            detail_row(g, "ROMs found", hits == total ? QStringLiteral("All %1 known ROMs").arg(total)
                                                      : QStringLiteral("%1 of %2 known ROMs").arg(hits).arg(total));
        }
        left->addStretch(1);
        top->addLayout(left, 1);
        top->addWidget(separator(true));
        QVBoxLayout *pbox = new QVBoxLayout;
        QVBoxLayout *psec = nullptr;
        detail_section(pbox, "video-display", "Preview", &psec);
        preview = new Preview(this);
        psec->addWidget(preview);                   /* under the title, not indented like the rows */
        pbox->addStretch(1);
        top->addLayout(pbox);
        pv->addLayout(top);
        pv->addWidget(separator(false));

        /* System */
        Section s = detail_section(pv, "preferences-system,applications-system", "System");
        if (t->ram[0] || !vm->ram.isEmpty()) {
            uint64_t unit = type_ram_unit(t);
            detail_row(s, "Base Memory", size_human(!vm->ram.isEmpty() ? size_parse(C8(vm->ram), unit)
                                                                       : size_parse(t->ram, unit)));
        }
        const QString cpu = !vm->cpu.isEmpty() ? vm->cpu : S(t->cpu);
        if (!cpu.isEmpty()) {
            const QString d = S(cpu_desc(C8(cpu)));
            detail_row(s, "Processor", vm->cpu_count > 1
                       ? QStringLiteral("%1 (%2 configured, 1 emulated)").arg(d).arg(vm->cpu_count) : d);
        }
        detail_row(s, "Execution engine", fi && fi->jit && vm->accel.isEmpty() ? QStringLiteral("JIT recompiler")
                                                                              : QStringLiteral("Interpreter"));
        if (t->chipset[0]) detail_row(s, "Chipset", S(t->chipset));
        if (!vm->features.isEmpty()) {
            const QString m = machine_arg(vm);
            int comma = (int)m.indexOf(',');
            detail_row(s, "Settings changed", comma >= 0 ? m.mid(comma + 1) : QString());
        }

        /* Storage */
        Slot sv[MAX_SLOTS];
        int n = type_slots(t, sv);
        if (n) {
            Section st = detail_section(pv, "drive-harddisk", "Storage");
            for (int i = 0; i < n; i++) {
                const QString path = vm->media.value(S(sv[i].info->key));
                QLabel *v = detail_row(st, sv[i].info->label,
                                       path.isEmpty() ? QStringLiteral("Empty") : QFileInfo(path).fileName());
                v->setToolTip(path);
            }
        }

        /* Audio */
        Section a = detail_section(pv, "audio-card,audio-speakers,audio-volume-high", "Audio");
        if (!type_has_audio(t)) detail_row(a, nullptr, QStringLiteral("None"));
        else if (vm->sound == QLatin1String("none")) detail_row(a, nullptr, QStringLiteral("Disabled"));
        else detail_row(a, "Controller", sound_label(!vm->sound.isEmpty() ? vm->sound : S(t->soundhw)));

        /* Network */
        const GemuDevDesc3 *nics[4] = {};
        if (type_nics(t, nics, 4)) {
            Section nw = detail_section(pv, "network-wired,network-workgroup", "Network");
            if (vm->nic_off) detail_row(nw, "Adapter 1", QStringLiteral("Disabled"));
            else {
                const GemuDevDesc3 *model = nics[0];
                for (int i = 0; !vm->nic_model.isEmpty() && i < 4 && nics[i]; i++)
                    if (S(nics[i]->name) == vm->nic_model) model = nics[i];
                bool tap = vm->nic_attach == QLatin1String("tap");
                const QString how = tap ? QStringLiteral("TAP interface%1%2").arg(vm->nic_ifname.isEmpty() ? QString()
                                                                                  : QStringLiteral(" "), vm->nic_ifname)
                                        : QStringLiteral("NAT%1").arg(vm->nic_fwd.isEmpty() ? QString()
                                                                      : QStringLiteral(", port forwarding"));
                detail_row(nw, "Adapter 1", QStringLiteral("%1 (%2)").arg(strip_status(model->desc), how));
            }
        }

        /* Devices */
        Section d = detail_section(pv, "input-gaming,input-keyboard", "Devices");
        QStringList att;
        for (const QString &dev : vm->devices) att << device_desc(dev);
        detail_row(d, "Attached", att.isEmpty() ? QStringLiteral("None") : att.join('\n'));

        /* Display / options */
        Section o = detail_section(pv, "preferences-desktop-display,video-display", "Display");
        detail_row(o, "Display", display_name(vm->display));
        detail_row(o, "Extra arguments", vm->extra.isEmpty() ? QStringLiteral("None") : vm->extra);

        /* Command line */
        Section c = detail_section(pv, "utilities-terminal", "Command line");
        QString err;
        const QString cl = cmdline_text(vm, &err);
        QLabel *cv = detail_row(c, nullptr, cl.isEmpty() ? err : cl);
        if (!cl.isEmpty()) cv->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

        /* Description */
        Section ds = detail_section(pv, "help-about", "Description");
        detail_row(ds, nullptr, t->long_desc[0] ? S(t->long_desc) : QStringLiteral("None"));
        pv->addStretch(1);
        details->setWidget(page);
    }

    /* ── Window ── */

    QWidget *build_empty() {
        QWidget *w = new QWidget;
        QVBoxLayout *outer = new QVBoxLayout(w);
        outer->addStretch(1);
        QWidget *inner = new QWidget;
        inner->setFixedWidth(420);
        QVBoxLayout *box = new QVBoxLayout(inner);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(12);
        QLabel *icon = icon_label("computer-symbolic,computer", 64);
        dim(icon);
        box->addWidget(icon, 0, Qt::AlignHCenter);
        QLabel *l = bold_label(QStringLiteral("No machine selected"));
        QFont f = l->font();
        f.setPointSizeF(f.pointSizeF() * 1.2);
        l->setFont(f);
        box->addWidget(l, 0, Qt::AlignHCenter);
        QLabel *t = wrap_label(QStringLiteral("Create a machine, give it its ROMs and media, "
                                              "and start it whenever you like."));
        dim(t);
        t->setAlignment(Qt::AlignCenter);
        box->addWidget(t);
        QPushButton *b = new QPushButton(QStringLiteral("New Machine…"));
        QObject::connect(b, &QPushButton::clicked, [this]() { new_machine(); });
        box->addWidget(b, 0, Qt::AlignHCenter);
        outer->addWidget(inner, 0, Qt::AlignHCenter);
        outer->addStretch(1);
        return w;
    }

    void about() {
        QMessageBox b(window);
        b.setWindowTitle(QStringLiteral("About GEMU"));
        b.setIconPixmap(theme_icon("applications-games").pixmap(64, 64));
        b.setTextFormat(Qt::RichText);
        b.setText(QStringLiteral("<h2>GEMU</h2><p>%1</p><p>Generic EMUlator</p>").arg(esc(S(GEMU_VERSION_STR))));
        b.setStandardButtons(QMessageBox::Close);
        b.exec();
    }

    void build_window() {
        window = new MainWindow;
        window->setWindowTitle(QStringLiteral("GEMU Machine Manager"));
        window->resize(960, 640);
        window->setWindowIcon(theme_icon("applications-games"));

        /* menu bar */
        QMenu *file = window->menuBar()->addMenu(QStringLiteral("&File"));
        QMenu *machine = window->menuBar()->addMenu(QStringLiteral("&Machine"));
        QMenu *help = window->menuBar()->addMenu(QStringLiteral("&Help"));
        QAction *a = file->addAction(QStringLiteral("&New Machine…"), [this]() { new_machine(); });
        a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_N));
        file->addSeparator();
        a = file->addAction(QStringLiteral("&Quit"), [this]() { window->close(); });
        a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
        mi_settings = machine->addAction(QStringLiteral("&Settings…"), [this]() { open_settings(); });
        mi_settings->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
        mi_start = machine->addAction(QStringLiteral("S&tart"), [this]() { start(); });
        machine->addSeparator();
        mi_delete = machine->addAction(QStringLiteral("&Delete…"), [this]() { delete_machine(); });
        help->addAction(QStringLiteral("&About GEMU"), [this]() { about(); });

        /* toolbar */
        QToolBar *tb = window->addToolBar(QStringLiteral("Machine"));
        tb->setMovable(false);
        tb->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        tb->setIconSize(QSize(32, 32));
        a = tb->addAction(theme_icon("list-add"), QStringLiteral("New"), [this]() { new_machine(); });
        a->setToolTip(QStringLiteral("Create a machine (Ctrl+N)"));
        tb_settings = tb->addAction(theme_icon("preferences-system"), QStringLiteral("Settings"), [this]() { open_settings(); });
        tb_settings->setToolTip(QStringLiteral("Change this machine (Ctrl+S)"));
        tb->addSeparator();
        tb_delete = tb->addAction(theme_icon("user-trash"), QStringLiteral("Delete"), [this]() { delete_machine(); });
        tb_delete->setToolTip(QStringLiteral("Delete this machine"));
        tb_start = tb->addAction(theme_icon("media-playback-start"), QStringLiteral("Start"), [this]() { start(); });
        tb_start->setToolTip(QStringLiteral("Start this machine"));

        /* machine list | details */
        QSplitter *paned = new QSplitter(Qt::Horizontal);
        paned->setChildrenCollapsible(false);
        list = new QListWidget;
        list->setMinimumWidth(260);
        list->setSelectionMode(QAbstractItemView::SingleSelection);
        QObject::connect(list, &QListWidget::currentItemChanged, [this]() { on_row_selected(); });
        QObject::connect(list, &QListWidget::itemDoubleClicked, [this]() { start(); });
        QShortcut *enter = new QShortcut(QKeySequence(Qt::Key_Return), list);
        enter->setContext(Qt::WidgetShortcut);
        QObject::connect(enter, &QShortcut::activated, [this]() { start(); });
        paned->addWidget(list);
        stack = new QStackedWidget;
        stack->addWidget(build_empty());
        details = new QScrollArea;
        details->setWidgetResizable(true);
        details->setFrameShape(QFrame::NoFrame);
        details->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        stack->addWidget(details);
        paned->addWidget(stack);
        paned->setStretchFactor(0, 0);
        paned->setStretchFactor(1, 1);
        paned->setSizes({ 340, 620 });
        window->setCentralWidget(paned);

        /* Closing waits for the machines still running: their stderr comes
         * through this process, and closing that pipe under them would kill
         * them with SIGPIPE. */
        window->on_close = [this](QCloseEvent *e) {
            e->accept();
            closing = true;
            if (!running && loop) loop->quit();
        };
    }
};

void Preview::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    Vm *vm = mg->sel;
    double W = width(), H = height();
    double fw = std::min(W - 8, 240.0), fh = fw * 0.62, x = (W - fw) / 2, y = (H - fh) / 2;
    QPainterPath bezel;
    bezel.addRoundedRect(QRectF(x, y, fw, fh), 6, 6);
    p.fillPath(bezel, QColor::fromRgbF(0.88f, 0.88f, 0.88f));
    p.setPen(QPen(QColor::fromRgbF(0, 0, 0, 0.35f), 1));
    p.drawPath(bezel);
    QRectF scr(x + 9, y + 9, fw - 18, fh - 18);
    QLinearGradient g(scr.topLeft(), scr.bottomRight());
    g.setColorAt(0, QColor::fromRgbF(0.16f, 0.16f, 0.18f));
    g.setColorAt(0.45, QColor::fromRgbF(0.02f, 0.02f, 0.03f));
    g.setColorAt(1, QColor::fromRgbF(0, 0, 0));
    p.fillRect(scr, g);
    if (!vm) return;

    if (vm->running && !vm->shot.isNull()) {        /* its screen, fitted in ours */
        p.fillRect(scr, Qt::black);
        double iw = vm->shot.width(), ih = vm->shot.height();
        double k = std::min(scr.width() / iw, scr.height() / ih);
        QRectF dst(scr.x() + (scr.width() - iw * k) / 2, scr.y() + (scr.height() - ih * k) / 2, iw * k, ih * k);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(dst, vm->shot);
        return;
    }

    QFont f = font();
    f.setPointSizeF(13);
    f.setBold(true);
    QFont small = font();
    small.setPointSizeF(13 * 0.83);
    QRectF tr = scr.adjusted(8, 0, -8, 0);
    QRectF nb = QFontMetricsF(f).boundingRect(tr, Qt::AlignHCenter | Qt::TextWordWrap, vm->name);
    double rh = vm->running ? QFontMetricsF(small).height() : 0;
    double top = scr.y() + (scr.height() - nb.height() - rh) / 2;
    p.setFont(f);
    p.setPen(Qt::white);
    p.drawText(QRectF(tr.x(), top, tr.width(), nb.height()), Qt::AlignHCenter | Qt::TextWordWrap, vm->name);
    if (vm->running) {
        p.setFont(small);
        p.setPen(QColor(0x7f, 0xd6, 0x7f));
        p.drawText(QRectF(tr.x(), top + nb.height(), tr.width(), rh), Qt::AlignHCenter, QStringLiteral("Running"));
    }
}

/* ── Signals ─────────────────────────────────────────────────────────────── *
 * main() installed the monitor's SIGINT/SIGTERM handlers, which only set a
 * flag this loop never looks at: close the window instead.  The machines
 * get Ctrl+C themselves (same process group); the loop then waits for them.
 * SIGCHLD says one of them exited.  The handler only writes to a pipe. */

static int sig_pipe[2] = { -1, -1 };

static void on_signal(int sig) {
    int saved = errno;
    unsigned char c = (unsigned char)sig;
    ssize_t r = write(sig_pipe[1], &c, 1);
    (void)r;
    errno = saved;
}

static bool have_graphical_session(void) {
    const char *x = getenv("DISPLAY"), *w = getenv("WAYLAND_DISPLAY"), *q = getenv("QT_QPA_PLATFORM");
    return (x && x[0]) || (w && w[0]) || (q && q[0]);
}

extern "C" bool gemu_machine_manager_qt6_run(const char *prog) {
    if (!have_graphical_session()) return false;
    QApplication *own = nullptr;
    if (!QApplication::instance()) {
        static int argc = 1;
        static char arg0[] = "gemu";
        static char *argv[] = { arg0, nullptr };
        QApplication::setApplicationName(QStringLiteral("GEMU"));
        QApplication::setDesktopFileName(QStringLiteral("gemu"));
        own = new QApplication(argc, argv);
        /* Qt switched LC_NUMERIC to the user's locale, and with it how
         * every number the machine settings hold is parsed */
        setlocale(LC_NUMERIC, "C");
    }
    QApplication::setQuitOnLastWindowClosed(false);
    pick_icon_theme();

    Manager mg;
    mg.prog = S(prog);
    mg.load_vms();
    mg.build_window();

    struct sigaction old_int, old_term, old_chld;
    QSocketNotifier *sig_n = nullptr;
    QEventLoop loop;
    mg.loop = &loop;
    if (pipe2(sig_pipe, O_CLOEXEC | O_NONBLOCK) == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
        sigaction(SIGINT, &sa, &old_int);
        sigaction(SIGTERM, &sa, &old_term);
        sigaction(SIGCHLD, &sa, &old_chld);
        sig_n = new QSocketNotifier(sig_pipe[0], QSocketNotifier::Read);
        QObject::connect(sig_n, &QSocketNotifier::activated, [&mg]() {
            unsigned char c;
            bool quit = false, chld = false;
            while (read(sig_pipe[0], &c, 1) == 1) {
                if (c == SIGCHLD) chld = true;
                else quit = true;
            }
            if (chld) mg.reap();
            if (quit && !mg.closing) {
                /* any dialog first (Settings drops its changes), then the window */
                for (int i = 0; i < 16; i++) {
                    QWidget *w = QApplication::activeModalWidget();
                    if (!w) break;
                    if (QDialog *d = qobject_cast<QDialog *>(w)) d->reject();
                    else w->close();
                }
                QTimer::singleShot(0, mg.window, [&mg]() { if (!mg.closing) mg.window->close(); });
            }
        });
    }

    QTimer reaper;                                  /* no signal pipe: look for exits instead */
    if (!sig_n) {
        QObject::connect(&reaper, &QTimer::timeout, [&mg]() { mg.reap(); });
        reaper.start(250);
    }

    mg.fill_list();
    mg.window->show();
    mg.show_details();
    mg.update_buttons();

    /* back on the machine used last, or the first one */
    QString last;
    Vm *pick = nullptr;
    if (ini_get("selected", &last))
        for (Vm *vm : mg.vms)
            if (vm->id == last) pick = vm;
    if (!pick && !mg.vms.empty()) pick = mg.vms[0];
    if (pick) mg.select_vm(pick);

    if (!mg.closing || mg.running) loop.exec();
    mg.loop = nullptr;

    if (sig_n) {
        delete sig_n;
        sigaction(SIGINT, &old_int, nullptr);
        sigaction(SIGTERM, &old_term, nullptr);
        sigaction(SIGCHLD, &old_chld, nullptr);
        close(sig_pipe[0]);
        close(sig_pipe[1]);
        sig_pipe[0] = sig_pipe[1] = -1;
    }
    delete mg.window;
    for (Vm *vm : mg.vms) delete vm;
    delete own;
    return true;
}
#endif
