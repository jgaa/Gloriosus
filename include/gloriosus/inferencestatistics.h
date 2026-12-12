#pragma once

#include "gloriosus.h"
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QtTypes>
#include <chrono>
#include <optional>

namespace gloriosus {

/** @brief Provider-reported usage. Missing measurements are unknown, not zero.
 *  Input/output are inclusive totals where supplied. Cached input and reasoning
 *  counts are subsets when normalized as such; cache writes are reported separately
 *  and must not be added to totals without provider-specific normalization.
 */
struct InferenceUsage {
    std::optional<quint64> inputTokens;
    std::optional<quint64> outputTokens;
    std::optional<quint64> total_tokens;
    std::optional<quint64> cachedTokens;
    std::optional<quint64> reasoning_tokens;
    std::optional<quint64> cache_write_tokens;
};

/** @brief Monetary amount reported by the provider, not an invoice or estimate.
 *  Validate a finite nonnegative decimal string and a currency code.
 */
struct InferenceCost {
    QString currency;
    QString amount;
};

/** @brief Statistics for one invocation.
 *  Streaming statistics are cumulative snapshots: merge supplied fields,
 *  do not sum updates. Final reported fields supersede earlier snapshots.
 *  Metadata contains only bounded, validated statistical values, not raw payloads.
 */
struct InferenceStatistics {
    InferenceUsage usage;
    std::optional<InferenceCost> cost;

    // Measured by the inference service with a monotonic clock.
    std::optional<std::chrono::milliseconds> elapsed;
    std::optional<std::chrono::milliseconds> time_to_first_token;

    // Reported by the provider; never confuse with client elapsed time.
    std::optional<std::chrono::milliseconds> prompt_processing_time;
    std::optional<std::chrono::milliseconds> generation_time;
    std::optional<double> prompt_tokens_per_second;
    std::optional<double> generation_tokens_per_second;
    QJsonObject provider_metadata;
};

struct UsageTotal {
    quint64 invocations = 0;
    quint64 reported_input = 0;
    quint64 reported_output = 0;
    quint64 reported_cost = 0;
    quint64 input = 0;
    quint64 output = 0;
    QMap<QString, QString> costs;
};

struct AnswerInfo {
    std::optional<ModelId> model;
    UsageTotal interaction;
    UsageTotal conversation;
};

} // namespace gloriosus
