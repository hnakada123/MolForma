// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QColor>
#include <QPlainTextEdit>
#include <QSet>
#include <utility>
class QPalette;
namespace mf {
// Read-only NWChem input viewer with a line-number gutter (so copied or saved input never
// contains line numbers) and margin bars marking lines from advanced settings or additional input.
class InputEditor : public QPlainTextEdit {
    Q_OBJECT
  public:
    explicit InputEditor(QWidget *parent = nullptr);
    QSet<int> advanced, extra;
    // A tint behind the lines of a block (from 0), stronger on the cursor's line. Only the lines in
    // view carry it, as a geometry block can have thousands; scrolling and resizing renew them.
    void markBlock(int first, int count);
    void updateMarks();
    static QColor advancedMark(const QPalette &palette);
    static QColor extraMark(const QPalette &palette);

  protected:
    void resizeEvent(QResizeEvent *event) override;

  private:
    class Gutter;
    Gutter *gutter = nullptr;
    std::pair<int, int> marked{0, 0};
    int gutterWidth() const;
    void paintNumbers(QPaintEvent *event);
    void updateGutter();
};
} // namespace mf
