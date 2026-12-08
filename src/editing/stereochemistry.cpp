// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/stereochemistry.h"
#include "editing/library.h"
#include "editing/peptide.h"
#include "foundation/i18n.h"
#include "model/topology.h"
#include <algorithm>
#include <memory>
#ifdef MOLFORMA_HAS_RDKIT
#include <GraphMol/Atom.h>
#include <GraphMol/Bond.h>
#if __has_include(<GraphMol/CIPLabeler/CIPLabeler.h>)
#include <GraphMol/CIPLabeler/CIPLabeler.h>
#else
#include <CIPLabeler/CIPLabeler.h> // Where RDKit 2023.09 is installed by Ubuntu 24.04.
#endif
#include <GraphMol/Conformer.h>
#include <GraphMol/MolOps.h>
#include <GraphMol/QueryAtom.h>
#include <GraphMol/QueryBond.h>
#include <GraphMol/QueryOps.h>
#include <GraphMol/RWMol.h>
#include <GraphMol/Substruct/SubstructMatch.h>
#endif
namespace mf {
bool hasStereochemistryBackend() {
#ifdef MOLFORMA_HAS_RDKIT
    return true;
#else
    return false;
#endif
}
#ifdef MOLFORMA_HAS_RDKIT
static std::unique_ptr<RDKit::RWMol> rdMol(const Document &d) {
    auto mol = std::make_unique<RDKit::RWMol>();
    QHash<AtomId, unsigned int> indices;
    indices.reserve(d.atomCount());
    for (const auto &a : d.atoms()) {
        if (a.ghost)
            fail(tr("ゴースト原子を含む構造の立体判定には対応していません。"));
        auto *atom = new RDKit::Atom(element(a.element).number);
        atom->setFormalCharge(a.charge);
        atom->setNumRadicalElectrons(a.radical);
        atom->setNoImplicit(true);
        if (a.isotope)
            atom->setIsotope(a.isotope);
        indices[a.id] = mol->addAtom(atom, true, true);
    }
    for (const auto &b : d.bonds()) {
        auto type = b.kind == BondKind::Double     ? RDKit::Bond::DOUBLE
                    : b.kind == BondKind::Triple   ? RDKit::Bond::TRIPLE
                    : b.kind == BondKind::Aromatic ? RDKit::Bond::AROMATIC
                    : b.kind == BondKind::Dative   ? RDKit::Bond::DATIVE
                                                   : RDKit::Bond::SINGLE;
        mol->addBond(indices[b.a], indices[b.b], type);
        if (type == RDKit::Bond::AROMATIC) {
            mol->getAtomWithIdx(indices[b.a])->setIsAromatic(true);
            mol->getAtomWithIdx(indices[b.b])->setIsAromatic(true);
            mol->getBondBetweenAtoms(indices[b.a], indices[b.b])->setIsAromatic(true);
        }
    }
    auto *conf = new RDKit::Conformer(d.atomCount());
    conf->set3D(true);
    for (int i = 0; i < d.atomCount(); ++i) {
        auto p = d.atomAt(i).position;
        conf->setAtomPos(i, RDGeom::Point3D(p.x(), p.y(), p.z()));
    }
    mol->addConformer(conf, true);
    mol->updatePropertyCache(false);
    return mol;
}
#endif
void recordStereo(Document &d) {
#ifdef MOLFORMA_HAS_RDKIT
    auto mol = rdMol(d);
    RDKit::MolOps::sanitizeMol(*mol);
    RDKit::MolOps::assignStereochemistryFrom3D(*mol);
    RDKit::CIPLabeler::assignCIPLabels(*mol, 1000000);
    for (unsigned int i = 0; i < mol->getNumAtoms(); ++i) {
        std::string label;
        auto *a = mol->getAtomWithIdx(i);
        const QString cip = a->getPropIfPresent("_CIPCode", label) ? QString::fromStdString(label) : "";
        const int chiralTag = int(a->getChiralTag());
        d.updateAtomAt(int(i), [&](Atom &atom) {
            atom.stereo = cip;
            auto meta = atom.extra["metadata"].toObject();
            meta["chiral_tag"] = chiralTag;
            atom.extra["metadata"] = meta;
        });
    }
    const int bondCount = int(d.bonds().size());
    for (int i = 0; i < bondCount; ++i) {
        const auto &b = d.bonds()[i];
        auto *bond = mol->getBondBetweenAtoms(d.indexOf(b.a), d.indexOf(b.b));
        auto stereo = bond->getStereo();
        const QString label = stereo == RDKit::Bond::STEREOE || stereo == RDKit::Bond::STEREOTRANS ? "E"
                              : stereo == RDKit::Bond::STEREOZ || stereo == RDKit::Bond::STEREOCIS ? "Z"
                                                                                                   : "";
        d.setBondStereo(b.a, b.b, label);
    }
#else
    Q_UNUSED(d);
    fail(tr("立体判定にはRDKit C++ライブラリを有効にしてビルドしてください。"));
#endif
}
#ifdef MOLFORMA_HAS_RDKIT
// The formal charge a structure read without charges (XYZ) implies from its hydrogens and bonds: a
// carboxylate, phenolate or thiolate O/S with one bond and no hydrogen (−1), and an ammonium or
// iminium N with four bonds (+1). Aromatic rings are left to the caller (histidine).
static void impliedCharge(Document &d, AtomId id) {
    const auto &a = d.atom(id);
    if (a.charge || a.radical)
        return;
    double order = 0;
    int hydrogens = 0;
    const int i = d.indexOf(id);
    for (int k : d.bondIndicesAt(i)) {
        const auto &b = d.bonds()[k];
        if (b.kind == BondKind::Dative)
            continue;
        if (b.kind == BondKind::Aromatic)
            return;
        order += b.order();
        const AtomId other = b.a == id ? b.b : b.a;
        hydrogens += d.atom(other).element == "H";
    }
    if ((a.element == "O" || a.element == "S") && order == 1 && !hydrogens)
        d.updateAtom(id, [](Atom &atom) { atom.charge = -1; });
    else if (a.element == "N" && order == 4)
        d.updateAtom(id, [](Atom &atom) { atom.charge = 1; });
}
// A cap at the free end of a recognized chain: the acetyl C=O–CH3 on the first residue's N, or the
// N-methylamide N(H)–CH3 on the last residue's C. Returns its atoms named as when built.
static QMap<QString, AtomId> recognizedCap(const Document &d, AtomId end, bool ace,
                                           const QSet<AtomId> &taken) {
    const auto hydrogensOf = [&](AtomId id) {
        AtomIds out;
        for (AtomId h : d.neighbors(id, false))
            if (d.atom(h).element == "H")
                out << h;
        return out;
    };
    for (AtomId first : d.neighbors(end, false)) {
        if (taken.contains(first) || d.atom(first).element != (ace ? "C" : "N"))
            continue;
        AtomId oxygen, methyl;
        int others = 0;
        for (AtomId other : d.neighbors(first, false)) {
            if (other == end || d.atom(other).element == "H")
                continue;
            if (ace && d.atom(other).element == "O" && d.bond(first, other)->kind == BondKind::Double)
                oxygen = other;
            else if (d.atom(other).element == "C" && hydrogensOf(other).size() == 3)
                methyl = other;
            else
                ++others;
        }
        if (!methyl.valid() || others || (ace && !oxygen.valid()) || (!ace && hydrogensOf(first).size() != 1))
            continue;
        QMap<QString, AtomId> names{{ace ? "C" : "N", first}, {"CH3", methyl}};
        int index = 0;
        if (ace)
            names["O"] = oxygen;
        else
            names["H" + QString::number(++index)] = hydrogensOf(first).first();
        for (AtomId h : hydrogensOf(methyl))
            names["H" + QString::number(++index)] = h;
        return names;
    }
    return {};
}
#endif
#ifdef MOLFORMA_HAS_RDKIT
struct AminoQuery {
    QString code, state;
    QVector<QString> atomNames;
    std::unique_ptr<RDKit::RWMol> query;
};
static const std::vector<AminoQuery> &aminoQueries() {
    static const std::vector<AminoQuery> queries = [] {
        std::vector<AminoQuery> out;
        for (const auto *t : templateLibrary().aminoTemplates()) {
            AminoQuery entry;
            entry.code = t->code;
            entry.state = t->state;
            entry.query = std::make_unique<RDKit::RWMol>();
            QHash<int, unsigned int> mapping;
            for (int i = 0; i < t->atoms.size(); ++i) {
                const auto &a = t->atoms[i];
                if (a.element == "H" || a.name == "OXT")
                    continue;
                RDKit::QueryAtom atom(element(a.element).number);
                mapping.insert(i, entry.query->addAtom(&atom, true, false));
                entry.atomNames << a.name;
            }
            // Elements and connections only: bond orders read from XYZ (an imidazolium ring, a
            // carboxylate) need not be the template's.
            for (const auto &b : t->bonds) {
                const auto ia = mapping.constFind(b.a), ib = mapping.constFind(b.b);
                if (ia == mapping.cend() || ib == mapping.cend())
                    continue;
                RDKit::QueryBond bond;
                bond.setBeginAtomIdx(*ia);
                bond.setEndAtomIdx(*ib);
                bond.setQuery(RDKit::makeBondNullQuery());
                entry.query->addBond(&bond, false);
            }
            out.push_back(std::move(entry));
        }
        return out;
    }();
    return queries;
}
#endif
static void assignResidues(Document &d) {
#ifdef MOLFORMA_HAS_RDKIT
    auto mol = rdMol(d);
    // Residue recognition names atoms and sets charges but keeps the atoms and bonds.
    QSet<AtomId> assigned;
    QVector<Residue> residues;
    for (const auto &entry : aminoQueries()) {
        RDKit::SubstructMatchParameters params;
        params.useChirality = false;
        params.maxMatches = 10000;
        for (const auto &match : RDKit::SubstructMatch(*mol, *entry.query, params)) {
            QMap<QString, AtomId> names;
            QSet<AtomId> members;
            bool overlap = false;
            for (auto pair : match) {
                const AtomId id = d.atomAt(pair.second).id;
                if (assigned.contains(id))
                    overlap = true;
                names[entry.atomNames[pair.first]] = id;
                members.insert(id);
            }
            if (overlap)
                continue;
            const AtomId n = names.value("N"), c = names.value("C");
            bool boundary = true;
            for (AtomId id : members)
                for (AtomId other : d.neighbors(id, false))
                    if (!members.contains(other) && d.atom(other).element != "H" && id != n && id != c)
                        boundary = false;
            if (!boundary)
                continue;
            for (AtomId id : members) {
                int index = 1;
                QString parentName;
                for (auto it = names.begin(); it != names.end(); ++it)
                    if (it.value() == id)
                        parentName = it.key();
                for (AtomId h : d.neighbors(id, false))
                    if (d.atom(h).element == "H")
                        names["H" + parentName + QString::number(index++)] = h;
            }
            for (AtomId other : d.neighbors(c, false))
                if (!members.contains(other) && d.atom(other).element == "O" &&
                    d.bond(c, other)->kind == BondKind::Single) {
                    names["OXT"] = other;
                    int index = 1;
                    for (AtomId h : d.neighbors(other, false))
                        if (d.atom(h).element == "H")
                            names["HOXT" + QString::number(index++)] = h;
                }
            for (auto it = names.begin(); it != names.end(); ++it) {
                assigned.insert(it.value());
                const QString atomName = it.key();
                d.updateAtom(it.value(), [&](Atom &atom) { atom.name = atomName; });
            }
            // Charges and side-chain states from the hydrogens present: the heavy atoms alone match
            // every state of a residue.
            for (auto it = names.begin(); it != names.end(); ++it)
                if (d.atom(it.value()).element != "H" && it.key() != "ND1" && it.key() != "NE2")
                    impliedCharge(d, it.value());
            const auto &code = entry.code;
            const auto charged = [&](std::initializer_list<const char *> atoms, int sign) {
                return std::any_of(atoms.begin(), atoms.end(), [&](const char *name) {
                    return names.contains(name) && d.atom(names.value(name)).charge * sign > 0;
                });
            };
            const auto protonated = [&](const char *name) {
                return names.contains(name) && std::any_of(names.begin(), names.end(), [&](AtomId id) {
                           return d.atom(id).element == "H" && d.bond(id, names.value(name)) != nullptr;
                       });
            };
            QString state = entry.state;
            if (code == "ASP" || code == "GLU")
                state = charged({"OD1", "OD2", "OE1", "OE2"}, -1) ? "default" : "neutral";
            else if (code == "LYS" || code == "ARG")
                state = charged({"NZ", "NE", "NH1", "NH2"}, 1) ? "default" : "neutral";
            else if (code == "CYS" || code == "TYR")
                state = charged({"SG", "OH"}, -1) ? "anion" : "default";
            else if (code == "HIS") {
                state = protonated("ND1") && protonated("NE2") ? "HIP" : protonated("ND1") ? "HID" : "HIE";
                if (state == "HIP")
                    d.updateAtom(names.value("ND1"), [](Atom &atom) { atom.charge = 1; });
            }
            Residue residue;
            residue.code = code;
            residue.atoms = names;
            residue.state = state;
            residue.nTerminal = d.atom(n).charge > 0 ? TerminalState::Charged : TerminalState::Neutral;
            residue.cTerminal = names.contains("OXT") && d.atom(names.value("OXT")).charge < 0
                                    ? TerminalState::Charged
                                    : TerminalState::Neutral;
            residues << residue;
        }
    }
    if (residues.isEmpty())
        fail(tr("標準アミノ酸の結合構造を認識できません。結合次数を確認してください。"));
    QHash<AtomId, int> byN, byC;
    for (int i = 0; i < residues.size(); ++i) {
        byN[residues[i].atoms.value("N")] = i;
        byC[residues[i].atoms.value("C")] = i;
    }
    QHash<int, int> next, previous;
    for (const auto &b : d.bonds()) {
        AtomId c = b.a, n = b.b;
        if (byN.contains(c) && byC.contains(n))
            std::swap(c, n);
        if (byC.contains(c) && byN.contains(n)) {
            next[byC[c]] = byN[n];
            previous[byN[n]] = byC[c];
        }
    }
    d.clearResiduesAndChains();
    QSet<int> seen;
    QSet<AtomId> taken;
    for (int pass = 0; pass < 2; ++pass)
        for (int start = 0; start < residues.size(); ++start) {
            if (seen.contains(start) || (pass == 0 && previous.contains(start)))
                continue;
            const ChainId chain = d.createChain();
            int i = start, num = 1;
            while (!seen.contains(i)) {
                seen.insert(i);
                auto r = residues[i];
                r.chain = chain;
                r.number = num++;
                if (previous.contains(i))
                    r.nTerminal = TerminalState::Internal;
                if (next.contains(i))
                    r.cTerminal = TerminalState::Internal;
                for (AtomId id : r.atoms)
                    taken.insert(id);
                const ResidueId rid = d.addResidue(r);
                d.appendResidueInChain(chain, rid);
                if (!next.contains(i))
                    break;
                i = next[i];
            }
        }
    // ACE and NME caps at the ends of each chain, numbered before the first and after the last residue.
    const auto chains = d.chains();
    for (const auto &chain : chains) {
        for (bool ace : {true, false}) {
            const Residue *endRes = d.findResidue(ace ? chain.residues.first() : chain.residues.last());
            if (!endRes)
                continue;
            const auto names = recognizedCap(d, endRes->atoms.value(ace ? "N" : "C"), ace, taken);
            if (names.isEmpty())
                continue;
            for (auto n = names.begin(); n != names.end(); ++n) {
                taken.insert(n.value());
                const QString atomName = n.key();
                d.updateAtom(n.value(), [&](Atom &atom) { atom.name = atomName; });
            }
            Residue updatedEnd = *endRes;
            (ace ? updatedEnd.nTerminal : updatedEnd.cTerminal) =
                ace ? TerminalState::Ace : TerminalState::Nme;
            d.updateResidue(updatedEnd);

            Residue cap;
            cap.code = ace ? "ACE" : "NME";
            cap.atoms = names;
            cap.chain = chain.id;
            cap.number = updatedEnd.number + (ace ? -1 : 1);
            cap.chirality = "";
            cap.nTerminal = cap.cTerminal = TerminalState::Internal;
            const ResidueId capId = d.addResidue(cap);
            if (ace)
                d.prependResidueInChain(chain.id, capId);
            else
                d.appendResidueInChain(chain.id, capId);
        }
    }
#else
    Q_UNUSED(d);
    fail(tr("グラフからの残基認識にはRDKit C++ライブラリが必要です。"));
#endif
}
void recognizeResidues(Document &d) {
    followingCharge(d, [&] { assignResidues(d); });
}
} // namespace mf
