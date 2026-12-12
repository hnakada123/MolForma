// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include <QHash>
#include <QSet>
#include <QVector>

namespace mf {

struct CartoonVertex {
    Vec position = Vec::Zero();
    Vec normal = Vec::UnitZ();
    int atomIndex = -1;
    SecondaryStructure secondary = SecondaryStructure::Coil;
    bool nucleic = false;
};

struct CartoonTriangle {
    int a = 0;
    int b = 0;
    int c = 0;
};

struct CartoonMesh {
    QVector<CartoonVertex> vertices;
    QVector<CartoonTriangle> triangles;
    // By atom index: polymer guide atoms (Cα for amino acids, P / O5' / C4' for nucleotides)
    // that remain pickable in cartoon mode while suppressing automatic atom labels.
    QVector<bool> nodes;
    // Non-guide polymer atoms (plus water molecules when polymer residues are present) hidden by the cartoon.
    QSet<AtomId> covered;
    bool hasPolymer = false;
};

// Classifies secondary structure (Helix / Sheet / Coil) for amino-acid residues using
// Kabsch–Sander backbone hydrogen-bond patterns. Residues that already carry an explicit
// non-Unknown secondaryStructure keep their annotation.
QHash<ResidueId, SecondaryStructure> resolveSecondaryStructure(const Document &d);

// Builds a smooth 3D cartoon triangle mesh for protein (α-helices, β-strand arrows, coil tubes)
// and nucleic acid (phosphate backbone tubes with 5'/3' tips and nucleobase ladder rungs) chains.
CartoonMesh buildCartoon(const Document &d, const QSet<AtomId> &hidden = {});

} // namespace mf
