#pragma once

#include <gloriosus/modelsearch.h>

#include <QJsonObject>
#include <QMap>

namespace gloriosus::repositories::hugging_face {

[[nodiscard]] bool valid_entry(const QString &entry);
[[nodiscard]] bool valid_revision(const QString &revision);
[[nodiscard]] RepositoryModel read_model(const QJsonObject &object, ModelRepositoryId repository);
[[nodiscard]] bool matches(const RepositoryModel &model, const ModelSearchQuery &query);
[[nodiscard]] QString remote_pipeline(const std::vector<ModelCapabilityFilter> &capabilities);

struct ListingDetails {
    RepositoryModelDetails details;
    QMap<QString, QByteArray> digests;
    QMap<QString, QByteArray> git_blob_ids;
};

[[nodiscard]] ListingDetails read_details(const QJsonObject &object, const RepositoryModelId &id,
    const QString &expected_revision);

} // namespace gloriosus::repositories::hugging_face
