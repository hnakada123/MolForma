// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QString>
#include <optional>
#include <utility>

class QWidget;

namespace mf {
// Modal editor for pasting custom NWChem basis and ECP text (e.g., from Basis Set Exchange) with live
// syntax validation. Returns {basis, ecp} when accepted, or std::nullopt when cancelled.
std::optional<std::pair<QString, QString>> askPastedBasis(QWidget *parent, const QString &currentBasis,
                                                          const QString &currentEcp);
} // namespace mf
