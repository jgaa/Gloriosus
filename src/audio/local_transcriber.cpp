#include "local_transcriber.h"
#include "transcript_capture.h"

#ifdef GLORIOSUS_LOCAL_LLAMA
#include "llama_runtime.h"
#endif

#include <gloriosus/logging.h>

#include <QCoroFuture>
#include <QFile>
#include <QDir>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <QtEndian>

#include <whisper.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>

namespace gloriosus {
namespace {
constexpr int min_samples = transcription_sample_rate / 4;
static_assert(transcription_sample_rate == WHISPER_SAMPLE_RATE);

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

thread_local bool whisper_diagnostics = false;

using WhisperContext = std::unique_ptr<whisper_context, decltype(&whisper_free)>;

std::pair<WhisperContext, QString> load(const QString &path, const ModelArtifact &weights,
    const TranscriptionOptions &options, ProgressReporter &reporter, bool flash_attention = true)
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
                << ", checksum on use " << options.verify_model_on_use << ", GPU enabled " << options.use_gpu;
    if (options.verify_model_on_use && !verifyModelArtifact(file, weights, stop,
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
    config.use_gpu = options.use_gpu;
    config.flash_attn = flash_attention;
    QElapsedTimer load_time;
    load_time.start();
    WhisperContext context(whisper_init_with_params(&loader, config), whisper_free);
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
    const TranscriptionOptions &options, ProgressReporter &reporter, bool independent = false,
    int thread_limit = 8, const OfflineWhisperOptions *offline = nullptr)
{
    auto stop = reporter.stop;
    const auto language = options.language.isEmpty() ? QByteArray("auto") : options.language.toUtf8();
    if (language != "auto" && whisper_lang_id(language.constData()) < 0)
        return {{}, QObject::tr("The transcription language is unavailable.")};

    reporter.update(Stage::Transcribing, -1);
    auto parameters = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    parameters.language = language.constData();
    parameters.n_threads = std::clamp(QThread::idealThreadCount(), 1, thread_limit);
    parameters.print_progress = false;
    parameters.print_realtime = false;
    parameters.print_special = false;
    parameters.print_timestamps = offline != nullptr;
    parameters.carry_initial_prompt = !offline || offline->carry_initial_prompt;
    // In the pinned library no_context clears state at call entry. The text
    // context budget controls whether windows use prompt history within the call.
    parameters.no_context = offline || independent;
    if (offline) {
        // Match the pinned CLI's single-processor defaults, including best_of during beam fallback.
        parameters.beam_search.beam_size =
            whisper_full_default_params(WHISPER_SAMPLING_BEAM_SEARCH).beam_search.beam_size;
        parameters.strategy = offline->beam_search ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY;
        parameters.n_threads = std::max(1u, std::min(4u, std::thread::hardware_concurrency()));
        if (!offline->decoder_context)
            parameters.n_max_text_ctx = 0;
        parameters.token_timestamps = offline->token_timestamps;
        parameters.temperature = 0.0f;
        parameters.temperature_inc = 0.2f;
        parameters.entropy_thold = 2.4f;
        parameters.logprob_thold = -1.0f;
        parameters.no_speech_thold = 0.6f;
        parameters.suppress_nst = false;
    }
    const auto phrases = !offline || (offline->vocabulary_hints && offline->decoder_context)
        ? options.known_words_and_phrases.join(QStringLiteral(", ")) : QString{};
    const auto hints = (offline ? phrases : phrases.left(4096)).toUtf8();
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
    if (offline) {
        parameters.encoder_begin_callback = [](whisper_context *, whisper_state *, void *state) {
            return !static_cast<std::stop_token *>(state)->stop_requested();
        };
        parameters.encoder_begin_callback_user_data = &stop;
        LFLOG_DEBUG << "Offline Whisper parameters, language=" << language.constData()
                    << ", samples=" << samples.size()
                    << ", audio seconds=" << double(samples.size()) / transcription_sample_rate
                    << ", threads=" << parameters.n_threads
                    << ", beam search=" << offline->beam_search
                    << ", beam size=" << parameters.beam_search.beam_size << ", best of=" << parameters.greedy.best_of
                    << ", temperature=" << parameters.temperature << ", fallback step=" << parameters.temperature_inc
                    << ", entropy threshold=" << parameters.entropy_thold << ", log probability threshold=" << parameters.logprob_thold
                    << ", no speech threshold=" << parameters.no_speech_thold << ", suppress blank=" << parameters.suppress_blank
                    << ", suppress non-speech tokens=" << parameters.suppress_nst
                    << ", clear context on entry=" << parameters.no_context << ", max text context=" << parameters.n_max_text_ctx
                    << ", initial prompt present=" << !hints.isEmpty() << ", carry initial prompt=" << parameters.carry_initial_prompt
                    << ", segment timestamps=" << !parameters.no_timestamps << ", token timestamps=" << parameters.token_timestamps
                    << ", max segment length=" << parameters.max_len << ", single segment=" << parameters.single_segment
                    << ", VAD=" << parameters.vad;
    } else {
        LFLOG_DEBUG << "Starting local Whisper inference, samples=" << samples.size()
                    << ", threads=" << parameters.n_threads;
    }
    QElapsedTimer inference_time;
    inference_time.start();
    // With one processor the pinned CLI calls whisper_full, using the newly loaded context's state.
    const auto status = whisper_full(context, parameters, samples.data(), int(samples.size()));
    if (offline) {
        LFLOG_DEBUG << "Offline Whisper inference returned status=" << status
                    << ", elapsed ms=" << inference_time.elapsed() << ", cancelled=" << stop.stop_requested();
    } else {
        LFLOG_TRACE << "Whisper inference returned status=" << status
                    << ", elapsed ms=" << inference_time.elapsed() << ", cancelled=" << stop.stop_requested();
    }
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
        if (offline) {
            LFLOG_DEBUG << "Offline Whisper segment " << i << ", start ms=" << segment.time.start.count()
                        << ", end ms=" << segment.time.end.count();
        }
        result.transcript.segments.push_back(std::move(segment));
    }
    reporter.update(Stage::Transcribing, 100);
    if (offline) {
        LFLOG_DEBUG << "Offline Whisper result language=" << result.transcript.language.toStdString()
                    << ", segments=" << count;
    } else {
        LFLOG_DEBUG << "Local Whisper inference completed, segments=" << count;
    }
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
    auto [context, error] = load(path, weights, options, reporter);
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
        // Whisper's log callback is process-wide. Forward diagnostics only on
        // the opted-in worker so concurrent preview and dictation stay quiet.
        whisper_log_set([](ggml_log_level, const char *message, void *) {
            if (whisper_diagnostics) {
                LFLOG_DEBUG << "Whisper internal: " << message;
            }
        }, nullptr);
        return true;
    }();
    Q_UNUSED(logging_configured);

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

namespace {
struct PreviewRange {
    qint64 begin;
    qint64 end;
    qint64 input_begin;
};

bool ownsTranscriptSegment(PreviewRange range, qint64 total, TimeRange &time)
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

} // namespace

QCoro::Task<TranscriptionResult> LocalTranscriber::transcribeOffline(WhisperModel model, qint64 sample_count,
    ReadTranscriptPcm read, TranscriptionOptions options, OfflineWhisperOptions offline, std::stop_token stop,
    TranscriptionProgressCallback progress)
{
    auto weights = whisperWeights(model);
    auto path = QDir(directory_).filePath(weights.filename);
    auto task = QtConcurrent::run(&worker_, [path = std::move(path), weights = std::move(weights), sample_count,
        read = std::move(read), options = std::move(options), offline, stop,
        progress = std::move(progress)]() -> TranscriptionResult {
        try {
            // Whisper pads the mel input and uses signed indices for samples and frames.
            constexpr qint64 padding = WHISPER_CHUNK_SIZE * WHISPER_SAMPLE_RATE + WHISPER_N_FFT;
            constexpr qint64 max_samples = std::numeric_limits<int>::max() - padding;
            std::vector<float> samples;
            if (sample_count <= 0)
                return {{}, QObject::tr("The recording contains no retained audio.")};
            if (sample_count > max_samples || quint64(sample_count + padding) > samples.max_size())
                return {{}, QObject::tr("The recording exceeds Whisper's supported input size.")};

            ProgressReporter reporter{progress, stop, {}};
            if (stop.stop_requested())
                return {};
            LFLOG_DEBUG << "Offline Whisper " << whisper_version() << ", model=" << weights.filename.toStdString()
                        << ", SHA-256=" << weights.sha256.toHex().toStdString()
                        << ", model bytes=" << weights.size << ", GPU requested=" << options.use_gpu
                        << ", flash attention=" << offline.flash_attention << ", diagnostics=" << offline.diagnostic_logging;
            whisper_diagnostics = offline.diagnostic_logging;
            const auto reset_logging = qScopeGuard([] { whisper_diagnostics = false; });
            auto [context, error] = load(path, weights, options, reporter, offline.flash_attention);
            if (!context)
                return {{}, std::move(error)};

            const auto mel_frames = (sample_count + padding - WHISPER_N_FFT) / WHISPER_HOP_LENGTH;
            const auto mel_elements = mel_frames * whisper_model_n_mels(context.get());
            if (mel_elements > std::numeric_limits<int>::max() || quint64(mel_elements) > samples.max_size())
                return {{}, QObject::tr("The recording exceeds Whisper's supported input size.")};

            reporter.update(Stage::Transcribing, -1);
            samples.resize(size_t(sample_count));
            constexpr qint64 read_samples = 30 * qint64(transcription_sample_rate);
            for (qint64 begin = 0; begin < sample_count;) {
                if (stop.stop_requested())
                    return {};
                const auto end = std::min(begin + read_samples, sample_count);
                const auto pcm = read(begin, end);
                if (pcm.size() != 2 * (end - begin))
                    return {{}, QObject::tr("Could not read the complete recording.")};
                for (qint64 i = 0; i < end - begin; ++i)
                    samples[size_t(begin + i)] = qFromLittleEndian<qint16>(pcm.constData() + 2 * i) / 32768.0f;
                begin = end;
            }
            if (stop.stop_requested())
                return {};
            return decode(context.get(), samples, options, reporter, false, 4, &offline);
        } catch (const std::bad_alloc &) {
            return {{}, QObject::tr("There is not enough memory to transcribe the complete recording.")};
        } catch (const std::length_error &) {
            return {{}, QObject::tr("The complete recording exceeds the available buffer size.")};
        }
    });
    co_return co_await qCoro(task).takeResult();
}

struct TranscriptPreview::State {
    static constexpr qsizetype queue_limit = 16;
    static constexpr qint64 second = transcription_sample_rate;
    static constexpr qint64 forced_window = 12 * second;
    static constexpr qint64 overlap = second;
    static constexpr qsizetype text_limit = 12000;

