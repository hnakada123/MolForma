// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/results.h"
#include <optional>

namespace mf {
// Typed accessors and boundary JSON projections for ResultData summaries.
// Internal C++ callers read ResultData's typed fields directly; boundary callers (MCP, golden
// digests, energy records) project to canonical JSON here.

std::optional<ResultFinalEnergy> resultFinalEnergy(const ResultData &data);
std::optional<bool> resultOptimizationConverged(const ResultData &data);
std::optional<ResultDipole> resultDipole(const ResultData &data);

// Resolves the molecule associated with dipole / polarizability without XYZ re-parsing.
const Document *resultDipoleGeometry(const ResultData &data);
const Document *resultPolarizabilityGeometry(const ResultData &data);

// Boundary JSON serializers for external schemas (MCP, energy records, golden comparisons).
QJsonObject resultFinalEnergyJson(const ResultFinalEnergy &energy);
QJsonObject resultBsseJson(const ResultBsse &bsse);
QJsonObject resultThresholdsJson(const ResultThresholds &thresholds);
QJsonArray resultThermochemistryJson(const QVector<ResultThermochemistry> &items);
QJsonObject resultPropertiesJson(const ResultData &data);
void applyResultPropertiesJson(ResultData &data, const QJsonObject &obj);
} // namespace mf
