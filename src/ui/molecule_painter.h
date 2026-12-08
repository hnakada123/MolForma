// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "ui/figure_export.h"
#include "ui/molecule_scene.h"
#include "ui/view_camera.h"
#include <QColor>
#include <QFont>
#include <QPalette>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVector>
#include <utility>

class QPainter;

namespace mf {
struct SceneMarker {
    QPointF point;
    AtomId center;
    ResidueId residue;
    int site = -1;
    bool n = false;
};

struct SceneOverlayState {
    QSet<AtomId> selectedIds;
    QString labelMode = "all";
    bool showIndices = true;
    bool figure = false;
    ImageBackground figureBackground = ImageBackground::Screen;
    QString emptyMessage;
    QVector<std::pair<Vec, QString>> removedAtoms;
    QSet<AtomId> addedAtoms, movedAtoms;
    QVector<SceneMarker> markers;
    QVector<AtomIds> monitors;
    QVector<std::pair<Vec, Vec>> overlayLines;
    QVector<std::pair<Vec, Vec>> arrows;
    bool boxing = false;
    QRectF boxRect;
    QPalette palette;
    QFont font;
};

// Draws the full 3D software fallback scene (background, Z-sorted bonds/atoms/trace/isosurfaces)
// followed by 2D annotations and handles.
void paintSoftwareScene(QPainter &painter, const QRect &rect, const MoleculeScene &scene,
                        const ViewCamera &camera, const SceneOverlayState &state);

// Draws only 2D overlays, annotations, labels and handles over a VTK-rendered 3D scene without
// constructing or sorting 3D bond/surface primitives.
void paintSceneOverlay(QPainter &painter, const QRect &rect, const MoleculeScene &scene,
                       const ViewCamera &camera, const SceneOverlayState &state);
} // namespace mf
