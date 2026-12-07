#pragma once

#include "gloriosus.h"
#include <QJsonObject>
#include <QJsonValue>
#include <optional>

namespace gloriosus {

/** @brief Identifies a canonical C++ inference option in UI metadata. */
enum class InferenceParameter {
    Temperature, TopP, TopK, MaxOutputTokens, FrequencyPenalty,
    PresencePenalty, RepetitionPenalty, Seed, ReasoningEnabled,
    ReasoningEffort, ReasoningBudget, Streaming, ParallelToolCalls
};

/** @brief Metadata for a configurable parameter.
 *  Schema describes allowed values. Only supported options appear in normal
 *  chat controls; advanced model settings may override incomplete metadata.
 *  An absent canonical parameter denotes a provider-specific setting.
 */
struct ParameterDescriptor {
    QString key;
    QString label;
    QString description;
    QJsonObject schema;
    std::optional<QJsonValue> defaultValue;
    std::optional<InferenceParameter> parameter;
    Support support = Support::Unknown;
};

} // namespace gloriosus
