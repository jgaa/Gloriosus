#include "download_queue.h"

#include "hugging_face_repository.h"
#include "package_transfer.h"
#include "../storage/database_task.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/imodelservice.h>
#include <gloriosus/pinnedmodels.h>

#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QPromise>
#include <QTimer>
#include <QtConcurrentRun>

namespace gloriosus::packages {
namespace {

using State = ModelDownloadStatus::State;
using storage::Access;
using storage::Database;
using storage::database_task;
using storage::Statement;

QString uuid(const QUuid &id) { return id.toString(QUuid::WithoutBraces); }

constexpr auto columns = R"sql(SELECT id, repository, entry, revision, variant, state, sequence,
    installed, error, checksums_missing, runtime_provider, runtime_model, binding_error,
    commit_started, existing_only, bytes_received, bytes_total, rowid FROM model_download_job)sql";

ModelDownloadStatus status_from(const Statement &row)
{
    ModelDownloadStatus status;
    status.id = {QUuid{row.text(0)}};
    status.package = {{{QUuid{row.text(1)}}, row.text(2)}, row.text(3), row.text(4)};
    status.state = static_cast<State>(row.integer(5));
    if (!row.isNull(7))
        status.installed = InstalledPackageId{QUuid{row.text(7)}};
    status.error = row.text(8);
    status.missing_checksums = row.integer(9);
    if (!row.isNull(10))
        status.runtime_model = ModelId{{QUuid{row.text(10)}}, row.text(11)};
    status.binding_error = row.text(12);
    status.bytes_received = quint64(row.integer64(15));
    if (!row.isNull(16))
        status.bytes_total = quint64(row.integer64(16));
    return status;
}

bool transferring(State state)
{
    return state == State::Queued || state == State::Downloading || state == State::Verifying;
}

QCoro::Task<void> transfer_on_worker(QPromise<VerifiedTransfer> promise, TransferPaths paths,
    ModelDownloadManifest manifest, IModelRepository::DownloadPolicy policy, TransferProgress progress,
    std::stop_token stop, bool existing_only)
{
    try {
        promise.addResult(co_await stagePackage(std::move(paths), std::move(manifest), std::move(policy),
            std::move(progress), stop, existing_only));
    } catch (...) {
        promise.setException(std::current_exception());
    }
    promise.finish();
}

QCoro::Task<ModelId> bind_package(IModelService &models, InstalledPackageId installed, std::stop_token stop)
{
    const auto providers = co_await models.providers();
    const auto provider = std::ranges::find_if(providers, [](const ProviderConfig &value) {
        return value.type == QLatin1String(embedded_llama_type) &&
            value.deployment == ProviderConfig::Deployment::LocalLibrary;
    });
    if (provider == providers.end())
        co_return ModelId{};
    co_return co_await models.bindInstalledPackage(provider->id, installed, stop);
}

} // namespace

DownloadQueue::DownloadQueue(QString database, Repository repository, IEventSource *events, IModelService *models)
    : database_{std::move(database)}, store_{database_}, repository_{std::move(repository)},
      events_{events}, models_{models}, worker_{new QObject}
{
    worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_.start();
}

DownloadQueue::~DownloadQueue()
{
    QCoro::waitFor(shutdown());
    thread_.quit();
    thread_.wait();
}

QCoro::Task<void> DownloadQueue::restore()
{
    if (!restore_task_)
        restore_task_.emplace(restoreJobs());
    co_await *restore_task_;
}

