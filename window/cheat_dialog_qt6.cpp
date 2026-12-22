/*
 * Debug > Game Genie for the Qt 6 window (see cheat_dialog.h): the codes in
 * a list with an On checkbox column, and Name / Code / Address / Value /
 * Compare fields that encode and decode as you type, with Add / Update /
 * Delete - cheat_dialog_gtk.c's window, in Qt Widgets.
 */
#ifdef GEMU_QT6
extern "C" {
#include "cheat_dialog.h"
}
#include <QCloseEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

namespace {

enum { COL_ON, COL_CODE, COL_NAME, COL_PATCH, N_COLS };
enum { F_NAME, F_CODE, F_ADDR, F_VAL, F_CMP, N_FIELDS };

class CheatWindow : public QWidget {
public:
    explicit CheatWindow(NesCheats *c);
    void reload();
    unsigned seen_version = 0;
    NesCheats *cheats;
    QLineEdit *field[N_FIELDS];

protected:
    void closeEvent(QCloseEvent *e) override { e->ignore(); hide(); }   /* kept for next time */

private:
    QTreeWidget *view;
    QLabel      *status;
    bool         syncing = false;   /* filling fields ourselves: don't re-encode */
    bool         filling = false;   /* reload() setting the checkboxes */

    int  selected() const;
    void set_status(const char *msg) { status->setText(QString::fromUtf8(msg)); }
    void set_field(int f, const char *text);
    void clear_fields() { for (int f = 0; f < N_FIELDS; f++) set_field(f, ""); }
    QByteArray text(int f) const { return field[f]->text().toUtf8(); }
    void code_changed();
    void patch_changed();
    void picked();
    bool code_to_use();
    void add();
    void update_code();
    void remove();
};

int CheatWindow::selected() const {
    QTreeWidgetItem *it = view->currentItem();
    return it && it->isSelected() ? view->indexOfTopLevelItem(it) : -1;
}

void CheatWindow::reload() {
    filling = true;
    int keep = selected();
    view->clear();
    for (int i = 0; i < cheats->n; i++) {
        char patch[48];
        nes_gg_describe(cheats->list[i].code, patch, sizeof patch);
        QTreeWidgetItem *it = new QTreeWidgetItem(view, { QString(), QString::fromUtf8(cheats->list[i].code),
                                                          QString::fromUtf8(cheats->list[i].name),
                                                          QString::fromUtf8(patch) });
        it->setCheckState(COL_ON, cheats->list[i].enabled ? Qt::Checked : Qt::Unchecked);
    }
    if (keep >= 0 && keep < cheats->n) view->setCurrentItem(view->topLevelItem(keep));
    seen_version = cheats->version;
    filling = false;
}

void CheatWindow::set_field(int f, const char *t) {
    syncing = true;
    field[f]->setText(QString::fromUtf8(t));
    syncing = false;
}

void CheatWindow::code_changed() {
    if (syncing) return;
    char a[5], v[3], k[3];
    if (!nes_gg_split(text(F_CODE).constData(), a, v, k)) return;
    set_field(F_ADDR, a);
    set_field(F_VAL, v);
    set_field(F_CMP, k);
}

void CheatWindow::patch_changed() {
    if (syncing) return;
    char code[9];
    const char *err;
    if (nes_gg_join(text(F_ADDR).constData(), text(F_VAL).constData(), text(F_CMP).constData(), code, &err))
        set_field(F_CODE, code);
    else if (err)
        set_status(err);
}

void CheatWindow::picked() {
    if (filling) return;
    int i = selected();
    if (i < 0 || i >= cheats->n) return;
    set_field(F_NAME, cheats->list[i].name);
    field[F_CODE]->setText(QString::fromUtf8(cheats->list[i].code));   /* decodes */
}

/* The code to add/update: the Code field, or a code typed into Name */
bool CheatWindow::code_to_use() {
    if (!field[F_CODE]->text().isEmpty()) return true;
    char code[9];
    if (nes_gg_normalize(text(F_NAME).constData(), code)) {
        set_field(F_NAME, "");
        field[F_CODE]->setText(QString::fromLatin1(code));   /* decodes */
        return true;
    }
    set_status("Type a Game Genie code in the Code field");
    field[F_CODE]->setFocus();
    return false;
}

void CheatWindow::add() {
    char err[160];
    if (!code_to_use()) return;
    if (nes_cheats_add(cheats, text(F_CODE).constData(), text(F_NAME).constData(), true, err, sizeof(err))) {
        view->clearSelection();
        view->setCurrentItem(nullptr);
        reload();
        clear_fields();
        set_status("Added and turned on");
        field[F_CODE]->setFocus();
    } else {
        set_status(err);
    }
}

void CheatWindow::update_code() {
    char err[160];
    if (!code_to_use()) return;
    if (nes_cheats_update(cheats, selected(), text(F_CODE).constData(), text(F_NAME).constData(),
                          err, sizeof(err))) {
        reload();
        set_status("Updated");
    } else {
        set_status(err);
    }
}

void CheatWindow::remove() {
    int i = selected();
    if (i < 0) { set_status("Pick a code to delete"); return; }
    nes_cheats_remove(cheats, i);
    reload();
    clear_fields();
    set_status("Deleted");
}

CheatWindow::CheatWindow(NesCheats *c) : cheats(c) {
    setWindowTitle(QStringLiteral("GEMU - Game Genie"));
    resize(560, 420);
    QVBoxLayout *box = new QVBoxLayout(this);

    /* the codes */
    view = new QTreeWidget;
    view->setColumnCount(N_COLS);
    view->setHeaderLabels({ QStringLiteral("On"), QStringLiteral("Code"), QStringLiteral("Name"),
                            QStringLiteral("Patch") });
    view->setRootIsDecorated(false);
    view->setAllColumnsShowFocus(true);
    view->header()->setStretchLastSection(false);
    view->header()->setSectionResizeMode(COL_NAME, QHeaderView::Stretch);
    view->header()->setSectionResizeMode(COL_ON, QHeaderView::ResizeToContents);
    view->header()->setSectionResizeMode(COL_CODE, QHeaderView::ResizeToContents);
    view->header()->setSectionResizeMode(COL_PATCH, QHeaderView::ResizeToContents);
    box->addWidget(view, 1);
    connect(view, &QTreeWidget::itemSelectionChanged, this, [this]() { picked(); });
    connect(view, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *it, int col) {
        if (filling || col != COL_ON) return;
        int i = view->indexOfTopLevelItem(it);
        if (i >= 0 && i < cheats->n) nes_cheats_set_enabled(cheats, i, it->checkState(COL_ON) == Qt::Checked);
        reload();
    });

