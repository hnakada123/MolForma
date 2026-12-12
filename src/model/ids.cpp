// SPDX-License-Identifier: GPL-2.0-or-later
#include "model/ids.h"

namespace mf {
QString bondKindName(BondKind kind) {
    switch (kind) {
    case BondKind::Single:
        return QStringLiteral("single");
    case BondKind::Double:
        return QStringLiteral("double");
    case BondKind::Triple:
        return QStringLiteral("triple");
    case BondKind::Aromatic:
        return QStringLiteral("aromatic");
    case BondKind::Dative:
        return QStringLiteral("dative");
    }
    return QStringLiteral("single");
}

std::optional<BondKind> parseBondKind(QStringView text) {
    if (text == u"single")
        return BondKind::Single;
    if (text == u"double")
        return BondKind::Double;
    if (text == u"triple")
        return BondKind::Triple;
    if (text == u"aromatic")
        return BondKind::Aromatic;
    if (text == u"dative")
        return BondKind::Dative;
    return std::nullopt;
}

double bondKindOrder(BondKind kind) {
    switch (kind) {
    case BondKind::Single:
        return 1.0;
    case BondKind::Double:
        return 2.0;
    case BondKind::Triple:
        return 3.0;
    case BondKind::Aromatic:
        return 1.5;
    case BondKind::Dative:
        return 0.0;
    }
    return 1.0;
}

QString bondSourceName(BondSource source) {
    switch (source) {
    case BondSource::Explicit:
        return QStringLiteral("explicit");
    case BondSource::Template:
        return QStringLiteral("template");
    case BondSource::Distance:
        return QStringLiteral("distance");
    case BondSource::Import:
        return QStringLiteral("import");
    case BondSource::Perceived:
        return QStringLiteral("perceived");
    }
    return QStringLiteral("explicit");
}

BondSource parseBondSource(QStringView text) {
    if (text == u"template")
        return BondSource::Template;
    if (text == u"distance")
        return BondSource::Distance;
    if (text == u"import")
        return BondSource::Import;
    if (text == u"perceived")
        return BondSource::Perceived;
    return BondSource::Explicit;
}

QString terminalStateName(TerminalState state) {
    switch (state) {
    case TerminalState::Neutral:
        return QStringLiteral("neutral");
    case TerminalState::Charged:
        return QStringLiteral("charged");
    case TerminalState::Internal:
        return QStringLiteral("internal");
    case TerminalState::Ace:
        return QStringLiteral("ACE");
    case TerminalState::Nme:
        return QStringLiteral("NME");
    }
    return QStringLiteral("neutral");
}

std::optional<TerminalState> parseTerminalState(QStringView text) {
    if (text == u"neutral")
        return TerminalState::Neutral;
    if (text == u"charged")
        return TerminalState::Charged;
    if (text == u"internal")
        return TerminalState::Internal;
    if (text == u"ACE")
        return TerminalState::Ace;
    if (text == u"NME")
        return TerminalState::Nme;
    return std::nullopt;
}

QString templateCategoryName(TemplateCategory category) {
    switch (category) {
    case TemplateCategory::Skeleton:
        return QStringLiteral("skeleton");
    case TemplateCategory::Substituent:
        return QStringLiteral("substituent");
    case TemplateCategory::Ligand:
        return QStringLiteral("ligand");
    case TemplateCategory::Cap:
        return QStringLiteral("cap");
    case TemplateCategory::Amino:
        return QStringLiteral("amino");
    }
    return QStringLiteral("skeleton");
}

std::optional<TemplateCategory> parseTemplateCategory(QStringView text) {
    if (text == u"skeleton")
        return TemplateCategory::Skeleton;
    if (text == u"substituent")
        return TemplateCategory::Substituent;
    if (text == u"ligand")
        return TemplateCategory::Ligand;
    if (text == u"cap")
        return TemplateCategory::Cap;
    if (text == u"amino")
        return TemplateCategory::Amino;
    return std::nullopt;
}

QString secondaryStructureName(SecondaryStructure structure) {
    switch (structure) {
    case SecondaryStructure::Unknown:
        return QString();
    case SecondaryStructure::Coil:
        return QStringLiteral("coil");
    case SecondaryStructure::Helix:
        return QStringLiteral("helix");
    case SecondaryStructure::Sheet:
        return QStringLiteral("sheet");
    }
    return QString();
}

SecondaryStructure parseSecondaryStructure(QStringView text) {
    if (text == u"coil")
        return SecondaryStructure::Coil;
    if (text == u"helix")
        return SecondaryStructure::Helix;
    if (text == u"sheet")
        return SecondaryStructure::Sheet;
    return SecondaryStructure::Unknown;
}
} // namespace mf
