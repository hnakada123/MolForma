// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/results.h"
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace mf {
class OrbitalLevels;

// 1-based NWChem orbital number computed directly from ResultData without reading table cells.
QString orbitalNumberText(const ResultData &data, int index);

// "軌道" tab of the result viewer: frontier level diagram, orbital table, MOLDEN isosurface options.
class ResultOrbitalsView : public QWidget {
    Q_OBJECT
  public:
    explicit ResultOrbitalsView(QWidget *parent = nullptr);
    void setResult(const ResultData &data, const QString &moldenFile, bool orbitalOnly);
    void updateState(const ResultData &data, bool ready, bool loading, int orbitalLoad);
    int currentRow() const;
    void selectRow(int index);
    void selectCell(int index);
    QString isovalueText() const;
    double isovalue(bool *ok) const;
    int gridDivisions() const;
    QString normalization() const;

  signals:
    void orbitalRequested(int index);
    void openMoldenRequested(int row);
    void optionsChanged();
    void selectionChanged();

  private:
    QString format;
    bool hasJobMolden = false;
    int selectedOrbital = -1;
    QLabel *orbitalSource = nullptr;
    QPushButton *openMolden = nullptr;
    OrbitalLevels *levels = nullptr;
    QTableWidget *orbitals = nullptr;
    QWidget *orbitalOptions = nullptr;
    QLineEdit *orbitalIso = nullptr;
    QSpinBox *orbitalGrid = nullptr;
    QComboBox *orbitalNorm = nullptr;
    QLabel *orbitalStatus = nullptr;
};
} // namespace mf
