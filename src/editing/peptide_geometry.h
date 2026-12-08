// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/geometry.h"
#include <QMap>
#include <QString>
#include <QVector>
#include <optional>

namespace mf {
// Pure 3D geometry helpers for peptide backbone construction, residue placement, and amide orientation.
// Independent of Document and Template storage.
struct BackboneFrame {
    Vec n = Vec::Zero();
    Vec ca = Vec::Zero();
    Vec c = Vec::Zero();
    Vec o = Vec::Zero();
};

BackboneFrame initialBackboneFrame(const Vec &origin, bool isD);
BackboneFrame nextBackboneFrame(const BackboneFrame &previous, bool isD);
BackboneFrame prevBackboneFrame(const BackboneFrame &next, bool nextIsD, bool isD);

// Fits template coordinates onto target backbone atoms (N, CA, C, and optional O) or shifts CA to origin.
QVector<Vec> fitResiduePoints(const QVector<Vec> &templatePoints, const QMap<QString, int> &atomNames,
                              const QMap<QString, Vec> &targets, const Vec &fallbackOrigin);

// Amide N–H position bisecting the exterior of CA–N–C in the peptide plane.
Vec amideHydrogenPosition(const Vec &nPos, const Vec &caPos, const Vec &carbonylCPos);

// Terminal OXT position on a C-terminal carbonyl C.
Vec oxtPosition(const Vec &caPos, const Vec &cPos, const Vec &oPos);

// Leaving H position on an N-terminal nitrogen prior to ACE capping.
Vec aceLeavingPosition(const Vec &cPos, const Vec &caPos, const Vec &nPos, bool isD);
} // namespace mf
