#include "microphone_recorder.h"

#include <gloriosus/logging.h>

#include <QAudioSource>
#include <QIODevice>

#include <algorithm>
#include <cmath>

namespace gloriosus {

MicrophonePcm::MicrophonePcm(QAudioFormat format, size_t limit) : format_(format), limit_(limit)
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
    for (qsizetype frame = 0; frame < frames && samples_.size() < limit_; ++frame) {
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
        while (remaining > 0 && samples_.size() < limit_) {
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

MicrophoneSource::MicrophoneSource(QObject *parent) : QObject(parent) {}
MicrophoneSource::~MicrophoneSource() { close(); }

bool MicrophoneSource::prepare(const QAudioDevice &device, bool stop_on_interruption)
{
    close();
    if (device.isNull()) {
        emit failed(tr("No microphone is available."));
        return false;
    }
    format_.setSampleRate(transcription_sample_rate);
    format_.setChannelCount(1);
    format_.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format_))
        format_ = device.preferredFormat();
    if (!format_.isValid() || format_.bytesPerFrame() <= 0) {
        emit failed(tr("The microphone does not provide a supported PCM format."));
        return false;
    }

    source_ = std::make_unique<QAudioSource>(device, format_);
    source_->setBufferSize(format_.bytesForDuration(100000));
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    using AudioState = QtAudio::State;
#else
    using AudioState = QAudio::State;
#endif
    const QPointer<QAudioSource> source(source_.get());
    connect(source_.get(), &QAudioSource::stateChanged, this, [this, source, stop_on_interruption](AudioState state) {
        const auto interrupted = state == QtAudio::StoppedState ||
            (stop_on_interruption && state == QtAudio::SuspendedState);
        if (!interrupted || !stream_ || (!stop_on_interruption && source_->error() == QtAudio::NoError))
            return;
        const auto generation = generation_;
        const auto error = int(source_->error());
        QMetaObject::invokeMethod(this, [this, source, generation, error] {
            if (!stream_ || !source || source_.get() != source.data() || generation != generation_)
                return;
            LFLOG_WARN << "Microphone stream interrupted, Qt audio error " << error;
            close();
            emit failed(tr("The microphone stopped unexpectedly."));
        }, Qt::QueuedConnection);
    });
    return true;
}

bool MicrophoneSource::start()
{
    if (!source_)
        return false;
    stream_ = source_->start();
    if (!stream_ || source_->error() != QtAudio::NoError) {
        LFLOG_TRACE << "Starting microphone failed, Qt audio error " << int(source_->error());
        close();
        emit failed(tr("Cannot start the microphone."));
        return false;
    }
    connect(stream_, &QIODevice::readyRead, this, [this] { drain(); });
    LFLOG_DEBUG << "Microphone opened, rate " << format_.sampleRate()
                << ", channels " << format_.channelCount();
    return true;
}

void MicrophoneSource::drain(int max_blocks)
{
    const auto generation = generation_;
    for (int i = 0; i < max_blocks && stream_ && stream_->bytesAvailable() > 0; ++i) {
        const auto block = stream_->read(16384);
        if (block.isEmpty() || !receiver_(block) || generation != generation_)
            return;
    }
    if (stream_ && stream_->bytesAvailable() > 0)
        QMetaObject::invokeMethod(this, [this, generation] {
            if (generation == generation_)
                drain();
        }, Qt::QueuedConnection);
}

void MicrophoneSource::pause(bool suspend)
{
    ++generation_;
    if (stream_)
        disconnect(stream_, nullptr, this, nullptr);
    stream_ = nullptr;
    if (source_) {
        if (suspend)
            source_->suspend();
        else
            source_->stop();
    }
}

void MicrophoneSource::close()
{
    pause();
    source_.reset();
}

MicrophoneRecorder::MicrophoneRecorder(QObject *parent) : QObject(parent)
{
    meter_.setInterval(50);
    connect(&meter_, &QTimer::timeout, this, [this] {
        emit updated();
        level_ *= 0.65f;
    });
    connect(&source_, &MicrophoneSource::failed, this, [this](const QString &error) {
        cancel();
        emit failed(error);
    });
    source_.setReceiver([this](QByteArrayView bytes) {
        if (!pcm_ || paused_)
            return false;
        level_ = std::max(level_, pcm_->append(bytes));
        if (!atLimit())
            return true;
        source_.pause(true);
        paused_ = true;
        level_ = 0;
        emit updated();
        return false;
    });
}

MicrophoneRecorder::~MicrophoneRecorder() { cancel(); }

bool MicrophoneRecorder::start(const QAudioDevice &device)
{
    cancel();
    if (!source_.prepare(device))
        return false;
    pcm_ = std::make_unique<MicrophonePcm>(source_.format());
    active_ = source_.start();
    if (active_)
        meter_.start();
    return active_;
}

void MicrophoneRecorder::togglePause()
{
    if (!active_ || atLimit())
        return;
    if (paused_) {
        paused_ = false;
        if (!source_.start())
            return;
    } else {
        source_.drain();
        paused_ = true;
        source_.pause();
        level_ = 0.0f;
    }
    emit updated();
}

std::vector<float> MicrophoneRecorder::finish()
{
    source_.drain();
    auto samples = pcm_ ? pcm_->take() : std::vector<float>{};
    cancel();
    return samples;
}

void MicrophoneRecorder::cancel()
{
    meter_.stop();
    source_.close();
    pcm_.reset();
    active_ = false;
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
