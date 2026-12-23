/*
 * gemu_display_qt6.cpp - -display qt6: GTK's window (gemu_display_gtk.c)
 * in Qt 6 Widgets, for desktops built on Qt (KDE Plasma).  The same window
 * menus (qt6_menu.cpp), picture (video_qt6.cpp), dialogs - About, Open, a
 * list to pick from, the Input bindings (input_dialog_qt6.cpp) - and the
 * same keys: Esc goes to the guest, Ctrl+Alt+1..9 switch monitors, a
 * monitor can have a window of its own.
 *
 * There is no Qt main loop: the machine runs its own and calls poll() once
 * a frame, which runs Qt's waiting events.  A dialog is modal (exec()): the
 * machine waits while it's open, as with GTK's.
 */
#ifdef GEMU_QT6
#include "qt6_ui.h"
extern "C" {
#include "gemu/module.h"
#include "gemu/cores.h"
#include <SDL2/SDL.h>
}
#include <QApplication>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <clocale>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QT_MAX_BINDINGS GEMU_DISPLAY_MAX_ACTIONS

/* ── The application ─────────────────────────────────────────────────────── */

static QApplication *app;

bool gemu_qt6_init(void) {
    if (app || QApplication::instance()) return true;
    /* Qt aborts when it can't reach a display server: look first (unless a
     * platform plugin was chosen: offscreen, vnc, eglfs...) */
    if (!getenv("QT_QPA_PLATFORM") && !getenv("WAYLAND_DISPLAY") && !getenv("DISPLAY"))
        return false;
    static int argc = 1;
    static char name[] = "gemu";
    static char *argv[] = { name, nullptr };
    QApplication::setApplicationName(QStringLiteral("GEMU"));
    QApplication::setDesktopFileName(QStringLiteral("gemu"));
    app = new QApplication(argc, argv);
    /* Qt sets the locale from the environment; numbers stay C's ("1.5"),
     * as the machines read and write them */
    setlocale(LC_NUMERIC, "C");
    /* the windows close when GEMU says, not when the last one does */
    app->setQuitOnLastWindowClosed(false);
    return true;
}

void gemu_qt6_poll(void) {
    if (app) QApplication::processEvents(QEventLoop::AllEvents);
}

void gemu_qt6_set_icon(QWidget *w) {
    /* gemu.png from where gemu runs, as GTK's window (else the theme's) */
    static QIcon icon;
    static bool looked;
    if (!looked) {
        looked = true;
        icon = QIcon(QStringLiteral("gemu.png"));
        if (icon.isNull() || icon.availableSizes().isEmpty()) {
            char *dir = gemu_self_dir();
            if (dir) {
                QString d = QString::fromLocal8Bit(dir);
                free(dir);
                for (const char *rel : { "gemu.png", "../gemu.png", "../share/pixmaps/gemu.png",
                                         "../share/icons/hicolor/256x256/apps/gemu.png" }) {
                    QIcon i(d + '/' + QString::fromLatin1(rel));
                    if (!i.availableSizes().isEmpty()) { icon = i; break; }
                }
            }
        }
        if (icon.availableSizes().isEmpty()) icon = QIcon::fromTheme(QStringLiteral("gemu"));
    }
    if (!icon.isNull()) w->setWindowIcon(icon);
}

/* ── Keys ────────────────────────────────────────────────────────────────── */

/* X11 keysyms (what Qt's nativeVirtualKey() is on X11 and Wayland) of the
 * right-hand modifiers */
enum { XK_Shift_R = 0xffe2, XK_Control_R = 0xffe4, XK_Alt_R = 0xffea,
       XK_Super_R = 0xffec, XK_ISO_Level3_Shift = 0xfe03 };

