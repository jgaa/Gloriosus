#include "schema.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace gloriosus::tools {
namespace {

bool bounded(const QJsonValue &value, qsizetype &remaining, unsigned depth)
{
    if (depth == 0 || --remaining < 0 || value.isUndefined())
        return false;
    const auto charge = [&remaining](const QString &string) {
        // Bound JSON escaping and UTF-8 conversion before allocating a serialized copy.
        if (string.size() > remaining / 6 || !string.isValidUtf16())
            return false;
        remaining -= string.size() * 6;
        return true;
    };
    if (value.isString())
        return charge(value.toString());
    if (value.isDouble())
        return std::isfinite(value.toDouble()) && (remaining -= 24) >= 0;
    if (value.isArray()) {
        for (const auto &part : value.toArray())
            if (!bounded(part, remaining, depth - 1))
                return false;
    }
    if (value.isObject()) {
        const auto object = value.toObject();
        for (auto i = object.begin(); i != object.end(); ++i)
            if (!charge(i.key()) || !bounded(i.value(), remaining, depth - 1))
                return false;
    }
    return true;
}

bool count(const QJsonValue &value)
{
    return value.isDouble() && value.toInteger(-1) >= 0 && value.toInteger(-1) <= 65536;
}

bool valid(const QJsonObject &schema, unsigned depth)
{
    if (!depth)
        return false;
    if (schema.isEmpty())
        return true; // Explicit unconstrained JSON, still subject to gateway size and depth limits.
    const auto type = schema.value("type").toString();
    const bool number = type == "number" || type == "integer";
    const bool string = type == "string";
    const bool object = type == "object";
    const bool array = type == "array";
    if (!(number || string || object || array || type == "boolean" || type == "null"))
        return false;

    for (auto i = schema.begin(); i != schema.end(); ++i) {
        const auto key = i.key();
        const auto value = i.value();
        if (key == "type" || ((key == "description" || key == "title") && value.isString()) ||
            (key == "$schema" && value == QStringLiteral("https://json-schema.org/draft/2020-12/schema")) ||
            key == "default" || (key == "examples" && value.isArray()))
            continue;
        if (key == "enum" && value.isArray() && !value.toArray().isEmpty())
            continue;
        if (number && (key == "minimum" || key == "maximum") && value.isDouble())
            continue;
        if (string && (key == "minLength" || key == "maxLength") && count(value))
            continue;
        if (array && (key == "minItems" || key == "maxItems") && count(value))
            continue;
        if (array && key == "items" && value.isObject() && valid(value.toObject(), depth - 1))
            continue;
        if (object && key == "additionalProperties" && value.isBool())
            continue;
        if (object && key == "properties" && value.isObject()) {
            const auto children = value.toObject();
            for (auto child = children.begin(); child != children.end(); ++child)
                if (!child.value().isObject() || !valid(child.value().toObject(), depth - 1))
                    return false;
            continue;
        }
        if (object && key == "required" && value.isArray()) {
            QSet<QString> required;
            const auto properties = schema.value("properties").toObject();
            for (const auto &name : value.toArray()) {
                const auto field = name.toString();
                if (!name.isString() || required.contains(field) || !properties.contains(field))
                    return false;
                required.insert(field);
            }
            continue;
        }
        return false;
    }
    return !array || schema.value("items").isObject();
}

bool within(const QJsonObject &schema, const char *min, const char *max, double n)
{
    return n >= schema.value(QLatin1String(min)).toDouble(n) &&
           n <= schema.value(QLatin1String(max)).toDouble(n);
}

} // namespace

bool boundedJson(const QJsonValue &value, qsizetype max_bytes, unsigned max_depth)
{
    return bounded(value, max_bytes, max_depth);
}

bool supportedSchema(const QJsonObject &schema)
{
    return boundedJson(schema, 16 * 1024) && schema.value("type") == QStringLiteral("object") && valid(schema, 8);
}

bool matchesSchema(const QJsonValue &value, const QJsonObject &schema)
{
    if (schema.isEmpty())
        return !value.isUndefined();
    if (const auto choices = schema.value("enum"); choices.isArray() && !choices.toArray().contains(value))
        return false;
    const auto type = schema.value("type").toString();
    if (type == "string")
        return value.isString() && within(schema, "minLength", "maxLength", value.toString().toUcs4().size());
    if (type == "number" || type == "integer") {
        const auto n = value.toDouble();
        constexpr double max_exact_integer = 9007199254740991.0;
        return value.isDouble() && (type == "number" || (std::abs(n) <= max_exact_integer && std::trunc(n) == n)) &&
            within(schema, "minimum", "maximum", n);
    }
    if (type == "boolean")
        return value.isBool();
    if (type == "null")
        return value.isNull();
    if (type == "array") {
        const auto array = value.toArray();
        const auto items = schema.value("items").toObject();
        return value.isArray() && within(schema, "minItems", "maxItems", array.size()) &&
               std::ranges::all_of(array, [&items](const auto &item) { return matchesSchema(item, items); });
    }
    if (type != "object" || !value.isObject())
        return false;
    const auto object = value.toObject();
    const auto properties = schema.value("properties").toObject();
    for (const auto &key : schema.value("required").toArray())
        if (!object.contains(key.toString()))
            return false;
    for (auto i = object.begin(); i != object.end(); ++i) {
        const auto field = properties.value(i.key());
        if (field.isUndefined()) {
            if (!schema.value("additionalProperties").toBool(true))
                return false;
        } else if (!matchesSchema(i.value(), field.toObject())) {
            return false;
        }
    }
    return true;
}

} // namespace gloriosus::tools
