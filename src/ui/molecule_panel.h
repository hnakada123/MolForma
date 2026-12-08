// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "ui/editor_context.h"
#include "ui/editor_tool.h"
#include "ui/molecule_view.h"
#include "ui/selection_controls.h"
#include <QHash>
#include <QWidget>
class QAction;
class QActionGroup;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QMenu;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QToolButton;
namespace mf {
class AttributesPage;
class CandidateControls;
class ChargePage;
class CoordinationPage;
class CoordinatesPanel;
class EditPage;
class PartPalette;
class PropertyPage;
class ResiduePage;
class SequenceTrack;
class TransformPage;
class ViewControls;

// Owns the molecular workspace as the composer of its parts: the 3D view with the tools and overlays,
// the selection, the layouts with the coordinate table (CoordinatesPanel), the palette with the user's
// parts (PartPalette), the six PropertyPage subclasses ("編集", "変形", "属性", "配位", "残基", "電荷")
// and the tool dialogs (molecule_dialogs.h).
// Document transactions stay in the application session, which this panel does not see: it reads the
// document and its candidate through the editor context and asks that for edits.
class MoleculePanel : public QWidget {
    Q_OBJECT
  public:
    MoleculePanel(EditorContext &editorContext, UiServices &uiContext, WorkspaceActions &workspace,
                  QWidget *parent = nullptr);
    MoleculeView *canvas() const {
        return view;
    }
    CoordinatesPanel *coordinatePanel() const {
        return coordinates;
    }
    const AtomIds &selection() const {
        return selected;
    }
    void setSelection(const AtomIds &ids);
    void pruneSelection(const Document &document);
    bool keepsSelection() const;
    void cancelGrowth();
    void savePreferences();
    void stopEditing();
    void refresh();
    void applyChromeStyle();
    void setWorkerRunning(bool running);
    void addEditActions(QMenu *menu);
    void addViewActions(QMenu *menu);
    // Shows "1 分子" with the table of the coordinates (under the 3D view, unless it is shown already).
    void showCoordinateTable();
    // Sorts the atoms: "element", "residue" or "selected" (the selection first).
    void sortAtoms(const QString &mode);
    void importSmiles(const QString &initial = {});
    void addFragmentFromSmiles(const QString &initial = {});
    void addFragmentFromFile();
    void loadPartFile(const QString &path);
    void showReport();
    void compareDialog();
    void zMatrixDialog();
    void symmetryDialog();
    void solvationDialog();
  signals:
    void openRequested();
    void downloadRequested();

  private:
    EditorContext &editorContext;
    UiServices &uiContext;
    WorkspaceActions &workspace;
    AtomIds selected;
    QVector<AtomIds> monitors;
    MoleculeView *view = nullptr;
    CoordinatesPanel *coordinates = nullptr;
    QWidget *propertyColumn = nullptr;
    QButtonGroup *toolGroup = nullptr; // The editing tools in the rail at the left of "1 分子".
    QComboBox *toolBondKind = nullptr; // In the option bar of the bond and place tools; mirrors editPage's.
    QButtonGroup *unitGroup = nullptr; // Selection unit.
    // The pages at the right of "1 分子"; segments above them switch the hidden tab bar.
    QTabWidget *properties = nullptr;
    QButtonGroup *propertyGroup = nullptr;
    QList<PropertyPage *> propertyPages; // In the order of their tabs.
    EditPage *editPage = nullptr;
    TransformPage *transformPage = nullptr;
    AttributesPage *attributesPage = nullptr;
    CoordinationPage *coordinationPage = nullptr;
    ResiduePage *residuePage = nullptr;
    ChargePage *chargePage = nullptr;
    ViewControls *viewControls = nullptr;
    QLabel *measurement = nullptr, *mouseHint = nullptr, *measureTitle = nullptr, *dimensionLabel = nullptr,
           *toolPart = nullptr;
    QCheckBox *toolDeleteTerminate = nullptr;  // In the option bar of the delete tool; mirrors editPage's.
    QDoubleSpinBox *toolChargeValue = nullptr; // The point-charge tool's charge; mirrors chargePage's.
    CandidateControls *banner = nullptr;
    // Above the 3D view: the options of the current tool, or the candidate in their place.
    QStackedWidget *topRow = nullptr;
    QSplitter *moleculeSplit = nullptr;         // The 3D view over the coordinate table.
    QComboBox *moleculeLayout = nullptr;        // "view", "both" or "table", behind the segments under them.
    PartPalette *partPalette = nullptr;         // The palette of parts, folded with
    QToolButton *paletteToggle = nullptr;       // "パレット" at the bottom of the tool rail.
    QHash<QString, QWidget *> toolOptionGroups; // Option bar groups by object name.
    SequenceTrack *sequence = nullptr;          // The residues between the options and the 3D view.
    QWidget *measureCard = nullptr;
    QAction *showHydrogens = nullptr, *showIndices = nullptr;
    QActionGroup *labelModes = nullptr;
    QCheckBox *autoH = nullptr, *keepTool = nullptr;
    QPushButton *cancelWorkerButton = nullptr;
    QDoubleSpinBox *dimension = nullptr;
    ResidueId growthResidue;
    bool growthN = false;
    int ligandCandidate = 0; // The candidate serial of the ligand proposed last (proposeLigand).
    // The parts of the workspace, built once by the constructor in this order.
    QWidget *buildToolRail();
    QWidget *buildCenter(); // The options or the candidate, the sequence, the 3D view over the table.
    QWidget *buildOptionBar();
    QWidget *buildViewArea();
    QWidget *buildHintBar();
    QWidget *buildPropertyColumn();
    void buildPropertyPages();
    void buildViewActions();
    void connectTools();
    void connectView();
    // The controls outside the pages that need atoms selected (the measurement over the view).
    SelectionControls selectionControls;
    void refreshSelectionControls();
    // Delete, the bond-order keys and similar: a missing selection is a hint, not an error dialog.
    bool hasSelection(int count = 0);
    void showProperties(const QString &title);
    AtomIds requireSelection(int count = 0) const;
    // The palette's part was chosen: takes the tool that places it and shows the page of its options.
    void paletteChosen(const PaletteEntry &entry);
    void place(AtomId atom, const Vec &position);
    void atomClicked(AtomId id, Qt::KeyboardModifiers modifiers);
    AtomIds expandedSelection(const AtomIds &ids) const;
    void applyMoleculeLayout();
    QString selectionUnit() const;
    void showPalette(bool show);
    void refreshSelection();
    void contextMenu(const QPoint &p, AtomId id);
    void selectNumbers();
    void deleteAtoms(const AtomIds &ids);
    // The edits that the tools, buttons, keys and menus share, with the options of the panel.
    void bondAtoms(AtomId a, AtomId b, const QString &kind);
    void replaceElements(const AtomIds &ids, const QString &symbol);
    // A ligand placed as a candidate; clicking the sites for the next one confirms it.
    void proposeLigand(AtomId center, const QList<int> &sites, const Template &t, double twist = 0);
    void selectAll();
    void copySelection();
    void pasteFragment();
    EditorTool tool() const;
    void setTool(EditorTool tool);
    void refreshToolHint();
    void addAmino(ResidueId rid, bool n);
};
} // namespace mf
