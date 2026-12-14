#pragma once

#include "model_download.h"

#include <gloriosus/audio.h>

#include <QThreadPool>

#include <optional>

namespace gloriosus {

void configureWhisperLogging();
ModelArtifact whisperWeights(WhisperModel model);
QList<std::pair<QString, QString>> whisperLanguages();

struct TranscriptionRange {
    qint64 begin = 0;
    qint64 end = 0;
    qint64 input_begin = 0;
    qint64 input_end = 0;
};

/// Absolute ranges and checkpoint callbacks for a stable, seekable recording.
struct LongTranscription {
    qint64 completed = 0;
    qint64 total = 0;
    std::function<TranscriptionRange(qint64)> next;
    std::function<std::vector<float>(qint64, qint64)> read;
    std::function<void(qint64, TranscriptContent)> checkpoint;
};

TranscriptionRange transcriptionRange(qint64 start, qint64 total, std::optional<qint64> pause,
    bool start_at_pause);
bool ownsTranscriptSegment(TranscriptionRange range, qint64 total, TimeRange &time);

class LocalTranscriber final : public ITranscriber {
public:
    explicit LocalTranscriber(QString directory);
    QCoro::Task<TranscriptionResult> transcribe(WhisperModel model, std::vector<float> samples,
        TranscriptionOptions options, std::stop_token stop = {},
        TranscriptionProgressCallback progress = {}) override;

    QCoro::Task<QString> transcribeLong(WhisperModel model, LongTranscription recording,
        TranscriptionOptions options, std::stop_token stop, TranscriptionProgressCallback progress);

private:
    QString directory_;
    QThreadPool worker_;
};

} // namespace gloriosus
