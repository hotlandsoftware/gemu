/*
 * qt6_menu.cpp - the Qt 6 front end for the window menu model (gemu/menu.h):
 * the menus the SDL backend draws itself and gtk_menu.c makes GTK's, as a
 * QMenuBar (qt6_ui.h).
 *
 * Each drop-down is filled from a fresh model as it opens (aboutToShow,
 * before it's sized - so unlike GTK's, it needs no refilling ahead of time).
 * A label too long for the room right of the drop-down loses its middle to
 * "..." (gemu_menu_ellipsize), as in the SDL and GTK menus.
 */
#ifdef GEMU_QT6
#include "qt6_ui.h"
#include <QActionGroup>
#include <QFontMetrics>
#include <QMenu>
#include <stdio.h>

#define ITEM_CHROME 56      /* a menu item's padding and check column */
#define ARROW_W     40      /* and a submenu arrow's, if any item has one */

QString gemu_qt6_plain(const char *label) {
    return QString::fromUtf8(label).replace('&', QStringLiteral("&&"));
}

static bool has_submenus(const GemuMenu *m) {
    for (int i = 0; i < m->n; i++)
        if (m->items[i].type == GEMU_MENU_SUBMENU) return true;
    return false;
}

struct Fit { const QFontMetrics *fm; int room; };

static bool label_fits(const char *s, void *ud) {
    const Fit *f = (const Fit *)ud;
    return f->fm->horizontalAdvance(QString::fromUtf8(s)) <= f->room;
}

/* How wide a drop-down of m wants to be */
static int menu_px(const QFontMetrics &fm, const GemuMenu *m) {
    int widest = 0;
    for (int i = 0; i < m->n; i++) {
        QString text = QString::fromUtf8(m->items[i].label);
        if (m->items[i].shortcut[0]) text += QStringLiteral("    ") + QString::fromUtf8(m->items[i].shortcut);
        int w = fm.horizontalAdvance(text);
        if (w > widest) widest = w;
    }
    return widest + ITEM_CHROME + (has_submenus(m) ? ARROW_W : 0);
}

/* The room for m's labels: the window right of `left` (the drop-down's
 * left edge), less the widest submenu it opens; at least 28 characters. */
static int label_room(const QFontMetrics &fm, const GemuMenu *m, int win_w, int left) {
    if (win_w <= 1) return 0;                       /* not shown yet: no limit */
    if (left > 0 && left < win_w) win_w -= left;
    int child = 0;
    for (int i = 0; i < m->n; i++)
        if (m->items[i].type == GEMU_MENU_SUBMENU && m->items[i].submenu) {
            int w = menu_px(fm, m->items[i].submenu);
            if (w > child) child = w;
        }
    int room = win_w - child - ITEM_CHROME - (has_submenus(m) ? ARROW_W : 0);
    int least = fm.horizontalAdvance(QStringLiteral("nnnnnnnnnnnnnnnnnnnnnnnnnnnn"));
    return room > least ? room : least;
}

static void populate(QMenu *menu, const GemuMenu *m, int win_w, int left) {
    QFontMetrics fm(menu->font());
    Fit fit = { &fm, label_room(fm, m, win_w, left) };
    QActionGroup *radios = nullptr;            /* the run of radio items being added */
    for (int i = 0; i < m->n; i++) {
        const GemuMenuItem *it = &m->items[i];
        if (it->type != GEMU_MENU_RADIO) radios = nullptr;
        if (it->type == GEMU_MENU_SEPARATOR) {
            menu->addSeparator();
            continue;
        }
        char shown[sizeof(it->label)];
        if (fit.room > 0) gemu_menu_ellipsize(it->label, shown, sizeof(shown), label_fits, &fit);
        else snprintf(shown, sizeof(shown), "%s", it->label);
        QString text = gemu_qt6_plain(shown);
        if (it->shortcut[0])            /* shown right-aligned; the window takes the keys */
            text += QLatin1Char('\t') + QString::fromUtf8(it->shortcut);

        if (it->type == GEMU_MENU_SUBMENU) {
            QMenu *sub = menu->addMenu(text);
            if (it->submenu) populate(sub, it->submenu, win_w, left);
            sub->setEnabled(gemu_menu_item_enabled(it));
            continue;
        }
        QAction *a = menu->addAction(text);
        if (it->type == GEMU_MENU_CHECK || it->type == GEMU_MENU_RADIO) {
            a->setCheckable(true);
            a->setChecked(gemu_menu_item_checked(it));
            if (it->type == GEMU_MENU_RADIO) {      /* drawn as radio buttons */
                if (!radios) {          /* (exclusive: Qt draws its items as radio buttons) */
                    radios = new QActionGroup(menu);
                    radios->setExclusionPolicy(QActionGroup::ExclusionPolicy::Exclusive);
                }
                radios->addAction(a);
            }
        }
        a->setEnabled(gemu_menu_item_enabled(it));
        if (it->activate) {
            /* copied out: the model is freed once the menu is filled */
            void (*activate)(void *, int) = it->activate;
            void *ud = it->ud;
            int arg = it->arg;
            QObject::connect(a, &QAction::triggered, menu, [activate, ud, arg]() { activate(ud, arg); });
        }
    }
}

GemuQtMenuBar::GemuQtMenuBar(GemuMenu *(*build_fn)(void *ud), void *ud_, QWidget *parent)
    : QMenuBar(parent), build(build_fn), ud(ud_) {
    setNativeMenuBar(false);        /* in the window, as GTK's (not a global menu) */
    refresh();
}

/* Top-level menu `index` of a fresh model, into menu */
void GemuQtMenuBar::fill(QMenu *menu, int index) {
    GemuMenu *model = build(ud);
    if (!model) return;
    menu->clear();
    if (index < model->n && model->items[index].submenu) {
        QWidget *win = window();
        int left = menu->menuAction() ? actionGeometry(menu->menuAction()).left() : 0;
        populate(menu, model->items[index].submenu, win ? win->width() : 0, left);
    }
    gemu_menu_free(model);
}

void GemuQtMenuBar::refresh() {
    if (activeAction() && activeAction()->menu() && activeAction()->menu()->isVisible()) return;
    GemuMenu *model = build(ud);
    if (!model) return;
    QString now;
    for (int i = 0; i < model->n; i++) now += QString::fromUtf8(model->items[i].label) + '\n';
    if (now != titles) {
        clear();
        for (int i = 0; i < model->n; i++) {
            if (model->items[i].type != GEMU_MENU_SUBMENU) continue;
            QMenu *menu = addMenu(gemu_qt6_plain(model->items[i].label));
            QObject::connect(menu, &QMenu::aboutToShow, this, [this, menu, i]() { fill(menu, i); });
        }
        titles = now;
        /* every title shown, as in GTK's bar: the window is at least as wide */
        if (QWidget *win = window()) win->setMinimumWidth(sizeHint().width());
    }
    gemu_menu_free(model);
}
#endif /* GEMU_QT6 */
