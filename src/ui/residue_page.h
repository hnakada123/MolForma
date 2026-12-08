// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/library.h"
#include "ui/property_page.h"
#include <functional>
class QComboBox;
class QLineEdit;
class QListWidget;
namespace mf {
// "残基" of the properties of "1 分子": PDB diagnostics/recognition, active-site cutout,
// peptide sequence building, terminal/residue edits, torsions and the residue list.
class ResiduePage : public PropertyPage {
    Q_OBJECT
  public:
    ResiduePage(EditorContext &editorContext, UiServices &uiContext,
                std::function<Template()> currentTemplate, QWidget *parent = nullptr);
    void refresh();
    QString chirality() const;
    QString nTerminus() const;
    QString cTerminus() const;
    ResidueId selectedResidue() const;
  signals:
    void openRequested();
    void downloadRequested();
    void reportRequested();
    void addTerminalRequested(mf::ResidueId rid, bool n);
    void fitRequested();
    void moved();

  private:
    std::function<Template()> currentTemplate;
    QLineEdit *sequenceInput = nullptr;
    QComboBox *chiralityBox = nullptr;
    QComboBox *aminoState = nullptr;
    QComboBox *nTerm = nullptr;
    QComboBox *cTerm = nullptr;
    QListWidget *residueList = nullptr;
};
} // namespace mf
