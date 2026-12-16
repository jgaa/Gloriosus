#pragma once

#include <gloriosus/imodelrepository.h>

#include <functional>
#include <memory>

namespace gloriosus::repositories {

struct MetadataResponse {
    QByteArray body;
    QByteArray link;
    int status = 200;
};

/** Transport injection for offline fixtures. The live transport only accepts Hugging Face metadata URLs. */
IModelRepository::DownloadPolicy hugging_face_download_policy(QByteArray credential = {});

using MetadataRequest = std::function<QCoro::Task<MetadataResponse>(
    QUrl, QByteArray credential, std::stop_token)>;

[[nodiscard]] std::unique_ptr<IModelRepository> make_hugging_face_repository(
    QByteArray credential = {}, MetadataRequest request = {});

} // namespace gloriosus::repositories
