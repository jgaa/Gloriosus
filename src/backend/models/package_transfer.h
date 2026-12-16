#pragma once

#include <gloriosus/imodelhub.h>
#include <gloriosus/imodelrepository.h>

#include <stdexcept>

namespace gloriosus::packages {

struct TransferPaths {
    QString root;
    QString profile;
    ModelDownloadId job;
    QString specialist_folder; ///< A backend-defined folder, empty for repository packages.
};

struct TransferError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct ArtifactDigests {
    QByteArray sha256;
    QByteArray git_blob_sha1;
    [[nodiscard]] bool empty() const { return sha256.isEmpty() && git_blob_sha1.isEmpty(); }
};

struct VerifiedTransfer {
    ModelPackage package;
    std::vector<ArtifactDigests> digests;
    bool promoted = false;
};

using TransferProgress = std::function<void(ModelDownloadStatus::State, quint64, std::optional<quint64>)>;

struct PinnedTransfer {
    ModelDownloadManifest manifest;
    QString folder;
};

void validateDownloadAdmission(const QString &profile, const ModelDownloadManifest &manifest,
    const IModelRepository::DownloadPolicy &policy);

std::optional<PinnedTransfer> pinnedTransfer(const ModelPackageId &id);

/** Network and file operations below run on the download worker. */
QCoro::Task<VerifiedTransfer> stagePackage(TransferPaths paths, ModelDownloadManifest manifest,
    IModelRepository::DownloadPolicy policy, TransferProgress progress, std::stop_token stop,
    bool existing_only = false);
std::optional<VerifiedTransfer> recoverPackage(const TransferPaths &paths, const ModelPackageId &package,
    std::stop_token stop);
void promotePackage(const TransferPaths &paths, const VerifiedTransfer &verified);
void removeInstalledFiles(const TransferPaths &paths, const ModelPackageLayout &layout);
void discardStaging(const TransferPaths &paths);
QString installDirectory(const TransferPaths &paths);
bool safePackageMember(const QString &member);

} // namespace gloriosus::packages
