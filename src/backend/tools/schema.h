#pragma once

#include <QJsonObject>

namespace gloriosus::tools {

bool boundedJson(const QJsonValue &value, qsizetype max_bytes, unsigned max_depth = 16);
bool supportedSchema(const QJsonObject &schema);
bool matchesSchema(const QJsonValue &value, const QJsonObject &schema);

} // namespace gloriosus::tools
