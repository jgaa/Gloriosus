#pragma once

#include "transcript_capture.h"
#include "voicemodel.h"

#include <QElapsedTimer>
#include <QFuture>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <atomic>

class QAudioSink;

namespace gloriosus {

class TranscriptCleanup;
class TranscriptCleanupSettings;
struct TranscriptCleanupSelection;

/** Owns the profile's Transcript workspace, capture lease and serialized storage worker. */
class TranscriptModel final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("The application owns the Transcript workspace")
    Q_PROPERTY(QVariantList sessions READ sessions NOTIFY changed)
    Q_PROPERTY(QString selected READ selected NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(QString raw READ raw NOTIFY changed)
    Q_PROPERTY(QString finalText READ finalText NOTIFY changed)
    Q_PROPERTY(QString language READ language NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString device READ device NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(bool paused READ paused NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool requesting READ requesting NOTIFY changed)
    Q_PROPERTY(bool cancellable READ cancellable NOTIFY changed)
    Q_PROPERTY(bool archived READ archived NOTIFY changed)
    Q_PROPERTY(bool hasEdit READ hasEdit NOTIFY changed)
    Q_PROPERTY(bool canCleanup READ canCleanup NOTIFY changed)
    Q_PROPERTY(bool playing READ playing NOTIFY changed)
    Q_PROPERTY(bool memoryOnly READ memoryOnly NOTIFY changed)
    Q_PROPERTY(bool privateSession READ privateSession NOTIFY changed)
    Q_PROPERTY(bool untranscribed READ untranscribed NOTIFY changed)
    Q_PROPERTY(double retainedSeconds READ retainedSeconds NOTIFY changed)
    Q_PROPERTY(double elapsedSeconds READ elapsedSeconds NOTIFY changed)
    Q_PROPERTY(double playbackSeconds READ playbackSeconds NOTIFY changed)
    Q_PROPERTY(double bytes READ bytes NOTIFY changed)
    Q_PROPERTY(double freeBytes READ freeBytes NOTIFY changed)
    Q_PROPERTY(float level READ level NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY changed)
    Q_PROPERTY(bool previewVisible READ previewVisible NOTIFY changed)
    Q_PROPERTY(bool previewCollapsed READ previewCollapsed NOTIFY previewCollapsedChanged)
    Q_PROPERTY(QString previewText READ previewText NOTIFY changed)
    Q_PROPERTY(QString previewStatus READ previewStatus NOTIFY changed)
    Q_PROPERTY(bool previewGap READ previewGap NOTIFY changed)

public:
    TranscriptModel(VoiceModel &voice, MicrophoneLease &lease, QString database, QString directory,
        TranscriptCleanup &cleanup, TranscriptCleanupSettings &cleanup_settings);
    ~TranscriptModel() override;
    QCoro::Task<void> shutdown();

    QVariantList sessions() const { return rows_; }
    QString selected() const { return current_.id; }
    QString title() const { return current_.title; }
    QString raw() const { return recognizing_ ? QString{} : current_.raw; }
    QString finalText() const
    {
        if (recognizing_)
            return {};
        return current_.has_edit ? current_.edited : current_.raw;
    }
    QString language() const { return current_.language; }
    QString status() const { return status_; }
    QString error() const { return error_; }
    QString device() const { return device_; }
    bool ready() const { return ready_; }
    bool listening() const { return listening_; }
    bool paused() const { return paused_; }
    bool busy() const { return busy_; }
    bool requesting() const { return requesting_; }
    bool cancellable() const { return requesting_ || cancellable_; }
    bool archived() const { return current_.archived; }
    bool hasEdit() const { return current_.has_edit; }
    bool canCleanup() const;
    bool playing() const { return bool(player_); }
    bool memoryOnly() const { return current_.policy == StoragePolicy::MemoryOnly; }
    bool privateSession() const { return current_.policy != StoragePolicy::Persistent; }
    bool untranscribed() const
    {
        return committed_ > 0 && (current_.completed < committed_ ||
            !current_.settings.startsWith(QLatin1StringView(offline_recognition_key_prefix)));
    }
    double retainedSeconds() const { return double(committed_ + pending_) / transcription_sample_rate; }
    double elapsedSeconds() const { return double(elapsed_) / transcription_sample_rate; }
    double playbackSeconds() const;
    double bytes() const { return double(committed_ + pending_) * 2; }
    double freeBytes() const { return double(free_bytes_); }
    float level() const { return level_; }
    int progress() const { return progress_; }
    bool previewVisible() const { return preview_visible_; }
    bool previewCollapsed() const { return preview_collapsed_; }
    QString previewText() const { return preview_state_.text; }
    QString previewStatus() const { return preview_state_.status; }
    bool previewGap() const { return preview_state_.gap; }

    Q_INVOKABLE void create(QString name, int policy);
    Q_INVOKABLE void importAudio(QUrl source, bool append, QString name, int policy);
    Q_INVOKABLE void select(QString id);
    Q_INVOKABLE void rename(QString name);
    Q_INVOKABLE void record(bool gate, bool preview = false, QString language = {});
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void transcribe(QString language, bool rerun);
    Q_INVOKABLE void cancelWork();
    Q_INVOKABLE void saveEdit(QString text);
    Q_INVOKABLE void copy(QString text);
    Q_INVOKABLE void format(bool remove_fillers);
    Q_INVOKABLE void exportFile(QUrl destination, int format);
    Q_INVOKABLE void archive(bool final_only);
    Q_INVOKABLE void remove();
    Q_INVOKABLE void play();
    Q_INVOKABLE void stopPlayback();
    Q_INVOKABLE void seek(double seconds);

signals:
    void changed();
    void previewCollapsedChanged();
    void importCancelled();

private:
    struct Snapshot {
        QList<TranscriptSession> sessions;
        TranscriptSession current;
        qint64 free = -1;
    };

    using Command = std::function<QString()>;
    QCoro::Task<void> command(Command action, bool cancellable = false);
    QCoro::Task<void> startCapture(QAudioDevice device, bool gate, bool preview, QString language);
    QCoro::Task<void> finishCapture(AudioBoundary kind);
    QCoro::Task<void> recognize(QString language, bool rerun);
    QCoro::Task<void> importFile(QUrl source, QString id, QString title, StoragePolicy policy);
    QCoro::Task<void> formatDocument(TranscriptCleanupSelection selection, bool remove_fillers);
    QCoro::Task<void> feedPlayback();
    Snapshot snapshot(const QString &id) const;
    void apply(Snapshot snapshot);
    void failCapture(QString error);
    bool enqueue(QByteArrayView bytes);
    bool idle() const { return ready_ && !closing_ && !busy_ && !listening_ && !paused_; }
    void setBusy(bool busy, QString status = {});
    void finishPlayback(QString error = {});
    void retirePreview(bool clear);

    VoiceModel &voice_;
    MicrophoneLease &lease_;
    TranscriptCleanup &cleanup_;
    TranscriptCleanupSettings &cleanup_settings_;
    TranscriptStore store_;
    QThreadPool worker_;
    MicrophoneSource source_;
    std::unique_ptr<TranscriptCapture> capture_; // Storage worker only.
    std::atomic<int> queued_{0};
    QElapsedTimer meter_time_; // Storage worker only.
    QElapsedTimer pause_time_;
    qint64 capture_base_elapsed_ = 0; // Storage worker only.
    qint64 free_cache_ = -1; // Storage worker only.
    bool capture_failed_ = false; // Storage worker only.
    bool gate_ = true;
    bool ready_ = false;
    bool listening_ = false;
    bool paused_ = false;
    bool requesting_ = false;
    bool cancellable_ = false;
    bool busy_ = false;
    bool recognizing_ = false;
    bool closing_ = false;
    std::stop_source stop_;
    quint64 generation_ = 0;
    QVariantList rows_;
    TranscriptSession current_;
    QString status_;
    QString error_;
    QString device_;
    QByteArray active_device_id_;
    qint64 committed_ = 0;
    qint64 pending_ = 0;
    qint64 elapsed_ = 0;
    qint64 free_bytes_ = -1;
    float level_ = 0;
    int progress_ = -1;
    std::shared_ptr<TranscriptPreview> preview_;
    QFuture<void> preview_retired_;
    QTimer preview_timer_;
    TranscriptPreviewState preview_state_;
    QString preview_key_;
    bool preview_visible_ = false;
    bool preview_collapsed_ = false;

    std::unique_ptr<QAudioSink> player_;
    QPointer<QIODevice> playback_device_;
    QTimer playback_timer_;
    QByteArray playback_buffer_;
    qint64 playback_start_ = 0;
    qint64 playback_next_ = 0;
    qint64 playback_cursor_ = 0;
    quint64 playback_generation_ = 0;
    bool playback_reading_ = false;
};

} // namespace gloriosus
