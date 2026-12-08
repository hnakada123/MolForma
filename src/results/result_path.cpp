// SPDX-License-Identifier: GPL-2.0-or-later
#include "results/result_path.h"
#include <algorithm>
#include <cmath>

namespace mf {
int ResultPath::highest(PathEnds ends, bool structures) const {
    const int skipped = ends == PathEnds::Excluded ? 1 : 0;
    int best = -1;
    for (int i = skipped; i + skipped < points.size(); ++i) {
        const auto &p = points[i];
        if (std::isnan(p.energy) || (structures && p.frame < 0))
            continue;
        if (best < 0 || p.energy > points[best].energy)
            best = i;
    }
    return best;
}

ResultPath resultPath(const ResultData &data, ResultPathKind kind) {
    using Role = ResultPathPoint::Role;
    ResultPath path;
    if (kind == ResultPathKind::Scan) {
        if (data.scan.isEmpty())
            return path;
        path.kind = kind;
        path.plane = data.scan.first().value2.has_value();
        double lowest = INFINITY;
        for (const auto &p : data.scan) {
            ResultPathPoint point;
            point.role = Role::Point;
            point.number = p.point;
            point.frame = p.frame.value_or(-1);
            point.energy = p.energy;
            point.x = p.value;
            point.coordinate = p.coordinate;
            if (path.plane) {
                point.y = p.value2.value_or(0);
                point.coordinate2 = p.coordinate2;
            }
            path.points << point;
            lowest = std::min(lowest, point.energy);
        }
        if (std::isfinite(lowest))
            path.reference = lowest;
    } else if (kind == ResultPathKind::Neb) {
        if (!data.neb)
            return path;
        path.kind = kind;
        const auto &list = data.neb->points;
        path.lengths = !list.isEmpty() && list.first().distance.has_value();
        for (int i = 0; i < list.size(); ++i) {
            const auto &p = list[i];
            ResultPathPoint point;
            point.role = i == 0 ? Role::Start : i + 1 == list.size() ? Role::End : Role::Point;
            point.number = p.bead;
            point.frame = p.frame.value_or(-1);
            point.energy = p.energy;
            point.x = path.lengths ? p.distance.value_or(0) : double(p.bead);
            path.points << point;
        }
        if (!path.points.isEmpty())
            path.reference = path.points.first().energy;
    } else if (kind == ResultPathKind::Irc) {
        if (!data.irc)
            return path;
        path.kind = kind;
        QVector<ResultPathPoint> backward, forward;
        for (const auto &p : data.irc->points) {
            const bool ahead = p.direction == "forward";
            ResultPathPoint point;
            point.role = ahead ? Role::Forward : Role::Backward;
            point.number = p.point;
            point.frame = p.frame;
            point.energy = p.energy;
            point.x = (ahead ? 1 : -1) * p.s;
            (ahead ? forward : backward) << point;
        }
        std::reverse(backward.begin(), backward.end());
        path.points = backward;
        if (data.irc->tsEnergy) {
            ResultPathPoint point;
            point.role = Role::TransitionState;
            point.frame = data.irc->tsFrame;
            point.energy = path.reference = *data.irc->tsEnergy;
            path.points << point;
        }
        path.points += forward;
        if (!std::isfinite(path.reference) && !path.points.isEmpty())
            path.reference = path.points.first().energy;
    }
    return path;
}

ResultPath resultPath(const ResultData &data) {
    for (const auto kind : {ResultPathKind::Scan, ResultPathKind::Neb, ResultPathKind::Irc})
        if (auto path = resultPath(data, kind); path.kind != ResultPathKind::None)
            return path;
    return {};
}
} // namespace mf