    struct Event {
        quint64 sequence;
        qint64 offset;
        QByteArray pcm; // Empty for a discontinuity.
    };

    State(QString directory, WhisperModel model, TranscriptionOptions options)
        : worker([this, directory = std::move(directory), model, options = std::move(options)](std::stop_token stop) {
            try {
                recognizePreview(directory, model, options, stop);
            } catch (const std::exception &) {
                LFLOG_TRACE << "Live preview worker failed while buffering or recognizing retained audio";
                setStatus(QObject::tr("Live preview failed. The recording is still available."));
            }
            accepting.store(false, std::memory_order_relaxed);
        })
    {}

    void submit(qint64 offset, QByteArrayView pcm) noexcept
    {
        if (!accepting.load(std::memory_order_relaxed))
            return;
        const auto sequence = ++submitted;
        try {
            const std::unique_lock lock(queue_mutex, std::try_to_lock);
            if (lock.owns_lock() && std::ssize(queue) < queue_limit) {
                queue.push_back({sequence, offset, QByteArray(pcm.data(), pcm.size())});
                wake.notify_one();
                return;
            }
        } catch (const std::exception &) {
            // Preview allocations and backpressure cannot fail the recording writer.
        }
        lost.store(sequence, std::memory_order_relaxed);
        wake.notify_one();
    }

