#pragma once

#include <gloriosus/audio.h>

#include <QAudioDevice>
#include <QAudioFormat>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <memory>

class QAudioSource;
class QIODevice;

namespace gloriosus {

/** Streaming conversion from an input device's PCM format to bounded 16 kHz mono. */
class MicrophonePcm {
public:
    explicit MicrophonePcm(QAudioFormat format);
    float append(QByteArrayView bytes);
    const std::vector<float> &samples() const { return samples_; }
    std::vector<float> take() { return std::move(samples_); }

private:
    QAudioFormat format_;
    QByteArray remainder_;
    std::vector<float> samples_;
    int phase_ = 0;
    float sum_ = 0;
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
    bool openStream();
    void collect();

    std::unique_ptr<QAudioSource> source_;
    QPointer<QIODevice> stream_;
    std::unique_ptr<MicrophonePcm> pcm_;
    QTimer meter_;
    float level_ = 0.0f;
    bool paused_ = false;
};

} // namespace gloriosus
