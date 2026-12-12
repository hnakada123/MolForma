// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "foundation/error.h"
#include "model/elements.h"
#include "model/ids.h"
#include <Eigen/Core>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>

namespace mf {
using Vec = Eigen::Vector3d;
using Mat = Eigen::Matrix3d;
using Ids = QStringList;
QString newId();
Vec vectorFromJson(const QJsonValue &value);
QJsonArray vectorToJson(const Vec &v);
Ids idsFromJson(const QJsonValue &value);
QJsonArray idsToJson(const Ids &ids);

struct Atom {
    AtomId id;
    QString element = "C", name, stereo;
    Vec position = Vec::Zero();
    int charge = 0, radical = 0, isotope = 0;
    double mass = 0;
    bool ghost = false, fixed = false, automaticH = false;
    QJsonObject extra;
    bool operator==(const Atom &) const = default;
};

struct Bond {
    AtomId a, b;
    BondKind kind = BondKind::Single;
    QString stereo;
    BondSource source = BondSource::Explicit;
    double order() const {
        return bondKindOrder(kind);
    }
    bool operator==(const Bond &) const = default;
};

// A residue of a peptide chain. Its atoms are named as in PDB files ("CA").
struct Residue {
    ResidueId id;
    QString code;
    ChainId chain;
    QMap<QString, AtomId> atoms; // Atom IDs by atom name.
    int number = 0;
    QString insertionCode, chirality = "L", state = "default";
    TerminalState nTerminal = TerminalState::Neutral;
    TerminalState cTerminal = TerminalState::Neutral;
    SecondaryStructure secondaryStructure = SecondaryStructure::Unknown;
    bool matched = true, modified = false;
    QJsonObject metadata, extra; // extra: fields MolForma does not know, kept on round trips.
    bool operator==(const Residue &) const = default;
};

struct Chain {
    ChainId id;
    ResidueIds residues; // Residue IDs of this chain, from the N to the C terminus.
    bool operator==(const Chain &) const = default;
};

// The atoms placed from a template (skeleton, substituent, ligand, amino acid, user part).
struct Part {
    PartId id;
    QString templateId;
    QString nameJa, nameEn;
    TemplateCategory category = TemplateCategory::Skeleton;
    AtomIds atoms;
    AtomIds connections;            // Single-atom connection / donor anchors.
    QVector<AtomIds> hapto;         // Eta-coordinating atom groups (each size >= 2).
    double twist = 0;               // Ligand placement twist (degrees).
    bool fitted = false;            // Ligand fitted with a known metal frame or >=3 anchors.
    QJsonObject customTemplateJson; // Serialized custom template for "my:" user parts.
    QJsonObject metadata, extra;    // Non-coordination metadata and unknown fields kept on round trips.
    bool operator==(const Part &) const = default;
};

struct CoordinationSite {
    Vec direction = Vec::UnitZ();
    double distance = 0;
    PartId part;    // Invalid when unoccupied.
    AtomIds donors; // Empty when unoccupied; 1 atom for a normal donor, >=2 for an eta group.
    QJsonObject extra;
    bool occupied() const noexcept {
        return !donors.isEmpty();
    }
    AtomId primaryDonor() const noexcept {
        return donors.isEmpty() ? AtomId{} : donors.first();
    }
    bool operator==(const CoordinationSite &) const = default;
};

struct Center {
    AtomId atom;
    QString geometry;
    int oxidation = 0;
    QVector<CoordinationSite> sites;
    QJsonObject extra;
    bool operator==(const Center &) const = default;
};

// Derived placement of a ligand part on its coordination center (computed from Center::sites).
struct LigandPlacement {
    AtomId center;
    QVector<int> sites; // Site indices ordered to match Part::connections followed by Part::hapto.
    bool operator==(const LigandPlacement &) const = default;
};

// An external point charge (Å, e).
struct PointCharge {
    PointChargeId id;
    Vec position = Vec::Zero();
    double charge = 0;
    QString source = "manual", sourceUnit = "angstrom"; // "manual", "TIP3P", "site", ...
    QJsonObject extra;
    bool operator==(const PointCharge &) const = default;
};

struct BondKey {
    AtomId a, b; // Always normalized: a.value < b.value
    bool operator==(const BondKey &) const noexcept = default;
};
inline size_t qHash(BondKey key, size_t seed = 0) noexcept {
    return qHashMulti(seed, key.a.value, key.b.value);
}

class Document {
  public:
    Document();
    bool operator==(const Document &other) const;

