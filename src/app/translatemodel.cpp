#include "translatemodel.h"

#include <gloriosus/ieventsource.h>
#include <QBuffer>
#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QLocale>
#include <QMimeDatabase>
#include <QMimeData>
#include <QSettings>
#include <QCoroFuture>
#include <QtConcurrentRun>
#include <iterator>
#include <utility>

namespace gloriosus {
namespace {

constexpr auto model_preference = "translate/model";
constexpr auto languages_preference = "translate/languages";
constexpr qsizetype max_attachments = 8;
constexpr qsizetype max_clipboard_bytes = 4 * 1024 * 1024;
constexpr qint64 max_clipboard_pixels = 16 * 1024 * 1024;

QString key(const ModelId &id)
{
    return id.provider.value.toString(QUuid::WithoutBraces) + u'/' + id.model;
}

QString label(const translation::Model &model)
{
    return TranslateModel::tr("%1 · %2").arg(model.name, model.provider);
}

std::optional<ModelId> model_id(const QString &key)
{
    const auto slash = key.indexOf(u'/');
    if (slash < 0)
        return std::nullopt;
    const ProviderId provider{QUuid::fromString(key.first(slash))};
    if (!provider.isValid() || slash + 1 == key.size())
        return std::nullopt;
    return ModelId{provider, key.sliced(slash + 1)};
}

} // namespace

TranslateModel::TranslateModel(ITranslationService &service, IEventSource &events, QSettings &settings)
    : service_{service}, settings_{settings}
{
    refresh_timer_.setSingleShot(true);
    connect(&refresh_timer_, &QTimer::timeout, this, [this] {
        if (!refreshing_)
            refresh_task_ = refresh();
    });
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        const auto &payload = event.payload;
        if (!closing_ && (std::holds_alternative<BackendEvent::ProvidersChanged>(payload) ||
            std::holds_alternative<BackendEvent::ModelsChanged>(payload) ||
            std::holds_alternative<BackendEvent::ModelAvailabilityChanged>(payload))) {
            models_dirty_ = true;
            refresh_timer_.start();
        }
    });
    refresh_timer_.start();
}

QCoro::Task<void> TranslateModel::refresh()
{
    refreshing_ = true;
    while (!closing_ && std::exchange(models_dirty_, false)) {
        try {
            models_ = co_await service_.models(model_id(modelKey()), refresh_stop_.get_token());
            emit modelsChanged();
            emit modelChanged();
        } catch (const std::exception &) {
            models_.clear();
            emit modelsChanged();
            emit modelChanged();
            setError(tr("Could not load translation models."));
        }
    }
    refreshing_ = false;
}

QCoro::Task<void> TranslateModel::shutdown()
{
    closing_ = true;
    refresh_timer_.stop();
    refresh_stop_.request_stop();
    cancel();
    if (task_)
        co_await *task_;
    if (refresh_task_)
        co_await *refresh_task_;
}

QVariantList TranslateModel::models() const
{
    QVariantList rows;
    for (const auto &model : models_)
        rows.append(QVariantMap{{"key", key(model.id)}, {"label", label(model)}});
    return rows;
}

QString TranslateModel::modelKey() const { return settings_.value(model_preference).toString(); }

const translation::Model *TranslateModel::selectedModel() const
{
    const auto selected = modelKey();
    const auto found = std::ranges::find(models_, selected, [](const auto &model) { return key(model.id); });
    return found == models_.end() ? nullptr : &*found;
}

void TranslateModel::setModelKey(const QString &value)
{
    if (busy() || value == modelKey() || (!value.isEmpty() && std::ranges::none_of(models_, [&](const auto &model) {
            return key(model.id) == value;
        })))
        return;
    settings_.setValue(model_preference, value);
    resetResult();
    emit modelChanged();
    models_dirty_ = true;
    refresh_timer_.start();
}

QString TranslateModel::modelLabel() const
{
    const auto *model = selectedModel();
    return model ? label(*model) : QString{};
}

bool TranslateModel::imageInput() const
{
    const auto *model = selectedModel();
    return model && model->image;
}

bool TranslateModel::audioInput() const
{
    const auto *model = selectedModel();
    return model && model->audio;
}

QStringList TranslateModel::languageCodes() const
{
    const auto defaults = QStringList{"en", "de", "es", "zh", "ar", "fr", "hi", "ja", "pt", "ru", translation::localeLanguage()};
    const auto configured = settings_.value(languages_preference, defaults).toStringList();
    QStringList result;
    for (const auto &language : translation::languages())
        if (configured.contains(language.code))
            result.append(language.code);
    return result.isEmpty() ? QStringList{QStringLiteral("en")} : result;
}

void TranslateModel::setLanguageCodes(const QStringList &codes)
{
    QStringList accepted;
    for (const auto &language : translation::languages())
        if (codes.contains(language.code))
            accepted.append(language.code);
    if (accepted.isEmpty())
        return;
    settings_.setValue(languages_preference, accepted);
    emit languagesChanged();
}

QString TranslateModel::preferredTarget() const
{
    const auto codes = languageCodes();
    const auto local = translation::localeLanguage();
    return codes.contains(local) ? local : codes.contains("en") ? QStringLiteral("en") : codes.first();
}

QString TranslateModel::languageName(const QString &code) const
{
    const auto &catalog = translation::languages();
    const auto found = std::ranges::find(catalog, code, &translation::Language::code);
    if (found != catalog.end())
        return found->name;
    const auto language = QLocale::codeToLanguage(code);
    return language == QLocale::AnyLanguage ? QString{} : QLocale::languageToString(language);
}

