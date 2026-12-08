// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mcp/policy.h"
#include <QJsonObject>
#include <QString>
class QObject;
class QWidget;
namespace mf {
// Executes native Qt widget/action input tools (ui_activate, ui_set_value, ui_select, ui_edit_cell,
// ui_file_dialog, ui_input) against a resolved target inside window. Returns true if name was handled.
bool executeUiAction(QWidget &window, QObject *object, const QString &name, const QJsonObject &args,
                     const McpPolicy &policy);
} // namespace mf
