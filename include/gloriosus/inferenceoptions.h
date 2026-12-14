#pragma once

#include <QJsonObject>
#include <QtTypes>
#include <optional>

namespace gloriosus {

/** @brief Portable reasoning controls; absent fields inherit defaults.
 *  Adapters validate supported combinations of toggle, effort and budget.
 */
struct ReasoningOptions {
    enum class Effort { None, Minimal, Low, Medium, High, ExtraHigh, Maximum };
    std::optional<bool> enabled;
    std::optional<Effort> effort;
    std::optional<quint64> token_budget;
    std::optional<QString> provider_effort;
};

/** @brief Canonical inference preferences, merged before adapter invocation.
 *  Unspecified values do not override lower-priority defaults.
 *  Extensions are validated provider arguments, never authority or raw HTTP requests.
 */
struct InferenceOptions {
    std::optional<double> temperature;
    std::optional<double> top_p;
    std::optional<quint32> top_k;
    std::optional<quint64> max_output_tokens;
    std::optional<double> frequency_penalty;
    std::optional<double> presence_penalty;
    std::optional<double> repetition_penalty;
    std::optional<quint64> seed;
    std::optional<ReasoningOptions> reasoning;
    std::optional<bool> streaming;
    std::optional<bool> parallel_tool_calls;
    QJsonObject extensions;
};

} // namespace gloriosus
