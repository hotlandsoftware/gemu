/*
 * input_dialog_qt6.cpp - Input > (device) for the Qt 6 window: the keys and
 * game controller inputs of one input device's buttons, as
 * input_dialog_gtk.c has them - a list of the buttons with both; Set
 * (Enter, or a double-click) and then the key or controller button to use,
 * Clear, Default.  Every change goes to gemu.ini at once
 * (gemu_input_set_key(), gemu_input_set_controller()).
 *
 * Modal (exec()): the machine waits while it's open.  The key being set is
 * taken before the dialog's own keys (Enter, Esc, Tab) do anything - any
 * key can be bound, so the Set key button turns into Cancel meanwhile.
 */
#ifdef GEMU_QT6
#include "qt6_ui.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <stdio.h>
#include <string.h>

#define HINT "Pick a button and press Enter (or double-click it), then the key or controller button to use."
#define PAD_POLL_MS 30

namespace {

/* "Controller a" is "a" in the Controller column */
QString pad_label(const char *binding) {
    if (!binding[0]) return QStringLiteral("(none)");
    return QString::fromUtf8(strncmp(binding, "Controller ", 11) == 0 ? binding + 11 : binding);
}

class InputDialog : public QDialog {
public:
    InputDialog(QWidget *parent, const GemuInputSet *set_, int page);
    ~InputDialog() override { gemu_gamepad_close(pad); }

protected:
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    const GemuInputSet *set;
    int          first = 0, count = 0;
    QTreeWidget *view;
    QLabel      *status;
    QPushButton *b_set, *b_clear, *b_default;
    int          capturing = -1;       /* the row whose key comes next, or -1 */
    GemuGamepad *pad;                  /* read while capturing; NULL: none to read */
    QTimer       pad_timer;

