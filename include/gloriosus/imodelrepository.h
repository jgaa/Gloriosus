#pragma once

#include "modelsearch.h"

#include <QByteArray>
#include <QUrl>
#include <QCoroTask>
#include <stop_token>
#include <functional>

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
        QByteArray git_blob_sha1; ///< Raw 20-byte Git blob ID for a file stored directly in Git.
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
    /** Approve the initial URL and each redirect. The value is an optional
     *  Authorization header (empty for anonymous); nullopt denies the request.
     *  The returned policy must be safe to invoke on the download worker.
     */
    using DownloadPolicy = std::function<std::optional<QByteArray>(const QUrl &, const QUrl &)>;
    virtual QCoro::Task<QByteArray> artifactPrefix(ModelPackageId, ModelPackageFile,
        qsizetype, std::stop_token) { co_return QByteArray{}; }
    virtual DownloadPolicy downloadPolicy() const { return {}; }

    virtual QCoro::Task<ModelDownloadManifest> resolveDownload(ModelPackageId id,
        std::stop_token cancellation) = 0;
};

} // namespace gloriosus
