#include "local_transcriber.h"
#include "media/transcript_cleanup.h"
#include "storage/database.h"
#include "transcript_capture.h"
#include "transcript_store.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtEndian>
#include <QCoroTask>

#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace gloriosus;
using namespace std::chrono_literals;

namespace {
constexpr qint64 second = transcription_sample_rate;

void check(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error(description);
}

QByteArray tone(qint64 count, qint16 value)
{
    QByteArray result(count * 2, Qt::Uninitialized);
    for (qint64 i = 0; i < count; ++i)
        qToLittleEndian(value, result.data() + 2 * i);
    return result;
}

void sparseSegment(const QString &path, qint64 bytes)
{
    QFile file(path);
    check(file.open(QIODevice::ReadWrite) && file.resize(bytes), "make sparse test PCM segment");
}

void ranges()
{
    const auto total = 430 * second;
    const auto first = transcriptionRange(0, total, std::nullopt, true);
    const auto next = transcriptionRange(first.end, total, 380 * second, false);
    check(first.end == 180 * second && first.input_end == 182 * second, "forced cut has right overlap");
    check(next.input_begin == 178 * second && next.end == 380 * second && next.input_end == next.end,
        "forced cut has left overlap and next cut uses a pause");
    TimeRange leading{179800ms, 180000ms};
    TimeRange duplicated_leading{1800ms, 2000ms};
    TimeRange duplicated_trailing{179900ms, 180100ms};
    TimeRange trailing{1900ms, 2100ms};
    check(ownsTranscriptSegment(first, total, leading) && !ownsTranscriptSegment(next, total, duplicated_leading),
        "recognition immediately before cut is assigned once");
    check(!ownsTranscriptSegment(first, total, duplicated_trailing) && ownsTranscriptSegment(next, total, trailing),
        "recognition at the cut midpoint is assigned once");
    check(trailing.start == 179900ms && trailing.end == 180100ms, "recognition timestamps are global");
}

void formatting()
{
    check(validTranscriptFormatting(u"we have 3.14 parts", u"We have 3.14 parts.", false), "punctuation and case");
    check(!validTranscriptFormatting(u"we have 3.14 parts", u"We have 3,14 parts.", false), "number punctuation");
    check(!validTranscriptFormatting(u"we do not have parts", u"We do have parts.", true), "retain negation");
    check(!validTranscriptFormatting(u"we have I2C on board", u"We have I2C.", true), "reject truncation");
    check(!validTranscriptFormatting(u"we have parts", u"We have several parts.", true), "reject invention");
    check(validTranscriptFormatting(u"um we we have parts", u"We have parts.", true), "obvious filler and repeat");
    check(!validTranscriptFormatting(u"no no leaks", u"No leaks.", true), "repeated negations are retained");
}

void storeAndCapture(const QString &database, const QString &directory, const QString &export_path)
{
    TranscriptStore store(database, directory);
    store.open();
    const auto saved = store.create(QStringLiteral("Saved transcript"), StoragePolicy::Persistent);
    const auto temporary = store.create(QStringLiteral("Temporary transcript"), StoragePolicy::Temporary);
    const auto memory = store.create(QStringLiteral("RAM transcript"), StoragePolicy::MemoryOnly);
    QAudioFormat input;
    input.setSampleRate(transcription_sample_rate);
    input.setChannelCount(1);
    input.setSampleFormat(QAudioFormat::Int16);
    {
        TranscriptCapture capture(store, memory, input, true, {});
        capture.append(tone(10 * second, 0));
        capture.append(tone(second / 10, 490));
        capture.append(tone(2 * second, 0));
        capture.finish(AudioBoundary::Pause);
    }
    const auto first = store.session(memory);
    check(first.samples > second / 10 && first.samples < second, "quiet short utterance survived and silence was gated");
    check(first.elapsed == 12 * second + second / 10, "silence duration retained in elapsed time");
    check(!QDir(directory).exists(QStringLiteral("saved/") + memory) &&
        !QDir(directory).exists(QStringLiteral("temporary/") + memory), "private audio has no owned files");
    {
        TranscriptCapture capture(store, memory, input, false, {});
        capture.append(tone(second, 340));
        capture.finish(AudioBoundary::Stop);
    }
    check(store.session(memory).samples == first.samples + second, "resume has fresh pre-roll and appends");
    check(store.boundaries(memory, first.samples, first.samples).last().kind == AudioBoundary::Pause,
        "pause boundary indexed at the retained offset");
    store.exportAudio(memory, export_path, {});
    QFile exported(export_path);
    check(exported.open(QIODevice::ReadOnly) && exported.read(4) == "RIFF", "explicit private WAV export");
    exported.close();

    store.append(temporary, tone(1600, 330));
    store.append(saved, tone(transcript_segment_samples - 1, 200));
    store.append(saved, tone(3, -300));
    check(store.read(saved, transcript_segment_samples - 2, transcript_segment_samples + 2) ==
        tone(1, 200) + tone(3, -300), "seeking across the segment join");
    const auto recorded = store.session(saved);
    TranscriptContent reply;
    reply.language = QStringLiteral("en");
    reply.segments.push_back({{0ms, 250ms}, QStringLiteral("original text")});
    store.checkpoint(saved, recorded.samples, recorded.revision, QStringLiteral("config"), reply, false);
    store.edit(saved, QStringLiteral("Edited text."));
    store.formatCheckpoint(saved, QStringLiteral("key"), 0, QStringLiteral("Original text."), false);

    const auto active_segment = QDir(directory).filePath(QStringLiteral("saved/") + saved + QStringLiteral("/1.pcm"));
    {
        QFile tail(active_segment);
        check(tail.open(QIODevice::Append) && tail.write("abc", 3) == 3, "simulate crash after two complete bytes and one torn byte");
    }
    const auto temporary_path = QStringLiteral("temporary/") + temporary;
    store.close();
    check(!QDir(directory).exists(temporary_path), "temporary files are deleted on close");
    check(QDir(directory).mkpath(temporary_path), "simulate stale temporary assets at startup");
    store.open();
    const auto recovered = store.session(saved);
    check(recovered.samples == recorded.samples + 1 && QFileInfo(active_segment).size() == 6,
        "recover the complete unindexed sample and truncate the odd byte");
    check(recovered.completed == recorded.samples && recovered.raw == QStringLiteral("original text") &&
        recovered.edited == QStringLiteral("Edited text."), "checkpoint and edits survive restart");
    check(store.sessions().size() == 1 && !QDir(directory).exists(temporary_path),
        "private sessions do not restore and startup removes stale temporary disk assets");
    auto cancelled = std::stop_source{};
    cancelled.request_stop();
    const auto cancelled_path = export_path + QStringLiteral(".cancelled");
    store.exportAudio(saved, cancelled_path, cancelled.get_token());
    check(!QFile::exists(cancelled_path), "cancelled export does not leave a user-visible output");
    store.archive(saved, false);
    check(store.session(saved).archived && store.session(saved).samples == 0 &&
        store.session(saved).raw == QStringLiteral("original text") && store.session(saved).has_edit,
        "archive keeps original and edited text");
    store.remove(saved);
    check(store.sessions().empty() && QFile::exists(export_path), "deletion leaves explicit exports alone");
}

void longRecording(const QString &database, const QString &directory)
{
    TranscriptStore store(database, directory);
    store.open();
    const auto id = store.create(QStringLiteral("24 hour simulation"), StoragePolicy::Persistent);
    const auto path = QDir(directory).filePath(QStringLiteral("saved/") + id);
    store.close();
    constexpr qint64 total = 24 * 60 * 60 * second;
    // Sparse files exercise recovery, index and seek arithmetic without committing gigabytes
    // of physical test storage. Every application read remains bounded to the requested range.
    for (qint64 index = 0; index < total / transcript_segment_samples; ++index)
        sparseSegment(QDir(path).filePath(QString::number(index) + QStringLiteral(".pcm")), transcript_segment_samples * 2);
    store.open();
    check(store.session(id).samples == total && store.memoryUsed() == 0, "24 hour recovery uses 64-bit PCM byte offsets");
    const auto crossing = (total / transcript_segment_samples - 1) * transcript_segment_samples;
    check(store.read(id, crossing - 16, crossing + 16) == QByteArray(64, '\0'), "bounded read across a high byte offset");
    const auto bad_path = QDir(path).filePath(QString::number(total / transcript_segment_samples) + QStringLiteral(".pcm"));
    check(QDir().mkpath(bad_path), "simulate a failed next segment");
    try {
        store.append(id, tone(100, 440));
        throw std::logic_error("writer accepted unusable segment");
    } catch (const std::runtime_error &) {
        check(store.session(id).samples == total, "writer failure preserves the committed length");
    }
    store.remove(id);
}

void audioImport(const QString &database, const QString &directory, const QString &original)
{
    const QByteArray source_bytes("independent source data");
    {
        QFile source(original);
        check(source.open(QIODevice::NewOnly | QIODevice::WriteOnly) && source.write(source_bytes) == source_bytes.size(),
            "create independent import source");
    }

    TranscriptStore store(database, directory);
    store.open();
    const auto saved = store.create(QStringLiteral("Existing recording"), StoragePolicy::Persistent);
    const auto end = transcript_segment_samples - 1;
    store.append(saved, tone(end, 180));
    store.boundary(saved, second, AudioBoundary::Pause);
    const auto previous = store.session(saved);
    store.beginImport(saved, {}, StoragePolicy::Persistent, original);
    store.append(saved, tone(4, -100));
    store.rollbackImport();
    check(store.session(saved).samples == previous.samples && store.session(saved).elapsed == previous.elapsed &&
        store.session(saved).revision == previous.revision && store.read(saved, end - 1, end) == tone(1, 180),
        "cancelled append rolls back PCM and index across a segment boundary");
    check(store.boundaries(saved, end, end).size() == 1, "rollback preserves pre-existing boundaries");

    store.beginImport(saved, {}, StoragePolicy::Persistent, original);
    store.append(saved, tone(4, -100));
    store.close();
    store.open();
    check(store.session(saved).samples == end && store.read(saved, end - 1, end) == tone(1, 180),
        "startup rolls back interrupted imports before recovering recorded samples");

    const auto interrupted = store.beginImport({}, QStringLiteral("Interrupted"), StoragePolicy::Persistent, original);
    store.append(interrupted, tone(3, -120));
    store.close();
    store.open();
    check(store.sessions().size() == 1, "startup removes interrupted new imports");

    store.beginImport(saved, {}, StoragePolicy::Persistent, original);
    store.append(saved, tone(4, -100));
    store.commitImport();
    store.close();
    store.open();
    check(store.read(saved, end - 1, end + 4) == tone(1, 180) + tone(4, -100),
        "completed import survives restart and retains the earlier audio");
    const auto boundaries = store.boundaries(saved, end, end);
    check(boundaries.size() == 2 && boundaries.last().kind == AudioBoundary::Source,
        "successful append records a source boundary");
    try {
        store.exportAudio(saved, original, {});
        throw std::logic_error("export accepted an existing source filename");
    } catch (const std::invalid_argument &) {
    }
    store.archive(saved, false);
    store.remove(saved);
    {
        QFile source(original);
        check(source.open(QIODevice::ReadOnly) && source.readAll() == source_bytes,
            "export, archive and delete preserve the original file");
    }

    const auto memory = store.beginImport({}, QStringLiteral("Private"), StoragePolicy::MemoryOnly, original);
    QAudioFormat input;
    input.setSampleRate(48000);
    input.setChannelCount(2);
    input.setSampleFormat(QAudioFormat::Int16);
    TranscriptCapture normalizer(store, memory, input, false, {});
    normalizer.append(tone(48000 * 2, 300));
    normalizer.append(tone(48000 * 2, 0));
    normalizer.finish(std::nullopt);
    store.commitImport();
    check(store.session(memory).samples == 2 * second &&
        store.read(memory, 0, 2 * second) == tone(second, 300) + tone(second, 0),
        "private normalization downmixes and resamples without removing source pauses");
    check(!QDir(directory).exists(QStringLiteral("saved/") + memory) &&
        !QDir(directory).exists(QStringLiteral("temporary/") + memory),
        "private import creates no owned PCM files");
    check(QFile::rename(original, original + QStringLiteral(".moved")) &&
        store.read(memory, 0, second) == tone(second, 300), "import playback remains independent of the source file");
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QTemporaryDir directory;
    if (!directory.isValid())
        return 1;
    const auto database = directory.filePath(QStringLiteral("gloriosus.sqlite3"));
    const auto recordings = directory.filePath(QStringLiteral("transcripts"));
    try {
        check(QCoro::waitFor(storage::initialize_database(database)), "initialize the profile database");
        ranges();
        formatting();
        storeAndCapture(database, recordings, directory.filePath(QStringLiteral("explicit.wav")));
        audioImport(database, recordings, directory.filePath(QStringLiteral("phone-recording.audio")));
        longRecording(database, recordings);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
