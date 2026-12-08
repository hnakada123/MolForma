// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/nwchem_plan.h"
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <memory>
#include <optional>
#include <variant>

namespace mf {

// Resolved electronic/physical facts of a Document + NwchemConfig, computed once and shared by
// validation and NwchemDeck construction (replacing ad-hoc re-derivation across passes).
struct ResolvedCalculation {
    int realAtoms = 0, fixedAtoms = 0, ghostAtoms = 0, movableAtoms = 0;
    int electrons = 0, alphaElectrons = 0, betaElectrons = 0;
    int ecpElectrons = 0, frozenOrbitals = 0;
    bool closedShell = true, openShell = false;
    bool numericalFrequencies = false;
    bool nonRelativisticBasis = false;
    NwchemReference reference = NwchemReference::Rhf;
    QString referenceKey; // Resolved "rhf" | "uhf" | "rohf" (or invalid raw string for validation)
    BasisFunctionKind basisFunctions = BasisFunctionKind::Spherical;
    QString effectiveTheory; // "scf" | "dft" | "mp2" | "ccsd" | "ccsd(t)"
    QSet<QString> elements, realElements, ghostElements, ecpElements;
    QSet<QString> unsupportedBasis, unfittedElements, ecpLibraries;
    QVector<QVector<int>> bsseMonomers;
    std::optional<Document> followupDoc;
    std::unique_ptr<ResolvedCalculation> followup;
    CalculationSignature signature;

    ResolvedCalculation() = default;
    ResolvedCalculation(const ResolvedCalculation &other);
    ResolvedCalculation &operator=(const ResolvedCalculation &other);
    ResolvedCalculation(ResolvedCalculation &&) noexcept = default;
    ResolvedCalculation &operator=(ResolvedCalculation &&) noexcept = default;
};

ResolvedCalculation resolveCalculation(const Document &document, const NwchemConfig &config);

// Single line of generated NWChem input text (without trailing '\n') with provenance metadata.
struct DeckLine {
    QString text = {};
    bool advanced = false;
    bool extra = false;
    QStringList settingKeys = {};
};

// Top-level NWChem directive or block ("geometry", "basis", "dft", "property", ...) with its lines.
struct DeckBlock {
    QString keyword = {}, title = {}, setting = {}, group = {};
    QList<SettingTarget> targets = {SettingTarget::Calculation};
    QVector<DeckLine> lines = {};
    bool leadingBlank = false;
};

// One generated NWChem task statement ("task dft optimize") in its phase.
struct DeckTask {
    NwchemTaskPhase phase = NwchemTaskPhase::Main;
    QString command = {};
    bool generated = true;
    bool skipped = false;
    bool isFrequency = false;
    bool advanced = false;
    QString setting = {};
    QString group = {};
    QStringList settingKeys = {};
};

// Unchecked user additional input ("extra_input" or "extra_tasks") and its parsed task lines.
struct DeckExtra {
    QString key = {}; // "extra_input" | "extra_tasks"
    QString rawText = {};
    NwchemTaskPhase phase = NwchemTaskPhase::Before;
    QStringList parsedTaskCommands = {};
};

// Single intermediate representation (IR) for all 12 NWChem calculation phases (Before .. After).
// Both nwchemTaskPlan() and generateNwchemInput() are pure projections of this deck.
struct NwchemDeck {
    using Item = std::variant<DeckBlock, DeckTask, DeckLine, DeckExtra>;
    QVector<Item> items;
};

// Builds the complete 12-phase deck (including restart continue skipping).
// With planOnly = true, omits full geometry/basis/method block bodies so task plans can be projected
// safely during validation even when geometry/NEB/scan inputs are incomplete.
NwchemDeck buildNwchemDeck(const Document &document, const NwchemConfig &config,
                           const ResolvedCalculation &resolved, bool planOnly = false);

// Pure projection: extracts the ordered task plan from a deck.
NwchemTaskPlan projectTaskPlan(const NwchemDeck &deck);

// Pure projection: renders the input text and outline from a deck with exact provenance line numbers.
NwchemGeneratedInput renderNwchemDeck(const NwchemDeck &deck);

} // namespace mf