    // --- Read-only collection views (O(1)) ---
    const QVector<Atom> &atoms() const noexcept {
        return m_atoms;
    }
    int atomCount() const noexcept {
        return int(m_atoms.size());
    }
    bool isEmpty() const noexcept {
        return m_atoms.isEmpty();
    }
    const QVector<Bond> &bonds() const noexcept {
        return m_bonds;
    }
    const QVector<Residue> &residues() const noexcept {
        return m_residues;
    }
    const QVector<Chain> &chains() const noexcept {
        return m_chains;
    }
    const QVector<Part> &parts() const noexcept {
        return m_parts;
    }
    const QVector<Center> &centers() const noexcept {
        return m_centers;
    }
    const QVector<PointCharge> &pointCharges() const noexcept {
        return m_pointCharges;
    }
    int charge() const noexcept {
        return m_charge;
    }
    int multiplicity() const noexcept {
        return m_multiplicity;
    }
    const QJsonObject &data() const noexcept {
        return m_data;
    }
    const QJsonObject &envelope() const noexcept {
        return m_envelope;
    }

    // --- O(1) indexed queries ---
    bool contains(AtomId id) const;
    int indexOf(AtomId id) const;
    // Indices of these atoms in the same order; fails for an unknown atom.
    QVector<int> indicesOf(const AtomIds &ids) const;
    const Atom &atom(AtomId id) const;
    const Atom &atomAt(int index) const {
        return m_atoms[index];
    }
    AtomIds atomIds() const;

    const Bond *bond(AtomId a, AtomId b) const;
    std::span<const int> bondIndicesAt(int atomIndex) const;
    AtomIds neighbors(AtomId id, bool includeDative = true) const;
    AtomIds component(AtomId root, AtomId cutA = {}, AtomId cutB = {}) const;
    AtomIds bondSide(AtomId fixed, AtomId moving) const;

    const Residue *findResidue(ResidueId id) const;
    ResidueId residueOf(AtomId atom) const;
    const Chain *findChain(ChainId id) const;
    const Part *findPart(PartId id) const;
    PartId partOf(AtomId atom) const;
    const Center *findCenter(AtomId atom) const;
    const PointCharge *findPointCharge(PointChargeId id) const;
    std::optional<LigandPlacement> ligandPlacement(PartId part) const;
    int ligandSiteCount(PartId part) const;

    // --- Invariant-preserving mutators (all internal indices stay synchronized) ---
    AtomId addAtom(Atom spec, const QString &externalId = {});
    void setAtomPosition(AtomId id, const Vec &position);
    void setAtomPositionAt(int index, const Vec &position);
    void updateAtom(AtomId id, const std::function<void(Atom &)> &fn);
    void updateAtomAt(int index, const std::function<void(Atom &)> &fn);
    // Replaces atom properties in-place while preserving its AtomId and external UUID.
    void replaceAtom(AtomId id, Atom replacement);
    // Reorders atoms by a permutation `order` (new atoms[i] = old atoms[order[i]]).
    void reorderAtoms(const QVector<int> &order);
    // Removes atoms and every reference to them: bonds, residues, parts, chains, coordination
    // centers and their sites, and NWChem atom references in data["nwchem"].
    void removeAtoms(const AtomIds &ids);