QVariantList TranslateModel::languageRows(bool enabled_only) const
{
    const auto enabled = languageCodes();
    QVariantList result;
    for (const auto &language : translation::languages())
        if (!enabled_only || enabled.contains(language.code))
            result.append(QVariantMap{{"code", language.code}, {"name", language.name}});
    return result;
}

QVariantList TranslateModel::languages() const { return languageRows(false); }
QVariantList TranslateModel::enabledLanguages() const { return languageRows(true); }

QStringList TranslateModel::attachments() const
{
    QStringList names;
    for (const auto &item : attachments_)
        names.append(item.filename());
    return names;
}

void TranslateModel::addFiles(const QList<QUrl> &files)
{
    const auto *model = selectedModel();
    if (busy() || closing_ || !model || (!model->image && !model->audio) || files.isEmpty())
        return;
    if (files.size() + std::ssize(attachments_) > max_attachments) {
        setError(tr("Add up to eight attachments."));
        return;
    }
    const auto id = model->id;
    stop_ = std::stop_source{};
    setBusy(true);
    task_ = attach(id, files, {});
}

bool TranslateModel::pasteImage()
{
    const auto *model = selectedModel();
    const auto *clipboard = QGuiApplication::clipboard();
    if (busy() || closing_ || !model || !model->image || !clipboard->mimeData() || !clipboard->mimeData()->hasImage())
        return false;
    if (std::ssize(attachments_) >= max_attachments) {
        setError(tr("Add up to eight attachments."));
        return true;
    }
    auto image = clipboard->image();
    if (image.isNull() || qint64(image.width()) * image.height() > max_clipboard_pixels) {
        setError(tr("The clipboard image is unreadable or too large."));
        return true;
    }
    const auto id = model->id;
    stop_ = std::stop_source{};
    setBusy(true);
    task_ = attach(id, {}, std::move(image));
    return true;
}

QCoro::Task<void> TranslateModel::attach(ModelId model, QList<QUrl> files, QImage clipboard)
{
    try {
        std::vector<AttachmentContent> selected;
        if (!clipboard.isNull()) {
            const auto future = QtConcurrent::run([image = std::move(clipboard)] {
                QByteArray bytes;
                QBuffer buffer(&bytes);
                buffer.open(QIODevice::WriteOnly);
                if (!image.save(&buffer, "PNG") || bytes.size() > max_clipboard_bytes)
                    return QByteArray{};
                return bytes;
            });
            auto png = co_await future;
            if (png.isEmpty())
                throw std::invalid_argument{"The clipboard image must fit within 4 MiB as a PNG."};
            if (!closing_)
                selected.push_back(co_await service_.authorizeClipboardImage(model, std::move(png), stop_.get_token()));
        }
        for (const auto &url : files) {
            if (closing_)
                break;
            const auto mime = QMimeDatabase{}.mimeTypeForFile(url.toLocalFile(), QMimeDatabase::MatchExtension).name();
            if (!url.isLocalFile() || (!mime.startsWith(u"image/") && !mime.startsWith(u"audio/")))
                throw std::invalid_argument{"Drop local image or audio files supported by the selected model."};
            const auto type = mime.startsWith(u"image/") ? Modality::Image : Modality::Audio;
            selected.push_back(co_await service_.authorizeFile(model, url, type, stop_.get_token()));
        }
        if (!closing_) {
            attachments_.insert(attachments_.end(), std::make_move_iterator(selected.begin()), std::make_move_iterator(selected.end()));
            resetResult();
            emit attachmentsChanged();
        }
    } catch (const std::exception &error) {
        if (!closing_)
            setError(QString::fromUtf8(error.what()));
    }
    setBusy(false);
}

void TranslateModel::removeAttachment(int index)
{
    if (busy() || index < 0 || index >= std::ssize(attachments_))
        return;
    attachments_.erase(attachments_.begin() + index);
    resetResult();
    emit attachmentsChanged();
}

void TranslateModel::start(const QString &text, const QString &from, const QString &to)
{
    const auto *model = selectedModel();
    const auto codes = languageCodes();
    if (busy() || closing_ || !model || !codes.contains(to) || (!from.isEmpty() && !codes.contains(from)) ||
        (text.trimmed().isEmpty() && attachments_.empty()))
        return;
    translation::Request request{model->id, from, to, text, attachments_};
    stop_ = std::stop_source{};
    resetResult();
    setBusy(true, true);
    task_ = runTranslation(std::move(request));
}

QCoro::Task<void> TranslateModel::runTranslation(translation::Request request)
{
    try {
        auto reply = co_await service_.translate(std::move(request), stop_.get_token());
        if (!stop_.stop_requested() && !closing_) {
            result_ = std::move(reply);
            emit resultChanged();
        }
    } catch (const std::exception &error) {
        if (!stop_.stop_requested() && !closing_)
            setError(QString::fromUtf8(error.what()));
    }
    setBusy(false);
}

void TranslateModel::cancel() { stop_.request_stop(); }

void TranslateModel::resetResult()
{
    if (!result_.text.isEmpty()) {
        result_ = {};
        emit resultChanged();
    }
    setError({});
}

void TranslateModel::clear()
{
    if (busy())
        return;
    attachments_.clear();
    resetResult();
    emit attachmentsChanged();
}

void TranslateModel::copyText(const QString &text) { QGuiApplication::clipboard()->setText(text); }

void TranslateModel::setError(QString error)
{
    if (error_ == error)
        return;
    error_ = std::move(error);
    emit errorChanged();
}

void TranslateModel::setBusy(bool busy, bool translating)
{
    busy_ = busy;
    translating_ = translating;
    emit busyChanged();
}

} // namespace gloriosus
