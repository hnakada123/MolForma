// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/result_summary.h"
#include "results/results.h"
#include <QVector>
#include <QWidget>

class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QPalette;
class QTableWidget;

namespace mf {
class ChartView;
class UiServices;

// "振動" tab of the result viewer: mode summary, broadened IR spectrum, mode table with intensity bars,
// and rigid-body filter.
class ResultVibrationsView : public QWidget {
    Q_OBJECT
  public:
    ResultVibrationsView(UiServices &uiContext, QWidget *parent = nullptr);
    void setResult(const ResultData &data, const QPalette &palette, int selectedMode);
    void setSelectedMode(int mode, bool syncTable = true);
    void refreshSpectrum(const ResultData &data, int selectedMode);
    const QVector<ResultModeKind> &kinds() const {
        return modeKinds;
    }

  signals:
    void modeCurrentChanged(int row);
    void modeActivated(int row);
    void widthChanged();

  private:
    QLabel *modeSummary = nullptr;
    QDoubleSpinBox *irWidth = nullptr;
    ChartView *irSpectrum = nullptr;
    QTableWidget *modes = nullptr;
    QCheckBox *showRigid = nullptr;
    QVector<ResultModeKind> modeKinds;
    QVector<int> irModes;
};
} // namespace mf
