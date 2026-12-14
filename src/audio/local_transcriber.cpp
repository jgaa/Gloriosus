#include "local_transcriber.h"

#ifdef GLORIOSUS_LOCAL_LLAMA
#include "llama_runtime.h"
#endif

#include <gloriosus/logging.h>

#include <QCoroFuture>
#include <QFile>
#include <QDir>
#include <QElapsedTimer>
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

using WhisperContext = std::unique_ptr<whisper_context, decltype(&whisper_free)>;

std::pair<WhisperContext, QString> load(const QString &path, const ModelArtifact &weights,
    bool verify_on_use, ProgressReporter &reporter)
{
    const auto stop = reporter.stop;
    if (stop.stop_requested())
        return {WhisperContext(nullptr, whisper_free), QString{}};

    QFile file(path);
    const auto damaged = [] {
        return QObject::tr("The Whisper model is missing or damaged. Use Verify or repair model in Settings → Voice.");
    };
    if (!file.open(QIODevice::ReadOnly)) {
        LFLOG_TRACE << "Cannot open installed Whisper model " << weights.filename.toStdString()
                    << ", Qt file error " << int(file.error());
        return {WhisperContext(nullptr, whisper_free), damaged()};
    }
    const auto size = file.size();
    if (size != weights.size) {
        LFLOG_TRACE << "Installed Whisper model " << weights.filename.toStdString()
                    << " has size " << size << ", expected " << weights.size;
        return {WhisperContext(nullptr, whisper_free), damaged()};
    }
    LFLOG_DEBUG << "Loading installed Whisper model " << weights.filename.toStdString()
                << ", checksum on use " << verify_on_use;
    if (verify_on_use && !verifyModelArtifact(file, weights, stop,
            [&reporter](int percent) { reporter.update(Stage::VerifyingModel, percent); })) {
        if (stop.stop_requested())
            return {WhisperContext(nullptr, whisper_free), QString{}};
        LFLOG_WARN << "Installed Whisper model failed SHA-256 verification before loading";
        return {WhisperContext(nullptr, whisper_free), damaged()};
    }
    if (stop.stop_requested())
        return {WhisperContext(nullptr, whisper_free), QString{}};

    configureWhisperLogging();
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
    QElapsedTimer load_time;
    load_time.start();
    WhisperContext context(
        whisper_init_with_params(&loader, config), whisper_free);
    LFLOG_TRACE << "Whisper model initialization finished, initialized=" << bool(context)
                << ", bytes read=" << file.pos() << ", expected size=" << weights.size
                << ", elapsed ms=" << load_time.elapsed() << ", cancelled=" << stop.stop_requested();
    if (stop.stop_requested())
        return {WhisperContext(nullptr, whisper_free), QString{}};
    if (!context) {
        LFLOG_ERROR << "Whisper could not initialize the installed model";
        return {std::move(context), QObject::tr("Whisper could not load the model. Check available memory or use Verify or repair model in Settings → Voice.")};
    }

    return {std::move(context), QString{}};
}

TranscriptionResult decode(whisper_context *context, const std::vector<float> &samples,
    const TranscriptionOptions &options, ProgressReporter &reporter, bool independent = false)
{
    auto stop = reporter.stop;
    const auto language = options.language.isEmpty() ? QByteArray("auto") : options.language.toUtf8();
    if (language != "auto" && whisper_lang_id(language.constData()) < 0)
        return {{}, QObject::tr("The transcription language is unavailable.")};

    reporter.update(Stage::Transcribing, -1);
    auto parameters = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    parameters.language = language.constData();
    parameters.n_threads = std::clamp(QThread::idealThreadCount(), 1, 8);
    parameters.print_progress = false;
    parameters.print_realtime = false;
    parameters.print_special = false;
    parameters.print_timestamps = false;
    parameters.carry_initial_prompt = true;
    parameters.no_context = independent;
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
    LFLOG_DEBUG << "Starting local Whisper inference, samples=" << samples.size()
                << ", threads=" << parameters.n_threads << ", independent range=" << independent;
    QElapsedTimer inference_time;
    inference_time.start();
    const auto status = whisper_full(context, parameters, samples.data(), int(samples.size()));
    LFLOG_TRACE << "Whisper inference returned status=" << status
                << ", elapsed ms=" << inference_time.elapsed() << ", cancelled=" << stop.stop_requested();
    if (stop.stop_requested())
        return {};
    if (status != 0) {
        LFLOG_ERROR << "Whisper inference failed with status " << status;
        return {{}, QObject::tr("Whisper could not transcribe this recording.")};
    }

    TranscriptionResult result;
    result.transcript.language = QString::fromUtf8(whisper_lang_str(whisper_full_lang_id(context)));
    const int count = whisper_full_n_segments(context);
    for (int i = 0; i < count; ++i) {
        using std::chrono::milliseconds;
        TranscriptSegment segment;
        segment.time = {milliseconds(10 * whisper_full_get_segment_t0(context, i)),
            milliseconds(10 * whisper_full_get_segment_t1(context, i))};
        segment.text = QString::fromUtf8(whisper_full_get_segment_text(context, i));
        result.transcript.segments.push_back(std::move(segment));
    }
    reporter.update(Stage::Transcribing, 100);
    LFLOG_DEBUG << "Local Whisper inference completed, segments=" << count;
    return result;
}
TranscriptionResult recognize(const QString &path, const ModelArtifact &weights,
    const std::vector<float> &samples, const TranscriptionOptions &options, std::stop_token stop,
    const TranscriptionProgressCallback &progress)
{
    if (samples.size() < min_samples)
        return {{}, QObject::tr("The recording is too short.")};
    if (samples.size() > max_dictation_samples)
        return {{}, QObject::tr("The recording exceeds the transcription limit.")};
    ProgressReporter reporter{progress, stop, {}};
    auto [context, error] = load(path, weights, options.verify_model_on_use, reporter);
    if (!context)
        return {{}, std::move(error)};
    return decode(context.get(), samples, options, reporter);
}

}