int32_t gemu_qt6_sdl_key(const QKeyEvent *ev) {
    const int k = ev->key();
    const quint32 sym = ev->nativeVirtualKey();
    if (ev->modifiers() & Qt::KeypadModifier) {
        /* the keypad's keys, whatever Num Lock says */
        if (k >= Qt::Key_1 && k <= Qt::Key_9) return SDLK_KP_1 + (k - Qt::Key_1);
        switch (k) {
        case Qt::Key_0:        case Qt::Key_Insert:   return SDLK_KP_0;
        case Qt::Key_End:      return SDLK_KP_1;
        case Qt::Key_Down:     return SDLK_KP_2;
        case Qt::Key_PageDown: return SDLK_KP_3;
        case Qt::Key_Left:     return SDLK_KP_4;
        case Qt::Key_Clear:    return SDLK_KP_5;
        case Qt::Key_Right:    return SDLK_KP_6;
        case Qt::Key_Home:     return SDLK_KP_7;
        case Qt::Key_Up:       return SDLK_KP_8;
        case Qt::Key_PageUp:   return SDLK_KP_9;
        case Qt::Key_Period:   case Qt::Key_Comma:    case Qt::Key_Delete: return SDLK_KP_PERIOD;
        case Qt::Key_Slash:    return SDLK_KP_DIVIDE;
        case Qt::Key_Asterisk: return SDLK_KP_MULTIPLY;
        case Qt::Key_Minus:    return SDLK_KP_MINUS;
        case Qt::Key_Plus:     return SDLK_KP_PLUS;
        case Qt::Key_Enter:    case Qt::Key_Return:   return SDLK_KP_ENTER;
        default: break;
        }
    }
    if (k >= Qt::Key_A && k <= Qt::Key_Z) return 'a' + (k - Qt::Key_A);
    if (k >= 0x20 && k < 0x7f) return k;                 /* the character it types */
    if (k >= Qt::Key_F1 && k <= Qt::Key_F12) return SDLK_F1 + (k - Qt::Key_F1);
    if (k >= Qt::Key_F13 && k <= Qt::Key_F24) return SDLK_F13 + (k - Qt::Key_F13);
    switch (k) {
    case Qt::Key_Return:     return SDLK_RETURN;
    case Qt::Key_Enter:      return SDLK_KP_ENTER;
    case Qt::Key_Escape:     return SDLK_ESCAPE;
    case Qt::Key_Backspace:  return SDLK_BACKSPACE;
    case Qt::Key_Tab:        case Qt::Key_Backtab: return SDLK_TAB;
    case Qt::Key_Delete:     return SDLK_DELETE;
    case Qt::Key_Insert:     return SDLK_INSERT;
    case Qt::Key_Home:       return SDLK_HOME;
    case Qt::Key_End:        return SDLK_END;
    case Qt::Key_PageUp:     return SDLK_PAGEUP;
    case Qt::Key_PageDown:   return SDLK_PAGEDOWN;
    case Qt::Key_Left:       return SDLK_LEFT;
    case Qt::Key_Right:      return SDLK_RIGHT;
    case Qt::Key_Up:         return SDLK_UP;
    case Qt::Key_Down:       return SDLK_DOWN;
    case Qt::Key_CapsLock:   return SDLK_CAPSLOCK;
    case Qt::Key_NumLock:    return SDLK_NUMLOCKCLEAR;
    case Qt::Key_ScrollLock: return SDLK_SCROLLLOCK;
    case Qt::Key_Print:      return SDLK_PRINTSCREEN;
    case Qt::Key_Pause:      return SDLK_PAUSE;
    case Qt::Key_Menu:       return SDLK_APPLICATION;
    case Qt::Key_Shift:      return sym == XK_Shift_R ? SDLK_RSHIFT : SDLK_LSHIFT;
    case Qt::Key_Control:    return sym == XK_Control_R ? SDLK_RCTRL : SDLK_LCTRL;
    case Qt::Key_Alt:        return sym == XK_Alt_R ? SDLK_RALT : SDLK_LALT;
    case Qt::Key_AltGr:      return SDLK_RALT;
    case Qt::Key_Meta:       case Qt::Key_Super_L: case Qt::Key_Super_R:
        return sym == XK_Super_R || k == Qt::Key_Super_R ? SDLK_RGUI : SDLK_LGUI;
    default:
        break;
    }
    if (sym == XK_ISO_Level3_Shift) return SDLK_RALT;
    return 0;
}

