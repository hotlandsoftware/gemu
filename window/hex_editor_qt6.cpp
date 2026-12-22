/*
 * Debug > Hex Editor for the Qt 6 window (see hex_editor.h): hex_editor_gtk.c's
 * window in Qt Widgets - a tab per memory region, the selected byte
 * highlighted (yellow) with a block cursor on the digit being typed and its
 * character, and Goto / Addr / Value / Write below.  Hex digits typed into
 * the view write the byte a digit at a time; the arrows (and Backspace) move.
 *
 * The lines are painted straight from memory (hex_format_line(), the GTK and
 * Win32 editors' layout), and only those in view: there is no text to keep
 * in step, and a refresh costs the same for any size of memory.
 */
#ifdef GEMU_QT6
extern "C" {
#include "hex_editor_core.h"
#include "gemu/gemu_display.h"
}
#include <QAbstractScrollArea>
#include <QCloseEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <stdio.h>

#define MARGIN 4            /* the text's left and right margins, as GTK's */

class HexView;

struct HexEditorQt6 {
    QWidget    *window;
    QTabWidget *tabs;
    QLineEdit  *goto_entry, *addr_entry, *value_entry;
    QPushButton *write_btn;
    QLabel     *status;
    int         refresh_skip = 0;
    int         n_tabs = 0;
    HexView    *view[HEX_MAX_TABS];
    HexView    *cur = nullptr;
    uint32_t    selected_addr = 0;  /* in the current tab's memory */
    bool        has_selection = false;
    int         edit_nibble = 0;    /* 0 = high hex digit, 1 = low */

    void status_text(const char *s) { status->setText(QString::fromUtf8(s)); }
    void update_cur_tab();
    void select(uint32_t addr);
    void move_selection(int32_t delta, bool scroll);
    void move_digit(int32_t delta);
    void edit_nibble_value(int v);
    void write_clicked();
    void goto_activated();
};

/* One tab: its memory, painted a line at a time */
class HexView : public QAbstractScrollArea {
public:
    HexView(HexEditorQt6 *he_, const HexRegion &r) : mem(r), he(he_) {
        QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        setFont(f);
        viewport()->setFont(f);
        setFocusPolicy(Qt::StrongFocus);
        viewport()->setAutoFillBackground(true);
        viewport()->setBackgroundRole(QPalette::Base);
        update_scrollbars();
    }

    HexRegion mem;

    int lines() const {
        return mem.data && mem.size ? (int)((mem.size + HEX_LINE_BYTES - 1) / HEX_LINE_BYTES) : 1;
    }
    void update_scrollbars() {
        QFontMetrics fm(font());
        int lh = fm.height(), page = lh > 0 ? viewport()->height() / lh : 1;
        verticalScrollBar()->setRange(0, lines() > page ? lines() - page : 0);
        verticalScrollBar()->setPageStep(page > 0 ? page : 1);
        verticalScrollBar()->setSingleStep(1);
        int text_w = fm.horizontalAdvance(QLatin1Char('0')) * (HEX_ASCII_START + HEX_LINE_BYTES) + 2 * MARGIN;
        horizontalScrollBar()->setRange(0, text_w > viewport()->width() ? text_w - viewport()->width() : 0);
        horizontalScrollBar()->setPageStep(viewport()->width());
    }
    /* line in view (scrolled to it if not) */
    void show_line(int line) {
        QScrollBar *v = verticalScrollBar();
        if (line < v->value()) v->setValue(line);
        else if (line >= v->value() + v->pageStep()) v->setValue(line - v->pageStep() + 1);
    }

protected:
    void resizeEvent(QResizeEvent *e) override {
        QAbstractScrollArea::resizeEvent(e);
        update_scrollbars();
    }
    void scrollContentsBy(int, int) override { viewport()->update(); }
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    HexEditorQt6 *he;
};

