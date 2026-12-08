// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/library.h"
#include "ui/property_page.h"
#include <QList>
#include <functional>
class QComboBox;
class QDoubleSpinBox;
class QLineEdit;
class QSpinBox;
namespace mf {
// "配位" of the properties of "1 分子": coordination geometry, bond distance, oxidation state,
// ligand site numbers and site placement/swapping/direction controls.
class CoordinationPage : public PropertyPage {
    Q_OBJECT
  public:
    CoordinationPage(EditorContext &editorContext, UiServices &uiContext,
                     std::function<Template()> currentTemplate, std::function<double()> twistAngle,
                     QWidget *parent = nullptr);
    QString geometry() const;
    double bondDistance() const;
    int oxidationState() const;
    QList<int> sites() const;
    void setSitesText(const QString &text);
    AtomId selectedCenter() const;
    PartId selectedPart() const;
  signals:
    void ligandPaletteRequested();
    void proposeLigandRequested(mf::AtomId center, const QList<int> &sites, const mf::Template &t,
                                double twist);

  private:
    std::function<Template()> currentTemplate;
    std::function<double()> twistAngle;
    QComboBox *geometryBox = nullptr;
    QDoubleSpinBox *distance = nullptr;
    QSpinBox *oxidation = nullptr;
    QLineEdit *siteInput = nullptr;
};
} // namespace mf