    int  selected() const;
    void reload();
    void end_capture(const QString &msg);
    void start_capture();
    void bind(int row, const char *key);
    void bind_pad(int row, const char *name);
    void pad_tick();
};

InputDialog::InputDialog(QWidget *parent, const GemuInputSet *set_, int page)
    : QDialog(parent), set(set_), pad(gemu_gamepad_open()) {
    gemu_input_page_range(set, page, &first, &count);
    char label[96], what[128], title[200];
    gemu_input_page_label(set, page, label, sizeof(label));
    snprintf(what, sizeof(what), "Input: %s", label);
    gemu_window_title(title, sizeof(title), what, false);
    setWindowTitle(QString::fromUtf8(title));
    setModal(true);
    resize(480, 400);

    view = new QTreeWidget;
    view->setColumnCount(3);
    view->setHeaderLabels({ QStringLiteral("Button"), QStringLiteral("Key"), QStringLiteral("Controller") });
    view->setRootIsDecorated(false);
    view->setUniformRowHeights(true);
    view->setAllColumnsShowFocus(true);
    view->header()->setStretchLastSection(true);
    view->setColumnWidth(0, 150);
    view->setColumnWidth(1, 120);
    for (int i = 0; i < count; i++)
        new QTreeWidgetItem(view, { QString::fromUtf8(gemu_input_action_label(set->actions[first + i].name)),
                                    QString(), QString() });
    reload();

    status = new QLabel(QStringLiteral(HINT));
    if (!count) status->setText(QStringLiteral("This device has no keys to set here."));
    status->setWordWrap(true);

    QDialogButtonBox *buttons = new QDialogButtonBox;
    b_set     = buttons->addButton(QStringLiteral("&Set key..."), QDialogButtonBox::ActionRole);
    b_clear   = buttons->addButton(QStringLiteral("C&lear"), QDialogButtonBox::ActionRole);
    b_default = buttons->addButton(QStringLiteral("&Default"), QDialogButtonBox::ActionRole);
    QPushButton *b_close = buttons->addButton(QDialogButtonBox::Close);
    for (QPushButton *b : { b_set, b_clear, b_default, b_close }) {
        b->setAutoDefault(false);       /* Enter picks the row, not a button */
        b->setDefault(false);
    }

    QVBoxLayout *box = new QVBoxLayout(this);
    box->addWidget(view, 1);
    box->addWidget(status);
    box->addWidget(buttons);

    connect(b_close, &QPushButton::clicked, this, &QDialog::reject);
    connect(b_set, &QPushButton::clicked, this, [this]() {
        if (capturing >= 0) end_capture(QStringLiteral(HINT));
        else start_capture();
    });
    connect(b_clear, &QPushButton::clicked, this, [this]() {   /* the key and the controller input */
        int row = selected();
        if (row < 0) return;
        gemu_input_set_controller(set, first + row, "");
        bind(row, "");
    });
    connect(b_default, &QPushButton::clicked, this, [this]() {
        int row = selected();
        if (row < 0) return;
        const GemuActionDef *def = &set->actions[first + row];
        const char *p = gemu_input_default_controller(def);
        gemu_input_set_controller(set, first + row, p ? p : "");
        bind(row, def->default_key ? def->default_key : "");
    });
    connect(view, &QTreeWidget::itemActivated, this, [this]() {
        if (capturing < 0) start_capture();
    });
    connect(view, &QTreeWidget::currentItemChanged, this, [this]() {
        if (capturing >= 0 && selected() != capturing)
            end_capture(QStringLiteral(HINT));     /* another button picked */
    });
    pad_timer.setInterval(PAD_POLL_MS);
    connect(&pad_timer, &QTimer::timeout, this, [this]() { pad_tick(); });

    /* the key being set, before the focused widget sees it */
    for (QWidget *w : std::initializer_list<QWidget *>{ this, view, b_set, b_clear, b_default, b_close })
        w->installEventFilter(this);

    if (count) {
        view->setCurrentItem(view->topLevelItem(0));
        view->setFocus();
    } else {
        b_set->setEnabled(false);
        b_clear->setEnabled(false);
        b_default->setEnabled(false);
        b_close->setFocus();
    }
}

int InputDialog::selected() const {
    QTreeWidgetItem *it = view->currentItem();
    return it ? view->indexOfTopLevelItem(it) : -1;
}

void InputDialog::reload() {
    for (int r = 0; r < count; r++) {
        char key[64], p[64];
        gemu_input_key(set, first + r, key, sizeof(key));
        gemu_input_controller(set, first + r, p, sizeof(p));
        QTreeWidgetItem *it = view->topLevelItem(r);
        it->setText(1, key[0] ? QString::fromUtf8(key) : QStringLiteral("(none)"));
        it->setText(2, pad_label(p));
    }
}

void InputDialog::end_capture(const QString &msg) {
    pad_timer.stop();
    capturing = -1;
    b_set->setText(QStringLiteral("&Set key..."));
    status->setText(msg);
}

void InputDialog::start_capture() {
    int row = selected();
    if (row < 0) { status->setText(QStringLiteral("Pick a button first.")); return; }
    capturing = row;
    b_set->setText(QStringLiteral("Cancel"));
    if (pad) {
        char ignored[64];
        gemu_gamepad_update(pad);
        gemu_gamepad_pressed(pad, ignored, sizeof(ignored));   /* what's held now doesn't count */
        pad_timer.start();
    }
    char msg[160];
    snprintf(msg, sizeof(msg), pad ? "Press the key or controller button for %s..."
                                   : "Press the key for %s...",
             gemu_input_action_label(set->actions[first + row].name));
    status->setText(QString::fromUtf8(msg));
    view->setFocus();
}

void InputDialog::bind(int row, const char *key) {
    const GemuActionDef *def = &set->actions[first + row];
    char msg[160];
    if (gemu_input_set_key(set, first + row, key))
        snprintf(msg, sizeof(msg), "%s: %s", gemu_input_action_label(def->name), key[0] ? key : "(none)");
    else
        snprintf(msg, sizeof(msg), "gemu.ini could not be written.");
    reload();
    end_capture(QString::fromUtf8(msg));
}

void InputDialog::bind_pad(int row, const char *name) {
    const GemuActionDef *def = &set->actions[first + row];
    char msg[160];
    if (gemu_input_set_controller(set, first + row, name))
        snprintf(msg, sizeof(msg), "%s: %s", gemu_input_action_label(def->name), name);
    else
        snprintf(msg, sizeof(msg), "gemu.ini could not be written.");
    reload();
    end_capture(QString::fromUtf8(msg));
}

void InputDialog::pad_tick() {
    char name[64];
    gemu_gamepad_update(pad);
    if (capturing >= 0 && gemu_gamepad_pressed(pad, name, sizeof(name)))
        bind_pad(capturing, name);
}

/* Ahead of the widgets' own handling (Tab's focus change, Enter, Esc):
 * the key being set */
bool InputDialog::eventFilter(QObject *o, QEvent *e) {
    /* where the key arrives first - not again as it is passed up (the view
     * passes up the Enter that started the capture) */
    QWidget *w = qobject_cast<QWidget *>(o);
    bool first = w && (w->hasFocus() || (w == this && !focusWidget()));
    if (capturing >= 0 && first &&
        (e->type() == QEvent::ShortcutOverride || e->type() == QEvent::KeyPress)) {
        QKeyEvent *k = static_cast<QKeyEvent *>(e);
        e->accept();
        if (e->type() == QEvent::ShortcutOverride) return true;
        if (k->isAutoRepeat()) return true;     /* the Enter that picked the button, still held */
        QString name = gemu_qt6_key_name(k);
        if (!name.isEmpty()) bind(capturing, name.toUtf8().constData());
        return true;
    }
    return QDialog::eventFilter(o, e);
}

} // namespace

bool gemu_input_dialog_qt6(QWidget *parent, const GemuInputSet *set, int page) {
    InputDialog dlg(parent, set, page);
    dlg.exec();
    return true;
}
#endif /* GEMU_QT6 */
