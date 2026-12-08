// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/elements.h"
#include "model/geometry.h"
#include <QVector>
#include <optional>
#include <utility>

namespace mf {
// Pure 3D geometry input for placing or refitting a ligand at a coordination center.
// Independent of Document and JSON serialization.
struct LigandGeometryInput {
    QVector<Vec> positions;
    QVector<QString> elements;
    QVector<std::pair<int, int>> bonds; // Internal bonds between atom indices in [0, positions.size()).
    QVector<int> donors;                // Single-atom donor indices.
    QVector<QVector<int>> hapto;        // Eta-group atom index lists (each size >= 2).
    std::optional<Vec> metalCenter;     // Known metal position in ligand's local frame, if any.

    int anchorCount() const {
        return int(donors.size() + hapto.size());
    }
};

struct TargetSiteSpec {
    Vec direction = Vec::UnitZ();
    double distance = 0;
};

struct LigandFitResult {
    QVector<Vec> positions;
    QVector<int> siteOrder; // siteOrder[k]: index into targetSites matched to anchor k.
    bool fittedMode = false;
};

// Solves ligand atom coordinates around `centerPosition` onto `targetSites`.
// Uses rigid metal-frame alignment for fitted ligands (metalCenter, hapto, or >=3 anchors),
// or direct monodentate/bidentate donor fitting with lone-pair hydrogen orientation otherwise.
// Validates bite-angle deviation, donor spacing, and steric clearance against the center atom.
LigandFitResult solveLigandPlacement(const Vec &centerPosition, const QString &centerElement,
                                     const QVector<TargetSiteSpec> &targetSites,
                                     const LigandGeometryInput &ligand, double twistDegrees,
                                     bool preserveSiteOrder);
} // namespace mf
