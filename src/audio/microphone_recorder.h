#pragma once

#include <gloriosus/audio.h>

#include <QAudioDevice>
#include <QAudioFormat>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <memory>
#include <span>

class QAudioSource;
class QIODevice;

namespace gloriosus {

/** Streaming conversion from an input device's PCM format to bounded 16 kHz mono. */
class MicrophonePcm {
public:
    explicit MicrophonePcm(QAudioFormat format, size_t limit = max_dictation_samples);
    float append(QByteArrayView bytes);
    const std::vector<float> &samples() const { return samples_; }
    std::vector<float> take() { return std::move(samples_); }
    void clearSamples() { samples_.clear(); }

private:
    QAudioFormat format_;
    QByteArray remainder_;
    std::vector<float> samples_;
    size_t limit_;
    int phase_ = 0;
    float sum_ = 0;
};

/** Owns a Qt input stream and supplies bounded raw blocks on the owning thread. */
class MicrophoneSource final : public QObject {
    Q_OBJECT
public:
    using Receiver = std::function<bool(QByteArrayView)>;
    explicit MicrophoneSource(QObject *parent = nullptr);
    ~MicrophoneSource() override;
    bool prepare(const QAudioDevice &device, bool stop_on_interruption = false);
    bool start();
    void drain(int max_blocks = 8);
    void pause(bool suspend = false);
    void close();
    QAudioFormat format() const { return format_; }
    void setReceiver(Receiver receiver) { receiver_ = std::move(receiver); }

signals:
    void failed(QString error);

private:
    QAudioFormat format_;
    std::unique_ptr<QAudioSource> source_;
    QPointer<QIODevice> stream_;
    Receiver receiver_;
    quint64 generation_ = 0;
};

/** A profile-scoped, main-thread microphone lease shared by all capture views. */
class MicrophoneLease {
public:
    bool acquire(const void *owner)
    {
        if (owner_ && owner_ != owner)
            return false;
        owner_ = owner;
        return true;
    }
    void release(const void *owner) { if (owner_ == owner) owner_ = nullptr; }
private:
    const void *owner_ = nullptr;
};

class MicrophoneRecorder final : public QObject {
    Q_OBJECT
public:
    explicit MicrophoneRecorder(QObject *parent = nullptr);
    ~MicrophoneRecorder() override;

    bool start(const QAudioDevice &device);
    void togglePause();
    std::vector<float> finish();
    void cancel();
    bool paused() const { return paused_; }
    bool atLimit() const;
    int seconds() const;
    float level() const { return level_; }

signals:
    void updated();
    void failed(QString error);

private:
    MicrophoneSource source_;
    std::unique_ptr<MicrophonePcm> pcm_;
    QTimer meter_;
    float level_ = 0.0f;
    bool paused_ = false;
    bool active_ = false;
};

} // namespace gloriosus
