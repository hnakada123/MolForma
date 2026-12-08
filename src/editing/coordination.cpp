// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/coordination.h"
#include "editing/coordination_geometry.h"
#include "foundation/i18n.h"
#include <algorithm>
#include <cmath>

namespace mf {
QStringList geometryNames() {
    return {"linear",
            "trigonal_planar",
            "tetrahedral",
            "square_planar",
            "trigonal_bipyramidal",
            "square_pyramidal",
            "octahedral",
            "pentagonal_bipyramidal",
            "square_antiprismatic",
            "dodecahedral",
            "tricapped_trigonal_prismatic",
            "capped_square_antiprismatic"};
}
QStringList geometryLabels() {
    return {tr("直線"),           tr("三角平面"), tr("四面体"),     tr("平面四角形"),
            tr("三方両錐"),       tr("四角錐"),   tr("八面体"),     tr("五方両錐"),
            tr("四方逆プリズム"), tr("十二面体"), tr("三冠三角柱"), tr("一冠四方逆プリズム")};
}
QVector<Vec> siteVectors(const QString &g) {
    auto sph = [](double t, double p) {
        t *= M_PI / 180;
        p *= M_PI / 180;
        return Vec(std::sin(t) * std::cos(p), std::sin(t) * std::sin(p), std::cos(t));
    };
    QVector<Vec> out;
    const int i = geometryNames().indexOf(g);
    if (i == 0)
        out = {Vec::UnitX(), -Vec::UnitX()};
    else if (i == 1 || i == 4) {
        out = {Vec(1, 0, 0), Vec(-.5, std::sqrt(3.) / 2, 0), Vec(-.5, -std::sqrt(3.) / 2, 0)};
        if (i == 4)
            out << Vec::UnitZ() << -Vec::UnitZ();
    } else if (i == 2)
        out = {Vec(1, 1, 1), Vec(1, -1, -1), Vec(-1, 1, -1), Vec(-1, -1, 1)};
    else if (i == 3 || i == 5 || i == 6) {
        out = {Vec::UnitX(), Vec::UnitY(), -Vec::UnitX(), -Vec::UnitY()};
        if (i >= 5)
            out << Vec::UnitZ();
        if (i == 6)
            out << -Vec::UnitZ();
    } else if (i == 7) {
        for (int k = 0; k < 5; ++k)
            out << sph(90, 72 * k);
        out << Vec::UnitZ() << -Vec::UnitZ();
    } else if (i == 8 || i == 11) {
        if (i == 11)
            out << Vec::UnitZ();
        for (int k = 0; k < 4; ++k)
            out << sph(i == 8 ? 57.13 : 68.86, 90 * k);
        for (int k = 0; k < 4; ++k)
            out << sph(i == 8 ? 122.87 : 126.96, 90 * k + 45);
    } else if (i == 9)
        out = {sph(37.33, 0),  sph(37.33, 180), sph(142.67, 90), sph(142.67, 270),
               sph(71.39, 90), sph(71.39, 270), sph(108.61, 0),  sph(108.61, 180)};
    else if (i == 10) {
        for (int k = 0; k < 3; ++k)
            out << sph(44.69, 120 * k);
        for (int k = 0; k < 3; ++k)
            out << sph(135.31, 120 * k);
        for (int k = 0; k < 3; ++k)
            out << sph(90, 120 * k + 60);
    } else
        fail(tr("未知の配位形状です。"));
    for (auto &v : out)
        v.normalize();
    return out;
}
Center center(const Document &d, AtomId id) {
    if (const auto *c = d.findCenter(id))
        return *c;
    fail(tr("配位中心を選択してください。"));
}
void updateCenter(Document &d, const Center &c) {
    d.setCenter(c);
}
static QVector<CoordinationSite> sitesOf(const QString &geometry, double distance) {
    QVector<CoordinationSite> sites;
    for (const auto &direction : siteVectors(geometry)) {
        CoordinationSite site;
        site.direction = direction;
        site.distance = distance;
        sites << site;
    }
    return sites;
}
// Coordination edits keep the total charge in step with the oxidation states and the ligands' formal
// charges (followingCharge).
AtomId addCenter(Document &d, const QString &symbol, const QString &geometry, const Vec &position,
                 double distance, int oxidation) {
    if (distance <= 0)
        fail(tr("配位距離は正の値にしてください。"));
    element(symbol);
    Atom a;
    a.element = symbol;
    a.position = d.isEmpty() ? Vec::Zero() : position;
    AtomId centerId;
    followingCharge(d, [&] {
        centerId = d.addAtom(std::move(a));
        Center c;
        c.atom = centerId;
        c.geometry = geometry;
        c.oxidation = oxidation;
        c.sites = sitesOf(geometry, distance);
        d.setCenter(std::move(c));
    });
    return centerId;
}
void setOxidation(Document &d, AtomId id, int oxidation) {
    auto c = center(d, id);
    c.oxidation = oxidation;
    followingCharge(d, [&] { d.setCenter(std::move(c)); });
}
int ligandSites(const Template &t) {
    return t.ligandSiteCount();
}
int ligandSites(const Part &p) {
    return int(p.connections.size() + p.hapto.size());
}

static PlacedPart bindLigand(Document &d, AtomId id, const QList<int> &indices, const Template &t,
                             double twist, bool keep = false) {
    validateTemplate(t);
    const auto c = center(d, id);
    const int needed = ligandSites(t);
    if (needed < 1 || indices.size() != needed)
        fail(tr("配位子の供与原子数（η配位は1つ）に合う %n サイトを選択してください。", nullptr,
                std::max(needed, 1)));
    QSet<int> distinct;
    QVector<TargetSiteSpec> targetSites;
    targetSites.reserve(indices.size());
    for (int i : indices) {
        if (i < 0 || i >= c.sites.size() || distinct.contains(i) || c.sites[i].occupied())
            fail(tr("サイトが占有済み、重複、または範囲外です。"));
        distinct.insert(i);
        targetSites << TargetSiteSpec{c.sites[i].direction, c.sites[i].distance};
    }

    LigandGeometryInput input;
    input.positions.reserve(t.atoms.size());
    input.elements.reserve(t.atoms.size());
    for (const auto &a : t.atoms) {
        input.positions << a.position;
        input.elements << a.element;
    }
    input.bonds.reserve(t.bonds.size());
    for (const auto &b : t.bonds)
        input.bonds << std::pair{b.a, b.b};
    input.donors = t.connections;
    input.hapto = t.hapto;
    input.metalCenter = t.center;

    const auto &centerAtom = d.atom(id);
    const auto fit =
        solveLigandPlacement(centerAtom.position, centerAtom.element, targetSites, input, twist, keep);

    auto p = instantiate(d, t, fit.positions);
    d.setPartPlacementMeta(p.id, twist, fit.fittedMode);

    QVector<AtomIds> eta;
    eta.reserve(t.hapto.size());
    for (const auto &g : t.hapto) {
        AtomIds ids;
        ids.reserve(g.size());
        for (int m : g)
            ids << p.mapping[m];
        eta << std::move(ids);
    }
    if (!eta.isEmpty())
        d.setPartAnchors(p.id, p.connections, eta);

    for (int k = 0; k < fit.siteOrder.size(); ++k) {
        const int siteIdx = indices[fit.siteOrder[k]];
        if (k < t.connections.size()) {
            const AtomId donor = p.mapping[t.connections[k]];
            d.occupySite(id, siteIdx, p.id, {donor});
            d.setBond(donor, id, BondKind::Dative, BondSource::Explicit);
        } else {
            const auto &members = eta[k - t.connections.size()];
            d.occupySite(id, siteIdx, p.id, members);
            for (AtomId m : members)
                d.setBond(m, id, BondKind::Dative, BondSource::Explicit);
        }
    }
    return p;
}

PlacedPart placeLigand(Document &d, AtomId id, const QList<int> &indices, const Template &t, double twist) {
    PlacedPart placed;
    followingCharge(d, [&] { placed = bindLigand(d, id, indices, t, twist); });
    return placed;
}

static void refitCenter(Document &d, AtomId id, const QVector<std::pair<PartId, QVector<int>>> &placements) {
    const auto c = center(d, id);
    const auto &centerAtom = d.atom(id);
    for (const auto &[partId, idx] : placements) {
        const auto *part = d.findPart(partId);
        if (!part)
            continue;
        QVector<TargetSiteSpec> targetSites;
        targetSites.reserve(idx.size());
        for (int i : idx) {
            if (i < 0 || i >= c.sites.size())
                fail(tr("占有サイトより少ない配位数には変更できません。"));
            targetSites << TargetSiteSpec{c.sites[i].direction, c.sites[i].distance};
        }
        const auto &oldIds = part->atoms;
        QHash<AtomId, int> localIndex;
        localIndex.reserve(oldIds.size());
        LigandGeometryInput input;
        input.positions.reserve(oldIds.size());
        input.elements.reserve(oldIds.size());
        for (int i = 0; i < oldIds.size(); ++i) {
            const auto &a = d.atom(oldIds[i]);
            localIndex.insert(oldIds[i], i);
            input.positions << a.position;
            input.elements << a.element;
        }
        for (const auto &bond : d.bonds()) {
            const auto ia = localIndex.constFind(bond.a), ib = localIndex.constFind(bond.b);
            if (ia != localIndex.cend() && ib != localIndex.cend())
                input.bonds << std::pair{*ia, *ib};
        }
        for (AtomId donor : part->connections)
            input.donors << localIndex.value(donor, -1);
        for (const auto &g : part->hapto) {
            QVector<int> members;
            members.reserve(g.size());
            for (AtomId m : g)
                members << localIndex.value(m, -1);
            input.hapto << std::move(members);
        }
        if (part->fitted)
            input.metalCenter = centerAtom.position;

        const auto fit =
            solveLigandPlacement(centerAtom.position, centerAtom.element, targetSites, input, 0.0, true);
        for (int i = 0; i < oldIds.size(); ++i) {
            const auto &atom = d.atom(oldIds[i]);
            if (atom.fixed && (fit.positions[i] - atom.position).norm() > 1e-7)
                fail(tr("固定原子を動かせません。"));
        }
        for (int i = 0; i < oldIds.size(); ++i)
            d.setAtomPosition(oldIds[i], fit.positions[i]);
        for (int k = 0; k < idx.size(); ++k) {
            const AtomIds donors = k < part->connections.size() ? AtomIds{part->connections[k]}
                                                                : part->hapto[k - part->connections.size()];
            d.occupySite(id, idx[k], partId, donors);
        }
    }
}

static QVector<std::pair<PartId, QVector<int>>> centerPlacements(const Document &d, AtomId centerId) {
    QVector<std::pair<PartId, QVector<int>>> out;
    for (const auto &p : d.parts())
        if (const auto placement = d.ligandPlacement(p.id); placement && placement->center == centerId)
            out.append({p.id, placement->sites});
    return out;
}

void adjustCenter(Document &d, AtomId id, const QString &geometry, double distance, int oxidation) {
    auto c = center(d, id);
    if (distance <= 0)
        fail(tr("配位距離は正の値にしてください。"));
    const auto placements = centerPlacements(d, id);
    c.geometry = geometry;
    c.sites = sitesOf(geometry, distance);
    c.oxidation = oxidation;
    followingCharge(d, [&] {
        d.setCenter(std::move(c));
        refitCenter(d, id, placements);
    });
}

void moveLigand(Document &d, PartId partId, const QList<int> &sites,
                const std::optional<Template> &replacement, double twist) {
    const auto *p = d.findPart(partId);
    const auto placement = p ? d.ligandPlacement(partId) : std::nullopt;
    if (!p || !placement)
        fail(tr("配位子を選択してください。"));
    const AtomId centerId = placement->center;
    if (!replacement) {
        const auto c = center(d, centerId);
        if (sites.size() != ligandSites(*p))
            fail(tr("供与原子数（η配位は1つ）と同じサイト数を指定してください。"));
        QSet<int> unique;
        for (int i : sites) {
            if (i < 0 || i >= c.sites.size() || unique.contains(i))
                fail(tr("サイト番号が不正です。"));
            unique.insert(i);
            if (c.sites[i].part.valid() && c.sites[i].part != partId)
                fail(tr("移動先サイトは占有されています。"));
        }
        d.clearPartSites(centerId, partId);
        refitCenter(d, centerId, {{partId, QVector<int>(sites.begin(), sites.end())}});
        return;
    }
    const AtomIds atoms = p->atoms;
    followingCharge(d, [&] {
        d.removeAtoms(atoms);
        bindLigand(d, centerId, sites, *replacement, twist);
    });
}

void setSiteDirection(Document &d, AtomId id, const QList<int> &indices, const Vec &direction,
                      double distance) {
    if (indices.isEmpty() || distance <= 0)
        fail(tr("サイト番号と正の距離を指定してください。"));
    const Vec dir = unit(direction);
    const auto c = center(d, id);
    for (int i : indices)
        if (i < 0 || i >= c.sites.size())
            fail(tr("サイト番号が範囲外です。"));
    const auto placements = centerPlacements(d, id);
    for (int i : indices)
        d.setSiteGeometry(id, i, dir, distance);
    refitCenter(d, id, placements);
}

void swapLigands(Document &d, AtomId id, int first, int second) {
    const auto c = center(d, id);
    if (first < 0 || second < 0 || first >= c.sites.size() || second >= c.sites.size() || first == second)
        fail(tr("異なる2サイトを指定してください。"));
    const PartId a = c.sites[first].part, b = c.sites[second].part;
    if (!a.valid() || !b.valid() || a == b)
        fail(tr("異なる配位子で占有された2サイトが必要です。"));
    const auto pa = d.ligandPlacement(a), pb = d.ligandPlacement(b);
    if (!pa || !pb || pa->sites.size() != 1 || pb->sites.size() != 1)
        fail(tr("サイト交換は2つの単座配位子で行ってください。"));
    d.clearSite(id, first);
    d.clearSite(id, second);
    refitCenter(d, id, {{a, {second}}, {b, {first}}});
}
} // namespace mf
