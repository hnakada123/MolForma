// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QHashFunctions>
#include <QString>
#include <QStringView>
#include <QVector>
#include <compare>
#include <cstdint>
#include <optional>

namespace mf {
template <typename Tag> struct EntityId {
    uint64_t value = 0;
    constexpr bool valid() const noexcept {
        return value != 0;
    }
    constexpr explicit operator bool() const noexcept {
        return value != 0;
    }
    constexpr auto operator<=>(const EntityId &) const noexcept = default;
};

template <typename Tag> inline size_t qHash(EntityId<Tag> id, size_t seed = 0) noexcept {
    return ::qHash(id.value, seed);
}

using AtomId = EntityId<struct AtomTag>;
using ResidueId = EntityId<struct ResidueTag>;
using PartId = EntityId<struct PartTag>;
using ChainId = EntityId<struct ChainTag>;
using PointChargeId = EntityId<struct PointChargeTag>;

using AtomIds = QVector<AtomId>;
using ResidueIds = QVector<ResidueId>;
using PartIds = QVector<PartId>;
using ChainIds = QVector<ChainId>;
using PointChargeIds = QVector<PointChargeId>;

enum class BondKind : uint8_t { Single, Double, Triple, Aromatic, Dative };
enum class BondSource : uint8_t { Explicit, Template, Distance, Import, Perceived };
enum class TerminalState : uint8_t { Neutral, Charged, Internal, Ace, Nme };
enum class TemplateCategory : uint8_t { Skeleton, Substituent, Ligand, Cap, Amino };
enum class SecondaryStructure : uint8_t { Unknown, Coil, Helix, Sheet };

QString bondKindName(BondKind kind);
std::optional<BondKind> parseBondKind(QStringView text);
double bondKindOrder(BondKind kind);

QString bondSourceName(BondSource source);
BondSource parseBondSource(QStringView text);

QString terminalStateName(TerminalState state);
std::optional<TerminalState> parseTerminalState(QStringView text);

QString templateCategoryName(TemplateCategory category);
std::optional<TemplateCategory> parseTemplateCategory(QStringView text);

QString secondaryStructureName(SecondaryStructure structure);
SecondaryStructure parseSecondaryStructure(QStringView text);
} // namespace mf