    /* fields */
    QGridLayout *grid = new QGridLayout;
    static const char *labels[] = { "Name:", "Code:", "Address:", "Value:", "Compare:" };
    static const int max_len[] = { 60, 8, 4, 2, 2 };
    static const int chars[] = { 40, 9, 5, 3, 3 };
    for (int f = 0; f < N_FIELDS; f++) {
        QLineEdit *e = new QLineEdit;
        e->setMaxLength(max_len[f]);
        if (f != F_NAME) e->setMinimumWidth(e->fontMetrics().horizontalAdvance(QLatin1Char('M')) * chars[f]);
        field[f] = e;
        /* Enter: Update the picked code, or Add a new one */
        connect(e, &QLineEdit::returnPressed, this, [this]() {
            if (selected() >= 0) update_code();
            else add();
        });
        QLabel *l = new QLabel(QString::fromLatin1(labels[f]));
        l->setBuddy(e);
        if (f == F_NAME) {
            grid->addWidget(l, 0, 0);
            grid->addWidget(e, 0, 1, 1, 7);
        } else {
            grid->addWidget(l, 1, (f - F_CODE) * 2);
            grid->addWidget(e, 1, (f - F_CODE) * 2 + 1);
        }
    }
    connect(field[F_CODE], &QLineEdit::textChanged, this, [this]() { code_changed(); });
    for (int f = F_ADDR; f < N_FIELDS; f++)
        connect(field[f], &QLineEdit::textChanged, this, [this]() { patch_changed(); });
    box->addLayout(grid);

    /* buttons */
    QHBoxLayout *row = new QHBoxLayout;
    QPushButton *b_add = new QPushButton(QStringLiteral("&Add"));
    QPushButton *b_update = new QPushButton(QStringLiteral("&Update"));
    QPushButton *b_delete = new QPushButton(QStringLiteral("&Delete"));
    QPushButton *b_close = new QPushButton(QStringLiteral("&Close"));
    connect(b_add, &QPushButton::clicked, this, [this]() { add(); });
    connect(b_update, &QPushButton::clicked, this, [this]() { update_code(); });
    connect(b_delete, &QPushButton::clicked, this, [this]() { remove(); });
    connect(b_close, &QPushButton::clicked, this, &QWidget::hide);
    row->addWidget(b_add);
    row->addWidget(b_update);
    row->addWidget(b_delete);
    row->addStretch(1);
    row->addWidget(b_close);
    box->addLayout(row);

    status = new QLabel;
    box->addWidget(status);
}

struct QtCheatDialog {
    CheatDialog  base;          /* first: the CheatDialog * is this */
    CheatWindow *w;
};

CheatWindow *win(const CheatDialog *base) { return ((const QtCheatDialog *)base)->w; }

void qt_show(CheatDialog *base) {
    CheatWindow *w = win(base);
    w->reload();
    w->show();
    w->raise();
    w->activateWindow();
    w->field[F_CODE]->setFocus();
}

void qt_hide(CheatDialog *base) { win(base)->hide(); }

bool qt_visible(const CheatDialog *base) { return win(base)->isVisible(); }

void qt_refresh(CheatDialog *base) {
    CheatWindow *w = win(base);
    if (w->isVisible() && w->seen_version != w->cheats->version) w->reload();   /* monitor edits */
}

void qt_destroy(CheatDialog *base) {
    if (!base) return;
    delete win(base);
    delete (QtCheatDialog *)base;
}

} // namespace

extern "C" CheatDialog *cheat_dialog_qt6_create(NesCheats *cheats) {
    QtCheatDialog *d = new QtCheatDialog;
    d->base = CheatDialog{ qt_show, qt_hide, qt_visible, qt_refresh, qt_destroy };
    d->w = new CheatWindow(cheats);
    return &d->base;
}
#endif /* GEMU_QT6 */
