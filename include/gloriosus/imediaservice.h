#pragma once

#include "audio.h"
#include <QCoroTask>

namespace gloriosus {

/** @brief Frontend-facing asset access and private transcription.
 *  Asset IDs are scoped to backend authorization, not filesystem paths.
 */
class IMediaService {
public:
    virtual ~IMediaService() = default;

    /** @brief Create an empty asset for bounded, sequential upload. */
    virtual QCoro::Task<AssetId> createAsset(QString mimeType, StoragePolicy policy) = 0;

    /** @brief Append bounded bytes; final marks the immutable completed asset.
     *  Reject appends after finalization. Enforce size and storage limits.
     */
    virtual QCoro::Task<void> appendAsset(AssetId id, QByteArray bytes, bool final) = 0;

    /** @brief Read at most maxBytes from offset; empty at EOF.
     *  Enforce a server-side maximum regardless of the requested size.
     */
    virtual QCoro::Task<QByteArray> readAsset(AssetId id, quint64 offset, quint64 maxBytes) = 0;

    /** @brief Discard an unfinished upload or release an unreferenced asset. */
    virtual QCoro::Task<void> releaseAsset(AssetId id) = 0;

    /** @brief Start local-only transcription of audio/video using Whisper.
     *  Accept local recognition hints. Never fall back to a cloud model.
     *  Report transcript content via events.
     */
    virtual QCoro::Task<ExecutionId> transcribe(AssetId source,
        TranscriptionOptions options) = 0;
};

} // namespace gloriosus