QString gemu_qt6_key_name(const QKeyEvent *ev) {
    int32_t key = gemu_qt6_sdl_key(ev);
    const char *name = key ? SDL_GetKeyName(key) : "";
    return QString::fromUtf8(name ? name : "");
}

/* ── The window ──────────────────────────────────────────────────────────── */

struct QtBackend;
static bool on_key(QtBackend *b, QKeyEvent *ev);

/* The main window: the menu bar, the picture; keys reach on_key() before
 * Qt's focus handling takes Tab */
class GemuQtWindow : public QMainWindow {
public:
    explicit GemuQtWindow(QtBackend *b_) : b(b_) {}
protected:
    bool event(QEvent *e) override;
    void closeEvent(QCloseEvent *e) override;
private:
    QtBackend *b;
};

/* A monitor in a window of its own (View > Detach) */
class GemuQtHeadWindow : public QWidget {
public:
    GemuQtHeadWindow(QtBackend *b_, int head_) : b(b_), head(head_) {
        setAttribute(Qt::WA_OpaquePaintEvent);
    }
    QImage img;
    int aspect_w = 0, aspect_h = 0;
protected:
    void paintEvent(QPaintEvent *) override;
    bool event(QEvent *e) override;
    void closeEvent(QCloseEvent *e) override;
private:
    QtBackend *b;
    int head;
};

/* The picture's mouse */
class GemuQtPictureInput : public QObject {
public:
    explicit GemuQtPictureInput(QtBackend *b_) : b(b_) {}
protected:
    bool eventFilter(QObject *o, QEvent *e) override;
private:
    QtBackend *b;
};

struct QtBackend {
    GemuDisplay        *parent;
    GemuQtWindow       *window;
    GemuQtPicture      *picture;
    GemuQtMenuBar      *menubar;
    GemuQtPictureInput *mouse;
    QElapsedTimer       menubar_refreshed;
    GemuQtHeadWindow   *heads[GEMU_DISPLAY_MAX_HEADS];

    struct { int32_t key; uint32_t bit; } bindings[QT_MAX_BINDINGS];
    int n_bindings;

    const GemuActionDef *action_defs;
    int                  n_actions;
    const char          *ini_section;
    GemuPadBindings      pad;               /* the game controller's bindings */
    bool                 mouse_seen;        /* mouse_x/y hold a position */
    double               mouse_x, mouse_y;  /* where rel_x/rel_y were last counted from */
};

static void build_bindings(QtBackend *b) {
    b->n_bindings = 0;
    for (int i = 0; i < b->n_actions && b->n_bindings < QT_MAX_BINDINGS; i++) {
        const GemuActionDef *def = &b->action_defs[i];
        char key_name[64];
        gemu_action_key(b->ini_section, def, key_name, sizeof key_name);
        int32_t key = key_name[0] ? SDL_GetKeyFromName(key_name) : 0;
        if (key == SDLK_UNKNOWN) continue;
        b->bindings[b->n_bindings].key = key;
        b->bindings[b->n_bindings].bit = def->bit;
        b->n_bindings++;
    }
    gemu_pad_bindings_build(&b->pad, b->action_defs, b->n_actions, b->ini_section);
}

static uint32_t key_bits(const QtBackend *b, int32_t key) {
    uint32_t bits = 0;
    for (int i = 0; key && i < b->n_bindings; i++)
        if (b->bindings[i].key == key) bits |= b->bindings[i].bit;
    return bits;
}

