// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

// Shared JSON Schema (2020-12) builders and validator used across src/mcp and src/ui/mcp_gui*.
namespace mf::mcp_detail {
// The parts the schemas of the tools are made of.
QJsonObject type(const QString &name, const QString &description = {});
QJsonObject choice(const QStringList &values, const QString &description = {});
QJsonObject integer(int lo, int hi, const QString &description = {});
QJsonObject number(double lo, double hi, const QString &description = {});
QJsonObject array(const QJsonObject &item, int maximum = 10000);
QJsonObject vectorSchema(); // Three numbers.
QJsonObject idsSchema();    // One or more strings, each once.
QJsonObject object(const QJsonObject &properties, const QStringList &required);
QJsonObject strings();
// Fails with the path of the first value that does not fit (types, ranges, enum, minLength,
// minProperties, required and unknown properties, array lengths and unique items). Only schemas of
// this server: no client-supplied schema and no $ref is evaluated.
void validateValue(const QJsonValue &value, const QJsonObject &schema, const QString &path);
} // namespace mf::mcp_detail
