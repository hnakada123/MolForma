// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/view_camera.h"
#include "model/geometry.h"
#include <Eigen/Geometry>
#include <algorithm>
#include <cmath>

namespace mf {
QPointF ViewCamera::project(const Vec &world, const QSizeF &viewport) const {
    const Vec v = orientation * (world - center);
    return QPointF(viewport.width() * 0.5 + pan.x() + v.x() * scale,
                   viewport.height() * 0.5 + pan.y() - v.y() * scale);
}

Vec ViewCamera::worldPosition(const QPointF &screen, const QSizeF &viewport) const {
    return center + orientation.transpose() * Vec((screen.x() - viewport.width() * 0.5 - pan.x()) / scale,
                                                  -(screen.y() - viewport.height() * 0.5 - pan.y()) / scale,
                                                  depth);
}

Vec ViewCamera::angles() const {
    // orientation = Rz(roll) * Rx(pitch) * Ry(yaw): third row is (-cos p sin y, sin p, cos p cos y).
    const Mat &r = orientation;
    const double pitch = std::asin(std::clamp(r(2, 1), -1.0, 1.0));
    double yaw = 0.0, roll = 0.0;
    if (std::abs(std::cos(pitch)) > 1e-6) {
        yaw = std::atan2(-r(2, 0), r(2, 2));
        roll = std::atan2(-r(0, 1), r(1, 1));
    } else { // Looking along the rotated Y axis: only yaw + roll is defined.
        yaw = 0.0;
        roll = std::atan2(r(1, 0), r(0, 0));
    }
    return Vec(yaw, pitch, roll) * 180.0 / M_PI;
}

void ViewCamera::setAngles(double yaw, double pitch, double roll) {
    orientation = rotation(Vec::UnitZ(), roll) * rotation(Vec::UnitX(), pitch) * rotation(Vec::UnitY(), yaw);
}

void ViewCamera::rotateTrackball(const QPointF &delta) {
    orientation =
        rotation(Vec::UnitY(), delta.x() * 0.6) * rotation(Vec::UnitX(), delta.y() * 0.6) * orientation;
    orientation = Eigen::Quaterniond(orientation).normalized().toRotationMatrix();
}

void ViewCamera::zoomAt(const QPointF &cursor, double angleDeltaY, const QSizeF &viewport) {
    const double next = std::clamp(scale * std::pow(1.0015, angleDeltaY), MinScale, MaxScale);
    const QPointF middle(viewport.width() * 0.5, viewport.height() * 0.5);
    pan = cursor - middle - (cursor - middle - pan) * (next / scale);
    scale = next;
}

void ViewCamera::fitPoints(const QVector<Vec> &points, const QSizeF &viewport, bool visible) {
    center = Vec::Zero();
    for (const auto &p : points)
        center += p;
    if (!points.isEmpty())
        center /= points.size();
    double radius = 2.0;
    for (const auto &p : points)
        radius = std::max(radius, (p - center).norm() + 0.6);
    // Large proteins (a radius of 100 Å and more) fit too.
    scale = std::clamp(std::min(viewport.width(), viewport.height()) / (2.5 * radius), MinScale, 100.0);
    pan = {};
    // A hidden view (another tab) has no final size yet: fit again when it is shown.
    fitPending = !visible;
}
} // namespace mf
