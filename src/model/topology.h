// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include <span>

namespace mf {
// Lightweight graph algorithms over Document's built-in atom and bond indices.
// Holds a non-owning reference to the document (valid while the document is not mutated).
class Topology {
  public:
    explicit Topology(const Document &d);
    int size() const {
        return doc.atomCount();
    }
    int index(AtomId id) const {
        return doc.indexOf(id);
    }
    // Neighbor atom indices of atom i in bond order, and those bond indices into doc.bonds().
    std::span<const int> neighbors(int i) const {
        return {adjacent.constData() + offsets[i], size_t(offsets[i + 1] - offsets[i])};
    }
    std::span<const int> bonds(int i) const {
        return doc.bondIndicesAt(i);
    }
    bool bonded(int i, int j) const;
    const Atom &atom(const Document &d, AtomId id) const {
        return d.atom(id);
    }
    AtomIds neighbors(const Document &d, AtomId id, bool includeDative = true) const {
        return d.neighbors(id, includeDative);
    }
    const Bond *bond(const Document &d, AtomId a, AtomId b) const {
        return d.bond(a, b);
    }
    // The atoms connected to atom i in breadth-first order (as Document::component), without
    // crossing the bond between cutA and cutB.
    QVector<int> component(int i, int cutA = -1, int cutB = -1) const;
    // The connected molecule of each atom, numbered 0, 1, … in the order of their first atoms.
    QVector<int> molecules() const;

  private:
    const Document &doc;
    QVector<int> offsets, adjacent;
};
} // namespace mf
