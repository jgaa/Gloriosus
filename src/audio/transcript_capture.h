#pragma once

#include "microphone_recorder.h"
#include "transcript_store.h"

namespace gloriosus {

/** Recording is authoritative. Live observers receive committed PCM through a nonblocking handoff. */
class TranscriptLiveSink {
public:
    virtual ~TranscriptLiveSink() = default;
    virtual void tryAudio(qint64 offset, QByteArrayView pcm) noexcept = 0;
    virtual void tryBoundary(TranscriptBoundary boundary) noexcept = 0;
};

struct TranscriptPreviewState {
    QString text;
    QString status;
    bool gap = false;
    bool operator==(const TranscriptPreviewState &) const = default;
};

/** Bounded, local recognition independent of the recorder and its storage worker. */
class TranscriptPreview final : public TranscriptLiveSink {
public:
    TranscriptPreview(QString directory, WhisperModel model, TranscriptionOptions options);
    ~TranscriptPreview() override;
    void tryAudio(qint64 offset, QByteArrayView pcm) noexcept override;
    void tryBoundary(TranscriptBoundary boundary) noexcept override;
    void cancel();
    bool running() const;
    TranscriptPreviewState snapshot() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

/** Normalizes PCM, gates speech and checkpoints audio on the serialized storage worker. */
class TranscriptCapture {
public:
    TranscriptCapture(TranscriptStore &store, QString session, QAudioFormat input,
        bool gate_enabled, const QString &vad_path, std::shared_ptr<TranscriptLiveSink> live = {});
    ~TranscriptCapture();
    bool append(QByteArrayView bytes);
    void finish(std::optional<AudioBoundary> kind);
    float level() const { return level_; }
    qint64 elapsed() const { return elapsed_; }
    qint64 pending() const;
    bool speech() const { return speech_; }

private:
    struct Vad;
    void frame(std::span<const float> samples);
    void retain(QByteArrayView bytes);
    void flush();
    void boundary(qint64 removed, AudioBoundary kind);

    TranscriptStore &store_;
    QString session_;
    MicrophonePcm pcm_;
    std::unique_ptr<Vad> vad_;
    std::shared_ptr<TranscriptLiveSink> live_;
    std::vector<float> frames_;
    QByteArray pre_roll_;
    QByteArray silence_;
    QByteArray ready_;
    qint64 elapsed_ = 0;
    qint64 offset_ = 0;
    qint64 dropped_ = 0;
    float level_ = 0;
    bool enabled_;
    bool speech_ = false;
};

} // namespace gloriosus
