// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "ui/coordinate_model.h"
#include "ui/editor_context.h"
#include <QWidget>
#include <functional>
class QAction;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QTableView;
class QToolButton;
namespace mf {
class CoordinatesPanel : public QWidget {
    Q_OBJECT
  public:
    CoordinatesPanel(EditorContext &editorContext, UiServices &uiContext, WorkspaceActions &workspace,
                     QWidget *parent = nullptr);
    void refresh();
    void refreshSelection();
    // The table stands in place of the 3D view (the layout "表" of "1 分子"): it then shows the
    // measurement of the selection itself. Set by the molecular workspace before it lays the two out.
    void setViewHidden(bool hidden) {
        viewHidden = hidden;
    }
    // Shows the columns of the atom attributes (formal charge, unpaired electrons, atom name).
    void showAttributes();
    void previewStructure(const Document &structure);
    // Reads a structure file into a replacement candidate, asking what to read of PDB and mmCIF files.
    void importPath(const QString &path);
    void applyChromeStyle();
    // At least the height the bars need as wrapped at the current width, over a table of four rows.
    QSize minimumSizeHint() const override;
  signals:
    // What the table asks of the molecular workspace that composes it (MoleculePanel connects them).
    // "原子を並べ替え": "element", "residue" or "selected" (the selection first).
    void sortRequested(QString mode);
    // The table is to be seen: under the 3D view, unless it is shown already.
    void tableRequested();
    // The 3D view is to keep the structure in view (an atom was added).
    void fitRequested();

  protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    EditorContext &editorContext;
    UiServices &uiContext;
    WorkspaceActions &workspace;
    QTableView *table = nullptr;
    CoordinateModel *model = nullptr;
    QStackedWidget *tablePages = nullptr;
    QFrame *selectionBar = nullptr;
    QComboBox *units = nullptr;
    QLineEdit *filter = nullptr;
    QLabel *message = nullptr, *selectionHint = nullptr, *selectionTitle = nullptr, *moreAtoms = nullptr,
           *measurement = nullptr, *compareNote = nullptr, *count = nullptr;
    QList<QLabel *> chips;
    QList<QWidget *> selectionItems, candidateItems; // Shown with a selection, or with a candidate.
    QPushButton *attributes = nullptr, *exportButton = nullptr;
    QList<QAction *> exportActions; // Copy and save of the NWChem fragment, then of the XYZ.
    QToolButton *showAll = nullptr, *showChanged = nullptr;
    QList<QWidget *> editControls;
    QList<QAction *> editActions;
    bool busy = false, viewHidden = false;
    QPushButton *button(QLayout *layout, const QString &text, const QString &name, const QString &icon,
                        const std::function<void()> &action, bool editing = false);
    CoordinateUnit tableUnit() const;
    CoordinateUnit exportUnit() const;
    bool editable() const;
    void attempt(const std::function<void()> &action);
    void applyFilter();
    void refreshCount();
    void refreshSelectionBar();
    void refreshExport();
    void addAtom();
    void pasteXyz();
    void importFile();
    void exportText(bool xyz, bool save);
};
} // namespace mf
