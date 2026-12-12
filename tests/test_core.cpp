// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/atom_properties.h"
#include "editing/cartoon.h"
#include "editing/chemistry.h"
#include "editing/coordinates.h"
#include "editing/coordination.h"
#include "editing/coordination_geometry.h"
#include "editing/editor_session.h"
#include "editing/operations.h"
#include "editing/peptide.h"
#include "editing/peptide_geometry.h"
#include "editing/site.h"
#include "editing/solvation.h"
#include "editing/stereochemistry.h"
#include "foundation/files.h"
#include "foundation/structure_file.h"
#include "gzip.h"
#include "io/babel_io.h"
#include "io/document_storage.h"
#include "io/mmcif.h"
#include "io/pdb.h"
#include "io/structure_io.h"
#include "model/geometry.h"
#include "model/topology.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_import.h"
#include "project/atom_references.h"
#include "results/results.h"
#include "test_support.h"
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>
using namespace mf;
class CoreTest : public QObject {
    Q_OBJECT
  private slots:
    void sessionTransactionsAndProvenance() {
        EditorSession session;
        auto d = Document::fromXyz("2\nH2\nH 0 0 0\nH 0 0 .74\n");
        d.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        d.setEnvelopeEntry("future_field", "preserved");
        session.reset(d);
        QSignalSpy applied(&session, &EditorSession::applied);
        const auto before = session.document().project();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session.edit("invalid", [](Document &next) {
            next.updateAtomAt(0, [](Atom &a) { a.position.x() = 1; });
        }));
        QCOMPARE(session.document().project(), before);
        QCOMPARE(session.history().count(), 0);
        QVERIFY(!session.candidate());
        QVERIFY(session.edit(
            "move", [](Document &next) { next.updateAtomAt(1, [](Atom &a) { a.position.z() = 1; }); }, true,
            true));
        QCOMPARE(session.document().project(), before);
        QVERIFY(session.candidateRemote());
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session.edit("blocked", [](Document &) {}));
        QVERIFY(session.confirm());
        QCOMPARE(session.document().envelope(), d.envelope());
        QCOMPARE(session.history().count(), 1);
        session.navigate("undo");
        QCOMPARE(session.document().project(), before);
        session.navigate("redo");
        QCOMPARE(session.document().atomAt(1).position.z(), 1.0);
        QCOMPARE(applied.size(), 3);
        for (const auto &event : applied)
            QVERIFY(event[2].toBool()); // Confirmation and undo/redo keep remote provenance.
        // Edits made now are told apart from undo/redo (and loads), which never trust settings.
        QCOMPARE(applied[0][3].value<EditorSession::Change>(), EditorSession::Change::Edit);
        QCOMPARE(applied[1][3].value<EditorSession::Change>(), EditorSession::Change::History);
        QCOMPARE(applied[2][3].value<EditorSession::Change>(), EditorSession::Change::History);
        QVERIFY(!session.edit("no-op", [](Document &) {}));
        QCOMPARE(session.history().count(), 1);
        QVERIFY(session.edit(
            "candidate", [](Document &next) { next.updateAtomAt(1, [](Atom &a) { a.position.z() = 2; }); },
            true));
        session.cancel();
        QCOMPARE(session.document().atomAt(1).position.z(), 1.0);
        session.reset(d);
        QVERIFY(session.history().isClean());
        QVERIFY(!session.history().canUndo());
    }

    void topologyMatchesDocumentLookups() {
        Document d;
        buildPeptide(d, {"ALA", "SER"}, "charged", "charged");
        auto water = Document::fromXyz("3\n\nO 0 0 20\nH .76 0 20.6\nH -.76 0 20.6\n");
        AtomIds waterIds;
        for (const auto &a : water.atoms())
            waterIds << d.addAtom(a);
        for (int i = 0; i < water.bonds().size(); ++i) {
            const auto &b = water.bonds()[i];
            const auto kind = (i + 1 == water.bonds().size()) ? BondKind::Dative : b.kind;
            d.setBond(waterIds[water.indexOf(b.a)], waterIds[water.indexOf(b.b)], kind, b.source);
        }
        const Topology topology(d);
        QCOMPARE(topology.size(), d.atomCount());
        QCOMPARE(topology.index(AtomId{999999}), -1);
        for (int i = 0; i < d.atomCount(); ++i) {
            const AtomId id = d.atomAt(i).id;
            QCOMPARE(topology.index(id), d.indexOf(id));
            QCOMPARE(topology.neighbors(d, id), d.neighbors(id));
            QCOMPARE(topology.neighbors(d, id, false), d.neighbors(id, false));
            QCOMPARE(topology.neighbors(i).size(), size_t(d.neighbors(id).size()));
            for (const AtomId n : d.neighbors(id)) {
                QCOMPARE(topology.bond(d, id, n), d.bond(id, n));
                QVERIFY(topology.bonded(i, d.indexOf(n)));
            }
        }
        QCOMPARE(topology.bond(d, d.atomAt(0).id, d.atoms().last().id), nullptr);
        // Breadth-first order from the root, as Document::component, and the far side of a bond.
        const auto chain = topology.component(0);
        QCOMPARE(chain.size(), d.atomCount() - 3);
        AtomIds ids;
        for (int i : chain)
            ids << d.atomAt(i).id;
        QCOMPARE(d.component(d.atomAt(0).id), ids);
        const AtomId n = d.residues()[1].atoms["N"], c = d.residues()[0].atoms["C"];
        const auto side = d.bondSide(c, n);
        QCOMPARE(side.size(), d.residues()[1].atoms.size());
        QCOMPARE(QSet<AtomId>(side.begin(), side.end()),
                 QSet<AtomId>(d.residues()[1].atoms.begin(), d.residues()[1].atoms.end()));
        const auto molecule = topology.molecules();
        QCOMPARE(molecule.first(), 0);
        QCOMPARE(molecule.last(), 1);
        QCOMPARE(std::count(molecule.begin(), molecule.end(), 1), 3);
        // Indices of a list of atoms keep its order; an unknown atom fails.
        QCOMPARE(d.indicesOf({d.atomAt(4).id, d.atomAt(1).id, d.atomAt(4).id}), (QVector<int>{4, 1, 4}));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, d.indicesOf({d.atomAt(1).id, AtomId{999999}}));
    }

    void counterpoiseMonomersInAtomOrder() {
        // A ghost atom bonded to a molecule belongs to its monomer; a molecule of ghosts only is none.
        auto d = Document::fromXyz("7\n\nO 0 0 0\nH .76 0 .6\nO 0 0 5\nH .76 0 5.6\nH -.76 0 .6\n"
                                   "H -.76 0 5.6\nHe 0 0 9\n");
        d.updateAtomAt(4, [](Atom &a) { a.ghost = true; });
        d.updateAtomAt(6, [](Atom &a) { a.ghost = true; });
        d.setBond(d.atomAt(0).id, d.atomAt(4).id, BondKind::Single);
        QCOMPARE(nwchemBsseMonomers(d), (QVector<QVector<int>>{{0, 1, 4}, {2, 3, 5}}));
    }

    void largeStructureEdits() {
        // A 500-residue chain: building it and editing it stay linear in its size.
        QStringList codes;
        for (int i = 0; i < 500; ++i)
            codes << QStringList{"ALA", "GLY", "SER", "LYS", "GLU"}[i % 5];
        Document d;
        QElapsedTimer timer;
        timer.start();
        buildPeptide(d, codes, "charged", "charged");
        QVERIFY(d.validate().isEmpty());
        QCOMPARE(d.residues().size(), 500);
        QCOMPARE(d.chains().size(), 1);
        QCOMPARE(d.chains().first().residues.size(), 500);
        for (int i = 0; i < d.residues().size(); ++i) {
            QCOMPARE(d.residues()[i].number, i + 1);
            QCOMPARE(d.chains().first().residues[i], d.residues()[i].id);
        }
        QCOMPARE(d.residues().first().nTerminal, TerminalState::Charged);
        QCOMPARE(d.residues().last().cTerminal, TerminalState::Charged);
        QCOMPARE(d.residues()[250].nTerminal, TerminalState::Internal);
        QCOMPARE(d.parts().size(), 500);
        QCOMPARE(d.component(d.atoms().first().id).size(), d.atomCount());
        QCOMPARE(nwchemBsseMonomers(d).size(), 1);
        auto stripped = d;
        AtomIds hydrogens;
        for (const auto &a : stripped.atoms())
            if (a.element == "H")
                hydrogens << a.id;
        stripped.removeAtoms(hydrogens);
        completeHydrogens(stripped);
        QCOMPARE(stripped.atomCount(), d.atomCount());
        QCOMPARE(zMatrix(d).size(), d.atomCount());
        // Generous: the quadratic versions took minutes here.
        QVERIFY2(timer.elapsed() < 60000, qPrintable(QString::number(timer.elapsed())));
    }

    void atomDeletionPolicies() {
        Document ethane;
        placeTemplate(ethane, findTemplate("skeleton:ethane"), Vec::Zero());
        ethane.setEnvelopeEntry("future_field", 42);
        const auto carbon = ethane.atoms().first().id;
        QCOMPARE(ethane.atom(carbon).element, QString("C"));
        const auto original = ethane.project();
        EditorSession session;
        session.reset(ethane);
        // The MCP policy removes precisely the IDs requested, leaving attached hydrogens.
        session.edit("explicit deletion", [&](Document &d) { deleteAtoms(d, {carbon}); }, true);
        QCOMPARE(session.document().project(), original);
        QCOMPARE(session.candidate()->atomCount(), ethane.atomCount() - 1);
        session.cancel();
        // GUI deletion includes attached hydrogens; termination of the cut bond is optional.
        session.edit(
            "uncapped deletion",
            [&](Document &d) { deleteAtoms(d, {carbon}, {.includeAttachedHydrogens = true}); }, true);
        QCOMPARE(session.candidate()->formula(), QString("CH3"));
        session.cancel();
        session.edit(
            "capped deletion",
            [&](Document &d) {
                deleteAtoms(d, {carbon}, {.includeAttachedHydrogens = true, .capCutBonds = true});
            },
            true);
        QCOMPARE(session.candidate()->formula(), QString("CH4"));
        QCOMPARE(session.candidate()->envelope(), ethane.envelope());
        QVERIFY(session.confirm());
        session.navigate("undo");
        QCOMPARE(session.document().project(), original);
        session.navigate("redo");
        QCOMPARE(session.document().formula(), QString("CH4"));
        const auto hydrogen = session.document().neighbors(session.document().atoms().first().id).first();
        session.edit("remove hydrogen", [&](Document &d) {
            deleteAtoms(d, {hydrogen}, {.includeAttachedHydrogens = true, .capCutBonds = true});
        });
        QCOMPARE(session.document().formula(), QString("CH3"));

        for (const AtomId id : ethane.neighbors(carbon))
            if (ethane.atom(id).element == "H") {
                ethane.updateAtom(id, [](Atom &a) { a.fixed = true; });
                break;
            }
        session.reset(ethane);
        const auto fixed = session.document().project();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 session.edit(
                                     "fixed hydrogen",
                                     [&](Document &d) {
                                         deleteAtoms(d, {carbon},
                                                     {.includeAttachedHydrogens = true, .capCutBonds = true});
                                     },
                                     true));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session.edit("unknown atom", [&](Document &d) {
            deleteAtoms(d, {carbon, AtomId{999999}});
        }));
        QCOMPARE(session.document().project(), fixed);
        QVERIFY(!session.candidate());
        QCOMPARE(session.history().count(), 0);
    }

    void namedElements() {
        QCOMPARE(elements().size(), 118);
        QCOMPARE(elements().first().symbol, QString("H"));
        QCOMPARE(elements().last().symbol, QString("Og"));
        // The colors are plain channels of the model, read from "#rrggbb".
        QCOMPARE(element("O").color, (Rgb{0xd3, 0x3c, 0x32}));
        QCOMPARE(element("H").color, (Rgb{0xf7, 0xf7, 0xf7}));
        for (int i = 0; i < elements().size(); ++i) {
            const auto &e = elements()[i];
            QCOMPARE(e.number, i + 1);
            QVERIFY(e.mass > 0 && e.radius > 0);
            QVERIFY(!e.nameJa.isEmpty() && !e.nameEn.isEmpty());
            auto d = Document::fromXyz(QString("1\nelement\n%1 1.2 -3.4 5.6\n").arg(e.symbol));
            d.setEnvelopeEntry("custom", "preserved");
            const auto restored = Document::fromProject(d.project());
            QCOMPARE(restored.atomAt(0).element, e.symbol);
            QCOMPARE(restored.atomAt(0).id, d.atomAt(0).id);
            QCOMPARE(restored.externalId(restored.atomAt(0).id), d.externalId(d.atomAt(0).id));
            QCOMPARE(restored.envelope()["custom"], d.envelope()["custom"]);
            QCOMPARE(Document::fromXyz(d.xyz()).atomAt(0).element, e.symbol);
        }
        QCOMPARE(element("U").number, 92);
        QCOMPARE(element("Nh").number, 113);
        // The van der Waals radii of the spacefill style, and the one test of what a metal is.
        QCOMPARE(element("H").vdw, 1.1);
        QCOMPARE(element("C").vdw, 1.7);
        for (const auto &e : elements())
            QVERIFY2(e.vdw >= 1 && e.vdw < 4, qPrintable(e.symbol));
        for (const auto *symbol : {"Li", "Na", "Al", "Fe", "Zn", "Sn", "Bi", "U", "Rf"})
            QVERIFY2(element(symbol).metal(), symbol);
        for (const auto *symbol : {"H", "B", "C", "Si", "Ge", "As", "Sb", "Te", "Po", "I", "At", "Rn"})
            QVERIFY2(!element(symbol).metal(), symbol);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, element("Uue"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, element("Ubn"));
    }
    void nativeStereochemistry() {
        if (!hasStereochemistryBackend())
            QSKIP("RDKit C++ backend not installed");
        Document d;
        buildPeptide(d, {"ALA"}, "neutral", "neutral");
        recordStereo(d);
        auto ca = d.residues().first().atoms["CA"];
        QCOMPARE(d.atom(ca).stereo, QString("S"));
        invertCenter(d, ca);
        recordStereo(d);
        QCOMPARE(d.atom(ca).stereo, QString("R"));
        auto refined = refine(d);
        recordStereo(refined);
        QCOMPARE(refined.atom(ca).stereo, QString("R"));
    }
    void residueRecognition() {
        if (!hasStereochemistryBackend())
            QSKIP("RDKit C++ backend not installed");
        Document d;
        buildPeptide(d, {"ALA", "GLY", "SER"}, "charged", "charged");
        d.clearResiduesAndChains();
        for (int i = 0; i < d.atomCount(); ++i)
            d.updateAtomAt(i, [](Atom &a) { a.name.clear(); });
        recognizeResidues(d);
        QCOMPARE(d.residues().size(), 3);
        QStringList codes;
        for (const auto &r : d.residues())
            codes << r.code;
        QCOMPARE(codes, QStringList({"ALA", "GLY", "SER"}));
        QVERIFY(d.validate().isEmpty());
        // From XYZ, which has neither charges nor residues: the caps, the charges the hydrogens imply
        // and the side-chain states come back.
        const auto fromXyz = [](const QString &sequence, const QString &n, const QString &c,
                                const QString &state) {
            Document built;
            buildPeptide(built, parseSequence(sequence), n, c, "L", state);
            auto read = xyzStructure(built.xyz());
            recognizeResidues(read);
            return std::pair{built, read};
        };
        const auto states = [](const Document &doc) {
            QStringList out;
            QMap<int, QString> byNumber;
            for (const auto &r : doc.residues())
                byNumber[r.number] = r.code + ":" + r.state + ":" + terminalStateName(r.nTerminal) + "/" +
                                     terminalStateName(r.cTerminal);
            return byNumber.values();
        };
        auto [built, read] = fromXyz("AHE", "ACE", "NME", "default");
        QCOMPARE(read.formalCharge(), built.formalCharge());
        QCOMPARE(read.formalCharge(), -1);
        QCOMPARE(states(read), QStringList({"ACE:default:internal/internal", "ALA:default:ACE/internal",
                                            "HIS:HIE:internal/internal", "GLU:default:internal/NME",
                                            "NME:default:internal/internal"}));
        QCOMPARE(read.chains().first().residues.size(), 5);
        // HIP: an imidazolium ring, whose bond orders from XYZ differ from the template's.
        for (const auto &[n, c] : {std::pair{"ACE", "NME"}, {"charged", "charged"}}) {
            Document hip;
            buildPeptide(hip, parseSequence("H"), n, c, "L", "HIP");
            auto again = xyzStructure(hip.xyz());
            recognizeResidues(again);
            QCOMPARE(again.formalCharge(), hip.formalCharge());
            QVERIFY(states(again).join(' ').contains("HIS:HIP:"));
        }
        std::tie(built, read) = fromXyz("KDE", "neutral", "neutral", "default");
        QCOMPARE(read.formalCharge(), built.formalCharge());
        QCOMPARE(states(read), QStringList({"LYS:default:neutral/internal", "ASP:default:internal/internal",
                                            "GLU:default:internal/neutral"}));
    }
    void missingSidechainRepair() {
        Document d;
        buildPeptide(d, {"ALA"}, "charged", "charged");
        const auto r = d.residues().first();
        ResidueId rid = r.id;
        AtomId cb = r.atoms["CB"];
        AtomId ca = r.atoms["CA"];
        Vec original = d.atom(ca).position;
        AtomIds removed{cb};
        for (AtomId n : d.neighbors(cb))
            if (d.atom(n).element == "H")
                removed << n;
        d.removeAtoms(removed);
        QVERIFY(residueDiagnostics(d, rid).join(' ').contains("CB"));
        repairResidue(d, rid);
        QCOMPARE(d.formula(), QString("C3H7NO2"));
        QVERIFY((d.atom(ca).position - original).norm() < 1e-12);
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
    }
    void capsAndCopies() {
        Document d;
        buildPeptide(d, {"ALA", "GLY", "SER"}, "ACE", "NME");
        QCOMPARE(d.formula(), QString("C11H20N4O5"));
        QCOMPARE(d.residues().size(), 5);
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
        duplicate(d, d.atomIds(), Vec(30, 0, 0));
        QCOMPARE(d.chains().size(), 2);
        for (const auto &chain : d.chains())
            QCOMPARE(chain.residues.size(), 5);
        QVERIFY(d.validate().isEmpty());
    }
    void cappedResidueEdits() {
        Document d;
        buildPeptide(d, {"ALA"}, "ACE", "NME");
        ResidueId rid;
        for (const auto &r : d.residues())
            if (r.code == "ALA")
                rid = r.id;
        mutateResidue(d, rid, "GLY", "default", "L");
        QCOMPARE(d.residues().size(), 3);
        QCOMPARE(d.formula(), QString("C5H10N2O2"));
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
        auto copy = d;
        deleteResidue(copy, rid);
        QVERIFY(copy.isEmpty());
        QVERIFY(copy.chains().isEmpty());
        setTerminals(d, rid, "charged", "charged");
        QCOMPARE(d.residues().size(), 1);
        QCOMPARE(d.formula(), QString("C2H5NO2"));
        QCOMPARE(d.formalCharge(), 0);
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
        // A replaced residue inside a chain keeps its amide hydrogen in the peptide plane, away from
        // the previous carbonyl carbon (the template's free amino group once put it 0.66 Å from it).
        for (const auto *code : {"ALA", "ARG", "ASN", "ASP", "CYS", "GLN", "GLU", "GLY", "HIS", "ILE", "LEU",
                                 "LYS", "MET", "PHE", "SER", "THR", "TRP", "TYR", "VAL"}) {
            Document p;
            buildPeptide(p, parseSequence("AHE"), "ACE", "NME");
            ResidueId his;
            for (const auto &r : p.residues())
                if (r.code == "HIS")
                    his = r.id;
            mutateResidue(p, his, code, "default", "L");
            const AtomId n = residue(p, his).atoms["N"];
            AtomId previous;
            for (const AtomId neighbor : p.neighbors(n))
                if (p.atom(neighbor).element == "C" && residueForAtom(p, neighbor) != his)
                    previous = neighbor;
            QVERIFY(previous.valid());
            for (const AtomId h : p.neighbors(n))
                if (p.atom(h).element == "H")
                    QVERIFY2((p.atom(h).position - p.atom(previous).position).norm() > 1.8, code);
            // Every amide N–H of the chain, the one next to the ACE cap included.
            for (const auto &r : p.residues()) {
                if (!r.atoms.contains("N") || !r.atoms.contains("CA"))
                    continue;
                const AtomId nitrogen = r.atoms["N"];
                for (const AtomId c : p.neighbors(nitrogen))
                    if (p.atom(c).element == "C" && c != r.atoms["CA"])
                        for (const AtomId h : p.neighbors(nitrogen))
                            if (p.atom(h).element == "H")
                                QVERIFY2((p.atom(h).position - p.atom(c).position).norm() > 1.8,
                                         qPrintable(r.code));
            }
        }
    }
    void pdbRoundTrip() {
        Document d;
        buildPeptide(d, {"ALA", "GLY", "SER"}, "charged", "charged");
        QTemporaryDir temp;
        auto path = temp.filePath("peptide.pdb");
        exportStructure(d, path);
        auto copy = importStructure(path);
        QCOMPARE(copy.atomCount(), 31);
        QCOMPARE(copy.residues().size(), 3);
        QVERIFY(copy.validate().isEmpty());
    }
    // An mmCIF file reads as the PDB file of the same atoms: names, residues, chains, bonds and their orders.
    void mmcifMatchesPdb() {
        Document d;
        buildPeptide(d, {"PHE", "HIS", "SER"}, "charged", "charged");
        QTemporaryDir temp;
        const auto pdb = temp.filePath("peptide.pdb"), cif = temp.filePath("peptide.cif");
        exportStructure(d, pdb);
        // Open Babel writes every bond as CONECT records, with their orders. Files from the PDB have them
        // only for hetero groups and disulfide bonds, which the distances also give, and mmCIF files none.
        QStringList atomRecords;
        for (const auto &line : QString::fromUtf8(readFile(pdb)).split('\n'))
            if (!line.startsWith("CONECT"))
                atomRecords << line;
        writeFile(pdb, atomRecords.join('\n').toUtf8());
        QString table = "data_PEPTIDE\n#\nloop_\n";
        for (const char *column :
             {"group_PDB", "id", "type_symbol", "label_atom_id", "label_alt_id", "label_comp_id",
              "label_asym_id", "label_seq_id", "pdbx_PDB_ins_code", "Cartn_x", "Cartn_y", "Cartn_z",
              "occupancy", "pdbx_formal_charge", "auth_seq_id", "auth_asym_id", "pdbx_PDB_model_num"})
            table += QString("_atom_site.%1\n").arg(column);
        for (const auto &line : atomRecords)
            if (line.startsWith("ATOM") || line.startsWith("HETATM")) {
                const auto field = [&](int from, int to) {
                    return line.mid(from - 1, to - from + 1).trimmed();
                };
                const auto charge = field(79, 80); // "1+" in PDB files, "+1" in mmCIF.
                table += QStringList{field(1, 6),
                                     field(7, 11),
                                     field(77, 78),
                                     '"' + field(13, 16) + '"',
                                     ".",
                                     field(18, 20),
                                     "A",
                                     field(23, 26),
                                     "?",
                                     field(31, 38),
                                     field(39, 46),
                                     field(47, 54),
                                     field(55, 60),
                                     charge.isEmpty() ? "?" : charge.right(1) + charge.left(1),
                                     field(23, 26),
                                     field(22, 22),
                                     "1"}
                             .join(' ') +
                         '\n';
            }
        writeFile(cif, table.toUtf8());
        const auto a = importStructure(cif), b = importStructure(pdb);
        QCOMPARE(a.atomCount(), b.atomCount());
        for (int i = 0; i < a.atomCount(); ++i) {
            QCOMPARE(a.atomAt(i).element, b.atomAt(i).element);
            QCOMPARE(a.atomAt(i).name, b.atomAt(i).name);
            QCOMPARE(a.atomAt(i).charge, b.atomAt(i).charge);
            QCOMPARE(a.atomAt(i).position, b.atomAt(i).position);
        }
        const auto bonds = [](const Document &d) {
            QStringList out;
            for (const auto &bond : d.bonds())
                out << QString("%1-%2 %3")
                           .arg(std::min(d.indexOf(bond.a), d.indexOf(bond.b)))
                           .arg(std::max(d.indexOf(bond.a), d.indexOf(bond.b)))
                           .arg(bondKindName(bond.kind));
            out.sort();
            return out;
        };
        QCOMPARE(bonds(a), bonds(b));
        QVERIFY(
            bonds(a).join(' ').contains("aromatic")); // The phenyl ring, from the typical hydrogen counts.
        QCOMPARE(a.residues().size(), 3);
        for (int i = 0; i < a.residues().size(); ++i) {
            QCOMPARE(a.residues()[i].code, b.residues()[i].code);
            QCOMPARE(a.residues()[i].number, b.residues()[i].number);
            QCOMPARE(a.residues()[i].metadata, b.residues()[i].metadata);
            QCOMPARE(a.residues()[i].atoms.keys(), b.residues()[i].atoms.keys());
            for (const auto &name : a.residues()[i].atoms.keys())
                QCOMPARE(a.indexOf(a.residues()[i].atoms[name]), b.indexOf(b.residues()[i].atoms[name]));
            QCOMPARE(a.residues()[i].nTerminal, b.residues()[i].nTerminal);
            QCOMPARE(a.residues()[i].cTerminal, b.residues()[i].cTerminal);
        }
        QCOMPARE(a.charge(), b.charge());
        QCOMPARE(a.data()["metadata"].toObject()["source_format"].toString(), QString("mmcif"));
    }
    // CIF syntax that other categories use, the author's names before the PDBx ones, chains longer than a
    // character, and MODEL/ALTLOC chosen as in PDB files.
    void mmcifTables() {
        const QByteArray text =
            "data_TEST\n"
            "# Other categories, whose values are not atoms.\n"
            "_struct.title 'it's a title with _tags'\n"
            "_struct_keywords.text\n"
            ";A text field\n"
            "_atom_site.id 7\n"
            ";\n"
            "loop_\n"
            "_entity.id\n"
            "_entity.type\n"
            "1 polymer\n"
            "2 \"non-polymer\"\n"
            "loop_\n"
            "_atom_site.group_PDB\n"
            "_atom_site.id\n"
            "_atom_site.type_symbol\n"
            "_atom_site.label_atom_id\n"
            "_atom_site.label_alt_id\n"
            "_atom_site.label_comp_id\n"
            "_atom_site.label_asym_id\n"
            "_atom_site.label_seq_id\n"
            "_atom_site.pdbx_PDB_ins_code\n"
            "_atom_site.Cartn_x\n"
            "_atom_site.Cartn_y\n"
            "_atom_site.Cartn_z\n"
            "_atom_site.occupancy\n"
            "_atom_site.pdbx_formal_charge\n"
            "_atom_site.auth_seq_id\n"
            "_atom_site.auth_asym_id\n"
            "_atom_site.pdbx_PDB_model_num\n"
            "ATOM   1 N  N     . GLY A 1 ? 0.000 0.000 0.000 1.00 ? 10 AA 1\n"
            "ATOM   2 C  CA    A GLY A 1 ? 1.450 0.000 0.000 0.40 ? 10 AA 1\n"
            "ATOM   3 C  CA    B GLY A 1 ? 1.460 0.100 0.000 0.60 ? 10 AA 1\n"
            "HETATM 4 ZN ZN    . ZN  B . ? 9.000 0.000 0.000 1.00 2 301 AB 1\n"
            "HETATM 5 O  \"O5'\" . XYZ C . A 0.000 9.000 0.000 1.00 ? 401 AB 1\n"
            "ATOM   6 N  N     . GLY A 1 ? 0.000 0.000 1.000 1.00 ? 10 AA 2 # The second model.\n"
            "data_SECOND\n"
            "_atom_site.id 8\n"
            "_atom_site.type_symbol C\n"
            "_atom_site.label_atom_id C\n"
            "_atom_site.Cartn_x 0\n"
            "_atom_site.Cartn_y 0\n"
            "_atom_site.Cartn_z 0\n";
        const auto atoms = readMmcif(text).atoms;
        QCOMPARE(atoms.size(), 6);
        QCOMPARE(atoms[0].chain, QString("AA"));
        QCOMPARE(atoms[0].number, 10);
        QCOMPARE(atoms[3].element, QString("Zn"));
        QCOMPARE(atoms[3].charge, 2);
        QCOMPARE(atoms[4].name, QString("O5'"));
        QCOMPARE(atoms[4].insertion, QString("A"));
        QCOMPARE(mmcifContents(readMmcif(text)).models, QStringList({"1", "2"}));
        // Automatically the location of the highest occupancy, else the one asked for.
        auto chosen = selectMmcif(atoms, {.model = 1});
        QCOMPARE(chosen.size(), 4);
        QCOMPARE(chosen[1].position.x(), 1.46);
        QVERIFY(chosen[1].altloc.isEmpty());
        QCOMPARE(selectMmcif(atoms, {.model = 1, .altloc = "A"})[1].position.x(), 1.45);
        QCOMPARE(selectMmcif(atoms, {.model = 2}).size(), 1);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, selectMmcif(atoms, {.model = 3}));

        QTemporaryDir temp;
        const auto path = temp.filePath("test.mmcif");
        writeFile(path, text);
        const auto d = importStructure(path, {.altloc = "A"});
        QCOMPARE(d.atomCount(), 4);
        QCOMPARE(d.atomAt(1).position.x(), 1.45);
        QCOMPARE(d.chains().size(), 2); // AA and AB, which Open Babel would both call A.
        QCOMPARE(d.residues().size(), 3);
        QCOMPARE(d.residues()[1].metadata["pdb_chain"].toString(), QString("AB"));
        QCOMPARE(d.residues()[1].chain, d.residues()[2].chain);
        QVERIFY(d.residues()[0].chain != d.residues()[1].chain);
        QCOMPARE(d.atomAt(2).charge, 2);
        QCOMPARE(d.data()["metadata"].toObject()["pdb_altloc"].toString(), QString("A"));
    }
    // Chains and kinds of residues of a PDB file: names from COMPND, a modified residue of SEQRES in the
    // polymer.
    void pdbChainsAndComponents() {
        const auto record = [](const char *type, int serial, const char *name, const char *residue,
                               char chain, int number, double x, double y, double z, const char *element) {
            return QString::asprintf("%-6s%5d %-4s %-3s %c%4d    %8.3f%8.3f%8.3f  1.00  0.00          %2s\n",
                                     type, serial, name, residue, chain, number, x, y, z, element);
        };
        const auto text = QString("COMPND    MOL_ID: 1;\n"
                                  "COMPND   2 MOLECULE: SPIKE PROTEIN;\n"
                                  "COMPND   3 CHAIN: A;\n"
                                  "COMPND   4 MOL_ID: 2;\n"
                                  "COMPND   5 MOLECULE: ANTIBODY HEAVY\n"
                                  "COMPND   6 CHAIN;\n"
                                  "COMPND   7 CHAIN: B, C;\n"
                                  "SEQRES   1 A    2  GLY MSE\n"
                                  "SEQRES   1 B    1  GLY\n"
                                  "SEQRES   1 C    1  GLY\n") +
                          record("ATOM", 1, "CA", "GLY", 'A', 1, 0, 0, 0, "C") +
                          record("HETATM", 2, "CA", "MSE", 'A', 2, 3.8, 0, 0, "C") +
                          record("ATOM", 3, "CA", "GLY", 'B', 1, 0, 5, 0, "C") +
                          record("ATOM", 4, "CA", "GLY", 'C', 1, 0, 10, 0, "C") +
                          record("HETATM", 5, "ZN", "ZN", 'A', 101, 5, 5, 5, "ZN") +
                          record("HETATM", 6, "O", "HOH", 'A', 201, 9, 9, 9, "O") +
                          record("HETATM", 7, "O", "HOH", 'B', 202, 9, 12, 9, "O") +
                          "CONECT    5    6\nEND\n";
        const auto contents = pdbContents(text);
        QCOMPARE(contents.models, QStringList{"1"});
        QVERIFY(!contents.altlocs);
        QCOMPARE(contents.chains.size(), 3);
        QCOMPARE(contents.chains[0].id, QString("A"));
        QCOMPARE(contents.chains[0].description, QString("SPIKE PROTEIN"));
        QCOMPARE(contents.chains[0].residues, 2); // MSE, a HETATM record of the sequence.
        QCOMPARE(contents.chains[2].description, QString("ANTIBODY HEAVY CHAIN"));
        QCOMPARE(contents.chains[0].groups, QStringList({"ZN", "HOH"}));
        QCOMPARE(contents.chains[1].groups, QStringList{"HOH"});
        QCOMPARE(contents.polymers, 4);
        QCOMPARE(contents.ligands, 1);
        QCOMPARE(contents.waters, 2);
        const auto serials = [](const QString &records) {
            QList<int> out;
            for (const auto &line : records.split('\n'))
                if (line.startsWith("ATOM") || line.startsWith("HETATM"))
                    out << line.mid(6, 5).toInt();
            return out;
        };
        auto chosen = preparePdb(text, {.chains = {"A"}, .water = false});
        QCOMPARE(serials(chosen), QList<int>({1, 2, 5}));
        QVERIFY(!chosen.contains("CONECT")); // It names the water left out.
        chosen = preparePdb(text, {.chains = {"A"}});
        QCOMPARE(serials(chosen), QList<int>({1, 2, 5, 6}));
        QVERIFY(chosen.contains("CONECT    5    6"));

        QTemporaryDir temp;
        const auto path = temp.filePath("entry.pdb");
        writeFile(path, text.toUtf8());
        const auto d = importStructure(path, {.chains = {"A", "B"}, .ligands = false, .water = false});
        QCOMPARE(d.atomCount(), 3);
        QCOMPARE(d.residues().size(), 3);
        const auto meta = d.data()["metadata"].toObject();
        QCOMPARE(meta["pdb_chains"].toArray(), QJsonArray({"A", "B"}));
        QCOMPARE(meta["pdb_components"].toArray(), QJsonArray({"polymer"}));
        QCOMPARE(importStructure(path).atomCount(), 7);
        // Without END, the last line break left a blank line that Open Babel took for a broken file.
        writeFile(path, record("ATOM", 1, "CA", "GLY", 'A', 1, 0, 0, 0, "C").toUtf8());
        QCOMPARE(importStructure(path).atomCount(), 1);
        writeFile(path, text.toUtf8());
        try {
            importStructure(path, {.chains = {"X"}});
            QFAIL("read no atoms");
        } catch (const std::exception &e) {
            QVERIFY(QString::fromUtf8(e.what()).contains("鎖・成分"));
        }
    }
    // The same of an mmCIF file, from its entities; without them, from the records and the water names.
    void alternateLocations() {
        // One choice for PDB and mmCIF files: in each residue the location with the highest total
        // occupancy, the first by name among equals; or the one location asked for.
        AltlocChoice best({});
        best.add("A 12", "A", .3);
        best.add("A 12", "B", .7);
        best.add("A 12", "A", .3);
        best.add("A 12", {}, 1);
        best.add("A 13", "B", .5);
        best.add("A 13", "A", .5);
        QVERIFY(best.keeps("A 12", {}) && best.keeps("A 12", "B") && !best.keeps("A 12", "A"));
        QVERIFY(best.keeps("A 13", "A") && !best.keeps("A 13", "B"));
        QVERIFY(best.keeps("A 14", {}) && !best.keeps("A 14", "A"));
        AltlocChoice second("B");
        second.add("A 12", "A", .9);
        second.add("A 12", "B", .1);
        QVERIFY(second.keeps("A 12", {}) && second.keeps("A 12", "B") && !second.keeps("A 12", "A"));
        // And one count of what an entry holds, from the atoms of either format.
        MacromoleculeContents contents;
        MacromoleculeCount count(contents);
        count.add("GLY A 1", "A", "GLY", ResidueKind::Polymer, {});
        count.add("GLY A 1", "A", "GLY", ResidueKind::Polymer, {}, "LYSOZYME");
        count.add("ALA A 2", "A", "ALA", ResidueKind::Polymer, "A", "LYSOZYME");
        count.add("ALA A 2", "A", "ALA", ResidueKind::Polymer, "B", "LYSOZYME");
        count.add("ALA A 2", "A", "ALA", ResidueKind::Polymer, "A", "LYSOZYME");
        count.add("ZN A 101", "A", "ZN", ResidueKind::Ligand, {});
        count.add("ZN A 102", "A", "ZN", ResidueKind::Ligand, {});
        count.add("HOH B 201", "B", "HOH", ResidueKind::Water, {});
        QCOMPARE(contents.chains.size(), 2);
        QCOMPARE(contents.chains[0].description, QString("LYSOZYME"));
        QCOMPARE(contents.chains[0].residues, 2);
        QCOMPARE(contents.chains[0].groups, QStringList{"ZN"});
        QCOMPARE(contents.chains[1].groups, QStringList{"HOH"});
        QCOMPARE(contents.polymers, 2);
        QCOMPARE(contents.ligands, 2);
        QCOMPARE(contents.waters, 1);
        // The atoms, at one location of each residue (the first): what a selection would read.
        QVERIFY((contents.chains[0].atoms == std::array<int, 3>{4, 2, 0}));
        QVERIFY((contents.chains[1].atoms == std::array<int, 3>{0, 0, 1}));
        QCOMPARE(contents.atoms(), 7);
        MacromoleculeSelection selection;
        selection.chains = {"B"};
        QCOMPARE(contents.atoms(selection), 1);
        selection = {};
        selection.ligands = false;
        QCOMPARE(contents.atoms(selection), 5);
    }
    // An entry of more atoms than MolForma opens (3J3Q, a virus capsid of 2.4 million) fails at its
    // selection, before any bond is looked for; its chains open a part at a time.
    void macromoleculeAtomLimit() {
        checkMacromoleculeAtoms(MacromoleculeAtomLimit);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, checkMacromoleculeAtoms(MacromoleculeAtomLimit + 1));
        QVector<MmcifAtom> atoms(MacromoleculeAtomLimit + 1);
        for (int i = 0; i < atoms.size(); ++i) {
            atoms[i].chain = i ? "B" : "A";
            atoms[i].number = i + 1;
            atoms[i].name = "CA";
            atoms[i].residue = "GLY";
            atoms[i].element = "C";
        }
        try {
            selectMmcif(atoms, {});
            QFAIL("The selection exceeds the limit.");
        } catch (const std::runtime_error &e) {
            QVERIFY(QString::fromUtf8(e.what()).contains(QString::number(MacromoleculeAtomLimit + 1)));
            QVERIFY(QString::fromUtf8(e.what()).contains(QString::number(MacromoleculeAtomLimit)));
        }
        MacromoleculeSelection chain;
        chain.chains = {"B"};
        QCOMPARE(selectMmcif(atoms, chain).size(), MacromoleculeAtomLimit);
        // In PDB files too, counting the atoms of the location read.
        QString pdb;
        for (int i = 1; i < MacromoleculeAtomLimit; ++i)
            pdb += QString::asprintf(
                "ATOM  %5d  CA  GLY A%4d       0.000   0.000   0.000  1.00  0.00           C\n", i % 100000,
                i % 10000);
        const QString located =
            "ATOM      1  CA AGLY Z   1       0.000   0.000   0.000  0.60  0.00           C\n"
            "ATOM      2  CA BGLY Z   1       1.000   0.000   0.000  0.40  0.00           C\n";
        QCOMPARE(preparePdb(pdb + located, {}).count('\n'), MacromoleculeAtomLimit);
        QVERIFY_THROWS_EXCEPTION(
            std::runtime_error,
            preparePdb(pdb + QString(located).replace("AGLY", " GLY").replace("BGLY", " GLY"), {}));
    }
    // Atoms of unknown elements (UNX, an unknown atom or ion, has the element X) are left out, named in the
    // notes, and the rest of the entry opens (10AX: a protein, three zinc ions, sinefungin and one UNX).
    void unknownElements() {
        QTemporaryDir dir;
        const auto pdb = dir.filePath("unx.pdb"), cif = dir.filePath("unx.cif");
        writeFile(pdb, "HETATM    1 ZN    ZN A 101       0.000   0.000   0.000  1.00  0.00          ZN\n"
                       "HETATM    2 UNK  UNX A1005       5.000   0.000   0.000  1.00  0.00           X\n");
        const QByteArray table =
            "data_UNX\nloop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
            "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.auth_asym_id\n"
            "_atom_site.auth_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n"
            "_atom_site.Cartn_z\n";
        writeFile(cif, table + "HETATM 1 ZN ZN ZN A 101 0 0 0\nHETATM 2 X UNK UNX A 1005 5 0 0\n");
        for (const auto &path : {pdb, cif}) {
            const auto imported = importStructureWithNotes(path);
            QCOMPARE(imported.document.atomCount(), 1);
            QCOMPARE(imported.document.atomAt(0).element, QString("Zn"));
            QCOMPARE(imported.document.residues().size(), 1);
            QCOMPARE(imported.notes, QStringList{"UNX A 1005 の原子 UNK"});
        }
        // An entry of nothing else does not open.
        writeFile(cif, table + "HETATM 2 X UNK UNX A 1005 5 0 0\n");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, importStructure(cif));
    }
    // Bond orders and aromaticity are perceived a few thousand atoms at a time, the molecules kept whole: 500
    // benzene rings, 3000 atoms, make two pieces, and a ring split at 2000 atoms would lose its aromaticity.
    void bondOrdersByMolecule() {
        QTemporaryDir dir;
        QString pdb;
        for (int ring = 0; ring < 500; ++ring)
            for (int k = 0; k < 6; ++k)
                pdb += QString::asprintf(
                    "HETATM%5d  C%d  BNZ A%4d    %8.3f%8.3f%8.3f  1.00  0.00           C\n", 6 * ring + k + 1,
                    k + 1, ring + 1, 8.0 * (ring % 20) + 1.39 * std::cos(k * M_PI / 3),
                    8.0 * (ring / 20) + 1.39 * std::sin(k * M_PI / 3), 0.0);
        for (const auto &name : {"rings.pdb", "rings.cif"}) {
            auto text = pdb;
            if (QString(name).endsWith(".cif")) { // The same atoms as a PDBx/mmCIF table.
                text = "data_RINGS\nloop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
                       "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.auth_asym_id\n"
                       "_atom_site.auth_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n";
                for (const auto &line : pdb.split('\n', Qt::SkipEmptyParts))
                    text += QStringList{"HETATM",
                                        line.mid(6, 5).trimmed(),
                                        "C",
                                        line.mid(12, 4).trimmed(),
                                        "BNZ",
                                        "A",
                                        line.mid(22, 4).trimmed(),
                                        line.mid(30, 8).trimmed(),
                                        line.mid(38, 8).trimmed(),
                                        line.mid(46, 8).trimmed()}
                                .join(' ') +
                            '\n';
            }
            writeFile(dir.filePath(name), text.toUtf8());
            const auto d = importStructure(dir.filePath(name));
            QCOMPARE(d.atomCount(), 3000);
            QCOMPARE(d.bonds().size(), 3000);
            for (const auto &bond : d.bonds())
                QCOMPARE(bond.kind, BondKind::Aromatic);
            QCOMPARE(d.residues().size(), 500);
        }
    }
    void mmcifChainsAndComponents() {
        const QByteArray atoms =
            "loop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
            "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.label_asym_id\n"
            "_atom_site.label_entity_id\n_atom_site.label_seq_id\n_atom_site.Cartn_x\n"
            "_atom_site.Cartn_y\n_atom_site.Cartn_z\n_atom_site.auth_seq_id\n"
            "_atom_site.auth_asym_id\n"
            "ATOM   1 C  CA GLY A 1 1 0   0 0 1   A\n"
            "HETATM 2 C  CA MSE A 1 2 3.8 0 0 2   A\n"
            "ATOM   3 C  CA GLY B 1 1 0   5 0 1   BB\n"
            "HETATM 4 ZN ZN ZN  C 2 . 5   5 5 101 A\n"
            "HETATM 5 O  O  HOH D 3 . 9   9 9 201 A\n";
        const auto entry = readMmcif("data_TEST\nloop_\n_entity.id\n_entity.type\n_entity.pdbx_description\n"
                                     "1 polymer 'Spike protein'\n2 non-polymer 'ZINC ION'\n3 water water\n" +
                                     atoms);
        QCOMPARE(entry.atoms[1].kind, ResidueKind::Polymer); // MSE, of the polymer entity.
        QCOMPARE(entry.atoms[3].kind, ResidueKind::Ligand);
        QCOMPARE(entry.atoms[4].kind, ResidueKind::Water);
        const auto contents = mmcifContents(entry);
        QCOMPARE(contents.chains.size(), 2);
        QCOMPARE(contents.chains[1].id, QString("BB"));
        QCOMPARE(contents.chains[1].description, QString("Spike protein"));
        QCOMPARE(contents.chains[0].residues, 2);
        QCOMPARE(contents.chains[0].groups, QStringList({"ZN", "HOH"}));
        QCOMPARE(contents.polymers, 3);
        QCOMPARE(contents.ligands, 1);
        QCOMPARE(contents.waters, 1);
        QCOMPARE(selectMmcif(entry.atoms, {.chains = {"BB"}}).size(), 1);
        QCOMPARE(selectMmcif(entry.atoms, {.water = false}).size(), 4);
        QCOMPARE(selectMmcif(entry.atoms, {.ligands = false, .water = false}).size(), 3);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 selectMmcif(entry.atoms, {.chains = {"BB"}, .polymer = false}));
        // One entity as items; atoms without an entity by their record and name.
        const auto items =
            readMmcif("data_TEST\n_entity.id 1\n_entity.type polymer\n_entity.pdbx_description 'Peptide'\n" +
                      QByteArray(atoms).replace(" 1 1 0   5", " . 1 0   5").replace(" 1 2 3.8", " . 2 3.8"));
        QCOMPARE(items.descriptions.value("1"), QString("Peptide"));
        QCOMPARE(items.atoms[0].kind, ResidueKind::Polymer);
        QCOMPARE(items.atoms[1].kind, ResidueKind::Ligand); // A HETATM record without its entity.
        QCOMPARE(items.atoms[2].kind, ResidueKind::Polymer);
        QCOMPARE(items.atoms[3].kind, ResidueKind::Ligand);
        QCOMPARE(items.atoms[4].kind, ResidueKind::Water);
    }
    void mmcifErrorsNameTheProblem() {
        const auto message = [](const QByteArray &text) {
            try {
                readMmcif(text);
            } catch (const std::exception &e) {
                return QString::fromUtf8(e.what());
            }
            return QString();
        };
        const QByteArray header =
            "data_X\nloop_\n_atom_site.id\n_atom_site.type_symbol\n_atom_site.label_atom_id\n"
            "_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n";
        QVERIFY(message(header + "1 C C 0 0 0\n").isEmpty());
        QVERIFY(message(header + "1 C C 0 0 0\n2 C C 0 x 0\n").contains("10行目"));
        QVERIFY(message(header + "1 C C 0 0 ?\n").contains("9行目"));
        QVERIFY(message(header + "1 C C 0 0\n").contains("2行目")); // The loop_ that a value is missing from.
        QVERIFY(message(header + "1 C 'C 0 0 0\n").contains("9行目"));
        QVERIFY(message("data_X\n_struct.title\n;open\n").contains("3行目"));
        QVERIFY(message("data_X\nloop_\n_atom_site.id\n_atom_site.Cartn_x\n1 0\n").contains("Cartn_z"));
        // A small-molecule CIF has fractional coordinates in _atom_site_fract_x, not an mmCIF table.
        QVERIFY(message("data_X\nloop_\n_atom_site_label\n_atom_site_fract_x\n_atom_site_fract_y\n"
                        "_atom_site_fract_z\nC1 0.1 0.2 0.3\n")
                    .contains("_atom_site"));
    }
    // Structure files open gzip-compressed, as the PDB hands them out, through the readers of their format.
    void compressedStructureFiles() {
        QCOMPARE(structureSuffix("/data/10MU.CIF.GZ"), QString("cif"));
        QCOMPARE(structureSuffix("pdb10mu.ent.gz"), QString("ent"));
        QCOMPARE(structureSuffix("water.xyz"), QString("xyz"));
        QTemporaryDir temp;
        const auto file = [&](const QString &name, const QByteArray &bytes) {
            const auto path = temp.filePath(name);
            writeFile(path, bytes);
            return path;
        };
        const QByteArray xyz = "3\nwater\nO 0 0 0\nH .96 0 0\nH -.24 .93 0\n";
        QCOMPARE(importStructure(file("water.xyz.gz", gzip(xyz))).atomCount(), 3);
        Document peptide;
        buildPeptide(peptide, {"ALA", "GLY", "SER"}, "charged", "charged");
        const auto pdb = temp.filePath("peptide.pdb");
        exportStructure(peptide, pdb);
        const auto plain = importStructure(pdb);
        const auto packed = importStructure(file("peptide.ent.gz", gzip(readFile(pdb))));
        QCOMPARE(packed.atomCount(), plain.atomCount());
        QCOMPARE(packed.bonds().size(), plain.bonds().size());
        QCOMPARE(packed.residues().size(), 3);
        QCOMPARE(packed.data()["metadata"].toObject()["source_format"].toString(), QString("pdb"));
        // Members joined with cat read as one file.
        QCOMPARE(readStructureFile(file("joined.xyz.gz", gzip(xyz.left(10)) + gzip(xyz.mid(10)))), xyz);
        const auto refusal = [](const std::function<void()> &read) {
            try {
                read();
            } catch (const std::exception &e) {
                return QString::fromUtf8(e.what());
            }
            return QString();
        };
        QVERIFY(refusal([&] {
                    readStructureFile(file("cut.xyz.gz", gzip(xyz).chopped(4)));
                }).contains("cut.xyz.gz"));
        QVERIFY(refusal([&] { readStructureFile(file("plain.xyz.gz", xyz)); }).contains("gzip"));
        // A small file that would decompress past the limit stops there.
        QVERIFY(refusal([&] {
                    readStructureFile(file("zeros.xyz.gz", gzip(QByteArray(3 << 20, '0'))), 1 << 20);
                }).contains("1 MiB"));
        const auto project = readFile(QString(FIXTURE_DIR) + "/ala_gly_ser.molforma.json");
        QVERIFY(refusal([&] {
                    importStructure(file("project.molforma.json.gz", gzip(project)));
                }).contains("圧縮"));
    }
    // A cluster model: the residues around a center, the peptide bonds so cut ending in hydrogens on fixed
    // atoms.
    void siteCutOut() {
        Document d;
        buildPeptide(d, {"ALA", "GLY", "LYS", "ALA", "GLY"}, "charged", "charged");
        d.setCharge(d.expectedCharge());
        QCOMPARE(d.residues()[2].code, QString("LYS"));
        const auto center = d.residues()[2].atoms.values();
        // A water beside the middle residue and one far away, outside residues.
        const auto addWater = [&](const Vec &at) {
            auto water = Document::fromXyz("3\n\nO 0 0 0\nH .76 0 .59\nH -.76 0 .59\n");
            AtomIds added;
            for (auto a : water.atoms()) {
                a.position += at;
                added << d.addAtom(a);
            }
            for (const auto &b : water.bonds())
                d.setBond(added[water.indexOf(b.a)], added[water.indexOf(b.b)], b.kind, b.source);
            return added;
        };
        const Vec ca = d.atom(d.residues()[2].atoms["CA"]).position;
        const auto nearWater = addWater(ca + Vec(0, 0, 1.9));
        addWater(ca + Vec(40, 0, 0));
        QSet<AtomId> residues; // The middle residue and its neighbors, bonded to it.
        for (int r = 1; r <= 3; ++r)
            for (const AtomId id : d.residues()[r].atoms)
                residues.insert(id);
        const auto set = [](const AtomIds &ids) { return QSet<AtomId>(ids.begin(), ids.end()); };
        const auto site = siteAtoms(d, center, {.radius = 2});
        QCOMPARE(set(site), residues + set(nearWater));
        QCOMPARE(set(siteAtoms(d, center, {.radius = 2, .waters = false})), residues);
        // Atom by atom: the backbone atoms bonded to the center, with their hydrogens, not their residues.
        const auto atoms = set(siteAtoms(d, center, {.radius = 2, .wholeResidues = false}));
        QVERIFY(atoms.contains(d.residues()[1].atoms["C"]) && !atoms.contains(d.residues()[1].atoms["N"]));
        QVERIFY(atoms.contains(d.residues()[3].atoms["N"]) && !atoms.contains(d.residues()[3].atoms["CA"]));
        const Topology before(d);
        const auto amide = before.neighbors(d, d.residues()[3].atoms["N"]);
        QVERIFY(std::any_of(amide.begin(), amide.end(),
                            [&](const AtomId h) { return d.atom(h).element == "H" && atoms.contains(h); }));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, siteAtoms(d, {}));

        auto cut = d;
        const auto links = cutOutSite(cut, site);
        QCOMPARE(links.size(), 2); // GLY–ALA and ALA–GLY, at either end.
        QCOMPARE(cut.atomCount(), site.size() + 2);
        QCOMPARE(cut.residues().size(), 3);
        QVERIFY2(cut.validate().isEmpty(), qPrintable(cut.validate().join('\n')));
        QCOMPARE(cut.charge(), 1); // Lys; the charged ends are gone.
        const Topology after(cut);
        for (const AtomId h : links) {
            const auto partners = after.neighbors(cut, h);
            QCOMPARE(partners.size(), 1);
            const auto &atom = after.atom(cut, partners[0]);
            QVERIFY(atom.fixed);
            // Along the bond that was cut, at the X–H length.
            AtomId outside;
            for (const AtomId n : before.neighbors(d, atom.id))
                if (!site.contains(n))
                    outside = n;
            const Vec bond = d.atom(outside).position - atom.position,
                      link = cut.atom(h).position - atom.position;
            QVERIFY(std::abs(link.norm() - element(atom.element).radius - element("H").radius) < 1e-9);
            QVERIFY(link.normalized().dot(bond.normalized()) > 1 - 1e-9);
        }
        QVERIFY(cut.atom(d.residues()[1].atoms["N"]).fixed && cut.atom(d.residues()[3].atoms["C"]).fixed);
        auto loose = d;
        cutOutSite(loose, site, {.fixCuts = false});
        QVERIFY(
            std::none_of(loose.atoms().begin(), loose.atoms().end(), [](const Atom &a) { return a.fixed; }));
        // Structures from the PDB have no hydrogens: they are added after the cut-out, the fixed atoms
        // staying.
        auto heavy = d;
        AtomIds hydrogens;
        for (const auto &a : heavy.atoms())
            if (a.element == "H")
                hydrogens << a.id;
        heavy.removeAtoms(hydrogens);
        cutOutSite(heavy, siteAtoms(heavy, heavy.residues()[2].atoms.values(), {.radius = 2}));
        QMap<AtomId, Vec> fixed;
        for (const auto &a : heavy.atoms())
            if (a.fixed)
                fixed[a.id] = a.position;
        QCOMPARE(fixed.size(), 2);
        completeHydrogens(heavy);
        QVERIFY2(heavy.validate().isEmpty(), qPrintable(heavy.validate().join('\n')));
        for (auto it = fixed.begin(); it != fixed.end(); ++it)
            QCOMPARE(heavy.atom(it.key()).position, it.value());
        QCOMPARE(heavy.formula(), cut.formula()); // The same model as cut out with its hydrogens.

        // Bonds to metals end without a hydrogen; fixed atoms stay.
        auto zinc = Document::fromXyz("3\n\nZn 0 0 0\nC 2 0 0\nC 3.5 0 0\n");
        const auto ids = zinc.atomIds();
        zinc.clearBonds();
        zinc.setBond(ids[0], ids[1], BondKind::Single);
        zinc.setBond(ids[1], ids[2], BondKind::Single);
        auto copy = zinc;
        QCOMPARE(cutOutSite(copy, {ids[1], ids[2]}).size(), 0);
        copy = zinc;
        QCOMPARE(cutOutSite(copy, {ids[0], ids[1]}).size(), 1);
        zinc.updateAtomAt(2, [](Atom &a) { a.fixed = true; });
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, cutOutSite(zinc, {ids[0], ids[1]}));
    }
    // Hydrogens in the states of pH 7 for a structure without them: the same peptide as built with its
    // charged groups, His on the nitrogen not bound to a metal, water and ions bound to a metal.
    void protonation() {
        Document built;
        buildPeptide(built, {"ALA", "ASP", "GLU", "LYS", "ARG", "HIS", "CYS", "TYR"}, "charged", "charged");
        built.setCharge(built.expectedCharge());
        const auto strip = [](Document d) {
            AtomIds hydrogens;
            for (int i = 0; i < d.atomCount(); ++i) {
                d.updateAtomAt(i, [](Atom &a) { a.charge = 0; });
                if (d.atomAt(i).element == "H")
                    hydrogens << d.atomAt(i).id;
            }
            d.removeAtoms(hydrogens);
            d.setCharge(d.expectedCharge());
            return d;
        };
        auto d = strip(built);
        protonate(d);
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join('\n')));
        QCOMPARE(d.formula(), built.formula());
        QCOMPARE(d.charge(), built.charge());
        QCOMPARE(d.charge(), 0); // Asp, Glu −1; Lys, Arg +1; NH3+ and COO− at the ends.
        const auto his = [](const Document &d) {
            for (const auto &r : d.residues())
                if (r.code == "HIS")
                    return r;
            return Residue();
        };
        const auto hydrogenOn = [](const Document &d, AtomId atom) {
            const auto bonded = d.neighbors(atom);
            return std::count_if(bonded.begin(), bonded.end(),
                                 [&](const AtomId n) { return d.atom(n).element == "H"; });
        };
        QCOMPARE(his(d).state, QString("HIE"));
        QCOMPARE(hydrogenOn(d, his(d).atoms["NE2"]), 1);
        QCOMPARE(hydrogenOn(d, his(d).atoms["ND1"]), 0);

        // A zinc ion bound to NE2 of His and to SG of Cys, with a water bound to it.
        d = strip(built);
        const auto ne2 = d.atom(his(d).atoms["NE2"]), ring = d.atom(his(d).atoms["CE1"]);
        const Vec at = ne2.position + (ne2.position - ring.position).normalized() * 2.0;
        auto ion = Document::fromXyz(
            QString("2\n\nZn %1 %2 %3\nO %1 %2 %4\n").arg(at.x()).arg(at.y()).arg(at.z()).arg(at.z() + 2.1));
        const AtomId zinc = d.addAtom(ion.atomAt(0)), water = d.addAtom(ion.atomAt(1));
        AtomId sg;
        for (const auto &r : d.residues())
            if (r.code == "CYS")
                sg = r.atoms["SG"];
        d.setBond(zinc, ne2.id, BondKind::Single);
        d.setBond(zinc, water, BondKind::Single);
        d.setBond(zinc, sg, BondKind::Single);
        registerResidue(d, {zinc}, "ZN");
        registerResidue(d, {water}, "HOH");
        d.setCharge(d.expectedCharge());
        protonate(d);
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join('\n')));
        QCOMPARE(his(d).state, QString("HID"));
        QCOMPARE(hydrogenOn(d, his(d).atoms["NE2"]), 0);
        QCOMPARE(hydrogenOn(d, his(d).atoms["ND1"]), 1);
        QCOMPARE(hydrogenOn(d, water), 2);
        QCOMPARE(hydrogenOn(d, sg), 0);
        QCOMPARE(d.atom(sg).charge, -1);
        QCOMPARE(d.atom(zinc).charge, 2);
        QCOMPARE(d.charge(), 1); // The peptide, Zn2+ and the thiolate.
        for (const auto &b : d.bonds())
            if (b.a == zinc || b.b == zinc)
                QVERIFY(b.kind == BondKind::Dative && b.b == zinc); // From the donor.
    }
    // The charged groups of the residues removed around a site stay as point charges, within their radius.
    void siteSurroundingCharges() {
        Document d;
        buildPeptide(d, {"GLY", "LYS", "GLY", "ASP", "GLY"}, "charged", "charged");
        d.setCharge(d.expectedCharge());
        const auto site = siteAtoms(d, d.residues()[2].atoms.values(), {.radius = 0.1});
        QCOMPARE(site.size(), d.residues()[2].atoms.size());
        auto cut = d;
        cutOutSite(cut, site, {.charges = true, .chargeRadius = 100});
        // NH3+ and Lys NZ +1, the carboxylates of Asp and of the C terminus −0.5 on each oxygen.
        QCOMPARE(cut.pointCharges().size(), 6);
        double sum = 0;
        for (const auto &q : cut.pointCharges()) {
            sum += q.charge;
            QCOMPARE(q.source, QString("site"));
        }
        QVERIFY(std::abs(sum) < 1e-12);
        QCOMPARE(std::count_if(cut.pointCharges().begin(), cut.pointCharges().end(),
                               [](const PointCharge &q) { return q.charge == 1; }),
                 2);
        auto near = d;
        cutOutSite(near, site, {.charges = true, .chargeRadius = 2});
        QVERIFY(near.pointCharges().size() < 6);
        // With hydrogens in the states of pH 7: the site is the glycine capped with hydrogens.
        auto protonated = d;
        cutOutSite(protonated, site, {.hydrogens = true});
        QVERIFY2(protonated.validate().isEmpty(), qPrintable(protonated.validate().join('\n')));
        QCOMPARE(protonated.charge(), 0);
        QVERIFY(protonated.pointCharges().isEmpty());
    }
    void siteOfACalculation() {
        // The point charges a cut leaves belong to the calculation: the setting goes on with them.
        Document d;
        buildPeptide(d, {"GLY", "LYS", "GLY", "ASP", "GLY"}, "charged", "charged");
        d.setCharge(d.expectedCharge());
        setNwchemSetting(d, "title", "kept");
        const auto site = siteAtoms(d, d.residues()[2].atoms.values(), {.radius = 0.1});
        QVERIFY(!nwchemSettings(d)["include_point_charges"].toBool());
        auto plain = d, reference = d;
        QCOMPARE(cutOutNwchemSite(plain, site, {}).size(), cutOutSite(reference, site, {}).size());
        QCOMPARE(plain.atomCount(), reference.atomCount());
        QVERIFY(plain.pointCharges().isEmpty());
        QVERIFY(!plain.data()["nwchem"].toObject().contains("include_point_charges"));
        auto charged = d;
        cutOutNwchemSite(charged, site, {.charges = true, .chargeRadius = 100});
        QCOMPARE(charged.pointCharges().size(), 6);
        QVERIFY(nwchemSettings(charged)["include_point_charges"].toBool());
        // Charges asked for, but none within reach: the setting stays.
        auto far = d;
        cutOutNwchemSite(far, site, {.charges = true, .chargeRadius = 0.01});
        QVERIFY(far.pointCharges().isEmpty());
        QVERIFY(!nwchemSettings(far)["include_point_charges"].toBool());
        // The site of another structure replaces the document's: its charge and point charges, the
        // document's settings.
        auto target = Document::fromXyz("1\nNe\nNe 0 0 0\n");
        setNwchemSetting(target, "title", "target");
        target.setCharge(3);
        target.addPointCharge(PointCharge{});
        replaceWithNwchemSite(target, d, site, {.charges = true, .chargeRadius = 100});
        QCOMPARE(target.atomCount(), charged.atomCount());
        QCOMPARE(target.charge(), charged.charge());
        QCOMPARE(target.pointCharges().size(), 6);
        QCOMPARE(nwchemSettings(target)["title"].toString(), QString("target"));
        QVERIFY(nwchemSettings(target)["include_point_charges"].toBool());
        QVERIFY2(target.validate().isEmpty(), qPrintable(target.validate().join(';')));
        // Without charges the document keeps its own point charges and the setting.
        auto bare = Document::fromXyz("1\nNe\nNe 0 0 0\n");
        bare.addPointCharge(PointCharge{});
        replaceWithNwchemSite(bare, d, site, {});
        QCOMPARE(bare.pointCharges().size(), 1);
        QVERIFY(!nwchemSettings(bare)["include_point_charges"].toBool());
    }
    void derivedCalculations() {
        // Another task under the name with a suffix, within the 64 characters a name may have.
        auto d = Document::fromXyz("1\nNe\nNe 0 0 0\n");
        setNwchemSetting(d, "start", "ethene");
        auto ts = d;
        deriveNwchemCalculation(ts, "saddle_frequencies", "_ts");
        QCOMPARE(nwchemSettings(ts)["task"].toString(), QString("saddle_frequencies"));
        QCOMPARE(nwchemSettings(ts)["start"].toString(), QString("ethene_ts"));
        auto kept = d;
        deriveNwchemCalculation(kept, "irc", "_irc", true);
        QCOMPARE(nwchemSettings(kept)["start"].toString(), QString("ethene_irc"));
        // Exactly 64 characters still fit; one more is cut, or with keepLongName the name stays.
        const QString fits(61, 'a'), longer(62, 'b');
        for (const bool keep : {false, true}) {
            auto x = d;
            setNwchemSetting(x, "start", fits);
            deriveNwchemCalculation(x, "optimize", "_ts", keep);
            QCOMPARE(nwchemSettings(x)["start"].toString(), fits + "_ts");
            setNwchemSetting(x, "start", longer);
            deriveNwchemCalculation(x, "energy", "_ts", keep);
            QCOMPARE(nwchemSettings(x)["start"].toString(), keep ? longer : longer + "_t");
            QCOMPARE(nwchemSettings(x)["task"].toString(), QString("energy"));
            QVERIFY(nwchemSettings(x)["start"].toString().size() <= MaximumNwchemNameLength);
        }
    }
    void nebEndFiles() {
        QTemporaryDir dir;
        // Logs by their suffix; everything else is a structure file.
        for (const auto *name : {"a.out", "b.LOG", "c.nwo"}) {
            writeFile(dir.filePath(name), "NWChem\n");
            QVERIFY(nebEndFileIsLog(dir.filePath(name)));
        }
        const auto frames = dir.filePath("path.xyz");
        writeFile(frames, "2\none\nH 0 0 0\nH 0 0 0.7\n2\ntwo\nH 0 0 0\nH 0 0 0.9\n");
        QVERIFY(!nebEndFileIsLog(frames));
        // The last frame of an XYZ with several, the structure of other files.
        QVERIFY((nebEndFromFile(frames).atomAt(1).position - Vec(0, 0, 0.9)).norm() < 1e-12);
        const auto single = dir.filePath("one.xyz");
        writeFile(single, "2\none\nH 0 0 0\nH 0 0 0.7\n");
        QVERIFY((nebEndFromFile(single).atomAt(1).position - Vec(0, 0, 0.7)).norm() < 1e-12);
        const auto project = dir.filePath("end.molforma.json");
        saveProject(Document::fromXyz("1\nNe\nNe 1 2 3\n"), project);
        QVERIFY(!nebEndFileIsLog(project));
        QVERIFY((nebEndFromFile(project).atomAt(0).position - Vec(1, 2, 3)).norm() < 1e-12);
        // The last structure of a log.
        const auto log = dir.filePath("end.out");
        const auto geometry = [](double x) {
            return QString(" Output coordinates in angstroms (scale by 1.8897 to convert to a.u.)\n\n"
                           " No. Tag Charge X Y Z\n ---- ---- ------ ----- ----- -----\n"
                           " 1 O 8.0 0.0 0.0 0.0\n 2 H 1.0 %1 0.0 0.6\n 3 H 1.0 -0.9 0.0 0.6\n\n")
                .arg(x);
        };
        writeFile(log, ("NWChem\n" + geometry(0.9) + geometry(1.2)).toUtf8());
        const auto end = nebEndFromFile(log);
        QCOMPARE(end.atomCount(), 3);
        QVERIFY(std::abs(end.atomAt(1).position.x() - 1.2) < 1e-12);
        writeFile(dir.filePath("empty.out"), "NWChem\n");
        QVERIFY_THROWS_EXCEPTION(std::exception, nebEndFromFile(dir.filePath("empty.out")));
        QVERIFY_THROWS_EXCEPTION(std::exception, nebEndFromLog(ResultData()));
        // A regular file of at most 128 MiB, whatever its kind.
        QCOMPARE(MaximumNebEndFileBytes, qint64(128) * 1024 * 1024);
        QVERIFY_THROWS_EXCEPTION(std::exception, nebEndFileIsLog(dir.path()));
        QVERIFY_THROWS_EXCEPTION(std::exception, nebEndFileIsLog(dir.filePath("missing.xyz")));
        for (const auto *name : {"large.xyz", "large.out"}) {
            QFile large(dir.filePath(name));
            QVERIFY(large.open(QIODevice::WriteOnly));
            QVERIFY(large.resize(MaximumNebEndFileBytes + 1)); // Sparse: no data is written.
            large.close();
            try {
                nebEndFromFile(large.fileName());
                QFAIL("A file beyond the limit was read");
            } catch (const std::exception &e) {
                QVERIFY2(QString::fromUtf8(e.what()).contains("128 MiB"), e.what());
            }
            QVERIFY(large.resize(MaximumNebEndFileBytes));
            QCOMPARE(nebEndFileIsLog(large.fileName()), QString(name).endsWith(".out"));
            QVERIFY(large.remove());
        }
    }
    void importsWithNotes() {
        QTemporaryDir dir;
        const QByteArray input = "start water\ngeometry\n O 0 0 0\n H 0.76 0 0.5\n H -0.76 0 0.5\nend\n"
                                 "basis\n * library sto-3g\nend\nset geometry:actlist 1\ntask scf energy\n";
        const auto notes = importNwchemInput(QString::fromUtf8(input)).notes;
        QVERIFY(!notes.isEmpty());
        // Both suffixes of NWChem inputs carry the notes of what was not imported; other files none.
        for (const auto *name : {"water.nw", "water.nwinp"}) {
            writeFile(dir.filePath(name), input);
            const auto imported = importStructureWithNotes(dir.filePath(name));
            QCOMPARE(imported.notes, notes);
            QCOMPARE(imported.document.atomCount(), 3);
            QCOMPARE(importStructure(dir.filePath(name)).atomCount(), 3);
        }
        writeFile(dir.filePath("water.xyz"), "3\nwater\nO 0 0 0\nH 0.76 0 0.5\nH -0.76 0 0.5\n");
        const auto xyz = importStructureWithNotes(dir.filePath("water.xyz"));
        QVERIFY(xyz.notes.isEmpty());
        QCOMPARE(xyz.document.atomCount(), 3);
    }
    void templateLibrary() {
        QCOMPARE(templates().size(), 118);
        for (const auto &t : templates()) {
            Document d;
            instantiate(d, t);
            QVERIFY2(d.validate().isEmpty(), qPrintable(t.id + d.validate().join(';')));
            QCOMPARE(Document::fromProject(d.project()).atomCount(), d.atomCount());
        }
    }
    // The practice data of the recipes (docs/recipes): what the pages say they are, and inputs that
    // generate.
    void recipeSamples() {
        struct Sample {
            const char *name, *formula;
            int atoms, charge, multiplicity;
            const char *input;
        };
        const Sample samples[]{{"ethanol", "C2H6O", 9, 0, 1, "task dft frequencies"},
                               {"ethanol_nmr", "C2H6O", 9, 0, 1, "spinspin 15"},
                               {"tms_nmr", "C4H12Si", 17, 0, 1, "shielding"},
                               {"benzene_raman", "C6H6", 12, 0, 1, "task dft raman"},
                               {"methyl_epr", "CH3", 4, 0, 2, "hyperfine"},
                               {"ethanol_opt", "C2H6O", 9, 0, 1, "task dft"},
                               {"ethanol_od", "C2H6O", 9, 0, 1, "mass 2.014101778"},
                               {"co_en_complex", "C4H16Cl2CoN4", 27, 1, 1, "library \"def2-svp\""},
                               {"p_nitroaniline", "C6H6N2O2", 16, 0, 1, "task dft frequencies"},
                               {"o_nitroaniline", "C6H6N2O2", 16, 0, 1, "task dft optimize"},
                               {"m_nitroaniline", "C6H6N2O2", 16, 0, 1, "task dft optimize"},
                               {"p_nitroaniline_tddft", "C6H6N2O2", 16, 0, 1, "task tddft energy"},
                               {"caffeine", "C8H10N4O2", 24, 0, 1, "task dft optimize"},
                               {"butane_anti", "C4H10", 14, 0, 1, "geometry"},
                               {"butane_gauche", "C4H10", 14, 0, 1, "geometry"},
                               {"butane_scan", "C4H10", 14, 0, 1, "MolForma scan 13/13"},
                               {"lactic_R", "C3H6O3", 12, 0, 1, "geometry"},
                               {"lactic_S", "C3H6O3", 12, 0, 1, "geometry"},
                               {"butene_E", "C4H8", 12, 0, 1, "task dft frequencies"},
                               {"butene_Z", "C4H8", 12, 0, 1, "task dft frequencies"},
                               {"ace_ahe_nme", "C17H25N6O6", 54, -1, 1, "cosmo"},
                               {"ace_afe_nme", "C20H27N4O6", 57, -1, 1, "cosmo"},
                               {"ace_ae_nme", "C11H18N3O5", 37, -1, 1, "geometry"},
                               {"benzene_water", "C6H8O", 15, 0, 1, "mon m2 13 14 15"},
                               {"phenol", "C6H6O", 13, 0, 1, "task dft frequencies"},
                               {"phenoxyl", "C6H5O", 12, 0, 2, "mult 2"},
                               {"phenolate", "C6H5O", 12, -1, 1, "charge -1"},
                               {"sf6", "F6S", 7, 0, 1, "task dft frequencies"},
                               {"pf5", "F5P", 6, 0, 1, "task dft frequencies"},
                               {"na_h2o4", "H8NaO4", 13, 1, 1, "charge 1"},
                               {"na_h2o4_charges", "H8NaO4", 13, 1, 1, "bq units angstrom"},
                               {"na_h2o5", "H10NaO5", 16, 1, 1, "charge 1"},
                               {"sn2_ts_guess", "CH3ClF", 6, -1, 1, "saddle"},
                               {"sn2_reactant", "CH3ClF", 6, -1, 1, "task dft optimize"},
                               {"tms_benzene", "C9H14Si", 24, 0, 1, "task dft optimize"}};
        for (const auto &s : samples) {
            const auto d = loadProject(QString(RECIPES_DIR) + "/" + s.name + ".molforma.json");
            QVERIFY2(d.formula() == s.formula, s.name);
            QVERIFY2(d.atomCount() == s.atoms, s.name);
            QVERIFY2(d.charge() == s.charge, s.name);
            QVERIFY2(d.multiplicity() == s.multiplicity, s.name);
            QVERIFY2(validateNwchem(d).errors.isEmpty(),
                     qPrintable(QString(s.name) + ": " + validateNwchem(d).errors.join(';')));
            QVERIFY2(nwchemInput(d).contains(s.input), s.name);
            QVERIFY2(!d.data().contains("nwchem_execution"), s.name); // No local run settings or paths.
        }
        QCOMPARE(loadProject(RECIPES_DIR "/lactic_R.molforma.json").atomAt(0).stereo, QString("R"));
        QCOMPARE(loadProject(RECIPES_DIR "/lactic_S.molforma.json").atomAt(0).stereo, QString("S"));
        // The part of recipe 16 replaces a hydrogen of benzene; the 2D file of recipe 4 has no hydrogens.
        QFile file(RECIPES_DIR "/trimethylsilyl.molforma-part.json");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto part = Template::fromJson(QJsonDocument::fromJson(file.readAll()).object());
        QCOMPARE(part.category, TemplateCategory::Substituent);
        Document benzene;
        placeTemplate(benzene, findTemplate("skeleton:benzene"), Vec::Zero());
        AtomId hydrogen;
        for (const auto &a : benzene.atoms())
            if (a.element == "H")
                hydrogen = a.id;
        attachPart(benzene, hydrogen, part);
        QCOMPARE(benzene.formula(), QString("C9H14Si"));
        QCOMPARE(importStructure(RECIPES_DIR "/caffeine_2d.sdf").formula(), QString("C8N4O2"));
    }
    void projectRoundTrip() {
        for (auto name : {"benzoic_acid", "co_en", "ala_gly_ser", "water_dimer_counterpoise"}) {
            const auto fixturePath = QString(FIXTURE_DIR) + "/" + name + ".molforma.json";
            const auto fixtureJson = parseJson(readFile(fixturePath));
            QCOMPARE(fixtureJson["version"].toInt(), 1); // Fixtures on disk stay v1 for migration testing.
            auto d = loadProject(fixturePath);
            QTemporaryDir temp;
            QString file = temp.filePath("test.molforma.json");
            saveProject(d, file);
            const auto saved = parseJson(readFile(file));
            QCOMPARE(saved["format"].toString(), QString("molforma-project"));
            QCOMPARE(saved["version"].toInt(), 2);
            QCOMPARE(saved.keys(), QStringList({"coordinate_units", "document", "format", "version"}));
            QCOMPARE(saved["document"].toObject()["charge"].toInt(), QString(name) == "co_en" ? 3 : 0);
            QCOMPARE(saved["document"].toObject()["multiplicity"].toInt(), 1);
            // All atom external IDs from the v1 fixture are preserved on migration to v2.
            Ids fixtureAtomIds;
            for (const auto &v : fixtureJson["document"].toObject()["atoms"].toArray())
                fixtureAtomIds << v.toObject()["id"].toString();
            QCOMPARE(d.externalIds(d.atomIds()), fixtureAtomIds);
            // The v2 document writes back identically on round trip.
            auto copy = loadProject(file);
            QCOMPARE(copy, d);
            QCOMPARE(copy.project(), saved);
            QCOMPARE(copy.externalIds(copy.atomIds()), d.externalIds(d.atomIds()));
            QCOMPARE(copy.bonds().size(), d.bonds().size());
            QCOMPARE(copy.toJson()["residues"], d.toJson()["residues"]);
            QCOMPARE(copy.toJson()["centers"], d.toJson()["centers"]);
            QCOMPARE(copy.charge(), d.charge());
            QCOMPARE(copy.multiplicity(), d.multiplicity());
            for (int i = 0; i < d.atomCount(); ++i)
                QVERIFY((copy.atomAt(i).position - d.atomAt(i).position).norm() < 1e-12);
        }
    }
    void residueValidationAtEveryBoundary_data() {
        QTest::addColumn<QString>("problem");
        for (const auto *problem : {"empty-id", "duplicate-id", "unknown-residue", "wrong-chain",
                                    "duplicate-membership", "missing-membership"})
            QTest::newRow(problem) << QString(problem);
    }
    void residueValidationAtEveryBoundary() {
        QFETCH(QString, problem);
        auto d = loadProject(QString(FIXTURE_DIR) + "/ala_gly_ser.molforma.json");
        d.setEnvelopeEntry("future_field", QJsonObject{{"preserved", true}});
        QVERIFY(d.validate().isEmpty()); // Populate the memo before changing only residue/chain data.
        // 1. JSON boundary rejects every malformed residue/chain case.
        auto invalidProject = d.project();
        auto docObj = invalidProject["document"].toObject();
        auto resArr = docObj["residues"].toArray();
        auto chainsObj = docObj["chains"].toObject();
        const auto chainKey = chainsObj.keys().first();
        auto seqArr = chainsObj[chainKey].toArray();
        if (problem == "empty-id") {
            auto r0 = resArr[0].toObject();
            r0["id"] = "";
            resArr[0] = r0;
        } else if (problem == "duplicate-id") {
            auto r1 = resArr[1].toObject();
            r1["id"] = resArr[0].toObject()["id"];
            resArr[1] = r1;
        } else if (problem == "unknown-residue") {
            seqArr.append("missing");
            chainsObj[chainKey] = seqArr;
        } else if (problem == "wrong-chain") {
            chainsObj["other"] = chainsObj.take(chainKey);
        } else if (problem == "duplicate-membership") {
            seqArr.append(seqArr[0]);
            chainsObj[chainKey] = seqArr;
        } else {
            seqArr.removeFirst();
            chainsObj[chainKey] = seqArr;
        }
        docObj["residues"] = resArr;
        docObj["chains"] = chainsObj;
        invalidProject["document"] = docObj;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromJson(docObj));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromProject(invalidProject));

        // 2. In-memory Document validation, saveProject, and EditorSession transactions.
        QTemporaryDir tmp;
        const auto path = tmp.filePath("project.molforma.json");
        saveProject(d, path);
        const auto saved = readFile(path);
        EditorSession session;
        session.reset(d);
        const auto revision = session.revision();
        if (problem != "empty-id" && problem != "duplicate-id") {
            auto invalid = d;
            const ChainId firstChain = invalid.chains().first().id;
            if (problem == "unknown-residue") {
                invalid.appendResidueInChain(firstChain, ResidueId{999999});
            } else if (problem == "wrong-chain") {
                const ChainId other = invalid.createChain();
                invalid.setChainResidues(other, invalid.chains().first().residues);
                invalid.setChainResidues(firstChain, {});
            } else if (problem == "duplicate-membership") {
                invalid.appendResidueInChain(firstChain, invalid.chains().first().residues.first());
            } else {
                auto seq = invalid.chains().first().residues;
                seq.removeFirst();
                invalid.setChainResidues(firstChain, seq);
            }
            QVERIFY(!invalid.validate().isEmpty());
            QVERIFY(d.validate().isEmpty()); // The invalid result must not poison the valid memo entry.
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, saveProject(invalid, path));
            QCOMPARE(readFile(path), saved);
            QCOMPARE(loadProject(path).project(), d.project());
            for (const bool preview : {false, true})
                QVERIFY_THROWS_EXCEPTION(
                    std::runtime_error,
                    session.edit("invalid residue", [&](Document &next) { next = invalid; }, preview));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, session.propose("invalid residue", invalid));
            QCOMPARE(session.revision(), revision);
            QCOMPARE(session.document().project(), d.project());
            QVERIFY(!session.candidate());
            QCOMPARE(session.history().count(), 0);
        }
        // A coherent chain rename remains an ordinary undoable edit and candidate.
        QVERIFY(session.edit(
            "rename chain",
            [](Document &next) {
                next.renameExternalIds({{next.externalId(next.chains().first().id), "renamed"}});
            },
            true));
        QVERIFY(session.confirm());
        QVERIFY(session.document().validate().isEmpty());
        QCOMPARE(session.document().envelope(), d.envelope());
        QCOMPARE(session.document().externalId(session.document().chains().first().id), QString("renamed"));
        session.navigate("undo");
        QCOMPARE(session.document().project(), d.project());
    }
    void hostileFilesStayBounded() {
        QTemporaryDir tmp;
        // Open Babel reads only the common formats: other readers are not given files from others.
        writeFile(tmp.filePath("one.bgf"),
                  "HETATM    1 C1   RES     1   0.000   0.000   0.000\nORDER 2 1 2 1\n");
        try {
            importStructure(tmp.filePath("one.bgf"));
            QFAIL("A BGF file was read.");
        } catch (const std::exception &e) {
            QVERIFY(QString::fromUtf8(e.what()).contains("対応していない形式です"));
        }
        // File input follows the same residue and chain rules as edits and saves.
        auto project = parseJson(readFile(QString(FIXTURE_DIR) + "/ala_gly_ser.molforma.json"));
        auto doc = project["document"].toObject();
        auto residues = doc["residues"].toArray();
        auto first = residues[0].toObject();
        first["chain"] = "Y";
        residues[0] = first;
        doc["residues"] = residues;
        project["document"] = doc;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromProject(project));
        auto twice = parseJson(readFile(QString(FIXTURE_DIR) + "/ala_gly_ser.molforma.json"));
        doc = twice["document"].toObject();
        auto chains = doc["chains"].toObject();
        const auto key = chains.keys().first();
        auto sequence = chains[key].toArray();
        sequence.append(sequence[0]);
        chains[key] = sequence;
        doc["chains"] = chains;
        twice["document"] = doc;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromProject(twice));
        // Atoms packed far closer than in any molecule: bonds per atom are bounded and the bond orders
        // are left alone, instead of a ring search that does not finish.
        QString xyz = "64\ndense\n";
        for (int i = 0; i < 64; ++i)
            xyz += QString("C %1 %2 %3\n").arg(.3 * (i % 4)).arg(.3 * (i / 4 % 4)).arg(.3 * (i / 16));
        QElapsedTimer timer;
        timer.start();
        const auto dense = xyzStructure(xyz);
        QVERIFY(timer.elapsed() < 5000);
        QVERIFY(dense.bonds().size() <= 64 * 16 / 2);
        // Coordinates stay within 10^6 Å.
        auto far = Document::fromXyz("2\nfar\nH 0 0 0\nH 0 0 1e7\n");
        QVERIFY(!far.validate().isEmpty());
        QVERIFY(Document::fromXyz("2\nnear\nH 0 0 0\nH 0 0 .74\n").validate().isEmpty());
    }
    void samplesWriteBack() {
        // The practice files of the recipes migrate from v1 to v2 and then round-trip identically.
        for (const auto &file : QDir(RECIPES_DIR).entryInfoList({"*.molforma.json"})) {
            const auto loaded = loadProject(file.filePath());
            const auto saved = loaded.project();
            QCOMPARE(saved["version"].toInt(), 2);
            const auto reread = Document::fromProject(saved);
            QVERIFY2(reread == loaded, qPrintable(file.fileName()));
            QVERIFY2(reread.project() == saved, qPrintable(file.fileName()));
        }
    }
    void structureReferences() {
        // Fields MolForma does not know survive in residues, parts, centers, sites and point charges.
        auto project = parseJson(readFile(QString(FIXTURE_DIR) + "/co_en.molforma.json"));
        auto doc = project["document"].toObject();
        const auto mark = [](QJsonArray rows, const char *key) {
            auto row = rows[0].toObject();
            row["future_field"] = key;
            if (QString(key) == "centers") {
                auto sites = row["sites"].toArray();
                auto site = sites[0].toObject();
                site["future_field"] = "site";
                sites[0] = site;
                row["sites"] = sites;
            }
            rows[0] = row;
            return rows;
        };
        doc["parts"] = mark(doc["parts"].toArray(), "parts");
        doc["centers"] = mark(doc["centers"].toArray(), "centers");
        doc["point_charges"] = QJsonArray{QJsonObject{{"id", "q1"},
                                                      {"position", QJsonArray{0, 0, 9}},
                                                      {"charge", 1.0},
                                                      {"source", "manual"},
                                                      {"source_unit", "angstrom"},
                                                      {"future_field", "point_charges"}}};
        project["document"] = doc;
        auto d = Document::fromProject(project);
        QCOMPARE(d.parts()[0].extra["future_field"].toString(), QString("parts"));
        QCOMPARE(d.centers()[0].extra["future_field"].toString(), QString("centers"));
        QCOMPARE(d.centers()[0].sites[0].extra["future_field"].toString(), QString("site"));
        QCOMPARE(d.pointCharges()[0].extra["future_field"].toString(), QString("point_charges"));
        QCOMPARE(Document::fromProject(d.project()), d);
        QCOMPARE(Document::fromProject(d.project()).project(), d.project());

        // Renaming external IDs reaches every reference: bonds, parts and their center, sites, settings.
        const AtomId cobalt = d.centers()[0].atom;
        const AtomId donor = d.centers()[0].sites[0].primaryDonor();
        const PartId part = d.parts()[0].id;
        const QString cobaltExt = d.externalId(cobalt), donorExt = d.externalId(donor),
                      partExt = d.externalId(part);
        auto settings = d.data()["nwchem"].toObject();
        settings["constraints"] = QJsonArray{
            QJsonObject{{"type", "bond"}, {"atoms", QJsonArray{cobaltExt, donorExt}}, {"value", 2.0}}};
        settings["scan_atoms"] = QJsonArray{donorExt, cobaltExt};
        settings["future_reference"] = QJsonObject{{"atom", cobaltExt}, {"value", 42}};
        d.setDataEntry("nwchem", settings);
        auto renamed = d;
        renamed.renameExternalIds({{cobaltExt, "co"}, {donorExt, "n1"}, {partExt, "en1"}});
        QVERIFY2(renamed.validate().isEmpty(), qPrintable(renamed.validate().join(';')));
        QCOMPARE(renamed.externalId(renamed.centers()[0].atom), QString("co"));
        QCOMPARE(renamed.externalId(renamed.centers()[0].sites[0].primaryDonor()), QString("n1"));
        QCOMPARE(renamed.externalId(renamed.centers()[0].sites[0].part), QString("en1"));
        QCOMPARE(renamed.externalId(renamed.parts()[0].id), QString("en1"));
        QCOMPARE(renamed.resolveAtom(u"co"), cobalt);
        QCOMPARE(renamed.resolveAtom(u"n1"), donor);
        QCOMPARE(renamed.resolvePart(u"en1"), part);
        QVERIFY(!renamed.resolveAtom(cobaltExt).valid());
        const auto placement = renamed.ligandPlacement(part);
        QVERIFY(placement.has_value());
        QCOMPARE(placement->center, cobalt);
        QVERIFY(renamed.parts()[0].atoms.contains(donor));
        QVERIFY(renamed.bond(cobalt, donor));
        QCOMPARE(renamed.data()["nwchem"].toObject()["scan_atoms"].toArray(), (QJsonArray{"n1", "co"}));
        QCOMPARE(
            renamed.data()["nwchem"].toObject()["constraints"].toArray()[0].toObject()["atoms"].toArray(),
            (QJsonArray{"co", "n1"}));
        QCOMPARE(renamed.data()["nwchem"].toObject()["future_reference"], settings["future_reference"]);
        // Removing the center leaves its ligands unplaced and drops the coordinates that used it.
        auto removed = d;
        removed.removeAtoms({cobalt});
        QVERIFY(removed.centers().isEmpty());
        for (const auto &p : removed.parts())
            QVERIFY(!removed.ligandPlacement(p.id).has_value());
        QVERIFY(removed.data()["nwchem"].toObject()["constraints"].toArray().isEmpty());
        QVERIFY(removed.data()["nwchem"].toObject()["scan_atoms"].toArray().isEmpty());
        QCOMPARE(removed.data()["nwchem"].toObject()["future_reference"], settings["future_reference"]);
    }
    void atomReferenceSettings() {
        // The settings whose specification says that they hold atom IDs are those the project adapter
        // follows: one that only the specification named would keep the IDs of removed and renamed atoms.
        QStringList marked;
        for (const auto &spec : nwchemSettingSpecs())
            if (spec.atomReferences) {
                marked << spec.key;
                QVERIFY2(!spec.preset, qPrintable(spec.key)); // They belong to a project, not to a method.
            }
        auto adapted = project::nwchemAtomReferenceKeys();
        QCOMPARE(adapted.size(), QSet<QString>(adapted.begin(), adapted.end()).size());
        marked.sort();
        adapted.sort();
        QCOMPARE(marked, adapted);
        QCOMPARE(adapted,
                 (QStringList{"constraints", "fragment_guess", "neb_end", "scan2_atoms", "scan_atoms"}));
        // Each of them follows a renaming and a removal.
        auto d = Document::fromXyz("3\n\nO 0 0 0\nH .76 0 .6\nH -.76 0 .6\n");
        const QStringList ids = d.externalIds(d.atomIds());
        auto settings = d.data()["nwchem"].toObject();
        settings["constraints"] =
            QJsonArray{QJsonObject{{"type", "bond"}, {"atoms", QJsonArray{ids[0], ids[1]}}, {"value", 1.}}};
        settings["scan_atoms"] = QJsonArray{ids[0], ids[1]};
        settings["scan2_atoms"] = QJsonArray{ids[1], ids[0], ids[2]};
        settings["fragment_guess"] =
            QJsonArray{QJsonObject{{"atoms", QJsonArray{ids[0], ids[1]}}, {"charge", 0}, {"multiplicity", 1}},
                       QJsonObject{{"atoms", QJsonArray{ids[2]}}, {"charge", 0}, {"multiplicity", 2}}};
        settings["neb_end"] = QJsonObject{
            {ids[0], QJsonArray{0, 0, 0}}, {ids[1], QJsonArray{1, 0, 0}}, {ids[2], QJsonArray{0, 1, 0}}};
        d.setDataEntry("nwchem", settings);
        const auto text = [](const Document &document, const QString &key) {
            return QString::fromUtf8(
                QJsonDocument(QJsonObject{{key, document.data()["nwchem"].toObject()[key]}}).toJson());
        };
        const auto names = [](const QString &id) { return '"' + id + '"'; };
        auto renamed = d;
        renamed.renameExternalIds({{ids[0], "oxygen"}});
        auto removed = d;
        removed.removeAtoms({d.atomAt(0).id});
        for (const auto &key : std::as_const(adapted)) {
            QVERIFY2(text(d, key).contains(names(ids[0])), qPrintable(key));
            QVERIFY2(!text(renamed, key).contains(names(ids[0])) && text(renamed, key).contains("\"oxygen\""),
                     qPrintable(key + text(renamed, key)));
            QVERIFY2(!text(removed, key).contains(names(ids[0])), qPrintable(key + text(removed, key)));
        }
        // A coordinate without one of its atoms goes; a fragment and the end of a path lose the atom.
        const auto left = removed.data()["nwchem"].toObject();
        QVERIFY(left["constraints"].toArray().isEmpty() && left["scan_atoms"].toArray().isEmpty() &&
                left["scan2_atoms"].toArray().isEmpty());
        QCOMPARE(left["fragment_guess"].toArray().size(), 2);
        QCOMPARE(left["fragment_guess"][0].toObject()["atoms"].toArray(), QJsonArray{ids[1]});
        QStringList kept{ids[1], ids[2]};
        kept.sort(); // As the keys of an object are; the IDs are random.
        QCOMPARE(left["neb_end"].toObject().keys(), kept);
    }
    void mutationKeepsReferences() {
        // A mutated residue keeps its place and the IDs of the atoms it keeps by name, and with them the
        // constraints and the scan coordinate on its backbone.
        Document d;
        buildPeptide(d, parseSequence("AGA"), "charged", "charged");
        const auto gly = d.residues()[1];
        const QString glyN = d.externalId(gly.atoms["N"]), glyCa = d.externalId(gly.atoms["CA"]),
                      glyC = d.externalId(gly.atoms["C"]);
        auto settings = d.data()["nwchem"].toObject();
        settings["constraints"] =
            QJsonArray{QJsonObject{{"type", "bond"}, {"atoms", QJsonArray{glyN, glyCa}}, {"value", 1.46}}};
        settings["scan_atoms"] = QJsonArray{glyC, glyCa};
        d.setDataEntry("nwchem", settings);
        mutateResidue(d, gly.id, "SER", "default", "L");
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
        QCOMPARE(d.residues()[1].id, gly.id);
        QCOMPARE(d.residues()[1].code, QString("SER"));
        for (const auto *name : {"N", "CA", "C", "O"})
            QCOMPARE(d.residues()[1].atoms[name], gly.atoms[name]);
        QCOMPARE(d.data()["nwchem"].toObject()["constraints"].toArray().size(), 1);
        QCOMPARE(d.data()["nwchem"].toObject()["scan_atoms"].toArray(), (QJsonArray{glyC, glyCa}));
        // The template parts of the old residue no longer hold its atoms.
        int holders = 0;
        for (const auto &p : d.parts())
            holders += p.atoms.contains(gly.atoms["CA"]);
        QCOMPARE(holders, 1);
    }
    void centerOfMassMovesFrame() {
        // Centering the whole structure moves the point charges with it, as orienting does.
        Document d;
        placeTemplate(d, findTemplate("skeleton:water"), Vec(3, 0, 0));
        addPointCharge(d, Vec(3, 0, 5), -0.5);
        const Vec offset = d.pointCharges()[0].position - centroid(d, d.atomIds());
        centerMass(d, d.atomIds(), false);
        QVERIFY((centroid(d, d.atomIds()) + offset - d.pointCharges()[0].position).norm() < 1e-9);
        const Vec before = d.pointCharges()[0].position;
        centerMass(d, {d.atomAt(0).id}, false);
        QVERIFY((d.pointCharges()[0].position - before).norm() < 1e-12);
    }
    void xyzValidation() {
        auto d = Document::fromXyz("3\nwater\nO 0 0 0\nD .96 0 0\nH -.24 .93 0\n");
        QCOMPARE(d.bonds().size(), 2);
        QCOMPARE(d.atomAt(1).isotope, 2);
        QCOMPARE(Document::fromXyz(d.xyz()).atomAt(1).isotope, 2);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromXyz("1\ninvalid\nC nan 0 0\n"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromXyz("2\nshort\nC 0 0 0\n"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Document::fromXyz("1\nunknown\nXx 0 0 0\n"));
        // Errors name the line, so a broken file can be fixed.
        try {
            Document::fromXyz("2\nbroken\nO 0 0 0\nH 1 x 0\n");
            QFAIL("accepted a broken coordinate");
        } catch (const std::exception &e) {
            QVERIFY(QString::fromUtf8(e.what()).contains("4行目"));
        }
    }
    void bondKindChangesInPlace() {
        // Setting the kind a bond already has changes nothing (no reordering, no history entry).
        auto d = Document::fromXyz("3\nwater\nO 0 0 0\nH .96 0 0\nH -.24 .93 0\n");
        const auto before = d.toJson();
        d.setBond(d.bonds()[0].a, d.bonds()[0].b, d.bonds()[0].kind);
        QCOMPARE(d.toJson(), before);
        const auto a = d.bonds()[0].a, b = d.bonds()[0].b;
        d.setBond(b, a, BondKind::Double);
        QCOMPARE(d.bonds()[0].kind, BondKind::Double);
        QCOMPARE(d.bonds()[0].a, a);
        d.removeBond(a, b);
        QCOMPARE(d.bonds().size(), 1);
    }
    void bondEditingValidatesTransaction() {
        Document d;
        placeTemplate(d, findTemplate("skeleton:ethane"), Vec::Zero());
        AtomIds carbons;
        for (int i = 0; i < d.atomCount(); ++i)
            if (d.atomAt(i).element == "C")
                carbons << d.atomAt(i).id;
            else
                d.updateAtomAt(i, [](Atom &a) { a.fixed = true; });
        EditorSession session;
        session.reset(d);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, session.edit("double", [&](Document &next) {
            changeBond(next, carbons[0], carbons[1], "double", true);
        }));
        QCOMPARE(session.document().project(), d.project());
        QCOMPARE(session.history().count(), 0);
        QVERIFY(session.edit("double",
                             [&](Document &next) { changeBond(next, carbons[0], carbons[1], "double"); }));
        QVERIFY(!session.edit("same",
                              [&](Document &next) { changeBond(next, carbons[0], carbons[1], "double"); }));
    }
    void xyzBondOrders() {
        // XYZ has no bond orders; perceived orders keep neutral organic templates saturated as drawn.
        int checked = 0;
        for (const auto &t : templates()) {
            // An eta ligand has the bond lengths of a bound one (butadiene's are nearly equal).
            if (!t.hapto.isEmpty())
                continue;
            Document d;
            instantiate(d, t);
            const bool plain = std::all_of(d.atoms().begin(), d.atoms().end(), [](const Atom &a) {
                return !a.charge && !a.radical && element(a.element).number <= 36 &&
                       !QStringList{"Li", "Be", "Na", "Mg", "Al", "K", "Ca"}.contains(a.element) &&
                       (element(a.element).number < 21 || element(a.element).number > 30);
            });
            if (!plain || d.atomCount() < 2)
                continue;
            auto copy = xyzStructure(d.xyz());
            completeHydrogens(copy);
            QVERIFY2(copy.formula() == d.formula(), qPrintable(t.id + " " + copy.formula()));
            ++checked;
        }
        QVERIFY(checked > 40);
        auto benzene = xyzStructure([] {
            Document d;
            instantiate(d, findTemplate("skeleton:benzene"));
            return d.xyz();
        }());
        QVERIFY(std::none_of(benzene.bonds().begin(), benzene.bonds().end(), [&](const Bond &b) {
            return b.kind == BondKind::Single && benzene.atom(b.a).element == "C" &&
                   benzene.atom(b.b).element == "C";
        }));
        // The same bonds for atoms that are there already (a crystal, an NWChem input), without writing
        // them as XYZ: the atoms stay as they are, with what the text would not carry.
        Document ethene;
        for (const auto &[symbol, position] : {std::pair{"C", Vec(0, 0, .6695)},
                                               {"C", Vec(0, 0, -.6695)},
                                               {"H", Vec(0, .9289, 1.2321)},
                                               {"H", Vec(0, -.9289, 1.2321)},
                                               {"H", Vec(0, .9289, -1.2321)},
                                               {"H", Vec(0, -.9289, -1.2321)}}) {
            Atom a;
            a.element = symbol;
            a.position = position;
            ethene.addAtom(a);
        }
        ethene.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        ethene.updateAtomAt(2, [](Atom &a) { a.name = "H1"; });
        ethene.setBond(ethene.atomAt(2).id, ethene.atomAt(3).id, BondKind::Single);
        const auto ids = ethene.atomIds();
        perceiveBonds(ethene);
        QCOMPARE(ethene.atomIds(), ids);
        QVERIFY(ethene.atomAt(0).fixed);
        QCOMPARE(ethene.atomAt(2).name, QString("H1"));
        QCOMPARE(ethene.bonds().size(), 5);
        QCOMPARE(ethene.bond(ids[0], ids[1])->kind, BondKind::Double);
        QVERIFY(!ethene.bond(ids[2], ids[3]));
        const auto text = xyzStructure(ethene.xyz());
        for (int i = 0; i < text.bonds().size(); ++i)
            QCOMPARE(text.bonds()[i].kind, ethene.bonds()[i].kind);
        // Bonds to a metal stay single, whatever the distances suggest.
        auto carbonyl = Document::fromXyz("3\nNiCO\nNi 0 0 0\nC 0 0 1.82\nO 0 0 2.95\n");
        perceiveBonds(carbonyl);
        QCOMPARE(carbonyl.bonds().size(), 2);
        QCOMPARE(carbonyl.bond(carbonyl.atomAt(0).id, carbonyl.atomAt(1).id)->kind, BondKind::Single);
        // The distance that makes a bond is one rule (bondDistance), with the covalent radii.
        const double c = element("C").radius, h = element("H").radius;
        QVERIFY(bondDistance(1.09, c, h) && bondDistance(1.30, c, h) && !bondDistance(1.31, c, h));
        QVERIFY(!bondDistance(.2, c, c) && bondDistance(1.85, c, c) && !bondDistance(1.86, c, c));
        QCOMPARE(Document::fromXyz("2\nCH\nC 0 0 0\nH 0 0 1.30\n").bonds().size(), 1);
        QCOMPARE(Document::fromXyz("2\nCH\nC 0 0 0\nH 0 0 1.31\n").bonds().size(), 0);
    }
    void hydrogenBondsAndBackbone() {
        // Hydrogen bonds by geometry, as the 3D view marks them: O–H···O of a water dimer, from the
        // hydrogen to the acceptor.
        const QString dimer = "6\ndimer\nO 0 0 0\nH 0.96 0 0\nH -0.24 0.93 0\nO %1 %2 0\nH 3.2 0.9 0\n"
                              "H 3.2 -0.9 0\n";
        auto d = Document::fromXyz(dimer.arg("2.90", "0"));
        auto found = hydrogenBonds(d);
        QCOMPARE(found.size(), 1);
        QCOMPARE(found[0], std::make_pair(d.atomAt(1).id, d.atomAt(3).id));
        // Not farther than 2.6 Å, not at less than 120°, and not to a ghost.
        d.setAtomPositionAt(3, Vec(3.60, 0, 0));
        QVERIFY(hydrogenBonds(d).isEmpty());
        d.setAtomPositionAt(3, Vec(.96, 1.9, 0));
        QVERIFY(hydrogenBonds(d).isEmpty());
        d.setAtomPositionAt(3, Vec(2.90, 0, 0));
        d.updateAtomAt(3, [](Atom &a) { a.ghost = true; });
        QVERIFY(hydrogenBonds(d).isEmpty());
        // A hydrogen on carbon gives none, nor one bonded twice.
        auto methane = Document::fromXyz("3\nC-H and O\nC 0 0 0\nH 1.09 0 0\nO 3.0 0 0\n");
        QVERIFY(hydrogenBonds(methane).isEmpty());
        d = Document::fromXyz(dimer.arg("2.90", "0"));
        d.setBond(d.atomAt(1).id, d.atomAt(2).id, BondKind::Single);
        QVERIFY(hydrogenBonds(d).isEmpty());
        // The line of the backbone style: through the Cα of the residues that follow each other.
        Document peptide;
        buildPeptide(peptide, {"GLY", "ALA", "GLY"}, "charged", "charged");
        auto trace = backboneTrace(peptide);
        QCOMPARE(trace.segments.size(), 2);
        QCOMPARE(trace.nodes.size(), peptide.atomCount());
        QCOMPARE(trace.nodes.count(true), 3);
        for (const auto &r : std::as_const(peptide.residues())) {
            QVERIFY(trace.nodes[peptide.indexOf(r.atoms["CA"])]);
            QVERIFY(!trace.covered.contains(r.atoms["CA"]) && trace.covered.contains(r.atoms["N"]));
        }
        for (const AtomId id : std::as_const(peptide.residues()[2].atoms))
            peptide.setAtomPosition(id, peptide.atom(id).position + Vec(10, 0, 0));
        trace = backboneTrace(peptide); // A gap stays open, and a residue on its own is not on the line.
        QCOMPARE(trace.segments.size(), 1);
        QCOMPARE(trace.nodes.count(true), 2);
        QVERIFY(backboneTrace(methane).segments.isEmpty());
    }
    void fragmentsAndSkeletonParts() {
        // A second molecule lands 3 Å beyond the first along +X; the first does not move.
        Document d;
        placeTemplate(d, findTemplate("skeleton:water"), Vec::Zero());
        d.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        const auto first = d.atomAt(0).position;
        Document other;
        placeTemplate(other, findTemplate("skeleton:water"), Vec(10, 10, 10));
        const auto added = insertFragment(d, other);
        QCOMPARE(added.size(), 3);
        QCOMPARE(d.atomCount(), 6);
        QCOMPARE(d.bonds().size(), 4);
        QCOMPARE(d.atomAt(0).position, first);
        double right = -1e9, left = 1e9;
        for (int i = 0; i < 3; ++i) {
            right = std::max(right, d.atomAt(i).position.x());
            left = std::min(left, d.atomAt(i + 3).position.x());
        }
        QVERIFY(std::abs(left - right - 3) < 1e-12);
        QVERIFY(d.validate().isEmpty());
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, insertFragment(d, other)); // Same IDs again.
        // A total charge that matched the formal charges follows the added ion.
        auto chloride = Document::fromXyz("1\nchloride\nCl 0 0 0\n");
        chloride.updateAtomAt(0, [](Atom &a) { a.charge = -1; });
        insertFragment(d, chloride);
        QCOMPARE(d.charge(), -1);
        // Skeleton parts are whole molecules without connection points, placed by clicking.
        Document water;
        placeTemplate(water, findTemplate("skeleton:water"), Vec::Zero());
        const auto part = makePart(water, water.atomIds(), "my water", "skeleton");
        QVERIFY(part.connections.isEmpty());
        QCOMPARE(part.category, TemplateCategory::Skeleton);
        validateTemplate(part);
        QCOMPARE(Template::fromJson(part.toJson()), part);
        Document placed;
        placeTemplate(placed, part, Vec(1, 2, 3));
        QCOMPARE(placed.formula(), QString("H2O"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, makePart(water, {water.atomAt(0).id, water.atomAt(1).id},
                                                              "piece", "skeleton"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, makePart(water, water.atomIds(), "bad", "fragment"));
    }
    void symmetryNumber() {
        // Rotational symmetry numbers for thermochemistry hints (NWChem runs with noautosym).
        for (const auto &[id, sigma] : {std::pair{"skeleton:water", 2},
                                        {"skeleton:ammonia", 3},
                                        {"skeleton:methane", 12},
                                        {"skeleton:carbon_dioxide", 2},
                                        {"skeleton:ethane", 6},
                                        {"skeleton:benzene", 12},
                                        {"skeleton:cyclohexane", 6},
                                        {"skeleton:imidazole", 1},
                                        {"ligand:carbonyl", 1},
                                        {"ligand:en", 2}}) {
            Document d;
            instantiate(d, findTemplate(id));
            QVERIFY2(rotationalSymmetryNumber(d) == sigma,
                     qPrintable(QString("%1: %2").arg(id).arg(rotationalSymmetryNumber(d))));
        }
        // Isotopes count as other kinds, as in the point group the symmetry tool shows.
        Document hdo;
        instantiate(hdo, findTemplate("skeleton:water"));
        int hydrogens = 0;
        for (int i = 0; i < hdo.atomCount(); ++i)
            if (hdo.atomAt(i).element == "H" && !hydrogens++)
                hdo.updateAtomAt(i, [](Atom &a) { a.isotope = 2; });
        QCOMPARE(pointGroup(hdo).name, QString("Cs"));
        QCOMPARE(rotationalSymmetryNumber(hdo), 1);
        for (int i = 0; i < hdo.atomCount(); ++i)
            if (hdo.atomAt(i).element == "H")
                hdo.updateAtomAt(i, [](Atom &a) { a.isotope = 2; });
        QCOMPARE(rotationalSymmetryNumber(hdo), 2);
        // Ghosts are not part of the molecule.
        auto ghosted = hdo;
        Atom ghost;
        ghost.element = "He";
        ghost.ghost = true;
        ghost.position = Vec(0.3, 0.2, 2);
        ghosted.addAtom(ghost);
        QCOMPARE(rotationalSymmetryNumber(ghosted), 2);
        Document single;
        single.addAtom(Atom{});
        QCOMPARE(rotationalSymmetryNumber(single), 0);
    }
    void pointGroups() {
        for (const auto &[id, expected] : {std::pair{"skeleton:water", "C2v"},
                                           {"skeleton:ammonia", "C3v"},
                                           {"skeleton:methane", "Td"},
                                           {"skeleton:carbon_dioxide", "D∞h"},
                                           {"skeleton:acetylene", "D∞h"},
                                           {"skeleton:ethylene", "D2h"},
                                           {"skeleton:benzene", "D6h"},
                                           {"skeleton:naphthalene", "D2h"},
                                           {"skeleton:pyridine", "C2v"},
                                           {"skeleton:imidazole", "Cs"}}) {
            Document d;
            instantiate(d, findTemplate(id));
            const auto group = pointGroup(d);
            QVERIFY2(group.name == expected, qPrintable(QString("%1: %2").arg(id, group.name)));
        }
        // Built from exact coordinates: octahedral SF6, icosahedral B12, allene (D2d), HCN (C∞v),
        // a twisted H2O2 (C2), CHFClBr (C1), an inversion-only center (Ci) and S4.
        const auto build = [](const QVector<std::pair<QString, Vec>> &atoms) {
            Document d;
            for (const auto &[symbol, position] : atoms) {
                Atom a;
                a.element = symbol;
                a.position = position;
                d.addAtom(a);
            }
            return d;
        };
        QVector<std::pair<QString, Vec>> sf6{{"S", Vec::Zero()}};
        for (int axis = 0; axis < 3; ++axis)
            for (double sign : {1., -1.})
                sf6.append({"F", Vec::Unit(axis) * 1.56 * sign});
        QCOMPARE(pointGroup(build(sf6)).name, QString("Oh"));
        QVector<std::pair<QString, Vec>> icosahedron;
        const double phi = (1 + std::sqrt(5.)) / 2;
        for (double a : {1., -1.})
            for (double b : {phi, -phi}) {
                icosahedron.append({"B", Vec(0, a, b)});
                icosahedron.append({"B", Vec(a, b, 0)});
                icosahedron.append({"B", Vec(b, 0, a)});
            }
        const auto ih = pointGroup(build(icosahedron));
        QCOMPARE(ih.name, QString("Ih"));
        QCOMPARE(ih.operations.size(), 120);
        QCOMPARE(pointGroup(build({{"C", Vec(0, 0, 0)},
                                   {"C", Vec(0, 0, 1.31)},
                                   {"C", Vec(0, 0, -1.31)},
                                   {"H", Vec(.93, 0, 1.87)},
                                   {"H", Vec(-.93, 0, 1.87)},
                                   {"H", Vec(0, .93, -1.87)},
                                   {"H", Vec(0, -.93, -1.87)}}))
                     .name,
                 QString("D2d"));
        QCOMPARE(
            pointGroup(build({{"H", Vec(0, 0, -1.06)}, {"C", Vec(0, 0, 0)}, {"N", Vec(0, 0, 1.15)}})).name,
            QString("C∞v"));
        QCOMPARE(pointGroup(build({{"O", Vec(.7, 0, 0)},
                                   {"O", Vec(-.7, 0, 0)},
                                   {"H", Vec(.9, .9, .2)},
                                   {"H", Vec(-.9, -.9, .2)}}))
                     .name,
                 QString("C2"));
        QCOMPARE(pointGroup(build({{"C", Vec(0, 0, 0)},
                                   {"H", Vec(0, 0, 1.09)},
                                   {"F", Vec(1.3, 0, -.4)},
                                   {"Cl", Vec(-.8, 1.4, -.5)},
                                   {"Br", Vec(-.9, -1.5, -.6)}}))
                     .name,
                 QString("C1"));
        QCOMPARE(pointGroup(build({{"C", Vec(1, .2, .3)},
                                   {"C", Vec(-1, -.2, -.3)},
                                   {"F", Vec(.4, 1.1, -.7)},
                                   {"F", Vec(-.4, -1.1, .7)},
                                   {"Cl", Vec(.2, -.9, 1.3)},
                                   {"Cl", Vec(-.2, .9, -1.3)}}))
                     .name,
                 QString("Ci"));
        // Symmetrization averages a slightly distorted water onto C2v; fixed atoms must not move.
        Document water;
        instantiate(water, findTemplate("skeleton:water"));
        // Stretch one O–H bond by 0.02 Å.
        water.setAtomPositionAt(1,
                                water.atomAt(1).position +
                                    (water.atomAt(1).position - water.atomAt(0).position).normalized() * .02);
        const auto group = pointGroup(water);
        QCOMPARE(group.name, QString("C2v"));
        QVERIFY(group.deviation > .01);
        auto fixed = water;
        fixed.updateAtomAt(1, [](Atom &a) { a.fixed = true; });
        QVERIFY_THROWS_EXCEPTION(std::exception, symmetrize(fixed, group));
        QVERIFY(symmetrize(water, group) > 0);
        const auto exact = pointGroup(water, 1e-6);
        QCOMPARE(exact.name, QString("C2v"));
        QVERIFY(exact.deviation < 1e-9);
        QVERIFY(pointGroup(water, .001).name == "C2v");
        // The passes of "点群・対称化": onto the group found within the tolerance, until exact.
        Document bent;
        instantiate(bent, findTemplate("skeleton:water"));
        bent.setAtomPositionAt(1, bent.atomAt(1).position +
                                      (bent.atomAt(1).position - bent.atomAt(0).position).normalized() * .02);
        const double moved = symmetrizeToPointGroup(bent, .05);
        QVERIFY(moved > .005 && moved < .05);
        QVERIFY(pointGroup(bent, 1e-6).deviation < 1e-9);
        QCOMPARE(pointGroup(bent, 1e-6).name, QString("C2v"));
        QVERIFY(symmetrizeToPointGroup(bent, .05) < 1e-9); // Exact already.
        QVERIFY_THROWS_EXCEPTION(std::exception, symmetrizeToPointGroup(fixed, .05));
        // No group is determined for more than 200 atoms: nothing moves.
        QString line = "201\nline\n";
        for (int i = 0; i < 201; ++i)
            line += QString("Ne %1 0 0\n").arg(3.01 * i);
        auto many = Document::fromXyz(line);
        const auto unmoved = many;
        QCOMPARE(symmetrizeToPointGroup(many), 0.0);
        QVERIFY(many == unmoved);
    }
    void conformersAndSuperposition() {
        const auto butane = fromSmiles("CCCC");
        const auto conformers = searchConformers(butane, 5);
        QVERIFY(conformers.size() >= 2); // anti and gauche
        for (int i = 1; i < conformers.size(); ++i)
            QVERIFY(conformers[i].energy >= conformers[i - 1].energy);
        const auto &best = conformers.first().document;
        QCOMPARE(best.atomCount(), butane.atomCount());
        const auto carbons = [](const Document &d) {
            AtomIds ids;
            for (const auto &a : d.atoms())
                if (a.element == "C")
                    ids << a.id;
            return ids;
        };
        // The lowest conformer is anti (C–C–C–C near 180°).
        QVERIFY(std::abs(measure(best, carbons(best))) > 150);
        auto fixed = butane;
        fixed.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        QVERIFY_THROWS_EXCEPTION(std::exception, searchConformers(fixed));
        // Superposition removes rigid motion; different conformers keep a residual RMSD.
        auto moved = best;
        transform(moved, moved.atomIds(), Eigen::AngleAxisd(.7, Vec(1, 2, 3).normalized()).toRotationMatrix(),
                  Vec(3, -1, 2));
        const auto fit = superpose(moved, best);
        QVERIFY(fit.raw > 1);
        QVERIFY(fit.rmsd < 1e-9 && fit.maximum < 1e-9);
        QVERIFY(superpose(conformers[1].document, best).heavyRmsd > .25);
        QVERIFY_THROWS_EXCEPTION(std::exception, superpose(best, fromSmiles("CCC")));
    }
    void zMatrixRows() {
        Document d;
        instantiate(d, findTemplate("skeleton:ethane"));
        const auto rows = zMatrix(d);
        QCOMPARE(rows.size(), d.atomCount());
        QCOMPARE(rows[0].bond, -1);
        for (int i = 1; i < rows.size(); ++i) {
            const auto &r = rows[i];
            QVERIFY(r.bond >= 0 && r.bond < i);
            QVERIFY(std::abs(r.distance - measure(d, {d.atomAt(i).id, d.atomAt(r.bond).id})) < 1e-12);
            // Bonded references first: every atom of ethane hangs on a bonded earlier atom.
            QVERIFY(d.bond(d.atomAt(i).id, d.atomAt(r.bond).id));
            if (i >= 2) {
                QVERIFY(r.angle >= 0 && r.angle < i && r.angle != r.bond);
                QVERIFY(std::abs(r.angleValue - measure(d, {d.atomAt(i).id, d.atomAt(r.bond).id,
                                                            d.atomAt(r.angle).id})) < 1e-9);
            }
            if (i >= 3) {
                QVERIFY(r.dihedral >= 0 && r.dihedral < i);
                QVERIFY(std::abs(r.dihedralValue -
                                 measure(d, {d.atomAt(i).id, d.atomAt(r.bond).id, d.atomAt(r.angle).id,
                                             d.atomAt(r.dihedral).id})) < 1e-9);
            }
        }
        const auto text = zMatrixText(d).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(text.size(), d.atomCount());
        QCOMPARE(text[0], d.atomAt(0).element);
        QCOMPARE(text[3].split(' ').size(), 7);
    }
    void hydrogenAndAttachment() {
        Document d;
        auto carbon = addAtom(d, "C", Vec::Zero());
        QCOMPARE(d.formula(), QString("CH4"));
        QCOMPARE(d.atomCount(), 5);
        auto hydrogen = d.neighbors(carbon).first();
        addAtom(d, "O", Vec::Zero(), hydrogen);
        QCOMPARE(d.formula(), QString("CH4O"));
        QCOMPARE(d.atomCount(), 6);
        auto saved = d;
        completeHydrogens(d);
        QCOMPARE(d.atomCount(), saved.atomCount());
    }
    void atomIntoBond() {
        const auto angle = [](const Document &d, AtomId a, AtomId b, AtomId c) {
            const Vec u = d.atom(a).position - d.atom(b).position,
                      v = d.atom(c).position - d.atom(b).position;
            return std::acos(u.dot(v) / u.norm() / v.norm()) * 180 / M_PI;
        };
        // Ethane → dimethyl ether: covalent bond lengths and a bent C–O–C, not O on the C–C midpoint
        // (a straight 180° angle the force field cannot open).
        Document d;
        auto c1 = addAtom(d, "C", Vec::Zero());
        auto c2 = addAtom(d, "C", Vec::Zero(), d.neighbors(c1).first());
        auto o = insertAtom(d, c1, c2, "O");
        QCOMPARE(d.formula(), QString("C2H6O"));
        QVERIFY(!d.bond(c1, c2) && d.bond(c1, o) && d.bond(o, c2));
        QVERIFY(std::abs((d.atom(o).position - d.atom(c1).position).norm() - 1.42) < .05);
        QVERIFY(std::abs((d.atom(o).position - d.atom(c2).position).norm() - 1.42) < .05);
        QVERIFY(std::abs(angle(d, c1, o, c2) - 109.47) < .5);
        QCOMPARE(refine(d).formula(), QString("C2H6O"));
        // A carbon becomes CH2 (propane), and fixed atoms on one side keep that side in place.
        Document fixed;
        auto a = addAtom(fixed, "C", Vec::Zero());
        auto b = addAtom(fixed, "C", Vec::Zero(), fixed.neighbors(a).first());
        for (const AtomId id : fixed.component(a, a, b))
            fixed.updateAtom(id, [](Atom &x) { x.fixed = true; });
        const auto before = fixed;
        auto c = insertAtom(fixed, a, b, "C");
        QCOMPARE(fixed.formula(), QString("C3H8"));
        for (const auto &atom : before.atoms())
            if (atom.fixed)
                QVERIFY((fixed.atom(atom.id).position - atom.position).norm() < 1e-12);
        QVERIFY(std::abs(angle(fixed, a, c, b) - 109.47) < .5);
        // In a ring nothing else moves, and the new atom is off the bond line.
        auto ring = fromSmiles("C1CCCCC1");
        AtomId r1, r2;
        for (const auto &bond : ring.bonds())
            if (ring.atom(bond.a).element == "C" && ring.atom(bond.b).element == "C") {
                r1 = bond.a;
                r2 = bond.b;
                break;
            }
        const auto old = ring;
        auto n = insertAtom(ring, r1, r2, "N");
        QCOMPARE(ring.formula(), QString("C6H13N"));
        for (const auto &atom : old.atoms())
            QVERIFY((ring.atom(atom.id).position - atom.position).norm() < 1e-12);
        QVERIFY(angle(ring, r1, n, r2) < 170);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, insertAtom(ring, r1, r2, "O")); // No bond any more.
    }
    void aromaticHydrogens() {
        // Aromatic rings count by their Kekulé form, so completion keeps every template intact.
        for (const auto &t : templates()) {
            Document d;
            instantiate(d, t);
            const auto formula = d.formula();
            try {
                completeHydrogens(d);
            } catch (const std::exception &e) {
                QFAIL(qPrintable(t.id + ": " + e.what()));
            }
            QVERIFY2(d.formula() == formula, qPrintable(t.id + " " + d.formula()));
            QVERIFY2(!structureReport(d).contains("結合次数合計"),
                     qPrintable(t.id + "\n" + structureReport(d)));
        }
        // A clean structure says so; a finding replaces that line.
        Document water;
        instantiate(water, findTemplate("skeleton:water"));
        QVERIFY(structureReport(water).endsWith("問題は見つかりませんでした。"));
        water.setMultiplicity(2);
        QVERIFY(!structureReport(water).contains("問題は見つかりませんでした"));
        // Complexes: free coordination sites, and a charge that disagrees with the oxidation number.
        Document zinc;
        addCenter(zinc, "Zn", "tetrahedral", Vec::Zero(), 2.1, 2);
        QCOMPARE(zinc.charge(), 2); // The total charge followed the oxidation number.
        zinc.setCharge(0);
        auto report = structureReport(zinc);
        QVERIFY2(report.contains("Zn1: 配位サイト 4 のうち 4 が空いています"), qPrintable(report));
        QVERIFY(report.contains("見込まれる全電荷は 2"));
        QVERIFY(!report.contains("形式電荷の合計と設定電荷が異なります")); // The center line says it.
        zinc.setCharge(2);
        QVERIFY(!structureReport(zinc).contains("見込まれる全電荷"));
        // Without its N–H, pyrrole gets the hydrogen back on nitrogen rather than an sp3 carbon.
        for (const auto &[id, element] : {std::pair{"skeleton:pyrrole", "N"}, {"skeleton:imidazole", "N"}}) {
            Document d;
            instantiate(d, findTemplate(id));
            const auto formula = d.formula();
            AtomIds toRemove;
            for (const auto &a : d.atoms())
                if (a.element == element)
                    for (const AtomId n : d.neighbors(a.id))
                        if (d.atom(n).element == "H")
                            toRemove << n;
            d.removeAtoms(toRemove);
            completeHydrogens(d);
            QCOMPARE(d.formula(), formula);
            int nh = 0;
            for (const auto &a : d.atoms())
                if (a.element == "N")
                    for (const AtomId n : d.neighbors(a.id))
                        nh += d.atom(n).element == "H";
            QCOMPARE(nh, 1);
        }
        // A thiophene carbon that lost its H gets it back; sulfur stays divalent.
        Document thiophene;
        instantiate(thiophene, findTemplate("skeleton:thiophene"));
        for (const auto &a : thiophene.atoms())
            if (a.element == "H") {
                thiophene.removeAtoms({a.id});
                break;
            }
        completeHydrogens(thiophene);
        QCOMPARE(thiophene.formula(), QString("C4H4S"));
        // Residue repair completes hydrogens too; aromatic side chains keep their protonation.
        for (const auto &code : {"HIS", "TRP", "PHE", "TYR"}) {
            Document d;
            buildPeptide(d, {"GLY", code, "GLY"}, "charged", "charged");
            const auto formula = d.formula();
            completeHydrogens(d);
            QCOMPARE(d.formula(), formula);
            for (const auto &r : Document(d).residues())
                repairResidue(d, r.id);
            QCOMPARE(d.formula(), formula);
        }
    }
    void substituent() {
        Document d;
        placeTemplate(d, findTemplate("skeleton:benzene"), Vec::Zero());
        AtomId h;
        for (const auto &a : d.atoms())
            if (a.element == "H") {
                h = a.id;
                break;
            }
        attachPart(d, h, findTemplate("substituent:methyl"));
        QCOMPARE(d.formula(), QString("C7H8"));
        QVERIFY(d.validate().isEmpty());
    }
    void dimensions() {
        auto d = Document::fromXyz("4\nchain\nC 0 1 0\nC 0 0 0\nC 1.5 0 0\nC 1.5 -1 0\n");
        d.clearBonds();
        for (int i = 0; i < 3; ++i)
            d.setBond(d.atomAt(i).id, d.atomAt(i + 1).id, BondKind::Single);
        auto ids = d.atomIds();
        QVERIFY(std::abs(measure(d, ids) - 180) < 1e-10);
        for (double angle : {-170., -60., 0., 60., 179.}) {
            setDimension(d, ids, angle);
            QVERIFY(std::abs(measure(d, ids) - angle) < 1e-8);
        }
        setDimension(d, {ids[0], ids[1], ids[2]}, 110);
        QVERIFY(std::abs(measure(d, {ids[0], ids[1], ids[2]}) - 110) < 1e-8);
        setDimension(d, {ids[1], ids[2]}, 1.8);
        QVERIFY(std::abs(measure(d, {ids[1], ids[2]}) - 1.8) < 1e-10);
        d.updateAtom(ids[3], [](Atom &a) { a.fixed = true; });
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, setDimension(d, ids, 90));
        d.updateAtom(ids[3], [](Atom &a) { a.fixed = false; });
        d.setBond(ids[0], ids[3], BondKind::Single);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, d.bondSide(ids[1], ids[2]));
        // Intermolecular distance, angle and dihedral move the molecule of the later atoms.
        Document dimer;
        placeTemplate(dimer, findTemplate("skeleton:water"), Vec::Zero());
        placeTemplate(dimer, findTemplate("skeleton:water"), Vec(0, 0, 4));
        const auto o1 = dimer.atomAt(0).id, h1 = dimer.atomAt(1).id, o2 = dimer.atomAt(3).id,
                   h2 = dimer.atomAt(4).id;
        const auto first = dimer.atomAt(0).position;
        setDimension(dimer, {o1, o2}, 2.9);
        QVERIFY(std::abs(measure(dimer, {o1, o2}) - 2.9) < 1e-10);
        setDimension(dimer, {h1, o1, o2}, 100);
        QVERIFY(std::abs(measure(dimer, {h1, o1, o2}) - 100) < 1e-8);
        setDimension(dimer, {h1, o1, o2, h2}, 45);
        QVERIFY(std::abs(measure(dimer, {h1, o1, o2, h2}) - 45) < 1e-8);
        QVERIFY(std::abs(measure(dimer, {o2, h2}) - measure(dimer, {o1, h1})) < 1e-8);
        QVERIFY((dimer.atomAt(0).position - first).norm() < 1e-12);
        // Within one molecule, non-bonded atoms have no side to move.
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, setDimension(dimer, {h1, dimer.atomAt(2).id}, 2));
    }
    void wholePartReplacement() {
        Document d;
        auto ring = placeTemplate(d, findTemplate("skeleton:benzene"), Vec::Zero());
        auto h = *std::find_if(ring.atoms.begin(), ring.atoms.end(),
                               [&](const auto &id) { return d.atom(id).element == "H"; });
        auto methyl = attachPart(d, h, findTemplate("substituent:methyl"));
        QCOMPARE(d.formula(), QString("C7H8"));
        AtomId parent;
        for (AtomId id : d.neighbors(methyl.connections.first()))
            if (!methyl.atoms.contains(id))
                parent = id;
        const auto position = d.atom(parent).position;
        auto oldIndex = d.indexOf(methyl.connections.first());
        auto hydroxyl = replacePart(d, methyl.atoms, findTemplate("substituent:hydroxy"));
        QCOMPARE(d.formula(), QString("C6H6O"));
        QCOMPARE(d.indexOf(hydroxyl.connections.first()), oldIndex);
        QVERIFY((d.atom(parent).position - position).norm() < 1e-12);
        QVERIFY(d.validate().isEmpty());
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 replacePart(d, d.atomIds(), findTemplate("substituent:methyl")));
    }
    void peptide() {
        Document d;
        buildPeptide(d, parseSequence("AGS"), "charged", "charged");
        QCOMPARE(d.formula(), QString("C8H15N3O5"));
        QCOMPARE(d.atomCount(), 31);
        QCOMPARE(d.formalCharge(), 0);
        QCOMPARE(d.residues().size(), 3);
        QVERIFY(d.validate().isEmpty());
        auto seq = d.chains().first().residues;
        QCOMPARE(seq.size(), 3);
        setResidueTorsion(d, seq[1], "phi", -60);
        setResidueTorsion(d, seq[1], "psi", -40);
        QVERIFY(d.validate().isEmpty());
        auto next = appendResidue(d, "ALA", seq.last());
        QCOMPARE(d.residues().size(), 4);
        QVERIFY(next.valid());
        auto before = d.atomCount();
        setTerminals(d, seq.first(), "neutral", {});
        QCOMPARE(d.atomCount(), before - 1);
        QCOMPARE(d.formalCharge(), -1);
    }
    void sequenceBesideOrInPlace() {
        // Beside a molecule: the chain as buildPeptide makes it, 6 Å beyond the largest x; the total
        // charge follows, the settings and the molecule stay.
        auto d = Document::fromXyz("2\nH2\nH 1 0 0\nH 1.74 0 0\n");
        setNwchemSetting(d, "title", "kept");
        d.setEnvelopeEntry("future", 1);
        Document alone;
        buildPeptide(alone, parseSequence("KG"), "charged", "neutral");
        const auto added = buildSequence(d, parseSequence("KG"), "charged", "neutral");
        QCOMPARE(added.size(), alone.atomCount());
        QCOMPARE(d.atomCount(), alone.atomCount() + 2);
        QVERIFY((d.atomAt(1).position - Vec(1.74, 0, 0)).norm() < 1e-12);
        for (int i = 0; i < alone.atomCount(); ++i) {
            QCOMPARE(d.atomAt(i + 2).id, added[i]);
            QVERIFY((d.atomAt(i + 2).position - alone.atomAt(i).position - Vec(7.74, 0, 0)).norm() < 1e-12);
        }
        QCOMPARE(d.charge(), 2); // Lys and the N terminus.
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
        // Atoms left of −6 Å do not pull the chain to the left.
        auto left = Document::fromXyz("1\nHe\nHe -20 0 0\n");
        buildSequence(left, {"GLY"}, "neutral", "neutral");
        Document glycine;
        buildPeptide(glycine, {"GLY"}, "neutral", "neutral");
        QVERIFY((left.atomAt(1).position - glycine.atomAt(0).position).norm() < 1e-12);
        // In place of the molecule: at buildPeptide's position, with the chain's charge even when the
        // total charge had been set by hand; the calculation settings and the envelope stay.
        d.setCharge(5);
        buildSequence(d, parseSequence("KG"), "charged", "neutral", "L", "default", true);
        QCOMPARE(d.atomCount(), alone.atomCount());
        for (int i = 0; i < alone.atomCount(); ++i)
            QVERIFY((d.atomAt(i).position - alone.atomAt(i).position).norm() < 1e-12);
        QCOMPARE(d.charge(), 2);
        QCOMPARE(nwchemSettings(d)["title"].toString(), QString("kept"));
        QCOMPARE(d.envelope()["future"].toInt(), 1);
        QVERIFY_THROWS_EXCEPTION(std::exception, buildSequence(d, {}, "charged", "charged"));
    }
    void atomOrders() {
        Document d;
        buildPeptide(d, {"GLY", "ALA"}, "neutral", "neutral");
        d.addAtom(Document::fromXyz("1\nNe\nNe 0 0 20\n").atomAt(0)); // Outside the residues.
        QVector<int> prependOrder;
        prependOrder << (d.atomCount() - 1);
        for (int i = 0; i < d.atomCount() - 1; ++i)
            prependOrder << i;
        d.reorderAtoms(prependOrder);
        const auto before = d;
        const auto order = [](const Document &x) { return x.atomIds(); };
        // By atomic number, atoms of an element in the order they had.
        auto elements = d;
        sortAtoms(elements, "element");
        AtomIds expected;
        for (const auto *symbol : {"H", "C", "N", "O", "Ne"})
            for (const auto &a : before.atoms())
                if (a.element == symbol)
                    expected << a.id;
        QCOMPARE(order(elements), expected);
        // Residue by residue in the order of its atom names, the atom outside residues last.
        auto residues = elements;
        sortAtoms(residues, "residue");
        expected.clear();
        for (const auto &r : before.residues())
            expected += r.atoms.values();
        expected << before.atomAt(0).id;
        QCOMPARE(order(residues), expected);
        // The selected atoms first, both groups in the order they had.
        const AtomIds chosen{before.atomAt(5).id, before.atomAt(2).id};
        auto selected = d;
        sortAtoms(selected, "selected", chosen);
        expected = {before.atomAt(2).id, before.atomAt(5).id};
        for (const auto &a : before.atoms())
            if (!chosen.contains(a.id))
                expected << a.id;
        QCOMPARE(order(selected), expected);
        // Only the order changes.
        for (const auto &sorted : {elements, residues, selected}) {
            QVERIFY(sorted.bonds() == before.bonds());
            QVERIFY(sorted.residues() == before.residues());
            QVERIFY2(sorted.validate().isEmpty(), qPrintable(sorted.validate().join(';')));
            for (const auto &a : before.atoms())
                QVERIFY(sorted.atom(a.id) == a);
        }
        QVERIFY_THROWS_EXCEPTION(std::exception, sortAtoms(d, "mass"));
        QCOMPARE(order(d), order(before));
    }
    void mirrorCopies() {
        // A copy 6 Å along +X, reflected through the plane at its own center or at the origin.
        const auto original = Document::fromXyz("3\nwater\nO 1 0 0\nH 1.8 0.6 0\nH 0.4 0.6 0\n");
        auto d = original;
        const auto added = mirrorCopy(d, d.atomIds(), 0);
        QCOMPARE(added.size(), 3);
        QCOMPARE(d.atomCount(), 6);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(d.atomAt(i).position, original.atomAt(i).position);
        const double center = centroid(original, original.atomIds()).x() + 6;
        for (int i = 0; i < 3; ++i) {
            const auto p = original.atomAt(i).position;
            QVERIFY((d.atom(added[i]).position - Vec(2 * center - (p.x() + 6), p.y(), p.z())).norm() < 1e-12);
        }
        QCOMPARE(d.bonds().size(), 4);
        auto about = original;
        const auto mirrored = mirrorCopy(about, about.atomIds(), 0, true);
        for (int i = 0; i < 3; ++i) {
            const auto p = original.atomAt(i).position;
            QVERIFY((about.atom(mirrored[i]).position - Vec(-(p.x() + 6), p.y(), p.z())).norm() < 1e-12);
        }
        QVERIFY_THROWS_EXCEPTION(std::exception, mirrorCopy(about, {}, 0));
        QVERIFY_THROWS_EXCEPTION(std::exception, mirrorCopy(about, about.atomIds(), 3));
    }
    void peptidePrependMutateDelete() {
        Document d;
        buildPeptide(d, {"ALA"}, "charged", "charged");
        auto r = d.residues().first().id;
        auto first = prependResidue(d, "GLY", r);
        QCOMPARE(d.formula(), QString("C5H10N2O3"));
        mutateResidue(d, r, "SER", "default", "L");
        QCOMPARE(d.formula(), QString("C5H10N2O4"));
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(';')));
        deleteResidue(d, first);
        QCOMPARE(d.residues().size(), 1);
        QVERIFY(d.validate().isEmpty());
    }
    void coordination() {
        Document d;
        AtomId zinc = addCenter(d, "Zn", "tetrahedral", Vec::Zero(), 2.3, 2);
        for (int i = 0; i < 4; ++i)
            placeLigand(d, zinc, {i}, findTemplate("ligand:chloride"));
        QCOMPARE(d.atomCount(), 5);
        QCOMPARE(d.bonds().size(), 4);
        for (const auto &b : d.bonds()) {
            QCOMPARE(b.kind, BondKind::Dative);
            QCOMPARE(b.b, zinc);
            QVERIFY(std::abs((d.atom(b.a).position - d.atom(zinc).position).norm() - 2.3) < 1e-10);
        }
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 placeLigand(d, zinc, {0}, findTemplate("ligand:chloride")));
        adjustCenter(d, zinc, "tetrahedral", 2.5, 2);
        QCOMPARE(d.atomCount(), 5);
        for (const auto &b : d.bonds())
            QVERIFY(std::abs((d.atom(b.a).position - d.atom(zinc).position).norm() - 2.5) < 1e-8);
        QVERIFY(d.validate().isEmpty());
        // [ZnCl4]2−: the total charge followed Zn(II) and the chlorides; it keeps a chosen value.
        QCOMPARE(d.charge(), -2);
        QCOMPARE(d.expectedCharge(), -2);
        QCOMPARE(d.formalCharge(), -4);
        adjustCenter(d, zinc, "tetrahedral", 2.5, 3);
        QCOMPARE(d.charge(), -1);
        d.setCharge(5);
        adjustCenter(d, zinc, "tetrahedral", 2.5, 2);
        QCOMPARE(d.charge(), 5);
        // trans-[Co(en)2Cl2]+ and SF6 (a main-group center).
        Document co;
        auto cobalt = addCenter(co, "Co", "octahedral", Vec::Zero(), 2.0, 3);
        placeLigand(co, cobalt, {0, 1}, findTemplate("ligand:en"));
        placeLigand(co, cobalt, {2, 3}, findTemplate("ligand:en"));
        placeLigand(co, cobalt, {4}, findTemplate("ligand:chloride"));
        placeLigand(co, cobalt, {5}, findTemplate("ligand:chloride"));
        QCOMPARE(co.formula(), QString("C4H16Cl2CoN4"));
        QCOMPARE(co.charge(), 1);
        QVERIFY(validateNwchem(co).warnings.filter("見込まれる").isEmpty());
        Document sf6;
        auto sulfur = addCenter(sf6, "S", "octahedral", Vec::Zero(), 1.56, 6);
        for (int i = 0; i < 6; ++i)
            placeLigand(sf6, sulfur, {i}, findTemplate("ligand:fluoride"));
        QCOMPARE(sf6.formula(), QString("F6S"));
        QCOMPARE(sf6.charge(), 0);
    }
    void coordinationSiteEdits() {
        Document d;
        auto zn = addCenter(d, "Zn", "tetrahedral", Vec::Zero(), 2.3, 2);
        auto a = placeLigand(d, zn, {0}, findTemplate("ligand:chloride"));
        auto b = placeLigand(d, zn, {1}, findTemplate("ligand:bromide"));
        auto before = d.atomIds();
        Vec old = d.atom(a.connections.first()).position;
        swapLigands(d, zn, 0, 1);
        QCOMPARE(d.atomIds(), before);
        QVERIFY((d.atom(b.connections.first()).position - old).norm() < 1e-9);
        setSiteDirection(d, zn, {0}, Vec(0, 0, -1), 2.5);
        QVERIFY((d.atom(b.connections.first()).position - Vec(0, 0, -2.5)).norm() < 1e-9);
        moveLigand(d, a.id, {3});
        QCOMPARE(d.atomIds(), before);
        QVERIFY(d.validate().isEmpty());
    }
    void chelate() {
        Document d;
        AtomId co = addCenter(d, "Co", "octahedral", Vec::Zero(), 2.1, 3);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, placeLigand(d, co, {0, 2}, findTemplate("ligand:en")));
        auto en = placeLigand(d, co, {0, 1}, findTemplate("ligand:en"));
        QCOMPARE(en.connections.size(), 2);
        QVERIFY(d.validate().isEmpty());
    }
    // Ligands of three donors and more, and eta ligands: turned onto the sites from the place of their metal.
    void solvationShells() {
        // Every solvent template is a rigid copy; nothing comes closer than contact, nothing of the solute
        // moves.
        const auto smallest = [](const Document &d, const QSet<AtomId> &a, const QSet<AtomId> &b,
                                 bool heavy) {
            double best = 1e9;
            for (const auto &x : d.atoms())
                for (const auto &y : d.atoms())
                    if (a.contains(x.id) && b.contains(y.id) && x.id != y.id &&
                        (!heavy || (x.element != "H" && y.element != "H")))
                        best = std::min(best, (x.position - y.position).norm());
            return best;
        };
        const auto added = [](const Document &before, const Document &after) {
            QSet<AtomId> ids;
            for (const auto &a : after.atoms())
                if (before.indexOf(a.id) < 0)
                    ids << a.id;
            return ids;
        };
        // A sodium ion: six waters with their oxygen at Na–O contact, hydrogens away; an octahedron.
        auto na = Document::fromXyz("1\nNa+\nNa 0 0 0\n");
        na.updateAtomAt(0, [](Atom &a) { a.charge = 1; });
        auto wet = na;
        QCOMPARE(solvate(wet, findTemplate("skeleton:water"), {}), 6);
        QCOMPARE(wet.atomCount(), 19);
        QCOMPARE(wet.parts().size(), 6);
        QCOMPARE(wet.atomAt(0).position, na.atomAt(0).position);
        const double contact = element("Na").radius + element("O").radius + .15;
        QVector<Vec> oxygens;
        for (const auto &a : wet.atoms()) {
            const double r = a.position.norm();
            if (a.element == "O") {
                QVERIFY(std::abs(r - contact) < 1e-9);
                oxygens << a.position;
            } else if (a.element == "H")
                QVERIFY(r > contact + .3);
        }
        for (int i = 0; i < oxygens.size(); ++i)
            for (int j = i + 1; j < oxygens.size(); ++j)
                QVERIFY((oxygens[i] - oxygens[j]).norm() > 3.2); // Spread out: cis O–O of an octahedron.
        // A chloride ion: the hydrogens face it.
        auto cl = Document::fromXyz("1\nCl-\nCl 0 0 0\n");
        cl.updateAtomAt(0, [](Atom &a) { a.charge = -1; });
        auto shell = cl;
        QCOMPARE(solvate(shell, findTemplate("skeleton:water"), {.count = 4}), 4);
        for (const auto &part : shell.parts()) {
            double o = 0, h = 1e9;
            for (const AtomId id : part.atoms) {
                const auto &a = shell.atom(id);
                if (a.element == "O")
                    o = a.position.norm();
                else
                    h = std::min(h, a.position.norm());
            }
            QVERIFY(std::abs(o - 3.1) < 1e-9);
            QVERIFY(std::abs(h - (3.1 - .96)) < .05); // O–H···Cl in a line.
        }
        // Benzene in every solvent, as many as asked; then more than the six layers hold.
        Document benzene;
        placeTemplate(benzene, findTemplate("skeleton:benzene"), Vec::Zero());
        const auto benzeneIds = benzene.atomIds();
        const QSet<AtomId> solute(benzeneIds.begin(), benzeneIds.end());
        for (const auto &id : solventTemplates()) {
            auto d = benzene;
            QCOMPARE(solvate(d, findTemplate(id), {.count = 20}), 20);
            const auto solvent = added(benzene, d);
            QVERIFY2(smallest(d, solute, solvent, true) >= 2.6 - 1e-9, qPrintable(id));
            QVERIFY2(smallest(d, solute, solvent, false) >= 1.75 - 1e-9, qPrintable(id));
            for (int i = 0; i < benzene.atomCount(); ++i)
                QCOMPARE(d.atomAt(i).position, benzene.atomAt(i).position);
            // Between solvent molecules: only within one molecule are atoms closer than 1.6 Å.
            for (const auto &p : d.parts().mid(1))
                for (const auto &q : d.parts().mid(1))
                    if (p.id < q.id) {
                        const QSet<AtomId> a(p.atoms.begin(), p.atoms.end()),
                            b(q.atoms.begin(), q.atoms.end());
                        QVERIFY2(smallest(d, a, b, false) >= 1.6 - 1e-9, qPrintable(id));
                        QVERIFY2(smallest(d, a, b, true) >= 2.55 - 1e-9, qPrintable(id));
                    }
            QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join(", ")));
        }
        auto crowded = na;
        const int many = solvate(crowded, findTemplate("skeleton:water"), {.count = 1000});
        QVERIFY(many > 30 && many < 1000);
        // Around chosen atoms: the first water touches the oxygen of ethanol, not its carbons.
        auto ethanol = Document::fromXyz("3\nethanol heavy atoms\nC 0 0 0\nC 1.52 0 0\nO 2.03 1.35 0\n");
        auto near = ethanol;
        QCOMPARE(
            solvate(near, findTemplate("skeleton:water"), {.count = 1, .around = {ethanol.atomAt(2).id}}), 1);
        for (const auto &a : near.atoms())
            if (a.element == "O" && a.id != ethanol.atomAt(2).id)
                QVERIFY(std::abs((a.position - ethanol.atomAt(2).position).norm() - 2.85) < 1e-9);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 solvate(near, findTemplate("skeleton:water"), {.count = 0}));
        Document empty;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, solvate(empty, findTemplate("skeleton:water"), {}));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 solvate(near, findTemplate("skeleton:water"), {.around = {AtomId{999999}}}));
    }
    void polydentateAndHapto() {
        const auto distances = [](const Document &d, AtomId metal, const AtomIds &atoms) {
            QVector<double> out;
            for (const AtomId a : atoms)
                out << (d.atom(a).position - d.atom(metal).position).norm();
            return out;
        };
        const auto nearestOther = [](const Document &d, AtomId metal, const QSet<AtomId> &bound) {
            double best = 1e9;
            for (const auto &a : d.atoms())
                if (a.id != metal && !bound.contains(a.id))
                    best = std::min(best, (a.position - d.atom(metal).position).norm());
            return best;
        };
        // fac and mer tridentates: in any order of the sites, but only on sites of their shape.
        Document d;
        auto fe = addCenter(d, "Fe", "octahedral", Vec::Zero(), 2.0, 2);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 placeLigand(d, fe, {0, 1, 2}, findTemplate("ligand:tacn")));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, placeLigand(d, fe, {0, 1}, findTemplate("ligand:tacn")));
        auto tacn = placeLigand(d, fe, {4, 0, 1}, findTemplate("ligand:tacn"));
        QCOMPARE(ligandSites(findTemplate("ligand:tacn")), 3);
        for (double r : distances(d, fe, tacn.connections))
            QVERIFY(std::abs(r - 2.05) < 1e-6);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 placeLigand(d, fe, {2, 3, 5}, findTemplate("ligand:terpy")));
        auto dien = placeLigand(d, fe, {2, 3, 5}, findTemplate("ligand:dien"));
        QCOMPARE(d.formula(), QString("C10H28FeN6"));
        QCOMPARE(d.charge(), 2);
        QVERIFY2(d.validate().isEmpty(), qPrintable(d.validate().join('\n')));
        QSet<AtomId> bound(tacn.connections.begin(), tacn.connections.end());
        bound.unite(QSet<AtomId>(dien.connections.begin(), dien.connections.end()));
        QVERIFY(nearestOther(d, fe, bound) > 2.4);
        // mer terpy, its outer donors 10° off their sites (its bite).
        Document t;
        auto ru = addCenter(t, "Ru", "octahedral", Vec::Zero(), 2.0, 2);
        placeLigand(t, ru, {0, 1, 2}, findTemplate("ligand:terpy"));
        placeLigand(t, ru, {3, 4, 5}, findTemplate("ligand:terpy"));
        QCOMPARE(t.formula(), QString("C30H22N6Ru"));
        QVERIFY(t.validate().isEmpty());
        // Planar tetradentates and hexadentate EDTA.
        for (const auto *id : {"ligand:porphine", "ligand:salen", "ligand:cyclam"}) {
            Document p;
            auto m = addCenter(p, "Ni", "square_planar", Vec::Zero(), 2.0, 2);
            placeLigand(p, m, {3, 1, 0, 2}, findTemplate(id));
            QVERIFY2(p.validate().isEmpty(), id);
            QCOMPARE(p.centers().first().sites.size(), 4);
            for (const auto &site : p.centers().first().sites)
                QVERIFY(site.occupied());
        }
        Document edta;
        auto co = addCenter(edta, "Co", "octahedral", Vec::Zero(), 2.0, 3);
        placeLigand(edta, co, {0, 1, 2, 3, 4, 5}, findTemplate("ligand:edta"));
        QCOMPARE(edta.charge(), -1); // [Co(EDTA)]−
        Document tren;
        auto cu = addCenter(tren, "Cu", "trigonal_bipyramidal", Vec::Zero(), 2.0, 2);
        placeLigand(tren, cu, {3, 0, 1, 2}, findTemplate("ligand:tren"));
        QVERIFY(tren.validate().isEmpty());
        // Ferrocene: two Cp− on the two sites of a linear Fe(II), each ring 1.66 Å from it.
        Document fc;
        auto iron = addCenter(fc, "Fe", "linear", Vec::Zero(), 2.0, 2);
        QCOMPARE(ligandSites(findTemplate("ligand:cp")), 1);
        auto cp1 = placeLigand(fc, iron, {0}, findTemplate("ligand:cp"));
        placeLigand(fc, iron, {1}, findTemplate("ligand:cp"), 36);
        QCOMPARE(fc.formula(), QString("C10H10Fe"));
        QCOMPARE(fc.charge(), 0);
        int dative = 0;
        for (const auto &b : fc.bonds())
            dative += b.kind == BondKind::Dative;
        QCOMPARE(dative, 10);
        Vec ring = Vec::Zero();
        int carbons = 0;
        for (const AtomId id : cp1.atoms)
            if (fc.atom(id).element == "C") {
                ring += fc.atom(id).position;
                ++carbons;
                QVERIFY(std::abs((fc.atom(id).position - fc.atom(iron).position).norm() - 2.05) < .02);
            }
        QVERIFY(std::abs((ring / carbons).norm() - 1.66) < 1e-6);
        QVERIFY(fc.validate().isEmpty());
        QCOMPARE(fc.parts().first().hapto.first().size(), 5);
        QCOMPARE(fc.findCenter(iron)->sites[0].donors.size(), 5);
        // A refit keeps them whole: another distance moves nothing of their own shape.
        const auto before = fc.atom(cp1.atoms[0]).position - fc.atom(cp1.atoms[1]).position;
        adjustCenter(fc, iron, "linear", 2.2, 2);
        QVERIFY((fc.atom(cp1.atoms[0]).position - fc.atom(cp1.atoms[1]).position - before).norm() < 1e-6);
        // eta2, eta3, eta4 and eta6 ligands on one site each.
        for (const auto *id :
             {"ligand:ethylene", "ligand:allyl", "ligand:butadiene", "ligand:benzene", "ligand:cpstar"}) {
            Document e;
            auto m = addCenter(e, "Pt", "square_planar", Vec::Zero(), 2.0, 2);
            const auto placed = placeLigand(e, m, {0}, findTemplate(id));
            QVERIFY2(e.validate().isEmpty(), id);
            QSet<AtomId> eta;
            for (const auto &g : e.parts().first().hapto)
                for (const AtomId a : g)
                    eta.insert(a);
            QVERIFY2(nearestOther(e, m, eta) > 2.4, id);
        }
        // A part of the user's: one ring of ferrocene, its five carbons bound to the iron, kept as an eta5
        // ligand with the place of its metal; it binds to another center like Cp−.
        AtomIds ringIds;
        for (const AtomId id : cp1.atoms)
            if (fc.atom(id).element == "C")
                ringIds << id;
        for (const AtomId id : cp1.atoms)
            if (fc.atom(id).element == "H")
                ringIds << id;
        const auto part = makePart(fc, ringIds, "my Cp", "ligand");
        QCOMPARE(part.connections.size(), 0);
        QCOMPARE(part.hapto.first().size(), 5);
        QVERIFY(part.center.has_value());
        Document again;
        auto mn = addCenter(again, "Mn", "octahedral", Vec::Zero(), 2.0, 1);
        placeLigand(again, mn, {4}, part);
        QCOMPARE(again.formula(), QString("C5H5Mn"));
        // A chelate the user built: tacn of the first complex, its donors in any order.
        const auto chelate = makePart(d, tacn.atoms, "my tacn", "ligand");
        QCOMPARE(chelate.connections.size(), 3);
        Document other;
        auto ni = addCenter(other, "Ni", "octahedral", Vec::Zero(), 2.0, 2);
        placeLigand(other, ni, {1, 4, 0}, chelate);
        QVERIFY(other.validate().isEmpty());
        // Bonds to different atoms outside do not make a ligand part: tacn with its iron is bound to dien.
        auto withIron = tacn.atoms;
        withIron << fe;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, makePart(d, withIron, "tacn and iron", "ligand"));
    }
    // The atoms a ligand binds with are references like any other: a copy names its own atoms, and a
    // deletion leaves the ligand on the sites it still holds, so that its center can be fitted again.
    void ligandAnchorsFollowCopiesAndDeletions() {
        const auto complex = [](const char *geometry, const char *ligand, const QList<int> &sites) {
            Document d;
            const AtomId metal = addCenter(d, "Pt", geometry, Vec::Zero(), 2.0, 2);
            placeLigand(d, metal, sites, findTemplate(ligand));
            return std::pair{d, metal};
        };
        // The sites of a center as a string: "x" where a ligand binds.
        const auto occupied = [](const Document &d, AtomId metal) {
            QString text;
            for (const auto &site : d.findCenter(metal)->sites)
                text += site.occupied() ? 'x' : '-';
            return text;
        };
        const auto consistent = [](const Document &d) {
            for (const auto &p : d.parts()) {
                for (const auto &group : p.hapto)
                    for (const AtomId id : group)
                        if (!p.atoms.contains(id))
                            return false;
                for (const auto &c : d.centers())
                    for (const auto &site : c.sites)
                        if (site.part == p.id)
                            for (const AtomId donor : site.donors)
                                if (!p.atoms.contains(donor))
                                    return false;
            }
            return d.validate().isEmpty();
        };
        {
            // A copy of an eta6 complex: the eta group of the copy holds the copied atoms.
            auto [d, metal] = complex("square_planar", "ligand:benzene", {0});
            const auto original = d.parts().first().hapto;
            const auto added = duplicate(d, d.atomIds(), Vec(8, 0, 0));
            QCOMPARE(d.parts().size(), 2);
            QCOMPARE(d.parts().first().hapto, original);
            const auto copied = d.parts().last().hapto;
            QCOMPARE(copied.size(), 1);
            QCOMPARE(copied.first().size(), 6);
            for (const AtomId id : copied.first()) {
                QVERIFY(added.contains(id));
                QVERIFY(!original.first().contains(id));
            }
            QVERIFY(consistent(d));
            AtomIds metals;
            for (const auto &c : d.centers())
                metals << c.atom;
            QCOMPARE(metals.size(), 2);
            for (const AtomId id : metals)
                adjustCenter(d, id, "square_planar", 2.2, 2);
            QVERIFY(consistent(d));
        }
        {
            // An atom of an eta group deleted: the group goes on with the others, on the same site.
            for (const int member : {0, 2}) {
                auto [d, metal] = complex("square_planar", "ligand:benzene", {0});
                const auto group = d.parts().first().hapto.first();
                d.removeAtoms({group[member]});
                auto left = group;
                left.removeAt(member);
                QCOMPARE(d.parts().first().hapto, QVector<AtomIds>{left});
                QCOMPARE(occupied(d, metal), QString("x---"));
                QCOMPARE(d.findCenter(metal)->sites[0].donors, left);
                QCOMPARE(d.findCenter(metal)->sites[0].primaryDonor(), left.first());
                QVERIFY(consistent(d));
                adjustCenter(d, metal, "square_planar", 2.2, 2);
                QVERIFY(consistent(d));
            }
        }
        {
            // An eta group needs two atoms: the one that is left binds as a donor, on the same site.
            auto [d, metal] = complex("square_planar", "ligand:ethylene", {1});
            const auto group = d.parts().first().hapto.first();
            d.removeAtoms({group[0]});
            QVERIFY(d.parts().first().hapto.isEmpty());
            QCOMPARE(d.parts().first().connections, AtomIds{group[1]});
            const auto placement = d.ligandPlacement(d.parts().first().id);
            QVERIFY(placement.has_value());
            QCOMPARE(placement->sites, QVector<int>{1});
            QCOMPARE(d.findCenter(metal)->sites[1].donors, AtomIds{group[1]});
            QCOMPARE(occupied(d, metal), QString("-x--"));
            QVERIFY(consistent(d));
            adjustCenter(d, metal, "square_planar", 2.2, 2);
            QVERIFY(consistent(d));
        }
        {
            // A donor of a chelate deleted: the ligand keeps the site of its other donor.
            auto [d, metal] = complex("octahedral", "ligand:en", {0, 1});
            const auto donors = d.parts().first().connections;
            d.removeAtoms({donors[0]});
            QCOMPARE(d.parts().first().connections, AtomIds{donors[1]});
            const auto placement = d.ligandPlacement(d.parts().first().id);
            QVERIFY(placement.has_value());
            QCOMPARE(placement->sites, QVector<int>{1});
            QCOMPARE(occupied(d, metal), QString("-x----"));
            QVERIFY(consistent(d));
            adjustCenter(d, metal, "octahedral", 2.2, 2);
            QVERIFY(consistent(d));
        }
        {
            // The only donor deleted: what is left of the ligand is no longer placed at the center.
            auto [d, metal] = complex("octahedral", "ligand:pyridine", {0});
            d.removeAtoms({d.parts().first().connections.first()});
            QCOMPARE(d.parts().size(), 1);
            QVERIFY(!d.ligandPlacement(d.parts().first().id).has_value());
            QCOMPARE(occupied(d, metal), QString("------"));
            QVERIFY(consistent(d));
            adjustCenter(d, metal, "octahedral", 2.2, 2);
            QVERIFY(consistent(d));
        }
        {
            // A part that is no ligand keeps its metadata as it was.
            Document d;
            placeTemplate(d, findTemplate("skeleton:water"), Vec::Zero());
            const auto metadata = d.parts().first().metadata;
            d.removeAtoms({d.parts().first().atoms.last()});
            QCOMPARE(d.parts().size(), 1);
            QCOMPARE(d.parts().first().metadata, metadata);
        }
        {
            // An eta group that names atoms outside its part, or fewer than two, is reported.
            auto [d, metal] = complex("square_planar", "ligand:benzene", {0});
            const PartId pid = d.parts().first().id;
            auto groups = d.parts().first().hapto;
            groups.first().first() = metal;
            d.setPartAnchors(pid, {}, groups);
            QVERIFY(d.validate().contains(tr("部品のη配位の原子群が不正です。")));
            d.setPartAnchors(pid, {}, QVector<AtomIds>{AtomIds{d.parts().first().atoms.first()}});
            QVERIFY(d.validate().contains(tr("部品のη配位の原子群が不正です。")));
        }
    }
    void charges() {
        Document d;
        placeTemplate(d, findTemplate("skeleton:water"), Vec::Zero());
        auto ids = d.atomIds();
        std::reverse(ids.begin(), ids.end());
        waterToCharges(d, ids);
        QVERIFY(d.isEmpty());
        QCOMPARE(d.pointCharges().size(), 3);
        QCOMPARE(d.pointCharges()[0].charge, -.834);
        double sum = 0;
        for (const auto &q : d.pointCharges())
            sum += q.charge;
        QVERIFY(std::abs(sum) < 1e-12);
    }
    void totalChargeFollowsStructure() {
        // One rule for the edits of residues, coordination and fragments: a total charge equal to the
        // expected charge (the formal charges, with the oxidation states of centers) follows it.
        Document d;
        buildPeptide(d, {"LYS"}, "charged", "charged");
        QCOMPARE(d.charge(), 1);
        const auto lys = d.residues().first().id;
        const auto zinc = addCenter(d, "Zn", "tetrahedral", Vec(20, 0, 0), 2.3, 2);
        QCOMPARE(d.charge(), 3);
        // With a center the formal charges alone (here 1) no longer equal the total charge.
        const auto asp = addTerminalResidue(d, lys, false, "ASP", "default", "L", "charged", "charged");
        QCOMPARE(d.charge(), 2);
        setChainTerminals(d, lys, "neutral", "charged");
        QCOMPARE(d.charge(), 1);
        mutateResidue(d, asp, "GLY", "default", "L");
        QCOMPARE(d.charge(), 2);
        setOxidation(d, zinc, 3);
        QCOMPARE(d.charge(), 3);
        const auto chloride = [] {
            Document f;
            Atom cl;
            cl.element = "Cl";
            cl.charge = -1;
            f.addAtom(cl);
            f.setCharge(-1);
            return f;
        };
        insertFragment(d, chloride());
        QCOMPARE(d.charge(), 2);
        QCOMPARE(d.charge(), d.expectedCharge());
        // A total charge set to another value stays, also when a peptide is built beside it.
        d.setCharge(7);
        setOxidation(d, zinc, 2);
        buildPeptide(d, {"GLY"}, "charged", "charged");
        insertFragment(d, chloride());
        QCOMPARE(d.charge(), 7);
    }
    void smilesAndRefine() {
        auto d = fromSmiles("CCO");
        QCOMPARE(d.formula(), QString("C2H6O"));
        QCOMPARE(d.atomCount(), 9);
        auto first = d.atomAt(0).position;
        d.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        auto out = refine(d);
        QVERIFY((out.atomAt(0).position - first).norm() < 1e-12);
        QCOMPARE(out.atomIds(), d.atomIds());
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, fromSmiles("not a smiles"));
        // Heavy main-group elements are refined; only metals and ghosts are refused.
        for (const auto &[smiles, formula] :
             {std::pair{"c1ccccc1Br", "C6H5Br"}, {"CI", "CH3I"}, {"C[Se]C", "C2H6Se"}})
            QCOMPARE(fromSmiles(smiles).formula(), QString(formula));
        // UFF (no MMFF94 types for B, Se, ...): Open Babel 3.2 copies of UFF used to abort.
        for (int i = 0; i < 5; ++i)
            QCOMPARE(fromSmiles("CB(C)C").data()["metadata"].toObject()["molforma_force_field"].toString(),
                     QString("UFF"));
        auto metal = fromSmiles("CCO");
        metal.updateAtomAt(0, [](Atom &a) { a.element = "Fe"; });
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, refine(metal));
        QTemporaryDir tmp;
        exportStructure(d, tmp.filePath("ethanol.sdf"));
        auto copy = importStructure(tmp.filePath("ethanol.sdf"));
        QCOMPARE(copy.formula(), d.formula());
        QCOMPARE(copy.bonds().size(), d.bonds().size());
    }
    void gaussianAndXyzFrames() {
        const auto g =
            gaussianStructure("%chk=water.chk\n%mem=1GB\n#p B3LYP/6-31G(d) opt ! route\n\nwater\n\n"
                              "-1 2\nO 0 0 0\nH(Fragment=1) 0.758 0 0.504\n1 0 -0.758 0 0.504\n\n");
        QCOMPARE(g.atomCount(), 3);
        QCOMPARE(g.atomAt(2).element, QString("H"));
        QCOMPARE(g.atomAt(2).position.x(), -0.758);
        QCOMPARE(g.charge(), -1);
        QCOMPARE(g.multiplicity(), 2);
        QCOMPARE(g.bonds().size(), 2); // By distance, as for XYZ.
        QVERIFY_THROWS_EXCEPTION(std::exception, gaussianStructure("#p hf\n\nzmat\n\n0 1\nO\nH 1 0.96\n\n"));
        // Double bonds come from the geometry, deuterium is a hydrogen, and what is no atom is refused.
        const auto ethene = gaussianStructure("#p hf\n\nethene\n\n0 1\nC 0 0 0.6695\nC 0 0 -0.6695\n"
                                              "D 0 0.9289 1.2321\nH 0 -0.9289 1.2321\nH 0 0.9289 -1.2321\n"
                                              "H 0 -0.9289 -1.2321\n\n");
        QCOMPARE(ethene.bond(ethene.atomAt(0).id, ethene.atomAt(1).id)->kind, BondKind::Double);
        QCOMPARE(ethene.atomAt(2).element, QString("H"));
        QCOMPARE(ethene.atomAt(2).isotope, 2);
        QVERIFY_THROWS_EXCEPTION(std::exception, gaussianStructure("#p hf\n\nx\n\n0 1\nXx 0 0 0\n\n"));
        QVERIFY_THROWS_EXCEPTION(std::exception, gaussianStructure("#p hf\n\nx\n\n0 1\nO 0 0 inf\n\n"));
        // ONIOM rows: freeze code, coordinates, then the layer.
        const auto oniom = gaussianStructure("#p oniom(b3lyp/6-31g*:uff)\n\nlayers\n\n0 1\n"
                                             "O 0 0.0 0.0 0.0 H\nH -1 0.758 0.0 0.504 L\nH 0 0 0 1 H\n\n");
        QCOMPARE(oniom.atomAt(1).position, Vec(0.758, 0, 0.504));
        QCOMPARE(oniom.atomAt(2).position, Vec(0, 0, 1));
        QTemporaryDir dir;
        const auto path = dir.filePath("trajectory.xyz");
        writeFile(path, "1\nfirst\nHe 0 0 0\n\n1\nsecond\nHe 0 0 1\n");
        QCOMPARE(xyzFrames(QString::fromUtf8(readFile(path))).size(), 2);
        QVERIFY_THROWS_EXCEPTION(std::exception, importStructure(path));
        QCOMPARE(importStructure(path, {}, 1).atomAt(0).position.z(), 1.0);
        const auto nw = dir.filePath("input.nw");
        writeFile(nw, "geometry\n Ne 0 0 0\nend\ncharge 0\ntask scf energy\n");
        QCOMPARE(importStructure(nw).atomAt(0).element, QString("Ne"));
    }
    void atomPropertiesAreAtomicAcrossSelection() {
        auto d = Document::fromXyz("2\nmixed\nH 0 0 0\nC 1.5 0 0\n");
        const auto before = d.project();
        AtomProperties properties;
        properties.isotope = 2; // Valid for H, invalid for C.
        properties.charge = 1;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, setAtomProperties(d, d.atomIds(), properties));
        QCOMPARE(d.project(), before);
        QVERIFY_THROWS_EXCEPTION(
            std::runtime_error,
            setCoordinateCell(d, d.atomAt(1).id, CoordinateColumn::Mass, "400", CoordinateUnit::Angstrom));
        QCOMPARE(d.project(), before);
        properties = atomMassInput("13.0");
        setAtomProperties(d, {d.atomAt(1).id}, properties);
        QCOMPARE(d.atomAt(1).mass, 13.0);
        QCOMPARE(d.atomAt(1).isotope, 0);
    }
    void nativeAtomInput() {
        auto a = coordinateAtom("D", {"1D0", "-2e-1", "0"}, "", CoordinateUnit::Bohr);
        QCOMPARE(a.element, QString("H"));
        QCOMPARE(a.isotope, 2);
        QCOMPARE(a.position.x(), BohrToAngstrom);
        QCOMPARE(a.position.y(), -0.2 * BohrToAngstrom);
        auto b = coordinateAtom("@cl", {"1", "2", "3"}, "35", CoordinateUnit::Angstrom);
        QCOMPARE(b.element, QString("Cl"));
        QVERIFY(b.ghost);
        QCOMPARE(b.isotope, 35);
        b = coordinateAtom("C", {"1", "2", "3"}, "13.0", CoordinateUnit::Angstrom);
        QCOMPARE(b.mass, 13.0);
        QCOMPARE(b.isotope, 0);
        QCOMPARE(coordinateText(b, CoordinateColumn::Mass, CoordinateUnit::Angstrom), QString("13.0"));
        for (const auto &bad : {"nan", "inf", "1,2", "1e999", ""})
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                     coordinateAtom("C", {bad, "0", "0"}, "", CoordinateUnit::Angstrom));
        for (const auto &bad : {"0", "-1", "nan", "999", "1e999"})
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                     coordinateAtom("C", {"0", "0", "0"}, bad, CoordinateUnit::Angstrom));
    }
    void candidateChangesByOrder() {
        const auto before = water();
        // Read again from a file: new IDs, the same atoms in the same order, one appended.
        auto after = Document::fromXyz("4\nagain\nO 0.0004 0 0\nH 0.758 0 0.504\nH -0.758 0 0.6\nHe 3 0 0\n");
        auto changes = atomChanges(before, after);
        QVERIFY(changes.byOrder);
        QCOMPARE(changes.added, QSet<AtomId>{after.atomAt(3).id});
        QCOMPARE(changes.moved, QSet<AtomId>{after.atomAt(2).id}); // 0.0004 Å counts as the same place.
        QVERIFY(changes.removed.isEmpty());
        // Fewer atoms: the rest of the original goes.
        after.removeAtoms({after.atomAt(1).id, after.atomAt(2).id, after.atomAt(3).id});
        changes = atomChanges(before, after);
        QVERIFY(changes.byOrder && changes.added.isEmpty() && changes.moved.isEmpty());
        QCOMPARE(changes.removed.size(), 2);
        QCOMPARE(changes.removed[0].id, before.atomAt(1).id);
        // Elements in another order make another structure: all removed and added.
        after = Document::fromXyz("3\nother\nH 0.758 0 0.504\nO 0 0 0\nH -0.758 0 0.504\n");
        changes = atomChanges(before, after);
        QVERIFY(!changes.byOrder);
        QCOMPARE(changes.added.size(), 3);
        QCOMPARE(changes.removed.size(), 3);
        // Atoms that keep their IDs are matched by ID, also in another order.
        after = before;
        after.reorderAtoms({2, 1, 0});
        after.updateAtomAt(0, [](Atom &a) { a.position.x() += 0.01; });
        changes = atomChanges(before, after);
        QVERIFY(!changes.byOrder);
        QCOMPARE(changes.moved, QSet<AtomId>{before.atomAt(2).id});
        QVERIFY(changes.added.isEmpty() && changes.removed.isEmpty());
    }
    void phase0CoreAndIoRegressions() {
        // 1. readStructureFile enforces limit on plain (uncompressed) files too.
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto plainPath = temp.filePath("big.xyz");
        writeFile(plainPath, QByteArray(2048, 'a'));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, readStructureFile(plainPath, 1024));
        QCOMPARE(readStructureFile(plainPath, 2048).size(), 2048);

        // 2. Atom::fromJson strips known fields & empty metadata; Document::fromProject strips document from
        //    envelope while preserving unknown fields.
        Document d;
        Atom a;
        a.element = "C";
        a.position = Vec(1, 2, 3);
        d.addAtom(a, "atom-1");
        auto project = d.project();
        project["custom_top_level"] = "kept";
        auto docObj = project["document"].toObject();
        auto atomsArr = docObj["atoms"].toArray();
        auto atomObj = atomsArr[0].toObject();
        atomObj["unknown_atom_field"] = 42;
        atomsArr[0] = atomObj;
        docObj["atoms"] = atomsArr;
        project["document"] = docObj;

        Document loaded = Document::fromProject(project);
        QVERIFY(!loaded.envelope().contains("document"));
        QCOMPARE(loaded.envelope()["custom_top_level"].toString(), QString("kept"));
        QCOMPARE(loaded.atomAt(0).extra["unknown_atom_field"].toInt(), 42);
        QVERIFY(!loaded.atomAt(0).extra.contains("position"));
        QVERIFY(!loaded.atomAt(0).extra.contains("metadata"));
        // Editing a loaded atom back to match a fresh atom compares equal when no unknown fields differ.
        Document cleanRoundTrip = Document::fromJson(d.toJson());
        QCOMPARE(cleanRoundTrip.atomAt(0), d.atomAt(0));
        cleanRoundTrip.setAtomPositionAt(0, Vec(4, 5, 6));
        cleanRoundTrip.setAtomPositionAt(0, Vec(1, 2, 3));
        QCOMPARE(cleanRoundTrip.atomAt(0), d.atomAt(0));

        // Bond duplicate check does not collide on concatenated IDs ("a"+"bc" vs "ab"+"c").
        Document bondDoc;
        for (const auto &[id, x] : {std::pair{"a", 0.}, {"bc", 1.5}, {"ab", 3.}, {"c", 4.5}}) {
            Atom xAtom;
            xAtom.element = "C";
            xAtom.position = Vec(x, 0, 0);
            bondDoc.addAtom(xAtom, id);
        }
        bondDoc.setBond(bondDoc.resolveAtom(u"a"), bondDoc.resolveAtom(u"bc"), BondKind::Single);
        bondDoc.setBond(bondDoc.resolveAtom(u"ab"), bondDoc.resolveAtom(u"c"), BondKind::Single);
        QVERIFY2(bondDoc.validate().isEmpty(), qPrintable(bondDoc.validate().join('\n')));

        // 3. PDB and mmCIF imports preserve Residue::insertionCode.
        const auto pdbPath = temp.filePath("icode.pdb");
        writeFile(pdbPath, "ATOM      1  N   ALA A  10A      0.000   0.000   0.000  1.00  0.00           N\n"
                           "ATOM      2  CA  ALA A  10A      1.458   0.000   0.000  1.00  0.00           C\n"
                           "ATOM      3  C   ALA A  10A      2.009   1.420   0.000  1.00  0.00           C\n"
                           "END\n");
        const auto fromPdb = importStructure(pdbPath);
        QCOMPARE(fromPdb.residues().size(), 1);
        QCOMPARE(fromPdb.residues()[0].insertionCode, QString("A"));

        const auto cifPath = temp.filePath("icode_and_reserved.cif");
        writeFile(cifPath, "data_test\n"
                           "_entry.id global_min\n"
                           "loop_\n"
                           "_chem_comp.id\n"
                           "_chem_comp.name\n"
                           "ALA loop_1\n"
                           "GLY stop_codon\n"
                           "loop_\n"
                           "_atom_site.group_PDB\n"
                           "_atom_site.type_symbol\n"
                           "_atom_site.label_atom_id\n"
                           "_atom_site.label_comp_id\n"
                           "_atom_site.auth_asym_id\n"
                           "_atom_site.auth_seq_id\n"
                           "_atom_site.pdbx_PDB_ins_code\n"
                           "_atom_site.Cartn_x\n"
                           "_atom_site.Cartn_y\n"
                           "_atom_site.Cartn_z\n"
                           "_atom_site.pdbx_PDB_model_num\n"
                           "ATOM N N ALA A 10 B 0.0 0.0 0.0 1\n"
                           "ATOM C CA ALA A 10 B 1.458 0.0 0.0 1\n"
                           "ATOM C C ALA A 10 B 2.009 1.420 0.0 1\n");
        const auto fromCif = importStructure(cifPath);
        QCOMPARE(fromCif.residues().size(), 1);
        QCOMPARE(fromCif.residues()[0].insertionCode, QString("B"));

        // 4. insertFragment remaps colliding chain/residue/part IDs instead of overwriting existing chains.
        Document first;
        buildPeptide(first, {"ALA"}, "neutral", "neutral");
        Document second = first;
        QHash<QString, QString> newAtomIds;
        for (const auto &atom : second.atoms())
            newAtomIds[second.externalId(atom.id)] = newId();
        second.renameExternalIds(newAtomIds);
        // Same chain/residue/part external IDs, distinct atom external IDs.
        QCOMPARE(second.externalId(second.chains()[0].id), first.externalId(first.chains()[0].id));
        QCOMPARE(second.externalId(second.residues()[0].id), first.externalId(first.residues()[0].id));
        insertFragment(first, second);
        QCOMPARE(first.chains().size(), 2);
        QCOMPARE(first.residues().size(), 2);
        QVERIFY2(first.validate().isEmpty(), qPrintable(first.validate().join('\n')));
    }
    void phase1DocumentIndicesAndBoundaryCodec() {
        // 1. O(1) index consistency across all atom, bond, residue/chain, part, center, and point charge
        //    mutators.
        Document d;
        const AtomId a0 = d.addAtom(Atom{.element = "C", .position = Vec(0, 0, 0)});
        const AtomId a1 = d.addAtom(Atom{.element = "C", .position = Vec(1.5, 0, 0)});
        const AtomId a2 = d.addAtom(Atom{.element = "N", .position = Vec(3.0, 0, 0)});
        const AtomId a3 = d.addAtom(Atom{.element = "Fe", .position = Vec(5.0, 0, 0)});
        QCOMPARE(d.indexOf(a0), 0);
        QCOMPARE(d.indexOf(a3), 3);
        d.setBond(a0, a1, BondKind::Single);
        d.setBond(a2, a3, BondKind::Dative);
        QCOMPARE(d.bond(a2, a3)->a, a2);
        QCOMPARE(d.bond(a2, a3)->b, a3);
        // Reversing a dative bond updates direction in-place while keeping bond indices valid.
        d.setBond(a3, a2, BondKind::Dative);
        QCOMPARE(d.bond(a2, a3)->a, a3);
        QCOMPARE(d.bond(a2, a3)->b, a2);
        QCOMPARE(d.bonds().size(), 2);
        QCOMPARE(d.neighbors(a3), AtomIds{a2});
        QVERIFY(d.neighbors(a3, false).isEmpty());
        // Reordering updates atom indices, bond adjacency, and replaceAtom preserves ID & external UUID.
        const QString ext1 = d.externalId(a1);
        d.reorderAtoms({3, 2, 1, 0});
        QCOMPARE(d.indexOf(a3), 0);
        QCOMPARE(d.indexOf(a0), 3);
        QCOMPARE(d.bondIndicesAt(d.indexOf(a3)).size(), size_t(1));
        QCOMPARE(d.neighbors(a0), AtomIds{a1});
        d.replaceAtom(a1, Atom{.element = "O", .position = Vec(1.5, 0.2, 0)});
        QCOMPARE(d.atom(a1).element, QString("O"));
        QCOMPARE(d.externalId(a1), ext1);
        QCOMPARE(d.resolveAtom(ext1), a1);
        // Deleting an atom removes its bonds and re-indexes remaining atoms cleanly.
        d.removeAtoms({a0});
        QVERIFY(!d.contains(a0));
        QCOMPARE(d.indexOf(a0), -1);
        QVERIFY(!d.bond(a0, a1));
        QCOMPARE(d.bonds().size(), 1);
        QCOMPARE(d.neighbors(a1).size(), 0);
        // Deterministic boundary UUID round-trip after deletion: native handles survive identically.
        const auto afterDelete = Document::fromProject(d.project());
        QCOMPARE(afterDelete, d);
        QCOMPARE(afterDelete.project(), d.project());
        // Rename external ID, confirm old ID no longer resolves, then restore original native ID.
        d.renameExternalIds({{ext1, "custom_o"}});
        QCOMPARE(d.externalId(a1), QString("custom_o"));
        QCOMPARE(d.resolveAtom(u"custom_o"), a1);
        QVERIFY(!d.resolveAtom(ext1).valid());
        d.renameExternalIds({{"custom_o", ext1}});
        QCOMPARE(d.externalId(a1), ext1);
        QCOMPARE(d.resolveAtom(ext1), a1);
        QVERIFY(!d.resolveAtom(u"custom_o").valid());

        // Chain split & merge keep m_chainIndex / m_residueIndex / m_atomResidue synchronized.
        Document pep;
        buildPeptide(pep, {"ALA", "GLY", "SER"}, "charged", "charged");
        const ChainId c0 = pep.chains().first().id;
        const ChainId c1 = pep.splitChainAfter(c0, 0);
        QVERIFY(c1.valid());
        QCOMPARE(pep.chains().size(), 2);
        QCOMPARE(pep.findChain(c0)->residues.size(), 1);
        QCOMPARE(pep.findChain(c1)->residues.size(), 2);
        QCOMPARE(pep.findResidue(pep.findChain(c1)->residues[0])->chain, c1);
        QVERIFY2(pep.validate().isEmpty(), qPrintable(pep.validate().join(';')));
        pep.mergeChains(c0, c1);
        QCOMPARE(pep.chains().size(), 1);
        QCOMPARE(pep.findChain(c0)->residues.size(), 3);
        QCOMPARE(pep.findChain(c1), nullptr);
        QVERIFY2(pep.validate().isEmpty(), qPrintable(pep.validate().join(';')));

        // 2. v1 -> v2 migration of eta5 ferrocene (lifting metadata.hapto / sites / donor into typed v2).
        Document fc;
        const AtomId iron = addCenter(fc, "Fe", "linear", Vec::Zero(), 2.0, 2);
        const auto cp = placeLigand(fc, iron, {0}, findTemplate("ligand:cp"));
        const Part &cpPart = fc.parts().first();
        // Construct an explicit v1 JSON payload mimicking pre-Phase-1 persistence.
        QJsonObject v1Doc = fc.toJson();
        QJsonArray v1Parts = v1Doc["parts"].toArray();
        QJsonObject p0 = v1Parts[0].toObject();
        QJsonObject meta = p0["metadata"].toObject();
        meta["name_ja"] = p0.take("name_ja");
        meta["name_en"] = p0.take("name_en");
        meta["category"] = p0.take("category");
        meta["hapto"] = p0.take("hapto");
        meta["fitted"] = p0.take("fitted");
        meta["coordination_center"] = fc.externalId(iron);
        meta["sites"] = QJsonArray{0};
        p0["metadata"] = meta;
        p0["future_part"] = "preserved-v1";
        v1Parts[0] = p0;
        v1Doc["parts"] = v1Parts;
        QJsonArray v1Centers = v1Doc["centers"].toArray();
        QJsonObject c0Obj = v1Centers[0].toObject();
        QJsonArray v1Sites = c0Obj["sites"].toArray();
        QJsonObject s0 = v1Sites[0].toObject();
        s0["donor"] = s0.take("donors").toArray()[0];
        s0["future_site"] = "preserved-site";
        v1Sites[0] = s0;
        c0Obj["sites"] = v1Sites;
        v1Centers[0] = c0Obj;
        v1Doc["centers"] = v1Centers;
        const QJsonObject v1Project{{"format", "molforma-project"},
                                    {"version", 1},
                                    {"coordinate_units", "angstrom"},
                                    {"document", v1Doc}};
        const Document migrated = Document::fromProject(v1Project);
        QVERIFY2(migrated.validate().isEmpty(), qPrintable(migrated.validate().join(';')));
        QCOMPARE(migrated.parts().size(), 1);
        QCOMPARE(migrated.parts()[0].hapto.size(), 1);
        QCOMPARE(migrated.parts()[0].hapto[0].size(), 5);
        QCOMPARE(migrated.parts()[0].extra["future_part"].toString(), QString("preserved-v1"));
        QVERIFY(!migrated.parts()[0].metadata.contains("coordination_center"));
        QVERIFY(!migrated.parts()[0].metadata.contains("sites"));
        QCOMPARE(migrated.centers()[0].sites[0].donors.size(), 5);
        QCOMPARE(migrated.centers()[0].sites[0].extra["future_site"].toString(), QString("preserved-site"));
        const auto placement = migrated.ligandPlacement(migrated.parts()[0].id);
        QVERIFY(placement.has_value());
        QCOMPARE(placement->sites, QVector<int>{0});
        QCOMPARE(migrated.project()["version"].toInt(), 2);
        QCOMPARE(Document::fromProject(migrated.project()), migrated);
        QCOMPARE(Document::fromProject(migrated.project()).project(), migrated.project());
        Q_UNUSED(cp);
        Q_UNUSED(cpPart);

        // 3. Typed TemplateLibrary indices.
        const auto &lib = mf::templateLibrary();
        QCOMPARE(lib.all().size(), 118);
        QCOMPARE(lib.tryFind("missing:id"), nullptr);
        QVERIFY(lib.tryFind("skeleton:benzene") != nullptr);
        QCOMPARE(lib.threeLetterCode('A'), QString("ALA"));
        QVERIFY(lib.hasAminoCode("HIS"));
        QVERIFY(lib.aminoVariantCount("HIS") >= 3);
        QCOMPARE(lib.findAmino("HIS", "HIP").state, QString("HIP"));
        QVERIFY(!lib.aminoTemplates().isEmpty());

        // 4. Performance sanity: 200-residue peptide construction + completeHydrogens stays fast.
        QStringList seq200;
        for (int i = 0; i < 200; ++i)
            seq200 << QStringList{"ALA", "GLY", "SER", "LYS", "ASP"}[i % 5];
        Document bigPep;
        QElapsedTimer perf;
        perf.start();
        buildPeptide(bigPep, seq200, "charged", "charged");
        AtomIds bigH;
        for (const auto &a : bigPep.atoms())
            if (a.element == "H")
                bigH << a.id;
        bigPep.removeAtoms(bigH);
        completeHydrogens(bigPep);
        QVERIFY2(bigPep.validate().isEmpty(), qPrintable(bigPep.validate().join(';')));
        QVERIFY2(perf.elapsed() < 15000, qPrintable(QString::number(perf.elapsed())));
    }
    void phase1PureGeometrySolvers() {
        // 1. Pure coordination solver works directly on value types without any Document or JSON.
        {
            const auto &cp = findTemplate("ligand:cp");
            LigandGeometryInput input;
            for (const auto &a : cp.atoms) {
                input.positions << a.position;
                input.elements << a.element;
            }
            for (const auto &b : cp.bonds)
                input.bonds << std::pair{b.a, b.b};
            input.donors = cp.connections;
            input.hapto = cp.hapto;
            input.metalCenter = cp.center;
            const auto fit = solveLigandPlacement(Vec::Zero(), "Fe", {{Vec::UnitZ(), 2.0}}, input, 0.0, true);
            QVERIFY(fit.fittedMode);
            QCOMPARE(fit.positions.size(), cp.atoms.size());
            QCOMPARE(fit.siteOrder, (QVector<int>{0}));
            Vec ring = Vec::Zero();
            for (int i : cp.hapto.first())
                ring += fit.positions[i];
            ring /= cp.hapto.first().size();
            QVERIFY((ring - Vec(0, 0, 1.66)).norm() < 1e-6);
        }
        // 2. Bidentate trans sites are rejected by pure solver.
        {
            const auto &en = findTemplate("ligand:en");
            LigandGeometryInput input;
            for (const auto &a : en.atoms) {
                input.positions << a.position;
                input.elements << a.element;
            }
            for (const auto &b : en.bonds)
                input.bonds << std::pair{b.a, b.b};
            input.donors = en.connections;
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                     solveLigandPlacement(Vec::Zero(), "Co",
                                                          {{Vec::UnitX(), 2.0}, {-Vec::UnitX(), 2.0}}, input,
                                                          0.0, false));
        }
        // 3. Pure peptide backbone geometry produces valid bond lengths and planar amide geometry.
        {
            const auto f0 = initialBackboneFrame(Vec::Zero(), false);
            QVERIFY(std::abs((f0.ca - f0.n).norm() - 1.46) < 1e-6);
            QVERIFY(std::abs((f0.c - f0.ca).norm() - 1.52) < 1e-6);
            QVERIFY(std::abs((f0.o - f0.c).norm() - 1.23) < 1e-6);
            const auto f1 = nextBackboneFrame(f0, false);
            QVERIFY(std::abs((f1.n - f0.c).norm() - 1.33) < 1e-6);
            QVERIFY(std::abs((f1.ca - f1.n).norm() - 1.46) < 1e-6);
            const auto fPrev = prevBackboneFrame(f0, false, false);
            QVERIFY(std::abs((f0.n - fPrev.c).norm() - 1.33) < 1e-6);
            const Vec hPos = amideHydrogenPosition(f1.n, f1.ca, f0.c);
            QVERIFY(std::abs((hPos - f1.n).norm() - 1.01) < 1e-6);
            const Vec oxt = oxtPosition(f0.ca, f0.c, f0.o);
            QVERIFY(std::abs((oxt - f0.c).norm() - 1.33) < 1e-6);
        }
    }
    void secondaryStructureAndCartoon() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        // 1. mmCIF _struct_conf (helix, filtering out TURN_P) and _struct_sheet_range parsing + round-trip.
        QString cif =
            "data_CARTOON\n"
            "loop_\n"
            "_entity.id\n_entity.type\n_entity.pdbx_description\n"
            "1 polymer Protein\n"
            "2 polymer DNA\n"
            "3 non-polymer MN\n"
            "4 water water\n"
            "loop_\n"
            "_struct_conf.conf_type_id\n_struct_conf.beg_auth_asym_id\n_struct_conf.beg_auth_seq_id\n"
            "_struct_conf.end_auth_asym_id\n_struct_conf.end_auth_seq_id\n"
            "HELX_P A 1 A 4\n"
            "TURN_P A 5 A 5\n"
            "loop_\n"
            "_struct_sheet_range.beg_auth_asym_id\n_struct_sheet_range.beg_auth_seq_id\n"
            "_struct_sheet_range.end_auth_asym_id\n_struct_sheet_range.end_auth_seq_id\n"
            "A 6 A 7\n"
            "loop_\n"
            "_atom_site.group_PDB\n_atom_site.type_symbol\n_atom_site.auth_atom_id\n"
            "_atom_site.auth_comp_id\n_atom_site.auth_asym_id\n_atom_site.auth_seq_id\n"
            "_atom_site.label_entity_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n";
        // 8-residue protein chain A (4 helix + 1 coil + 2 sheet + 1 coil) with realistic ~3.8 Å Cα spacing.
        double curX = 0.0;
        for (int r = 1; r <= 8; ++r) {
            if (r > 1)
                curX += (r <= 4) ? 1.5 : 3.4;
            const double x = curX;
            const double y = (r <= 4) ? std::sin(r * 1.7) * 2.2 : (r % 2 ? 0.4 : -0.4);
            const double z = (r <= 4) ? std::cos(r * 1.7) * 2.2 : 0.0;
            cif += QString("ATOM N N ALA A %1 1 %2 %3 %4\n")
                       .arg(r)
                       .arg(x - 1.1, 0, 'f', 3)
                       .arg(y, 0, 'f', 3)
                       .arg(z, 0, 'f', 3);
            cif += QString("ATOM C CA ALA A %1 1 %2 %3 %4\n")
                       .arg(r)
                       .arg(x, 0, 'f', 3)
                       .arg(y, 0, 'f', 3)
                       .arg(z, 0, 'f', 3);
            cif += QString("ATOM C C ALA A %1 1 %2 %3 %4\n")
                       .arg(r)
                       .arg(x + 1.1, 0, 'f', 3)
                       .arg(y, 0, 'f', 3)
                       .arg(z, 0, 'f', 3);
            cif += QString("ATOM O O ALA A %1 1 %2 %3 %4\n")
                       .arg(r)
                       .arg(x + 1.1, 0, 'f', 3)
                       .arg(y + (r >= 6 ? (r % 2 ? 1.2 : -1.2) : 0.2), 0, 'f', 3)
                       .arg(z + (r <= 4 ? 1.2 : 0.0), 0, 'f', 3);
        }
        // 2-nucleotide DNA strand B: 5' DA (O5' without P) + 3' DT (P + O3'), plus MN ion + HOH water.
        cif += "ATOM O \"O5'\" DA B 1 2 0.0 15.0 0.0\n"
               "ATOM C \"C4'\" DA B 1 2 1.8 15.0 0.2\n"
               "ATOM C \"C3'\" DA B 1 2 2.5 14.5 0.5\n"
               "ATOM C \"C1'\" DA B 1 2 2.2 13.0 0.0\n"
               "ATOM N N9 DA B 1 2 2.2 11.6 0.0\n"
               "ATOM N N1 DA B 1 2 2.2 8.2 0.0\n"
               "ATOM P P DT B 2 2 5.4 15.0 0.0\n"
               "ATOM C \"C4'\" DT B 2 2 6.8 14.8 0.2\n"
               "ATOM C \"C3'\" DT B 2 2 7.5 14.5 0.4\n"
               "ATOM O \"O3'\" DT B 2 2 10.6 15.0 0.0\n"
               "ATOM C \"C1'\" DT B 2 2 7.2 13.0 0.0\n"
               "ATOM N N1 DT B 2 2 7.2 11.6 0.0\n"
               "ATOM N N3 DT B 2 2 7.2 9.0 0.0\n"
               "HETATM MN MN MN B 100 3 15.0 20.0 0.0\n"
               "HETATM O O HOH B 200 4 20.0 20.0 0.0\n";

        const QString cifPath = temp.filePath("complex.cif");
        writeFile(cifPath, cif.toUtf8());
        const Document doc = importStructure(cifPath);
        QCOMPARE(doc.residues().size(), 12);
        QCOMPARE(doc.residues()[0].secondaryStructure, SecondaryStructure::Helix);
        QCOMPARE(doc.residues()[3].secondaryStructure, SecondaryStructure::Helix);
        QCOMPARE(doc.residues()[4].secondaryStructure, SecondaryStructure::Coil);
        QCOMPARE(doc.residues()[5].secondaryStructure, SecondaryStructure::Sheet);
        QCOMPARE(doc.residues()[6].secondaryStructure, SecondaryStructure::Sheet);
        QCOMPARE(doc.residues()[7].secondaryStructure, SecondaryStructure::Coil);
        QCOMPARE(doc.residues()[8].secondaryStructure, SecondaryStructure::Unknown); // DNA

        // Project JSON round-trip preserves secondaryStructure and omits it for Unknown.
        const QJsonObject json = doc.toJson();
        const auto resArr = json["residues"].toArray();
        QCOMPARE(resArr[0].toObject()["secondary_structure"].toString(), QString("helix"));
        QCOMPARE(resArr[5].toObject()["secondary_structure"].toString(), QString("sheet"));
        QVERIFY(!resArr[8].toObject().contains("secondary_structure"));
        const Document reloaded = Document::fromJson(json);
        QCOMPARE(reloaded.residues()[0].secondaryStructure, SecondaryStructure::Helix);
        QCOMPARE(reloaded.residues()[5].secondaryStructure, SecondaryStructure::Sheet);
        QCOMPARE(reloaded.residues()[8].secondaryStructure, SecondaryStructure::Unknown);

        // 2. Cartoon mesh builds protein (helix, sheet, coil), nucleic acid (backbone + rungs), hides water,
        // keeps Mn2+ ion uncovered, and emits finite unit normals.
        const CartoonMesh mesh = buildCartoon(doc);
        QVERIFY(mesh.hasPolymer);
        QVERIFY(!mesh.vertices.isEmpty());
        QVERIFY(!mesh.triangles.isEmpty());
        bool hasHelixV = false, hasSheetV = false, hasCoilV = false, hasNucleicV = false;
        for (const auto &v : mesh.vertices) {
            QVERIFY(v.position.allFinite());
            QVERIFY(v.normal.allFinite());
            QVERIFY(std::abs(v.normal.norm() - 1.0) < 1e-3);
            if (v.nucleic)
                hasNucleicV = true;
            else if (v.secondary == SecondaryStructure::Helix)
                hasHelixV = true;
            else if (v.secondary == SecondaryStructure::Sheet)
                hasSheetV = true;
            else
                hasCoilV = true;
        }
        QVERIFY(hasHelixV && hasSheetV && hasCoilV && hasNucleicV);
        const AtomId mnId = doc.residues()[10].atoms.value("MN");
        const AtomId waterId = doc.residues()[11].atoms.value("O");
        QVERIFY(!mesh.covered.contains(mnId));
        QVERIFY(mesh.covered.contains(waterId));
        QVERIFY(mesh.nodes[doc.indexOf(doc.residues()[0].atoms.value("CA"))]);
        QVERIFY(mesh.nodes[doc.indexOf(doc.residues()[8].atoms.value("O5'"))]);
        QVERIFY(mesh.nodes[doc.indexOf(doc.residues()[9].atoms.value("P"))]);

        // Hiding all CA atoms of chain A omits the protein ribbon while retaining the DNA cartoon.
        QSet<AtomId> hideA;
        for (int i = 0; i < 8; ++i)
            hideA.insert(doc.residues()[i].atoms.value("CA"));
        const CartoonMesh dnaOnly = buildCartoon(doc, hideA);
        QVERIFY(dnaOnly.hasPolymer);
        QVERIFY(std::all_of(dnaOnly.vertices.begin(), dnaOnly.vertices.end(),
                            [](const CartoonVertex &v) { return v.nucleic; }));

        // 3. PDB HELIX and SHEET parsing.
        const QString pdbSs = "HELIX    1   1 ALA A    1  ALA A    4  1                                   4\n"
                              "SHEET    1   A 2 ALA A   6  ALA A   7  0\n";
        const auto spans = pdbSecondaryStructures(pdbSs);
        QCOMPARE(spans.size(), 2);
        QCOMPARE(spans[0].kind, SecondaryStructure::Helix);
        QCOMPARE(spans[0].beginNumber, 1);
        QCOMPARE(spans[0].endNumber, 4);
        QCOMPARE(spans[1].kind, SecondaryStructure::Sheet);
        QCOMPARE(spans[1].beginNumber, 6);
        QCOMPARE(spans[1].endNumber, 7);

        // 4. Geometry-based Kabsch–Sander DSSP fallback detects an unannotated ideal α-helix.
        Document helixDoc;
        buildPeptide(helixDoc, {"ALA", "ALA", "ALA", "ALA", "ALA", "ALA", "ALA", "ALA"}, "neutral",
                     "neutral");
        for (int i = 0; i < helixDoc.residues().size(); ++i) {
            const ResidueId rid = helixDoc.residues()[i].id;
            if (i > 0)
                setResidueTorsion(helixDoc, rid, "phi", -57.0);
            if (i + 1 < helixDoc.residues().size())
                setResidueTorsion(helixDoc, rid, "psi", -47.0);
        }
        const auto detected = resolveSecondaryStructure(helixDoc);
        int helixCount = 0;
        for (const auto &r : helixDoc.residues())
            if (detected.value(r.id) == SecondaryStructure::Helix)
                ++helixCount;
        QVERIFY2(helixCount >= 4,
                 qPrintable(QString("Expected >=4 helical residues, got %1").arg(helixCount)));

        // Single isolated amino acid produces no cartoon and stays uncovered.
        Document singleAa;
        buildPeptide(singleAa, {"ALA"}, "neutral", "neutral");
        const CartoonMesh singleMesh = buildCartoon(singleAa);
        QVERIFY(!singleMesh.hasPolymer);
        QVERIFY(singleMesh.triangles.isEmpty());
        QVERIFY(singleMesh.covered.isEmpty());
    }
};
QTEST_APPLESS_MAIN(CoreTest)
#include "test_core.moc"
