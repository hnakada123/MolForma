// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include <QPointF>
#include <QSizeF>
#include <QVector>

namespace mf {
// Orthographic 3D camera shared by MoleculeView (interaction & QPainter fallback) and
// VtkMoleculeRenderer (OpenGL). Keeps projection math single-sourced across both backends.
struct ViewCamera {
    static constexpr double MinScale = 0.5;
    static constexpr double MaxScale = 600.0;

    Vec center = Vec::Zero();
    double scale = 65.0; // Pixels per Å.
    double depth = 0.0;  // Placement-plane Z offset in camera coordinates (Å).
    Mat orientation = Mat::Identity();
    QPointF pan;
    bool fitPending = false; // fitPoints() ran while hidden; repeat once the view has its size.

    QPointF project(const Vec &world, const QSizeF &viewport) const;
    Vec worldPosition(const QPointF &screen, const QSizeF &viewport) const;
    // Current orientation as Euler (yaw, pitch, roll) in degrees: Rz(roll) * Rx(pitch) * Ry(yaw).
    Vec angles() const;
    void setAngles(double yaw, double pitch, double roll);
    // Screen-space trackball rotation keeping `orientation` orthonormal.
    void rotateTrackball(const QPointF &delta);
    void panBy(const QPointF &delta) {
        pan += delta;
    }
    // Zooms about `cursor` so the world point underneath stays stationary on screen.
    void zoomAt(const QPointF &cursor, double angleDeltaY, const QSizeF &viewport);
    // Centers and scales the camera to frame `points` within `viewport`.
    void fitPoints(const QVector<Vec> &points, const QSizeF &viewport, bool visible);
};
} // namespace mf