/* A key in the main window or a detached monitor's: true if it was taken */
static bool on_key(QtBackend *b, QKeyEvent *ev) {
    GemuDisplay *d = b->parent;
    const bool down = ev->type() == QEvent::KeyPress;
    const Qt::KeyboardModifiers mods = ev->modifiers();

    /* Ctrl+Alt+1..9 switches monitors, as in QEMU */
    if (down && d->n_heads > 1 && (mods & Qt::ControlModifier) && (mods & Qt::AltModifier) &&
        ev->key() >= Qt::Key_1 && ev->key() <= Qt::Key_9) {
        gemu_display_select_head(d, ev->key() - Qt::Key_1);
        return true;
    }
    /* Ctrl+Alt with +, - or 0: View's Zoom In, Zoom Out, Best Fit */
    if (down && (mods & Qt::ControlModifier) && (mods & Qt::AltModifier)) {
        const int k = ev->key();
        int ch = k == Qt::Key_Plus || k == Qt::Key_Equal ? '+'
               : k == Qt::Key_Minus || k == Qt::Key_Underscore ? '-'
               : k == Qt::Key_0 || k == Qt::Key_ParenRight ? '0' : 0;
        if (ch && gemu_display_zoom_key(d, ch)) return true;
    }

    /* The raw queue (VP-601 mode, terminals) gets every typed character,
     * bound to an action or not - repeats too, as typing does */
    if (down) {
        const QString text = ev->text();
        const int k = ev->key();
        if (k == Qt::Key_Return || k == Qt::Key_Enter)  gemu_display_push_raw(d, '\r');
        else if (k == Qt::Key_Backspace)                gemu_display_push_raw(d, '\b');
        else if (k == Qt::Key_Tab)                      gemu_display_push_raw(d, '\t');
        else if (k == Qt::Key_Delete)                   gemu_display_push_raw(d, 0x7f);
        else if (k == Qt::Key_Escape)                   gemu_display_push_raw(d, 0x1b);
        else if (!text.isEmpty()) {
            uint32_t cp = text.toUcs4().value(0);
            if (cp >= 0x20 && cp != 0x7f) gemu_display_push_raw(d, cp);
        }
    }

    uint32_t bits = key_bits(b, gemu_qt6_sdl_key(ev));
    if (bits) {
        if (!ev->isAutoRepeat()) {
            if (down) d->held |= bits;
            else      d->held &= ~bits;
        }
        return true;
    }
    return false;
}

bool GemuQtWindow::event(QEvent *e) {
    if ((e->type() == QEvent::KeyPress || e->type() == QEvent::KeyRelease) &&
        on_key(b, static_cast<QKeyEvent *>(e)))
        return true;
    if (e->type() == QEvent::ShortcutOverride) {      /* bound keys aren't shortcuts */
        QKeyEvent *k = static_cast<QKeyEvent *>(e);
        if (key_bits(b, gemu_qt6_sdl_key(k)) || k->key() == Qt::Key_Escape) {
            e->accept();
            return true;
        }
    }
    return QMainWindow::event(e);
}

void GemuQtWindow::closeEvent(QCloseEvent *e) {
    b->parent->quit = true;
    e->ignore();                /* GEMU closes it, on the way out */
}

/* ── The pointer (light gun, mouse) ──────────────────────────────────────── */

static void pointer_update(QtBackend *b, double x, double y, bool button, bool pressed,
                           bool right_button, bool right_pressed) {
    GemuDisplay *d = b->parent;
    /* Relative motion for mouse-driven machines, in window pixels, as the
     * other windows report it; it builds up until the next poll */
    if (b->mouse_seen) {
        int dx = (int)(x - b->mouse_x), dy = (int)(y - b->mouse_y);   /* the fraction carries over */
        d->pointer.rel_x += dx;
        d->pointer.rel_y += dy;
        b->mouse_x += dx;
        b->mouse_y += dy;
    } else {
        b->mouse_seen = true;
        b->mouse_x = x;
        b->mouse_y = y;
    }
    d->pointer.button = button;
    d->pointer.pressed = d->pointer.pressed || pressed;
    d->pointer.right_button = right_button;
    d->pointer.right_pressed = d->pointer.right_pressed || right_pressed;

    QRect r = b->picture->picture_rect();
    x -= r.x();
    y -= r.y();
    if (r.width() <= 0 || r.height() <= 0 || x < 0.0 || y < 0.0 || x >= r.width() || y >= r.height()) {
        d->pointer.x = d->pointer.y = -1;
        return;
    }
    d->pointer.x = (int)(x * (double)b->picture->fb_width() / (double)r.width());
    d->pointer.y = (int)(y * (double)b->picture->fb_height() / (double)r.height());
}

