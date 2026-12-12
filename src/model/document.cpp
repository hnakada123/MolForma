// SPDX-License-Identifier: GPL-2.0-or-later
#include "model/document.h"
#include "foundation/i18n.h"
#include "model/memo.h"
#include "model/topology.h"
#include "project/atom_references.h"
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace mf {
namespace {
QJsonObject unknownFields(QJsonObject o, std::initializer_list<const char *> known) {
    for (const auto *key : known)
        o.remove(key);
    return o;
}

BondKey bondKey(AtomId a, AtomId b) noexcept {
    return a.value < b.value ? BondKey{a, b} : BondKey{b, a};
}

QString formatHex128(uint64_t hi, uint64_t lo) {
    static constexpr char hex[] = "0123456789abcdef";
    char out[32];
    for (int i = 0; i < 16; ++i) {
        out[15 - i] = hex[hi & 0xf];
        hi >>= 4;
        out[31 - i] = hex[lo & 0xf];
        lo >>= 4;
    }
    return QString::fromLatin1(out, 32);
}

std::optional<std::pair<uint64_t, uint64_t>> parseHex128(QStringView text) {
    if (text.size() != 32)
        return std::nullopt;
    uint64_t hi = 0, lo = 0;
    for (int i = 0; i < 32; ++i) {
        const char16_t ch = text[i].unicode();
        uint64_t digit = 0;
        if (ch >= '0' && ch <= '9')
            digit = ch - '0';
        else if (ch >= 'a' && ch <= 'f')
            digit = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F')
            digit = ch - 'A' + 10;
        else
            return std::nullopt;
        if (i < 16)
            hi = (hi << 4) | digit;
        else
            lo = (lo << 4) | digit;
    }
    return std::pair{hi, lo};
}

QByteArray positionKey(const Vec &p) {
    char text[3 * 340];
    char *end = text;
    for (int axis = 0; axis < 3; ++axis) {
        if (axis)
            *end++ = ',';
        end = std::to_chars(end, text + sizeof text, p[axis] + 0., std::chars_format::fixed, 10).ptr;
    }
    return QByteArray(text, end - text);
}

struct StructureSnapshot {
    QVector<Atom> atoms;
    QVector<Bond> bonds;
    QVector<Residue> residues;
    QVector<Chain> chains;
    QVector<Part> parts;
    QVector<Center> centers;
    QVector<PointCharge> pointCharges;
    bool operator==(const StructureSnapshot &) const = default;
};

template <typename IdType>
QString externalFor(IdType id, uint8_t tag, uint64_t seed, const QHash<IdType, QString> &overrides) {
    if (!id.valid())
        return {};
    if (const auto it = overrides.constFind(id); it != overrides.cend())
        return *it;
    return formatHex128(seed, (uint64_t(tag) << 60) | (id.value & 0x0fffffffffffffffULL));
}

template <typename IdType>
IdType resolveHandle(QStringView external, uint8_t tag, uint64_t seed,
                     const QHash<IdType, QString> &overrides, const QHash<QString, IdType> &byExternal,
                     const QHash<IdType, int> &index) {
    if (external.isEmpty())
        return {};
    if (const auto it = byExternal.constFind(external.toString()); it != byExternal.cend())
        return *it;
    if (const auto parsed = parseHex128(external)) {
        const auto [hi, lo] = *parsed;
        if (hi == seed && uint8_t(lo >> 60) == tag) {
            const IdType candidate{lo & 0x0fffffffffffffffULL};
            if (candidate.valid() && index.contains(candidate) && !overrides.contains(candidate))
                return candidate;
        }
    }
    return {};
}

template <typename IdType>
IdType allocateHandle(const QString &externalId, uint8_t tag, uint64_t seed, uint64_t &nextHandle,
                      const QHash<IdType, int> &index, QHash<IdType, QString> &overrides,
                      QHash<QString, IdType> &byExternal) {
    if (externalId.isEmpty())
        return IdType{nextHandle++};
    if (const auto parsed = parseHex128(externalId)) {
        const auto [hi, lo] = *parsed;
        if (hi == seed && uint8_t(lo >> 60) == tag) {
            const uint64_t raw = lo & 0x0fffffffffffffffULL;
            if (raw > 0 && !index.contains(IdType{raw}) && !overrides.contains(IdType{raw})) {
                nextHandle = std::max(nextHandle, raw + 1);
                return IdType{raw};
            }
        }
    }
    const IdType id{nextHandle++};
    overrides.insert(id, externalId);
    byExternal.insert(externalId, id);
    return id;
}

template <typename IdType>
void dropExternalMapping(IdType id, QHash<IdType, QString> &overrides, QHash<QString, IdType> &byExternal) {
    if (const auto it = overrides.find(id); it != overrides.end()) {
        byExternal.remove(it.value());
        overrides.erase(it);
    }
}

QJsonObject atomToJson(const Atom &a, const QString &extId) {
    auto o = a.extra;
    o["id"] = extId;
    o["element"] = a.element;
    o["position"] = vectorToJson(a.position);
    o["formal_charge"] = a.charge;
    o["radical"] = a.radical;
    o["isotope_mass_number"] = a.isotope ? QJsonValue(a.isotope) : QJsonValue();
    o["mass_amu"] = a.mass > 0 ? QJsonValue(a.mass) : QJsonValue();
    o["ghost"] = a.ghost;
    o["fixed"] = a.fixed;
    o["auto_hydrogen"] = a.automaticH;
    o["name"] = a.name;
    o["stereo"] = a.stereo;
    if (!o.contains("metadata"))
        o["metadata"] = QJsonObject();
    return o;
}

Atom atomFromJsonObject(const QJsonObject &o) {
    Atom a;
    a.element = o["element"].toString();
    a.position = vectorFromJson(o["position"]);
    a.name = o["name"].toString();
    a.charge = o["formal_charge"].toInt();
    a.radical = o["radical"].toInt();
    a.isotope = o["isotope_mass_number"].toInt();
    a.mass = o["mass_amu"].toDouble();
    a.ghost = o["ghost"].toBool();
    a.fixed = o["fixed"].toBool();
    a.automaticH = o["auto_hydrogen"].toBool();
    a.stereo = o["stereo"].toString();
    mf::element(a.element);
    a.extra =
        unknownFields(o, {"id", "element", "position", "formal_charge", "radical", "isotope_mass_number",
                          "mass_amu", "ghost", "fixed", "auto_hydrogen", "name", "stereo"});
    if (a.extra["metadata"].isObject() && a.extra["metadata"].toObject().isEmpty())
        a.extra.remove("metadata");
    return a;
}
} // namespace

QString newId() {
    return QUuid::createUuid().toString(QUuid::Id128);
}

Vec vectorFromJson(const QJsonValue &v) {
    const auto a = v.toArray();
    if (a.size() != 3 || !a[0].isDouble() || !a[1].isDouble() || !a[2].isDouble())
        fail(tr("座標は3個の数値で指定してください。"));
    Vec p(a[0].toDouble(), a[1].toDouble(), a[2].toDouble());
    if (!p.allFinite())
        fail(tr("座標に有限でない値があります。"));
    return p;
}

QJsonArray vectorToJson(const Vec &p) {
    return {p.x(), p.y(), p.z()};
}

Ids idsFromJson(const QJsonValue &v) {
    Ids ids;
    for (const auto &x : v.toArray())
        ids << x.toString();
    return ids;
}

QJsonArray idsToJson(const Ids &ids) {
    return QJsonArray::fromStringList(ids);
}

Document::Document() {
    m_namespaceSeed = QRandomGenerator::global()->generate64();
    if (!m_namespaceSeed)
        m_namespaceSeed = 1;
    m_data = {{"id", formatHex128(m_namespaceSeed, 0)}, {"units", "angstrom"}, {"metadata", QJsonObject()}};
}

bool Document::operator==(const Document &other) const {
    return m_atoms == other.m_atoms && m_bonds == other.m_bonds && m_residues == other.m_residues &&
           m_chains == other.m_chains && m_parts == other.m_parts && m_centers == other.m_centers &&
           m_pointCharges == other.m_pointCharges && m_charge == other.m_charge &&
           m_multiplicity == other.m_multiplicity && m_data == other.m_data &&
           m_envelope == other.m_envelope && m_namespaceSeed == other.m_namespaceSeed &&
           m_atomExternal == other.m_atomExternal && m_residueExternal == other.m_residueExternal &&
           m_partExternal == other.m_partExternal && m_chainExternal == other.m_chainExternal &&
           m_pointChargeExternal == other.m_pointChargeExternal;
}

QString Document::formatNativeId(uint8_t tag, uint64_t handle) const {
    return formatHex128(m_namespaceSeed, (uint64_t(tag) << 60) | (handle & 0x0fffffffffffffffULL));
}

std::optional<uint64_t> Document::parseNativeHandle(QStringView external, uint8_t expectedTag) const {
    if (const auto parsed = parseHex128(external)) {
        const auto [hi, lo] = *parsed;
        if (hi == m_namespaceSeed && uint8_t(lo >> 60) == expectedTag) {
            const uint64_t raw = lo & 0x0fffffffffffffffULL;
            if (raw > 0)
                return raw;
        }
    }
    return std::nullopt;
}

AtomId Document::allocateAtomId(const QString &externalId) {
    return allocateHandle(externalId, AtomTag, m_namespaceSeed, m_nextHandle, m_atomIndex, m_atomExternal,
                          m_atomByExternal);
}

ResidueId Document::allocateResidueId(const QString &externalId) {
    return allocateHandle(externalId, ResidueTag, m_namespaceSeed, m_nextHandle, m_residueIndex,
                          m_residueExternal, m_residueByExternal);
}

PartId Document::allocatePartId(const QString &externalId) {
    return allocateHandle(externalId, PartTag, m_namespaceSeed, m_nextHandle, m_partIndex, m_partExternal,
                          m_partByExternal);
}

ChainId Document::allocateChainId(const QString &externalId) {
    return allocateHandle(externalId, ChainTag, m_namespaceSeed, m_nextHandle, m_chainIndex, m_chainExternal,
                          m_chainByExternal);
}

PointChargeId Document::allocatePointChargeId(const QString &externalId) {
    return allocateHandle(externalId, PointChargeTag, m_namespaceSeed, m_nextHandle, m_pointChargeIndex,
                          m_pointChargeExternal, m_pointChargeByExternal);
}

void Document::rebuildBondIndices() {
    m_bondIndex.clear();
    m_bondIndex.reserve(m_bonds.size());
    m_atomBonds.clear();
    m_atomBonds.resize(m_atoms.size());
    for (int k = 0; k < m_bonds.size(); ++k) {
        const auto &b = m_bonds[k];
        m_bondIndex.insert(bondKey(b.a, b.b), k);
        const int ia = indexOf(b.a), ib = indexOf(b.b);
        if (ia >= 0 && ib >= 0) {
            m_atomBonds[ia].append(k);
            m_atomBonds[ib].append(k);
        }
    }
}

void Document::rebuildAtomAndBondIndices() {
    m_atomIndex.clear();
    m_atomIndex.reserve(m_atoms.size());
    for (int i = 0; i < m_atoms.size(); ++i)
        m_atomIndex.insert(m_atoms[i].id, i);
    rebuildBondIndices();
}

void Document::rebuildResidueIndices() {
    m_residueIndex.clear();
    m_residueIndex.reserve(m_residues.size());
    m_atomResidue.clear();
    for (int i = 0; i < m_residues.size(); ++i) {
        const auto &r = m_residues[i];
        m_residueIndex.insert(r.id, i);
        for (const auto &aid : r.atoms)
            if (!m_atomResidue.contains(aid))
                m_atomResidue.insert(aid, r.id);
    }
}

void Document::rebuildChainIndex() {
    m_chainIndex.clear();
    m_chainIndex.reserve(m_chains.size());
    for (int i = 0; i < m_chains.size(); ++i)
        m_chainIndex.insert(m_chains[i].id, i);
}

void Document::rebuildPartIndices() {
    m_partIndex.clear();
    m_partIndex.reserve(m_parts.size());
    m_atomPart.clear();
    for (int i = 0; i < m_parts.size(); ++i) {
        const auto &p = m_parts[i];
        m_partIndex.insert(p.id, i);
        for (const auto &aid : p.atoms)
            if (!m_atomPart.contains(aid))
                m_atomPart.insert(aid, p.id);
    }
}

void Document::rebuildCenterIndex() {
    m_centerIndex.clear();
    m_centerIndex.reserve(m_centers.size());
    for (int i = 0; i < m_centers.size(); ++i)
        m_centerIndex.insert(m_centers[i].atom, i);
}

void Document::rebuildPointChargeIndex() {
    m_pointChargeIndex.clear();
    m_pointChargeIndex.reserve(m_pointCharges.size());
    for (int i = 0; i < m_pointCharges.size(); ++i)
        m_pointChargeIndex.insert(m_pointCharges[i].id, i);
}

void Document::appendBondUnchecked(Bond bond) {
    const int k = int(m_bonds.size());
    m_bonds.append(std::move(bond));
    const auto &b = m_bonds.last();
    m_bondIndex.insert(bondKey(b.a, b.b), k);
    const int ia = indexOf(b.a), ib = indexOf(b.b);
    if (ia >= 0 && ib >= 0) {
        m_atomBonds[ia].append(k);
        m_atomBonds[ib].append(k);
    }
}

// --- O(1) indexed queries ---

bool Document::contains(AtomId id) const {
    return id.valid() && m_atomIndex.contains(id);
}

int Document::indexOf(AtomId id) const {
    return id.valid() ? m_atomIndex.value(id, -1) : -1;
}

QVector<int> Document::indicesOf(const AtomIds &ids) const {
    QVector<int> out;
    out.reserve(ids.size());
    for (AtomId id : ids) {
        const int i = indexOf(id);
        if (i < 0)
            atom(id); // Throws standard error.
        out.append(i);
    }
    return out;
}

const Atom &Document::atom(AtomId id) const {
    const int i = indexOf(id);
    if (i < 0)
        fail(tr("原子が見つかりません: %1").arg(id.valid() ? externalId(id) : QString()));
    return m_atoms[i];
}

AtomIds Document::atomIds() const {
    AtomIds out;
    out.reserve(m_atoms.size());
    for (const auto &a : m_atoms)
        out.append(a.id);
    return out;
}

const Bond *Document::bond(AtomId a, AtomId b) const {
    if (!a.valid() || !b.valid() || a == b)
        return nullptr;
    const auto it = m_bondIndex.constFind(bondKey(a, b));
    return it != m_bondIndex.cend() ? &m_bonds[*it] : nullptr;
}

std::span<const int> Document::bondIndicesAt(int atomIndex) const {
    if (atomIndex < 0 || atomIndex >= m_atomBonds.size())
        return {};
    const auto &list = m_atomBonds[atomIndex];
    return {list.constData(), size_t(list.size())};
}

AtomIds Document::neighbors(AtomId id, bool includeDative) const {
    AtomIds out;
    const int i = indexOf(id);
    if (i < 0)
        return out;
    const auto &list = m_atomBonds[i];
    out.reserve(list.size());
    for (int k : list) {
        const auto &b = m_bonds[k];
        if (!includeDative && b.kind == BondKind::Dative)
            continue;
        out.append(b.a == id ? b.b : b.a);
    }
    return out;
}

AtomIds Document::component(AtomId root, AtomId cutA, AtomId cutB) const {
    const int i = indexOf(root);
    if (i < 0)
        fail(tr("原子を選択してください。"));
    const Topology topology(*this);
    AtomIds out;
    for (int j : topology.component(i, indexOf(cutA), indexOf(cutB)))
        out.append(m_atoms[j].id);
    return out;
}

AtomIds Document::bondSide(AtomId fixed, AtomId moving) const {
    if (!bond(fixed, moving))
        fail(tr("結合の両端を選択してください。"));
    auto side = component(moving, fixed, moving);
    if (side.contains(fixed))
        fail(tr("環内の結合は片側だけ動かせません。全体を回転・移動するか、整形を使用してください。"));
    return side;
}

const Residue *Document::findResidue(ResidueId id) const {
    if (!id.valid())
        return nullptr;
    const auto it = m_residueIndex.constFind(id);
    return it != m_residueIndex.cend() ? &m_residues[*it] : nullptr;
}

ResidueId Document::residueOf(AtomId atom) const {
    return atom.valid() ? m_atomResidue.value(atom) : ResidueId{};
}

const Chain *Document::findChain(ChainId id) const {
    if (!id.valid())
        return nullptr;
    const auto it = m_chainIndex.constFind(id);
    return it != m_chainIndex.cend() ? &m_chains[*it] : nullptr;
}

const Part *Document::findPart(PartId id) const {
    if (!id.valid())
        return nullptr;
    const auto it = m_partIndex.constFind(id);
    return it != m_partIndex.cend() ? &m_parts[*it] : nullptr;
}

PartId Document::partOf(AtomId atom) const {
    return atom.valid() ? m_atomPart.value(atom) : PartId{};
}

const Center *Document::findCenter(AtomId atom) const {
    if (!atom.valid())
        return nullptr;
    const auto it = m_centerIndex.constFind(atom);
    return it != m_centerIndex.cend() ? &m_centers[*it] : nullptr;
}

const PointCharge *Document::findPointCharge(PointChargeId id) const {
    if (!id.valid())
        return nullptr;
    const auto it = m_pointChargeIndex.constFind(id);
    return it != m_pointChargeIndex.cend() ? &m_pointCharges[*it] : nullptr;
}

std::optional<LigandPlacement> Document::ligandPlacement(PartId pid) const {
    const auto *part = findPart(pid);
    if (!part)
        return std::nullopt;
    for (const auto &c : m_centers) {
        QVector<int> found;
        const auto matchSite = [&](const AtomIds &expected) -> int {
            for (int s = 0; s < c.sites.size(); ++s)
                if (c.sites[s].part == pid && c.sites[s].donors == expected)
                    return s;
            return -1;
        };
        for (AtomId donor : part->connections)
            if (const int s = matchSite(AtomIds{donor}); s >= 0)
                found.append(s);
        for (const auto &group : part->hapto)
            if (const int s = matchSite(group); s >= 0)
                found.append(s);
        if (!found.isEmpty())
            return LigandPlacement{c.atom, std::move(found)};
        // Fallback if any site still names this part (e.g. partial site match).
        for (int s = 0; s < c.sites.size(); ++s)
            if (c.sites[s].part == pid)
                found.append(s);
        if (!found.isEmpty())
            return LigandPlacement{c.atom, std::move(found)};
    }
    return std::nullopt;
}

int Document::ligandSiteCount(PartId pid) const {
    const auto *part = findPart(pid);
    return part ? int(part->connections.size() + part->hapto.size()) : 0;
}

// --- Mutators ---

AtomId Document::addAtom(Atom spec, const QString &externalId) {
    if (!externalId.isEmpty() && resolveAtom(externalId).valid())
        fail(tr("原子IDが空または重複しています。"));
    const AtomId id = allocateAtomId(externalId);
    spec.id = id;
    const int idx = int(m_atoms.size());
    m_atoms.append(std::move(spec));
    m_atomBonds.emplaceBack();
    m_atomIndex.insert(id, idx);
    return id;
}

void Document::setAtomPosition(AtomId id, const Vec &position) {
    const int i = indexOf(id);
    if (i < 0)
        atom(id); // Fails.
    m_atoms[i].position = position;
}

void Document::setAtomPositionAt(int index, const Vec &position) {
    m_atoms[index].position = position;
}

void Document::updateAtom(AtomId id, const std::function<void(Atom &)> &fn) {
    const int i = indexOf(id);
    if (i < 0)
        atom(id); // Fails.
    fn(m_atoms[i]);
    m_atoms[i].id = id;
}

void Document::updateAtomAt(int index, const std::function<void(Atom &)> &fn) {
    const AtomId id = m_atoms[index].id;
    fn(m_atoms[index]);
    m_atoms[index].id = id;
}

void Document::replaceAtom(AtomId id, Atom replacement) {
    const int i = indexOf(id);
    if (i < 0)
        atom(id); // Fails.
    replacement.id = id;
    m_atoms[i] = std::move(replacement);
}

void Document::reorderAtoms(const QVector<int> &order) {
    if (order.size() != m_atoms.size())
        fail(tr("原子の並べ替え指定が不正です。"));
    QVector<Atom> next;
    next.reserve(order.size());
    for (int i : order)
        next.append(std::move(m_atoms[i]));
    m_atoms = std::move(next);
    rebuildAtomAndBondIndices();
}

void Document::removeAtoms(const AtomIds &removed) {
    if (removed.isEmpty())
        return;
    QSet<AtomId> gone(removed.begin(), removed.end());
    for (const auto &a : m_atoms)
        if (gone.contains(a.id) && a.fixed)
            fail(tr("固定原子を削除できません。"));
    const Ids removedExternals = externalIds(removed);
    const auto isGone = [&](AtomId id) { return gone.contains(id); };

    m_atoms.removeIf([&](const Atom &a) { return isGone(a.id); });
    m_bonds.removeIf([&](const Bond &b) { return isGone(b.a) || isGone(b.b); });

    for (auto &p : m_parts) {
        if (std::none_of(p.atoms.begin(), p.atoms.end(), isGone))
            continue;
        p.atoms.removeIf(isGone);
        p.connections.removeIf(isGone);
        QVector<AtomIds> eta;
        for (auto members : p.hapto) {
            members.removeIf(isGone);
            // An eta group has two atoms or more: one that is left alone binds as a donor of its own.
            if (members.size() == 1)
                p.connections.append(members.first());
            else if (members.size() > 1)
                eta.append(std::move(members));
        }
        p.hapto = std::move(eta);
    }
    for (const auto &p : m_parts)
        if (p.atoms.isEmpty())
            dropExternalMapping(p.id, m_partExternal, m_partByExternal);
    m_parts.removeIf([](const Part &p) { return p.atoms.isEmpty(); });

    for (auto &r : m_residues)
        r.atoms.removeIf([&](const auto &it) { return isGone(it.value()); });
    for (const auto &r : m_residues)
        if (r.atoms.isEmpty())
            dropExternalMapping(r.id, m_residueExternal, m_residueByExternal);
    m_residues.removeIf([](const Residue &r) { return r.atoms.isEmpty(); });

    QSet<ResidueId> liveResidues;
    liveResidues.reserve(m_residues.size());
    for (const auto &r : m_residues)
        liveResidues.insert(r.id);
    for (auto &c : m_chains)
        c.residues.removeIf([&](ResidueId rid) { return !liveResidues.contains(rid); });
    for (const auto &c : m_chains)
        if (c.residues.isEmpty())
            dropExternalMapping(c.id, m_chainExternal, m_chainByExternal);
    m_chains.removeIf([](const Chain &c) { return c.residues.isEmpty(); });

    // Single-source coordination site cleanup: drop deleted centers and prune deleted donors.
    m_centers.removeIf([&](const Center &c) { return isGone(c.atom); });
    for (auto &c : m_centers) {
        for (auto &site : c.sites) {
            if (!site.occupied())
                continue;
            site.donors.removeIf(isGone);
            if (site.donors.isEmpty())
                site.part = {};
        }
    }

    project::removeAtomReferences(m_data, removedExternals);
    for (AtomId id : gone)
        dropExternalMapping(id, m_atomExternal, m_atomByExternal);

    rebuildAtomAndBondIndices();
    rebuildResidueIndices();
    rebuildChainIndex();
    rebuildPartIndices();
    rebuildCenterIndex();
}

void Document::setBond(AtomId a, AtomId b, BondKind kind, BondSource source) {
    if (!contains(a) || !contains(b) || a == b)
        fail(tr("異なる2原子を指定してください。"));
    const BondKey key = bondKey(a, b);
    if (const auto it = m_bondIndex.constFind(key); it != m_bondIndex.cend()) {
        auto &existing = m_bonds[*it];
        if (existing.kind != kind || (kind == BondKind::Dative && (existing.a != a || existing.b != b))) {
            if (kind == BondKind::Dative) {
                existing.a = a;
                existing.b = b;
            }
            existing.kind = kind;
            existing.stereo.clear();
            existing.source = source;
        }
        return;
    }
    appendBondUnchecked(Bond{a, b, kind, {}, source});
}

void Document::setBondStereo(AtomId a, AtomId b, const QString &stereo) {
    if (!a.valid() || !b.valid() || a == b)
        return;
    if (const auto it = m_bondIndex.constFind(bondKey(a, b)); it != m_bondIndex.cend())
        m_bonds[*it].stereo = stereo;
}

void Document::removeBond(AtomId a, AtomId b) {
    if (!contains(a) || !contains(b) || a == b)
        fail(tr("異なる2原子を指定してください。"));
    const BondKey key = bondKey(a, b);
    const auto it = m_bondIndex.constFind(key);
    if (it == m_bondIndex.cend())
        return;
    m_bonds.removeAt(*it);
    rebuildBondIndices();
}

void Document::clearBonds() {
    m_bonds.clear();
    m_bondIndex.clear();
    for (auto &list : m_atomBonds)
        list.clear();
}

ChainId Document::createChain(const QString &externalId) {
    if (!externalId.isEmpty() && resolveChain(externalId).valid())
        fail(tr("鎖の残基参照が不正です。"));
    const ChainId id = allocateChainId(externalId);
    const int idx = int(m_chains.size());
    m_chains.append(Chain{id, {}});
    m_chainIndex.insert(id, idx);
    return id;
}

ResidueId Document::addResidue(Residue spec, const QString &externalId) {
    if (!externalId.isEmpty() && resolveResidue(externalId).valid())
        fail(tr("残基IDが空または重複しています。"));
    const ResidueId id = allocateResidueId(externalId);
    spec.id = id;
    const int idx = int(m_residues.size());
    for (const auto &aid : spec.atoms)
        if (!m_atomResidue.contains(aid))
            m_atomResidue.insert(aid, id);
    m_residues.append(std::move(spec));
    m_residueIndex.insert(id, idx);
    return id;
}

void Document::updateResidue(const Residue &residue) {
    if (const auto it = m_residueIndex.constFind(residue.id); it != m_residueIndex.cend()) {
        m_residues[*it] = residue;
        rebuildResidueIndices();
        return;
    }
    addResidue(residue);
}

void Document::addAtomToResidue(ResidueId rid, const QString &atomName, AtomId atomId) {
    const auto it = m_residueIndex.constFind(rid);
    if (it == m_residueIndex.cend())
        fail(tr("残基を選択してください。"));
    m_residues[*it].atoms.insert(atomName, atomId);
    if (!m_atomResidue.contains(atomId))
        m_atomResidue.insert(atomId, rid);
}

void Document::insertResidueInChain(ChainId chain, int position, ResidueId rid) {
    const auto it = m_chainIndex.constFind(chain);
    if (it == m_chainIndex.cend())
        fail(tr("鎖の残基参照が不正です。"));
    auto &seq = m_chains[*it].residues;
    seq.insert(std::clamp(position, 0, int(seq.size())), rid);
}

void Document::prependResidueInChain(ChainId chain, ResidueId rid) {
    insertResidueInChain(chain, 0, rid);
}

void Document::appendResidueInChain(ChainId chain, ResidueId rid) {
    const auto it = m_chainIndex.constFind(chain);
    if (it == m_chainIndex.cend())
        fail(tr("鎖の残基参照が不正です。"));
    m_chains[*it].residues.append(rid);
}

void Document::setChainResidues(ChainId chain, const ResidueIds &residues) {
    const auto it = m_chainIndex.constFind(chain);
    if (it == m_chainIndex.cend())
        fail(tr("鎖の残基参照が不正です。"));
    m_chains[*it].residues = residues;
}

void Document::mergeChains(ChainId into, ChainId from) {
    if (into == from)
        return;
    const auto itInto = m_chainIndex.constFind(into);
    const auto itFrom = m_chainIndex.constFind(from);
    if (itInto == m_chainIndex.cend() || itFrom == m_chainIndex.cend())
        fail(tr("鎖の残基参照が不正です。"));
    const ResidueIds tail = m_chains[*itFrom].residues;
    m_chains[*itInto].residues += tail;
    for (ResidueId rid : tail)
        if (const auto rit = m_residueIndex.constFind(rid); rit != m_residueIndex.cend())
            m_residues[*rit].chain = into;
    m_chains.removeAt(*itFrom);
    dropExternalMapping(from, m_chainExternal, m_chainByExternal);
    rebuildChainIndex();
}

ChainId Document::splitChainAfter(ChainId chain, int residueIndex) {
    const auto it = m_chainIndex.constFind(chain);
    if (it == m_chainIndex.cend())
        fail(tr("鎖の残基参照が不正です。"));
    const int idx = *it;
    const ResidueIds seq = m_chains[idx].residues;
    if (residueIndex < 0 || residueIndex + 1 >= seq.size())
        return {};
    const ResidueIds tail = seq.mid(residueIndex + 1);
    m_chains[idx].residues = seq.mid(0, residueIndex + 1);
    const ChainId next = createChain();
    m_chains[m_chainIndex.value(next)].residues = tail;
    for (ResidueId rid : tail)
        if (const auto rit = m_residueIndex.constFind(rid); rit != m_residueIndex.cend())
            m_residues[*rit].chain = next;
    return next;
}

void Document::removeResidue(ResidueId rid) {
    const auto it = m_residueIndex.constFind(rid);
    if (it == m_residueIndex.cend())
        return;
    const ChainId chain = m_residues[*it].chain;
    m_residues.removeAt(*it);
    dropExternalMapping(rid, m_residueExternal, m_residueByExternal);
    if (const auto cit = m_chainIndex.constFind(chain); cit != m_chainIndex.cend()) {
        m_chains[*cit].residues.removeAll(rid);
        if (m_chains[*cit].residues.isEmpty()) {
            m_chains.removeAt(*cit);
            dropExternalMapping(chain, m_chainExternal, m_chainByExternal);
            rebuildChainIndex();
        }
    }
    rebuildResidueIndices();
}

void Document::clearResiduesAndChains() {
    for (const auto &r : m_residues)
        dropExternalMapping(r.id, m_residueExternal, m_residueByExternal);
    for (const auto &c : m_chains)
        dropExternalMapping(c.id, m_chainExternal, m_chainByExternal);
    m_residues.clear();
    m_chains.clear();
    m_residueIndex.clear();
    m_atomResidue.clear();
    m_chainIndex.clear();
}

void Document::replaceResiduesAndChains(QVector<Residue> residues, QVector<Chain> chains) {
    clearResiduesAndChains();
    QHash<ChainId, ChainId> chainMap;
    for (auto &c : chains) {
        const ChainId oldId = c.id;
        const ChainId newCid = createChain();
        if (oldId.valid())
            chainMap.insert(oldId, newCid);
        m_chains[m_chainIndex.value(newCid)].residues = c.residues;
    }
    QHash<ResidueId, ResidueId> resMap;
    for (auto &r : residues) {
        const ResidueId oldRid = r.id;
        if (r.chain.valid() && chainMap.contains(r.chain))
            r.chain = chainMap.value(r.chain);
        const ResidueId newRid = addResidue(std::move(r));
        if (oldRid.valid())
            resMap.insert(oldRid, newRid);
    }
    for (auto &c : m_chains)
        for (auto &rid : c.residues)
            rid = resMap.value(rid, rid);
}

PartId Document::addPart(Part spec, const QString &externalId) {
    if (!externalId.isEmpty() && resolvePart(externalId).valid())
        fail(tr("部品IDが空または重複しています。"));
    const PartId id = allocatePartId(externalId);
    spec.id = id;
    const int idx = int(m_parts.size());
    for (AtomId aid : spec.atoms)
        if (!m_atomPart.contains(aid))
            m_atomPart.insert(aid, id);
    m_parts.append(std::move(spec));
    m_partIndex.insert(id, idx);
    return id;
}

void Document::addAtomToPart(PartId pid, AtomId atomId) {
    const auto it = m_partIndex.constFind(pid);
    if (it == m_partIndex.cend())
        return;
    m_parts[*it].atoms.append(atomId);
    if (!m_atomPart.contains(atomId))
        m_atomPart.insert(atomId, pid);
}

void Document::removeAtomsFromPart(PartId pid, const QSet<AtomId> &atoms) {
    const auto it = m_partIndex.constFind(pid);
    if (it == m_partIndex.cend())
        return;
    auto &p = m_parts[*it];
    const auto gone = [&](AtomId id) { return atoms.contains(id); };
    p.atoms.removeIf(gone);
    p.connections.removeIf(gone);
    for (auto &g : p.hapto)
        g.removeIf(gone);
    p.hapto.removeIf([](const AtomIds &g) { return g.size() < 2; });
    rebuildPartIndices();
}

void Document::setPartPlacementMeta(PartId pid, double twist, bool fitted) {
    if (const auto it = m_partIndex.constFind(pid); it != m_partIndex.cend()) {
        m_parts[*it].twist = twist;
        m_parts[*it].fitted = fitted;
    }
}

void Document::setPartAnchors(PartId pid, const AtomIds &connections, const QVector<AtomIds> &hapto) {
    if (const auto it = m_partIndex.constFind(pid); it != m_partIndex.cend()) {
        m_parts[*it].connections = connections;
        m_parts[*it].hapto = hapto;
    }
}

void Document::pruneEmptyParts() {
    bool removedAny = false;
    for (const auto &p : m_parts)
        if (p.atoms.isEmpty()) {
            dropExternalMapping(p.id, m_partExternal, m_partByExternal);
            removedAny = true;
        }
    if (!removedAny)
        return;
    m_parts.removeIf([](const Part &p) { return p.atoms.isEmpty(); });
    rebuildPartIndices();
}

void Document::setCenter(Center center) {
    if (const auto it = m_centerIndex.constFind(center.atom); it != m_centerIndex.cend()) {
        m_centers[*it] = std::move(center);
        return;
    }
    const int idx = int(m_centers.size());
    const AtomId atomId = center.atom;
    m_centers.append(std::move(center));
    m_centerIndex.insert(atomId, idx);
}

void Document::occupySite(AtomId centerAtom, int siteIndex, PartId part, const AtomIds &donors) {
    const auto it = m_centerIndex.constFind(centerAtom);
    if (it == m_centerIndex.cend())
        fail(tr("配位中心を選択してください。"));
    auto &c = m_centers[*it];
    if (siteIndex < 0 || siteIndex >= c.sites.size())
        fail(tr("サイト番号が範囲外です。"));
    c.sites[siteIndex].part = part;
    c.sites[siteIndex].donors = donors;
}

void Document::clearSite(AtomId centerAtom, int siteIndex) {
    const auto it = m_centerIndex.constFind(centerAtom);
    if (it == m_centerIndex.cend())
        return;
    auto &c = m_centers[*it];
    if (siteIndex >= 0 && siteIndex < c.sites.size()) {
        c.sites[siteIndex].part = {};
        c.sites[siteIndex].donors.clear();
    }
}

void Document::clearPartSites(AtomId centerAtom, PartId part) {
    const auto it = m_centerIndex.constFind(centerAtom);
    if (it == m_centerIndex.cend())
        return;
    for (auto &site : m_centers[*it].sites)
        if (site.part == part) {
            site.part = {};
            site.donors.clear();
        }
}

void Document::setSiteGeometry(AtomId centerAtom, int siteIndex, const Vec &direction, double distance) {
    const auto it = m_centerIndex.constFind(centerAtom);
    if (it == m_centerIndex.cend())
        fail(tr("配位中心を選択してください。"));
    auto &c = m_centers[*it];
    if (siteIndex < 0 || siteIndex >= c.sites.size())
        fail(tr("サイト番号が範囲外です。"));
    c.sites[siteIndex].direction = direction;
    c.sites[siteIndex].distance = distance;
}

PointChargeId Document::addPointCharge(PointCharge spec, const QString &externalId) {
    const PointChargeId id = allocatePointChargeId(externalId);
    spec.id = id;
    const int idx = int(m_pointCharges.size());
    m_pointCharges.append(std::move(spec));
    m_pointChargeIndex.insert(id, idx);
    return id;
}

void Document::setPointCharge(PointChargeId id, const Vec &position, double charge) {
    if (const auto it = m_pointChargeIndex.constFind(id); it != m_pointChargeIndex.cend()) {
        m_pointCharges[*it].position = position;
        m_pointCharges[*it].charge = charge;
    }
}

void Document::setPointChargePositionAt(int index, const Vec &position) {
    m_pointCharges[index].position = position;
}

void Document::removePointCharge(PointChargeId id) {
    const auto it = m_pointChargeIndex.constFind(id);
    if (it == m_pointChargeIndex.cend())
        return;
    m_pointCharges.removeAt(*it);
    dropExternalMapping(id, m_pointChargeExternal, m_pointChargeByExternal);
    rebuildPointChargeIndex();
}

void Document::setPointCharges(const QVector<PointCharge> &charges) {
    for (const auto &q : m_pointCharges)
        dropExternalMapping(q.id, m_pointChargeExternal, m_pointChargeByExternal);
    m_pointCharges.clear();
    m_pointChargeIndex.clear();
    for (const auto &q : charges)
        addPointCharge(q);
}

void Document::setData(QJsonObject data) {
    m_data = std::move(data);
}

void Document::setDataEntry(const QString &key, const QJsonValue &value) {
    m_data[key] = value;
}

void Document::removeDataEntry(const QString &key) {
    m_data.remove(key);
}

void Document::setEnvelope(QJsonObject envelope) {
    m_envelope = std::move(envelope);
}

void Document::setEnvelopeEntry(const QString &key, const QJsonValue &value) {
    m_envelope[key] = value;
}

void Document::replaceStructure(const Document &source) {
    const auto errors = source.validate();
    if (!errors.isEmpty())
        fail(errors.join('\n'));
    // Removal invalidates old atom references in data["nwchem"] and protects fixed atoms.
    removeAtoms(atomIds());

    // Preserve any existing point charges and their external IDs across namespace adoption.
    QVector<std::pair<PointCharge, QString>> keptCharges;
    keptCharges.reserve(m_pointCharges.size());
    for (const auto &q : m_pointCharges)
        keptCharges.append({q, externalId(q.id)});

    m_atoms = source.m_atoms;
    m_bonds = source.m_bonds;
    m_residues = source.m_residues;
    m_chains = source.m_chains;
    m_parts = source.m_parts;
    m_centers = source.m_centers;

    m_namespaceSeed = source.m_namespaceSeed;
    m_nextHandle = source.m_nextHandle;
    m_atomExternal = source.m_atomExternal;
    m_atomByExternal = source.m_atomByExternal;
    m_residueExternal = source.m_residueExternal;
    m_residueByExternal = source.m_residueByExternal;
    m_partExternal = source.m_partExternal;
    m_partByExternal = source.m_partByExternal;
    m_chainExternal = source.m_chainExternal;
    m_chainByExternal = source.m_chainByExternal;

    m_pointCharges.clear();
    m_pointChargeIndex.clear();
    m_pointChargeExternal.clear();
    m_pointChargeByExternal.clear();
    for (const auto &[q, ext] : keptCharges)
        addPointCharge(q, ext);

    rebuildAtomAndBondIndices();
    rebuildResidueIndices();
    rebuildChainIndex();
    rebuildPartIndices();
    rebuildCenterIndex();
}

// --- Boundary UUID codec ---

QString Document::externalId(AtomId id) const {
    return externalFor(id, AtomTag, m_namespaceSeed, m_atomExternal);
}

QString Document::externalId(ResidueId id) const {
    return externalFor(id, ResidueTag, m_namespaceSeed, m_residueExternal);
}

QString Document::externalId(PartId id) const {
    return externalFor(id, PartTag, m_namespaceSeed, m_partExternal);
}

QString Document::externalId(ChainId id) const {
    return externalFor(id, ChainTag, m_namespaceSeed, m_chainExternal);
}

QString Document::externalId(PointChargeId id) const {
    return externalFor(id, PointChargeTag, m_namespaceSeed, m_pointChargeExternal);
}

Ids Document::externalIds(const AtomIds &ids) const {
    Ids out;
    out.reserve(ids.size());
    for (AtomId id : ids)
        out << externalId(id);
    return out;
}

AtomId Document::resolveAtom(QStringView external) const {
    return resolveHandle(external, AtomTag, m_namespaceSeed, m_atomExternal, m_atomByExternal, m_atomIndex);
}

ResidueId Document::resolveResidue(QStringView external) const {
    return resolveHandle(external, ResidueTag, m_namespaceSeed, m_residueExternal, m_residueByExternal,
                         m_residueIndex);
}

PartId Document::resolvePart(QStringView external) const {
    return resolveHandle(external, PartTag, m_namespaceSeed, m_partExternal, m_partByExternal, m_partIndex);
}

ChainId Document::resolveChain(QStringView external) const {
    return resolveHandle(external, ChainTag, m_namespaceSeed, m_chainExternal, m_chainByExternal,
                         m_chainIndex);
}

PointChargeId Document::resolvePointCharge(QStringView external) const {
    return resolveHandle(external, PointChargeTag, m_namespaceSeed, m_pointChargeExternal,
                         m_pointChargeByExternal, m_pointChargeIndex);
}

AtomIds Document::resolveAtoms(const Ids &externals) const {
    AtomIds out;
    out.reserve(externals.size());
    for (const auto &s : externals) {
        const AtomId id = resolveAtom(s);
        if (!id.valid())
            fail(tr("原子が見つかりません: %1").arg(s));
        out.append(id);
    }
    return out;
}

void Document::renameExternalIds(const QHash<QString, QString> &renamed) {
    if (renamed.isEmpty())
        return;
    auto remapTable = [&]<typename IdType>(uint8_t tag, const QHash<IdType, int> &index,
                                           QHash<IdType, QString> &overrides,
                                           QHash<QString, IdType> &byExternal) {
        QVector<std::pair<IdType, QString>> updates;
        for (auto it = renamed.cbegin(); it != renamed.cend(); ++it) {
            const IdType id = resolveHandle(it.key(), tag, m_namespaceSeed, overrides, byExternal, index);
            if (id.valid() && it.value() != it.key())
                updates.append({id, it.value()});
        }
        for (const auto &[id, _] : updates)
            dropExternalMapping(id, overrides, byExternal);
        for (const auto &[id, nextExt] : updates) {
            if (nextExt != formatNativeId(tag, id.value)) {
                overrides.insert(id, nextExt);
                byExternal.insert(nextExt, id);
            }
        }
    };
    remapTable(AtomTag, m_atomIndex, m_atomExternal, m_atomByExternal);
    remapTable(ResidueTag, m_residueIndex, m_residueExternal, m_residueByExternal);
    remapTable(PartTag, m_partIndex, m_partExternal, m_partByExternal);
    remapTable(ChainTag, m_chainIndex, m_chainExternal, m_chainByExternal);
    remapTable(PointChargeTag, m_pointChargeIndex, m_pointChargeExternal, m_pointChargeByExternal);
    project::renameAtomReferences(m_data, renamed);
}

// --- Validation & summaries ---

namespace {
QStringList validateStructure(const Document &d) {
    QStringList errors;
    QSet<AtomId> seen;
    QSet<QByteArray> positions;
    for (const auto &a : d.atoms()) {
        if (!a.id.valid() || seen.contains(a.id))
            errors << tr("原子IDが空または重複しています。");
        seen.insert(a.id);
        // Coordinates stay within 10^6 Å, as in results: far beyond any molecule, and safe in grids.
        if (!a.position.allFinite() || a.position.cwiseAbs().maxCoeff() > 1e6 || !std::isfinite(a.mass) ||
            a.mass < 0 || a.isotope < 0 || a.radical < 0)
            errors << tr("原子の座標・属性が不正です。");
        const auto pos = positionKey(a.position);
        if (positions.contains(pos))
            errors << tr("2つの原子が同じ位置に重なっています。");
        positions.insert(pos);
        if (a.isotope && (a.isotope < element(a.element).number || a.mass > 0))
            errors << tr("同位体の指定が不正です。");
    }
    for (const auto &part : d.parts()) {
        for (AtomId id : part.atoms)
            if (!seen.contains(id))
                errors << tr("部品の原子参照が不正です。");
        if (part.connections.isEmpty() && part.hapto.isEmpty())
            continue;
        const QSet<AtomId> members(part.atoms.begin(), part.atoms.end());
        for (AtomId id : part.connections)
            if (!members.contains(id))
                errors << tr("部品の接続点が不正です。");
        for (const auto &group : part.hapto)
            if (group.size() < 2 ||
                std::any_of(group.begin(), group.end(), [&](AtomId id) { return !members.contains(id); }))
                errors << tr("部品のη配位の原子群が不正です。");
    }
    for (const auto &r : d.residues())
        for (AtomId id : r.atoms)
            if (!seen.contains(id))
                errors << tr("残基の原子参照が不正です。");
    for (const auto &c : d.centers()) {
        if (!seen.contains(c.atom))
            errors << tr("配位中心の参照が不正です。");
        for (const auto &site : c.sites) {
            for (AtomId donor : site.donors)
                if (!seen.contains(donor))
                    errors << tr("配位サイトの参照が不正です。");
            if (site.part.valid() && !d.findPart(site.part))
                errors << tr("配位サイトの参照が不正です。");
            if (!site.direction.allFinite())
                errors << tr("配位サイトの座標が不正です。");
            else if (site.direction.norm() < 1e-8 || !(site.distance > 0))
                errors << tr("配位サイトの方向・距離が不正です。");
        }
    }
    QSet<BondKey> pairs;
    for (const auto &b : d.bonds()) {
        if (!seen.contains(b.a) || !seen.contains(b.b) || b.a == b.b)
            errors << tr("結合の参照が不正です。");
        const BondKey pair = bondKey(b.a, b.b);
        if (pairs.contains(pair))
            errors << tr("結合が重複しています。");
        pairs.insert(pair);
    }
    for (const auto &q : d.pointCharges()) {
        if (!q.position.allFinite() || q.position.cwiseAbs().maxCoeff() > 1e6)
            errors << tr("点電荷の座標が不正です。");
        if (!std::isfinite(q.charge))
            errors << tr("点電荷が不正です。");
    }
    errors.removeDuplicates();
    return errors;
}

QStringList residueErrors(const Document &d) {
    QHash<ResidueId, ChainId> chainOf;
    for (const auto &r : d.residues()) {
        if (!r.id.valid() || chainOf.contains(r.id))
            return {tr("残基IDが空または重複しています。")};
        chainOf.insert(r.id, r.chain);
    }
    QSet<ResidueId> listed;
    for (const auto &c : d.chains())
        for (ResidueId rid : c.residues) {
            if (!chainOf.contains(rid) || chainOf.value(rid) != c.id || listed.contains(rid))
                return {tr("鎖の残基参照が不正です。")};
            listed.insert(rid);
        }
    for (const auto &r : d.residues())
        if (r.chain.valid() && !listed.contains(r.id))
            return {tr("鎖の残基参照が不正です。")};
    return {};
}
} // namespace

QStringList Document::validate() const {
    // Settings edits leave the structure shared, and its checks need not run again.
    thread_local Memo<StructureSnapshot, QStringList, 2> memo;
    const StructureSnapshot snapshot{m_atoms, m_bonds,   m_residues,    m_chains,
                                     m_parts, m_centers, m_pointCharges};
    return memo.get(snapshot, [&] { return validateStructure(*this) + residueErrors(*this); });
}

QString Document::formula() const {
    QMap<QString, int> counts;
    for (const auto &a : m_atoms)
        if (!a.ghost)
            counts[a.element]++;
    auto keys = counts.keys();
    if (counts.contains("C")) {
        keys.removeAll("C");
        keys.removeAll("H");
        keys.prepend("H");
        keys.prepend("C");
    }
    QString out;
    for (const auto &s : keys)
        if (counts[s])
            out += s + (counts[s] == 1 ? "" : QString::number(counts[s]));
    return out;
}

int Document::formalCharge() const {
    int n = 0;
    for (const auto &a : m_atoms)
        if (!a.ghost)
            n += a.charge;
    return n;
}

bool Document::hasCenters() const {
    return std::any_of(m_centers.begin(), m_centers.end(),
                       [this](const Center &c) { return contains(c.atom); });
}

int Document::expectedCharge() const {
    int n = 0;
    QSet<AtomId> counted;
    for (const auto &c : m_centers)
        if (contains(c.atom) && !counted.contains(c.atom)) {
            counted.insert(c.atom);
            n += c.oxidation;
        }
    for (const auto &a : m_atoms)
        if (!a.ghost && !counted.contains(a.id))
            n += a.charge;
    return n;
}

// --- Serialization (v2 canonical write, v1 + v2 read with migration) ---

QJsonObject Document::toJson() const {
    auto o = m_data;
    QJsonArray atomRows;
    for (const auto &a : m_atoms)
        atomRows.append(atomToJson(a, externalId(a.id)));
    o["atoms"] = atomRows;

    QJsonArray bondRows;
    for (const auto &b : m_bonds)
        bondRows.append(QJsonObject{{"a", externalId(b.a)},
                                    {"b", externalId(b.b)},
                                    {"kind", bondKindName(b.kind)},
                                    {"source", bondSourceName(b.source)},
                                    {"stereo", b.stereo}});
    o["bonds"] = bondRows;

    QJsonArray residueRows;
    for (const auto &r : m_residues) {
        auto ro = r.extra;
        QJsonObject names;
        for (auto it = r.atoms.cbegin(); it != r.atoms.cend(); ++it)
            names[it.key()] = externalId(it.value());
        ro["id"] = externalId(r.id);
        ro["code"] = r.code;
        ro["atoms"] = names;
        ro["chain"] = r.chain.valid() ? externalId(r.chain) : QString();
        ro["number"] = r.number;
        ro["insertion_code"] = r.insertionCode;
        ro["chirality"] = r.chirality;
        ro["state"] = r.state;
        ro["n_terminal"] = terminalStateName(r.nTerminal);
        ro["c_terminal"] = terminalStateName(r.cTerminal);
        if (r.secondaryStructure != SecondaryStructure::Unknown)
            ro["secondary_structure"] = secondaryStructureName(r.secondaryStructure);
        ro["matched"] = r.matched;
        ro["modified"] = r.modified;
        ro["metadata"] = r.metadata;
        residueRows.append(ro);
    }
    o["residues"] = residueRows;

    QJsonObject sequences;
    for (const auto &c : m_chains) {
        QJsonArray seq;
        for (ResidueId rid : c.residues)
            seq.append(externalId(rid));
        sequences[externalId(c.id)] = seq;
    }
    o["chains"] = sequences;

    QJsonArray partRows;
    for (const auto &p : m_parts) {
        auto po = p.extra;
        po["id"] = externalId(p.id);
        po["template"] = p.templateId;
        po["name_ja"] = p.nameJa;
        po["name_en"] = p.nameEn;
        po["category"] = templateCategoryName(p.category);
        po["atoms"] = idsToJson(externalIds(p.atoms));
        po["connections"] = idsToJson(externalIds(p.connections));
        if (!p.hapto.isEmpty()) {
            QJsonArray groups;
            for (const auto &g : p.hapto)
                groups.append(idsToJson(externalIds(g)));
            po["hapto"] = groups;
        }
        if (p.twist != 0)
            po["twist"] = p.twist;
        if (p.fitted)
            po["fitted"] = true;
        if (!p.customTemplateJson.isEmpty())
            po["custom_template"] = p.customTemplateJson;
        if (!p.metadata.isEmpty())
            po["metadata"] = p.metadata;
        partRows.append(po);
    }
    o["parts"] = partRows;

    QJsonArray centerRows;
    for (const auto &c : m_centers) {
        auto co = c.extra;
        QJsonArray siteRows;
        for (const auto &site : c.sites) {
            auto so = site.extra;
            so["direction"] = vectorToJson(site.direction);
            so["distance"] = site.distance;
            if (site.occupied()) {
                so["part"] = externalId(site.part);
                so["donors"] = idsToJson(externalIds(site.donors));
            }
            siteRows.append(so);
        }
        co["atom"] = externalId(c.atom);
        co["geometry"] = c.geometry;
        co["oxidation"] = c.oxidation;
        co["sites"] = siteRows;
        centerRows.append(co);
    }
    o["centers"] = centerRows;

    QJsonArray chargeRows;
    for (const auto &q : m_pointCharges) {
        auto qo = q.extra;
        qo["id"] = externalId(q.id);
        qo["position"] = vectorToJson(q.position);
        qo["charge"] = q.charge;
        qo["source"] = q.source;
        qo["source_unit"] = q.sourceUnit;
        chargeRows.append(qo);
    }
    o["point_charges"] = chargeRows;

    o["charge"] = m_charge;
    o["multiplicity"] = m_multiplicity;
    return o;
}

Document Document::fromJson(const QJsonObject &o, int schemaVersion) {
    if (o["units"] != "angstrom")
        fail(tr("プロジェクトの座標単位はangstromである必要があります。"));
    Document d;
    if (const auto parsed = parseHex128(o["id"].toString()))
        if (parsed->first != 0)
            d.m_namespaceSeed = parsed->first;

    d.m_data = o;
    for (const auto *key : {"atoms", "bonds", "residues", "chains", "parts", "centers", "point_charges",
                            "charge", "multiplicity"})
        d.m_data.remove(key);
    d.m_charge = o["charge"].toInt();
    d.m_multiplicity = o["multiplicity"].toInt(1);

    // 1. Atoms
    for (const auto &v : o["atoms"].toArray()) {
        const auto ao = v.toObject();
        const QString extId = ao["id"].toString();
        if (extId.isEmpty())
            fail(tr("原子IDが空または重複しています。"));
        d.addAtom(atomFromJsonObject(ao), extId);
    }

    // 2. Bonds
    for (const auto &v : o["bonds"].toArray()) {
        const auto bo = v.toObject();
        const AtomId a = d.resolveAtom(bo["a"].toString());
        const AtomId b = d.resolveAtom(bo["b"].toString());
        if (!a.valid() || !b.valid() || a == b)
            fail(tr("結合の参照が不正です。"));
        const auto kind = parseBondKind(bo["kind"].toString("single"));
        if (!kind)
            fail(tr("結合種類が不正です。"));
        if (d.bond(a, b))
            fail(tr("結合が重複しています。"));
        d.appendBondUnchecked(
            Bond{a, b, *kind, bo["stereo"].toString(), parseBondSource(bo["source"].toString("explicit"))});
    }

    // 3. Chains & Residues
    const auto sequences = o["chains"].toObject();
    QHash<QString, ChainId> chainByExt;
    for (auto it = sequences.begin(); it != sequences.end(); ++it)
        chainByExt.insert(it.key(), d.createChain(it.key()));

    for (const auto &v : o["residues"].toArray()) {
        const auto ro = v.toObject();
        const QString extId = ro["id"].toString();
        if (extId.isEmpty() || d.resolveResidue(extId).valid())
            fail(tr("残基IDが空または重複しています。"));
        Residue r;
        r.code = ro["code"].toString();
        const auto names = ro["atoms"].toObject();
        for (auto it = names.begin(); it != names.end(); ++it) {
            const AtomId aid = d.resolveAtom(it.value().toString());
            if (!aid.valid())
                fail(tr("残基の原子参照が不正です。"));
            r.atoms.insert(it.key(), aid);
        }
        const QString chainExt = ro["chain"].toString();
        if (!chainExt.isEmpty()) {
            if (!chainByExt.contains(chainExt))
                fail(tr("鎖の残基参照が不正です。"));
            r.chain = chainByExt.value(chainExt);
        }
        r.number = ro["number"].toInt();
        r.insertionCode = ro["insertion_code"].toString();
        r.chirality = ro["chirality"].toString(r.chirality);
        r.state = ro["state"].toString(r.state);
        r.nTerminal =
            parseTerminalState(ro["n_terminal"].toString("neutral")).value_or(TerminalState::Neutral);
        r.cTerminal =
            parseTerminalState(ro["c_terminal"].toString("neutral")).value_or(TerminalState::Neutral);
        r.secondaryStructure = parseSecondaryStructure(ro["secondary_structure"].toString());
        r.matched = ro["matched"].toBool(r.matched);
        r.modified = ro["modified"].toBool();
        r.metadata = ro["metadata"].toObject();
        r.extra = unknownFields(ro, {"id", "code", "atoms", "chain", "number", "insertion_code", "chirality",
                                     "state", "n_terminal", "c_terminal", "secondary_structure", "matched",
                                     "modified", "metadata"});
        d.addResidue(std::move(r), extId);
    }

    for (auto it = sequences.begin(); it != sequences.end(); ++it) {
        const ChainId cid = chainByExt.value(it.key());
        ResidueIds seq;
        for (const auto &rv : it.value().toArray()) {
            const ResidueId rid = d.resolveResidue(rv.toString());
            if (!rid.valid())
                fail(tr("鎖の残基参照が不正です。"));
            seq.append(rid);
        }
        d.setChainResidues(cid, seq);
    }

    // 4. Parts (v1 migration lifts coordination/template metadata into typed fields)
    const auto resolvePartAtom = [&](const QString &ext, const char *errMsg) {
        const AtomId aid = d.resolveAtom(ext);
        if (!aid.valid())
            fail(tr(errMsg));
        return aid;
    };
    for (const auto &v : o["parts"].toArray()) {
        const auto po = v.toObject();
        const QString extId = po["id"].toString();
        Part p;
        p.templateId = po["template"].toString();
        for (const auto &av : po["atoms"].toArray())
            p.atoms.append(resolvePartAtom(av.toString(), QT_TR_NOOP("部品の原子参照が不正です。")));
        for (const auto &cv : po["connections"].toArray())
            p.connections.append(resolvePartAtom(cv.toString(), QT_TR_NOOP("部品の接続点が不正です。")));
        p.metadata = po["metadata"].toObject();

        const auto readHapto = [&](const QJsonArray &groups) {
            for (const auto &gv : groups) {
                AtomIds members;
                for (const auto &mv : gv.toArray())
                    members.append(
                        resolvePartAtom(mv.toString(), QT_TR_NOOP("部品のη配位の原子群が不正です。")));
                p.hapto.append(std::move(members));
            }
        };

        if (schemaVersion == 1) {
            p.nameJa = p.metadata.take("name_ja").toString();
            p.nameEn = p.metadata.take("name_en").toString();
            if (const auto cat = parseTemplateCategory(p.metadata.take("category").toString()))
                p.category = *cat;
            if (p.metadata.contains("hapto"))
                readHapto(p.metadata.take("hapto").toArray());
            p.twist = p.metadata.take("twist").toDouble();
            p.fitted = p.metadata.take("fitted").toBool();
            if (p.metadata["template_data"].isObject())
                p.customTemplateJson = p.metadata.take("template_data").toObject();
            p.metadata.remove("coordination_center");
            p.metadata.remove("sites");
            p.extra = unknownFields(po, {"id", "template", "atoms", "connections", "metadata"});
        } else {
            p.nameJa = po["name_ja"].toString();
            p.nameEn = po["name_en"].toString();
            if (const auto cat = parseTemplateCategory(po["category"].toString()))
                p.category = *cat;
            if (po.contains("hapto"))
                readHapto(po["hapto"].toArray());
            p.twist = po["twist"].toDouble();
            p.fitted = po["fitted"].toBool();
            p.customTemplateJson = po["custom_template"].toObject();
            p.extra =
                unknownFields(po, {"id", "template", "name_ja", "name_en", "category", "atoms", "connections",
                                   "hapto", "twist", "fitted", "custom_template", "metadata"});
        }
        d.addPart(std::move(p), extId);
    }

    // 5. Centers (v1 migration upgrades single `donor` + part hapto into site `donors`)
    for (const auto &v : o["centers"].toArray()) {
        const auto co = v.toObject();
        const AtomId centerAtom = d.resolveAtom(co["atom"].toString());
        if (!centerAtom.valid())
            fail(tr("配位中心の参照が不正です。"));
        Center c;
        c.atom = centerAtom;
        c.geometry = co["geometry"].toString();
        c.oxidation = co["oxidation"].toInt();
        for (const auto &sv : co["sites"].toArray()) {
            const auto so = sv.toObject();
            CoordinationSite site;
            try {
                site.direction = vectorFromJson(so["direction"]);
            } catch (const std::exception &) {
                fail(tr("配位サイトの座標が不正です。"));
            }
            site.distance = so["distance"].toDouble();
            const QString partExt = so["part"].toString();
            if (!partExt.isEmpty()) {
                site.part = d.resolvePart(partExt);
                if (!site.part.valid())
                    fail(tr("配位サイトの参照が不正です。"));
            }
            if (schemaVersion == 1) {
                const QString donorExt = so["donor"].toString();
                if (!donorExt.isEmpty()) {
                    const AtomId donorId = d.resolveAtom(donorExt);
                    if (!donorId.valid())
                        fail(tr("配位サイトの参照が不正です。"));
                    bool matchedHapto = false;
                    if (const auto *part = d.findPart(site.part)) {
                        for (const auto &group : part->hapto)
                            if (group.contains(donorId)) {
                                site.donors = group;
                                matchedHapto = true;
                                break;
                            }
                    }
                    if (!matchedHapto)
                        site.donors = {donorId};
                }
                site.extra = unknownFields(so, {"direction", "distance", "donor", "part"});
            } else {
                for (const auto &dv : so["donors"].toArray()) {
                    const AtomId donorId = d.resolveAtom(dv.toString());
                    if (!donorId.valid())
                        fail(tr("配位サイトの参照が不正です。"));
                    site.donors.append(donorId);
                }
                site.extra = unknownFields(so, {"direction", "distance", "part", "donors"});
            }
            c.sites.append(std::move(site));
        }
        c.extra = unknownFields(co, {"atom", "geometry", "oxidation", "sites"});
        d.setCenter(std::move(c));
    }

    // 6. Point charges
    for (const auto &v : o["point_charges"].toArray()) {
        const auto qo = v.toObject();
        PointCharge q;
        try {
            q.position = vectorFromJson(qo["position"]);
        } catch (const std::exception &) {
            fail(tr("点電荷の座標が不正です。"));
        }
        if (!qo["charge"].isDouble())
            fail(tr("点電荷が不正です。"));
        q.charge = qo["charge"].toDouble();
        q.source = qo["source"].toString();
        q.sourceUnit = qo["source_unit"].toString();
        q.extra = unknownFields(qo, {"id", "position", "charge", "source", "source_unit"});
        d.addPointCharge(std::move(q), qo["id"].toString());
    }

    const auto errors = d.validate();
    if (!errors.isEmpty())
        fail(errors.join('\n'));
    return d;
}

QJsonObject Document::project() const {
    auto o = m_envelope;
    o["format"] = "molforma-project";
    o["version"] = 2;
    o["coordinate_units"] = "angstrom";
    o["document"] = toJson();
    return o;
}

Document Document::fromProject(const QJsonObject &o) {
    const int version = o["version"].toInt();
    if (o["format"] != "molforma-project" || (version != 1 && version != 2) ||
        o["coordinate_units"] != "angstrom")
        fail(tr("MolFormaプロジェクト（.molforma.json、version 1 または 2）を指定してください。"));
    Document d = fromJson(o["document"].toObject(), version);
    d.m_envelope = unknownFields(o, {"format", "version", "coordinate_units", "document"});
    return d;
}
} // namespace mf
