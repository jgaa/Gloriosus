#pragma once

#include "model_download.h"

#include <gloriosus/audio.h>

#include <QThreadPool>

#include <QByteArray>

namespace gloriosus {

void configureWhisperLogging();
QList<std::pair<QString, QString>> whisperLanguages();

struct OfflineWhisperOptions {
    bool vocabulary_hints = true;
    bool beam_search = true;
    bool carry_initial_prompt = false;
    bool decoder_context = true;
    bool token_timestamps = false;
    bool flash_attention = true;
    bool diagnostic_logging = false;
};

using ReadTranscriptPcm = std::function<QByteArray(qint64, qint64)>;

class LocalTranscriber final : public ITranscriber {
public:
    explicit LocalTranscriber(QString directory);
    QCoro::Task<TranscriptionResult> transcribe(WhisperModel model, std::vector<float> samples,
        TranscriptionOptions options, std::stop_token stop = {},
        TranscriptionProgressCallback progress = {}) override;

    QCoro::Task<TranscriptionResult> transcribeOffline(WhisperModel model, qint64 sample_count,
        ReadTranscriptPcm read, TranscriptionOptions options, OfflineWhisperOptions offline,
        std::stop_token stop, TranscriptionProgressCallback progress);

private:
    QString directory_;
    QThreadPool worker_;
};

} // namespace gloriosus
