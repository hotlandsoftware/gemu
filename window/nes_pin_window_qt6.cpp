/*
 * Debug > Cartridge Pins for the Qt 6 window (see nes_pin_window.h): a
 * widget that paints the shared panel's pixels and passes the mouse on - the
 * window nes_pin_window_gtk.c and nes_pin_window_sdl.c show.
 */
#ifdef GEMU_QT6
extern "C" {
#include "nes_pin_window.h"
}
#include <QCloseEvent>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <QWidget>
#include <chrono>
#include <vector>

namespace {

uint32_t now_ms() {
    using namespace std::chrono;
    return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

class PinWidget : public QWidget {
public:
    explicit PinWidget(NesPins *pins) : fb((size_t)NES_PIN_PANEL_W * NES_PIN_PANEL_H) {
        nes_pin_panel_init(&panel, pins);
        setWindowTitle(QStringLiteral("GEMU - Cartridge Pins"));
        setFixedSize(NES_PIN_PANEL_W, NES_PIN_PANEL_H);
        setMouseTracking(true);
        setAttribute(Qt::WA_OpaquePaintEvent);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        nes_pin_panel_draw(&panel, fb.data(), now_ms());
        QImage img((const uchar *)fb.data(), NES_PIN_PANEL_W, NES_PIN_PANEL_H,
                   NES_PIN_PANEL_W * (int)sizeof(uint32_t), QImage::Format_ARGB32);
        QPainter(this).drawImage(0, 0, img);
    }
    void mousePressEvent(QMouseEvent *e) override { press(e); }
    void mouseDoubleClickEvent(QMouseEvent *e) override { press(e); }   /* Qt's second press */
    void mouseReleaseEvent(QMouseEvent *e) override {
        nes_pin_panel_mouse(&panel, x_of(e), y_of(e), NES_PIN_MOUSE_UP);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        nes_pin_panel_mouse(&panel, x_of(e), y_of(e), NES_PIN_MOUSE_MOVE);
    }
    void leaveEvent(QEvent *) override {
        nes_pin_panel_mouse(&panel, -1, -1, NES_PIN_MOUSE_LEAVE);
    }
    void wheelEvent(QWheelEvent *e) override {
        int dy = e->angleDelta().y();
        int n = dy > 0 ? 1 : dy < 0 ? -1 : 0;
        if (n) nes_pin_panel_wheel(&panel, (int)e->position().x(), (int)e->position().y(), n);
    }
    void closeEvent(QCloseEvent *e) override {
        e->ignore();
        hide();                 /* kept for next time */
    }

private:
    NesPinPanel           panel;
    std::vector<uint32_t> fb;

    static int x_of(const QMouseEvent *e) { return (int)e->position().x(); }
    static int y_of(const QMouseEvent *e) { return (int)e->position().y(); }
    void press(QMouseEvent *e) {
        if (e->button() == Qt::LeftButton)  nes_pin_panel_mouse(&panel, x_of(e), y_of(e), NES_PIN_MOUSE_LEFT);
        if (e->button() == Qt::RightButton) nes_pin_panel_mouse(&panel, x_of(e), y_of(e), NES_PIN_MOUSE_RIGHT);
        update();
    }
};

struct QtPinWindow {
    NesPinWindow base;          /* first: the NesPinWindow * is this */
    PinWidget   *w;
};

void qt_show(NesPinWindow *base) {
    PinWidget *w = ((QtPinWindow *)base)->w;
    w->show();
    w->raise();
    w->activateWindow();
}

void qt_hide(NesPinWindow *base) { ((QtPinWindow *)base)->w->hide(); }

bool qt_visible(const NesPinWindow *base) { return ((const QtPinWindow *)base)->w->isVisible(); }

void qt_refresh(NesPinWindow *base) {
    PinWidget *w = ((QtPinWindow *)base)->w;
    if (w->isVisible()) w->update();
}

void qt_destroy(NesPinWindow *base) {
    QtPinWindow *p = (QtPinWindow *)base;
    if (!p) return;
    delete p->w;
    delete p;
}

} // namespace

extern "C" NesPinWindow *nes_pin_window_qt6_create(NesPins *pins) {
    if (!pins) return nullptr;
    QtPinWindow *p = new QtPinWindow;
    p->base = NesPinWindow{ qt_show, qt_hide, qt_visible, qt_refresh, qt_destroy };
    p->w = new PinWidget(pins);
    return &p->base;
}
#endif /* GEMU_QT6 */
