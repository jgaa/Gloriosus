#include "transcript_capture.h"
#include "local_transcriber.h"

#include <gloriosus/logging.h>

#include <QFileInfo>
#include <QtEndian>

#include <whisper.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace gloriosus {
namespace {
constexpr int frame_samples = 512;
constexpr int bytes_per_ms = 32;
constexpr int pre_roll = 300 * bytes_per_ms;
constexpr int silence_threshold = 800 * bytes_per_ms;
constexpr int tail = 300 * bytes_per_ms;
constexpr int checkpoint_bytes = transcription_sample_rate * 2;

}

struct TranscriptCapture::Vad {
    explicit Vad(const QString &path)
    {
        if (!QFileInfo::exists(path))
            return;
        configureWhisperLogging();
        auto params = whisper_vad_default_context_params();
        params.n_threads = 1;
        params.use_gpu = false;
        context.reset(whisper_vad_init_from_file_with_params(path.toUtf8().constData(), params));
        if (!context)
            LFLOG_WARN << "Silero initialization failed, using level-based speech detection";
    }

    bool speech(std::span<const float> samples)
    {
        if (context) {
            if (!whisper_vad_detect_speech_no_reset(context.get(), samples.data(), int(samples.size())) ||
                whisper_vad_n_probs(context.get()) != 1)
                throw std::runtime_error("Silero could not process microphone audio.");
            const auto probability = whisper_vad_probs(context.get())[0];
            return probability >= 0.5f;
        }
        // Keep a low fallback threshold so quiet near-field speech survives without weights.
        float energy = 0;
        for (const auto sample : samples)
            energy += sample * sample;
        return energy >= float(samples.size()) * 0.0025f * 0.0025f;
    }

    std::unique_ptr<whisper_vad_context, decltype(&whisper_vad_free)> context{nullptr, whisper_vad_free};
};

TranscriptCapture::TranscriptCapture(TranscriptStore &store, QString session, QAudioFormat input,
    bool gate_enabled, const QString &vad_path, std::shared_ptr<TranscriptLiveSink> live)
    : store_(store), session_(std::move(session)), pcm_(input, std::numeric_limits<size_t>::max()),
      vad_(gate_enabled ? std::make_unique<Vad>(vad_path) : nullptr),
      live_(std::move(live)), offset_(store_.session(session_, false).samples), enabled_(gate_enabled)
{
    LFLOG_DEBUG << "Transcript gate started with " << (!vad_ ? "VAD off" : vad_->context ? "Silero" : "level threshold");
}

TranscriptCapture::~TranscriptCapture() = default;

bool TranscriptCapture::append(QByteArrayView bytes)
{
    level_ = pcm_.append(bytes);
    const auto &converted = pcm_.samples();
    elapsed_ += converted.size();
    frames_.insert(frames_.end(), converted.begin(), converted.end());
    pcm_.clearSamples();
    auto remaining = std::span<const float>(frames_);
    while (remaining.size() >= frame_samples) {
        frame(remaining.first(frame_samples));
        remaining = remaining.subspan(frame_samples);
    }
    frames_.erase(frames_.begin(), frames_.end() - qsizetype(remaining.size()));
    return speech_;
}

qint64 TranscriptCapture::pending() const
{
    return ready_.size() / 2;
}

void TranscriptCapture::frame(std::span<const float> samples)
{
    QByteArray bytes(qsizetype(samples.size() * 2), Qt::Uninitialized);
    auto *output = bytes.data();
    for (const auto sample : samples) {
        const auto value = qint16(std::clamp(std::lround(32768.0f * sample), -32768l, 32767l));
        qToLittleEndian(value, output);
        output += 2;
    }
    if (!enabled_ || vad_->speech(samples)) {
        if (!speech_) {
            if (dropped_ > 0) {
                boundary(dropped_, AudioBoundary::Silence);
                dropped_ = 0;
            }
            retain(pre_roll_);
            pre_roll_.clear();
            LFLOG_TRACE << "Speech gate opened";
        }
        retain(silence_);
        silence_.clear();
        retain(bytes);
        speech_ = true;
        return;
    }
    if (speech_) {
        silence_.append(bytes);
        if (silence_.size() < silence_threshold)
            return;
        retain(QByteArrayView(silence_).first(tail));
        flush();
        if (live_)
            live_->tryBoundary({offset_, 0, AudioBoundary::Silence});
        bytes = silence_.sliced(tail);
        silence_.clear();
        speech_ = false;
        LFLOG_TRACE << "Speech gate closed after silence threshold";
    }
    pre_roll_.append(bytes);
    if (pre_roll_.size() > pre_roll) {
        const auto excess = pre_roll_.size() - pre_roll;
        dropped_ += excess / 2;
        pre_roll_.remove(0, excess);
    }
}

void TranscriptCapture::retain(QByteArrayView bytes)
{
    ready_.append(bytes);
    if (ready_.size() >= checkpoint_bytes)
        flush();
}

void TranscriptCapture::flush()
{
    if (ready_.isEmpty())
        return;
    store_.append(session_, ready_);
    if (live_)
        live_->tryAudio(offset_, ready_);
    offset_ += ready_.size() / 2;
    ready_.clear();
}

void TranscriptCapture::boundary(qint64 removed, AudioBoundary kind)
{
    flush();
    store_.boundary(session_, removed, kind);
    if (live_)
        live_->tryBoundary({offset_, removed, kind});
}

void TranscriptCapture::finish(std::optional<AudioBoundary> kind)
{
    if (!frames_.empty())
        frame(frames_);
    if (speech_)
        retain(QByteArrayView(silence_).first(std::min<qsizetype>(tail, silence_.size())));
    dropped_ += (speech_ ? std::max<qsizetype>(0, silence_.size() - tail) : pre_roll_.size()) / 2;
    if (dropped_ > 0)
        boundary(dropped_, AudioBoundary::Silence);
    if (kind)
        boundary(0, *kind);
    else
        flush();
    LFLOG_DEBUG << "Finished transcript capture at sample " << offset_;
}

} // namespace gloriosus