    void setBond(AtomId a, AtomId b, BondKind kind, BondSource source = BondSource::Explicit);
    void setBondStereo(AtomId a, AtomId b, const QString &stereo);
    void removeBond(AtomId a, AtomId b);
    void clearBonds();
    // Single bonds by distance and covalent radii (bond_inference.cpp): between the atoms that
    // bondDistance holds for, at most 16 to an atom, none to ghosts.
    void inferBonds();

    ChainId createChain(const QString &externalId = {});
    ResidueId addResidue(Residue spec, const QString &externalId = {});
    void updateResidue(const Residue &residue);
    void addAtomToResidue(ResidueId rid, const QString &atomName, AtomId atom);
    void insertResidueInChain(ChainId chain, int position, ResidueId rid);
    void prependResidueInChain(ChainId chain, ResidueId rid);
    void appendResidueInChain(ChainId chain, ResidueId rid);
    void setChainResidues(ChainId chain, const ResidueIds &residues);
    void mergeChains(ChainId into, ChainId from);
    ChainId splitChainAfter(ChainId chain, int residueIndex);
    void removeResidue(ResidueId rid);
    void clearResiduesAndChains();
    void replaceResiduesAndChains(QVector<Residue> residues, QVector<Chain> chains);

    PartId addPart(Part spec, const QString &externalId = {});
    void addAtomToPart(PartId pid, AtomId atom);
    void removeAtomsFromPart(PartId pid, const QSet<AtomId> &atoms);
    void setPartPlacementMeta(PartId pid, double twist, bool fitted);
    void setPartAnchors(PartId pid, const AtomIds &connections, const QVector<AtomIds> &hapto);
    void pruneEmptyParts();

    void setCenter(Center center);
    void occupySite(AtomId centerAtom, int siteIndex, PartId part, const AtomIds &donors);
    void clearSite(AtomId centerAtom, int siteIndex);
    void clearPartSites(AtomId centerAtom, PartId part);
    void setSiteGeometry(AtomId centerAtom, int siteIndex, const Vec &direction, double distance);

    PointChargeId addPointCharge(PointCharge spec, const QString &externalId = {});
    void setPointCharge(PointChargeId id, const Vec &position, double charge);
    void setPointChargePositionAt(int index, const Vec &position);
    void removePointCharge(PointChargeId id);
    void setPointCharges(const QVector<PointCharge> &charges);

    void setCharge(int charge) noexcept {
        m_charge = charge;
    }
    void setMultiplicity(int multiplicity) noexcept {
        m_multiplicity = multiplicity;
    }
    void setData(QJsonObject data);
    void setDataEntry(const QString &key, const QJsonValue &value);
    void removeDataEntry(const QString &key);
    void setEnvelope(QJsonObject envelope);
    void setEnvelopeEntry(const QString &key, const QJsonValue &value);

    // Replaces atoms, bonds, residues, chains, parts and centers from `source`, removing old atom
    // references from data["nwchem"] and keeping calculation/execution settings and envelope.
    void replaceStructure(const Document &source);

    // --- Boundary UUID codec (for JSON persistence, MCP, and Phase-1 data["nwchem"] bridge) ---
    QString externalId(AtomId id) const;
    QString externalId(ResidueId id) const;
    QString externalId(PartId id) const;
    QString externalId(ChainId id) const;
    QString externalId(PointChargeId id) const;
    Ids externalIds(const AtomIds &ids) const;

    AtomId resolveAtom(QStringView external) const;
    ResidueId resolveResidue(QStringView external) const;
    PartId resolvePart(QStringView external) const;
    ChainId resolveChain(QStringView external) const;
    PointChargeId resolvePointCharge(QStringView external) const;
    AtomIds resolveAtoms(const Ids &externals) const;

    // Renames external string IDs (old -> new) across atoms, residues, parts, chains, point charges,
    // and data["nwchem"] references.
    void renameExternalIds(const QHash<QString, QString> &renamed);

