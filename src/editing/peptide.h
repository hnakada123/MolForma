// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/operations.h"
namespace mf {
QStringList parseSequence(const QString &text);
Residue residue(const Document &d, ResidueId id);
// An amino acid residue: one with the backbone atoms N, CA and C.
bool aminoResidue(const Residue &r);
// A nucleic acid residue: one with a ribose/deoxyribose C1' atom (and not an amino acid).
bool nucleicResidue(const Residue &r);
// A residue of a polymer chain: an amino acid or a nucleotide (C1').
bool polymerResidue(const Residue &r);
// The trace of a backbone display: each chain's polymer residues through their Cα (P of nucleotides,
// else C4'), between residues close enough to follow each other, so that gaps in a structure stay open.
struct BackboneTrace {
    QVector<std::pair<int, int>>
        segments;         // The pieces of the line, by the indices of the atoms at their ends.
    QVector<bool> nodes;  // By atom index: the atoms the line runs through.
    QSet<AtomId> covered; // The other atoms of the polymer residues: the line stands for them.
};
BackboneTrace backboneTrace(const Document &d);
// Whether a residue name is one of water (HOH, WAT, TIP3, …).
bool waterResidue(const QString &code);
ResidueId residueForAtom(const Document &d, AtomId atom);
// The residue of every atom in one (the first residue that holds it) by atom ID.
QHash<AtomId, ResidueId> atomResidues(const Document &d);
// An atom's place in its residue, "GLY 2 · CA" (empty outside residues); atomPlaces gives the
// places of all atoms at once by atom ID, for lists of many atoms.
QString atomPlace(const Document &d, AtomId atom);
QHash<AtomId, QString> atomPlaces(const Document &d);
void updateResidue(Document &d, const Residue &residue); // Replaces the residue with its ID, or adds it.
ResidueId appendResidue(Document &d, const QString &code, ResidueId previous = {},
                        const QString &state = "default", const QString &chirality = "L",
                        const QString &n = "charged", const QString &c = "charged",
                        const Vec &position = Vec::Zero());
ResidueId prependResidue(Document &d, const QString &code, ResidueId following,
                         const QString &state = "default", const QString &chirality = "L",
                         const QString &n = "charged");
// The edits of residues that change the formal charges keep the total charge following them
// (followingCharge): adding a residue at a terminus, building or mutating residues and setting the
// terminal states of a chain. The lower-level appendResidue, prependResidue and setTerminals leave it.
ResidueId addTerminalResidue(Document &d, ResidueId residueId, bool nTerminus, const QString &code,
                             const QString &state, const QString &chirality, const QString &n,
                             const QString &c);
void buildPeptide(Document &d, const QStringList &codes, const QString &n, const QString &c,
                  const QString &chirality = "L", const QString &state = "default");
// Builds the chain of a sequence (buildPeptide) into a document. Beside the atoms it has, the chain starts
// 6 Å beyond their largest x (never left of where buildPeptide puts it); with `replace` it takes the place
// of the structure instead, calculation and execution settings and the project envelope staying, and
// the total charge becomes the chain's formal charge. Returns the atoms added.
AtomIds buildSequence(Document &d, const QStringList &codes, const QString &n, const QString &c,
                      const QString &chirality = "L", const QString &state = "default", bool replace = false);
void setTerminals(Document &d, ResidueId residueId, const QString &n = {}, const QString &c = {});
// Sets the N terminus of the chain of a residue to n and its C terminus to c.
void setChainTerminals(Document &d, ResidueId residueId, const QString &n, const QString &c);
void addCap(Document &d, ResidueId residueId, const QString &kind);
void mutateResidue(Document &d, ResidueId residueId, const QString &code, const QString &state,
                   const QString &chirality);
void deleteResidue(Document &d, ResidueId residueId);
void setResidueTorsion(Document &d, ResidueId residueId, const QString &kind, double angle);
void registerResidue(Document &d, const AtomIds &ids, const QString &code);
QStringList residueDiagnostics(const Document &d, ResidueId residueId);
void repairResidue(Document &d, ResidueId residueId);
void reconnectResidues(Document &d, ResidueId left, ResidueId right);
} // namespace mf
