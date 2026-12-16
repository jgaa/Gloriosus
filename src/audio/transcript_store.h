#pragma once

#include <gloriosus/audio.h>
#include <gloriosus/gloriosus.h>

#include <QByteArray>
#include <QString>

#include <memory>
#include <optional>

namespace gloriosus {

enum class AudioBoundary { Silence, Pause, Stop, Source };
inline constexpr qint64 transcript_segment_samples = 5 * 60 * qint64(transcription_sample_rate);
inline constexpr qint64 transcript_memory_budget = 256 * 1024 * 1024;

struct TranscriptSession {
    QString id;
    QString title;
    StoragePolicy policy = StoragePolicy::MemoryOnly;
    qint64 samples = 0;
    qint64 elapsed = 0;
    qint64 completed = 0;
    qint64 revision = 0;
    QString settings;
    QString raw;
    QString edited;
    QString language;
    bool has_edit = false;
    bool archived = false;
};

inline constexpr auto offline_recognition_key_prefix = "whisper-offline/1/";

struct TranscriptFormatting {
    QStringList blocks;
    QString key;
    QList<std::pair<QString, bool>> completed;
};

struct TranscriptBoundary {
    qint64 offset;
    qint64 removed;
    AudioBoundary kind;
};

/** Profile-owned 16 kHz PCM and completed transcripts. Calls are serialized off the UI thread. */
class TranscriptStore {
public:
    TranscriptStore(QString database, QString directory);
    ~TranscriptStore();

    void open();
    QList<TranscriptSession> sessions() const;
    TranscriptSession session(const QString &id, bool document = true) const;
    QString create(QString title, StoragePolicy policy);
    /// Begin an isolated import. An empty id creates a session under the chosen policy.
    QString beginImport(const QString &id, QString title, StoragePolicy policy, const QString &source);
    void commitImport();
    void rollbackImport();
    void rename(const QString &id, QString title);
    void append(const QString &id, QByteArrayView pcm);
    void boundary(const QString &id, qint64 removed, AudioBoundary kind);
    QList<TranscriptBoundary> boundaries(const QString &id, qint64 from, qint64 to) const;
    QByteArray read(const QString &id, qint64 begin, qint64 end) const;
    qint64 freeBytes(const QString &id) const;
    qint64 memoryUsed() const;
    bool saveRecognition(const QString &id, qint64 samples, qint64 revision, const QString &settings,
        TranscriptContent text, std::stop_token stop = {});
    TranscriptFormatting formatting(const QString &id, QString options) const;
    void formatCheckpoint(const QString &id, const QString &key, qsizetype index, QString text, bool rejected);
    void edit(const QString &id, QString text);
    void archive(const QString &id, bool final_only);
    void remove(const QString &id);
    void exportAudio(const QString &id, const QString &path, std::stop_token stop) const;
    void exportText(const QString &id, const QString &path, bool markdown) const;
    void close();

private:
    QString createSession(QString title, StoragePolicy policy, bool importing);
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace gloriosus