void HexView::paintEvent(QPaintEvent *) {
    QPainter p(viewport());
    QFontMetrics fm(font());
    const int lh = fm.height(), cw = fm.horizontalAdvance(QLatin1Char('0'));
    const int x0 = MARGIN - horizontalScrollBar()->value();
    const QColor text = palette().color(QPalette::Text);
    p.setPen(text);
    if (!mem.data || !mem.size) {
        p.drawText(x0, fm.ascent(), QStringLiteral("(no data)"));
        return;
    }
    const int first = verticalScrollBar()->value();
    const int shown = viewport()->height() / (lh > 0 ? lh : 1) + 1;
    const bool sel = he->has_selection && he->cur == this;
    const int sel_line = sel ? hex_line_of(&mem, he->selected_addr) : -1;
    const int sel_byte = sel ? hex_byte_of(&mem, he->selected_addr) : -1;
    for (int i = 0; i <= shown; i++) {
        int line = first + i;
        size_t off = (size_t)line * HEX_LINE_BYTES;
        if (off >= mem.size) break;
        int n = (int)(mem.size - off < (size_t)HEX_LINE_BYTES ? mem.size - off : HEX_LINE_BYTES);
        char buf[HEX_FMT_BUF];
        int len = hex_format_line(buf, sizeof(buf), mem.base_addr + (uint32_t)off, mem.data + off, n);
        const int y = i * lh;
        p.setPen(text);
        p.drawText(x0, y + fm.ascent(), QString::fromLatin1(buf, len));
        if (line == sel_line) {
            /* the byte: yellow; the digit being typed and its character: a
             * block cursor - painted over the line, then their characters */
            const int c1 = hex_byte_col(sel_byte), cur = c1 + he->edit_nibble;
            const int other = cur == c1 ? c1 + 1 : c1, ac = HEX_ASCII_START + sel_byte;
            p.fillRect(x0 + other * cw, y, cw, lh, QColor(0xFF, 0xFF, 0x00));
            p.fillRect(x0 + cur * cw, y, cw, lh, Qt::black);
            p.setPen(Qt::black);
            p.drawText(x0 + other * cw, y + fm.ascent(), QString(QLatin1Char(buf[other])));
            p.setPen(Qt::white);
            p.drawText(x0 + cur * cw, y + fm.ascent(), QString(QLatin1Char(buf[cur])));
            if (ac < len) {
                p.fillRect(x0 + ac * cw, y, cw, lh, Qt::black);
                p.drawText(x0 + ac * cw, y + fm.ascent(), QString(QLatin1Char(buf[ac])));
            }
        }
    }
}

void HexView::mousePressEvent(QMouseEvent *e) {
    QFontMetrics fm(font());
    const int lh = fm.height(), cw = fm.horizontalAdvance(QLatin1Char('0'));
    int x = (int)e->position().x() - MARGIN + horizontalScrollBar()->value();
    int line = verticalScrollBar()->value() + (int)e->position().y() / (lh > 0 ? lh : 1);
    int col = x >= 0 && cw > 0 ? x / cw : -1;
    int byte_idx, nibble;
    uint32_t addr;
    he->cur = this;
    if (col >= 0 && hex_byte_at(&mem, line, col, &byte_idx, &nibble, &addr)) {
        he->edit_nibble = nibble;
        he->select(addr);
        setFocus();
    }
}

void HexView::keyPressEvent(QKeyEvent *e) {
    if (!he->has_selection || he->cur != this || !mem.data) {
        QAbstractScrollArea::keyPressEvent(e);
        return;
    }
    const QString t = e->text();
    int digit = t.size() == 1 ? hex_digit_value(t.at(0).unicode()) : -1;
    if (digit >= 0 && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        he->edit_nibble_value(digit);
        return;
    }
    switch (e->key()) {
    case Qt::Key_Up:        he->move_selection(-HEX_LINE_BYTES, true); return;
    case Qt::Key_Down:      he->move_selection(HEX_LINE_BYTES, true);  return;
    case Qt::Key_Left:      he->move_digit(-1);                        return;
    case Qt::Key_Right:     he->move_digit(1);                         return;
    case Qt::Key_Backspace: he->move_digit(-1);                        return;
    default:                QAbstractScrollArea::keyPressEvent(e);
    }
}

/* ── The editor ──────────────────────────────────────────────────────────── */

void HexEditorQt6::update_cur_tab() {
    int page = tabs->currentIndex();
    cur = page >= 0 && page < n_tabs ? view[page] : nullptr;
    has_selection = false;
    edit_nibble = 0;
    write_btn->setEnabled(cur && !cur->mem.read_only);
    status->clear();
}