QCoro::Task<void> DownloadQueue::restoreJobs()
{
    const auto profile = QFileInfo(database_).absolutePath();
    auto [lock, legacy] = co_await QtConcurrent::run([profile] {
        auto result = std::make_shared<QLockFile>(QDir(profile).filePath(QStringLiteral(".model-downloads.lock")));
        result->setStaleLockTime(0);
        if (!result->tryLock(0))
            throw std::runtime_error{"Another process owns model downloads for this profile."};
        std::vector<ModelPackageId> legacy;
        const std::vector ids{whisperPackage(WhisperModel::Small), whisperPackage(WhisperModel::Medium),
            whisperPackage(WhisperModel::Large), cleanupPackage(QStringLiteral("preset/s1-mini")),
            cleanupPackage(QStringLiteral("preset/openwhispr"))};
        for (const auto &id : ids) {
            const auto pinned = pinnedTransfer(id);
            const auto &member = pinned->manifest.package.layout.files.front();
            const auto folder = QDir(profile).filePath(pinned->folder);
            const QFileInfo file(QDir(folder).filePath(member.relative_path));
            if (!QFileInfo(folder).isSymLink() && !file.isSymLink() && file.isFile() &&
                quint64(file.size()) == *member.bytes)
                legacy.push_back(id);
        }
        return std::pair{std::move(result), std::move(legacy)};
    });
    // The lock is used for the lifetime of the queue, including restart reconciliation.
    auto rows = co_await database_task(database_, "restore download jobs", Access::Read, [](Database &db) {
        std::vector<Job> jobs;
        auto query = db.prepare(columns);
        while (query.next())
            jobs.push_back({status_from(query), query.integer64(6), false,
                bool(query.integer(13)), bool(query.integer(14)), query.integer64(17)});
        return jobs;
    });
    profile_lock_ = std::move(lock);
    for (auto &job : rows) {
        if (transferring(job.status.state) || job.status.state == State::Installing)
            job.status.state = State::Queued;
        job.discard = job.status.state == State::Cancelled || job.status.state == State::Installed;
        jobs_.emplace(job.status.id.value, std::move(job));
    }
    for (auto &id : legacy) {
        if (std::ranges::none_of(jobs_, [&](const auto &entry) { return entry.second.status.package == id; })) {
            auto job = co_await createJob(std::move(id), true);
            jobs_.emplace(job.status.id.value, std::move(job));
        }
    }
    schedule();
}

QCoro::Task<void> DownloadQueue::shutdown()
{
    closing_ = true;
    stop_.request_stop();
    if (restore_task_) {
        try {
            co_await *restore_task_;
        } catch (const std::exception &) {
            LFLOG_TRACE << "Model download journal was unavailable at shutdown";
        }
    }
    if (pump_task_)
        co_await *pump_task_;
}

QCoro::Task<std::vector<ModelDownloadStatus>> DownloadQueue::snapshots()
{
    co_await restore();
    std::vector<const Job *> ordered;
    ordered.reserve(jobs_.size());
    for (const auto &[id, job] : jobs_)
        ordered.push_back(&job);
    std::ranges::sort(ordered, std::ranges::greater{}, &Job::order);
    std::vector<ModelDownloadStatus> result;
    result.reserve(ordered.size());
    for (const auto *job : ordered)
        result.push_back(job->status);
    co_return result;
}

void DownloadQueue::changed(const Job &job)
{
    if (events_)
        emit events_->eventReceived(BackendEvent{BackendEvent::ModelDownloadChanged{job.status.id}});
}

QCoro::Task<void> DownloadQueue::persist(Job &job, std::optional<State> checkpoint)
{
    const auto sequence = ++job.sequence;
    auto status = job.status;
    if (checkpoint)
        status.state = *checkpoint;
    co_await database_task(database_, "checkpoint download job", Access::Write,
        [status, sequence, commit_started = job.commit_started, existing_only = job.existing_only](Database &db) {
        db.write(R"sql(
            UPDATE model_download_job SET state = ?, sequence = ?, installed = ?, error = ?,
                checksums_missing = ?, runtime_provider = ?, runtime_model = ?, binding_error = ?,
                commit_started = ?, existing_only = ?, bytes_received = ?, bytes_total = ?
            WHERE id = ? AND sequence < ?
        )sql", int(status.state), sequence, status.installed ? std::optional{uuid(status.installed->value)} : std::nullopt,
            status.error, int(status.missing_checksums),
            status.runtime_model ? std::optional{uuid(status.runtime_model->provider.value)} : std::nullopt,
            status.runtime_model ? std::optional{status.runtime_model->model} : std::nullopt,
            status.binding_error, int(commit_started), int(existing_only), qint64(status.bytes_received),
            status.bytes_total ? std::optional{qint64(*status.bytes_total)} : std::nullopt,
            uuid(status.id.value), sequence);
    });
}

QCoro::Task<DownloadQueue::Job> DownloadQueue::createJob(ModelPackageId package, bool existing_only)
{
    co_return co_await database_task(database_, "enqueue model download", Access::Write, [package, existing_only](Database &db) {
        auto pending = db.prepare(R"sql(
            SELECT id FROM model_download_job WHERE repository = ? AND entry = ? AND revision = ?
                AND variant = ? AND state NOT IN (5, 7)
        )sql", uuid(package.model.repository.value), package.model.entry, package.revision, package.variant);
        if (pending.next()) {
            const auto select = QByteArray(columns) + " WHERE id = ?";
            auto row = db.prepare(select.constData(), pending.text(0));
            if (!row.next())
                throw std::runtime_error{"The pending model download disappeared."};
            return Job{status_from(row), row.integer64(6), false,
                bool(row.integer(13)), bool(row.integer(14)), row.integer64(17)};
        }
        ModelDownloadStatus status;
        status.id = {QUuid::createUuid()};
        status.package = package;
        db.write(R"sql(
            INSERT INTO model_download_job(id, repository, entry, revision, variant, state, existing_only)
            VALUES (?, ?, ?, ?, ?, ?, ?)
        )sql", uuid(status.id.value), uuid(package.model.repository.value), package.model.entry, package.revision,
            package.variant, int(State::Queued), int(existing_only));
        auto order = db.prepare("SELECT last_insert_rowid()");
        if (!order.next())
            throw std::runtime_error{"Cannot read download job order."};
        return Job{std::move(status), 0, false, false, existing_only, order.integer64(0)};
    });
}

