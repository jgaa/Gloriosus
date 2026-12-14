#pragma once

#include <gloriosus/content.h>
#include <gloriosus/provider.h>
#include <QCoroTask>
#include <stop_token>

namespace gloriosus {

struct ExternalAttachments {
    static constexpr qsizetype max_file_bytes = 4 * 1024 * 1024;
    static constexpr qsizetype max_request_bytes = 8 * 1024 * 1024;
    static constexpr qsizetype max_parts_per_prompt = 8;

    static bool supported(const ModelDescriptor &model, Modality type);
    static bool verified(const ModelDescriptor &model, Modality type);
    static bool present(const Message &message);
    static bool present(const std::vector<Message> &messages);
    static QCoro::Task<AttachmentContent> authorize(QUrl file, Modality type, ProviderConfig provider);
    static AttachmentContent authorizeClipboardImage(QByteArray png, const ProviderConfig &provider);
    static QCoro::Task<void> validateFiles(const std::vector<Message> &messages, std::stop_token stop = {});
    static void validateDestination(const AttachmentContent &attachment, const ProviderConfig &provider);
    static QByteArray read(const AttachmentContent &attachment, std::stop_token stop);
    static QJsonObject serialize(const AttachmentContent &attachment);
    static AttachmentContent restore(const QJsonObject &object);
};

} // namespace gloriosus
