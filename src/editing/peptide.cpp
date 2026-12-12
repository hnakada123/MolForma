// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/peptide.h"
#include "editing/coordinates.h"
#include "editing/peptide_geometry.h"
#include "foundation/i18n.h"
#include <QRegularExpression>
#include <cmath>

namespace mf {
QStringList parseSequence(const QString &text) {
    const auto &lib = templateLibrary();
    auto s = text.toUpper().trimmed();
    QStringList result;
    const bool three = s.contains('-') || s.contains(' ');
    if (three) {
        for (const auto &c : s.split(QRegularExpression("[-\\s]+"), Qt::SkipEmptyParts)) {
            if (!lib.hasAminoCode(c))
                fail(tr("未知の3文字残基コード: %1").arg(c));
            result << c;
        }
    } else
        for (const auto c : s) {
            const auto code = lib.threeLetterCode(c);
            if (code.isEmpty())
                fail(tr("未知の1文字残基コード: %1").arg(QString(c)));
            result << code;
        }
    if (result.isEmpty())
        fail(tr("配列を入力してください（AGS または Ala-Gly-Ser）。"));
    return result;
}

Residue residue(const Document &d, ResidueId id) {
    if (const auto *r = d.findResidue(id))
        return *r;
    fail(tr("残基を選択してください。"));
}

bool aminoResidue(const Residue &r) {
    return r.atoms.contains("N") && r.atoms.contains("CA") && r.atoms.contains("C");
}

bool nucleicResidue(const Residue &r) {
    return !aminoResidue(r) && r.atoms.contains("C1'");
}

bool polymerResidue(const Residue &r) {
    return aminoResidue(r) || r.atoms.contains("C1'");
}

BackboneTrace backboneTrace(const Document &d) {
    BackboneTrace trace;
    trace.nodes.fill(false, d.atomCount());
    const auto node = [&](const Residue &r) {
        for (const auto *name : {"CA", "P", "C4'"})
            if (r.atoms.contains(name))
                return d.indexOf(r.atoms[name]);
        return -1;
    };
    for (const auto &r : d.residues()) {
        if (!polymerResidue(r))
            continue;
        const int n = node(r);
        for (AtomId id : r.atoms)
            if (d.indexOf(id) != n)
                trace.covered.insert(id);
    }
    for (const auto &chain : d.chains()) {
        int previous = -1;
        for (ResidueId rid : chain.residues) {
            const auto *r = d.findResidue(rid);
            if (!r || !polymerResidue(*r))
                continue;
            const int n = node(*r);
            // Cα–Cα 3.8 Å; P–P of nucleic acids about 7 Å.
            const double reach = n >= 0 && d.atomAt(n).element == "C" && r->atoms.contains("CA") ? 4.3 : 8;
            if (n >= 0 && previous >= 0 &&
                (d.atomAt(n).position - d.atomAt(previous).position).norm() < reach)
                trace.segments.append({previous, n});
            previous = n;
        }
    }
    // A residue on its own is not on the line: it keeps its atom as it is.
    for (const auto &[a, b] : std::as_const(trace.segments))
        trace.nodes[a] = trace.nodes[b] = true;
    return trace;
}

bool waterResidue(const QString &code) {
    static const QSet<QString> waters{"HOH", "WAT", "H2O", "DOD", "D2O", "TIP", "TIP3", "TIP4", "SPC", "SOL"};
    return waters.contains(code);
}

ResidueId residueForAtom(const Document &d, AtomId id) {
    return d.residueOf(id);
}

QHash<AtomId, ResidueId> atomResidues(const Document &d) {
    QHash<AtomId, ResidueId> residues;
    for (const auto &r : d.residues())
        for (AtomId a : r.atoms)
            if (!residues.contains(a))
                residues.insert(a, r.id);
    return residues;
}

QHash<AtomId, QString> atomPlaces(const Document &d) {
    QHash<AtomId, QString> places;
    for (const auto &r : d.residues()) {
        const auto code = QString("%1 %2").arg(r.code).arg(r.number);
        for (auto it = r.atoms.cbegin(); it != r.atoms.cend(); ++it)
            if (!places.contains(it.value()))
                places.insert(it.value(), code + " · " + it.key());
    }
    return places;
}

QString atomPlace(const Document &d, AtomId atom) {
    const ResidueId rid = d.residueOf(atom);
    if (!rid.valid())
        return {};
    const auto r = residue(d, rid);
    for (auto it = r.atoms.cbegin(); it != r.atoms.cend(); ++it)
        if (it.value() == atom)
            return QString("%1 %2 · %3").arg(r.code).arg(r.number).arg(it.key());
    return {};
}

void updateResidue(Document &d, const Residue &r) {
    d.updateResidue(r);
}

static AtomId named(const Residue &r, const QString &name) {
    const AtomId id = r.atoms.value(name);
    if (!id.valid())
        fail(tr("残基に原子 %1 がありません。").arg(name));
    return id;
}

static AtomIds hydrogens(const Document &d, AtomId id) {
    AtomIds out;
    for (AtomId n : d.neighbors(id))
        if (d.atom(n).element == "H")
            out << n;
    return out;
}

static Template aminoTemplate(QString code, QString state, QString chirality) {
    Template t = templateLibrary().findAmino(code, state);
    if (chirality == "D" && code != "GLY") {
        for (auto &a : t.atoms) {
            a.position.z() *= -1;
            a.stereo = a.stereo == "S" ? "R" : a.stereo == "R" ? "S" : "";
        }
    }
    return t;
}

static ResidueId placeAmino(Document &d, const QString &code, const QString &state, const QString &chirality,
                            const QMap<QString, Vec> &targets, const Vec &position, ChainId chain = {},
                            int number = 1) {
    const auto t = aminoTemplate(code, state, chirality);
    QVector<Vec> points;
    points.reserve(t.atoms.size());
    QMap<QString, int> names;
    for (int i = 0; i < t.atoms.size(); ++i) {
        names[t.atoms[i].name] = i;
        points << t.atoms[i].position;
    }
    const auto fitted = fitResiduePoints(points, names, targets, position);
    const auto part = instantiate(d, t, fitted);
    Residue r;
    for (auto it = names.cbegin(); it != names.cend(); ++it)
        r.atoms[it.key()] = part.mapping[it.value()];
    r.code = code;
    r.chain = chain.valid() ? chain : d.createChain();
    r.number = number;
    r.chirality = code == "GLY" ? "" : chirality;
    r.state = state;
    const ResidueId rid = d.addResidue(std::move(r));
    d.appendResidueInChain(d.findResidue(rid)->chain, rid);
    return rid;
}

static AtomId addNamedAtom(Document &d, ResidueId rid, AtomId parent, const QString &name,
                           const QString &symbol, const Vec &pos) {
    auto r = residue(d, rid);
    QString unique = name;
    int i = 1;
    while (r.atoms.contains(unique))
        unique = name + QString::number(++i);
    Atom a;
    a.element = symbol;
    a.name = unique;
    a.position = pos;
    const AtomId id = d.addAtom(std::move(a));
    d.setBond(parent, id, BondKind::Single, BondSource::Explicit);
    d.addAtomToResidue(rid, unique, id);
    if (const PartId pid = d.partOf(parent); pid.valid())
        d.addAtomToPart(pid, id);
    return id;
}

static void addH(Document &d, ResidueId rid, AtomId parent, const QString &name) {
    const Vec direction = freeDirection(d, parent);
    addNamedAtom(d, rid, parent, name, "H",
                 d.atom(parent).position + unit(direction) * (d.atom(parent).element == "N" ? 1.01 : .98));
}

void setTerminals(Document &d, ResidueId rid, const QString &n, const QString &c) {
    if (n == "ACE" || c == "NME") {
        if (n == "ACE")
            addCap(d, rid, "ACE");
        else if (!n.isEmpty())
            setTerminals(d, rid, n, {});
        if (c == "NME")
            addCap(d, rid, "NME");
        else if (!c.isEmpty())
            setTerminals(d, rid, {}, c);
        return;
    }
    auto r = residue(d, rid);
    // Remove the complete cap before rebuilding the free terminal group.
    for (bool nTerminus : {true, false}) {
        if ((nTerminus ? n : c).isEmpty())
            continue;
        const TerminalState kind = nTerminus ? r.nTerminal : r.cTerminal;
        if (kind != TerminalState::Ace && kind != TerminalState::Nme)
            continue;
        const AtomId parent = named(r, kind == TerminalState::Ace ? "N" : "C");
        const QString capCode = kind == TerminalState::Ace ? QStringLiteral("ACE") : QStringLiteral("NME");
        for (AtomId neighbor : d.neighbors(parent)) {
            const ResidueId capId = d.residueOf(neighbor);
            if (!capId.valid() || capId == rid)
                continue;
            const auto cap = residue(d, capId);
            if (cap.code != capCode)
                continue;
            d.removeAtoms(cap.atoms.values());
        }
    }
    if (!n.isEmpty()) {
        const auto state = parseTerminalState(n);
        if (!state || (*state != TerminalState::Neutral && *state != TerminalState::Charged &&
                       *state != TerminalState::Internal))
            fail(tr("N末端状態が不正です。"));
        const AtomId id = named(r, "N");
        int count = *state == TerminalState::Charged ? 3 : *state == TerminalState::Neutral ? 2 : 1;
        if (r.code == "PRO")
            --count;
        auto hs = hydrogens(d, id);
        if (hs.size() > count) {
            AtomIds extra;
            while (hs.size() > count)
                extra << hs.takeLast();
            d.removeAtoms(extra);
        }
        while (hydrogens(d, id).size() < count)
            addH(d, rid, id, "HN" + QString::number(hydrogens(d, id).size() + 1));
        d.updateAtom(id, [&](Atom &a) { a.charge = *state == TerminalState::Charged ? 1 : 0; });
        r = residue(d, rid);
        r.nTerminal = *state;
        d.updateResidue(r);
    }
    if (!c.isEmpty()) {
        const auto state = parseTerminalState(c);
        if (!state || (*state != TerminalState::Neutral && *state != TerminalState::Charged &&
                       *state != TerminalState::Internal))
            fail(tr("C末端状態が不正です。"));
        r = residue(d, rid);
        const AtomId carbon = named(r, "C");
        AtomId oxt = r.atoms.value("OXT");
        if (*state == TerminalState::Internal) {
            if (d.contains(oxt)) {
                auto ids = hydrogens(d, oxt);
                ids << oxt;
                d.removeAtoms(ids);
            }
        } else {
            if (!d.contains(oxt))
                oxt = addNamedAtom(d, rid, carbon, "OXT", "O",
                                   oxtPosition(d.atom(named(r, "CA")).position, d.atom(carbon).position,
                                               d.atom(named(r, "O")).position));
            d.updateAtom(oxt, [&](Atom &a) { a.charge = *state == TerminalState::Charged ? -1 : 0; });
            if (*state == TerminalState::Charged)
                d.removeAtoms(hydrogens(d, oxt));
            else if (hydrogens(d, oxt).isEmpty())
                addH(d, rid, oxt, "HOXT1");
        }
        r = residue(d, rid);
        r.cTerminal = *state;
        d.updateResidue(r);
    }
}

static void orientAmideH(Document &d, ResidueId rid, AtomId carbon) {
    const auto r = residue(d, rid);
    const AtomId nitrogen = named(r, "N");
    const Vec target = amideHydrogenPosition(d.atom(nitrogen).position, d.atom(named(r, "CA")).position,
                                             d.atom(carbon).position);
    for (AtomId id : hydrogens(d, nitrogen)) {
        if (d.atom(id).fixed)
            fail(tr("固定水素を動かせません。"));
        d.setAtomPosition(id, target);
    }
}

void addCap(Document &d, ResidueId rid, const QString &kind) {
    auto r = residue(d, rid);
    const bool ace = kind == "ACE";
    if (!ace && kind != "NME")
        fail(tr("対応するキャップはACEとNMEです。"));
    const TerminalState state = ace ? r.nTerminal : r.cTerminal;
    const TerminalState targetState = ace ? TerminalState::Ace : TerminalState::Nme;
    if (state == targetState)
        return;
    if (state != TerminalState::Neutral && state != TerminalState::Charged)
        fail(tr("空いている末端へキャップを付けてください。"));
    const AtomId parent = named(r, ace ? "N" : "C");
    PlacedPart part;
    if (ace) {
        setTerminals(d, rid, "neutral", {});
        auto hs = hydrogens(d, parent);
        if (hs.isEmpty())
            fail(tr("N末端に置換可能なHがありません。"));
        const AtomId leaving = hs.last();
        if (d.atom(leaving).fixed)
            fail(tr("固定水素にキャップを付けられません。"));
        d.setAtomPosition(leaving,
                          aceLeavingPosition(d.atom(named(r, "C")).position, d.atom(named(r, "CA")).position,
                                             d.atom(parent).position, r.chirality == "D"));
        part = attachPart(d, leaving, findTemplate("substituent:acetyl"));
    } else {
        setTerminals(d, rid, {}, "neutral");
        r = residue(d, rid);
        const AtomId o = named(r, "OXT");
        const Vec direction = unit(d.atom(o).position - d.atom(parent).position);
        auto removed = hydrogens(d, o);
        removed << o;
        d.removeAtoms(removed);
        part = attachSubstituent(d, parent, direction, findTemplate("cap:NME"));
    }
    const AtomId connection = part.connections.first();
    AtomId methyl;
    QMap<QString, AtomId> names;
    int h = 0;
    for (AtomId id : part.atoms) {
        QString atomName;
        if (id == connection)
            atomName = ace ? "C" : "N";
        else if (d.atom(id).element == "C") {
            atomName = "CH3";
            methyl = id;
        } else if (d.atom(id).element == "O") {
            atomName = "O";
        } else
            atomName = "H" + QString::number(++h);
        d.updateAtom(id, [&](Atom &a) { a.name = atomName; });
        names[atomName] = id;
    }
    setDimension(d, {parent, connection}, 1.33);
    if (methyl.valid())
        setDimension(d, {named(r, "CA"), parent, connection, methyl}, 180);
    if (!ace) {
        const Vec n = d.atom(connection).position;
        for (AtomId id : hydrogens(d, connection))
            d.setAtomPosition(
                id, n + 1.01 * unit(-unit(d.atom(parent).position - n) - unit(d.atom(methyl).position - n)));
    } else
        orientAmideH(d, rid, connection); // The N–H left of the amino group, into the new amide plane.
    Residue cap;
    cap.code = kind;
    cap.atoms = names;
    cap.chain = r.chain;
    cap.number = r.number + (ace ? -1 : 1);
    cap.chirality = "";
    cap.nTerminal = cap.cTerminal = TerminalState::Internal;
    const ResidueId capId = d.addResidue(std::move(cap));
    r = residue(d, rid);
    (ace ? r.nTerminal : r.cTerminal) = targetState;
    d.updateResidue(r);
    const auto *chain = d.findChain(r.chain);
    const int at = chain ? int(chain->residues.indexOf(rid)) : -1;
    if (at < 0)
        fail(tr("鎖の残基参照が不正です。"));
    d.insertResidueInChain(r.chain, at + (ace ? 0 : 1), capId);
}

ResidueId appendResidue(Document &d, const QString &code, ResidueId previous, const QString &state,
                        const QString &chirality, const QString &nstate, const QString &cstate,
                        const Vec &position) {
    const bool isD = chirality == "D";
    if (!previous.valid()) {
        const auto frame = initialBackboneFrame(position, isD);
        const ResidueId result =
            placeAmino(d, code, state, chirality,
                       {{"N", frame.n}, {"CA", frame.ca}, {"C", frame.c}, {"O", frame.o}}, position);
        setTerminals(d, result, {}, "internal");
        setTerminals(d, result, nstate, cstate);
        return result;
    }
    const auto prev = residue(d, previous);
    if (prev.cTerminal != TerminalState::Neutral && prev.cTerminal != TerminalState::Charged)
        fail(tr("空いているC末端を選択してください。"));
    const auto frame =
        nextBackboneFrame({Vec::Zero(), d.atom(named(prev, "CA")).position, d.atom(named(prev, "C")).position,
                           d.atom(named(prev, "O")).position},
                          isD);
    const ResidueId result = placeAmino(d, code, state, chirality,
                                        {{"N", frame.n}, {"CA", frame.ca}, {"C", frame.c}, {"O", frame.o}},
                                        Vec::Zero(), prev.chain, prev.number + 1);
    setTerminals(d, previous, {}, "internal");
    setTerminals(d, result, "internal", "internal");
    setTerminals(d, result, {}, cstate);
    d.setBond(named(prev, "C"), named(residue(d, result), "N"), BondKind::Single, BondSource::Explicit);
    orientAmideH(d, result, named(prev, "C"));
    return result;
}

ResidueId prependResidue(Document &d, const QString &code, ResidueId following, const QString &state,
                         const QString &chirality, const QString &nstate) {
    const auto next = residue(d, following);
    if (next.nTerminal != TerminalState::Neutral && next.nTerminal != TerminalState::Charged)
        fail(tr("空いているN末端を選択してください。"));
    const auto frame =
        prevBackboneFrame({d.atom(named(next, "N")).position, d.atom(named(next, "CA")).position,
                           d.atom(named(next, "C")).position, Vec::Zero()},
                          next.chirality == "D", chirality == "D");
    const ResidueId rid = placeAmino(d, code, state, chirality,
                                     {{"N", frame.n}, {"CA", frame.ca}, {"C", frame.c}, {"O", frame.o}},
                                     Vec::Zero(), next.chain, next.number - 1);
    if (const auto *chain = d.findChain(next.chain)) {
        auto seq = chain->residues;
        seq.removeAll(rid);
        seq.prepend(rid);
        d.setChainResidues(next.chain, seq);
    }
    setTerminals(d, rid, nstate, "internal");
    setTerminals(d, following, "internal", {});
    d.setBond(named(residue(d, rid), "C"), named(next, "N"), BondKind::Single, BondSource::Explicit);
    orientAmideH(d, following, named(residue(d, rid), "C"));
    return rid;
}

ResidueId addTerminalResidue(Document &d, ResidueId rid, bool nTerminus, const QString &code,
                             const QString &state, const QString &chirality, const QString &n,
                             const QString &c) {
    ResidueId added;
    followingCharge(d, [&] {
        added = nTerminus ? prependResidue(d, code, rid, state, chirality, n)
                          : appendResidue(d, code, rid, state, chirality, n, c);
    });
    return added;
}

void buildPeptide(Document &d, const QStringList &codes, const QString &n, const QString &c,
                  const QString &chirality, const QString &state) {
    if (codes.isEmpty() || codes.size() > 1000)
        fail(tr("配列長は1〜1000残基にしてください。"));
    const QString nt = n == "ACE" ? "neutral" : n, ct = c == "NME" ? "neutral" : c;
    followingCharge(d, [&] {
        ResidueId first, prev;
        if (codes.size() == 1) {
            first = prev = placeAmino(d, codes.first(), state, chirality, {}, Vec::Zero());
            setTerminals(d, prev, nt, ct);
        } else {
            for (const auto &code : codes) {
                prev = appendResidue(d, code, prev, state, chirality, nt, ct);
                if (!first.valid())
                    first = prev;
            }
        }
        if (n == "ACE")
            addCap(d, first, "ACE");
        if (c == "NME")
            addCap(d, prev, "NME");
    });
}

AtomIds buildSequence(Document &d, const QStringList &codes, const QString &n, const QString &c,
                      const QString &chirality, const QString &state, bool replace) {
    if (replace) // Keep calculation/execution settings and the project envelope.
        replaceCoordinateStructure(d, Document());
    QSet<AtomId> before;
    double shift = 0;
    for (const auto &a : d.atoms()) {
        before.insert(a.id);
        shift = std::max(shift, a.position.x() + 6);
    }
    buildPeptide(d, codes, n, c, chirality, state);
    AtomIds added;
    for (const auto &a : d.atoms())
        if (!before.contains(a.id))
            added << a.id;
    if (!before.isEmpty())
        transform(d, added, Mat::Identity(), Vec(shift, 0, 0));
    if (replace)
        d.setCharge(d.formalCharge());
    return added;
}

void setChainTerminals(Document &d, ResidueId rid, const QString &n, const QString &c) {
    const auto *chain = d.findChain(residue(d, rid).chain);
    if (!chain || chain->residues.isEmpty())
        fail(tr("鎖情報がありません。"));
    const ResidueId first = chain->residues.first(), last = chain->residues.last();
    followingCharge(d, [&] {
        setTerminals(d, first, n, {});
        setTerminals(d, last, {}, c);
    });
}

static void replaceResidue(Document &d, ResidueId rid, const QString &code, const QString &state,
                           const QString &chirality) {
    const auto old = residue(d, rid);
    const auto oldIds = old.atoms.values();
    for (AtomId id : oldIds)
        if (d.atom(id).fixed)
            fail(tr("固定原子を削除できません。"));
    QMap<QString, Vec> targets;
    for (const auto *name : {"N", "CA", "C", "O"})
        targets[name] = d.atom(named(old, name)).position;

    // Build replacement residue in a scratch Document so we can preserve existing atom IDs cleanly.
    Document scratch;
    const ResidueId fresh = placeAmino(scratch, code, state, chirality, targets, Vec::Zero());
    const QString nTerm =
        old.nTerminal == TerminalState::Ace ? QStringLiteral("internal") : terminalStateName(old.nTerminal);
    const QString cTerm =
        old.cTerminal == TerminalState::Nme ? QStringLiteral("internal") : terminalStateName(old.cTerminal);
    setTerminals(scratch, fresh, nTerm, cTerm);
    const auto replacement = residue(scratch, fresh);

    // Check that no external bond attaches to a side-chain atom that disappears.
    const QSet<AtomId> oldSet(oldIds.begin(), oldIds.end());
    QSet<AtomId> keptOld;
    for (auto it = replacement.atoms.cbegin(); it != replacement.atoms.cend(); ++it)
        if (old.atoms.contains(it.key()))
            keptOld.insert(old.atoms.value(it.key()));
    for (const auto &b : d.bonds())
        if (oldSet.contains(b.a) != oldSet.contains(b.b)) {
            const AtomId inside = oldSet.contains(b.a) ? b.a : b.b;
            if (!keptOld.contains(inside))
                fail(tr("置換で失われる側鎖に外部結合があります。"));
        }

    // Remove obsolete atoms from the old residue; kept atoms stay with their AtomId and external UUID.
    AtomIds lost;
    for (AtomId id : oldIds)
        if (!keptOld.contains(id))
            lost << id;
    d.removeAtoms(lost);

    // Clear internal bonds among kept atoms before applying the replacement residue's bonds.
    QVector<std::pair<AtomId, AtomId>> internalBonds;
    for (const auto &b : d.bonds())
        if (keptOld.contains(b.a) && keptOld.contains(b.b))
            internalBonds.append({b.a, b.b});
    for (const auto &[a, b] : internalBonds)
        d.removeBond(a, b);

    // Update kept atoms in-place (preserving their AtomId & external UUID) and add new atoms.
    QHash<AtomId, AtomId> scratchToDoc;
    QMap<QString, AtomId> newNames;
    AtomIds newPartAtoms;
    for (const auto &sa : scratch.atoms()) {
        if (old.atoms.contains(sa.name) && replacement.atoms.value(sa.name) == sa.id) {
            const AtomId existingId = old.atoms.value(sa.name);
            d.replaceAtom(existingId, sa);
            scratchToDoc.insert(sa.id, existingId);
            newPartAtoms << existingId;
        } else {
            const AtomId addedId = d.addAtom(sa);
            scratchToDoc.insert(sa.id, addedId);
            newPartAtoms << addedId;
        }
    }
    for (auto it = replacement.atoms.cbegin(); it != replacement.atoms.cend(); ++it)
        newNames.insert(it.key(), scratchToDoc.value(it.value()));
    for (const auto &b : scratch.bonds()) {
        const AtomId da = scratchToDoc.value(b.a), db = scratchToDoc.value(b.b);
        d.setBond(da, db, b.kind, b.source);
        if (!b.stereo.isEmpty())
            d.setBondStereo(da, db, b.stereo);
    }

    // Detach old residue's atoms from previous parts and register the replacement part.
    const auto partSnapshot = d.parts();
    for (const auto &p : partSnapshot)
        d.removeAtomsFromPart(p.id, oldSet);
    d.pruneEmptyParts();
    if (!scratch.parts().isEmpty()) {
        Part freshPart = scratch.parts().first();
        freshPart.atoms = newPartAtoms;
        for (AtomId &c : freshPart.connections)
            c = scratchToDoc.value(c);
        d.addPart(std::move(freshPart));
    }

    // Replace residue metadata in place on the same ResidueId & chain.
    Residue updated = replacement;
    updated.id = rid;
    updated.atoms = newNames;
    updated.chain = old.chain;
    updated.number = old.number;
    updated.insertionCode = old.insertionCode;
    updated.nTerminal = old.nTerminal;
    updated.cTerminal = old.cTerminal;
    d.updateResidue(updated);

    // Inside a chain the amide hydrogen goes into the peptide plane, as when a residue is added: the
    // template's is one of a free amino group and may point at the previous residue's carbonyl.
    const AtomId nitrogen = named(residue(d, rid), "N");
    for (AtomId neighbor : d.neighbors(nitrogen))
        if (d.atom(neighbor).element == "C" && d.residueOf(neighbor) != rid) {
            orientAmideH(d, rid, neighbor);
            break;
        }
}

void mutateResidue(Document &d, ResidueId rid, const QString &code, const QString &state,
                   const QString &chirality) {
    followingCharge(d, [&] { replaceResidue(d, rid, code, state, chirality); });
}

void deleteResidue(Document &d, ResidueId rid) {
    auto r = residue(d, rid);
    if (r.code == "ACE" || r.code == "NME") {
        const bool ace = r.code == "ACE";
        const AtomId connection = named(r, ace ? "C" : "N");
        for (AtomId neighbor : d.neighbors(connection)) {
            const ResidueId parent = d.residueOf(neighbor);
            if (parent.valid() && parent != rid) {
                setTerminals(d, parent, ace ? "neutral" : "", ace ? "" : "neutral");
                return;
            }
        }
    }
    if (r.nTerminal == TerminalState::Ace)
        setTerminals(d, rid, "neutral", {});
    if (r.cTerminal == TerminalState::Nme)
        setTerminals(d, rid, {}, "neutral");
    r = residue(d, rid);
    const ChainId chainId = r.chain;
    const auto *chain = d.findChain(chainId);
    const ResidueIds sequence = chain ? chain->residues : ResidueIds{};
    const int index = int(sequence.indexOf(rid));
    if (chainId.valid() && index < 0)
        fail(tr("鎖の残基参照が不正です。"));
    d.removeAtoms(r.atoms.values());
    if (index > 0)
        setTerminals(d, sequence[index - 1], {}, "neutral");
    if (index + 1 < sequence.size()) {
        // After removeAtoms(r), sequence[index] was already removed from chainId;
        // sequence[0..index-1] are left in chainId, and sequence[index+1..] become a new chain.
        if (index > 0)
            d.splitChainAfter(chainId, index - 1);
        setTerminals(d, sequence[index + 1], "neutral", {});
    }
}

void setResidueTorsion(Document &d, ResidueId rid, const QString &kind, double angle) {
    const auto r = residue(d, rid);
    const auto *chain = d.findChain(r.chain);
    const ResidueIds seq = chain ? chain->residues : ResidueIds{};
    const int i = int(seq.indexOf(rid));
    if (r.chain.valid() && i < 0)
        fail(tr("鎖の残基参照が不正です。"));
    AtomIds ids;
    if (kind == "phi") {
        if (i <= 0)
            fail(tr("N末端にphiは定義できません。"));
        ids = {named(residue(d, seq[i - 1]), "C"), named(r, "N"), named(r, "CA"), named(r, "C")};
    } else if (kind == "psi" || kind == "omega") {
        if (i + 1 >= seq.size())
            fail(tr("C末端にこの二面角は定義できません。"));
        const auto next = residue(d, seq[i + 1]);
        ids = kind == "psi" ? AtomIds{named(r, "N"), named(r, "CA"), named(r, "C"), named(next, "N")}
                            : AtomIds{named(r, "CA"), named(r, "C"), named(next, "N"), named(next, "CA")};
    } else {
        QStringList names{"N", "CA", "CB"};
        const auto &map = r.atoms;
        for (const auto &candidates :
             {QStringList{"CG", "CG1", "OG", "OG1", "SG"}, QStringList{"CD", "CD1", "OD1", "ND1", "SD"},
              QStringList{"CE", "CE1", "NE"}, QStringList{"NZ", "CZ"}, QStringList{"NH1"}}) {
            for (const auto &name : candidates)
                if (map.contains(name)) {
                    names << name;
                    break;
                }
        }
        bool ok = false;
        const int chi = kind.mid(3).toInt(&ok);
        if (!ok || chi < 1 || chi + 3 > names.size())
            fail(tr("この残基に指定のchi二面角はありません。"));
        for (const auto &name : names.mid(chi - 1, 4))
            ids << named(r, name);
    }
    setDimension(d, ids, angle);
}

void registerResidue(Document &d, const AtomIds &ids, const QString &code) {
    if (ids.isEmpty())
        fail(tr("残基の原子を選択してください。"));
    Residue r;
    for (AtomId id : ids) {
        const auto &a = d.atom(id);
        const QString name = a.name.isEmpty() ? a.element + QString::number(d.indexOf(id) + 1) : a.name;
        if (r.atoms.contains(name))
            fail(tr("原子名が重複しています。"));
        r.atoms[name] = id;
    }
    r.code = code;
    r.chain = d.createChain();
    r.number = 1;
    r.matched = false;
    const ChainId chain = r.chain;
    const ResidueId rid = d.addResidue(std::move(r));
    d.setChainResidues(chain, {rid});
}

void reconnectResidues(Document &d, ResidueId left, ResidueId right) {
    const auto a = residue(d, left), b = residue(d, right);
    if (a.chain == b.chain || a.cTerminal == TerminalState::Internal ||
        b.nTerminal == TerminalState::Internal)
        fail(tr("異なる鎖の空いたC末端、N末端を選んでください。"));
    const double distance = (d.atom(named(a, "C")).position - d.atom(named(b, "N")).position).norm();
    if (distance < 1.1 || distance > 1.7)
        fail(tr("C–N距離が %1 Å です。1.1〜1.7 Åに整えてから連結してください（C末端のCとN末端のNを順に選び、"
                "距離に 1.33 を入れて「寸法を適用」すると、別々の鎖なので後に選んだ側の鎖が動きます）。")
                 .arg(distance, 0, 'f', 2));
    setTerminals(d, left, {}, "internal");
    setTerminals(d, right, "internal", {});
    d.setBond(named(a, "C"), named(b, "N"), BondKind::Single, BondSource::Explicit);
    d.mergeChains(a.chain, b.chain);
    orientAmideH(d, right, named(a, "C"));
}

QStringList residueDiagnostics(const Document &d, ResidueId rid) {
    const auto r = residue(d, rid);
    QStringList result;
    Template t;
    try {
        t = aminoTemplate(r.code, r.state, r.chirality);
    } catch (const std::exception &) {
        return {tr("テンプレートがない残基です。手動で確認してください。")};
    }
    const auto &names = r.atoms;
    for (const auto &a : t.atoms) {
        if (a.element == "H" || (a.name == "OXT" && r.cTerminal == TerminalState::Internal))
            continue;
        if (!names.contains(a.name) || !d.contains(names[a.name]))
            result << tr("欠損原子: %1").arg(a.name);
        else if (d.atom(names[a.name]).element != a.element)
            result << tr("原子名と元素が一致しません: %1").arg(a.name);
    }
    for (const auto *name : {"N", "CA", "C"})
        if (!names.contains(name))
            result << tr("主鎖%1がないため自動補完できません。").arg(name);
    if (result.isEmpty())
        result << tr("主鎖・側鎖の重原子が揃っています。末端状態・水素・電荷を確認してください。");
    return result;
}

void repairResidue(Document &d, ResidueId rid) {
    auto r = residue(d, rid);
    QMap<QString, Vec> targets;
    for (const auto *name : {"N", "CA", "C"})
        targets[name] = d.atom(named(r, name)).position;
    if (r.atoms.contains("O"))
        targets["O"] = d.atom(named(r, "O")).position;
    Document temp;
    const ResidueId fresh = placeAmino(temp, r.code, r.state, r.chirality, targets, Vec::Zero());
    const QString nTerm =
        r.nTerminal == TerminalState::Ace ? QStringLiteral("internal") : terminalStateName(r.nTerminal);
    const QString cTerm =
        r.cTerminal == TerminalState::Nme ? QStringLiteral("internal") : terminalStateName(r.cTerminal);
    setTerminals(temp, fresh, nTerm, cTerm);
    QHash<AtomId, AtomId> mapping;
    AtomIds heavy;
    for (const auto &a : temp.atoms())
        if (a.element != "H") {
            const AtomId old = r.atoms.value(a.name);
            if (d.contains(old)) {
                if (d.atom(old).element != a.element)
                    fail(tr("原子名と元素の不一致を先に修正してください: %1").arg(a.name));
                mapping[a.id] = old;
            } else {
                const AtomId added = d.addAtom(a);
                r.atoms[a.name] = added;
                mapping[a.id] = added;
            }
            heavy << mapping[a.id];
        }
    for (const auto &b : temp.bonds())
        if (mapping.contains(b.a) && mapping.contains(b.b))
            d.setBond(mapping[b.a], mapping[b.b], b.kind, b.source);
    r.matched = true;
    r.modified = false;
    d.updateResidue(r);
    completeHydrogens(d, heavy);
}
} // namespace mf