bool GemuQtPictureInput::eventFilter(QObject *o, QEvent *e) {
    GemuDisplay *d = b->parent;
    switch (e->type()) {
    case QEvent::MouseMove: {
        QMouseEvent *m = static_cast<QMouseEvent *>(e);
        pointer_update(b, m->position().x(), m->position().y(),
                       (m->buttons() & Qt::LeftButton) != 0, false,
                       (m->buttons() & Qt::RightButton) != 0, false);
        break;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseButtonRelease: {
        QMouseEvent *m = static_cast<QMouseEvent *>(e);
        bool press = e->type() != QEvent::MouseButtonRelease;
        if (m->button() == Qt::LeftButton)
            pointer_update(b, m->position().x(), m->position().y(), press, press,
                           d->pointer.right_button, false);
        else if (m->button() == Qt::RightButton)
            pointer_update(b, m->position().x(), m->position().y(), d->pointer.button, false,
                           press, press);
        break;
    }
    case QEvent::Leave:
        b->mouse_seen = false;
        d->pointer = GemuPointerState{};
        d->pointer.x = d->pointer.y = -1;
        break;
    default:
        break;
    }
    return QObject::eventFilter(o, e);
}

/* ── Detached monitor windows ────────────────────────────────────────────── */

void GemuQtHeadWindow::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), Qt::black);
    if (img.isNull()) return;
    int x, y, w, h;
    gemu_fit_rect(width(), height(), aspect_w > 0 && aspect_h > 0 ? aspect_w : img.width(),
                  aspect_w > 0 && aspect_h > 0 ? aspect_h : img.height(), &x, &y, &w, &h);
    p.drawImage(QRect(x, y, w, h), img);        /* nearest: no smoothing asked for */
}

bool GemuQtHeadWindow::event(QEvent *e) {
    if ((e->type() == QEvent::KeyPress || e->type() == QEvent::KeyRelease) &&
        on_key(b, static_cast<QKeyEvent *>(e)))   /* keys typed into it go to the guest */
        return true;
    return QWidget::event(e);
}

static void qt_do_close_head(GemuDisplay *d, int head);

void GemuQtHeadWindow::closeEvent(QCloseEvent *e) {
    e->ignore();
    qt_do_close_head(b->parent, head);
}

static void qt_do_close_head(GemuDisplay *d, int head) {
    QtBackend *b = (QtBackend *)d->backend;
    if (b->heads[head]) {
        b->heads[head]->hide();
        b->heads[head]->deleteLater();
        b->heads[head] = nullptr;
    }
    gemu_display_head_closed(d, head);
}

static bool qt_do_detach_head(GemuDisplay *d, int head) {
    QtBackend *b = (QtBackend *)d->backend;
    const GemuDisplayHead *h = &d->heads[head];
    int scale = b->picture->width() / (b->picture->fb_width() > 0 ? b->picture->fb_width() : 1);
    if (scale < 1) scale = 1;
    char title[200];
    gemu_window_title(title, sizeof(title), h->name, false);
    GemuQtHeadWindow *w = new GemuQtHeadWindow(b, head);
    w->aspect_w = h->aspect_w;
    w->aspect_h = h->aspect_h;
    w->setWindowTitle(QString::fromUtf8(title));
    gemu_qt6_set_icon(w);
    int ww = h->width * scale;
    int wh = h->aspect_w > 0 && h->aspect_h > 0 ? ww * h->aspect_h / h->aspect_w : h->height * scale;
    w->resize(ww, wh);
    w->show();
    b->heads[head] = w;
    return true;
}

