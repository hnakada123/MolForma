// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/site.h"
#include "editing/operations.h"
#include "editing/peptide.h"
#include "foundation/i18n.h"
#include "model/topology.h"

namespace mf {
namespace {
bool metal(const QString &symbol) {
    return element(symbol).metal();
}
// The ions of the PDB's chemical component dictionary, by their names, with their charges.
const QHash<QString, int> &ions() {
    static const QHash<QString, int> charges{{"ZN", 2},  {"MG", 2},  {"CA", 2},  {"MN", 2},   {"MN3", 3},
                                             {"FE2", 2}, {"FE", 3},  {"CU", 2},  {"CU1", 1},  {"CO", 2},
                                             {"3CO", 3}, {"NI", 2},  {"CD", 2},  {"HG", 2},   {"SR", 2},
                                             {"BA", 2},  {"NA", 1},  {"K", 1},   {"LI", 1},   {"RB", 1},
                                             {"CS", 1},  {"CL", -1}, {"BR", -1}, {"IOD", -1}, {"F", -1}};
    return charges;
}
bool ion(const Residue &r) {
    return r.atoms.size() == 1 && ions().contains(r.code);
}
// The charged groups of amino acids at pH 7, their charge spread over the atoms that share it.
QVector<std::pair<QString, double>> groupCharges(const QString &code) {
    if (code == "ASP")
        return {{"OD1", -.5}, {"OD2", -.5}};
    if (code == "GLU")
        return {{"OE1", -.5}, {"OE2", -.5}};
    if (code == "LYS")
        return {{"NZ", 1}};
    if (code == "ARG")
        return {{"NE", 1. / 3}, {"NH1", 1. / 3}, {"NH2", 1. / 3}};
    if (code == "HIP")
        return {{"ND1", .5}, {"NE2", .5}};
    if (code == "CYM")
        return {{"SG", -1}};
    if (code == "SO4")
        return {{"O1", -.5}, {"O2", -.5}, {"O3", -.5}, {"O4", -.5}};
    return {};
}
// An end of a chain: an atom bonded only to atoms of its own residue.
bool chainEnd(const Document &d, const Residue &r, AtomId atom) {
    if (!d.contains(atom))
        return false;
    for (AtomId n : d.neighbors(atom))
        if (d.residueOf(n) != r.id)
            return false;
    return true;
}
// The point charges that the atoms not kept leave (SiteCutOptions::charges).
QVector<PointCharge> surroundings(const Document &d, const QVector<bool> &keep, double radius) {
    QVector<PointCharge> out;
    QSet<AtomId> registered;
    QVector<Vec> kept;
    for (int i = 0; i < d.atomCount(); ++i)
        if (keep[i])
            kept << d.atomAt(i).position;
    const auto add = [&](AtomId id, double charge) {
        const int i = d.indexOf(id);
        if (i < 0 || keep[i] || !charge ||
            std::none_of(
                kept.begin(), kept.end(),
                [&](const Vec &p) { return (p - d.atomAt(i).position).squaredNorm() <= radius * radius; }))
            return;
        PointCharge q;
        q.position = d.atomAt(i).position;
        q.charge = charge;
        q.source = "site";
        out << q;
    };
    for (const auto &r : d.residues()) {
        for (const auto &id : r.atoms)
            registered.insert(id);
        if (ion(r)) {
            add(r.atoms.first(), ions()[r.code]);
        } else if (aminoResidue(r) || r.code == "SO4") {
            for (const auto &[name, charge] : groupCharges(r.code))
                add(r.atoms.value(name), charge);
            if (!aminoResidue(r))
                continue;
            if (chainEnd(d, r, r.atoms.value("N")))
                add(r.atoms.value("N"), 1);
            if (r.atoms.contains("OXT")) {
                add(r.atoms.value("O"), -.5);
                add(r.atoms.value("OXT"), -.5);
            }
        } else if (!waterResidue(r.code)) {
            for (const auto &id : r.atoms)
                add(id, d.atom(id).charge);
        }
    }
    for (const auto &a : d.atoms())
        if (!registered.contains(a.id))
            add(a.id, a.charge);
    return out;
}
} // namespace
AtomIds siteAtoms(const Document &d, const AtomIds &center, const SiteOptions &options) {
    const auto centerAtoms = d.indicesOf(center);
    if (centerAtoms.isEmpty())
        fail(tr("中心にする原子（配位子や残基）を選択してください。"));
    const Topology topology(d);
    const int n = d.atomCount();
    // The units that come whole: residues, and the molecules of the atoms outside residues.
    QVector<int> unit(n, -1);
    QVector<QVector<int>> units;
    QHash<ResidueId, int> residueUnit;
    for (int i = 0; i < n; ++i)
        if (const ResidueId residue = d.residueOf(d.atomAt(i).id); residue.valid()) {
            auto it = residueUnit.find(residue);
            if (it == residueUnit.end()) {
                it = residueUnit.insert(residue, int(units.size()));
                units.emplaceBack();
            }
            unit[i] = *it;
            units[*it] << i;
        }
    for (int i = 0; i < n; ++i)
        if (unit[i] < 0) {
            unit[i] = int(units.size());
            QVector<int> molecule{i};
            for (int k = 0; k < molecule.size(); ++k)
                for (int m : topology.neighbors(molecule[k]))
                    if (unit[m] < 0) {
                        unit[m] = unit[i];
                        molecule << m;
                    }
            units << molecule;
        }
    const auto water = [&](int u) {
        int oxygens = 0;
        for (int i : units[u])
            if (d.atomAt(i).element == "O")
                ++oxygens;
            else if (d.atomAt(i).element != "H")
                return false;
        return oxygens == 1 && units[u].size() <= 3;
    };
    QVector<bool> chosen(n), taken(units.size());
    for (int c : centerAtoms)
        chosen[c] = true;
    const double limit = options.radius * options.radius;
    for (int i = 0; i < n; ++i) {
        if (chosen[i] || (!options.waters && water(unit[i])))
            continue;
        const auto &position = d.atomAt(i).position;
        if (std::none_of(centerAtoms.begin(), centerAtoms.end(),
                         [&](int c) { return (position - d.atomAt(c).position).squaredNorm() <= limit; }))
            continue;
        chosen[i] = true;
        if (options.wholeResidues)
            taken[unit[i]] = true;
    }
    if (options.wholeResidues) {
        for (int c : centerAtoms)
            taken[unit[c]] = true;
        for (int i = 0; i < n; ++i)
            chosen[i] = chosen[i] || taken[unit[i]];
    }
    // A hydrogen goes with its atom: none is left without it, nor left behind by it.
    for (int i = 0; i < n; ++i)
        if (d.atomAt(i).element == "H")
            for (int m : topology.neighbors(i))
                if (d.atomAt(m).element != "H") {
                    chosen[i] = chosen[m];
                    break;
                }
    AtomIds out;
    for (int i = 0; i < n; ++i)
        if (chosen[i])
            out << d.atomAt(i).id;
    return out;
}
AtomIds cutOutSite(Document &d, const AtomIds &kept, const SiteCutOptions &options) {
    if (kept.isEmpty())
        fail(tr("切り出す原子を選択してください。"));
    QVector<bool> keep(d.atomCount());
    for (int i : d.indicesOf(kept))
        keep[i] = true;
    struct Link {
        AtomId atom;
        Vec position;
    };
    QVector<Link> links;
    for (const auto &bond : d.bonds()) {
        const int a = d.indexOf(bond.a), b = d.indexOf(bond.b);
        if (a < 0 || b < 0 || keep[a] == keep[b])
            continue;
        const auto &inside = d.atomAt(keep[a] ? a : b), &outside = d.atomAt(keep[a] ? b : a);
        if (bond.kind == BondKind::Dative || inside.element == "H" || inside.ghost || metal(inside.element) ||
            metal(outside.element))
            continue;
        const Vec along = (outside.position - inside.position).normalized();
        links.append(
            {inside.id, inside.position + along * (element(inside.element).radius + element("H").radius)});
    }
    const auto charges =
        options.charges ? surroundings(d, keep, options.chargeRadius) : QVector<PointCharge>();
    AtomIds removed, added;
    for (int i = 0; i < d.atomCount(); ++i)
        if (!keep[i])
            removed << d.atomAt(i).id;
    followingCharge(d, [&] {
        d.removeAtoms(removed);
        for (const auto &link : links) {
            Atom hydrogen;
            hydrogen.element = "H";
            hydrogen.position = link.position;
            const AtomId hid = d.addAtom(std::move(hydrogen));
            d.setBond(link.atom, hid, BondKind::Single);
            added << hid;
        }
        if (options.fixCuts)
            for (const auto &link : links)
                d.updateAtom(link.atom, [](Atom &a) { a.fixed = true; });
        for (const auto &q : charges)
            d.addPointCharge(q);
    });
    if (options.hydrogens)
        protonate(d);
    return added;
}
void protonate(Document &d) {
    followingCharge(d, [&] {
        const auto setKind = [&](AtomId a, AtomId b, BondKind kind) {
            if (!a.valid() || !b.valid())
                return;
            if (const auto *bond = d.bond(a, b); bond && bond->kind != kind)
                d.setBond(a, b, kind, bond->source);
        };
        const auto boundToMetal = [&](AtomId id) {
            if (!d.contains(id))
                return false;
            for (AtomId n : d.neighbors(id))
                if (metal(d.atom(n).element))
                    return true;
            return false;
        };
        // Bonds to metals: dative bonds from the donor, which hydrogens do not count as a valence.
        struct DativeFlip {
            AtomId donor, metalAtom;
            BondSource source;
        };
        QVector<DativeFlip> toDative;
        for (const auto &bond : d.bonds()) {
            const bool a = metal(d.atom(bond.a).element), b = metal(d.atom(bond.b).element);
            if (a == b || bond.kind == BondKind::Dative)
                continue;
            toDative << DativeFlip{a ? bond.b : bond.a, a ? bond.a : bond.b, bond.source};
        }
        for (const auto &f : toDative)
            d.setBond(f.donor, f.metalAtom, BondKind::Dative, f.source);
        for (int idx = 0; idx < d.residues().size(); ++idx) {
            const auto r = d.residues()[idx];
            const auto charge = [&](const char *name, int value) {
                if (const AtomId id = r.atoms.value(name); id.valid())
                    d.updateAtom(id, [value](Atom &a) { a.charge = value; });
            };
            // A carboxylate: the double bond to the oxygen the geometry gave it (else the first), the
            // charge or the hydrogen on the other.
            const auto carboxylate = [&](const char *c, const char *o1, const char *o2, bool charged) {
                const AtomId cid = r.atoms.value(c), o1id = r.atoms.value(o1), o2id = r.atoms.value(o2);
                const auto *first = d.bond(cid, o1id), *second = d.bond(cid, o2id);
                if (!first || !second)
                    return;
                const bool swapped = second->kind == BondKind::Double && first->kind != BondKind::Double;
                setKind(cid, swapped ? o2id : o1id, BondKind::Double);
                setKind(cid, swapped ? o1id : o2id, BondKind::Single);
                charge(swapped ? o2 : o1, 0);
                charge(swapped ? o1 : o2, charged ? -1 : 0);
            };
            if (ion(r)) {
                d.updateAtom(r.atoms.first(), [&](Atom &a) { a.charge = ions()[r.code]; });
                continue;
            }
            if (r.code == "SO4") { // Sulfate: two S=O, two S–O−.
                for (const auto *o : {"O1", "O2", "O3", "O4"}) {
                    const bool single = o == QString("O3") || o == QString("O4");
                    setKind(r.atoms.value("S"), r.atoms.value(o),
                            single ? BondKind::Single : BondKind::Double);
                    charge(o, single ? -1 : 0);
                }
                continue;
            }
            if (!aminoResidue(r))
                continue;
            charge("N", chainEnd(d, r, r.atoms.value("N")) ? 1 : 0);
            if (r.atoms.contains("OXT"))
                carboxylate("C", "O", "OXT", true);
            const auto &code = r.code;
            if (code == "ASP" || code == "ASH")
                carboxylate("CG", "OD1", "OD2", code == "ASP");
            else if (code == "GLU" || code == "GLH")
                carboxylate("CD", "OE1", "OE2", code == "GLU");
            else if (code == "LYS" || code == "LYN")
                charge("NZ", code == "LYS" ? 1 : 0);
            else if (code == "CYS" || code == "CYM")
                charge("SG", code == "CYM" || boundToMetal(r.atoms.value("SG")) ? -1 : 0);
            else if (code == "ARG") {
                // The charge on the nitrogen of the C=N bond, as the geometry gave it (else NH2).
                QString charged = "NH2";
                for (const auto *n : {"NE", "NH1", "NH2"})
                    if (const auto *bond = d.bond(r.atoms.value("CZ"), r.atoms.value(n));
                        bond && bond->kind == BondKind::Double)
                        charged = n;
                for (const auto *n : {"NE", "NH1", "NH2"}) {
                    setKind(r.atoms.value("CZ"), r.atoms.value(n),
                            charged == n ? BondKind::Double : BondKind::Single);
                    charge(n, charged == n ? 1 : 0);
                }
            } else if (QStringList{"HIS", "HID", "HIE", "HIP"}.contains(code)) {
                // The tautomer as a Kekulé structure: the nitrogen with two single bonds takes the hydrogen.
                const bool nd1 = boundToMetal(r.atoms.value("ND1")), ne2 = boundToMetal(r.atoms.value("NE2"));
                QString state = code == "HIS" ? (ne2 && !nd1 ? "HID" : "HIE") : code;
                const auto ring = [&](const char *a, const char *b, BondKind kind) {
                    setKind(r.atoms.value(a), r.atoms.value(b), kind);
                };
                ring("CG", "CD2", BondKind::Double);
                ring("CG", "ND1", BondKind::Single);
                ring("ND1", "CE1", state == "HID" ? BondKind::Single : BondKind::Double);
                ring("CE1", "NE2", state == "HID" ? BondKind::Double : BondKind::Single);
                ring("NE2", "CD2", BondKind::Single);
                charge("ND1", state == "HIP" ? 1 : 0);
                charge("NE2", 0);
                Residue updated = r;
                updated.state = state;
                d.updateResidue(updated);
            }
        }
        completeHydrogens(d);
    });
}
} // namespace mf
