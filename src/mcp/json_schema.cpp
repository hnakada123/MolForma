// SPDX-License-Identifier: GPL-2.0-or-later
#include "mcp/json_schema.h"
#include "foundation/error.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <cmath>
#include <limits>

namespace mf::mcp_detail {
QJsonObject type(const QString &name, const QString &description) {
    QJsonObject o{{"type", name}};
    if (!description.isEmpty())
        o["description"] = description;
    return o;
}
QJsonObject choice(const QStringList &values, const QString &description) {
    QJsonObject o{{"type", "string"}, {"enum", QJsonArray::fromStringList(values)}};
    if (!description.isEmpty())
        o["description"] = description;
    return o;
}
QJsonObject integer(int lo, int hi, const QString &description) {
    QJsonObject o{{"type", "integer"}, {"minimum", lo}, {"maximum", hi}};
    if (!description.isEmpty())
        o["description"] = description;
    return o;
}
QJsonObject number(double lo, double hi, const QString &description) {
    QJsonObject o{{"type", "number"}, {"minimum", lo}, {"maximum", hi}};
    if (!description.isEmpty())
        o["description"] = description;
    return o;
}
QJsonObject array(const QJsonObject &item, int maximum) {
    return {{"type", "array"}, {"items", item}, {"maxItems", maximum}};
}
QJsonObject vectorSchema() {
    return {{"type", "array"}, {"items", type("number")}, {"minItems", 3}, {"maxItems", 3}};
}
QJsonObject idsSchema() {
    return {{"type", "array"}, {"items", type("string")}, {"minItems", 1}, {"uniqueItems", true}};
}
// Validate the fixed schemas published by this server (JSON Schema 2020-12).
// No client-supplied schemas or remote $refs are evaluated.
void validateValue(const QJsonValue &value, const QJsonObject &schema, const QString &path) {
    const auto matches = [&](const QString &t) {
        if (t == "object")
            return value.isObject();
        if (t == "array")
            return value.isArray();
        if (t == "string")
            return value.isString();
        if (t == "boolean")
            return value.isBool();
        if (t == "integer") {
            if (!value.isDouble())
                return false;
            const double d = value.toDouble();
            return std::isfinite(d) && std::floor(d) == d && d >= double(std::numeric_limits<int>::min()) &&
                   d <= double(std::numeric_limits<int>::max());
        }
        if (t == "number")
            return value.isDouble() && std::isfinite(value.toDouble());
        if (t == "null")
            return value.isNull();
        return false;
    };
    const auto t = schema["type"];
    bool valid = !schema.contains("type") || matches(t.toString());
    for (const auto &alternative : t.toArray())
        valid |= matches(alternative.toString());
    if (!valid)
        fail(path + ": incorrect value type");
    if (value.isDouble() &&
        ((schema.contains("minimum") && value.toDouble() < schema["minimum"].toDouble()) ||
         (schema.contains("maximum") && value.toDouble() > schema["maximum"].toDouble()) ||
         (schema.contains("exclusiveMinimum") && value.toDouble() <= schema["exclusiveMinimum"].toDouble()) ||
         (schema.contains("exclusiveMaximum") && value.toDouble() >= schema["exclusiveMaximum"].toDouble())))
        fail(path + ": value out of range");
    if (value.isString() && schema.contains("minLength") &&
        value.toString().size() < schema["minLength"].toInt())
        fail(path + ": string is too short");
    if (schema.contains("enum") && !schema["enum"].toArray().contains(value))
        fail(path + ": unsupported value");
    if (value.isObject()) {
        const auto o = value.toObject(), properties = schema["properties"].toObject();
        if (schema.contains("minProperties") && o.size() < schema["minProperties"].toInt())
            fail(path + ": object has too few properties");
        for (auto required : schema["required"].toArray())
            if (!o.contains(required.toString()))
                fail(path + ": missing " + required.toString());
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (properties.contains(it.key()))
                validateValue(it.value(), properties[it.key()].toObject(), path + "." + it.key());
            else if (schema["additionalProperties"] == false)
                fail(path + ": unknown argument " + it.key());
        }
    }
    if (value.isArray()) {
        auto a = value.toArray();
        if (a.size() < schema["minItems"].toInt() ||
            (schema.contains("maxItems") && a.size() > schema["maxItems"].toInt()))
            fail(path + ": invalid array length");
        const bool unique = schema["uniqueItems"].toBool();
        QSet<QByteArray> seen;
        for (const auto &v : a) {
            validateValue(v, schema["items"].toObject(), path + "[]");
            if (unique) {
                const auto key = QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
                if (seen.contains(key))
                    fail(path + ": duplicate item");
                seen.insert(key);
            }
        }
    }
}
QJsonObject object(const QJsonObject &properties, const QStringList &required) {
    return {
        {"type", "object"}, {"properties", properties}, {"required", QJsonArray::fromStringList(required)}};
}
QJsonObject strings() {
    return {{"type", "array"}, {"items", type("string")}};
}
} // namespace mf::mcp_detail
