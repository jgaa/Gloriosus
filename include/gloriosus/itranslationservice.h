#pragma once

#include "content.h"
#include <QCoroTask>
#include <QList>
#include <QUrl>
#include <stop_token>
#include <vector>

namespace gloriosus {

namespace translation {

struct Language {
    QString code;
    QString name;
};

/** @brief Languages offered by Translate, independent of the dictation catalog. */
const QList<Language> &languages();
/** @brief Current application locale's language code, if available. */
QString localeLanguage();

struct Model {
    ModelId id;
    QString name;
    QString provider;
    bool image;
    bool audio;
};

struct Request {
    ModelId model;
    QString from; ///< Empty means auto-detect.
    QString to;
    QString text;
    std::vector<AttachmentContent> attachments;
};

struct Result {
    QString text;
    QString detected_language; ///< Catalog code, or empty if unknown.
};

} // namespace translation

/** @brief Standalone, tool-free translation using the current input only. */
class ITranslationService {
public:
    virtual ~ITranslationService() = default;
    virtual QCoro::Task<std::vector<translation::Model>> models(std::optional<ModelId> selected = {},
        std::stop_token stop = {}) = 0;
    /** @brief Bind explicitly selected media to the chosen inference destination. */
    virtual QCoro::Task<AttachmentContent> authorizeFile(ModelId model, QUrl file, Modality type, std::stop_token stop) = 0;
    virtual QCoro::Task<AttachmentContent> authorizeClipboardImage(ModelId model, QByteArray png, std::stop_token stop) = 0;
    virtual QCoro::Task<translation::Result> translate(translation::Request request, std::stop_token stop) = 0;
};

} // namespace gloriosus
