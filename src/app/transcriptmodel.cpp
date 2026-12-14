#include "transcriptmodel.h"

#include "transcriptcleanupsettings.h"

#include <gloriosus/logging.h>

#include <QAudioSink>
#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPermissions>
#include <QScopeGuard>
#include <QSysInfo>
#include <QCoroFuture>
#include <QtConcurrentRun>
#include <QtEndian>
#include <qcoro/core/qcorosignal.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace gloriosus {
namespace {
constexpr qint64 second = transcription_sample_rate;
constexpr int queue_limit = 64;
constexpr int playback_read_samples = transcription_sample_rate / 2;

QString label(QString name)
{
    name = name.simplified().left(160);
    return name.isEmpty() ? QObject::tr("New transcript") : name;
}

QString settingsKey(WhisperModel model, const TranscriptionOptions &options)
{
    return QString::fromUtf8(QJsonDocument(QJsonArray{int(model), options.language,
        QJsonArray::fromStringList(options.known_words_and_phrases)}).toJson(QJsonDocument::Compact));
}

QList<QAudioFormat> playbackFormats(const QAudioDevice &device)
{
    const auto preferred = device.preferredFormat();
    QAudioFormat pcm;
    pcm.setSampleRate(transcription_sample_rate);
    pcm.setSampleFormat(QAudioFormat::Int16);
    QList<QAudioFormat> formats;
    for (const auto channels : {QAudioFormat::ChannelConfigMono, QAudioFormat::ChannelConfigStereo}) {
        for (auto format : {preferred, pcm}) {
            // A channel count alone leaves the channel positions unspecified.
            format.setChannelConfig(channels);
            if (format.isValid() && !formats.contains(format) && device.isFormatSupported(format))
                formats.append(format);
        }
    }
    if (preferred.channelCount() > 2 && device.isFormatSupported(preferred))
        formats.append(preferred);
    return formats;
}

QByteArray speakerPcm(const QByteArray &pcm, qint64 begin, qint64 end, QAudioFormat format)
{
    const auto rate = format.sampleRate();
    const auto first = (begin * rate + transcription_sample_rate - 1) / transcription_sample_rate;
    const auto last = (end * rate + transcription_sample_rate - 1) / transcription_sample_rate;
    if (rate == transcription_sample_rate && format.channelCount() == 1 &&
        format.sampleFormat() == QAudioFormat::Int16 && QSysInfo::ByteOrder == QSysInfo::LittleEndian)
        return pcm;

    const auto front_left = format.channelOffset(QAudioFormat::FrontLeft);
    const auto front_right = format.channelOffset(QAudioFormat::FrontRight);
    const bool mapped_front_pair = front_left >= 0 && front_right >= 0;
    QByteArray result((last - first) * format.bytesPerFrame(), Qt::Uninitialized);
    auto *destination = result.data();
    const auto write = [&destination](auto value) {
        std::memcpy(destination, &value, sizeof(value));
        destination += sizeof(value);
    };
    for (auto frame = first; frame < last; ++frame) {
        const auto offset = frame * transcription_sample_rate / rate - begin;
        const auto mono = qFromLittleEndian<qint16>(pcm.constData() + 2 * offset);
        for (int channel = 0; channel < format.channelCount(); ++channel) {
            const bool active = format.channelCount() <= 2 ||
                (mapped_front_pair ? channel == front_left || channel == front_right : channel < 2);
            const auto sample = active ? mono : qint16{0};
            switch (format.sampleFormat()) {
            case QAudioFormat::UInt8: write(quint8((int(sample) + 32768) / 256)); break;
            case QAudioFormat::Int16: write(sample); break;
            case QAudioFormat::Int32: write(qint32(sample) * 65536); break;
            case QAudioFormat::Float: write(sample / 32768.0f); break;
            default: throw std::runtime_error("Unsupported playback format.");
            }
        }
    }
    return result;
}

} // namespace

