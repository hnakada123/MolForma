// SPDX-License-Identifier: GPL-2.0-or-later
#include "model/topology.h"
#include <algorithm>

namespace mf {
Topology::Topology(const Document &d) : doc(d) {
    const int n = d.atomCount();
    offsets.resize(n + 1);
    offsets[0] = 0;
    for (int i = 0; i < n; ++i)
        offsets[i + 1] = offsets[i] + int(d.bondIndicesAt(i).size());
    adjacent.resize(offsets[n]);
    const auto &allBonds = d.bonds();
    const auto &allAtoms = d.atoms();
    for (int i = 0; i < n; ++i) {
        const AtomId id = allAtoms[i].id;
        int out = offsets[i];
        for (int k : d.bondIndicesAt(i)) {
            const auto &b = allBonds[k];
            adjacent[out++] = d.indexOf(b.a == id ? b.b : b.a);
        }
    }
}

bool Topology::bonded(int i, int j) const {
    if (i < 0 || j < 0 || i >= size() || j >= size())
        return false;
    return doc.bond(doc.atomAt(i).id, doc.atomAt(j).id) != nullptr;
}

QVector<int> Topology::component(int root, int cutA, int cutB) const {
    QVector<int> order{root};
    QVector<bool> seen(size());
    seen[root] = true;
    for (qsizetype k = 0; k < order.size(); ++k) {
        const int i = order[k];
        for (int n : neighbors(i))
            if (!seen[n] && !((i == cutA && n == cutB) || (i == cutB && n == cutA))) {
                seen[n] = true;
                order << n;
            }
    }
    return order;
}

QVector<int> Topology::molecules() const {
    QVector<int> molecule(size(), -1);
    int count = 0;
    for (int start = 0; start < size(); ++start) {
        if (molecule[start] >= 0)
            continue;
        QVector<int> todo{start};
        molecule[start] = count;
        while (!todo.isEmpty()) {
            const int i = todo.takeLast();
            for (int n : neighbors(i))
                if (molecule[n] < 0) {
                    molecule[n] = count;
                    todo << n;
                }
        }
        ++count;
    }
    return molecule;
}
} // namespace mf
