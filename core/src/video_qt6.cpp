/*
 * video_qt6.cpp - the Qt 6 window's picture (qt6_ui.h): GTK's GL area
 * (video_gtk.c) as a QOpenGLWidget, with the same sharp-bilinear shader.
 * Frames are staged by present_*() and uploaded in paintGL(), where the
 * context is current; Qt paints when its events run (gemu_qt6_poll()).
 */
#ifdef GEMU_QT6
#include "qt6_ui.h"
#include <QOpenGLShaderProgram>
#include <stdio.h>
#include <string.h>

#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif

/* GLSL 1.20 (any compatibility context, as QOpenGLWidget's default is) */
static const char *vs_src =
    "#version 120\n"
    "attribute vec2 aPos;\n"
    "attribute vec2 aUV;\n"
    "varying vec2 vUV;\n"
    "void main() {\n"
    "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
    "    vUV = aUV;\n"
    "}\n";

/* Sharp bilinear: nearest-neighbour scaling by the integer factor
 * uPrescale, then a bilinear resize to the output (video_gtk.c's). */
static const char *fs_src =
    "#version 120\n"
    "uniform sampler2D uTex;\n"
    "uniform vec2 uTexSize;\n"
    "uniform vec2 uPrescale;\n"
    "varying vec2 vUV;\n"
    "void main() {\n"
    "    vec2 texel = vUV * uTexSize;\n"
    "    vec2 center_dist = fract(texel) - 0.5;\n"
    "    vec2 range = 0.5 - 0.5 / uPrescale;\n"
    "    vec2 f = (center_dist - clamp(center_dist, -range, range)) * uPrescale + 0.5;\n"
    "    gl_FragColor = texture2D(uTex, (floor(texel) + f) / uTexSize);\n"
    "}\n";

/* Two triangles covering [-1,1]², UV [0,1]² (row 0 at the top) */
static const float quad[] = {
    -1.0f, -1.0f,   0.0f, 1.0f,
     1.0f, -1.0f,   1.0f, 1.0f,
     1.0f,  1.0f,   1.0f, 0.0f,
    -1.0f, -1.0f,   0.0f, 1.0f,
     1.0f,  1.0f,   1.0f, 0.0f,
    -1.0f,  1.0f,   0.0f, 0.0f,
};

GemuQtPicture::GemuQtPicture(int w, int h, int aspect_w, int aspect_h, QWidget *parent)
    : QOpenGLWidget(parent), frame((size_t)w * (size_t)h), fb_w(w), fb_h(h),
      asp_w(aspect_w), asp_h(aspect_h) {
    /* keys go to the window (gemu_display_qt6.cpp), never stop here */
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);
    setMinimumSize(w < 160 ? w : 160, h < 100 ? h : 100);
}

GemuQtPicture::~GemuQtPicture() {
    if (gl_ok) {
        makeCurrent();
        glDeleteTextures(1, &tex);
        delete prog;
        doneCurrent();
    }
}

void GemuQtPicture::initializeGL() {
    initializeOpenGLFunctions();
    prog = new QOpenGLShaderProgram;
    if (!prog->addShaderFromSourceCode(QOpenGLShader::Vertex, vs_src) ||
        !prog->addShaderFromSourceCode(QOpenGLShader::Fragment, fs_src) || !prog->link()) {
        fprintf(stderr, "gemu/qt6: shader error: %s\n", prog->log().toLocal8Bit().constData());
        delete prog;
        prog = nullptr;
        return;
    }
    u_tex_size = prog->uniformLocation("uTexSize");
    u_prescale = prog->uniformLocation("uPrescale");
    a_pos = prog->attributeLocation("aPos");
    a_uv  = prog->attributeLocation("aUV");
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    resized = true;
    gl_ok = true;
}

void GemuQtPicture::paintGL() {
    const qreal dpr = devicePixelRatioF();
    const int w = (int)(width() * dpr), h = (int)(height() * dpr);
    glViewport(0, 0, w, h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!gl_ok || !prog) return;

    glBindTexture(GL_TEXTURE_2D, tex);
    if (resized) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fb_w, fb_h, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
        resized = false;
    }
    if (dirty) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, fb_w, fb_h, GL_BGRA, GL_UNSIGNED_BYTE, frame.data());
        dirty = false;
    }
    if (!active) return;

    int rx, ry, rw, rh;
    place(w, h, dpr, &rx, &ry, &rw, &rh);
    glViewport(rx, h - ry - rh, rw, rh);            /* GL's origin is bottom-left */
    float pre_x = (float)(rw / fb_w), pre_y = (float)(rh / fb_h);
    prog->bind();
    prog->setUniformValue("uTex", 0);
    glUniform2f(u_tex_size, (float)fb_w, (float)fb_h);
    glUniform2f(u_prescale, pre_x < 1.0f ? 1.0f : pre_x, pre_y < 1.0f ? 1.0f : pre_y);
    prog->enableAttributeArray(a_pos);
    prog->enableAttributeArray(a_uv);
    prog->setAttributeArray(a_pos, GL_FLOAT, quad, 2, 4 * sizeof(float));
    prog->setAttributeArray(a_uv, GL_FLOAT, quad + 2, 2, 4 * sizeof(float));
    glDrawArrays(GL_TRIANGLES, 0, 6);
    prog->disableAttributeArray(a_pos);
    prog->disableAttributeArray(a_uv);
    prog->release();
}

void GemuQtPicture::present_argb(const uint32_t *argb, int w, int h) {
    if (!argb || w != fb_w || h != fb_h) return;
    memcpy(frame.data(), argb, (size_t)w * (size_t)h * sizeof(*argb));
    dirty = active = true;
    update();
}

void GemuQtPicture::present_indexed(const uint8_t *px, const uint32_t *pal, unsigned mask,
                                    int w, int h) {
    if (!px || !pal || w != fb_w || h != fb_h) return;
    uint8_t m = (uint8_t)mask;
    size_t n = (size_t)w * (size_t)h;
    uint32_t *out = frame.data();
    for (size_t i = 0; i < n; i++) out[i] = pal[px[i] & m];
    dirty = active = true;
    update();
}

void GemuQtPicture::set_fb(int w, int h, int aspect_w, int aspect_h) {
    if (w <= 0 || h <= 0) return;
    if (w != fb_w || h != fb_h) {
        frame.assign((size_t)w * (size_t)h, 0);
        fb_w = w;
        fb_h = h;
        dirty = false;
        resized = true;
    }
    asp_w = aspect_w;
    asp_h = aspect_h;
    update();
}

void GemuQtPicture::place(int w, int h, qreal dpr, int *x, int *y, int *pw, int *ph) const {
    gemu_zoom_rect(w, h, asp_w > 0 && asp_h > 0 ? asp_w : fb_w,
                   asp_w > 0 && asp_h > 0 ? asp_h : fb_h,
                   zoom > 0 ? (int)(fb_w * zoom * dpr) : 0, x, y, pw, ph);
}

QRect GemuQtPicture::picture_rect() const {
    int x, y, w, h;
    place(width(), height(), 1.0, &x, &y, &w, &h);
    return QRect(x, y, w, h);
}

void GemuQtPicture::set_zoom(int z) {
    zoom = z > 0 ? z : 0;
    update();
}

QSize GemuQtPicture::scaled_size(int scale) const {
    if (scale < 1) scale = 1;
    int w = fb_w * scale, h = fb_h * scale;
    if (asp_w > 0 && asp_h > 0) h = w * asp_h / asp_w;
    return QSize(w, h);
}
#endif /* GEMU_QT6 */