    // --- Validation, summaries, and serialization ---
    QStringList validate() const;
    QString formula() const;
    int formalCharge() const;
    // Total charge suggested by formal charges with coordination center oxidation states.
    int expectedCharge() const;
    bool hasCenters() const;
    QJsonObject toJson() const;
    static Document fromJson(const QJsonObject &o, int schemaVersion = 2);
    QJsonObject project() const;
    static Document fromProject(const QJsonObject &o);
    // The XYZ dialect (xyz.cpp): reading infers the bonds.
    QString xyz() const;
    static Document fromXyz(const QString &text);

  private:
    static constexpr uint8_t AtomTag = 1;
    static constexpr uint8_t ResidueTag = 2;
    static constexpr uint8_t PartTag = 3;
    static constexpr uint8_t ChainTag = 4;
    static constexpr uint8_t PointChargeTag = 5;

    QVector<Atom> m_atoms;
    QVector<Bond> m_bonds;
    QVector<Residue> m_residues;
    QVector<Chain> m_chains;
    QVector<Part> m_parts;
    QVector<Center> m_centers;
    QVector<PointCharge> m_pointCharges;
    int m_charge = 0;
    int m_multiplicity = 1;
    QJsonObject m_data;
    QJsonObject m_envelope;

    // Incremental O(1) indices.
    QHash<AtomId, int> m_atomIndex;
    QHash<BondKey, int> m_bondIndex;
    QVector<QVector<int>> m_atomBonds;
    QHash<ResidueId, int> m_residueIndex;
    QHash<AtomId, ResidueId> m_atomResidue;
    QHash<ChainId, int> m_chainIndex;
    QHash<PartId, int> m_partIndex;
    QHash<AtomId, PartId> m_atomPart;
    QHash<AtomId, int> m_centerIndex;
    QHash<PointChargeId, int> m_pointChargeIndex;

    // Boundary UUID codec: deterministic native IDs from m_namespaceSeed, plus sparse tables
    // for imported legacy/custom string IDs.
    uint64_t m_namespaceSeed = 0;
    uint64_t m_nextHandle = 1;
    QHash<AtomId, QString> m_atomExternal;
    QHash<QString, AtomId> m_atomByExternal;
    QHash<ResidueId, QString> m_residueExternal;
    QHash<QString, ResidueId> m_residueByExternal;
    QHash<PartId, QString> m_partExternal;
    QHash<QString, PartId> m_partByExternal;
    QHash<ChainId, QString> m_chainExternal;
    QHash<QString, ChainId> m_chainByExternal;
    QHash<PointChargeId, QString> m_pointChargeExternal;
    QHash<QString, PointChargeId> m_pointChargeByExternal;

    QString formatNativeId(uint8_t tag, uint64_t handle) const;
    std::optional<uint64_t> parseNativeHandle(QStringView external, uint8_t expectedTag) const;
    AtomId allocateAtomId(const QString &externalId);
    ResidueId allocateResidueId(const QString &externalId);
    PartId allocatePartId(const QString &externalId);
    ChainId allocateChainId(const QString &externalId);
    PointChargeId allocatePointChargeId(const QString &externalId);

    void rebuildAtomAndBondIndices();
    void rebuildBondIndices();
    void rebuildResidueIndices();
    void rebuildChainIndex();
    void rebuildPartIndices();
    void rebuildCenterIndex();
    void rebuildPointChargeIndex();
    void appendBondUnchecked(Bond bond);
};

// Whether two atoms this far apart (Å) are bonded, where positions are all there is to go by (XYZ files,
// crystals, the structures of a log): closer than 1.22 times the sum of their covalent radii (bondReach),
// and not in one place.
inline double bondReach(double radiusA, double radiusB) {
    return 1.22 * (radiusA + radiusB);
}
inline bool bondDistance(double distance, double radiusA, double radiusB) {
    return distance > .25 && distance < bondReach(radiusA, radiusB);
}
} // namespace mf