TranscriptModel::TranscriptModel(VoiceModel &voice, MicrophoneLease &lease, QString database,
    QString directory, TranscriptCleanup &cleanup, TranscriptCleanupSettings &cleanup_settings)
    : voice_(voice), lease_(lease), cleanup_(cleanup), cleanup_settings_(cleanup_settings), store_(std::move(database), std::move(directory))
{
    worker_.setMaxThreadCount(1);
    connect(&cleanup_settings_, &TranscriptCleanupSettings::changed, this, &TranscriptModel::changed);
    source_.setReceiver([this](QByteArrayView bytes) { return enqueue(bytes); });
    connect(&source_, &MicrophoneSource::failed, this, &TranscriptModel::failCapture, Qt::QueuedConnection);
    connect(&voice_, &VoiceModel::devicesChanged, this, [this] {
        if (listening_ && !std::ranges::any_of(QMediaDevices::audioInputs(), [this](const auto &device) {
                return device.id() == active_device_id_;
            }))
            failCapture(tr("The recording device was disconnected."));
    });
    playback_timer_.setInterval(25);
    connect(&playback_timer_, &QTimer::timeout, this, [this] { feedPlayback(); });
    command([this] {
        store_.open();
        return QString{};
    });
}

TranscriptModel::~TranscriptModel() = default;

QCoro::Task<void> TranscriptModel::shutdown()
{
    closing_ = true;
    ++generation_;
    requesting_ = false;
    stop_.request_stop();
    stopPlayback();
    while (busy_ || playback_reading_)
        co_await qCoro(this, &TranscriptModel::changed);
    if (listening_ || paused_)
        co_await finishCapture(AudioBoundary::Stop);
    auto future = QtConcurrent::run(&worker_, [this] { store_.close(); });
    co_await qCoro(future).waitForFinished();
}

void TranscriptModel::setBusy(bool busy, QString status)
{
    busy_ = busy;
    if (!busy)
        cancellable_ = false;
    status_ = std::move(status);
    if (busy_) {
        error_.clear();
        progress_ = -1;
    }
    emit changed();
}

TranscriptModel::Snapshot TranscriptModel::snapshot(const QString &id) const
{
    Snapshot result{store_.sessions(), {}, -1};
    if (!id.isEmpty()) {
        result.current = store_.session(id);
        if (!result.current.archived)
            result.free = store_.freeBytes(id);
    }
    return result;
}

void TranscriptModel::apply(Snapshot snapshot)
{
    QVariantList rows;
    for (const auto &entry : snapshot.sessions) {
        rows.append(QVariantMap{{"key", entry.id}, {"title", entry.title},
            {"saved", entry.policy == StoragePolicy::Persistent},
            {"temporary", entry.policy == StoragePolicy::Temporary}, {"archived", entry.archived}});
    }
    rows_ = std::move(rows);
    current_ = std::move(snapshot.current);
    committed_ = current_.samples;
    pending_ = 0;
    elapsed_ = current_.elapsed;
    free_bytes_ = snapshot.free;
}

QCoro::Task<void> TranscriptModel::command(Command action, bool cancellable)
{
    if (busy_ || closing_)
        co_return;
    stop_ = std::stop_source{};
    cancellable_ = cancellable;
    setBusy(true, tr("Working…"));
    try {
        auto future = QtConcurrent::run(&worker_, [this, action = std::move(action)] { return snapshot(action()); });
        apply(co_await qCoro(future).takeResult());
        ready_ = true;
    } catch (const std::exception &error) {
        LFLOG_DEBUG << "Transcript command failed: " << error.what();
        error_ = tr("The Transcript operation failed. See the log for details.");
    }
    if (!error_.isEmpty() && !current_.id.isEmpty()) {
        auto refresh = QtConcurrent::run(&worker_, [this, id = current_.id] {
            const auto entries = store_.sessions();
            const bool present = std::ranges::any_of(entries, [&](const auto &item) { return item.id == id; });
            return snapshot(present ? id : QString{});
        });
        try {
            apply(co_await qCoro(refresh).takeResult());
        } catch (const std::exception &) {
            LFLOG_WARN << "Could not refresh Transcript after a storage failure";
        }
    }
    setBusy(false);
}

void TranscriptModel::create(QString name, int policy)
{
    if (!idle() || requesting_ || policy < 0 || policy > 2)
        return;
    stopPlayback();
    playback_cursor_ = 0;
    command([this, name = label(std::move(name)), policy] { return store_.create(name, StoragePolicy(policy)); });
}

