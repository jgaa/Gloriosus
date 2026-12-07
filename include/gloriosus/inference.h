#pragma once

#include "content.h"
#include "model.h"

namespace gloriosus {

/** @brief Tool declaration, not permission to execute a tool. */
struct ToolDefinition {
    QString name;
    QString description;
    QJsonObject inputSchema;
};

/** @brief One model invocation, independent of conversation persistence. */
struct InferenceRequest {
    ModelId model;
    Operation operation = Operation::Generate;
    std::vector<Message> messages;
    std::vector<Modality> output;
    std::vector<ToolDefinition> tools;
    QJsonObject parameters;
};

/** @brief Usage information; unavailable measurements remain absent. */
struct InferenceUsage {
    std::optional<quint64> inputTokens;
    std::optional<quint64> outputTokens;
    std::optional<quint64> cachedTokens;
    QJsonObject metadata;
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
        AudioChunk, Preview, Content, Progress, InferenceUsage>;
    quint64 part = 0;
    Payload payload;
};

/** @brief Final authoritative result; errors/cancellation propagate via task. */
struct InferenceResult {
    std::vector<Content> content;
    InferenceUsage usage;
    QString finishReason;
};

} // namespace gloriosus