static void qt_do_present_head(GemuDisplay *d, int head, const uint32_t *argb, int w, int h) {
    QtBackend *b = (QtBackend *)d->backend;
    GemuQtHeadWindow *hw = b->heads[head];
    if (!hw) return;
    hw->img = QImage((const uchar *)argb, w, h, w * 4, QImage::Format_RGB32).copy();
    hw->update();
}

static void qt_do_raise_head(GemuDisplay *d, int head) {
    QtBackend *b = (QtBackend *)d->backend;
    if (b->heads[head]) {
        b->heads[head]->raise();
        b->heads[head]->activateWindow();
    }
}

/* ── Backend callbacks ───────────────────────────────────────────────────── */

static void qt_do_render(GemuDisplay *d, const uint32_t *argb, int w, int h) {
    ((QtBackend *)d->backend)->picture->present_argb(argb, w, h);
}

static void qt_do_render_indexed(GemuDisplay *d, const uint8_t *px, const uint32_t *pal,
                                 unsigned mask, int w, int h) {
    ((QtBackend *)d->backend)->picture->present_indexed(px, pal, mask, w, h);
}

static uint32_t qt_do_poll(GemuDisplay *d) {
    QtBackend *b = (QtBackend *)d->backend;
    gemu_qt6_poll();
    /* SDL windows beside Qt's (the R.O.B. view) handle their events in
     * event watches, which run during the pump; nothing else reads SDL's
     * queue here.  Unpumped, the compositor marks them "Not Responding". */
    if (SDL_GetCurrentVideoDriver()) {
        SDL_PumpEvents();
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    }
    /* new top-level menus (the monitor is attached after creation) */
    if (b->menubar && b->menubar_refreshed.elapsed() > 1000) {
        b->menubar->refresh();
        b->menubar_refreshed.restart();
    }
    /* d->held is kept by on_key(); the pad's actions on top */
    return d->held | gemu_pad_bindings_poll(&b->pad);
}

static void qt_do_destroy(GemuDisplay *d) {
    QtBackend *b = (QtBackend *)d->backend;
    if (!b) return;
    for (int i = 0; i < GEMU_DISPLAY_MAX_HEADS; i++) delete b->heads[i];
    delete b->window;           /* and the picture, the menu bar */
    delete b->mouse;
    gemu_pad_bindings_free(&b->pad);
    delete b;
    d->backend = nullptr;
    gemu_qt6_poll();            /* the window goes now, not at the next dialog */
}

static void qt_do_set_title(GemuDisplay *d, const char *title) {
    QtBackend *b = (QtBackend *)d->backend;
    if (b && b->window) b->window->setWindowTitle(QString::fromUtf8(title ? title : "GEMU"));
}

static void qt_do_set_zoom(GemuDisplay *d, int zoom) {
    ((QtBackend *)d->backend)->picture->set_zoom(zoom);
}

static void qt_do_set_geometry(GemuDisplay *d, int w, int h, int aspect_w, int aspect_h) {
    ((QtBackend *)d->backend)->picture->set_fb(w, h, aspect_w, aspect_h);
}

/* The window resized so the picture is `size` */
static void resize_picture(QtBackend *b, QSize size) {
    int bar = b->menubar ? b->menubar->sizeHint().height() : 0;
    b->window->resize(size.width(), size.height() + bar);
}

static int qt_ui_get_scale(GemuDisplay *d) {
    QtBackend *b = (QtBackend *)d->backend;
    return b->picture->fb_width() > 0 ? b->picture->width() / b->picture->fb_width() : 0;
}

static void qt_ui_set_scale(GemuDisplay *d, int scale) {
    QtBackend *b = (QtBackend *)d->backend;
    if (scale >= 1) resize_picture(b, b->picture->scaled_size(scale));
}

/* ── Dialogs ─────────────────────────────────────────────────────────────── */