void TranscriptModel::select(QString id)
{
    if (!idle() || requesting_ || id == current_.id)
        return;
    stopPlayback();
    playback_cursor_ = 0;
    command([id = std::move(id)] { return id; });
}

void TranscriptModel::rename(QString name)
{
    if (!idle() || requesting_ || selected().isEmpty())
        return;
    command([this, id = selected(), name = label(std::move(name))] {
        store_.rename(id, name);
        return id;
    });
}

void TranscriptModel::record(bool gate)
{
    if (closing_ || !ready_ || selected().isEmpty() || archived() || busy_ || listening_ || requesting_)
        return;
    const QMicrophonePermission permission;
    switch (qApp->checkPermission(permission)) {
    case Qt::PermissionStatus::Undetermined:
        requesting_ = true;
        status_ = tr("Waiting for microphone permission…");
        emit changed();
        qApp->requestPermission(permission, this, [this, gate, generation = generation_](const QPermission &result) {
            if (closing_ || generation != generation_)
                return;
            requesting_ = false;
            status_.clear();
            if (result.status() == Qt::PermissionStatus::Granted)
                record(gate);
            else {
                error_ = tr("Microphone permission was denied.");
                emit changed();
            }
        });
        return;
    case Qt::PermissionStatus::Denied:
        error_ = tr("Microphone permission is denied. Check your system settings.");
        emit changed();
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
    if (!lease_.acquire(this)) {
        error_ = tr("Dictation is using the microphone.");
        emit changed();
        return;
    }
    const auto device = voice_.selectedInput();
    if (device.isNull()) {
        lease_.release(this);
        error_ = tr("Choose an available microphone in Settings → Voice.");
        emit changed();
        return;
    }
    stopPlayback();
    startCapture(device, gate);
}

QCoro::Task<void> TranscriptModel::startCapture(QAudioDevice device, bool gate)
{
    setBusy(true, tr("Opening microphone…"));
    if (!source_.prepare(device, true)) {
        lease_.release(this);
        setBusy(false);
        co_return;
    }
    gate_ = gate;
    const auto id = selected();
    const auto duration = paused_ && pause_time_.isValid() ? pause_time_.elapsed() * 16 : 0;
    const auto path = QDir(voice_.modelDirectory()).filePath(QStringLiteral("ggml-silero-v5.1.2.bin"));
    ++generation_;
    try {
        auto future = QtConcurrent::run(&worker_, [this, id, duration, path, input = source_.format(), gate] {
            if (duration > 0)
                store_.boundary(id, duration, AudioBoundary::Pause);
            capture_base_elapsed_ = store_.session(id, false).elapsed;
            free_cache_ = store_.freeBytes(id);
            if (free_cache_ == 0)
                throw std::runtime_error("No recording space available.");
            capture_ = std::make_unique<TranscriptCapture>(store_, id, input, gate, path);
            capture_failed_ = false;
            meter_time_.start();
        });
        co_await qCoro(future).waitForFinished();
        if (closing_)
            throw std::runtime_error("Closing the Transcript workspace.");
        listening_ = true;
        if (!source_.start())
            throw std::runtime_error("Microphone stream did not start.");
        paused_ = false;
        pause_time_.invalidate();
        device_ = device.description();
        active_device_id_ = device.id();
        status_ = gate_ ? tr("Listening") : tr("Recording");
        LFLOG_DEBUG << "Transcript started microphone capture, append at " << committed_;
    } catch (const std::exception &error) {
        LFLOG_WARN << "Transcript capture setup failed: " << error.what();
        listening_ = false;
        error_ = tr("Could not start recording. Check the microphone and available storage.");
    }
    if (!listening_) {
        source_.close();
        lease_.release(this);
        auto reset = QtConcurrent::run(&worker_, [this] { capture_.reset(); });
        co_await qCoro(reset).result();
        status_ = paused_ ? tr("Paused") : QString{};
    }
    busy_ = false;
    emit changed();
}

bool TranscriptModel::enqueue(QByteArrayView bytes)
{
    if (!listening_)
        return false;
    if (queued_.load() >= queue_limit) {
        LFLOG_WARN << "Transcript capture queue overflow at " << queued_.load() << " blocks";
        QMetaObject::invokeMethod(this, [this] { failCapture(tr("Recording stopped because the writing queue filled.")); },
            Qt::QueuedConnection);
        return false;
    }
    ++queued_;
    worker_.start([this, block = QByteArray(bytes.data(), bytes.size()), id = selected(), generation = generation_] {
        const auto done = qScopeGuard([this] { --queued_; });
        if (!capture_ || capture_failed_)
            return;
        try {
            const bool speech = capture_->append(block);
            if (meter_time_.elapsed() < 100)
                return;
            meter_time_.restart();
            const auto stats = store_.session(id, false);
            if (free_cache_ < 0 || stats.policy == StoragePolicy::MemoryOnly || capture_->elapsed() % second < second / 5)
                free_cache_ = store_.freeBytes(id);
            QMetaObject::invokeMethod(this, [this, generation, speech, samples = stats.samples,
                time = capture_base_elapsed_ + capture_->elapsed(), pending = capture_->pending(),
                level = capture_->level(), free = free_cache_] {
                if (!listening_ || generation != generation_)
                    return;
                status_ = speech ? tr("Recording") : tr("Listening");
                committed_ = samples;
                pending_ = pending;
                elapsed_ = time;
                level_ = level;
                free_bytes_ = free;
                emit changed();
            }, Qt::QueuedConnection);
        } catch (const std::exception &error) {
            LFLOG_WARN << "Transcript capture writer stopped: " << error.what();
            capture_failed_ = true;
            QMetaObject::invokeMethod(this, [this, generation] {
                if (generation == generation_)
                    failCapture(tr("Recording stopped because audio could not be stored. Committed audio is available."));
            }, Qt::QueuedConnection);
        }
    });
    return true;
}

void TranscriptModel::failCapture(QString error)
{
    if (listening_ && !busy_) {
        finishCapture(AudioBoundary::Stop);
        error_ = std::move(error);
        emit changed();
    }
}

QCoro::Task<void> TranscriptModel::finishCapture(AudioBoundary kind)
{
    const auto id = selected();
    if (listening_)
        source_.drain();
    source_.close();
    lease_.release(this);
    listening_ = false;
    paused_ = kind == AudioBoundary::Pause;
    ++generation_;
    level_ = 0;
    const auto duration = !paused_ && pause_time_.isValid() ? pause_time_.elapsed() * 16 : 0;
    if (paused_)
        pause_time_.start();
    else
        pause_time_.invalidate();
    setBusy(true, tr("Finishing recording…"));
    auto job = QtConcurrent::run(&worker_, [this, id, duration, kind] {
        QString error;
        auto capture = std::move(capture_);
        try {
            if (capture && !capture_failed_)
                capture->finish(kind);
            else {
                if (duration > 0)
                    store_.boundary(id, duration, AudioBoundary::Pause);
                store_.boundary(id, 0, kind);
            }
        } catch (const std::exception &failure) {
            LFLOG_WARN << "Transcript final checkpoint failed: " << failure.what();
            error = tr("Could not finish saving audio. Committed audio is available.");
        }
        return std::pair{snapshot(id), error};
    });
    try {
        auto [result, error] = co_await qCoro(job).takeResult();
        apply(std::move(result));
        if (!error.isEmpty())
            error_ = std::move(error);
    } catch (const std::exception &failure) {
        LFLOG_WARN << "Could not refresh transcript after capture: " << failure.what();
        error_ = tr("Could not read the recording index.");
    }
    if (!error_.isEmpty()) {
        paused_ = false;
        pause_time_.invalidate();
    }
    setBusy(false, paused_ ? tr("Paused") : QString{});
}

void TranscriptModel::pause()
{
    if (listening_ && !busy_)
        finishCapture(AudioBoundary::Pause);
}

void TranscriptModel::stop()
{
    if (!busy_ && (listening_ || paused_))
        finishCapture(AudioBoundary::Stop);
}

void TranscriptModel::transcribe(QString language, bool rerun)
{
    if (!ready_ || busy_ || requesting_ || archived() || selected().isEmpty() || !voice_.enabled() ||
        !voice_.modelInstalled())
        return;
    recognize(std::move(language), rerun);
}

QCoro::Task<void> TranscriptModel::recognize(QString language, bool rerun)
{
    stopPlayback();
    if (listening_ || paused_)
        co_await finishCapture(AudioBoundary::Stop);
    if (closing_ || committed_ == 0)
        co_return;
    // A playback read may already be queued when playback stops.
    setBusy(true, tr("Preparing transcription…"));
    auto barrier = QtConcurrent::run(&worker_, [] {});
    co_await qCoro(barrier).result();
    if (closing_) {
        setBusy(false);
        co_return;
    }
    const auto model = WhisperModel(voice_.selectedModel());
    auto options = voice_.transcriptionOptions(std::move(language));
    const auto key = settingsKey(model, options);
    if (!rerun && !current_.settings.isEmpty() && current_.settings != key) {
        error_ = tr("Voice model, language, or recognition hints changed. Choose Full rerun to use the new settings.");
        setBusy(false);
        co_return;
    }
    if (!rerun && current_.completed == committed_) {
        setBusy(false, tr("All retained audio has been transcribed."));
        co_return;
    }
    stop_ = std::stop_source{};
    cancellable_ = true;
    setBusy(true, options.verify_model_on_use ? tr("Verifying Whisper model…") : tr("Loading Whisper model…"));
    const auto token = stop_.get_token();
    const auto id = selected();
    const auto end = committed_;
    LongTranscription recording;
    recording.completed = rerun ? 0 : current_.completed;
    recording.total = end;
    recording.next = [this, id, end](qint64 begin) {
        const auto before = store_.boundaries(id, begin, begin);
        std::optional<qint64> pause;
        if (end - begin > 240 * second) {
            const auto candidates = store_.boundaries(id, begin + 120 * second, begin + 240 * second);
            auto best = 61 * second;
            for (const auto &point : candidates) {
                const auto distance = std::abs(point.offset - begin - 180 * second);
                if (distance < best) {
                    best = distance;
                    pause = point.offset;
                }
            }
        }
        return transcriptionRange(begin, end, pause, begin == 0 || !before.isEmpty());
    };
    recording.read = [this, id](qint64 first, qint64 last) {
        const auto pcm = store_.read(id, first, last);
        std::vector<float> result(last - first);
        for (size_t i = 0; i < result.size(); ++i)
            result[i] = qFromLittleEndian<qint16>(pcm.constData() + 2 * i) / 32768.0f;
        return result;
    };
    recording.checkpoint = [this, id, key, revision = current_.revision, rerun](qint64 completed,
        TranscriptContent content) mutable {
        store_.checkpoint(id, completed, revision, key, content, rerun);
        rerun = false;
    };
    try {
        error_ = co_await voice_.localTranscriber().transcribeLong(model, std::move(recording), std::move(options), token,
            [this, token](TranscriptionProgress update) {
                QMetaObject::invokeMethod(this, [this, token, update] {
                    if (token.stop_requested() || stop_.get_token() != token || !busy_)
                        return;
                    using Stage = TranscriptionProgress::Stage;
                    switch (update.stage) {
                    case Stage::VerifyingModel: status_ = tr("Verifying Whisper model…"); break;
                    case Stage::LoadingModel: status_ = tr("Loading Whisper model…"); break;
                    case Stage::Transcribing: status_ = tr("Transcribing locally…"); break;
                    }
                    progress_ = update.percent;
                    emit changed();
                }, Qt::QueuedConnection);
            });
    } catch (const std::exception &error) {
        LFLOG_WARN << "Offline transcription failed: " << error.what();
        error_ = tr("Offline transcription failed. Completed ranges are available for retry.");
    }
    auto job = QtConcurrent::run(&worker_, [this, id] { return snapshot(id); });
    try {
        apply(co_await qCoro(job).takeResult());
    } catch (const std::exception &) {
        error_ = tr("Could not reload the transcript checkpoint.");
    }
    LFLOG_DEBUG << "Transcript recognition finished, cancelled " << token.stop_requested();
    setBusy(false, token.stop_requested() ? tr("Cancelled. Completed ranges were kept.") : QString{});
}

void TranscriptModel::cancelWork()
{
    if (requesting_) {
        ++generation_;
        requesting_ = false;
        status_.clear();
        emit changed();
    }
    stop_.request_stop();
}

void TranscriptModel::saveEdit(QString text)
{
    if (!idle() || selected().isEmpty() || text == finalText())
        return;
    command([this, id = selected(), text = std::move(text)] {
        store_.edit(id, text);
        return id;
    });
}

void TranscriptModel::copy(QString text)
{
    QGuiApplication::clipboard()->setText(text);
}

void TranscriptModel::exportFile(QUrl destination, int format)
{
    if (!idle() || !destination.isLocalFile() || selected().isEmpty() || format < 0 || format > 2)
        return;
    stopPlayback();
    const auto path = destination.toLocalFile();
    command([this, id = selected(), path, format] {
        if (format == 0)
            store_.exportAudio(id, path, stop_.get_token());
        else
            store_.exportText(id, path, format == 2);
        return id;
    }, format == 0);
}

void TranscriptModel::archive(bool final_only)
{
    if (!idle() || selected().isEmpty())
        return;
    stopPlayback();
    command([this, id = selected(), final_only] {
        store_.archive(id, final_only);
        return id;
    });
}

void TranscriptModel::remove()
{
    if (!idle() || selected().isEmpty())
        return;
    stopPlayback();
    command([this, id = selected()] {
        store_.remove(id);
        return QString{};
    });
}

double TranscriptModel::playbackSeconds() const
{
    const auto sample = player_ ? playback_start_ + player_->processedUSecs() * second / 1000000 : playback_cursor_;
    return double(std::clamp<qint64>(sample, 0, committed_)) / second;
}

void TranscriptModel::play()
{
    if (!idle() || playing() || committed_ == 0 || archived())
        return;
    const auto device = QMediaDevices::defaultAudioOutput();
    if (device.isNull()) {
        error_ = tr("No compatible audio output is available.");
        emit changed();
        return;
    }
    const auto formats = playbackFormats(device);
    for (const auto &format : formats) {
        auto player = std::make_unique<QAudioSink>(device, format);
        player->setBufferSize(format.bytesForDuration(500000));
        auto *output = player->start();
        if (output && player->error() == QtAudio::NoError) {
            playback_device_ = output;
            player_ = std::move(player);
            break;
        }
        LFLOG_TRACE << "Transcript playback output rejected, rate=" << format.sampleRate()
                    << ", channels=" << format.channelCount() << ", layout=" << int(format.channelConfig())
                    << ", Qt audio error=" << int(player->error());
    }
    if (!player_) {
        error_ = formats.isEmpty() ? tr("No compatible audio output is available.") : tr("Could not open the audio output.");
        emit changed();
        return;
    }
    if (playback_cursor_ >= committed_)
        playback_cursor_ = 0;
    playback_start_ = playback_cursor_;
    playback_next_ = playback_cursor_;
    ++playback_generation_;
    playback_timer_.start();
    const auto format = player_->format();
    LFLOG_DEBUG << "Transcript playback started at sample " << playback_start_
                << ", rate=" << format.sampleRate() << ", channels=" << format.channelCount()
                << ", layout=" << int(format.channelConfig());
    emit changed();
}

void TranscriptModel::stopPlayback() { finishPlayback(); }

void TranscriptModel::finishPlayback(QString error)
{
    if (!player_)
        return;
    playback_cursor_ = qint64(playbackSeconds() * second);
    ++playback_generation_;
    playback_timer_.stop();
    playback_device_ = nullptr;
    player_.reset();
    playback_buffer_.clear();
    if (!error.isEmpty())
        error_ = std::move(error);
    emit changed();
}

void TranscriptModel::seek(double seconds)
{
    if (!std::isfinite(seconds))
        return;
    const auto restart = playing();
    stopPlayback();
    playback_cursor_ = qint64(std::clamp(seconds, 0.0, double(committed_) / second) * second);
    if (restart)
        play();
    emit changed();
}

QCoro::Task<void> TranscriptModel::feedPlayback()
{
    if (!player_ || !playback_device_)
        co_return;
    if (player_->error() != QtAudio::NoError) {
        LFLOG_TRACE << "Transcript playback Qt audio error " << int(player_->error());
        finishPlayback(tr("Audio playback stopped unexpectedly."));
        co_return;
    }
    if (!playback_buffer_.isEmpty() && player_->bytesFree() > 0) {
        const auto count = playback_device_->write(playback_buffer_.constData(),
            std::min<qint64>(playback_buffer_.size(), player_->bytesFree()));
        if (count < 0) {
            finishPlayback(tr("Could not play audio."));
            co_return;
        }
        playback_buffer_.remove(0, count);
    }
    if (playback_buffer_.isEmpty() && !playback_reading_ && playback_next_ < committed_) {
        const auto generation = playback_generation_;
        const auto from = playback_next_;
        const auto end = std::min(committed_, from + playback_read_samples);
        playback_reading_ = true;
        auto future = QtConcurrent::run(&worker_, [this, id = selected(), from, end, format = player_->format()] {
            return speakerPcm(store_.read(id, from, end), from, end, format);
        });
        try {
            auto pcm = co_await qCoro(future).takeResult();
            if (player_ && generation == playback_generation_) {
                playback_next_ = end;
                playback_buffer_ = std::move(pcm);
            }
        } catch (const std::exception &error) {
            LFLOG_WARN << "Transcript playback read failed: " << error.what();
            if (generation == playback_generation_)
                finishPlayback(tr("Could not read audio for playback."));
        }
        playback_reading_ = false;
    }
    if (player_ && playback_next_ == committed_ && playback_buffer_.isEmpty() && player_->state() == QtAudio::IdleState)
        finishPlayback();
    emit changed();
}

bool TranscriptModel::canCleanup() const
{
    return cleanup_settings_.selection().has_value() && !current_.raw.isEmpty() && !archived();
}

void TranscriptModel::format(bool remove_fillers)
{
    if (!idle() || current_.raw.isEmpty() || archived())
        return;
    if (auto selection = cleanup_settings_.selection())
        formatDocument(*selection, remove_fillers);
}

QCoro::Task<void> TranscriptModel::formatDocument(TranscriptCleanupSelection selection, bool remove_fillers)
{
    stopPlayback();
    stop_ = std::stop_source{};
    cancellable_ = true;
    setBusy(true, tr("Formatting with the private model…"));
    const auto token = stop_.get_token();
    const auto id = selected();
    const auto model_key = selection.model.provider.value.toString(QUuid::WithoutBraces) + u'/' +
        selection.model.model + u'/' + QString::number(int(selection.prompt));
    try {
        auto preparation = QtConcurrent::run(&worker_, [this, id, model_key, remove_fillers] {
            return store_.formatting(id, model_key + (remove_fillers ? QStringLiteral("/fillers") : QStringLiteral("/format")));
        });
        auto plan = co_await qCoro(preparation).takeResult();
        auto result = co_await cleanup_.format(selection.model, selection.prompt, std::move(plan.blocks),
            std::move(plan.completed), remove_fillers, token, current_.policy,
            [this, id, key = plan.key](qsizetype index, QString text, bool rejected) -> QCoro::Task<void> {
                auto job = QtConcurrent::run(&worker_, [this, id, key, index, text = std::move(text), rejected] {
                    store_.formatCheckpoint(id, key, index, text, rejected);
                });
                co_await qCoro(job).result();
            }, [this](int percent) { progress_ = percent; emit changed(); });
        if (!token.stop_requested() && !result.text.isEmpty()) {
            auto job = QtConcurrent::run(&worker_, [this, id, text = std::move(result.text)] {
                store_.edit(id, text);
                return snapshot(id);
            });
            apply(co_await qCoro(job).takeResult());
        }
        error_ = std::move(result.warning);
    } catch (const std::exception &error) {
        LFLOG_WARN << "Transcript formatting failed: " << error.what();
        error_ = tr("Formatting failed. The original transcript is available.");
    }
    setBusy(false, token.stop_requested() ? tr("Formatting cancelled.") : QString{});
}
} // namespace gloriosus
