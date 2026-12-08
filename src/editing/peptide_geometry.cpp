// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/peptide_geometry.h"
#include <cmath>

namespace mf {
BackboneFrame initialBackboneFrame(const Vec &origin, bool isD) {
    const double sign = isD ? -1 : 1;
    const Vec n(0, 0, 0);
    const Vec ca(1.46, 0, 0);
    const Vec c = ca + Vec(1.52 * std::cos(69 * M_PI / 180), 1.52 * std::sin(69 * M_PI / 180), 0);
    const Vec o = internalPoint(n, ca, c, 1.23, 120, -45 * sign);
    return {n + origin, ca + origin, c + origin, o + origin};
}

BackboneFrame nextBackboneFrame(const BackboneFrame &prev, bool isD) {
    const double sign = isD ? -1 : 1;
    const Vec nn = prev.c + unit(-unit(prev.ca - prev.c) - unit(prev.o - prev.c)) * 1.33;
    const Vec nca = internalPoint(prev.ca, prev.c, nn, 1.46, 121, 180);
    const Vec nc = internalPoint(prev.c, nn, nca, 1.52, 111, -135 * sign);
    const Vec no = internalPoint(nn, nca, nc, 1.23, 120, -45 * sign);
    return {nn, nca, nc, no};
}

BackboneFrame prevBackboneFrame(const BackboneFrame &next, bool nextIsD, bool isD) {
    const double sign = isD ? -1 : 1;
    const Vec nc = internalPoint(next.c, next.ca, next.n, 1.33, 121, nextIsD ? 135 : -135);
    const Vec nca = internalPoint(next.ca, next.n, nc, 1.52, 116, 180);
    const Vec nn = internalPoint(next.n, nc, nca, 1.46, 111, 135 * sign);
    const Vec no = nc + 1.23 * unit(-unit(nca - nc) - unit(next.n - nc));
    return {nn, nca, nc, no};
}

QVector<Vec> fitResiduePoints(const QVector<Vec> &templatePoints, const QMap<QString, int> &atomNames,
                              const QMap<QString, Vec> &targets, const Vec &fallbackOrigin) {
    QVector<Vec> points = templatePoints;
    if (!targets.isEmpty()) {
        QVector<Vec> source, dest;
        for (const auto *name : {"N", "CA", "C"}) {
            source << points[atomNames[name]];
            dest << targets[name];
        }
        const auto rt = fitPoints(source, dest);
        for (auto &p : points)
            p = rt.first * p + rt.second;
        const Vec shift = targets["CA"] - points[atomNames["CA"]];
        for (auto &p : points)
            p += shift;
        for (auto it = targets.begin(); it != targets.end(); ++it)
            points[atomNames[it.key()]] = it.value();
    } else {
        const Vec shift = fallbackOrigin - points[atomNames["CA"]];
        for (auto &p : points)
            p += shift;
    }
    return points;
}

Vec amideHydrogenPosition(const Vec &nPos, const Vec &caPos, const Vec &carbonylCPos) {
    const Vec dir = -unit(caPos - nPos) - unit(carbonylCPos - nPos);
    return nPos + 1.01 * unit(dir);
}

Vec oxtPosition(const Vec &caPos, const Vec &cPos, const Vec &oPos) {
    const Vec dir = -unit(caPos - cPos) - unit(oPos - cPos);
    return cPos + 1.33 * unit(dir);
}

Vec aceLeavingPosition(const Vec &cPos, const Vec &caPos, const Vec &nPos, bool isD) {
    return internalPoint(cPos, caPos, nPos, 1.01, 121, isD ? 135 : -135);
}
} // namespace mf