static QWidget *qt_parent(GemuDisplay *d) {
    return ((QtBackend *)d->backend)->window;
}

/* A dialog closed: the keys go to the machine's window again (not every
 * window manager gives it back the focus) */
static void qt_refocus(GemuDisplay *d) {
    QWidget *w = qt_parent(d);
    w->raise();
    w->activateWindow();
}

static void qt_ui_about(GemuDisplay *d) {
    QMessageBox box(QMessageBox::Information, QStringLiteral("About GEMU"),
                    QString::fromUtf8(gemu_display_about_text()), QMessageBox::Ok, qt_parent(d));
    box.setTextFormat(Qt::PlainText);
    QIcon icon = qt_parent(d)->windowIcon();
    if (!icon.isNull()) box.setIconPixmap(icon.pixmap(64, 64));
    box.exec();
    qt_refocus(d);
}

static void qt_ui_choose_file(GemuDisplay *d, const char *title,
                              void (*done)(void *ud, const char *path), void *ud) {
    QString path = QFileDialog::getOpenFileName(qt_parent(d), QString::fromUtf8(title));
    qt_refocus(d);
    if (!path.isEmpty()) done(ud, path.toLocal8Bit().constData());
}

/* A list to pick one item from: modal (the machine waits) */
static void qt_ui_choose_item(GemuDisplay *d, const char *title, const char *prompt,
                              const char *accept, char *const *items, int n, int sel,
                              void (*done)(void *ud, int index), void *ud) {
    QDialog dlg(qt_parent(d));
    dlg.setWindowTitle(QString::fromUtf8(title));
    dlg.resize(560, 420);
    QVBoxLayout *box = new QVBoxLayout(&dlg);
    if (prompt && *prompt) {
        QLabel *label = new QLabel(QString::fromUtf8(prompt));
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        box->addWidget(label);
    }
    QListWidget *list = new QListWidget;
    for (int i = 0; i < n; i++) list->addItem(QString::fromUtf8(items[i]));  /* type to find */
    box->addWidget(list, 1);
    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    QPushButton *ok = buttons->addButton(gemu_qt6_plain(accept && *accept ? accept : "Load"),
                                         QDialogButtonBox::AcceptRole);
    ok->setDefault(true);
    box->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(list, &QListWidget::itemActivated, &dlg, &QDialog::accept);
    if (sel >= 0 && sel < n) {
        list->setCurrentRow(sel);
        list->scrollToItem(list->item(sel), QAbstractItemView::PositionAtCenter);
    }
    list->setFocus();
    int picked = -1;
    if (dlg.exec() == QDialog::Accepted && list->currentItem() && list->currentItem()->isSelected())
        picked = list->currentRow();
    qt_refocus(d);
    done(ud, picked);
}

/* Input > (device): its keys, in a dialog; the machine waits meanwhile */
static void qt_ui_input_config(GemuDisplay *d, int page) {
    QtBackend *b = (QtBackend *)d->backend;
    d->held = 0;
    gemu_input_dialog_qt6(qt_parent(d), &d->inputs, page);
    qt_refocus(d);
    build_bindings(b);
    d->held = 0;
}

static void qt_do_reset_input_bindings(GemuDisplay *d) {
    QtBackend *b = (QtBackend *)d->backend;
    gemu_input_reset(&d->inputs);
    build_bindings(b);
    d->held = 0;
}

/* gemu_display_set_input(): a device was plugged in or out */
static void qt_do_set_input(GemuDisplay *d, const GemuDisplayConfig *cfg) {
    QtBackend *b = (QtBackend *)d->backend;
    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    build_bindings(b);
    gemu_display_input_ui(d, cfg, qt_ui_input_config, qt_do_reset_input_bindings);
}

static GemuMenu *build_menubar(void *ud) {
    return gemu_display_build_menubar((GemuDisplay *)ud);
}

/* ── Create ──────────────────────────────────────────────────────────────── */

