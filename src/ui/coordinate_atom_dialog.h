// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "model/units.h"
#include <optional>
class QWidget;
namespace mf {
// Modal dialog to append one atom at explicit coordinates (in Å or Bohr).
// Performs lightweight nearest-atom/field validation per keystroke and full Document::validate() on accept.
std::optional<Atom> askCoordinateAtom(QWidget *parent, const Document &document, CoordinateUnit unit);
} // namespace mf
