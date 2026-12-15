#pragma once

#include "package_store.h"

#include <QPointer>
#include <QThread>

#include <functional>
#include <map>

class QLockFile;

namespace gloriosus {
class IEventSource;
class IModelService;
}

namespace gloriosus::packages {

class DownloadQueue final : public QObject {
public:
    using Repository = std::function<std::shared_ptr<IModelRepository>(ModelRepositoryId)>;

    DownloadQueue(QString database, Repository repository, IEventSource *events, IModelService *models);
    ~DownloadQueue() override;

    QCoro::Task<void> restore();
    QCoro::Task<void> shutdown();
    QCoro::Task<std::vector<ModelDownloadStatus>> snapshots();
    QCoro::Task<ModelDownloadId> enqueue(ModelPackageId package);
    QCoro::Task<void> remove(InstalledPackageId package);
    QCoro::Task<void> control(ModelDownloadId job, ModelDownloadStatus::State state);

private:
    struct Job {
        ModelDownloadStatus status;
        qint64 sequence = 0;
        bool discard = false;
        bool commit_started = false;
        bool existing_only = false;
        qint64 order = 0;
    };

    QCoro::Task<void> restoreJobs();
    QCoro::Task<Job> createJob(ModelPackageId package, bool existing_only);
    QCoro::Task<void> persist(Job &job, std::optional<ModelDownloadStatus::State> checkpoint = {});
    QCoro::Task<void> pump();
    QCoro::Task<void> run(Job &job);
    void schedule();
    void changed(const Job &job);

    QString database_;
    Store store_;
    Repository repository_;
    QPointer<IEventSource> events_;
    IModelService *models_;
    std::map<QUuid, Job> jobs_;
    std::shared_ptr<QLockFile> profile_lock_;
    std::optional<QCoro::Task<void>> restore_task_;
    std::optional<QCoro::Task<void>> pump_task_;
    QThread thread_;
    QObject *worker_;
    ModelDownloadId active_;
    std::stop_source stop_;
    bool accept_progress_ = false;
    bool scheduled_ = false;
    bool closing_ = false;
};

} // namespace gloriosus::packages