void configureWhisperLogging()
{
    // The library can include decoder text and prompt tokens in diagnostics.
    static const bool logging_configured = [] {
#ifdef GLORIOSUS_LOCAL_LLAMA
        local_llama::initialize_logging();
#endif
        whisper_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
        return true;
    }();
    Q_UNUSED(logging_configured);

}

ModelArtifact whisperWeights(WhisperModel model)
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

TranscriptionRange transcriptionRange(qint64 start, qint64 total, std::optional<qint64> pause,
    bool start_at_pause)
{
    constexpr qint64 second = transcription_sample_rate;
    const auto end = total - start <= 240 * second ? total : pause.value_or(start + 180 * second);
    return {start, end, start_at_pause ? start : std::max<qint64>(0, start - 2 * second),
        end == total || (pause && end == *pause) ? end : std::min(total, end + 2 * second)};
}

bool ownsTranscriptSegment(TranscriptionRange range, qint64 total, TimeRange &time)
{
    const auto offset_ms = std::chrono::milliseconds(range.input_begin / 16);
    time.start += offset_ms;
    time.end += offset_ms;
    const auto midpoint = (time.start.count() + time.end.count()) * 8;
    if ((midpoint < range.begin && range.begin != 0) || (midpoint >= range.end && range.end != total))
        return false;
    const auto end_time = std::chrono::milliseconds((total + 15) / 16);
    time.start = std::min(time.start, end_time);
    time.end = std::min(time.end, end_time);
    return time.start < time.end;
}

QCoro::Task<QString> LocalTranscriber::transcribeLong(WhisperModel model, LongTranscription recording,
    TranscriptionOptions options, std::stop_token stop, TranscriptionProgressCallback progress)
{
    auto weights = whisperWeights(model);
    auto path = QDir(directory_).filePath(weights.filename);
    auto task = QtConcurrent::run(&worker_, [path = std::move(path), weights = std::move(weights),
        recording = std::move(recording), options = std::move(options), stop, progress = std::move(progress)] {
        ProgressReporter loading{progress, stop, {}};
        auto [context, error] = load(path, weights, options.verify_model_on_use, loading);
        if (!context)
            return error;
        for (auto offset = recording.completed; offset < recording.total && !stop.stop_requested();) {
            const auto range = recording.next(offset);
            LFLOG_TRACE << "Whisper range " << range.begin << ':' << range.end
                        << ", input " << range.input_begin << ':' << range.input_end;
            auto samples = recording.read(range.input_begin, range.input_end);
            // Whisper needs a minimum input window even when a short utterance was retained.
            samples.resize(std::max(samples.size(), size_t(min_samples)), 0.0f);
            const TranscriptionProgressCallback update = [&](TranscriptionProgress value) {
                if (progress && value.percent >= 0)
                    progress({Stage::Transcribing,
                        int(100.0 * (offset + (range.end - offset) * (value.percent / 100.0))
                            / recording.total)});
            };
            ProgressReporter reporter{update, stop, {}};
            auto result = decode(context.get(), samples, options, reporter, true);
            if (stop.stop_requested() || !result.error.isEmpty())
                return result.error;

            std::erase_if(result.transcript.segments, [&](auto &segment) {
                return !ownsTranscriptSegment(range, recording.total, segment.time);
            });
            recording.checkpoint(range.end, std::move(result.transcript));
            offset = range.end;
        }
        return QString{};
    });
    co_return co_await qCoro(task).takeResult();
}

} // namespace gloriosus
