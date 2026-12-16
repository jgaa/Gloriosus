#include "transcript_store.h"

#include <gloriosus/logging.h>

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QTemporaryFile>
#include <QUuid>

#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <utility>
#include <stdexcept>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#include <io.h>
#endif

namespace gloriosus {
namespace {
constexpr qint64 sample_bytes = 2;
constexpr qint64 max_read_samples = (240 + 4) * qint64(transcription_sample_rate);

[[noreturn]] void storageFailure(const char *stage, int code)
{
    LFLOG_TRACE << "Transcript storage failed at " << stage << ", native code " << code;
    throw std::runtime_error(stage);
}

class Sql {
public:
    Sql(sqlite3 *db, const char *sql) : db_(db), stage_(sql)
    {
        const auto code = sqlite3_prepare_v2(db_, sql, -1, &stmt_, nullptr);
        if (code != SQLITE_OK)
            storageFailure(stage_, code);
    }

    ~Sql() { sqlite3_finalize(stmt_); }

    Sql &arg(const QString &text)
    {
        const auto utf8 = text.toUtf8();
        check(sqlite3_bind_text64(stmt_, ++index_, utf8.constData(), utf8.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
        return *this;
    }
    Sql &arg(qint64 number) { check(sqlite3_bind_int64(stmt_, ++index_, number)); return *this; }
    bool row()
    {
        const auto code = sqlite3_step(stmt_);
        if (code == SQLITE_ROW)
            return true;
        if (code != SQLITE_DONE)
            storageFailure(stage_, sqlite3_extended_errcode(db_));
        return false;
    }

    qint64 number(int column) const { return sqlite3_column_int64(stmt_, column); }
    QString text(int column) const
    {
        return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt_, column)),
            sqlite3_column_bytes(stmt_, column));
    }

private:
    void check(int code) const { if (code != SQLITE_OK) storageFailure(stage_, code); }

    sqlite3 *db_;
    const char *stage_;
    sqlite3_stmt *stmt_ = nullptr;
    int index_ = 0;
};

void syncFile(QFile &file)
{
    if (!file.flush())
        storageFailure("flush PCM file", int(file.error()));
#ifdef Q_OS_UNIX
    if (::fsync(file.handle()) != 0)
        storageFailure("sync PCM file", errno);
#elif defined(Q_OS_WIN)
    if (::_commit(file.handle()) != 0)
        storageFailure("sync PCM file", errno);
#endif
}

void syncDirectory(const QString &path)
{
#ifdef Q_OS_UNIX
    const auto native = QFile::encodeName(path);
    const auto fd = ::open(native.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        storageFailure("open PCM directory for sync", errno);
    const auto close = qScopeGuard([fd] { ::close(fd); });
    if (::fsync(fd) != 0)
        storageFailure("sync PCM directory", errno);
#else
    Q_UNUSED(path);
#endif
}

QString rawText(const QJsonArray &segments)
{
    QString text;
    for (const auto &item : segments)
        text += item.toObject().value("text").toString();
    return text.trimmed();
}

QString displayText(const TranscriptSession &session)
{
    return session.has_edit ? session.edited : session.raw;
}
} // namespace

struct TranscriptStore::State {
    struct Import {
        QString id;
        qint64 samples = 0;
        qint64 elapsed = 0;
        qint64 revision = 0;
        bool created = false;
    };
    struct Entry {
        TranscriptSession data;
        QList<QByteArray> blocks;
        QList<TranscriptBoundary> boundaries;
        TranscriptContent recognition;
        QString formatting_key;
        QList<std::pair<QString, bool>> formatting;

    };

    State(QString database, QString directory)
        : database(std::move(database)), root(std::move(directory))
    {}

    QString path(const Entry &session) const
    {
        return root.filePath((session.data.policy == StoragePolicy::Temporary ? QStringLiteral("temporary/") :
            QStringLiteral("saved/")) + session.data.id);
    }
    QString segmentPath(const Entry &session, qint64 index) const
    {
        return QDir(path(session)).filePath(QString::number(index) + QStringLiteral(".pcm"));
    }
    Entry &get(const QString &id)
    {
        auto result = entries.find(id);
        if (result == entries.end())
            throw std::runtime_error("Transcript session is unavailable.");
        return *result;
    }

    void updatePcm(Entry &entry, qint64 index, qint64 count)
    {
        if (entry.data.policy != StoragePolicy::Persistent)
            return;
        Sql(db, "INSERT INTO transcript_pcm VALUES(?,?,?) ON CONFLICT(session,segment) DO UPDATE SET samples=excluded.samples")
            .arg(entry.data.id).arg(index).arg(count).row();
    }