QCoro::Task<ModelDownloadId> DownloadQueue::enqueue(ModelPackageId package)
{
    co_await restore();
    if (closing_ || !package.model.repository.isValid() || package.model.entry.isEmpty() ||
        package.model.entry.size() > 1024 || package.revision.isEmpty() || package.revision.size() > 256 ||
        package.variant.isEmpty() || package.variant.size() > 1024)
        throw std::invalid_argument{"Invalid model package identity."};
    if (package.model.repository == pinned_model_repository) {
        if (!pinnedTransfer(package))
            throw std::invalid_argument{"Unknown built-in model package."};
    } else {
        repository_(package.model.repository);
    }

    auto job = co_await createJob(std::move(package), false);
    const auto id = job.status.id;
    auto [existing, inserted] = jobs_.try_emplace(id.value, std::move(job));
    if (existing->second.existing_only) {
        existing->second.existing_only = false;
        co_await persist(existing->second);
    }
    if (existing->second.status.state == State::Paused || existing->second.status.state == State::Failed)
        co_await control(id, State::Queued);
    else if (inserted)
        changed(existing->second);
    schedule();
    co_return id;
}

QCoro::Task<void> DownloadQueue::control(ModelDownloadId id, State next)
{
    co_await restore();
    const auto found = jobs_.find(id.value);
    if (found == jobs_.end())
        throw std::invalid_argument{"Unknown model download."};
    auto &job = found->second;
    const auto state = job.status.state;
    if (closing_ || state == State::Installing || state == State::Installed || state == State::Cancelled ||
        state == next || (job.commit_started && next != State::Queued) || (next == State::Queued && state != State::Paused && state != State::Failed) ||
        (next == State::Paused && !transferring(state)))
        co_return;
    if (id == active_ && next != State::Queued) {
        accept_progress_ = false;
        stop_.request_stop();
    }
    job.status.state = next;
    job.status.error.clear();
    co_await persist(job);
    if (next == State::Cancelled)
        job.discard = true;
    changed(job);
    schedule();
}

void DownloadQueue::schedule()
{
    if (closing_ || scheduled_)
        return;
    scheduled_ = true;
    QTimer::singleShot(0, this, [this] {
        scheduled_ = false;
        if (!closing_ && (!pump_task_ || pump_task_->isReady()))
            pump_task_.emplace(pump());
    });
}

QCoro::Task<void> DownloadQueue::pump()
{
    while (!closing_) {
        const auto candidate = std::ranges::find_if(jobs_, [](const auto &entry) {
            return entry.second.discard || entry.second.status.state == State::Queued;
        });
        if (candidate == jobs_.end())
            co_return;
        auto &job = candidate->second;
        if (std::exchange(job.discard, false)) {
            const TransferPaths paths{store_.root(), QFileInfo(QFileInfo(database_).absolutePath()).canonicalFilePath(),
                job.status.id, {}};
            try {
                co_await QtConcurrent::run([paths] { discardStaging(paths); });
            } catch (const std::exception &) {
                LFLOG_TRACE << "Could not safely remove the download staging directory";
            }
        }
        if (closing_ || job.status.state != State::Queued)
            continue;
        active_ = job.status.id;
        stop_ = std::stop_source{};
        const bool adopting = job.existing_only;
        try {
            co_await run(job);
        } catch (const std::exception &error) {
            accept_progress_ = false;
            if (adopting && !job.existing_only && !stop_.stop_requested() && !job.commit_started) {
                job.status.state = State::Queued;
            } else if (!stop_.stop_requested() || (!closing_ && job.status.state == State::Installing)) {
                job.status.state = State::Failed;
                // Network errors and untrusted repository messages may include URLs.
                LFLOG_DEBUG << "Model download job failed";
                job.status.error = job.status.installed
                    ? tr("The package was installed, but the job could not be finalized.")
                    : tr("Could not complete the model download. Retry to resume.");
                // Worker errors originate in our transfer implementation and use fixed strings.
                if (const auto *transfer = dynamic_cast<const TransferError *>(&error))
                    job.status.error = tr(transfer->what());
                else if (dynamic_cast<const std::invalid_argument *>(&error))
                    job.status.error = tr("The repository could not resolve the requested package.");
            }
        }
        accept_progress_ = false;
        active_ = {};
        if (job.status.state == State::Failed) {
            try {
                co_await persist(job);
            } catch (const std::exception &) {
                LFLOG_WARN << "Could not save the model download failure";
            }
            changed(job);
        }
    }
}

