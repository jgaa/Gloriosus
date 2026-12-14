#include "microphone_recorder.h"

#include <gloriosus/logging.h>

#include <QAudioSource>
#include <QIODevice>

#include <algorithm>
#include <cmath>

namespace gloriosus {

MicrophonePcm::MicrophonePcm(QAudioFormat format) : format_(format)
{
}

float MicrophonePcm::append(QByteArrayView bytes)
{
    const auto frame_size = format_.bytesPerFrame();
    const auto sample_size = format_.bytesPerSample();
    const int input_rate = format_.sampleRate();
    const int channels = format_.channelCount();
    if (frame_size <= 0 || input_rate <= 0)
        return 0.0f;
    remainder_.append(bytes);
    const auto frames = remainder_.size() / frame_size;
    const char *data = remainder_.constData();
    float peak = 0.0f;
    for (qsizetype frame = 0; frame < frames && samples_.size() < max_dictation_samples; ++frame) {
        float mono = 0.0f;
        for (int channel = 0; channel < channels; ++channel) {
            const float sample = format_.normalizedSampleValue(data + channel * sample_size);
            if (std::isfinite(sample)) {
                const float amplitude = std::clamp(sample, -1.0f, 1.0f);
                mono += amplitude;
                peak = std::max(peak, std::abs(amplitude));
            }
        }
        data += frame_size;
        mono /= channels;
        // Integrate each input frame over the overlapping output sample windows.
        int remaining = transcription_sample_rate;
        while (remaining > 0 && samples_.size() < max_dictation_samples) {
            const int width = std::min(input_rate - phase_, remaining);
            sum_ += mono * width;
            phase_ += width;
            remaining -= width;
            if (phase_ == input_rate) {
                samples_.push_back(sum_ / input_rate);
                phase_ = 0;
                sum_ = 0.0f;
            }
        }
    }
    remainder_.remove(0, frames * frame_size);
    return peak;
}

MicrophoneRecorder::MicrophoneRecorder(QObject *parent) : QObject(parent)
{
    meter_.setInterval(50);
    connect(&meter_, &QTimer::timeout, this, [this] {
        emit updated();
        level_ *= 0.65f;
    });
}

MicrophoneRecorder::~MicrophoneRecorder()
{
    cancel();
}

bool MicrophoneRecorder::start(const QAudioDevice &device)
{
    cancel();
    if (device.isNull()) {
        emit failed(tr("No microphone is available."));
        return false;
    }

    QAudioFormat format;
    format.setSampleRate(transcription_sample_rate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format))
        format = device.preferredFormat();
    if (!format.isValid() || format.bytesPerFrame() <= 0) {
        emit failed(tr("The microphone does not provide a supported PCM format."));
        return false;
    }

    pcm_ = std::make_unique<MicrophonePcm>(format);
    source_ = std::make_unique<QAudioSource>(device, format);
    source_->setBufferSize(format.bytesForDuration(100000));
    if (!openStream())
        return false;
    const auto *source = source_.get();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    using AudioState = QtAudio::State;
#else
    using AudioState = QAudio::State;
#endif
    connect(source_.get(), &QAudioSource::stateChanged, this, [this, source](AudioState state) {
        if (source_.get() != source || !source_ || source_->state() != state
                || state != QtAudio::StoppedState || source_->error() == QtAudio::NoError)
            return;
        LFLOG_ERROR << "Microphone capture stopped with error " << int(source_->error());
        cancel();
        emit failed(tr("The microphone stopped unexpectedly."));
    }, Qt::QueuedConnection);
    meter_.start();
    LFLOG_DEBUG << "Microphone capture started at " << format.sampleRate() << " Hz";
    return true;
}

bool MicrophoneRecorder::openStream()
{
    stream_ = source_->start();
    if (!stream_ || source_->error() != QtAudio::NoError) {
        cancel();
        emit failed(tr("Cannot start the microphone."));
        return false;
    }
    connect(stream_, &QIODevice::readyRead, this, &MicrophoneRecorder::collect);
    return true;
}

void MicrophoneRecorder::collect()
{
    if (!stream_ || paused_ || atLimit())
        return;
    while (stream_->bytesAvailable() > 0 && !atLimit()) {
        const auto block = stream_->read(32768);
        if (block.isEmpty())
            break;
        level_ = std::max(level_, pcm_->append(block));
    }
    if (atLimit()) {
        source_->suspend();
        paused_ = true;
        level_ = 0.0f;
        emit updated();
    }
}

void MicrophoneRecorder::togglePause()
{
    if (!source_ || atLimit())
        return;
    if (paused_) {
        paused_ = false;
        if (!openStream())
            return;
    } else {
        collect();
        paused_ = true;
        // Release the microphone during a pause and keep the PCM already recorded.
        stream_ = nullptr;
        source_->stop();
        level_ = 0.0f;
    }
    emit updated();
}

std::vector<float> MicrophoneRecorder::finish()
{
    collect();
    auto samples = pcm_ ? pcm_->take() : std::vector<float>{};
    cancel();
    return samples;
}

void MicrophoneRecorder::cancel()
{
    meter_.stop();
    stream_ = nullptr;
    source_.reset();
    pcm_.reset();
    paused_ = false;
    level_ = 0.0f;
}

bool MicrophoneRecorder::atLimit() const
{
    return pcm_ && pcm_->samples().size() >= max_dictation_samples;
}

int MicrophoneRecorder::seconds() const
{
    return pcm_ ? int(pcm_->samples().size() / transcription_sample_rate) : 0;
}

} // namespace gloriosus