    bool transaction(const std::function<void()> &write, std::stop_token stop = {})
    {
        Sql(db, "BEGIN IMMEDIATE").row();
        try {
            write();
            if (stop.stop_requested()) {
                Sql(db, "ROLLBACK").row();
                return false;
            }
            Sql(db, "COMMIT").row();
            return true;
        } catch (...) {
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }

    void journalImport(const Import &import)
    {
        Sql(db, "INSERT INTO transcript_import VALUES(?,?,?,?,?)").arg(import.id).arg(import.samples)
            .arg(import.elapsed).arg(import.revision).arg(import.created).row();
    }

    void trimImport(const Import &import)
    {
        auto &entry = get(import.id);
        const auto segment = import.samples / transcript_segment_samples;
        const auto tail = import.samples % transcript_segment_samples;
        if (entry.data.policy == StoragePolicy::MemoryOnly) {
            entry.blocks.resize(segment + (tail != 0));
            if (tail)
                entry.blocks.last().truncate(tail * sample_bytes);
            return;
        }
        // Also remove any unindexed segment left by an interrupted write.
        const QDir directory(path(entry));
        QDirIterator files(directory.absolutePath(), {QStringLiteral("*.pcm")}, QDir::Files | QDir::NoSymLinks);
        while (files.hasNext()) {
            QFile file(files.next());
            bool numeric = false;
            const auto index = files.fileInfo().completeBaseName().toLongLong(&numeric);
            if (!numeric || index < segment)
                continue;
            if (index == segment && tail) {
                if (!file.open(QIODevice::ReadWrite) || file.size() < tail * sample_bytes ||
                    !file.resize(tail * sample_bytes))
                    storageFailure("trim incomplete import at original segment offset", int(file.error()));
                syncFile(file);
            } else if (!file.remove()) {
                storageFailure("remove incomplete import PCM segment", int(file.error()));
            }
        }
        syncDirectory(directory.absolutePath());
    }

    void validateExport(const QString &destination) const
    {
        const QFileInfo target(destination);
        const auto canonical = target.dir().canonicalPath();
        const auto root_path = root.canonicalPath();
        const QFileInfo database_file(database);
        if (target.absoluteFilePath() == database_file.absoluteFilePath() ||
            destination.isEmpty() || canonical.isEmpty() || target.isSymLink() || root_path.isEmpty() ||
            canonical == root_path || canonical.startsWith(root_path + u'/'))
            throw std::invalid_argument("Choose an export destination outside the transcript storage directory.");
        if (target.exists())
            throw std::invalid_argument("Choose a new filename for the exported copy.");
    }

    QString database;
    QDir root;
    std::unique_ptr<QLockFile> lock;
    sqlite3 *db = nullptr;
    QHash<QString, Entry> entries;
    std::optional<Import> importing;
};

TranscriptStore::TranscriptStore(QString database, QString directory)
    : state_(std::make_unique<State>(std::move(database), std::move(directory)))
{}

TranscriptStore::~TranscriptStore() { close(); }

void TranscriptStore::open()
{
    auto &s = *state_;
    if (!s.root.mkpath(QStringLiteral(".")))
        storageFailure("create profile transcript directory", 0);
#ifdef Q_OS_UNIX
    if (!QFile::setPermissions(s.root.absolutePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner))
        storageFailure("restrict permissions on profile transcript directory", 0);
#endif
    auto lock = std::make_unique<QLockFile>(s.root.filePath(QStringLiteral(".lock")));
    if (!lock->tryLock())
        storageFailure("lock profile transcript directory", int(lock->error()));
    s.lock = std::move(lock);
    if (!QDir(s.root.filePath(QStringLiteral("temporary"))).removeRecursively())
        storageFailure("remove expired temporary recordings", 0);
    const auto code = sqlite3_open_v2(s.database.toUtf8().constData(), &s.db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (code != SQLITE_OK)
        storageFailure("open profile transcript index", code);
    sqlite3_busy_timeout(s.db, 3000);
    Sql(s.db, "PRAGMA foreign_keys=ON").row();
    Sql(s.db, "PRAGMA synchronous=FULL").row();
    Sql list(s.db, "SELECT id,title,samples,elapsed,revision,completed,settings,language,edited IS NOT NULL,archived FROM transcript_session");
    while (list.row()) {
        State::Entry entry;
        auto &data = entry.data;
        data.id = list.text(0);
        if (QUuid::fromString(data.id).toString(QUuid::WithoutBraces) != data.id)
            storageFailure("validate profile transcript identifier", SQLITE_CORRUPT);
        data.title = list.text(1);
        data.policy = StoragePolicy::Persistent;
        data.samples = list.number(2);
        data.elapsed = list.number(3);
        data.revision = list.number(4);
        data.completed = list.number(5);
        data.settings = list.text(6);
        data.language = list.text(7);
        data.has_edit = list.number(8) != 0;
        data.archived = list.number(9) != 0;
        s.entries.insert(data.id, entry);
    }
    // Discard incomplete imports before ordinary microphone recovery can pick up their PCM.
    for (;;) {
        {
            Sql interrupted(s.db, "SELECT session,samples,elapsed,revision,created FROM transcript_import LIMIT 1");
            if (!interrupted.row())
                break;
            s.importing = State::Import{interrupted.text(0), interrupted.number(1), interrupted.number(2),
                interrupted.number(3), interrupted.number(4) != 0};
        }
        LFLOG_DEBUG << "Rolling back interrupted saved audio import at sample " << s.importing->samples;
        rollbackImport();
    }
    for (auto &entry : s.entries) {
        auto &data = entry.data;
        if (data.archived) {
            if (!QDir(s.path(entry)).removeRecursively())
                LFLOG_WARN << "Could not finish removing archived PCM on startup";
            continue;
        }
        // The writer opens only the next contiguous segment. Recover full samples after
        // a crash between flushing the file and committing the corresponding offset.
        auto index = data.samples / transcript_segment_samples;
        qint64 recovered = index * transcript_segment_samples;
        while (QFileInfo::exists(s.segmentPath(entry, index))) {
            QFile file(s.segmentPath(entry, index));
            if (!file.open(QIODevice::ReadWrite))
                storageFailure("open PCM segment for recovery", int(file.error()));
            const auto samples = std::min(file.size() / sample_bytes, transcript_segment_samples);
            if (file.size() != samples * sample_bytes && !file.resize(samples * sample_bytes))
                storageFailure("truncate incomplete PCM sample", int(file.error()));
            syncFile(file);
            recovered += samples;
            if (recovered > data.samples)
                s.updatePcm(entry, index, samples);
            ++index;
            if (samples < transcript_segment_samples)
                break;
        }
        if (recovered > data.samples) {
            const auto extra = recovered - data.samples;
            Sql(s.db, "UPDATE transcript_session SET samples=?, elapsed=elapsed+?, revision=revision+1 WHERE id=?")
                .arg(recovered).arg(extra).arg(data.id).row();
            data.samples = recovered;
            data.elapsed += extra;
            ++data.revision;
            LFLOG_DEBUG << "Recovered " << extra << " complete PCM samples";
        }
    }
    const QDir saved(s.root.filePath(QStringLiteral("saved")));
    for (const auto &name : saved.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (!s.entries.contains(name) && QUuid::fromString(name).toString(QUuid::WithoutBraces) == name &&
            !QDir(saved.filePath(name)).removeRecursively())
            LFLOG_WARN << "Could not finish removing deleted PCM on startup";
    }
    LFLOG_DEBUG << "Transcript profile opened with " << s.entries.size() << " saved sessions";
}

QList<TranscriptSession> TranscriptStore::sessions() const
{
    QList<TranscriptSession> result;
    for (const auto &entry : std::as_const(state_->entries)) {
        auto data = entry.data;
        data.edited.clear();
        data.raw.clear();
        result.append(std::move(data));
    }
    std::ranges::sort(result, {}, &TranscriptSession::title);
    return result;
}

TranscriptSession TranscriptStore::session(const QString &id, bool document) const
{
    const auto &entry = state_->get(id);
    auto data = entry.data;
    if (data.policy != StoragePolicy::Persistent || !document)
        return data;
    if (data.has_edit) {
        Sql query(state_->db, "SELECT edited FROM transcript_session WHERE id=?");
        if (query.arg(id).row())
            data.edited = query.text(0);
    }
    Sql query(state_->db, "SELECT segments FROM transcript_range WHERE session=? ORDER BY end_sample");
    query.arg(id);
    while (query.row()) {
        const auto text = rawText(QJsonDocument::fromJson(query.text(0).toUtf8()).array());
        if (!text.isEmpty()) {
            if (!data.raw.isEmpty())
                data.raw += u'\n';
            data.raw += text;
        }
    }
    return data;
}

QString TranscriptStore::create(QString title, StoragePolicy policy)
{
    return createSession(std::move(title), policy, false);
}

QString TranscriptStore::createSession(QString title, StoragePolicy policy, bool importing)
{
    auto &s = *state_;
    State::Entry entry;
    auto &data = entry.data;
    data.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    data.title = std::move(title);
    data.policy = policy;
    if (policy != StoragePolicy::MemoryOnly && !s.root.mkpath(s.path(entry)))
        storageFailure("create recording directory", 0);
    if (policy == StoragePolicy::Persistent) {
        syncDirectory(QFileInfo(s.path(entry)).absolutePath());
        syncDirectory(s.root.absolutePath());
        s.transaction([&] {
            Sql(s.db, "INSERT INTO transcript_session(id,title) VALUES(?,?)").arg(data.id).arg(data.title).row();
            if (importing)
                s.journalImport({data.id, 0, 0, 0, true});
        });
    }
    const auto id = data.id;
    s.entries.insert(id, std::move(entry));
    LFLOG_DEBUG << "Created transcript with storage policy " << int(policy);
    return id;
}

QString TranscriptStore::beginImport(const QString &id, QString title, StoragePolicy policy, const QString &source)
{
    auto &s = *state_;
    if (s.importing)
        throw std::runtime_error("An earlier audio import still needs to be rolled back.");
    const QFileInfo original(source);
    const auto canonical = original.canonicalFilePath();
    const auto root = s.root.canonicalPath();
    if (!original.isFile() || canonical.isEmpty() || canonical.startsWith(root + u'/'))
        throw std::invalid_argument("Choose a readable local audio file outside the Transcript storage directory.");
    if (id.isEmpty()) {
        s.importing = State::Import{createSession(std::move(title), policy, true), 0, 0, 0, true};
    } else {
        const auto &data = s.get(id).data;
        if (data.archived)
            throw std::runtime_error("Cannot append to an archived transcript.");
        State::Import import{id, data.samples, data.elapsed, data.revision, false};
        if (data.policy == StoragePolicy::Persistent)
            s.journalImport(import);
        s.importing = std::move(import);
    }
    LFLOG_DEBUG << "Started audio import at sample " << s.importing->samples
                << ", storage policy " << int(s.get(s.importing->id).data.policy);
    return s.importing->id;
}

void TranscriptStore::commitImport()
{
    auto &s = *state_;
    const auto &import = s.importing.value();
    auto &entry = s.get(import.id);
    if (entry.data.samples == import.samples)
        throw std::runtime_error("The source contains no usable audio.");
    if (entry.data.policy == StoragePolicy::Persistent) {
        s.transaction([&] {
            Sql(s.db, "INSERT OR IGNORE INTO transcript_boundary VALUES(?,?,?,0)")
                .arg(import.id).arg(import.samples).arg(int(AudioBoundary::Source)).row();
            Sql(s.db, "DELETE FROM transcript_import WHERE session=?").arg(import.id).row();
        });
    } else {
        const auto at = std::ranges::lower_bound(entry.boundaries, import.samples, {}, &TranscriptBoundary::offset);
        entry.boundaries.insert(at, TranscriptBoundary{import.samples, 0, AudioBoundary::Source});
    }
    LFLOG_DEBUG << "Committed imported audio, samples " << entry.data.samples - import.samples
                << ", source boundary " << import.samples;
    s.importing.reset();
}

void TranscriptStore::rollbackImport()
{
    auto &s = *state_;
    if (!s.importing)
        return;
    const auto &import = *s.importing;
    auto &entry = s.get(import.id);
    if (import.samples > entry.data.samples || import.elapsed > entry.data.elapsed ||
        import.revision > entry.data.revision)
        storageFailure("validate audio import rollback offsets against the committed index", SQLITE_CORRUPT);
    if (import.created) {
        // The index remains recoverable until removal of staged media succeeds.
        if (entry.data.policy != StoragePolicy::MemoryOnly && !QDir(s.path(entry)).removeRecursively())
            storageFailure("remove incomplete audio import directory", 0);
        remove(import.id);
    } else {
        s.trimImport(import);
        if (entry.data.policy == StoragePolicy::Persistent) {
            const auto segment = import.samples / transcript_segment_samples;
            const auto tail = import.samples % transcript_segment_samples;
            s.transaction([&] {
                Sql(s.db, "DELETE FROM transcript_pcm WHERE session=? AND segment>=?")
                    .arg(import.id).arg(segment + (tail != 0)).row();
                if (tail)
                    s.updatePcm(entry, segment, tail);
                Sql(s.db, "UPDATE transcript_session SET samples=?,elapsed=?,revision=? WHERE id=?")
                    .arg(import.samples).arg(import.elapsed).arg(import.revision).arg(import.id).row();
                Sql(s.db, "DELETE FROM transcript_import WHERE session=?").arg(import.id).row();
            });
        }
        entry.data.samples = import.samples;
        entry.data.elapsed = import.elapsed;
        entry.data.revision = import.revision;
    }
    LFLOG_DEBUG << "Rolled back audio import, earlier sample count " << import.samples;
    s.importing.reset();
}

void TranscriptStore::rename(const QString &id, QString title)
{
    auto &data = state_->get(id).data;
    if (data.policy == StoragePolicy::Persistent)
        Sql(state_->db, "UPDATE transcript_session SET title=? WHERE id=?").arg(title).arg(id).row();
    data.title = std::move(title);
}

void TranscriptStore::append(const QString &id, QByteArrayView pcm)
{
    auto &s = *state_;
    auto &entry = s.get(id);
    auto &data = entry.data;
    if (data.archived || pcm.size() % sample_bytes != 0)
        storageFailure("validate PCM append", 0);
    if (data.policy == StoragePolicy::MemoryOnly && pcm.size() > freeBytes(id))
        storageFailure("private audio memory budget exhausted", 0);
    while (!pcm.empty()) {
        const auto index = data.samples / transcript_segment_samples;
        const auto offset = data.samples % transcript_segment_samples;
        const auto count = std::min<qint64>(pcm.size() / sample_bytes, transcript_segment_samples - offset);
        const auto bytes = count * sample_bytes;
        if (data.policy == StoragePolicy::MemoryOnly) {
            if (index == entry.blocks.size())
                entry.blocks.emplaceBack();
            entry.blocks[index].append(pcm.first(bytes));
        } else {
            QFile file(s.segmentPath(entry, index));
            const auto file_offset = offset * sample_bytes;
            const auto new_segment = !file.exists();
            if (!file.open(QIODevice::ReadWrite) || file.size() < file_offset ||
                (file.size() > file_offset && !file.resize(file_offset)) || !file.seek(file_offset))
                storageFailure("open PCM segment for append", int(file.error()));
            try {
                if (file.write(pcm.data(), bytes) != bytes)
                    storageFailure("write PCM segment", int(file.error()));
                syncFile(file);
                if (data.policy == StoragePolicy::Persistent) {
                    if (new_segment)
                        syncDirectory(s.path(entry));
                    s.transaction([&] {
                        s.updatePcm(entry, index, offset + count);
                        Sql(s.db, "UPDATE transcript_session SET samples=samples+?, elapsed=elapsed+?, revision=revision+1 WHERE id=?")
                            .arg(count).arg(count).arg(id).row();
                    });
                }
            } catch (...) {
                try {
                    if (!file.resize(file_offset))
                        storageFailure("trim failed PCM append", int(file.error()));
                    syncFile(file);
                } catch (const std::exception &) {
                    LFLOG_WARN << "Could not durably trim a failed PCM append";
                }
                throw;
            }
        }
        if (offset == 0)
            LFLOG_TRACE << "Started PCM segment " << index << " at sample " << data.samples;
        data.samples += count;
        data.elapsed += count;
        ++data.revision;
        if (data.revision % 60 == 0)
            LFLOG_TRACE << "Committed " << data.samples << " retained PCM samples at revision " << data.revision;
        pcm = pcm.sliced(bytes);
    }
}

void TranscriptStore::boundary(const QString &id, qint64 removed, AudioBoundary kind)
{
    auto &s = *state_;
    auto &entry = s.get(id);
    auto &data = entry.data;
    if (data.policy == StoragePolicy::Persistent) {
        s.transaction([&] {
            Sql(s.db, "INSERT INTO transcript_boundary VALUES(?,?,?,?) ON CONFLICT(session,offset,kind) DO UPDATE SET removed=removed+excluded.removed")
                .arg(id).arg(data.samples).arg(int(kind)).arg(removed).row();
            Sql(s.db, "UPDATE transcript_session SET elapsed=elapsed+? WHERE id=?").arg(removed).arg(id).row();
        });
    } else {
        const auto first = std::ranges::lower_bound(entry.boundaries, data.samples, {}, &TranscriptBoundary::offset);
        const auto found = std::find_if(first, entry.boundaries.end(), [kind](const auto &item) {
            return item.kind == kind;
        });
        if (found == entry.boundaries.end())
            entry.boundaries.append({data.samples, removed, kind});
        else
            found->removed += removed;
    }
    data.elapsed += removed;
    LFLOG_TRACE << "Transcript boundary " << int(kind) << " at " << data.samples << ", removed " << removed;
}

QList<TranscriptBoundary> TranscriptStore::boundaries(const QString &id, qint64 from, qint64 to) const
{
    const auto &entry = state_->get(id);
    QList<TranscriptBoundary> result;
    if (entry.data.policy == StoragePolicy::Persistent) {
        Sql query(state_->db, "SELECT offset,removed,kind FROM transcript_boundary WHERE session=? AND offset BETWEEN ? AND ? ORDER BY offset");
        query.arg(id).arg(from).arg(to);
        while (query.row())
            result.append({query.number(0), query.number(1), AudioBoundary(query.number(2))});
    } else {
        auto first = std::ranges::lower_bound(entry.boundaries, from, {}, &TranscriptBoundary::offset);
        while (first != entry.boundaries.end() && first->offset <= to)
            result.append(*first++);
    }
    return result;
}

QByteArray TranscriptStore::read(const QString &id, qint64 begin, qint64 end) const
{
    const auto &s = *state_;
    const auto &entry = state_->get(id);
    if (entry.data.archived || begin < 0 || end < begin || end > entry.data.samples || end - begin > max_read_samples)
        storageFailure("validate PCM range", 0);
    QByteArray result;
    result.reserve((end - begin) * sample_bytes);
    while (begin < end) {
        const auto index = begin / transcript_segment_samples;
        const auto offset = begin % transcript_segment_samples;
        const auto count = std::min(end - begin, transcript_segment_samples - offset);
        if (entry.data.policy == StoragePolicy::MemoryOnly) {
            result.append(QByteArrayView(entry.blocks.at(index)).sliced(offset * sample_bytes, count * sample_bytes));
        } else {
            QFile file(s.segmentPath(entry, index));
            if (!file.open(QIODevice::ReadOnly) || !file.seek(offset * sample_bytes))
                storageFailure("seek PCM segment", int(file.error()));
            const auto block = file.read(count * sample_bytes);
            if (block.size() != count * sample_bytes)
                storageFailure("read complete PCM range", int(file.error()));
            result.append(block);
        }
        begin += count;
    }
    return result;
}

qint64 TranscriptStore::freeBytes(const QString &id) const
{
    const auto &entry = state_->get(id);
    if (entry.data.policy == StoragePolicy::MemoryOnly)
        return std::max<qint64>(0, transcript_memory_budget - memoryUsed());
    return QStorageInfo(state_->path(entry)).bytesAvailable();
}

qint64 TranscriptStore::memoryUsed() const
{
    qint64 size = 0;
    for (const auto &entry : std::as_const(state_->entries))
        if (entry.data.policy == StoragePolicy::MemoryOnly)
            size += entry.data.samples * sample_bytes;
    return size;
}

bool TranscriptStore::saveRecognition(const QString &id, qint64 samples, qint64 revision,
    const QString &settings, TranscriptContent text, std::stop_token stop)
{
    if (stop.stop_requested())
        return false;
    auto &s = *state_;
    auto &entry = s.get(id);
    auto &data = entry.data;
    if (data.archived || data.revision != revision || samples != data.samples || samples <= 0)
        storageFailure("validate recognition recording snapshot", 0);

    const auto language = text.language;
    if (data.policy == StoragePolicy::Persistent) {
        QJsonArray segments;
        for (const auto &segment : text.segments) {
            segments.append(QJsonObject{{"start", qint64(segment.time.start.count())},
                {"end", qint64(segment.time.end.count())}, {"text", segment.text}});
        }
        const auto json = QString::fromUtf8(QJsonDocument(segments).toJson(QJsonDocument::Compact));
        // Reuse the existing table so older documents remain readable until a successful rerun.
        if (stop.stop_requested() || !s.transaction([&] {
                Sql(s.db, "DELETE FROM transcript_range WHERE session=?").arg(id).row();
                Sql(s.db, "INSERT INTO transcript_range VALUES(?,?,?,?,?)").arg(id).arg(samples).arg(revision)
                    .arg(text.language).arg(json).row();
                Sql(s.db, "UPDATE transcript_session SET completed=?, settings=?, language=? WHERE id=?")
                    .arg(samples).arg(settings).arg(text.language).arg(id).row();
            }, stop))
            return false;
    } else {
        QString raw;
        for (const auto &segment : text.segments)
            raw += segment.text;
        raw = raw.trimmed();
        if (stop.stop_requested())
            return false;
        data.raw = std::move(raw);
        entry.recognition = std::move(text);
    }
    data.completed = samples;
    data.settings = settings;
    data.language = language;
    LFLOG_DEBUG << "Saved complete Whisper recognition, samples=" << samples << ", revision=" << revision;
    return true;
}

TranscriptFormatting TranscriptStore::formatting(const QString &id, QString options) const
{
    const auto &entry = state_->get(id);
    TranscriptFormatting result;
    QString block;
    qint64 previous = 0;
    const auto add = [&](QString text, qint64 begin, qint64 end) {
        text = text.trimmed();
        if (text.isEmpty())
            return;
        // Prefer natural pauses once there is about a thousand tokens of material.
        const bool pause = block.size() >= 3500 && (begin - previous >= 500 ||
            (begin >= previous && !boundaries(id, previous * 16, begin * 16).isEmpty()));
        if (block.size() >= 7000 || pause ||
            (!block.isEmpty() && block.size() + text.size() > 7500)) {
            result.blocks.append(std::move(block));
            block.clear();
        }
        if (!block.isEmpty())
            block += u' ';
        block += text;
        previous = end;
    };
    if (entry.data.policy == StoragePolicy::Persistent) {
        Sql query(state_->db, "SELECT segments FROM transcript_range WHERE session=? ORDER BY end_sample");
        query.arg(id);
        while (query.row()) {
            const auto segments = QJsonDocument::fromJson(query.text(0).toUtf8()).array();
            for (const auto &item : segments) {
                const auto segment = item.toObject();
                add(segment.value("text").toString(), segment.value("start").toInteger(), segment.value("end").toInteger());
            }
        }
    } else {
        for (const auto &segment : entry.recognition.segments)
            add(segment.text, segment.time.start.count(), segment.time.end.count());
    }
    if (!block.isEmpty())
        result.blocks.append(std::move(block));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(options.toUtf8());
    for (const auto &item : result.blocks) {
        hash.addData(QByteArrayView("\0", 1));
        hash.addData(item.toUtf8());
    }
    result.key = QString::fromLatin1(hash.result().toHex());
    if (entry.data.policy == StoragePolicy::Persistent) {
        Sql query(state_->db, "SELECT block,text,rejected FROM transcript_format WHERE session=? AND settings=? ORDER BY block");
        query.arg(id).arg(result.key);
        while (query.row() && query.number(0) == result.completed.size())
            result.completed.append({query.text(1), query.number(2) != 0});
    } else if (entry.formatting_key == result.key) {
        result.completed = entry.formatting;
    }
    return result;
}

void TranscriptStore::formatCheckpoint(const QString &id, const QString &key, qsizetype index,
    QString text, bool rejected)
{
    auto &entry = state_->get(id);
    if (entry.data.policy == StoragePolicy::Persistent) {
        state_->transaction([&] {
            Sql(state_->db, "DELETE FROM transcript_format WHERE session=? AND settings<>?").arg(id).arg(key).row();
            Sql(state_->db, "INSERT INTO transcript_format VALUES(?,?,?,?,?) ON CONFLICT(session,block) DO UPDATE SET text=excluded.text,rejected=excluded.rejected")
                .arg(id).arg(key).arg(index).arg(text).arg(rejected).row();
        });
    } else {
        if (entry.formatting_key != key) {
            entry.formatting_key = key;
            entry.formatting.clear();
        }
        if (index != entry.formatting.size())
            storageFailure("validate cleanup block checkpoint", 0);
        entry.formatting.append({std::move(text), rejected});
    }
    LFLOG_TRACE << "Checkpointed transcript formatting block " << index << ", raw fallback " << rejected;
}

void TranscriptStore::edit(const QString &id, QString text)
{
    auto &data = state_->get(id).data;
    if (data.policy == StoragePolicy::Persistent)
        Sql(state_->db, "UPDATE transcript_session SET edited=? WHERE id=?").arg(text).arg(id).row();
    else
        data.edited = std::move(text);
    data.has_edit = true;
}

void TranscriptStore::archive(const QString &id, bool final_only)
{
    auto &s = *state_;
    auto &entry = s.get(id);
    auto &data = entry.data;
    if (data.archived)
        return;
    if (final_only)
        edit(id, displayText(session(id)));
    if (data.policy == StoragePolicy::Persistent) {
        s.transaction([&] {
            if (final_only)
                Sql(s.db, "DELETE FROM transcript_range WHERE session=?").arg(id).row();
            Sql(s.db, "DELETE FROM transcript_format WHERE session=?").arg(id).row();
            Sql(s.db, "DELETE FROM transcript_pcm WHERE session=?").arg(id).row();
            Sql(s.db, "DELETE FROM transcript_boundary WHERE session=?").arg(id).row();
            Sql(s.db, "UPDATE transcript_session SET archived=1, samples=0 WHERE id=?").arg(id).row();
        });
    }
    data.archived = true;
    data.samples = 0;
    entry.blocks.clear();
    entry.boundaries.clear();
    entry.formatting.clear();
    if (final_only) {
        data.raw.clear();
        entry.recognition = {};
    }
    if (data.policy != StoragePolicy::MemoryOnly && !QDir(s.path(entry)).removeRecursively())
        storageFailure("remove archived PCM directory", 0);
    LFLOG_DEBUG << "Archived transcript audio, final-only " << final_only;
}

void TranscriptStore::remove(const QString &id)
{
    auto &s = *state_;
    const auto &entry = s.get(id);
    const auto policy = entry.data.policy;
    const auto path = s.path(entry);
    if (policy == StoragePolicy::Persistent)
        Sql(s.db, "DELETE FROM transcript_session WHERE id=?").arg(id).row();
    s.entries.remove(id);
    if (policy != StoragePolicy::MemoryOnly && !QDir(path).removeRecursively())
        storageFailure("remove deleted PCM directory", 0);
    LFLOG_DEBUG << "Deleted transcript session";
}

void TranscriptStore::exportAudio(const QString &id, const QString &path, std::stop_token stop) const
{
    state_->validateExport(path);
    const auto data = session(id, false);
    if (data.archived || data.samples == 0)
        throw std::runtime_error("No audio to export.");
    QTemporaryFile file(QFileInfo(path).dir().filePath(QStringLiteral(".transcript-export-XXXXXX")));
    if (!file.open())
        storageFailure("open WAV export", int(file.error()));
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    const quint64 bytes = data.samples * sample_bytes;
    const bool rf64 = bytes > 0xffffffffu - 36;
    out.writeRawData(rf64 ? "RF64" : "RIFF", 4);
    out << quint32(rf64 ? 0xffffffffu : bytes + 36);
    out.writeRawData("WAVE", 4);
    if (rf64) {
        out.writeRawData("ds64", 4);
        out << quint32(28) << quint64(bytes + 72) << bytes << quint64(data.samples) << quint32(0);
    }
    out.writeRawData("fmt ", 4);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(transcription_sample_rate)
        << quint32(transcription_sample_rate * sample_bytes) << quint16(sample_bytes) << quint16(16);
    out.writeRawData("data", 4);
    out << quint32(rf64 ? 0xffffffffu : bytes);
    if (out.status() != QDataStream::Ok)
        storageFailure("write WAV export header", int(file.error()));
    for (qint64 offset = 0; offset < data.samples && !stop.stop_requested();) {
        const auto end = std::min(data.samples, offset + 256 * 1024);
        const auto pcm = read(id, offset, end);
        if (file.write(pcm) != pcm.size())
            storageFailure("write WAV export PCM", int(file.error()));
        offset = end;
    }
    if (stop.stop_requested())
        return;
    syncFile(file);
    if (stop.stop_requested())
        return;
    if (!file.rename(path))
        storageFailure("publish WAV export without replacing an existing file", int(file.error()));
    file.setAutoRemove(false);
    LFLOG_DEBUG << "Exported " << (rf64 ? "RF64" : "WAV") << " bytes " << bytes;
}

void TranscriptStore::exportText(const QString &id, const QString &path, bool markdown) const
{
    state_->validateExport(path);
    const auto document = session(id);
    auto text = displayText(document);
    if (markdown) {
        auto heading = document.title.simplified();
        heading.replace(u'\\', QStringLiteral("\\\\")).replace(u'#', QStringLiteral("\\#"));
        text.prepend(QStringLiteral("# ") + heading + QStringLiteral("\n\n"));
    }
    QTemporaryFile file(QFileInfo(path).dir().filePath(QStringLiteral(".transcript-export-XXXXXX")));
    const auto bytes = text.toUtf8();
    if (!file.open() || file.write(bytes) != bytes.size())
        storageFailure("write transcript text export", int(file.error()));
    syncFile(file);
    if (!file.rename(path))
        storageFailure("publish transcript text export without replacing an existing file", int(file.error()));
    file.setAutoRemove(false);
    LFLOG_DEBUG << "Exported transcript text, Markdown " << markdown;
}

void TranscriptStore::close()
{
    auto &s = *state_;
    if (s.lock && !QDir(s.root.filePath(QStringLiteral("temporary"))).removeRecursively())
        LFLOG_WARN << "Could not remove temporary recordings, will retry on next profile startup";
    s.entries.clear();
    s.importing.reset();
    if (s.db) {
        sqlite3_close(s.db);
        s.db = nullptr;
    }
    s.lock.reset();
}

} // namespace gloriosus
