// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/coordinates.h"
#include "ui/property_page.h"
#include <QColor>
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
namespace mf {
class SettingsCard;
// "編集" of the properties of "1 分子": the pending candidate summary, the selection card,
// element / color / single-atom position fields and placement / bond options shared with the
// toolbar of the molecular workspace.
class EditPage : public PropertyPage {
    Q_OBJECT
  public:
    EditPage(EditorContext &editorContext, UiServices &uiContext, QWidget *parent = nullptr);
    void refresh(const AtomChanges &changes);
    void refreshSelection();
    void setPositionVisible(bool visible);
    void applyChromeStyle();
    bool keepsSelection() const;
    bool terminatesOnDelete() const;
    QCheckBox *deleteTerminateCheck() const {
        return deleteTerminate;
    }
    QComboBox *elementSelector() const {
        return elementBox;
    }
    QString selectedElement() const;
    void setSelectedElement(const QString &symbol);
    QComboBox *bondKindBox() const {
        return bondKind;
    }
    QString selectedBondKind() const;
    QColor uniformColor() const;
  signals:
    void deleteRequested(const mf::AtomIds &ids);
    void replaceElementsRequested(const mf::AtomIds &ids, const QString &symbol);
    void bondAtomsRequested(mf::AtomId a, mf::AtomId b, const QString &kind);
    void colorModeChanged(const QString &mode);
    void uniformColorChanged(const QColor &color);
    void depthChanged(double depth);
    void moved();

  private:
    QFrame *candidateCard = nullptr;
    QLabel *candidateChanges = nullptr;
    QLabel *selectionTitle = nullptr;
    QLabel *selectionList = nullptr;
    QCheckBox *keepSelection = nullptr;
    QCheckBox *deleteTerminate = nullptr;
    QComboBox *elementBox = nullptr;
    QComboBox *bondKind = nullptr;
    SettingsCard *positionCard = nullptr;
    QDoubleSpinBox *positionFields[3]{};
    QColor currentUniformColor;
};
} // namespace mf
