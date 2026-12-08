// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/library.h"
#include "model/geometry.h"
namespace mf {
// Runs edit on d. A total charge that equals the structure's expected charge (expectedCharge: the
// formal charges, with the oxidation states of coordination centers) before the edit follows that
// charge after it; a total charge set to anything else stays. Deleting atoms, inserting fragments and
// the edits of coordination and residues keep the total charge in step so; the edits of single atoms
// (attributes, elements, bonds) leave it.
template <class Edit> void followingCharge(Document &d, Edit &&edit) {
    const bool follows = d.charge() == d.expectedCharge();
    edit();
    if (follows)
        d.setCharge(d.expectedCharge());
}
Vec freeDirection(const Document &d, AtomId id);
void completeHydrogens(Document &d, const AtomIds &selection = {});
// Changes a bond (kind: "single", "double", "triple", "aromatic", "dative", or "none" to remove).
// Hydrogen adjustment is explicit; callers apply this to an EditorSession copy so failed valence
// checks leave the document intact.
void changeBond(Document &d, AtomId a, AtomId b, const QString &kind, bool hydrogen = false);
struct AtomDeletionOptions {
    bool includeAttachedHydrogens = false;
    bool capCutBonds = false;
};
// Removes the selected atoms and their references; the total charge follows (followingCharge).
// Optional hydrogen handling is explicit, independent of GUI preferences.
// Call on an editor-session copy, like other editing operations; fixed atoms cannot be removed.
void deleteAtoms(Document &d, const AtomIds &ids, AtomDeletionOptions options = {});
AtomId addAtom(Document &d, const QString &symbol, const Vec &position, AtomId anchor = {},
               BondKind kind = BondKind::Single, bool hydrogen = true);
// Inserts a new atom into the bond a–b at covalent bond lengths, moving the smaller side outward.
AtomId insertAtom(Document &d, AtomId a, AtomId b, const QString &symbol, bool hydrogen = true);
void replaceElement(Document &d, const AtomIds &ids, const QString &symbol, bool hydrogen);
PlacedPart attachPart(Document &d, AtomId anchor, const Template &t, double twist = 0);
// Attaches a single-connection substituent/cap template directly onto `parent` along `direction`
// without requiring a leaving placeholder atom in the document.
PlacedPart attachSubstituent(Document &d, AtomId parent, const Vec &direction, const Template &t,
                             BondKind bondKind = BondKind::Single, double twist = 0);
PlacedPart replacePart(Document &d, AtomIds ids, const Template &t, double twist = 0);
AtomIds duplicate(Document &d, const AtomIds &ids, const Vec &offset);
// A mirror image of whole molecules as a copy beside them: duplicated 6 Å along +X, the copy then
// reflected through the plane normal to `axis` that passes through its center (aboutOrigin: through the
// origin). Returns the atoms added.
AtomIds mirrorCopy(Document &d, const AtomIds &ids, int axis, bool aboutOrigin = false);
// Reorders the atoms; atoms that rank alike keep their order. mode "element": by atomic number;
// "residue": in the order of the residues and of the atoms in each, atoms outside residues last;
// "selected": the atoms of `selected` first. Only the order changes: IDs and references stay.
void sortAtoms(Document &d, const QString &mode, const AtomIds &selected = {});
// Adds another molecule (SMILES, structure file) beside the current one, 3 Å beyond it along +X.
// Atoms, bonds, residues, parts and coordination centers are merged; point charges and settings of
// the fragment are not; the total charge follows (followingCharge).
AtomIds insertFragment(Document &d, const Document &fragment);
// Reflects whole molecules through the plane normal to `axis` that passes through `origin`.
void mirror(Document &d, const AtomIds &ids, int axis, const Vec &origin = Vec::Zero());
void invertCenter(Document &d, AtomId id);
void switchEZ(Document &d, const AtomIds &ids);
void waterToCharges(Document &d, const AtomIds &ids);
// External point charges (Å, e), entered by hand.
PointChargeId addPointCharge(Document &d, const Vec &position, double charge);
void setPointCharge(Document &d, PointChargeId id, const Vec &position, double charge);
void removePointCharge(Document &d, PointChargeId id);
QString structureReport(const Document &d);
} // namespace mf