extern "C" bool gemu_qt6_ask_yes_no(const char *title, const char *question) {
    if (!gemu_qt6_init()) return false;
    QMessageBox box(QMessageBox::Question, QString::fromUtf8(title), QString::fromUtf8(question),
                    QMessageBox::Yes | QMessageBox::No);
    box.setTextFormat(Qt::PlainText);
    box.setDefaultButton(QMessageBox::Yes);
    bool yes = box.exec() == QMessageBox::Yes;
    gemu_qt6_poll();
    return yes;
}

extern "C" bool gemu_display_qt6_available(void) {
    return gemu_qt6_init();
}

extern "C" GemuDisplay *gemu_display_qt6_create(const GemuDisplayConfig *cfg) {
    if (cfg->fb_width <= 0 || cfg->fb_height <= 0 || !gemu_qt6_init()) return nullptr;
    QtBackend *b = new QtBackend{};
    GemuDisplay *d = (GemuDisplay *)calloc(1, sizeof(*d));
    if (!d) { delete b; return nullptr; }
    b->parent      = d;
    b->action_defs = cfg->actions;
    b->n_actions   = cfg->n_actions;
    b->ini_section = cfg->ini_section;
    build_bindings(b);

    char title[200];
    gemu_window_title(title, sizeof(title), NULL, false);
    b->window = new GemuQtWindow(b);
    b->window->setWindowTitle(QString::fromUtf8(title));
    gemu_qt6_set_icon(b->window);
    b->picture = new GemuQtPicture(cfg->fb_width, cfg->fb_height, cfg->aspect_w, cfg->aspect_h);
    b->window->setCentralWidget(b->picture);
    b->mouse = new GemuQtPictureInput(b);
    b->picture->installEventFilter(b->mouse);

    d->backend   = b;
    d->do_render = qt_do_render;
    d->do_render_indexed = qt_do_render_indexed;
    d->shared_frames = true;
    d->do_poll   = qt_do_poll;
    d->do_set_title = qt_do_set_title;
    d->do_destroy = qt_do_destroy;
    gemu_window_title(d->title, sizeof(d->title), NULL, false);
    d->pointer.x = d->pointer.y = -1;
    d->ui_about       = qt_ui_about;
    d->ui_choose_file = qt_ui_choose_file;
    d->ui_choose_item = qt_ui_choose_item;
    d->ui_get_scale   = qt_ui_get_scale;
    d->ui_set_scale   = qt_ui_set_scale;
    d->do_set_zoom    = qt_do_set_zoom;
    gemu_display_input_ui(d, cfg, qt_ui_input_config, qt_do_reset_input_bindings);
    d->do_set_input    = qt_do_set_input;
    d->do_set_geometry = qt_do_set_geometry;
    d->do_detach_head  = qt_do_detach_head;
    d->do_present_head = qt_do_present_head;
    d->do_raise_head   = qt_do_raise_head;
    d->do_close_head   = qt_do_close_head;

    if (gemu_display_show_menubar()) {   /* -display qt6,show-menubar=off */
        b->menubar = new GemuQtMenuBar(build_menubar, d);
        b->window->setMenuBar(b->menubar);
        b->window->setMinimumWidth(b->menubar->sizeHint().width());
        b->menubar_refreshed.start();
    }

    /* the picture at cfg's window size, else the framebuffer's times the scale */
    int scale = cfg->scale ? cfg->scale : 1;
    QSize size = b->picture->scaled_size(scale);
    if (cfg->window_width > 0) {
        size.setWidth(cfg->window_width);
        size.setHeight(cfg->window_height > 0 ? cfg->window_height
                       : cfg->aspect_w > 0 && cfg->aspect_h > 0
                           ? cfg->window_width * cfg->aspect_h / cfg->aspect_w
                           : cfg->window_width * cfg->fb_height / cfg->fb_width);
    }
    resize_picture(b, size);
    b->window->show();
    b->window->activateWindow();
    gemu_qt6_poll();
    return d;
}
#endif /* GEMU_QT6 */