    void setStatus(QString status)
    {
        const std::lock_guard lock(output_mutex);
        output.status = std::move(status);
    }

    void publish(QString text, bool missing)
    {
        const std::lock_guard lock(output_mutex);
        output.gap |= missing;
        if (text.isEmpty())
            return;
        if (!output.text.isEmpty())
            output.text += u'\n';
        output.text += text;
        if (output.text.size() > text_limit) {
            const auto trim = output.text.size() - text_limit;
            const auto line = output.text.indexOf(u'\n', trim);
            output.text.remove(0, line >= 0 ? line + 1 : trim);
        }
    }

    void recognizePreview(const QString &directory, WhisperModel model, const TranscriptionOptions &options,
        std::stop_token stop)
    {
        const auto weights = whisperWeights(model);
        const auto path = QDir(directory).filePath(weights.filename);
        WhisperContext context(nullptr, whisper_free);
        ProgressReporter reporter{{}, stop, {}};
        std::vector<float> pending;
        qint64 input_begin = 0;
        qint64 owned_begin = 0;
        quint64 expected = 1;
        const auto end = [&] { return input_begin + qint64(pending.size()); };

        const auto recognize = [&](qint64 cut, qint64 input_end) {
            if (cut <= owned_begin || stop.stop_requested())
                return true;
            const auto samples = std::span(pending).first(input_end - input_begin);
            // With capture gating off, skip quiet batches before loading or invoking Whisper.
            if (std::ranges::none_of(samples, [](float sample) { return std::abs(sample) >= 0.0025f; }))
                return true;
            if (!context) {
                setStatus(QObject::tr("Loading local preview model…"));
                auto [loaded, error] = load(path, weights, options, reporter);
                if (!loaded) {
                    if (!stop.stop_requested())
                        setStatus(std::move(error));
                    return false;
                }
                context = std::move(loaded);
            }
            setStatus(QObject::tr("Recognizing preview locally…"));
            LFLOG_TRACE << "Live preview owns samples " << owned_begin << " to " << cut
                        << ", input range " << input_begin << " to " << input_end;
            std::vector<float> audio(samples.begin(), samples.end());
            audio.resize(std::max(audio.size(), size_t(min_samples)), 0.0f);
            const auto result = decode(context.get(), audio, options, reporter, true, 2);
            if (!result.error.isEmpty()) {
                setStatus(result.error);
                return false;
            }
            if (stop.stop_requested())
                return true;
            QString text;
            const PreviewRange range{owned_begin, cut, input_begin};
            for (const auto &segment : result.transcript.segments) {
                auto time = segment.time;
                if (ownsTranscriptSegment(range, input_end, time) &&
                    (input_begin == owned_begin ||
                        (time.start.count() + time.end.count()) * 8 >= owned_begin))
                    text += segment.text;
            }
            publish(text.trimmed(), false);
            setStatus({});
            return true;
        };

        const auto flush = [&](bool missing) {
            if (!recognize(end(), end()))
                return false;
            pending.clear();
            if (missing)
                publish(QObject::tr("[Preview gap]"), true);
            return true;
        };

        LFLOG_DEBUG << "Live Transcript preview started with VAD boundaries and "
                    << forced_window / second << " second windows for continuous speech";
        while (!stop.stop_requested()) {
            std::optional<Event> event;
            quint64 dropped = 0;
            {
                std::unique_lock lock(queue_mutex);
                // A failed try_lock can report a drop while we hold queue_mutex.
                // Periodic polling also notices a final drop if its notification raced the wait.
                const bool ready = wake.wait_for(lock, stop, std::chrono::milliseconds(250), [&] {
                    return !queue.empty() || lost.load(std::memory_order_relaxed) >= expected;
                });
                if (stop.stop_requested())
                    break;
                if (!ready)
                    continue;
                if (!queue.empty()) {
                    event = std::move(queue.front());
                    queue.pop_front();
                } else {
                    dropped = lost.load(std::memory_order_relaxed);
                }
            }
            if (!event) {
                LFLOG_DEBUG << "Live preview missed retained events " << expected << " through " << dropped;
                if (!flush(true))
                    return;
                expected = dropped + 1;
                continue;
            }
            const bool missing = event->sequence != expected || (!pending.empty() && event->offset != end());
            if (missing) {
                LFLOG_DEBUG << "Discontinuous live preview at sample " << event->offset
                            << ", expected event " << expected << ", received " << event->sequence;
                if (!flush(true))
                    return;
            }
            expected = event->sequence + 1;
            if (event->pcm.isEmpty()) {
                LFLOG_TRACE << "Live preview boundary at sample " << event->offset;
                if (!flush(false))
                    return;
                continue;
            }
            if (pending.empty())
                input_begin = owned_begin = event->offset;
            for (qsizetype offset = 0; offset < event->pcm.size(); offset += 2)
                pending.push_back(qFromLittleEndian<qint16>(event->pcm.constData() + offset) / 32768.0f);

            if (end() >= owned_begin + forced_window + overlap) {
                const auto cut = owned_begin + forced_window;
                if (!recognize(cut, cut + overlap))
                    return;
                pending.erase(pending.begin(), pending.begin() + (cut - overlap - input_begin));
                input_begin = cut - overlap;
                owned_begin = cut;
            }
        }
        LFLOG_DEBUG << "Live Transcript preview worker stopped";
    }

