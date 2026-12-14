#pragma once

#include "microphone_recorder.h"
#include "transcript_store.h"

namespace gloriosus {

/** Recording is the authoritative sink. Future live observers must use a nonblocking handoff. */
class TranscriptLiveSink {
public:
    virtual ~TranscriptLiveSink() = default;
    virtual void tryAudio(qint64 offset, QByteArrayView pcm) noexcept = 0;
    virtual void tryBoundary(TranscriptBoundary boundary) noexcept = 0;
};

/** Normalizes PCM, gates speech and checkpoints audio on the serialized storage worker. */
class TranscriptCapture {
public:
    TranscriptCapture(TranscriptStore &store, QString session, QAudioFormat input,
        bool gate_enabled, const QString &vad_path);
    ~TranscriptCapture();
    bool append(QByteArrayView bytes);
    void finish(AudioBoundary kind);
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
    std::unique_ptr<TranscriptLiveSink> live_;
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