/* Select a byte: highlight it, show it in Addr / Value */
void HexEditorQt6::select(uint32_t addr) {
    selected_addr = addr;
    has_selection = true;
    char buf[64];
    snprintf(buf, sizeof(buf), "%04X", addr);
    addr_entry->setText(QString::fromLatin1(buf));
    snprintf(buf, sizeof(buf), "%02X", cur ? hex_read(&cur->mem, addr) : 0);
    value_entry->setText(QString::fromLatin1(buf));
    write_btn->setEnabled(cur && !cur->mem.read_only);
    snprintf(buf, sizeof(buf), "Selected $%04X", addr);
    status_text(buf);
    if (cur) cur->viewport()->update();
}

/* Move the selection by delta bytes if that stays in the memory */
void HexEditorQt6::move_selection(int32_t delta, bool scroll) {
    uint32_t to;
    if (!hex_step(&cur->mem, selected_addr, delta, &to)) return;
    select(to);
    if (scroll) cur->show_line(hex_line_of(&cur->mem, to));
}

void HexEditorQt6::move_digit(int32_t delta) {
    uint32_t to;
    int nibble;
    if (!hex_step_digit(&cur->mem, selected_addr, edit_nibble, delta, &to, &nibble)) return;
    edit_nibble = nibble;
    move_selection((int32_t)(to - selected_addr), false);
}

void HexEditorQt6::edit_nibble_value(int v) {
    if (!cur || !cur->mem.data) return;
    if (cur->mem.read_only) { status_text("Read-only memory"); return; }
    uint8_t val = hex_set_nibble(hex_read(&cur->mem, selected_addr), edit_nibble, v);
    if (!hex_write(&cur->mem, selected_addr, val)) return;
    uint32_t written = selected_addr;
    uint32_t off = selected_addr - cur->mem.base_addr;
    if (edit_nibble == 0) {
        edit_nibble = 1;
        select(selected_addr);
    } else if (off + 1 < cur->mem.size) {
        edit_nibble = 0;
        move_selection(1, true);
    } else {
        edit_nibble = 0;
        select(selected_addr);
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "Wrote $%02X to $%04X", val, written);
    status_text(buf);
}

void HexEditorQt6::write_clicked() {
    if (!has_selection || !cur || cur->mem.read_only) return;
    uint8_t val;
    if (!hex_parse_value(value_entry->text().toLatin1().constData(), &val)) {
        status_text("Invalid hex value");
        return;
    }
    if (hex_write(&cur->mem, selected_addr, val)) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Wrote $%02X to $%04X", val, selected_addr);
        status_text(buf);
        cur->viewport()->update();
    }
}

void HexEditorQt6::goto_activated() {
    if (!cur) { status_text("No data to navigate"); return; }
    uint32_t addr;
    char msg[64];
    if (!hex_parse_goto(&cur->mem, goto_entry->text().toLatin1().constData(), &addr, msg, sizeof msg)) {
        status_text(msg);
        return;
    }
    edit_nibble = 0;
    QScrollBar *v = cur->verticalScrollBar();
    v->setValue(hex_line_of(&cur->mem, addr));     /* at the top, as GTK's */
    select(addr);
}

namespace {
class HexWindow : public QWidget {
public:
    explicit HexWindow(HexEditorQt6 *he_) : he(he_) {}
protected:
    void closeEvent(QCloseEvent *e) override {
        e->ignore();
        hex_editor_qt6_hide(he);
    }
private:
    HexEditorQt6 *he;
};
} // namespace

/* ── API (hex_editor.h) ──────────────────────────────────────────────────── */

