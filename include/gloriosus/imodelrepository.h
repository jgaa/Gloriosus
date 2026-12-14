#pragma once

#include "modelsearch.h"

#include <QByteArray>
#include <QUrl>
#include <QCoroTask>
#include <stop_token>

namespace gloriosus {

/** @brief Backend-only transfer instructions for the exact package revision.
 *  Each source corresponds to the same-index member of package.layout.files.
 *  Credentials are resolved in the transport. Keep these instructions out of
 *  UI snapshots, logs and persisted download jobs.
 */
struct ModelDownloadManifest {
    struct Source {
        QUrl url;
        QByteArray sha256; ///< Raw 32-byte digest when the source provides it.
    };
    ModelPackage package;
    std::vector<Source> sources;
};

/** @brief Backend adapter for a configured model source. */
class IModelRepository {
public:
    virtual ~IModelRepository() = default;

    virtual ModelRepositoryInfo info() const = 0;
    virtual QCoro::Task<RepositoryModelPage> search(ModelSearchQuery query,
        std::stop_token cancellation) = 0;
    virtual QCoro::Task<RepositoryModelDetails> details(RepositoryModelId id,
        std::stop_token cancellation) = 0;
    virtual QCoro::Task<ModelDownloadManifest> resolveDownload(ModelPackageId id,
        std::stop_token cancellation) = 0;
};

} // namespace gloriosus
