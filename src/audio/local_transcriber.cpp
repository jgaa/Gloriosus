#include "local_transcriber.h"

#ifdef GLORIOSUS_LOCAL_LLAMA
#include "llama_runtime.h"
#endif

#include <gloriosus/logging.h>

#include <QCoroFuture>
#include <QCryptographicHash>
#include <QDir>
#include <QtConcurrentRun>

#include <whisper.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace gloriosus {
namespace {
constexpr int min_samples = transcription_sample_rate / 4;

using Stage = TranscriptionProgress::Stage;

struct ProgressReporter {
    const TranscriptionProgressCallback &callback;
    std::stop_token stop;
    TranscriptionProgress last;

    void update(Stage stage, int percent)
    {
        if (!callback || stop.stop_requested() || (stage == last.stage && percent <= last.percent))
            return;
        last = {stage, percent};
        callback(last);
    }
};

TranscriptionResult recognize(const QString &path, const WhisperWeights &weights,
    const std::vector<float> &samples, const TranscriptionOptions &options, std::stop_token stop,
    const TranscriptionProgressCallback &progress)
{
    if (samples.size() < min_samples)
        return {{}, QObject::tr("The recording is too short.")};
    if (samples.size() > max_dictation_samples)
        return {{}, QObject::tr("The recording exceeds the transcription limit.")};
    const auto language = options.language.isEmpty() ? QByteArray("auto") : options.language.toUtf8();
    if (language != "auto" && whisper_lang_id(language.constData()) < 0)
        return {{}, QObject::tr("The transcription language is unavailable.")};

    // The library can include decoder text and prompt tokens in diagnostics.
    static const bool logging_configured = [] {
#ifdef GLORIOSUS_LOCAL_LLAMA
        local_llama::initialize_logging();
#endif
        whisper_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
        return true;
    }();
    Q_UNUSED(logging_configured);

    ProgressReporter reporter{progress, stop, {}};
    QFile file(path);
    if (!verifyWhisperWeights(file, weights, stop,
            [&reporter](int percent) { reporter.update(Stage::VerifyingModel, percent); })) {
        if (stop.stop_requested())
            return {};
        LFLOG_ERROR << "Whisper model verification failed";
        return {{}, QObject::tr("The Whisper model is missing or damaged. Download it again in Settings → Voice.")};
    }
    reporter.update(Stage::LoadingModel, 0);
    struct ModelFile {
        QFile &file;
        qint64 size;
        ProgressReporter &reporter;
    } model_file{file, weights.size, reporter};
    whisper_model_loader loader{
        &model_file,
        [](void *context, void *data, size_t size) -> size_t {
            auto &model = *static_cast<ModelFile *>(context);
            const auto bytes = model.file.read(static_cast<char *>(data), size);
            // Once the bytes are read, Whisper still needs to initialize the inference context.
            model.reporter.update(Stage::LoadingModel, std::min(99, int(100 * model.file.pos() / model.size)));
            return std::max<qint64>(0, bytes);
        },
        [](void *context) { return static_cast<ModelFile *>(context)->file.atEnd(); },
        [](void *) {}
    };
    auto config = whisper_context_default_params();
    config.use_gpu = false;
    std::unique_ptr<whisper_context, decltype(&whisper_free)> context(
        whisper_init_with_params(&loader, config), whisper_free);
    if (stop.stop_requested())
        return {};
    if (!context) {
        LFLOG_ERROR << "Whisper could not initialize verified model";
        return {{}, QObject::tr("Whisper could not load the model. Check available memory.")};
    }

    reporter.update(Stage::Transcribing, -1);
    auto parameters = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    parameters.language = language.constData();
    parameters.n_threads = std::clamp(QThread::idealThreadCount(), 1, 8);
    parameters.print_progress = false;
    parameters.print_realtime = false;
    parameters.print_special = false;
    parameters.print_timestamps = false;
    parameters.carry_initial_prompt = true;
    const auto hints = options.known_words_and_phrases.join(QStringLiteral(", ")).left(4096).toUtf8();
    parameters.initial_prompt = hints.isEmpty() ? nullptr : hints.constData();
    parameters.progress_callback = [](whisper_context *, whisper_state *, int percent, void *state) {
        if (percent > 0)
            static_cast<ProgressReporter *>(state)->update(Stage::Transcribing, std::min(percent, 100));
    };
    parameters.progress_callback_user_data = &reporter;
    parameters.abort_callback = [](void *state) {
        return static_cast<std::stop_token *>(state)->stop_requested();
    };
    parameters.abort_callback_user_data = &stop;
    LFLOG_DEBUG << "Starting local Whisper inference";
    const auto status = whisper_full(context.get(), parameters, samples.data(), int(samples.size()));
    if (stop.stop_requested())
        return {};
    if (status != 0) {
        LFLOG_ERROR << "Whisper inference failed with status " << status;
        return {{}, QObject::tr("Whisper could not transcribe this recording.")};
    }

    TranscriptionResult result;
    result.transcript.language = QString::fromUtf8(whisper_lang_str(whisper_full_lang_id(context.get())));
    const int count = whisper_full_n_segments(context.get());
    for (int i = 0; i < count; ++i) {
        using std::chrono::milliseconds;
        TranscriptSegment segment;
        segment.time = {milliseconds(10 * whisper_full_get_segment_t0(context.get(), i)),
            milliseconds(10 * whisper_full_get_segment_t1(context.get(), i))};
        segment.text = QString::fromUtf8(whisper_full_get_segment_text(context.get(), i));
        result.transcript.segments.push_back(std::move(segment));
    }
    reporter.update(Stage::Transcribing, 100);
    return result;
}
}