extern "C" HexEditorQt6 *hex_editor_qt6_create(const HexRegion *regions, int n_regions) {
    if (!regions || n_regions <= 0 || n_regions > HEX_MAX_TABS) return nullptr;
    HexEditorQt6 *he = new HexEditorQt6;
    he->window = new HexWindow(he);
    char title[200];
    gemu_window_title(title, sizeof(title), "Hex Editor", false);
    he->window->setWindowTitle(QString::fromUtf8(title));
    he->window->resize(660, 520);

    QVBoxLayout *box = new QVBoxLayout(he->window);
    box->setContentsMargins(2, 2, 2, 2);
    box->setSpacing(2);
    he->tabs = new QTabWidget;
    box->addWidget(he->tabs, 1);
    for (int i = 0; i < n_regions; i++) {
        he->view[i] = new HexView(he, regions[i]);
        he->tabs->addTab(he->view[i], QString::fromUtf8(regions[i].label));
        he->n_tabs++;
    }

    /* Goto | Addr Value Write ... status */
    QHBoxLayout *bar = new QHBoxLayout;
    bar->setContentsMargins(4, 4, 4, 4);
    bar->setSpacing(4);
    QFontMetrics fm(he->window->font());
    auto chars = [&fm](QLineEdit *e, int n) {
        e->setFixedWidth(fm.horizontalAdvance(QLatin1Char('0')) * n + 16);
    };
    bar->addWidget(new QLabel(QStringLiteral("Goto:")));
    he->goto_entry = new QLineEdit;
    he->goto_entry->setPlaceholderText(QStringLiteral("hex addr"));
    chars(he->goto_entry, 8);
    bar->addWidget(he->goto_entry);
    QFrame *sep = new QFrame;
    sep->setFrameShape(QFrame::VLine);
    sep->setFrameShadow(QFrame::Sunken);
    bar->addWidget(sep);
    bar->addWidget(new QLabel(QStringLiteral("Addr:")));
    he->addr_entry = new QLineEdit;
    he->addr_entry->setReadOnly(true);
    chars(he->addr_entry, 6);
    bar->addWidget(he->addr_entry);
    bar->addWidget(new QLabel(QStringLiteral("Value:")));
    he->value_entry = new QLineEdit;
    he->value_entry->setPlaceholderText(QStringLiteral("00"));
    he->value_entry->setMaxLength(2);
    he->value_entry->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[0-9A-Fa-f]{0,2}")), he->value_entry));   /* hex digits only */
    chars(he->value_entry, 4);
    bar->addWidget(he->value_entry);
    he->write_btn = new QPushButton(QStringLiteral("Write"));
    he->write_btn->setEnabled(false);
    bar->addWidget(he->write_btn);
    bar->addStretch(1);
    he->status = new QLabel;
    bar->addWidget(he->status);
    box->addLayout(bar);

    QObject::connect(he->tabs, &QTabWidget::currentChanged, he->window, [he]() { he->update_cur_tab(); });
    QObject::connect(he->write_btn, &QPushButton::clicked, he->window, [he]() { he->write_clicked(); });
    QObject::connect(he->value_entry, &QLineEdit::returnPressed, he->window, [he]() { he->write_clicked(); });
    QObject::connect(he->goto_entry, &QLineEdit::returnPressed, he->window, [he]() { he->goto_activated(); });
    he->update_cur_tab();
    return he;
}

extern "C" void hex_editor_qt6_destroy(HexEditorQt6 *he) {
    if (!he) return;
    delete he->window;
    delete he;
}

extern "C" void hex_editor_qt6_show(HexEditorQt6 *he) {
    if (!he || he->window->isVisible()) return;
    for (int i = 0; i < he->n_tabs; i++) he->view[i]->update_scrollbars();
    he->window->show();
    he->window->raise();
    he->window->activateWindow();
}

extern "C" void hex_editor_qt6_hide(HexEditorQt6 *he) {
    if (he) he->window->hide();
}

extern "C" bool hex_editor_qt6_is_visible(const HexEditorQt6 *he) {
    return he && he->window->isVisible();
}

extern "C" void hex_editor_qt6_refresh(HexEditorQt6 *he) {
    if (!he || !he->window->isVisible()) return;
    /* ~15 Hz (every 4th frame), as GTK's: the memory in view, painted again */
    he->refresh_skip = (he->refresh_skip + 1) & 3;
    if (he->refresh_skip != 0 || !he->cur || !he->cur->mem.data) return;
    if (!he->cur->mem.read_only) he->cur->viewport()->update();
}

extern "C" void hex_editor_qt6_set_region(HexEditorQt6 *he, int index, uint8_t *data, size_t size,
                                          bool read_only) {
    if (!he || index < 0 || index >= he->n_tabs) return;
    HexView *v = he->view[index];
    v->mem.data = data;
    v->mem.size = size;
    v->mem.read_only = read_only;
    v->verticalScrollBar()->setValue(0);
    v->update_scrollbars();
    if (he->cur == v) he->update_cur_tab();     /* selection, Write button */
    v->viewport()->update();
}
#endif /* GEMU_QT6 */
