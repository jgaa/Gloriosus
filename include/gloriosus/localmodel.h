#pragma once

#include "gloriosus.h"

#include <QJsonObject>
#include <chrono>
#include <optional>

namespace gloriosus {

using ResidencyGroupId = Id<struct ResidencyGroupTag>;

/** @brief Provider-local residency policy, independent of catalog display groups and task roles. */
struct ResidencyGroup {
    ResidencyGroupId id;
    ProviderId provider;
    QString name;
    QString description;
    int max_loaded_models = 1; ///< Positive. Includes reservations for loads in progress.
    std::optional<std::chrono::seconds> idle_timeout; ///< Absent keeps idle models until displaced.
    QJsonObject load_defaults; ///< Validated local loading options only.
};

/** @brief One catalog model and its local files. Paths stay inside the backend. */
struct LocalModelConfig {
    enum class Origin { ExternalFile, RegisteredDirectory, ManagedDownload };
    ModelId id;
    ResidencyGroupId residency_group;
    QStringList files; ///< Ordered GGUF shards, starting with the primary file.
    std::optional<QString> projector;
    QJsonObject load_overrides;
    bool preload = false; ///< Best effort at startup. Never displace a requested model.
    Origin origin = Origin::ExternalFile;
    QString directory; ///< Source directory for a discovered registration.
    bool available = false;
};

} // namespace gloriosus
