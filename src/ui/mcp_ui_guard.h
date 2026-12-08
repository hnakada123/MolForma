// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mcp/policy.h"
#include <QByteArray>
#include <QJsonObject>
#include <QString>
class QObject;
namespace mf {
// Ownership, protected-subtree, path-policy and atomic output helpers shared by the MCP GUI bridge.
bool belongsTo(const QObject *object, const QObject *root);
bool isProtectedObject(const QObject *object);
QString blockedReason(const QObject *object, const QString &tool, const McpPolicy &policy);
void checkGuiToolPaths(const QString &name, const QJsonObject &args, const McpPolicy &policy);
void writeGuiOutput(const QString &path, const QByteArray &bytes, bool overwrite);
} // namespace mf
