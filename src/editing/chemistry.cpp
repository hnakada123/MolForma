// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/chemistry.h"
#include "editing/babel_molecule.h"
#include "editing/peptide.h"
#include "editing/stereochemistry.h"
#include "foundation/i18n.h"
#include "model/geometry.h"
#include "model/topology.h"
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <openbabel/atom.h>
#include <openbabel/bond.h>
#include <openbabel/builder.h>
#include <openbabel/elements.h>
#include <openbabel/forcefield.h>
#include <openbabel/mol.h>
#include <openbabel/obconversion.h>
#include <openbabel/obfunctions.h>
#include <openbabel/residue.h>
#include <openbabel/stereo/stereo.h>
#include <sstream>
namespace mf {
using namespace OpenBabel;
OBMol toOB(const Document &d) {
    OBMol mol;
    mol.BeginModify();
    QMap<QString, int> indices;
    for (const auto &a : d.atoms) {
        if (a.ghost)
            fail(tr("ゴースト原子はこの形式・力場では扱えません。プロジェクトまたはXYZを使用してください。"));
        auto *o = mol.NewAtom();
        o->SetAtomicNum(element(a.element).number);
        o->SetFormalCharge(a.charge);
        o->SetIsotope(a.isotope);
        o->SetVector(a.position.x(), a.position.y(), a.position.z());
        if (a.radical)
            o->SetSpinMultiplicity(a.radical + 1);
        indices[a.id] = o->GetIdx();
    }
    for (const auto &b : d.bonds) {
        if (b.kind == "dative")
            fail(tr("配位結合を含む分子はプロジェクトまたはXYZで保存してください。力場整形の対象外です。"));
        int order = b.kind == "aromatic" ? 5 : int(b.order());
        mol.AddBond(indices[b.a], indices[b.b], order);
        if (b.kind == "aromatic") {
            mol.GetBond(mol.NumBonds() - 1)->SetAromatic();
            mol.GetAtom(indices[b.a])->SetAromatic();
            mol.GetAtom(indices[b.b])->SetAromatic();
        }
    }
    mol.EndModify();
    QMap<QString, char> chainNames;
    for (const auto &r : d.residues) {
        if (!chainNames.contains(r.chain))
            chainNames[r.chain] = char('A' + chainNames.size() % 26);
        auto *residue = mol.NewResidue();
        residue->SetName(r.code.toStdString());
        residue->SetNum(r.number);
        residue->SetChain(chainNames[r.chain]);
        for (auto it = r.atoms.begin(); it != r.atoms.end(); ++it) {
            int index = indices.value(it.value());
            if (!index)
                continue;
            auto *atom = mol.GetAtom(index);
            residue->AddAtom(atom);
            residue->SetAtomID(atom, it.key().toStdString());
        }
    }
    if (!d.residues.isEmpty())
        mol.SetChainsPerceived();
    mol.SetDimension(3);
    mol.SetTotalCharge(d.charge);
    mol.SetTotalSpinMultiplicity(d.multiplicity);
    return mol;
}
void perceiveBondOrdersByMolecule(OBMol &mol) {
    const int count = int(mol.NumAtoms());
    // The molecules, numbered in the order of their first atoms.
    QVector<int> molecule(count + 1, -1);
    QVector<int> sizes;
    for (int start = 1; start <= count; ++start) {
        if (molecule[start] >= 0)
            continue;
        molecule[start] = sizes.size();
        QVector<int> pending{start};
        int size = 0;
        while (!pending.isEmpty()) {
            auto *atom = mol.GetAtom(pending.takeLast());
            ++size;
            for (auto it = atom->BeginBonds(); it != atom->EndBonds(); ++it)
                if (const int next = int((*it)->GetNbrAtomIdx(atom)); molecule[next] < 0) {
                    molecule[next] = sizes.size();
                    pending << next;
                }
        }
        sizes << size;
    }
    // Pieces of whole molecules of some 2000 atoms: a protein chain alone, or many waters together, whose
    // perception one at a time would cost more than the perception itself.
    constexpr int pieceAtoms = 2000;
    QVector<int> piece(sizes.size());
    int pieces = 0, filled = 0;
    for (int m = 0; m < sizes.size(); ++m) {
        if (filled >= pieceAtoms) {
            ++pieces;
            filled = 0;
        }
        piece[m] = pieces;
        filled += sizes[m];
    }
    QVector<QVector<OBAtom *>> atoms(sizes.isEmpty() ? 0 : pieces + 1);
    QVector<QVector<OBBond *>> bonds(atoms.size());
    for (int i = 1; i <= count; ++i)
        atoms[piece[molecule[i]]] << mol.GetAtom(i);
    for (auto it = mol.BeginBonds(); it != mol.EndBonds(); ++it)
        bonds[piece[molecule[int((*it)->GetBeginAtomIdx())]]] << *it;
    QVector<int> local(count + 1); // The number of an atom in its piece.
    for (int p = 0; p < atoms.size(); ++p) {
        OBMol part;
        part.BeginModify();
        for (auto *source : atoms[p]) {
            auto *atom = part.NewAtom();
            atom->SetAtomicNum(source->GetAtomicNum());
            atom->SetVector(source->GetVector());
            atom->SetFormalCharge(source->GetFormalCharge());
            local[int(source->GetIdx())] = int(atom->GetIdx());
        }
        for (auto *bond : bonds[p])
            part.AddBond(local[int(bond->GetBeginAtomIdx())], local[int(bond->GetEndAtomIdx())],
                         bond->GetBondOrder());
        part.EndModify();
        part.PerceiveBondOrders();
        for (unsigned int k = 1; k <= part.NumAtoms(); ++k)
            OBAtomAssignTypicalImplicitHydrogens(part.GetAtom(k));
        for (int k = 0; k < bonds[p].size(); ++k) {
            const auto *bond = part.GetBond(k);
            bonds[p][k]->SetBondOrder(bond->GetBondOrder());
            bonds[p][k]->SetAromatic(bond->IsAromatic()); // Asking perceives the piece's aromaticity.
        }
        for (int k = 0; k < atoms[p].size(); ++k) {
            const auto *atom = part.GetAtom(k + 1);
            atoms[p][k]->SetFormalCharge(atom->GetFormalCharge());
            atoms[p][k]->SetImplicitHCount(atom->GetImplicitHCount());
            atoms[p][k]->SetAromatic(atom->IsAromatic());
        }
    }
    mol.SetAromaticPerceived();
}
// chainNames gives the residues' chains where Open Babel's one character would not hold them.
Document fromOB(OBMol &mol, bool readResidues, const QHash<OBResidue *, QString> &chainNames) {
    Document d;
    QMap<unsigned int, QString> ids;
    QMap<OBResidue *, Residue> residues;
    QVector<OBResidue *> residueOf; // By atom index.
    QMap<QString, QString> chains;
    for (unsigned int i = 1; i <= mol.NumAtoms(); ++i) {
        auto *o = mol.GetAtom(i);
        if (o->GetAtomicNum() == 0)
            fail(tr("ダミー原子または未認識の元素があります。"));
        Atom a;
        a.element = OBElements::GetSymbol(o->GetAtomicNum());
        element(a.element);
        a.position = Vec(o->GetX(), o->GetY(), o->GetZ());
        a.charge = o->GetFormalCharge();
        a.isotope = o->GetIsotope();
        a.radical = std::max(0, int(o->GetSpinMultiplicity()) - 1);
        ids[i] = a.id;
        if (auto *r = readResidues ? o->GetResidue() : nullptr) {
            a.name = QString::fromStdString(r->GetAtomID(o)).trimmed();
            const QString chain = chainNames.contains(r) ? chainNames[r] : QString(QChar(r->GetChain()));
            if (!chains.contains(chain))
                chains[chain] = newId();
            if (!residues.contains(r)) {
                Residue residue;
                residue.code = QString::fromStdString(r->GetName()).trimmed();
                residue.chain = chains[chain];
                residue.number = r->GetNum();
                const char insertion = r->GetInsertionCode();
                if (insertion && insertion != ' ')
                    residue.insertionCode = QString(QChar::fromLatin1(insertion));
                residue.matched = false;
                residue.metadata = {{"pdb_chain", chain}};
                residues[r] = residue;
            }
            auto &names = residues[r].atoms;
            if (names.contains(a.name))
                fail(tr("PDBに原子名の重複があります。MODELとALTLOCを選び直してください。"));
            names[a.name] = a.id;
        }
        residueOf << (readResidues ? o->GetResidue() : nullptr);
        d.atoms << a;
    }
    for (unsigned int i = 0; i < mol.NumBonds(); ++i) {
        auto *b = mol.GetBond(i);
        QString kind = b->IsAromatic()          ? "aromatic"
                       : b->GetBondOrder() == 3 ? "triple"
                       : b->GetBondOrder() == 2 ? "double"
                                                : "single";
        d.bonds.append({ids[b->GetBeginAtomIdx()], ids[b->GetEndAtomIdx()], kind, {}, "import"});
    }
    // Iterate residues in atom order; pointers are only lookup keys, never ordering keys. Each is new, added
    // once (updateResidue would look for its ID among those before it, for the square of the residues).
    QSet<OBResidue *> seen;
    for (auto *key : residueOf)
        if (key && residues.contains(key) && !seen.contains(key)) {
            seen.insert(key);
            const auto &r = residues[key];
            d.residues << r;
            d.chains[r.chain] << r.id;
        }
    const Topology topology(d);
    const auto residueIds = atomResidues(d);
    for (auto &r : d.residues)
        for (auto side : {"N", "C"})
            if (const int atom = topology.index(r.atoms.value(side)); atom >= 0)
                for (int n : topology.neighbors(atom)) {
                    QString other = residueIds.value(d.atoms[n].id);
                    if (!other.isEmpty() && other != r.id) {
                        if (QString(side) == "N" && d.atoms[n].name == "C")
                            r.nTerminal = "internal";
                        if (QString(side) == "C" && d.atoms[n].name == "N")
                            r.cTerminal = "internal";
                    }
                }
    d.charge = mol.GetTotalCharge();
    d.multiplicity = int(mol.GetTotalSpinMultiplicity());
    auto meta = d.data["metadata"].toObject();
    meta["source_dimension"] = mol.GetDimension();
    d.data["metadata"] = meta;
    auto errors = d.validate();
    if (!errors.isEmpty())
        fail(errors.join('\n'));
    return d;
}
namespace {
// The orders of bonds found by distance: Open Babel assigns double, triple and aromatic ones from the
// geometry, so that hydrogen completion does not saturate rings. Metal and ghost bonds stay single.
void perceiveBondOrders(Document &d) {
    if (d.atoms.isEmpty() || d.atoms.size() > 20000)
        return;
    OBMol mol;
    mol.BeginModify();
    QHash<QString, int> indices; // Open Babel's number of each atom whose bonds get an order.
    for (const auto &a : d.atoms) {
        if (a.ghost)
            continue;
        const auto &e = element(a.element);
        auto *o = mol.NewAtom();
        o->SetAtomicNum(e.number);
        o->SetVector(a.position.x(), a.position.y(), a.position.z());
        if (!e.metal())
            indices[a.id] = o->GetIdx();
    }
    QVector<int> perceived;
    for (int i = 0; i < d.bonds.size(); ++i) {
        const int x = indices.value(d.bonds[i].a), y = indices.value(d.bonds[i].b);
        if (!x || !y)
            continue;
        mol.AddBond(x, y, 1);
        perceived << i;
    }
    mol.EndModify();
    mol.SetDimension(3);
    // Molecules have at most six bonds per atom and about one per atom (two in diamond). Denser
    // graphs come from atoms packed too closely, and their ring search would not finish.
    bool molecular = perceived.size() <= 2 * int(mol.NumAtoms());
    for (unsigned int k = 1; molecular && k <= mol.NumAtoms(); ++k)
        molecular = mol.GetAtom(k)->GetExplicitDegree() <= 6;
    if (!molecular)
        return;
    mol.PerceiveBondOrders();
    for (int k = 0; k < perceived.size(); ++k) {
        auto *b = mol.GetBond(k);
        d.bonds[perceived[k]].kind = b->IsAromatic()          ? "aromatic"
                                     : b->GetBondOrder() == 3 ? "triple"
                                     : b->GetBondOrder() == 2 ? "double"
                                                              : "single";
    }
}
} // namespace
void perceiveBonds(Document &d) {
    d.inferBonds();
    perceiveBondOrders(d);
}
Document xyzStructure(const QString &text) {
    Document d = Document::fromXyz(text); // With its bonds by distance.
    perceiveBondOrders(d);
    return d;
}
bool hasMetal(const Document &d) {
    return std::any_of(d.atoms.begin(), d.atoms.end(),
                       [](const Atom &a) { return element(a.element).metal(); });
}
Document fromSmiles(const QString &smiles) {
    if (smiles.trimmed().isEmpty() || smiles.contains('\n'))
        fail(tr("SMILESを1行で入力してください。"));
    OBConversion conv;
    conv.SetInFormat("smi");
    OBMol mol;
    if (!conv.ReadString(&mol, smiles.toStdString()) || !mol.NumAtoms())
        fail(tr("SMILESを解析できません。"));
    mol.AddHydrogens();
    OBBuilder builder;
    if (!builder.Build(mol))
        fail(tr("3D座標を生成できません。"));
    Document d = fromOB(mol);
    return refine(d);
}
Document refine(const Document &d, bool regenerate, const Ids &moving) {
    if (d.atoms.isEmpty())
        fail(tr("分子が空です。"));
    for (const auto &a : d.atoms)
        if (a.ghost)
            fail(tr("金属・ゴースト原子を含む分子は力場整形の対象外です。金属錯体は「ツール → "
                    "xTBで構造を最適化…」で"
                    "整えられます。"));
    for (const auto &b : d.bonds)
        if (b.kind == "dative")
            fail(tr(
                "配位結合を含む分子（金属錯体など）は力場整形の対象外です。「ツール → xTBで構造を最適化…」で"
                "整えられます。"));
    auto mol = toOB(d);
    // Heavy main-group elements (Br, I, Se, Te, ...) are left to the force-field setup below.
    if (hasMetal(d))
        fail(tr("金属・ゴースト原子を含む分子は力場整形の対象外です。金属錯体は「ツール → "
                "xTBで構造を最適化…」で"
                "整えられます。"));
    OpenBabel::StereoFrom3D(&mol);
    if (regenerate) {
        for (const auto &a : d.atoms)
            if (a.fixed)
                fail(tr("固定原子があるため3D再生成できません。"));
        OBBuilder builder;
        if (!builder.Build(mol))
            fail(tr("3D座標の再生成に失敗しました。"));
    }
    OBFFConstraints constraints;
    for (int i = 0; i < d.atoms.size(); ++i)
        if (d.atoms[i].fixed || (!moving.isEmpty() && !moving.contains(d.atoms[i].id)))
            constraints.AddAtomConstraint(i + 1);
    // Use the registered force fields directly, as Open Babel's obminimize does: in Open Babel 3.2 a
    // UFF copy made by MakeNewInstance() frees its buffers twice and aborts. Refinement runs once per
    // worker process (and sequentially in tests), so the shared instances are not used concurrently.
    OBForceField *ff = nullptr;
    QString used;
    for (auto name : {"MMFF94", "UFF"}) {
        auto *candidate = OBForceField::FindForceField(name);
        if (!candidate)
            continue;
        candidate->SetLogLevel(OBFF_LOGLVL_NONE);
        if (candidate->Setup(mol, constraints)) {
            ff = candidate;
            used = name;
            break;
        }
    }
    if (!ff)
        fail(tr("この構造に使える力場パラメータがありません。結合次数・形式電荷を確認してください。"));
    ff->ConjugateGradients(600, 1e-7);
    ff->GetCoordinates(mol);
    Document out = d;
    for (int i = 0; i < out.atoms.size(); ++i) {
        auto *a = mol.GetAtom(i + 1);
        Vec p(a->GetX(), a->GetY(), a->GetZ());
        if (!p.allFinite())
            fail(tr("整形で非有限座標が発生しました。"));
        if (!d.atoms[i].fixed && (moving.isEmpty() || moving.contains(d.atoms[i].id)))
            out.atoms[i].position = p;
    }
    auto meta = out.data["metadata"].toObject();
    meta["molforma_force_field"] = used;
    meta["molforma_energy"] = ff->Energy();
    meta["accept_2d"] = true;
    out.data["metadata"] = meta;
    if (hasStereochemistryBackend()) {
        auto labeled = out;
        recordStereo(labeled);
        for (int i = 0; i < d.atoms.size(); ++i)
            if (!d.atoms[i].stereo.isEmpty() && labeled.atoms[i].stereo != d.atoms[i].stereo)
                fail(tr("整形結果が記録済みの立体配置と異なります。元の構造を保持しました。"));
        for (int i = 0; i < d.bonds.size(); ++i)
            if (!d.bonds[i].stereo.isEmpty() && labeled.bonds[i].stereo != d.bonds[i].stereo)
                fail(tr("整形結果が記録済みのE/Z配置と異なります。元の構造を保持しました。"));
    }
    return out;
}
QVector<Conformer> searchConformers(const Document &d, int count) {
    if (d.atoms.isEmpty())
        fail(tr("分子が空です。"));
    if (count < 1 || count > 100)
        fail(tr("配座の数は1〜100で指定してください。"));
    for (const auto &a : d.atoms) {
        if (a.ghost)
            fail(tr("金属・ゴースト原子を含む分子は配座探索の対象外です。"));
        if (a.fixed)
            fail(tr("固定原子があるため配座探索できません。固定を解除してください。"));
    }
    auto mol = toOB(d);
    if (hasMetal(d))
        fail(tr("金属・ゴースト原子を含む分子は配座探索の対象外です。"));
    OBForceField *ff = nullptr;
    for (auto name : {"MMFF94", "UFF"})
        if (auto *candidate = OBForceField::FindForceField(name)) {
            candidate->SetLogLevel(OBFF_LOGLVL_NONE);
            if (candidate->Setup(mol)) {
                ff = candidate;
                break;
            }
        }
    if (!ff)
        fail(tr("この構造に使える力場パラメータがありません。結合次数・形式電荷を確認してください。"));
    const double toKcal = QString::fromStdString(ff->GetUnit()).contains("kJ") ? 1 / 4.184 : 1.;
    struct Found {
        QVector<Vec> positions;
        double energy;
    };
    QVector<Found> found;
    // Each random rotamer is minimized by the force field; record every one, not only the best.
    const auto record = [&] {
        ff->ConjugateGradients(500, 1e-6);
        ff->GetCoordinates(mol);
        Found f{{}, ff->Energy(false) * toKcal};
        for (unsigned int i = 1; i <= mol.NumAtoms(); ++i) {
            auto *a = mol.GetAtom(i);
            f.positions << Vec(a->GetX(), a->GetY(), a->GetZ());
        }
        if (std::isfinite(f.energy))
            found << f;
    };
    record(); // The starting structure, also for molecules without rotatable bonds.
    ff->RandomRotorSearchInitialize(std::max(30, count * 4), 200);
    while (ff->RandomRotorSearchNextConformer(200))
        record();
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.energy < b.energy; });
    QVector<Conformer> result;
    for (const auto &f : found) {
        Document next = d;
        for (int i = 0; i < next.atoms.size(); ++i)
            next.atoms[i].position = f.positions[i];
        // Distinct: heavy atoms differ by more than 0.25 Å RMSD after superposition.
        const bool duplicate = std::any_of(result.begin(), result.end(), [&](const Conformer &c) {
            return std::abs(c.energy - f.energy) < .05 || superpose(next, c.document).heavyRmsd < .25;
        });
        if (duplicate)
            continue;
        result << Conformer{next, f.energy, QString::fromStdString(ff->GetID())};
        if (result.size() >= count)
            break;
    }
    if (hasStereochemistryBackend())
        for (const auto &c : result) {
            auto labeled = c.document;
            recordStereo(labeled);
            for (int i = 0; i < d.atoms.size(); ++i)
                if (!d.atoms[i].stereo.isEmpty() && labeled.atoms[i].stereo != d.atoms[i].stereo)
                    fail(tr("配座探索の結果が記録済みの立体配置と異なります。"));
        }
    return result;
}
} // namespace mf
#ifdef MOLFORMA_OPENBABEL_DATADIR
// Last in the file: the macros of windows.h rename Open Babel's methods such as AddAtom.
#include <QDir>
#define NOMINMAX
#include <windows.h>
namespace mf {
// Open Babel built with MSVC finds its force fields and fragments only through BABEL_DATADIR: the data
// folder beside the installed executable, else the one of the Open Babel it was built with.
[[maybe_unused]] static const bool openBabelData = [] {
    if (!qEnvironmentVariableIsEmpty("BABEL_DATADIR"))
        return false;
    wchar_t path[MAX_PATH];
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    const QDir beside = QFileInfo(QString::fromWCharArray(path, int(length))).dir();
    const auto data =
        beside.exists("data/UFF.prm") ? beside.filePath("data") : QString(MOLFORMA_OPENBABEL_DATADIR);
    return qputenv("BABEL_DATADIR", QDir::toNativeSeparators(data).toLocal8Bit());
}();
} // namespace mf
#endif
