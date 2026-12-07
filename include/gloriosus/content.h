#pragma once

#include "gloriosus.h"

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <chrono>
#include <optional>
#include <variant>
#include <vector>

namespace gloriosus {

/** @brief Half-open time interval relative to the original media. */
struct TimeRange {
    std::chrono::milliseconds start{};
    std::chrono::milliseconds end{};
};

/** @brief Reference to backend-owned media; never a backend-local path. */
struct AssetRef {
    AssetId id;
    QString mimeType;
    std::optional<TimeRange> range;
};

struct TextContent { QString text; };
struct ImageContent { AssetRef asset; };
struct AudioContent { AssetRef asset; };
struct VideoContent { AssetRef asset; };
struct DocumentContent { AssetRef asset; };
struct VectorContent { std::vector<float> values; };
struct StructuredContent { QJsonValue value; };

/** @brief A timestamped transcription unit. Confidence and speaker are optional. */
struct TranscriptWord {
    TimeRange time;
    QString text;
    std::optional<float> confidence;
};

struct TranscriptSegment {
    TimeRange time;
    QString text;
    std::optional<float> confidence;
    std::optional<QString> speaker;
    std::vector<TranscriptWord> words;
};

struct TranscriptContent {
    std::optional<AssetId> source;
    QString language;
    std::vector<TranscriptSegment> segments;
};

/** @brief Provider continuation data; only replay to its originating model.
 *  Never display opaque data as text or interpret it as instructions.
 */
struct ReasoningContent {
    QString text;
    QByteArray continuation;
    std::optional<ModelId> origin;
};

struct ToolCallContent {
    QString callId;
    QString name;
    QJsonObject arguments;
};

using ToolResultPart = std::variant<TextContent, ImageContent, AudioContent,
    VideoContent, DocumentContent, TranscriptContent, VectorContent, StructuredContent>;

struct ToolResultContent {
    QString callId;
    std::vector<ToolResultPart> content;
    bool error = false;
};

/** @brief Ordered, native multimodal content, independent of wire protocols. */
using Content = std::variant<TextContent, ImageContent, AudioContent, VideoContent,
    DocumentContent, TranscriptContent, VectorContent, StructuredContent,
    ReasoningContent, ToolCallContent, ToolResultContent>;

/** @brief A message in conversation history or an inference request. */
struct Message {
    enum class Role { System, User, Assistant, Tool };
    MessageId id;
    Role role = Role::User;
    std::vector<Content> content;
};

} // namespace gloriosus