WhisperWeights whisperWeights(WhisperModel model)
{
    struct Entry {
        const char *filename;
        qint64 size;
        const char *sha256;
    };
    // SHA-256 values are the Git LFS object IDs in ggerganov/whisper.cpp.
    static constexpr Entry catalog[]{
        {"ggml-small.bin", 487601967, "1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b"},
        {"ggml-medium.bin", 1533763059, "6c14d5adee5f86394037b4e4e8b59f1673b6cee10e3cf0b11bbdbee79c156208"},
        {"ggml-large-v3.bin", 3095033483, "64d182b440b98d5203c4f9bd541544d84c605196c4f7b845dfa11fb23594d1e2"}
    };
    const auto &entry = catalog[static_cast<int>(model)];
    const auto filename = QString::fromLatin1(entry.filename);
    return {filename, QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/") + filename),
        entry.size, QByteArray::fromHex(entry.sha256)};
}

QList<std::pair<QString, QString>> whisperLanguages()
{
    QList<std::pair<QString, QString>> result;
    for (int id = 0; id <= whisper_lang_max_id(); ++id) {
        if (const auto *name = whisper_lang_str_full(id)) {
            auto display = QString::fromUtf8(name);
            display[0] = display[0].toUpper();
            result.append({QString::fromUtf8(whisper_lang_str(id)), std::move(display)});
        }
    }
    std::ranges::sort(result, {}, &std::pair<QString, QString>::second);
    return result;
}

bool verifyWhisperWeights(QFile &file, const WhisperWeights &weights, std::stop_token stop,
    const std::function<void(int)> &progress)
{
    if ((!file.isOpen() && !file.open(QIODevice::ReadOnly)) || file.size() != weights.size || !file.seek(0))
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray block(1024 * 1024, Qt::Uninitialized);
    qint64 remaining = weights.size;
    int last_percent = 0;
    if (progress && !stop.stop_requested())
        progress(last_percent);
    while (remaining > 0 && !stop.stop_requested()) {
        const auto size = file.read(block.data(), std::min<qint64>(remaining, block.size()));
        if (size <= 0)
            return false;
        hash.addData(QByteArrayView(block.data(), size));
        remaining -= size;
        if (progress && !stop.stop_requested()) {
            const int percent = int(100 * (weights.size - remaining) / weights.size);
            if (percent > last_percent) {
                last_percent = percent;
                progress(percent);
            }
        }
    }
    return !stop.stop_requested() && hash.result() == weights.sha256 && file.seek(0);
}

LocalTranscriber::LocalTranscriber(QString directory) : directory_(std::move(directory))
{
    worker_.setMaxThreadCount(1);
}

QCoro::Task<TranscriptionResult> LocalTranscriber::transcribe(WhisperModel model, std::vector<float> samples,
    TranscriptionOptions options, std::stop_token stop, TranscriptionProgressCallback progress)
{
    auto weights = whisperWeights(model);
    auto path = QDir(directory_).filePath(weights.filename);
    auto future = QtConcurrent::run(&worker_, [path = std::move(path), weights = std::move(weights),
        samples = std::move(samples), options = std::move(options), stop, progress = std::move(progress)] {
        return recognize(path, weights, samples, options, stop, progress);
    });
    co_return co_await qCoro(future).takeResult();
}

} // namespace gloriosus
