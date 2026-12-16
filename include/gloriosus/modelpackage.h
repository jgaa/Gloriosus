#pragma once

#include "model.h"

#include <QDateTime>
#include <QUrl>
#include <optional>
#include <vector>

namespace gloriosus {

using ModelRepositoryId = Id<struct ModelRepositoryTag>;
using InstalledPackageId = Id<struct InstalledPackageTag>;
using ModelDownloadId = Id<struct ModelDownloadTag>;

/** @brief Entry identity within one configured repository. */
struct RepositoryModelId {
    ModelRepositoryId repository;
    QString entry;
    bool operator==(const RepositoryModelId &) const = default;
};

/** @brief Immutable revision and variant of a repository entry. */
struct ModelPackageId {
    RepositoryModelId model;
    QString revision;
    QString variant;
    bool operator==(const ModelPackageId &) const = default;
};

/** @brief Source of a positive or negative catalog claim. */
enum class ModelClaimSource { Unknown, NameHeuristic, ModelCard, RepositoryMetadata, FileMetadata };

struct ModelClaim {
    Support support = Support::Unknown;
    ModelClaimSource source = ModelClaimSource::Unknown;
};

enum class ModelArchitecture { Unknown, Dense, MixtureOfExperts };

struct ModelDownloadCount {
    quint64 count = 0;
    std::optional<unsigned> rolling_days;
    bool lifetime = false; ///< If false and rolling_days is absent, the period is unknown.
};

/** @brief Search result supplied by one repository. Capabilities are claims about the entry. */
struct RepositoryModel {
    enum class Access { Unknown, Public, Gated, Private };
    RepositoryModelId id;
    QString name;
    QString description;
    QString publisher;
    std::vector<OperationDescriptor> advertised_operations;
    ModelClaimSource advertised_operation_source = ModelClaimSource::Unknown;
    ModelClaimSource advertised_feature_source = ModelClaimSource::Unknown;
    ModelArchitecture architecture = ModelArchitecture::Unknown;
    ModelClaimSource architecture_source = ModelClaimSource::Unknown;
    Access access = Access::Unknown;
    ModelClaim uncensored;
    ModelClaim abliterated;
    std::optional<quint64> total_parameters;
    std::optional<quint64> active_parameters;
    std::optional<QDateTime> released;
    std::optional<QDateTime> created;
    std::optional<QDateTime> updated;
    std::optional<ModelDownloadCount> downloads;
    std::optional<quint64> lifetime_downloads;
    std::optional<quint64> likes;
    std::optional<double> trending_score;
    std::optional<QUrl> web_page;
};

/** @brief Component in a package. relative_path is a logical member name.
 *  role is a stable key interpreted by a runtime adapter, such as weights,
 *  projector, text-encoder, tokenizer, voice or config. Repeated roles retain
 *  manifest order. The installer validates all paths.
 */
struct ModelPackageFile {
    QString relative_path;
    QString role;
    std::optional<quint64> bytes;
};

/** @brief Format and components of a runnable package, independent of its source.
 *  Format and architecture keys are normalized by adapters. Neither grants
 *  permission to load the package. All listed components are required.
 */
struct ModelPackageLayout {
    QString format;
    QString architecture;
    QString quantization;
    std::vector<ModelPackageFile> files;
    enum class RuntimeRequirement { None, Unresolved, ExternalModification };
    RuntimeRequirement runtime_requirement = RuntimeRequirement::None;
    QString required_projector_type;
};

struct ModelPackage {
    ModelPackageId id;
    QString name;
    ModelPackageLayout layout;
};

struct RepositoryModelDetails {
    RepositoryModel model;
    std::vector<ModelPackage> packages;
    QString revision;
    struct FormatFile {
        QString format;
        QString relative_path;
        std::optional<quint64> bytes;
    };
    std::vector<FormatFile> other_format_files; ///< Repository metadata only, without an inferred package.
};

/** @brief Profile inventory entry. Backend file references stay in the store. */
struct InstalledModelPackage {
    enum class Origin { ExternalFile, RegisteredDirectory, ManagedDownload };
    InstalledPackageId id;
    QString name;
    Origin origin = Origin::ExternalFile;
    std::optional<ModelPackageId> source;
    ModelPackageLayout layout;
    bool available = false;
};

} // namespace gloriosus
