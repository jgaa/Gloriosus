#pragma once

#include <QString>
#include <QStringList>
#include <algorithm>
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
using DocumentId = Id<struct DocumentTag>;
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

/** Provider or source lifetime limit. Storage policy independently controls persistence. */
enum class ContentRetention { PersistentAllowed, SessionOnly, ExecutionOnly };

constexpr ContentRetention effectiveRetention(ContentRetention retention, StoragePolicy storage)
{
    return storage == StoragePolicy::Persistent ? retention : std::max(retention, ContentRetention::SessionOnly);
}

constexpr bool contentMayPersist(ContentRetention retention, StoragePolicy storage)
{
    return effectiveRetention(retention, storage) == ContentRetention::PersistentAllowed;
}

/** Backend-assigned provenance identifiers. Never populate these from returned payloads. */
struct ContentPolicy {
    ContentRetention retention = ContentRetention::PersistentAllowed;
    QStringList providers;

    void restrictWith(const ContentPolicy &source)
    {
        retention = std::max(retention, source.retention);
        for (const auto &provider : source.providers)
            if (!providers.contains(provider))
                providers.append(provider);
    }
};


/** @brief Explicit capability state; unknown is not supported. */
enum class Support { Unknown, Supported, Unsupported };

/** @brief Terminal execution outcome. */
enum class Outcome { Completed, Cancelled, Failed };

} // namespace gloriosus
