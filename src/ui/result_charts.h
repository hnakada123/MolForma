// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/results.h"
#include <QColor>
#include <QPointF>
#include <QRectF>
#include <QVector>
#include <QWidget>
#include <functional>
#include <optional>

namespace mf {
// The name of an orbital by its place among the occupied or empty orbitals of its spin: "HOMO",
// "HOMO−2", "LUMO", "LUMO+1", …
QString frontierName(const QVector<ResultOrbital> &orbitals, int index);
// The color of a series, taken from the palette when it is drawn, so that it follows the theme.
enum class ChartTone { Accent, Second, Contrast, Muted, Text };
struct ChartSeries {
    QString name;
    QVector<QPointF> points;
    ChartTone tone = ChartTone::Accent;
    bool sticks = false; // Vertical lines from zero (stick spectra) instead of a polyline.
};
// Small QPainter chart for result summaries: optimization convergence and broadened spectra.
// Colors for text and grid follow the widget palette, so light and dark themes both work.
class ChartView : public QWidget {
    Q_OBJECT
  public:
    explicit ChartView(QWidget *parent = nullptr);
    // levels are horizontal reference lines (e.g. convergence thresholds) with labels.
    void setChart(const QString &title, const QString &xLabel, const QString &yLabel,
                  const QVector<ChartSeries> &series, bool logY = false,
                  const QVector<QPair<QString, double>> &levels = {});
    void clear();
    const QVector<ChartSeries> &seriesData() const {
        return series;
    }
    // Larger x on the left, as IR spectra are drawn in wavenumbers.
    void setReversedX(bool on);
    void setXRange(double minimum, double maximum);
    // One stick drawn thicker in the accent color (series and point index; -1 for none).
    void setSelectedStick(int series, int index);
    // A context menu entry that saves the chart as a figure through `save`, which asks for the place.
    void setExport(std::function<void()> save) {
        exporter = std::move(save);
    }
    QSize sizeHint() const override {
        return {420, 220};
    }
    QSize minimumSizeHint() const override {
        return {240, 140};
    }

  signals:
    // A click near a stick of a stick series.
    void stickClicked(int series, int index);

  protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

  private:
    std::function<void()> exporter;
    QString title, xLabel, yLabel;
    QVector<ChartSeries> series;
    QVector<QPair<QString, double>> levels;
    bool logY = false, reversed = false;
    int selectedSeries = -1, selectedIndex = -1;
    // The x mapping of the last paint, for clicks.
    QRectF plot;
    double x0 = 0, x1 = 1;
    std::optional<QPair<double, double>> range;
    double screenX(double x) const;
    QColor color(ChartTone tone) const;
};

// A two-dimensional scan as a map: each grid point a cell colored by its value (low dark, high light),
// with the coordinates on the axes and a color bar; a click chooses a point.
class ScanMap : public QWidget {
    Q_OBJECT
  public:
    struct Point {
        double x = 0, y = 0, value = 0;
        int row = -1; // What a click on it chooses (a row of the path table).
    };
    explicit ScanMap(QWidget *parent = nullptr);
    void setMap(const QString &title, const QString &xLabel, const QString &yLabel, const QString &unit,
                const QVector<Point> &points);
    void clear();
    void setSelected(int row);
    void setExport(std::function<void()> save) {
        exporter = std::move(save);
    }
    QSize sizeHint() const override {
        return {420, 300};
    }
    QSize minimumSizeHint() const override {
        return {240, 180};
    }

  signals:
    void pointClicked(int row);

  protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

  private:
    std::function<void()> exporter;
    QString title, xLabel, yLabel, unit;
    QVector<Point> points;
    QVector<QPair<int, int>> gridCoords; // Precomputed (column, line) index for each point.
    QVector<double> xs, ys;              // The distinct coordinates of the grid, in order.
    int selected = -1;
    QRectF plot; // Of the last paint, for clicks.
    QRectF cell(int column, int line) const;
};

// The frames of a structure list as a track to click or drag along, with the energy of each frame
// drawn above it where the result knows it (scan and IRC points).
class FrameTimeline : public QWidget {
    Q_OBJECT
  public:
    explicit FrameTimeline(QWidget *parent = nullptr);
    // energies: one per frame, NaN where unknown.
    void setFrames(int count, const QVector<double> &energies = {});
    void setCurrent(int index);
    QSize sizeHint() const override {
        return {240, 36};
    }
    QSize minimumSizeHint() const override {
        return {100, 30};
    }

  signals:
    void frameSelected(int index);

  protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

  private:
    QRectF track() const;
    double xOf(int index) const;
    void pick(double x);
    int count = 0, now = -1;
    QVector<double> energies;
};

// The energy levels of the orbitals around HOMO and LUMO, one column per spin: occupied levels
// filled with their electrons, empty ones as outlines, degenerate levels side by side.
class OrbitalLevels : public QWidget {
    Q_OBJECT
  public:
    explicit OrbitalLevels(QWidget *parent = nullptr);
    void setOrbitals(const QVector<ResultOrbital> &orbitals, int selected);
    void setSelected(int index);
    QSize sizeHint() const override {
        return {240, 360};
    }
    QSize minimumSizeHint() const override {
        return {190, 220};
    }

  signals:
    void orbitalClicked(int index);

  protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    bool event(QEvent *event) override;

  private:
    int levelAt(const QPointF &position) const;
    QVector<ResultOrbital> orbitals;
    QStringList spins;
    QVector<int> spinHomo, spinLumo;
    QVector<int> shown; // Indices of the orbitals in the window around the frontier orbitals.
    int below = 0, above = 0, selected = -1;
    QVector<std::pair<int, QRectF>> bars; // Orbital index and bar of the last paint, for clicks.
};
} // namespace mf
