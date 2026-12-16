#pragma once

#include "modelfit.h"
#include "modelsearch.h"

#include <QCoroTask>
#include <stop_token>
#include <variant>
#include <utility>

namespace gloriosus {

/** @brief Snapshot of a durable download. Transfer URLs and paths stay in the backend. */
struct ModelDownloadStatus {
    // State values also appear in the profile download journal.
    enum class State {
        Queued = 0, Downloading = 1, Paused = 2, Verifying = 3,
        Installing = 4, Installed = 5, Failed = 6, Cancelled = 7
    };
    ModelDownloadId id;
    ModelPackageId package;
    State state = State::Queued;
    quint64 bytes_received = 0;
    std::optional<quint64> bytes_total;
    std::optional<InstalledPackageId> installed;
    QString error;
    bool missing_checksums = false; ///< At least one required file has no upstream hash.
    std::optional<ModelId> runtime_model;
    QString binding_error;
};

/** @brief Frontend API for model acquisition and the profile's package inventory.
 *  No operation configures a provider or loads a model.
 */
class IModelHub {
public:
    virtual ~IModelHub() = default;

    virtual QCoro::Task<std::vector<ModelRepositoryInfo>> repositories() = 0;
    virtual QCoro::Task<RepositoryModelPage> search(ModelRepositoryId repository,
        ModelSearchQuery query, std::stop_token cancellation = {}) = 0;
    virtual QCoro::Task<RepositoryModelDetails> details(RepositoryModelId model,
        std::stop_token cancellation = {}) = 0;

    virtual QCoro::Task<std::vector<InstalledModelPackage>> installedPackages() = 0;
    virtual QCoro::Task<std::vector<ModelDownloadStatus>> downloads() = 0;
    /** Restore interrupted profile jobs and reconcile installed files. */
    virtual QCoro::Task<void> restoreDownloads() { co_return; }
    /** Stop active I/O while retaining restartable jobs. */
    virtual QCoro::Task<void> shutdownDownloads() { co_return; }
    /** @brief Enqueue a backend-resolved revision and return its durable job ID. */
    virtual QCoro::Task<ModelDownloadId> enqueueDownload(ModelPackageId package) = 0;
    virtual QCoro::Task<ModelDownloadId> enqueueDiscoveryDownload(ModelPackageId package,
        ModelFitRequest, bool)
    {
        co_return co_await enqueueDownload(std::move(package));
    }
    /** Pause or cancel before filesystem promotion begins. */
    virtual QCoro::Task<void> pauseDownload(ModelDownloadId job) = 0;
    /** Continue a paused job or retry a failed job. */
    virtual QCoro::Task<void> resumeDownload(ModelDownloadId job) = 0;
    virtual QCoro::Task<void> cancelDownload(ModelDownloadId job) = 0;

    /** Delete a completed managed download and its runtime registration. */
    virtual QCoro::Task<void> deleteDownload(InstalledPackageId package) = 0;

    /** @brief Enumerate passive fit adapters and estimate a fresh package snapshot. */
    virtual QCoro::Task<std::vector<ModelFitRuntime>> fitRuntimes() = 0;
    virtual QCoro::Task<ModelFitEstimate> estimateFit(
        std::variant<ModelPackageId, InstalledPackageId> package,
        ModelFitRequest request, std::stop_token cancellation = {}) = 0;
};

} // namespace gloriosus
