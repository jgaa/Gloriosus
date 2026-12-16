#pragma once

#include <gloriosus/modelsearch.h>

#include <QJsonObject>
#include <QMap>

namespace gloriosus::repositories::hugging_face {

[[nodiscard]] bool valid_artifact_path(const QString &path);
[[nodiscard]] bool valid_entry(const QString &entry);
[[nodiscard]] bool valid_revision(const QString &revision);
[[nodiscard]] RepositoryModel read_model(const QJsonObject &object, ModelRepositoryId repository);
[[nodiscard]] bool matches(const RepositoryModel &model, const ModelSearchQuery &query);
[[nodiscard]] QString remote_pipeline(const std::vector<ModelCapabilityFilter> &capabilities);

[[nodiscard]] bool accepts_prefix_response(int status, const QByteArray &range, const QByteArray &encoding,
    quint64 declared_size, quint64 requested_size, quint64 content_length, bool small_document);

struct CardFacts {
    ModelPackageLayout::RuntimeRequirement requirement = ModelPackageLayout::RuntimeRequirement::None;
    QString projector_type;
    bool optional_projector = false;
};

[[nodiscard]] CardFacts read_card_facts(const QByteArray &data, bool has_modification_files);

struct ListingDetails {
    RepositoryModelDetails details;
    QMap<QString, QByteArray> digests;
    QMap<QString, QByteArray> git_blob_ids;
    std::optional<ModelPackageFile> card;
    bool runtime_modification_files = false;
    bool card_complete = true;
};

[[nodiscard]] ListingDetails read_details(const QJsonObject &object, const RepositoryModelId &id,
    const QString &expected_revision);

} // namespace gloriosus::repositories::hugging_face
