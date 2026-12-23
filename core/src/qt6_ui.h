#pragma once
/*
 * qt6_ui.h - what the Qt 6 UI's files (-display qt6, configure --enable-qt6;
 * the "qt6" module with --enable-modules) share: the application object,
 * the event pump and key names.  C++ only.
 *
 * Qt's window is GTK's (gemu_display_gtk.c) done in Qt Widgets: the same
 * menu bar (the menu model, gemu/menu.h), dialogs and picture, and the
 * same key names in gemu.ini - SDL's, as every window has them: a key is
 * turned into SDL's key code (SDLK_*) and named by SDL_GetKeyName(), or the
 * stand-in for it when SDL isn't there (core/src/win32_keys.c).
 */
#ifdef GEMU_QT6
extern "C" {
#include "gemu_display_priv.h"
#include "gemu/menu.h"
}
#include <QString>
#include <stdint.h>

class QKeyEvent;
class QWidget;

/* The QApplication every Qt window needs, made on first use; false when
 * there is no display server to open one on (Qt would abort instead). */
bool gemu_qt6_init(void);
/* Run what's waiting in Qt's event queue (the machine's own loop calls the
 * display's poll; there is no Qt main loop) */
void gemu_qt6_poll(void);
/* The window icon (gemu.png), for every top-level window */
void gemu_qt6_set_icon(QWidget *w);

/* A key as SDL's key code (SDLK_*: the key gemu.ini's names mean), 0 for
 * one SDL has no name for.  Keypad keys are the keypad's, whatever Num
 * Lock; the right-hand Shift, Ctrl, Alt (and AltGr) and Super are told
 * from the left-hand ones where the platform says which (X11, Wayland). */
int32_t gemu_qt6_sdl_key(const QKeyEvent *ev);
/* SDL's name for the key ("Z", "Return", "Left Shift"...), "" for none */
QString gemu_qt6_key_name(const QKeyEvent *ev);

/* A menu or button label shown as it is: '&' isn't a mnemonic */
QString gemu_qt6_plain(const char *label);

/* input_dialog_qt6.cpp: Input > (device), modal over parent
 * (gemu_display_qt6_create() and _available() are gemu_display_priv.h's) */
bool gemu_input_dialog_qt6(QWidget *parent, const GemuInputSet *s, int page);

/* ── The picture (video_qt6.cpp) ─────────────────────────────────────────────
 * The machine's frames in an OpenGL widget, fitted to it at their shape
 * (letterboxed) with the sharp-bilinear shader GTK's window uses: pixels
 * stay square-edged at any size, without uneven rows. */
#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QMenuBar>
#include <vector>

class GemuQtPicture : public QOpenGLWidget, protected QOpenGLFunctions {
public:
    GemuQtPicture(int w, int h, int aspect_w, int aspect_h, QWidget *parent = nullptr);
    ~GemuQtPicture() override;
    void present_argb(const uint32_t *argb, int w, int h);
    /* pixel i is pal[px[i] & mask] */
    void present_indexed(const uint8_t *px, const uint32_t *pal, unsigned mask, int w, int h);
    /* a new framebuffer size and shape (aspect 0: square pixels) */
    void set_fb(int w, int h, int aspect_w, int aspect_h);
    int  fb_width() const  { return fb_w; }
    int  fb_height() const { return fb_h; }
    /* where the picture is in the widget (logical pixels) */
    QRect picture_rect() const;
    /* the widget size that shows the picture `scale` times its size */
    QSize scaled_size(int scale) const;
    /* View > Zoom To Fit off: drawn at zoom times its size, centred (0 = fit) */
    void set_zoom(int zoom);

protected:
    void initializeGL() override;
    void paintGL() override;

private:
    std::vector<uint32_t> frame;    /* the frame to upload next */
    int  fb_w, fb_h, asp_w, asp_h;
    int  zoom = 0;
    /* where the picture goes in a w x h area of dpr pixels to a logical one */
    void place(int w, int h, qreal dpr, int *x, int *y, int *pw, int *ph) const;
    bool dirty = false, resized = true, active = false, gl_ok = false;
    unsigned tex = 0;
    class QOpenGLShaderProgram *prog = nullptr;
    int  u_tex_size = -1, u_prescale = -1, a_pos = -1, a_uv = -1;
};

/* ── The menu bar (qt6_menu.cpp) ─────────────────────────────────────────────
 * A QMenuBar that shows a GemuMenu model (gemu/menu.h), as gtk_menu.c's
 * GtkMenuBar does: build() returns a fresh model (freed here after use);
 * a menu is filled from a new one each time it opens, so checkmarks and
 * drive names are current. */
class GemuQtMenuBar : public QMenuBar {
public:
    GemuQtMenuBar(GemuMenu *(*build)(void *ud), void *ud, QWidget *parent = nullptr);
    /* Re-read the bar's titles (a Blocks menu appears once the machine has
     * drives).  Does nothing while a menu is open. */
    void refresh();

private:
    GemuMenu *(*build)(void *ud);
    void      *ud;
    QString    titles;          /* the top-level titles shown */
    void fill(class QMenu *menu, int index);
};

#endif /* GEMU_QT6 */