QCoro::Task<void> DownloadQueue::run(Job &job)
{
    const auto id = job.status.id;
    const auto package = job.status.package;
    const auto stop = stop_.get_token();
    auto pinned = pinnedTransfer(package);
    const TransferPaths paths{store_.root(), QFileInfo(QFileInfo(database_).absolutePath()).canonicalFilePath(),
        id, pinned ? pinned->folder : QString{}};

    auto verified = co_await QtConcurrent::run([paths, package, stop] { return recoverPackage(paths, package, stop); });
    if (stop.stop_requested())
        co_return;
    if (!verified) {
        job.status.state = State::Downloading;
        job.status.bytes_received = 0;
        job.status.bytes_total.reset();
        changed(job);
        ModelDownloadManifest manifest;
        IModelRepository::DownloadPolicy policy;
        if (pinned) {
            manifest = std::move(pinned->manifest);
            policy = repositories::hugging_face_download_policy();
        } else {
            const auto adapter = repository_(package.model.repository);
            manifest = co_await adapter->resolveDownload(package, stop);
            policy = adapter->downloadPolicy();
        }
        if (stop.stop_requested())
            co_return;
        if (manifest.package.id != package)
            throw std::invalid_argument{"Invalid pinned package identity."};
        job.status.missing_checksums = std::ranges::any_of(manifest.sources, [](const auto &source) {
            return source.sha256.isEmpty() && source.git_blob_sha1.isEmpty();
        });
        accept_progress_ = true;
        const auto progress = [this, id](State state, quint64 bytes, std::optional<quint64> total) {
            QMetaObject::invokeMethod(this, [this, id, state, bytes, total] {
                if (!accept_progress_ || active_ != id)
                    return;
                auto &job = jobs_.at(id.value);
                job.status.state = state;
                job.status.bytes_received = bytes;
                job.status.bytes_total = total;
                changed(job);
            }, Qt::QueuedConnection);
        };
        QPromise<VerifiedTransfer> promise;
        const auto future = promise.future();
        promise.start();
        QMetaObject::invokeMethod(worker_, [promise = std::move(promise), paths, manifest = std::move(manifest),
                policy = std::move(policy), progress, stop, existing_only = job.existing_only]() mutable {
            transfer_on_worker(std::move(promise), std::move(paths), std::move(manifest), std::move(policy), progress, stop, existing_only);
        }, Qt::QueuedConnection);
        verified = co_await future;
    }
    accept_progress_ = false;
    if (stop.stop_requested())
        co_return;

    job.status.missing_checksums = std::ranges::any_of(verified->digests, &ArtifactDigests::empty);
    job.status.bytes_received = 0;
    for (const auto &file : verified->package.layout.files)
        job.status.bytes_received += *file.bytes;
    job.status.bytes_total = job.status.bytes_received;
    job.status.state = State::Installing;
    job.commit_started = true;
    co_await persist(job);
    changed(job);
    co_await QtConcurrent::run([paths, &verified] { promotePackage(paths, *verified); });
    const auto format = verified->package.layout.format;
    const auto installed = co_await store_.publishManaged(std::move(verified->package),
        pinned ? paths.specialist_folder : installDirectory(paths), bool(pinned));
    job.status.installed = installed;
    if (events_)
        emit events_->eventReceived(BackendEvent{BackendEvent::InstalledPackagesChanged{installed}});
    job.status.binding_error.clear();
    job.status.runtime_model.reset();
    if (models_ && format == u"gguf") {
        try {
            const auto model = co_await bind_package(*models_, installed, stop);
            if (model.provider.isValid())
                job.status.runtime_model = model;
        } catch (const std::exception &) {
            job.status.binding_error = tr("The package was installed, but the embedded runtime could not register it.");
            LFLOG_DEBUG << "Embedded runtime could not bind a verified installed package";
        }
    }
    // Leave the Installing checkpoint on shutdown if the runtime offer was interrupted.
    if (stop.stop_requested() && closing_)
        co_return;
    co_await persist(job, State::Installed);
    job.status.state = State::Installed;
    LFLOG_DEBUG << "Published a verified model package from a durable download job";
    job.discard = true;
    changed(job);
}

} // namespace gloriosus::packages