    std::mutex queue_mutex;
    std::condition_variable_any wake;
    std::deque<Event> queue;
    std::atomic<bool> accepting{true};
    quint64 submitted = 0; // Single producer, the serialized capture worker.
    std::atomic<quint64> lost{0};
    mutable std::mutex output_mutex;
    TranscriptPreviewState output{{}, QObject::tr("Waiting for retained speech…"), false};
    std::jthread worker;
};

TranscriptPreview::TranscriptPreview(QString directory, WhisperModel model, TranscriptionOptions options)
    : state_(std::make_unique<State>(std::move(directory), model, std::move(options)))
{}

TranscriptPreview::~TranscriptPreview() = default;

void TranscriptPreview::tryAudio(qint64 offset, QByteArrayView pcm) noexcept { state_->submit(offset, pcm); }
void TranscriptPreview::tryBoundary(TranscriptBoundary boundary) noexcept { state_->submit(boundary.offset, {}); }
void TranscriptPreview::cancel() { state_->worker.request_stop(); }
bool TranscriptPreview::running() const { return state_->accepting.load(std::memory_order_relaxed); }

TranscriptPreviewState TranscriptPreview::snapshot() const
{
    const std::lock_guard lock(state_->output_mutex);
    return state_->output;
}

} // namespace gloriosus
