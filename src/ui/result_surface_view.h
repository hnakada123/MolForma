// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/results.h"
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QSlider;

namespace mf {
// "CUBE / 等値面" tab of the result viewer: isovalue, dataset choice, CUBE combination,
// positive/negative lobe visibility and opacity.
class ResultSurfaceView : public QWidget {
    Q_OBJECT
  public:
    explicit ResultSurfaceView(QWidget *parent = nullptr);
    void setResult(const ResultData &data);
    void setCubeControlsEnabled(bool enabled);
    double isovalue(bool *ok) const;

  signals:
    void applyIsoRequested(double isovalue, int dataset);
    void combineCubesRequested();
    void surfaceStyleChanged(bool positive, bool negative, int opacity);
    void errorOccurred(QString message);

  private:
    QLineEdit *isovalueEdit = nullptr;
    QComboBox *dataset = nullptr;
    QPushButton *applyIso = nullptr;
    QPushButton *combineCube = nullptr;
    QCheckBox *positive = nullptr;
    QCheckBox *negative = nullptr;
    QSlider *opacity = nullptr;
};
} // namespace mf
