#pragma once

#include "content.h"

#include <QCoroTask>

#include <functional>
#include <stop_token>

namespace gloriosus {

enum class WhisperModel { Small, Medium, Large };

struct TranscriptionOptions {
    QString language; ///< Empty means auto-detect.
    QStringList known_words_and_phrases;
    bool verify_model_on_use = false; ///< Recheck the installed model checksum before loading.
    bool use_gpu = true;
};

inline constexpr int transcription_sample_rate = 16000;
inline constexpr int max_dictation_samples = 5 * 60 * transcription_sample_rate;

struct TranscriptionResult {
    TranscriptContent transcript;
    QString error;
};

struct TranscriptionProgress {
    enum class Stage { VerifyingModel, LoadingModel, Transcribing };
    Stage stage = Stage::VerifyingModel;
    int percent = -1; ///< -1 when the current stage has no measured progress.
};

/// Called on the transcription worker. UI callers must marshal updates to their own thread.
using TranscriptionProgressCallback = std::function<void(TranscriptionProgress)>;

/** Local-only recognition of normalized mono PCM at transcription_sample_rate. */
class ITranscriber {
public:
    virtual ~ITranscriber() = default;
    virtual QCoro::Task<TranscriptionResult> transcribe(WhisperModel model, std::vector<float> samples,
        TranscriptionOptions options, std::stop_token stop = {},
        TranscriptionProgressCallback progress = {}) = 0;
};

} // namespace gloriosus
