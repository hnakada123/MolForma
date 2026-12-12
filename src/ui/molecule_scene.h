// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/cartoon.h"
#include "model/document.h"
#include "results/results.h"
#include "ui/molecule_style.h"
#include <QColor>
#include <QSet>
#include <QString>
#include <QVector>
#include <optional>
#include <utility>

namespace mf {
enum class SceneChange { None, OverlayOnly, PositionsOnly, TopologyChanged };

// Retained molecular scene state shared between MoleculeView, MoleculePainter and VtkMoleculeRenderer.
// Computes visibility, atom colors, bond endpoints, backbone trace, hydrogen bonds and VTK draw lists
// once per change, and supports non-destructive move-drag preview offsets without mutating `doc`.
class MoleculeScene {
  public:
    struct DrawnBond {
        int a = -1;
        int b = -1;
        const BondStyle *style = nullptr;
    };

    const Document &document() const {
        return doc;
    }
    // Document reflecting any active non-destructive drag preview (materialized lazily).
    const Document &displayedDocument() const;
    const QString &style() const {
        return displayStyle;
    }
    const QString &colorModeName() const {
        return colorMode;
    }
    bool hydrogensShown() const {
        return showHydrogens;
    }
    bool darkBackground() const {
        return darkBg;
    }
    const CartoonMesh &cartoonMesh() const {
        return cartoon;
    }
    const QVector<QColor> &cartoonVertexColors() const {
        return cartoonColors;
    }
    quint64 cartoonBuildCount() const {
        return cartoonBuilds;
    }
    const QSet<AtomId> &hiddenAtoms() const {
        return hidden;
    }
    const QVector<std::pair<AtomId, AtomId>> &hydrogenBonds() const {
        return hbonds;
    }
    const QVector<std::pair<int, int>> &traceSegments() const {
        return trace;
    }
    const QVector<bool> &traceNodeFlags() const {
        return traceNodes;
    }
    const QVector<QColor> &colors() const {
        return atomColors;
    }
    QColor atomColor(AtomId id) const {
        return atomColors.value(doc.indexOf(id));
    }
    const QVector<std::pair<int, int>> &bondIndices() const {
        return bondEnds;
    }
    const QVector<double> &vdw() const {
        return vdwRadii;
    }
    const QVector<int> &visibleSphereAtoms() const {
        return visibleAtoms;
    }
    const QVector<AtomSize> &visibleSphereSizes() const {
        return atomSizes;
    }
    const QVector<DrawnBond> &renderBonds() const {
        return drawnBonds;
    }
    const QVector<SurfaceTriangle> &surfaceTriangles() const {
        return surface;
    }
    const QVector<QColor> &surfaceTriangleColors() const {
        return surfaceColors;
    }
    bool showPositiveSurface() const {
        return positiveSurface;
    }
    bool showNegativeSurface() const {
        return negativeSurface;
    }
    int surfaceAlpha() const {
        return surfaceOpacity;
    }
    bool isEmpty() const {
        return doc.isEmpty() && surface.isEmpty() && doc.pointCharges().isEmpty();
    }
    bool shown(const Atom &a) const {
        return !hidden.contains(a.id) && !traced.contains(a.id);
    }
    bool traceSegmentVisible(int ai, int bi) const {
        if (ai < 0 || bi < 0 || ai >= doc.atomCount() || bi >= doc.atomCount())
            return false;
        return !hidden.contains(doc.atomAt(ai).id) && !hidden.contains(doc.atomAt(bi).id);
    }
    // World position of atom `index` including any active non-destructive move-drag preview delta.
    Vec atomPosition(int index) const {
        const Vec &base = doc.atomAt(index).position;
        return dragPreviewActive && dragMask.value(index) ? base + dragDelta : base;
    }
    double sphereRadius(int atom, double scale) const;
    double atomRadius(int atom, double scale) const;
    QVector<Vec> fitTargets() const;
    quint64 topologyBuildCount() const {
        return topologyBuilds;
    }

    SceneChange setDocument(const Document &d, AtomIds &selected, QSet<AtomId> &selectedIds,
                            QVector<AtomIds> &monitors);
    void setStyle(const QString &style);
    void setDarkBackground(bool on) {
        darkBg = on;
    }
    void setHidden(const QSet<AtomId> &ids, AtomIds &selected, QSet<AtomId> &selectedIds);
    void setShowHydrogens(bool value);
    void setHydrogenBonds(bool on);
    void setColorMode(const QString &mode);
    void setUniformColor(const QColor &color);
    // Returns true iff the mesh or per-triangle colors actually changed.
    bool setSurface(const QVector<SurfaceTriangle> &triangles, const QVector<QColor> &colors);
    void setSurfaceStyle(bool positive, bool negative, int opacity);

    // Non-destructive drag preview (applied in atomPosition() without modifying `doc`).
    void setDragPreview(const QVector<int> &moving, const Vec &delta);
    void updateDragDelta(const Vec &delta);
    bool clearDragPreview();
    bool hasDragPreview() const {
        return dragPreviewActive;
    }

  private:
    Document doc;
    QString displayStyle = "ball_and_stick";
    QString colorMode = "element";
    QColor uniformColor = Qt::gray;
    bool showHydrogens = true;
    bool showHydrogenBonds = false;
    bool darkBg = false;
    QSet<AtomId> hidden;
    QSet<AtomId> traced;
    QVector<std::pair<int, int>> trace;
    QVector<bool> traceNodes;
    CartoonMesh cartoon;
    QVector<QColor> cartoonColors;
    QVector<QColor> atomColors;
    QVector<std::pair<int, int>> bondEnds;
    QVector<bool> bondedAtoms;
    QVector<bool> visibleBondedAtoms;
    QVector<double> vdwRadii;
    QVector<std::pair<AtomId, AtomId>> hbonds;
    QVector<int> visibleAtoms;
    QVector<AtomSize> atomSizes;
    QVector<DrawnBond> drawnBonds;
    QVector<SurfaceTriangle> surface;
    QVector<QColor> surfaceColors;
    bool positiveSurface = true;
    bool negativeSurface = true;
    int surfaceOpacity = 150;
    QVector<bool> dragMask;
    Vec dragDelta = Vec::Zero();
    bool dragPreviewActive = false;
    mutable std::optional<Document> previewDoc;
    quint64 topologyBuilds = 0;
    quint64 cartoonBuilds = 0;

    void indexAtoms();
    void indexTrace();
    void findHydrogenBonds();
    void refreshColors();
    void refreshCartoonColors();
    void rebuildRenderIndex();
};
} // namespace mf
