#pragma once

#include <QString>
#include <QUuid>

namespace gloriosus {

/** @brief Stable, typed identifier. A default-constructed ID is invalid. */
template<typename Tag>
struct Id {
    QUuid value;
    bool operator==(const Id&) const = default;
    [[nodiscard]] bool isValid() const { return !value.isNull(); }
};

using ProviderId = Id<struct ProviderTag>;
using ConversationId = Id<struct ConversationTag>;
using MessageId = Id<struct MessageTag>;
using ExecutionId = Id<struct ExecutionTag>;
using InferenceId = Id<struct InferenceTag>;
using AssetId = Id<struct AssetTag>;

/** @brief Model identity scoped to a configured provider instance. */
struct ModelId {
    ProviderId provider;
    QString model;
    bool operator==(const ModelId&) const = default;
};

/** @brief Data modality, independent of the inference operation. */
enum class Modality { Text, Image, Audio, Video, Document, Vector };

/** @brief Intended inference operation. */
enum class Operation { Generate, Analyze, Transcribe, Translate, Edit, Embed, Rerank, Classify };

/** @brief Storage policy; derived data must not weaken its source policy. */
enum class StoragePolicy { Persistent, Temporary, MemoryOnly };

/** @brief Explicit capability state; unknown is not supported. */
enum class Support { Unknown, Supported, Unsupported };

/** @brief Terminal execution outcome. */
enum class Outcome { Completed, Cancelled, Failed };

} // namespace gloriosus
