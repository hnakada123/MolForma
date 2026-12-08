// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/operations.h"
#include "foundation/i18n.h"
#include "model/topology.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>

namespace mf {
void deleteAtoms(Document &d, const AtomIds &chosen, AtomDeletionOptions options) {
    const Topology topology(d);
    const auto chosenAtoms = d.indicesOf(chosen);
    QVector<int> atoms = chosenAtoms;
    QVector<bool> deleted(d.atomCount());
    for (int i : atoms)
        deleted[i] = true;
    if (options.includeAttachedHydrogens)
        for (int i : chosenAtoms)
            for (int n : topology.neighbors(i))
                if (d.atomAt(n).element == "H" && !deleted[n]) {
                    const auto partners = topology.neighbors(n);
                    if (std::all_of(partners.begin(), partners.end(), [&](int p) { return deleted[p]; })) {
                        deleted[n] = true;
                        atoms << n;
                    }
                }
    AtomIds ids, cut;
    QVector<bool> capped(d.atomCount());
    for (int i : atoms) {
        ids << d.atomAt(i).id;
        if (options.capCutBonds && d.atomAt(i).element != "H")
            for (int n : topology.neighbors(i))
                if (!deleted[n] && !capped[n]) {
                    capped[n] = true;
                    cut << d.atomAt(n).id;
                }
    }
    followingCharge(d, [&] {
        d.removeAtoms(ids);
        // Deleting a hydrogen must not add it back. An empty selection would cap the whole molecule.
        if (options.capCutBonds && !cut.isEmpty())
            completeHydrogens(d, cut);
    });
}

static int valence(const Atom &a, double used) {
    if (a.element == "H")
        return std::max(0, (a.charge ? 0 : 1) - a.radical); // H+ / H- (hydride) have no bond
    if (a.element == "C" || a.element == "Si")
        return 4 - std::abs(a.charge) - a.radical;
    // Onium cations gain one bond; each negative charge removes one (oxide O2- has none).
    if (a.element == "N")
        return std::max(0, (a.charge > 0 ? 4 : 3 + a.charge) - a.radical);
    if (a.element == "O")
        return std::max(0, (a.charge > 0 ? 3 : 2 + a.charge) - a.radical);
    if (QStringList{"F", "Cl", "Br", "I"}.contains(a.element))
        return a.charge < 0 ? 0 : 1;
    if (a.element == "B")
        return a.charge < 0 ? 4 : 3;
    if (a.element == "P")
        return used > 3.1 ? 5 : 3;
    if (a.element == "S" && a.charge)
        return std::max(0, 2 + a.charge - a.radical); // thiolate S-, sulfide S2-, sulfonium S+
    if (a.element == "S")
        return used > 4.1 ? 6 : used > 2.1 ? 4 : 2;
    return -1;
}

// Aromatic bonds count as single bonds plus at most one Kekulé double bond per atom. Atoms
// with a free valence are paired along aromatic bonds; when no perfect pairing exists, the
// assignment leaves heteroatoms unpaired before carbon (pyrrole-type N takes an H instead).
// Returns the ids of atoms that received a double bond.
static QSet<AtomId> aromaticDoubleBonds(const Document &d) {
    const int n = d.atomCount();
    QVector<double> sigma(n);
    QVector<QVector<int>> aromatic(n);
    for (const auto &b : d.bonds()) {
        const int x = d.indexOf(b.a), y = d.indexOf(b.b);
        if (x < 0 || y < 0)
            continue;
        const bool ring = b.kind == BondKind::Aromatic;
        sigma[x] += ring ? 1 : b.order();
        sigma[y] += ring ? 1 : b.order();
        if (ring) {
            aromatic[x] << y;
            aromatic[y] << x;
        }
    }
    QVector<bool> wants(n), seen(n);
    for (int i = 0; i < n; ++i)
        if (!aromatic[i].isEmpty() && !d.atomAt(i).ghost) {
            const int v = valence(d.atomAt(i), sigma[i]);
            wants[i] = v >= 0 && v - sigma[i] > .9;
        }
    QSet<AtomId> paired;
    QVector<int> partner(n, -1), best;
    for (int start = 0; start < n; ++start) {
        if (!wants[start] || seen[start])
            continue;
        // Breadth-first order keeps ring neighbors close, so the first descent usually pairs all.
        QVector<int> order{start};
        seen[start] = true;
        for (int k = 0; k < order.size(); ++k)
            for (int j : aromatic[order[k]])
                if (wants[j] && !seen[j]) {
                    seen[j] = true;
                    order << j;
                }
        int penalty = 0, bestPenalty = std::numeric_limits<int>::max();
        long steps = 0;
        std::function<void(int)> search = [&](int k) {
            if (penalty >= bestPenalty || ++steps > 200000)
                return;
            if (k == order.size()) {
                bestPenalty = penalty;
                best = partner;
                return;
            }
            const int i = order[k];
            if (partner[i] >= 0)
                return search(k + 1);
            for (int j : aromatic[i])
                if (wants[j] && partner[j] < 0) {
                    partner[i] = j;
                    partner[j] = i;
                    search(k + 1);
                    partner[i] = partner[j] = -1;
                }
            const int cost = d.atomAt(i).element == "C" ? 3 : 1;
            penalty += cost;
            search(k + 1);
            penalty -= cost;
        };
        search(0);
        for (int i : order)
            if (best[i] >= 0)
                paired.insert(d.atomAt(i).id);
    }
    return paired;
}

// Bond-order sum for valence checks, with aromatic bonds in their Kekulé form.
static double valenceUsed(const Document &d, AtomId id, std::span<const int> bonds,
                          const QSet<AtomId> &doubles) {
    double used = doubles.contains(id) ? 1 : 0;
    const auto &allBonds = d.bonds();
    for (int k : bonds)
        used += allBonds[k].kind == BondKind::Aromatic ? 1 : allBonds[k].order();
    return used;
}

// The direction that matches tetrahedral/trigonal/linear bond angles (from the highest bond order)
// while avoiding the directions of the bonded atoms.
static Vec freeDirection(const QVector<Vec> &directions, double maxOrder) {
    if (directions.isEmpty())
        return Vec(1, 1, 1).normalized();
    double target = maxOrder >= 3 ? -1 : maxOrder >= 1.5 ? -.5 : -1. / 3;
    Vec best = Vec::UnitZ();
    double bestScore = 1e100;
    for (int i = 0; i < 320; ++i) {
        double z = 1 - 2 * (i + .5) / 320., phi = i * 2.3999632297;
        Vec v(std::sqrt(1 - z * z) * std::cos(phi), std::sqrt(1 - z * z) * std::sin(phi), z);
        double score = 0;
        for (const auto &n : directions)
            score += std::pow(v.dot(n) - target, 2);
        if (score < bestScore) {
            bestScore = score;
            best = v;
        }
    }
    return best;
}

Vec freeDirection(const Document &d, AtomId id) {
    const int idx = d.indexOf(id);
    if (idx < 0)
        d.atom(id); // Fails.
    const Vec origin = d.atomAt(idx).position;
    QVector<Vec> directions;
    double maxOrder = 1;
    for (int k : d.bondIndicesAt(idx)) {
        const auto &b = d.bonds()[k];
        if (b.kind != BondKind::Dative)
            directions << unit(d.atom(b.a == id ? b.b : b.a).position - origin);
        maxOrder = std::max(maxOrder, b.order());
    }
    return freeDirection(directions, maxOrder);
}

void changeBond(Document &d, AtomId a, AtomId b, const QString &kind, bool hydrogen) {
    if (kind == "none")
        d.removeBond(a, b);
    else {
        const auto parsed = parseBondKind(kind);
        if (!parsed)
            fail(tr("結合種類が不正です。"));
        d.setBond(a, b, *parsed, BondSource::Explicit);
    }
    if (hydrogen)
        completeHydrogens(d, {a, b});
}

void completeHydrogens(Document &d, const AtomIds &selection) {
    const AtomIds ids = selection.isEmpty() ? d.atomIds() : selection;
    const auto doubles = aromaticDoubleBonds(d);

    for (AtomId id : ids) {
        int heavy = d.indexOf(id);
        if (heavy < 0)
            continue;
        const Atom a = d.atomAt(heavy);
        if (a.ghost || a.element == "H")
            continue;
        const double used = valenceUsed(d, id, d.bondIndicesAt(heavy), doubles);
        const int expected = valence(a, used);
        if (expected < 0)
            continue;
        int difference = int(std::floor(expected - used + .1));
        if (difference < 0) {
            AtomIds removable;
            for (int k : d.bondIndicesAt(heavy)) {
                const auto &b = d.bonds()[k];
                if (b.kind == BondKind::Dative)
                    continue;
                const AtomId otherId = b.a == id ? b.b : b.a;
                const int n = d.indexOf(otherId);
                if (n < 0)
                    continue;
                const auto &h = d.atomAt(n);
                if (h.element == "H" && !h.fixed && !h.ghost && !h.isotope && h.mass == 0 && h.charge == 0 &&
                    h.radical == 0 && d.bondIndicesAt(n).size() == 1)
                    removable << h.id;
            }
            const int removeCount = std::min(int(removable.size()), -difference);
            if (removeCount > 0) {
                AtomIds batch;
                batch.reserve(removeCount);
                for (int r = 0; r < removeCount; ++r)
                    batch << removable[removable.size() - 1 - r];
                d.removeAtoms(batch);
                difference += removeCount;
                heavy = d.indexOf(id);
            }
        }
        if (difference < 0)
            fail(tr("原子価を超えています: %1%2").arg(a.element).arg(heavy + 1));
        for (int i = 0; i < difference; ++i) {
            heavy = d.indexOf(id);
            const Vec origin = d.atomAt(heavy).position;
            QVector<Vec> directions;
            double maxOrder = 1;
            for (int k : d.bondIndicesAt(heavy)) {
                const auto &b = d.bonds()[k];
                if (b.kind != BondKind::Dative) {
                    const int n = d.indexOf(b.a == id ? b.b : b.a);
                    if (n >= 0)
                        directions << unit(d.atomAt(n).position - origin);
                }
                maxOrder = std::max(maxOrder, b.order());
            }
            Atom h;
            h.element = "H";
            h.automaticH = true;
            h.position = origin + freeDirection(directions, maxOrder) * (element(a.element).radius + .31);
            const ResidueId rid = d.residueOf(id);
            QString hName;
            if (rid.valid()) {
                if (const auto *res = d.findResidue(rid)) {
                    hName = "H" + a.name + QString::number(i + 1);
                    int k = 1;
                    while (res->atoms.contains(hName))
                        hName = "H" + a.name + QString::number(++k);
                    h.name = hName;
                }
            }
            const AtomId hid = d.addAtom(std::move(h));
            if (rid.valid())
                d.addAtomToResidue(rid, hName, hid);
            if (const PartId pid = d.partOf(id); pid.valid())
                d.addAtomToPart(pid, hid);
            d.setBond(id, hid, BondKind::Single, BondSource::Explicit);
        }
    }
}

AtomId addAtom(Document &d, const QString &symbol, const Vec &position, AtomId anchor, BondKind kind,
               bool hydrogen) {
    element(symbol);
    AtomId parent = anchor;
    Vec p = position;
    if (parent.valid()) {
        if (d.atom(parent).element == "H") {
            auto n = d.neighbors(parent);
            if (n.size() != 1)
                fail(tr("結合している水素を選択してください。"));
            p = d.atom(parent).position;
            const AtomId h = parent;
            parent = n.first();
            const Vec delta = unit(p - d.atom(parent).position);
            d.removeAtoms({h});
            p = d.atom(parent).position +
                delta * (element(symbol).radius + element(d.atom(parent).element).radius);
        } else {
            const auto ns = d.neighbors(parent);
            AtomId h;
            for (AtomId n : ns)
                if (d.atom(n).element == "H" && !d.atom(n).fixed && !d.atom(n).isotope) {
                    h = n;
                    break;
                }
            const Vec direction =
                !h.valid() ? freeDirection(d, parent) : unit(d.atom(h).position - d.atom(parent).position);
            if (h.valid())
                d.removeAtoms({h});
            p = d.atom(parent).position +
                direction * (element(symbol).radius + element(d.atom(parent).element).radius);
        }
    }
    Atom a;
    a.element = symbol;
    a.position = d.isEmpty() ? Vec::Zero() : p;
    const AtomId id = d.addAtom(std::move(a));
    if (parent.valid())
        d.setBond(parent, id, kind, BondSource::Explicit);
    if (hydrogen)
        completeHydrogens(d, !parent.valid() ? AtomIds{id} : AtomIds{parent, id});
    return id;
}

AtomId insertAtom(Document &d, AtomId a, AtomId b, const QString &symbol, bool hydrogen) {
    element(symbol);
    const Topology topology(d);
    const int ia = d.indexOf(a), ib = d.indexOf(b);
    if (!d.bond(a, b) || ia < 0 || ib < 0)
        fail(tr("結合の両端を選択してください。"));
    auto sideA = topology.component(ia, ia, ib), sideB = topology.component(ib, ia, ib);
    const bool ring = sideB.contains(ia);
    const auto movable = [&](const QVector<int> &side) {
        return !ring && std::none_of(side.begin(), side.end(), [&](int i) { return d.atomAt(i).fixed; });
    };
    // The smaller side moves out to make room.
    if (movable(sideA) && (!movable(sideB) || sideA.size() < sideB.size())) {
        std::swap(a, b);
        std::swap(sideA, sideB);
    }
    const Vec pa = d.atom(a).position, pb = d.atom(b).position, u = unit(pb - pa);
    // The new atom bends away from the other neighbors of both ends.
    Vec away = Vec::Zero();
    for (AtomId end : {a, b})
        for (AtomId n : d.neighbors(end, false))
            if (n != a && n != b)
                away -= unit(d.atom(n).position - d.atom(end).position);
    Vec w = away - u * away.dot(u);
    if (w.norm() < 1e-6)
        w = u.cross(std::abs(u.z()) < .9 ? Vec::UnitZ() : Vec::UnitX());
    w.normalize();
    const double ra = element(symbol).radius + element(d.atom(a).element).radius,
                 rb = element(symbol).radius + element(d.atom(b).element).radius;
    Vec x;
    if (movable(sideB)) {
        // Bond lengths from the covalent radii and a tetrahedral angle at the new atom.
        const double tilt = (180 - 109.47) / 2 * M_PI / 180;
        x = pa + ra * (std::cos(tilt) * u + std::sin(tilt) * w);
        const Vec shift = x + rb * (std::cos(tilt) * u - std::sin(tilt) * w) - pb;
        for (int i : sideB)
            d.setAtomPositionAt(i, d.atomAt(i).position + shift);
    } else {
        // A ring bond, or fixed atoms on both sides: nothing else moves, and the new atom sits off
        // the bond line (on it the force field cannot open the 180° angle).
        const double half = (pb - pa).norm() / 2, r = (ra + rb) / 2;
        x = (pa + pb) / 2 + w * std::max(.5, std::sqrt(std::max(0., r * r - half * half)));
    }
    d.removeBond(a, b);
    Atom atom;
    atom.element = symbol;
    atom.position = x;
    const AtomId inserted = d.addAtom(std::move(atom));
    d.setBond(a, inserted, BondKind::Single, BondSource::Explicit);
    d.setBond(inserted, b, BondKind::Single, BondSource::Explicit);
    if (hydrogen)
        completeHydrogens(d, {a, b, inserted});
    return inserted;
}

void replaceElement(Document &d, const AtomIds &ids, const QString &symbol, bool hydrogen) {
    element(symbol);
    if (ids.isEmpty())
        fail(tr("原子を選択してください。"));
    for (AtomId id : ids)
        d.updateAtom(id, [&](Atom &a) {
            a.element = symbol;
            a.isotope = 0;
            a.mass = 0;
            a.stereo.clear();
        });
    if (hydrogen)
        completeHydrogens(d, ids);
}

static QVector<Vec> solveSubstituentPositions(const Vec &parentPos, const QString &parentElement,
                                              const Vec &attachDirection, const Template &t, double twist,
                                              const QVector<std::pair<Vec, double>> &obstacles,
                                              QSet<int> &omit) {
    if (t.connections.size() != 1)
        fail(tr("置換基には接続点が1個必要です。"));
    validateTemplate(t);
    const int donor = t.connections.first();
    QVector<Vec> points;
    points.reserve(t.atoms.size());
    for (const auto &a : t.atoms)
        points << a.position;
    const Vec direction = unit(attachDirection);
    Vec source = Vec::UnitX();
    omit.clear();
    if (t.leaving) {
        const int l = *t.leaving;
        source = points[donor] - points[l];
        omit.insert(l);
    } else {
        Vec center = Vec::Zero();
        for (const auto &p : points)
            center += p;
        center /= points.size();
        if ((center - points[donor]).norm() > 1e-8)
            source = center - points[donor];
    }
    const Vec target =
        parentPos + direction * (element(t.atoms[donor].element).radius + element(parentElement).radius);
    const Mat r = rotation(direction, twist) * alignVectors(source, direction);
    const Vec start = points[donor];
    for (auto &p : points)
        p = target + r * (p - start);
    // Sample rotations about the attachment bond; only the new part moves.
    auto best = points;
    double bestScore = std::numeric_limits<double>::max();
    QVector<double> templateRadii(t.atoms.size());
    for (int i = 0; i < t.atoms.size(); ++i)
        templateRadii[i] = element(t.atoms[i].element).radius;
    for (int angle = 0; angle < 360; angle += 30) {
        auto candidate = points;
        double score = 0;
        const auto turn = rotation(direction, angle);
        for (int i = 0; i < candidate.size(); ++i) {
            candidate[i] = target + turn * (points[i] - target);
            if (omit.contains(i))
                continue;
            const double radius = templateRadii[i];
            for (const auto &[pos, obsRadius] : obstacles) {
                const double cutoff = .65 * (radius + obsRadius);
                score += std::pow(std::max(0., cutoff - (candidate[i] - pos).norm()), 2);
            }
        }
        if (score < bestScore) {
            bestScore = score;
            best = candidate;
        }
    }
    return best;
}

PlacedPart attachSubstituent(Document &d, AtomId parent, const Vec &direction, const Template &t,
                             BondKind bondKind, double twist) {
    const auto &anchor = d.atom(parent);
    QVector<std::pair<Vec, double>> obstacles;
    obstacles.reserve(d.atomCount());
    for (const auto &old : d.atoms())
        if (old.id != parent)
            obstacles << std::pair{old.position, element(old.element).radius};
    QSet<int> omit;
    const auto best =
        solveSubstituentPositions(anchor.position, anchor.element, direction, t, twist, obstacles, omit);
    const int donor = t.connections.first();
    auto p = instantiate(d, t, best, omit);
    d.setBond(parent, p.mapping[donor], bondKind, BondSource::Explicit);
    if (omit.isEmpty())
        if (const auto *b = d.bond(parent, p.mapping[donor]))
            d.updateAtom(p.mapping[donor],
                         [&](Atom &a) { a.radical = std::max(0, a.radical - int(b->order())); });
    return p;
}

PlacedPart attachPart(Document &d, AtomId anchor, const Template &t, double twist) {
    AtomId leaving = anchor;
    if (d.atom(anchor).element == "H") {
        auto ns = d.neighbors(anchor);
        if (ns.size() != 1)
            fail(tr("置換する末端水素を選択してください。"));
    } else {
        AtomIds hs;
        for (AtomId n : d.neighbors(anchor))
            if (d.atom(n).element == "H")
                hs << n;
        if (hs.size() != 1)
            fail(tr("置換する水素を1個指定してください。"));
        leaving = hs.first();
    }
    return replacePart(d, {leaving}, t, twist);
}

PlacedPart replacePart(Document &d, AtomIds ids, const Template &t, double twist) {
    if (ids.isEmpty())
        fail(tr("置換する原子または部品を選択してください。"));
    if (ids.size() == 1 && d.atom(ids.first()).element != "H")
        for (AtomId id : d.neighbors(ids.first()))
            if (d.atom(id).element == "H")
                ids << id;
    const QSet<AtomId> selected(ids.begin(), ids.end());
    QList<Bond> boundary;
    for (const auto &bond : d.bonds())
        if (selected.contains(bond.a) != selected.contains(bond.b))
            boundary << bond;
    if (boundary.size() != 1)
        fail(tr("部品置換は外部への結合が1本の範囲に対応します。残基・配位子は専用操作を使ってください。"));
    const auto bond = boundary.first();
    const AtomId parent = selected.contains(bond.a) ? bond.b : bond.a;
    const AtomId leaving = selected.contains(bond.a) ? bond.a : bond.b;
    const Vec direction = unit(d.atom(leaving).position - d.atom(parent).position);
    QVector<std::pair<Vec, double>> obstacles;
    obstacles.reserve(d.atomCount());
    for (const auto &old : d.atoms())
        if (!selected.contains(old.id) && old.id != parent)
            obstacles << std::pair{old.position, element(old.element).radius};
    QSet<int> omit;
    const auto &anchor = d.atom(parent);
    const auto best =
        solveSubstituentPositions(anchor.position, anchor.element, direction, t, twist, obstacles, omit);
    const int donor = t.connections.first();
    const auto previousOrder = d.atomIds();
    d.removeAtoms(ids);
    auto p = instantiate(d, t, best, omit);
    d.setBond(parent, p.mapping[donor], bond.kind, BondSource::Explicit);
    AtomIds replacements = p.atoms;
    replacements.removeAll(p.mapping[donor]);
    replacements.prepend(p.mapping[donor]);
    AtomIds order;
    order.reserve(d.atomCount());
    for (AtomId id : previousOrder)
        if (!selected.contains(id))
            order << id;
        else if (!replacements.isEmpty())
            order << replacements.takeFirst();
    order += replacements;
    d.reorderAtoms(d.indicesOf(order));
    if (omit.isEmpty())
        d.updateAtom(p.mapping[donor],
                     [&](Atom &a) { a.radical = std::max(0, a.radical - int(bond.order())); });
    return p;
}

AtomIds duplicate(Document &d, const AtomIds &ids, const Vec &offset) {
    if (ids.isEmpty())
        fail(tr("複製する原子を選択してください。"));
    if (offset.norm() < 1e-6)
        fail(tr("複製の間隔は0以外にしてください。"));
    const auto atomIndices = d.indicesOf(ids);

    // Snapshot existing entities before appending copies.
    const auto origBonds = d.bonds();
    const auto origParts = d.parts();
    const auto origResidues = d.residues();
    const auto origChains = d.chains();
    const auto origCenters = d.centers();

    QHash<AtomId, AtomId> atomMap;
    atomMap.reserve(ids.size());
    AtomIds added;
    added.reserve(ids.size());
    for (int i : atomIndices) {
        Atom a = d.atomAt(i);
        const AtomId oldId = a.id;
        a.position += offset;
        a.fixed = false;
        const AtomId newAtomId = d.addAtom(std::move(a));
        atomMap.insert(oldId, newAtomId);
        added << newAtomId;
    }

    const auto allCopied = [&](const AtomIds &members) {
        return !members.isEmpty() &&
               std::all_of(members.begin(), members.end(), [&](AtomId id) { return atomMap.contains(id); });
    };

    for (const auto &b : origBonds)
        if (atomMap.contains(b.a) && atomMap.contains(b.b)) {
            d.setBond(atomMap.value(b.a), atomMap.value(b.b), b.kind, b.source);
            if (!b.stereo.isEmpty())
                d.setBondStereo(atomMap.value(b.a), atomMap.value(b.b), b.stereo);
        }

    QHash<PartId, PartId> partMap;
    for (auto p : origParts) {
        if (!allCopied(p.atoms))
            continue;
        const PartId oldPid = p.id;
        for (AtomId &id : p.atoms)
            id = atomMap.value(id);
        for (AtomId &id : p.connections)
            id = atomMap.value(id);
        for (auto &group : p.hapto)
            for (AtomId &id : group)
                id = atomMap.value(id);
        partMap.insert(oldPid, d.addPart(std::move(p)));
    }

    QHash<ChainId, ChainId> chainMap;
    QHash<ResidueId, ResidueId> resMap;
    for (auto r : origResidues) {
        const auto members = r.atoms.values();
        if (members.isEmpty() ||
            !std::all_of(members.begin(), members.end(), [&](AtomId id) { return atomMap.contains(id); }))
            continue;
        const ResidueId oldRid = r.id;
        if (r.chain.valid()) {
            if (!chainMap.contains(r.chain))
                chainMap.insert(r.chain, d.createChain());
            r.chain = chainMap.value(r.chain);
        }
        for (auto it = r.atoms.begin(); it != r.atoms.end(); ++it)
            it.value() = atomMap.value(it.value());
        resMap.insert(oldRid, d.addResidue(std::move(r)));
    }

    for (const auto &c : origChains) {
        if (!chainMap.contains(c.id))
            continue;
        ResidueIds seq;
        for (ResidueId rid : c.residues)
            if (resMap.contains(rid))
                seq << resMap.value(rid);
        d.setChainResidues(chainMap.value(c.id), seq);
    }

    for (auto c : origCenters) {
        if (!atomMap.contains(c.atom))
            continue;
        c.atom = atomMap.value(c.atom);
        for (auto &site : c.sites) {
            if (!site.occupied())
                continue;
            const bool wholeSite = partMap.contains(site.part) && allCopied(site.donors);
            if (!wholeSite) {
                site.part = {};
                site.donors.clear();
            } else {
                site.part = partMap.value(site.part);
                for (AtomId &donor : site.donors)
                    donor = atomMap.value(donor);
            }
        }
        d.setCenter(std::move(c));
    }

    return added;
}

void mirror(Document &d, const AtomIds &ids, int axis, const Vec &origin) {
    if (ids.isEmpty() || axis < 0 || axis > 2)
        fail(tr("鏡映する分子を選択してください。"));
    const auto atoms = d.indicesOf(ids);
    {
        const Topology topology(d);
        QVector<bool> selected(d.atomCount());
        for (int i : atoms)
            selected[i] = true;
        for (int i : atoms)
            for (int n : topology.neighbors(i))
                if (!selected[n])
                    fail(tr("分子全体を選択して鏡映してください。"));
    }
    Mat r = Mat::Identity();
    r(axis, axis) = -1;
    transform(d, ids, r, Vec::Zero(), origin);
    for (int i : atoms)
        d.updateAtomAt(i, [](Atom &a) {
            if (a.stereo == "R")
                a.stereo = "S";
            else if (a.stereo == "S")
                a.stereo = "R";
        });
}

AtomIds mirrorCopy(Document &d, const AtomIds &ids, int axis, bool aboutOrigin) {
    const auto added = duplicate(d, ids, Vec(6, 0, 0));
    mirror(d, added, axis, aboutOrigin ? Vec(Vec::Zero()) : centroid(d, added));
    return added;
}

void sortAtoms(Document &d, const QString &mode, const AtomIds &selected) {
    if (mode != "element" && mode != "residue" && mode != "selected")
        fail(tr("並べ替えの指定が不正です: %1").arg(mode));
    QHash<AtomId, int> ranks;
    if (mode == "residue") {
        int n = 0;
        for (const auto &r : d.residues())
            for (AtomId id : r.atoms)
                ranks[id] = n++;
    }
    const QSet<AtomId> first(selected.begin(), selected.end());
    QVector<int> perm(d.atomCount());
    std::iota(perm.begin(), perm.end(), 0);
    std::stable_sort(perm.begin(), perm.end(), [&](int ia, int ib) {
        const auto &a = d.atomAt(ia), &b = d.atomAt(ib);
        if (mode == "element")
            return element(a.element).number < element(b.element).number;
        if (mode == "residue")
            return ranks.value(a.id, std::numeric_limits<int>::max()) <
                   ranks.value(b.id, std::numeric_limits<int>::max());
        return first.contains(a.id) > first.contains(b.id);
    });
    d.reorderAtoms(perm);
}

void invertCenter(Document &d, AtomId id) {
    const auto ns = d.neighbors(id, false);
    if (ns.size() != 4)
        fail(tr("4配位の不斉中心を選択してください。"));
    const auto a = d.bondSide(id, ns[0]), b = d.bondSide(id, ns[1]);
    for (AtomId x : a)
        if (b.contains(x))
            fail(tr("環で接続した置換基は反転できません。"));
    const Vec o = d.atom(id).position, u = d.atom(ns[0]).position - o, v = d.atom(ns[1]).position - o;
    transform(d, a, alignVectors(u, v), Vec::Zero(), o);
    transform(d, b, alignVectors(v, u), Vec::Zero(), o);
    d.updateAtom(id, [](Atom &c) { c.stereo = c.stereo == "R" ? "S" : c.stereo == "S" ? "R" : ""; });
}

void switchEZ(Document &d, const AtomIds &ids) {
    if (ids.size() != 2 || !d.bond(ids[0], ids[1]) || d.bond(ids[0], ids[1])->kind != BondKind::Double)
        fail(tr("二重結合の両端を選択してください。"));
    const Vec a = d.atom(ids[0]).position, b = d.atom(ids[1]).position;
    transform(d, d.bondSide(ids[0], ids[1]), rotation(b - a, 180), Vec::Zero(), b);
    const QString prev = d.bond(ids[0], ids[1])->stereo;
    d.setBondStereo(ids[0], ids[1], prev == "E" ? "Z" : prev == "Z" ? "E" : "");
}

void waterToCharges(Document &d, const AtomIds &ids) {
    if (ids.size() != 3)
        fail(tr("水分子のOとH2個を選択してください。"));
    int oxygen = 0, hydrogen = 0;
    AtomId oid;
    for (AtomId id : ids) {
        const auto &e = d.atom(id).element;
        if (e == "O") {
            ++oxygen;
            oid = id;
        }
        if (e == "H")
            ++hydrogen;
    }
    if (oxygen != 1 || hydrogen != 2 || d.component(oid).size() != 3)
        fail(tr("独立したH2O分子を選択してください。"));
    // O first, as in TIP3P, whatever order the atoms were selected in.
    AtomIds ordered{oid};
    for (AtomId id : ids)
        if (id != oid)
            ordered.append(id);
    for (AtomId id : ordered) {
        PointCharge q;
        q.position = d.atom(id).position;
        q.charge = d.atom(id).element == "O" ? -.834 : .417;
        q.source = "TIP3P";
        d.addPointCharge(std::move(q));
    }
    d.removeAtoms(ids);
}

AtomIds insertFragment(Document &d, const Document &fragment) {
    if (fragment.isEmpty())
        fail(tr("追加する断片に原子がありません。"));
    const auto errors = fragment.validate();
    if (!errors.isEmpty())
        fail(errors.join('\n'));
    for (const auto &a : fragment.atoms())
        if (d.resolveAtom(fragment.externalId(a.id)).valid())
            fail(tr("断片の原子IDが重複しています。"));

    Vec offset = Vec::Zero();
    if (!d.isEmpty()) {
        double right = -INFINITY, left = INFINITY;
        Vec center = Vec::Zero(), own = Vec::Zero();
        for (const auto &a : d.atoms()) {
            right = std::max(right, a.position.x());
            center += a.position;
        }
        for (const auto &a : fragment.atoms()) {
            left = std::min(left, a.position.x());
            own += a.position;
        }
        center /= d.atomCount();
        own /= fragment.atomCount();
        offset = Vec(right + 3 - left, center.y() - own.y(), center.z() - own.z());
    }

    AtomIds added;
    added.reserve(fragment.atomCount());
    followingCharge(d, [&] {
        QHash<AtomId, AtomId> atomMap;
        atomMap.reserve(fragment.atomCount());
        for (auto a : fragment.atoms()) {
            const AtomId srcId = a.id;
            const QString ext = fragment.externalId(srcId);
            a.position += offset;
            const AtomId dstId = d.addAtom(std::move(a), ext);
            atomMap.insert(srcId, dstId);
            added << dstId;
        }
        for (const auto &b : fragment.bonds()) {
            d.setBond(atomMap.value(b.a), atomMap.value(b.b), b.kind, b.source);
            if (!b.stereo.isEmpty())
                d.setBondStereo(atomMap.value(b.a), atomMap.value(b.b), b.stereo);
        }
        QHash<PartId, PartId> partMap;
        for (auto p : fragment.parts()) {
            const PartId srcPid = p.id;
            const QString ext = fragment.externalId(srcPid);
            for (AtomId &id : p.atoms)
                id = atomMap.value(id);
            for (AtomId &id : p.connections)
                id = atomMap.value(id);
            for (auto &group : p.hapto)
                for (AtomId &id : group)
                    id = atomMap.value(id);
            // Remap colliding part external ID safely instead of failing.
            const QString useExt = d.resolvePart(ext).valid() ? QString() : ext;
            partMap.insert(srcPid, d.addPart(std::move(p), useExt));
        }
        QHash<ChainId, ChainId> chainMap;
        for (const auto &c : fragment.chains()) {
            const QString ext = fragment.externalId(c.id);
            const QString useExt = d.resolveChain(ext).valid() ? QString() : ext;
            chainMap.insert(c.id, d.createChain(useExt));
        }
        QHash<ResidueId, ResidueId> resMap;
        for (auto r : fragment.residues()) {
            const ResidueId srcRid = r.id;
            const QString ext = fragment.externalId(srcRid);
            if (r.chain.valid())
                r.chain = chainMap.value(r.chain);
            for (auto it = r.atoms.begin(); it != r.atoms.end(); ++it)
                it.value() = atomMap.value(it.value());
            const QString useExt = d.resolveResidue(ext).valid() ? QString() : ext;
            resMap.insert(srcRid, d.addResidue(std::move(r), useExt));
        }
        for (const auto &c : fragment.chains()) {
            ResidueIds seq;
            seq.reserve(c.residues.size());
            for (ResidueId rid : c.residues)
                seq << resMap.value(rid);
            d.setChainResidues(chainMap.value(c.id), seq);
        }
        for (auto c : fragment.centers()) {
            c.atom = atomMap.value(c.atom);
            for (auto &site : c.sites) {
                if (site.part.valid())
                    site.part = partMap.value(site.part);
                for (AtomId &donor : site.donors)
                    donor = atomMap.value(donor);
            }
            d.setCenter(std::move(c));
        }
    });
    return added;
}

PointChargeId addPointCharge(Document &d, const Vec &position, double charge) {
    PointCharge q;
    q.position = position;
    q.charge = charge;
    return d.addPointCharge(std::move(q));
}

void setPointCharge(Document &d, PointChargeId id, const Vec &position, double charge) {
    d.setPointCharge(id, position, charge);
}

void removePointCharge(Document &d, PointChargeId id) {
    d.removePointCharge(id);
}

QString structureReport(const Document &d) {
    QStringList lines = d.validate();
    int electrons = -d.charge();
    for (const auto &a : d.atoms())
        if (!a.ghost)
            electrons += element(a.element).number;
    const int mult = d.multiplicity();
    lines << tr("%1 原子 / %2 結合 / %3\n形式電荷合計: %4 / 設定電荷: %5 / 多重度: %6")
                 .arg(d.atomCount())
                 .arg(d.bonds().size())
                 .arg(d.formula())
                 .arg(d.formalCharge())
                 .arg(d.charge())
                 .arg(mult);
    if (electrons < 0 || mult < 1 || mult > electrons + 1 || (electrons + mult) % 2 != 1)
        lines << tr("電子数と多重度の組合せを確認してください。");
    if (!d.hasCenters() && d.formalCharge() != d.charge())
        lines << tr("形式電荷の合計と設定電荷が異なります。");
    const auto doubles = aromaticDoubleBonds(d);
    for (int i = 0; i < d.atomCount(); ++i) {
        const auto &a = d.atomAt(i);
        const double used = valenceUsed(d, a.id, d.bondIndicesAt(i), doubles);
        const int expected = valence(a, used);
        if (!a.ghost && expected >= 0 && std::abs(used - expected) > .1)
            lines << tr("%1%2: 結合次数合計 %3（目安 %4）").arg(a.element).arg(i + 1).arg(used).arg(expected);
    }
    // Coordination centers: free sites, and the total charge their oxidation numbers suggest.
    for (const auto &c : d.centers()) {
        if (!d.contains(c.atom))
            continue;
        const auto &sites = c.sites;
        const auto open = std::count_if(sites.begin(), sites.end(),
                                        [](const CoordinationSite &s) { return !s.occupied(); });
        if (open)
            lines << tr("%1%2: 配位サイト %3 のうち %n "
                        "が空いています（配位子を置くか、配位形状を変えてください）。",
                        nullptr, int(open))
                         .arg(d.atom(c.atom).element)
                         .arg(d.indexOf(c.atom) + 1)
                         .arg(sites.size());
    }
    if (d.hasCenters() && d.expectedCharge() != d.charge())
        lines << tr("配位中心の酸化数（補助）と配位子の形式電荷から見込まれる全電荷は %1 ですが、設定電荷は "
                    "%2 です。")
                     .arg(d.expectedCharge())
                     .arg(d.charge());
    if (lines.size() == 1)
        lines << tr("問題は見つかりませんでした。");
    return lines.join('\n');
}
} // namespace mf
