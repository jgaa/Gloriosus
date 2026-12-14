#pragma once

#include "content.h"
#include "model.h"
#include "inferencestatistics.h"

#include <array>

namespace gloriosus {

/** @brief Tool declaration with provider-compatible alias in name; not permission to execute a tool. */
struct ToolDefinition {
    QString name;
    QString description;
    QJsonObject inputSchema;
};

struct ContextUsage {
    std::optional<quint64> capacity;
    std::optional<quint64> occupied;
    quint64 reserved = 0;
    std::optional<quint64> input_limit;
    bool estimated = false;

    std::optional<quint64> free() const {
        if (!capacity || !occupied)
            return std::nullopt;
        return *capacity - std::min(*capacity, *occupied);
    }
    std::optional<quint64> usable() const {
        if (!input_limit || !occupied)
            return std::nullopt;
        return *input_limit - std::min(*input_limit, *occupied);
    }
    bool overflows() const { return occupied && input_limit && *occupied > *input_limit; }
};

/** @brief One model invocation, independent of conversation persistence. */
struct InferenceRequest {
    ModelId model;
    Operation operation = Operation::Generate;
    std::vector<Message> messages;
    std::vector<Modality> output;
    std::vector<ToolDefinition> tools;
    InferenceOptions options;
    std::vector<ProviderState> continuation; ///< Only compatible, authorized state.
    ContentPolicy input_policy; ///< Policy inherited from the included context.
    InferenceOptions assistant_defaults; ///< Snapshotted defaults below chat and invocation.
    std::optional<std::array<InferenceOptions, 3>> model_defaults; ///< Model, provider, and model configuration.
    bool preserve_context = false; ///< Reject overflow instead of removing old turns.
    bool attribute_helper = false; ///< Include a bounded helper in the parent chat’s usage.
    bool stateless_helper = false; ///< Single tool-free generation charged to the parent execution.
    bool disable_local_template_thinking = false; ///< Fixed template setting for embedded transcript cleanup.
};

/** @brief Incremental output for a single invocation.
 *  part identifies the content slot within this invocation. Final content
 *  replaces previews/deltas; clients must not append the final result twice.
 */
struct InferenceEvent {
    struct TextDelta { QString text; };
    struct ReasoningDelta { QString text; };
    struct ToolDelta { QString callId; QString name; QString arguments; };
    struct AudioChunk { QByteArray bytes; QString format; };
    struct Preview { AssetRef asset; };
    struct Progress { QString stage; std::optional<double> fraction; };
    using Payload = std::variant<TextDelta, ReasoningDelta, ToolDelta,
        AudioChunk, Preview, Content, Progress, InferenceStatistics>;
    quint64 part = 0;
    Payload payload;
};

/** @brief Final authoritative result; errors/cancellation propagate via task. */
struct InferenceResult {
    std::vector<Content> content;
    enum class FinishReason { Unknown, Completed, ToolCalls, OutputLimit, ContentFiltered, Other };
    InferenceStatistics statistics;
    FinishReason finish_reason = FinishReason::Unknown;
    QString native_finish_reason;
    std::vector<ProviderState> continuation;
    ContentPolicy output_policy; ///< The strictest policy inherited from model inputs.
};

} // namespace gloriosus
