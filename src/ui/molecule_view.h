// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "results/results.h"
#include "ui/editor_tool.h"
#include "ui/figure_export.h"
#include <QHash>
#include <QPointF>
#include <QTimer>
#include <QVariant>
#include <QWidget>
#include <optional>
class QLabel;
class QPainter;
namespace mf {
class VtkMoleculeRenderer;
// How a 3D view is to draw: with VTK where this computer can (OpenGL 3.2, a windowed platform), or
// always with QPainter. The user's choice is a preference ("view/renderer") that whoever makes a view
// passes on; the view reads none itself.
enum class RendererChoice { Automatic, Painter };
// The choice a stored preference stands for ("painter"; anything else is automatic).
RendererChoice rendererChoice(const QVariant &stored);
class MoleculeView : public QWidget {
    Q_OBJECT
  public:
    // MOLFORMA_RENDERER=painter in the environment forces QPainter whatever the choice.
    explicit MoleculeView(RendererChoice choice = RendererChoice::Automatic, QWidget *parent = nullptr);
    static void configureDefaultSurfaceFormat();
    QString rendererName() const;
    void setDocument(const Document &d);
    void setSelection(const AtomIds &ids);
    void setSurface(const QVector<SurfaceTriangle> &triangles, const QVector<QColor> &colors = {});
    void setOverlayLines(const QVector<std::pair<Vec, Vec>> &lines) {
        overlayLines = lines;
        scheduleOverlay();
    }
    void setSurfaceStyle(bool positive, bool negative, int opacity);
    // Arrows drawn over the molecule: (origin, vector) in Å, e.g. normal-mode displacements.
    void setArrows(const QVector<std::pair<Vec, Vec>> &list) {
        arrows = list;
        scheduleOverlay();
    }
    // Renders pending changes at once, so the widget can be grabbed as an image.
    void renderNow();
    // A picture of the view `scale` times its size, as a figure: what it shows without the marks of
    // editing (selection, candidate changes, empty coordination sites, terminus handles), on the chosen
    // background. VTK renders it in tiles of the view's size.
    QImage renderImage(int scale, ImageBackground background);
    // "ball_and_stick" (default), "stick", "spacefill", "wireframe" or "backbone": the polymer residues
    // as a line through their Cα atoms (P of nucleotides), the other atoms as balls and sticks.
    void setStyle(const QString &style);
    QString style() const {
        return displayStyle;
    }
    // Atoms left out of the picture (view only; they stay in the molecule and calculations).
    void setHidden(const QSet<AtomId> &ids);
    const QSet<AtomId> &hiddenAtoms() const {
        return hidden;
    }
    // Measurements kept on screen: 2–4 ordered atom IDs each, drawn with their current value.
    void setMonitors(const QVector<AtomIds> &list) {
        monitors = list;
        scheduleOverlay();
    }
    QVector<AtomIds> monitorList() const {
        return monitors;
    }
    void setHydrogenBonds(bool on);
    // Hydrogen bonds X–H···Y (X, Y = N, O, F) found by distance and angle in the shown molecule.
    QVector<std::pair<AtomId, AtomId>> hydrogenBonds() const {
        return hbonds;
    }
    void setEmptyMessage(const QString &message) {
        emptyMessage = message;
        scheduleRender();
    }
    AtomIds selection() const {
        return selected;
    }
    const Document &documentRef() const {
        return doc;
    }
    Document documentCopy() const {
        return doc;
    }
    void fit();
    // After an edit: fits only when part of the molecule left the picture, so the camera does not
    // move atoms away from under the cursor.
    void keepInView();
    void viewFrom(int axis);
    // Absolute orientation from the rotation sliders: Rz(roll)·Rx(pitch)·Ry(yaw), in degrees.
    void setAngles(double yaw, double pitch, double roll);
    // The current orientation as (yaw, pitch, roll) for the sliders; pitch is within ±90°.
    Vec angles() const;
    // Which atoms carry element/number labels: "all", "heavy" (no hydrogens), "selection" or "none".
    // Overlapping labels are left out, front atoms and selected atoms first.
    void setLabelMode(const QString &mode) {
        labelMode = mode;
        scheduleOverlay();
    }
    QString labels() const {
        return labelMode;
    }
    // Candidate changes: atoms that would be removed (drawn at their old place), added or moved.
    void setChanges(const QVector<std::pair<Vec, QString>> &removed, const QSet<AtomId> &added,
                    const QSet<AtomId> &moved) {
        removedAtoms = removed;
        addedAtoms = added;
        movedAtoms = moved;
        scheduleOverlay();
    }
    void setTool(EditorTool t) {
        tool = t;
    }
    // The atoms a drag with the move tool carries along (set when dragStarted is emitted).
    void setDragAtoms(const AtomIds &ids) {
        dragAtoms = QSet<AtomId>(ids.begin(), ids.end());
    }
    void setShowHydrogens(bool value) {
        showHydrogens = value;
        moleculeDirty = true;
        scheduleRender();
    }
    void setShowIndices(bool value) {
        showIndices = value;
        scheduleOverlay();
    }
    // "element" (default), "residue" (a hue for each residue), "chain" (the polymer residues in a color of
    // their chain, other atoms by element) or "uniform" (every atom in uniformColor).
    void setColorMode(const QString &mode) {
        colorMode = mode;
        refreshColors();
        scheduleRender();
    }
    void setUniformColor(const QColor &color) {
        uniformColor = color;
        refreshColors();
        scheduleRender();
    }
    QColor atomColor(AtomId id) const {
        return atomColors.value(doc.indexOf(id));
    }
    // The line of the backbone style: pairs of atom indices.
    const QVector<std::pair<int, int>> &traceSegments() const {
        return trace;
    }
    void setDepth(double value) {
        depth = value;
    }
    void setAminoHandles(bool value) {
        aminoHandles = value;
        scheduleOverlay();
    }
    QPointF atomScreenPosition(AtomId id) const;
    Vec worldPosition(const QPointF &p) const;
    // The handles to click beside the molecule, where they are in the view now: the free sites of the
    // coordination centers (site >= 0, center = the center's atom ID) and, while an amino acid is placed,
    // the termini of the residues (site < 0, residue = residue ID).
    struct Marker {
        QPointF point;
        AtomId center;
        ResidueId residue;
        int site = -1;
        bool n = false;
    };
    QVector<Marker> markerList() const;
    QSize minimumSizeHint() const override {
        return {280, 240};
    }
  signals:
    // The user rotated the view with the mouse or a +X/+Y/+Z button (not from setAngles).
    void orientationChanged();
    void atomClicked(mf::AtomId id, Qt::KeyboardModifiers modifiers);
    void blankClicked(mf::Vec position);
    void bondClicked(mf::AtomId a, mf::AtomId b);
    void siteClicked(mf::AtomId center, int site);
    void terminusClicked(mf::ResidueId residue, bool nTerminal);
    // Move tool: a drag starts on this atom (the receiver answers with setDragAtoms), then ends.
    void dragStarted(mf::AtomId id);
    void atomDragged(mf::AtomId id, mf::Vec delta);
    void rectangleSelected(mf::AtomIds ids, bool append);
    void templateDropped(QString key, mf::AtomId atom, mf::Vec position, mf::AtomId center, int site,
                         mf::ResidueId residue, bool nTerminal);
    void contextRequested(QPoint globalPosition, mf::AtomId atom);
    void shortcut(int key);

  protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void showEvent(QShowEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;

  private:
    Document doc;
    AtomIds selected;
    QSet<AtomId> selectedIds; // The same atoms, for lookups while drawing.
    EditorTool tool = EditorTool::Select;
    QString colorMode = "element";
    QColor uniformColor = Qt::gray;
    Vec center = Vec::Zero();
    double scale = 65, depth = 0;
    Mat orientation = Mat::Identity(); // Camera rotation; mouse drags turn it about screen axes.
    QString labelMode = "all";
    QVector<std::pair<Vec, QString>> removedAtoms;
    QSet<AtomId> addedAtoms, movedAtoms;
    QPointF pan, press, last;
    AtomId pressedAtom;
    QSet<AtomId> dragAtoms;
    std::optional<Document> dragOrigin; // The document before a move-tool drag shown in progress.
    bool showHydrogens = true, showIndices = true, aminoHandles = false, dragging = false, boxing = false;
    Qt::MouseButton pressedButton = Qt::NoButton;
    Qt::KeyboardModifiers pressModifiers;
    QVector<SurfaceTriangle> surface;
    QVector<QColor> surfaceColors;
    QVector<std::pair<Vec, Vec>> overlayLines;
    QVector<std::pair<Vec, Vec>> arrows;
    QString displayStyle = "ball_and_stick";
    QSet<AtomId> hidden;
    QVector<AtomIds> monitors;
    bool showHydrogenBonds = false;
    // Painting a figure (renderImage): its background, and no marks of editing.
    bool figure = false;
    ImageBackground figureBackground = ImageBackground::Screen;
    QVector<std::pair<AtomId, AtomId>> hbonds; // (hydrogen, acceptor)
    void findHydrogenBonds();
    // The atoms of polymer residues that the backbone style leaves out, its line and the atoms it runs
    // through.
    QSet<AtomId> traced;
    QVector<std::pair<int, int>> trace;
    QVector<bool> traceNodes;
    void indexTrace();
    bool shown(const Atom &a) const {
        return !hidden.contains(a.id) && !traced.contains(a.id);
    }
    double atomRadius(int atom) const;
    double sphereRadius(int atom) const; // 0: the style draws no sphere for the atom.
    bool positiveSurface = true, negativeSurface = true;
    int surfaceOpacity = 150;
    QString emptyMessage;
    VtkMoleculeRenderer *renderer = nullptr;
    QWidget *overlay = nullptr;
    QLabel *rendererStatus = nullptr;
    bool fallback = false;   // VTK could not be used here (OpenGL), so QPainter draws instead.
    bool fitPending = false; // fit() ran while hidden; repeat it once the view has its size.
    QTimer renderTimer;
    bool moleculeDirty = true, surfaceDirty = true;
    bool positionsDirty = false; // Only atom positions changed since the scene was built.
    QVector<QColor> atomColors;
    QVector<std::pair<int, int>> bondEnds; // The atom indices of each bond (−1: no such atom).
    QVector<bool> bondedAtoms;             // Wireframe draws atoms only where no bond line shows them.
    QVector<double> vdwRadii;              // Van der Waals radii (Å), for the spacefill style.
    QVector<int> dragMoving;               // The atoms a move-tool drag carries, by index.
    bool dragFixed = false;                // The drag includes a fixed atom, so nothing moves.
    void indexAtoms();
    void scheduleRender();
    void scheduleOverlay();
    void renderScene();
    void refreshColors();
    void updateRendererStatus();
    void paintContents(QPainter &painter, bool overlayOnly);
    Mat camera() const;
    QPointF project(const Vec &p) const;
    AtomId hitAtom(const QPointF &p) const;
    const Bond *hitBond(const QPointF &p) const;
    std::optional<Marker> hitMarker(const QPointF &p) const;
};
} // namespace mf
Q_DECLARE_METATYPE(mf::Vec)
