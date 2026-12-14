#pragma once

#include "modelfit.h"
#include "modelsearch.h"

#include <QCoroTask>
#include <stop_token>
#include <variant>

namespace gloriosus {

/** @brief Snapshot of a durable download. Transfer URLs and paths stay in the backend. */
struct ModelDownloadStatus {
    enum class State { Queued, Downloading, Paused, Verifying, Installing, Installed, Failed, Cancelled };
    ModelDownloadId id;
    ModelPackageId package;
    State state = State::Queued;
    quint64 bytes_received = 0;
    std::optional<quint64> bytes_total;
    std::optional<InstalledPackageId> installed;
    QString error;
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
    /** @brief Enqueue a backend-resolved revision and return its durable job ID. */
    virtual QCoro::Task<ModelDownloadId> enqueueDownload(ModelPackageId package) = 0;
    virtual QCoro::Task<void> pauseDownload(ModelDownloadId job) = 0;
    virtual QCoro::Task<void> resumeDownload(ModelDownloadId job) = 0;
    virtual QCoro::Task<void> cancelDownload(ModelDownloadId job) = 0;

    virtual QCoro::Task<std::vector<ModelFitRuntime>> fitRuntimes() = 0;
    virtual QCoro::Task<ModelFitEstimate> estimateFit(
        std::variant<ModelPackageId, InstalledPackageId> package,
        ModelFitRequest request, std::stop_token cancellation = {}) = 0;
};

} // namespace gloriosus
