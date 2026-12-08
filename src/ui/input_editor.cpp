// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/input_editor.h"
#include "ui/input_highlighter.h"
#include "ui/theme.h"
#include <QFontDatabase>
#include <QPainter>
#include <QTextBlock>
#include <algorithm>

namespace mf {
class InputEditor::Gutter : public QWidget {
  public:
    explicit Gutter(InputEditor *owner) : QWidget(owner), editor(owner) {}

  protected:
    void paintEvent(QPaintEvent *event) override {
        editor->paintNumbers(event);
    }

  private:
    InputEditor *editor;
};

QColor InputEditor::advancedMark(const QPalette &palette) {
    return accentColor(palette, "#8250df", "#b392f0");
}

QColor InputEditor::extraMark(const QPalette &palette) {
    return accentColor(palette, "#d97706", "#f0b35a");
}

InputEditor::InputEditor(QWidget *parent) : QPlainTextEdit(parent), gutter(new Gutter(this)) {
    setReadOnly(true);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    setFrameShape(QFrame::NoFrame);
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this] { updateGutter(); });
    connect(this, &QPlainTextEdit::updateRequest, gutter, [this](const QRect &, int dy) {
        gutter->update();
        if (dy)
            updateMarks();
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, gutter, [this] { gutter->update(); });
    highlightInput(document());
    updateGutter();
}

int InputEditor::gutterWidth() const {
    return 22 + fontMetrics().horizontalAdvance('9') * QString::number(blockCount()).size();
}

void InputEditor::paintNumbers(QPaintEvent *event) {
    QPainter painter(gutter);
    const ChromeColors c(palette());
    painter.fillRect(event->rect(), c.window);
    const int current = textCursor().blockNumber();
    auto block = firstVisibleBlock();
    while (block.isValid()) {
        const auto geometry = blockBoundingGeometry(block).translated(contentOffset());
        if (geometry.top() > event->rect().bottom())
            break;
        const int line = block.blockNumber();
        if (block.isVisible()) {
            const QColor mark = advanced.contains(line) ? advancedMark(palette())
                                : extra.contains(line)  ? extraMark(palette())
                                                        : QColor();
            if (mark.isValid())
                painter.fillRect(QRectF(0, geometry.top(), 3, geometry.height()), mark);
            auto font = this->font();
            font.setBold(line == current);
            painter.setFont(font);
            painter.setPen(line == current ? c.accentText : c.muted);
            painter.drawText(0, qRound(geometry.top()), gutter->width() - 8, fontMetrics().height(),
                             Qt::AlignRight, QString::number(line + 1));
        }
        block = block.next();
    }
}

void InputEditor::updateGutter() {
    setViewportMargins(gutterWidth(), 0, 0, 0);
    const auto area = contentsRect();
    gutter->setGeometry(area.left(), area.top(), gutterWidth(), area.height());
    gutter->update();
}

void InputEditor::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    updateGutter();
    updateMarks();
}

void InputEditor::markBlock(int first, int count) {
    marked = {first, count};
    updateMarks();
}

void InputEditor::updateMarks() {
    QList<QTextEdit::ExtraSelection> selections;
    auto color = ChromeColors(palette()).accent;
    const int top = firstVisibleBlock().blockNumber();
    const int shown = viewport()->height() / std::max(1, fontMetrics().lineSpacing()) + 2;
    for (int line = std::max(marked.first, top); line < std::min(marked.first + marked.second, top + shown);
         ++line) {
        QTextEdit::ExtraSelection s;
        s.cursor = QTextCursor(document()->findBlockByNumber(line));
        color.setAlpha(line == textCursor().blockNumber() ? 46 : 20);
        s.format.setBackground(color);
        s.format.setProperty(QTextFormat::FullWidthSelection, true);
        selections << s;
    }
    setExtraSelections(selections);
}
} // namespace mf
