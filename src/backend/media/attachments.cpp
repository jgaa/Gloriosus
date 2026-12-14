#include "attachments.h"

#include <QCryptographicHash>
#include <QFile>
#include <QDateTime>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QCoroFuture>
#include <QtConcurrentRun>

#include <stdexcept>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace gloriosus {
namespace {

struct OpenFile {
    QFile file;
    QByteArray identity;

    explicit OpenFile(const QString &path)
    {
#ifdef Q_OS_UNIX
        const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0)
            throw std::invalid_argument{"The original attachment cannot be opened. Remove it or select the file again."};
        struct stat info{};
        if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) ||
            !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            throw std::invalid_argument{"The attachment must be a readable regular file."};
        }
        identity = QByteArray::number(qulonglong(info.st_dev)) + ':' + QByteArray::number(qulonglong(info.st_ino));
#else
        if (!QFileInfo(path).isFile() || QFileInfo(path).isSymLink())
            throw std::invalid_argument{"The attachment must be a readable regular file."};
        file.setFileName(path);
        if (!file.open(QIODevice::ReadOnly))
            throw std::invalid_argument{"The original attachment cannot be opened."};
        identity = QFileInfo(file).birthTime().toString(Qt::ISODateWithMs).toUtf8();
#endif
    }

    QByteArray read(std::stop_token stop)
    {
        const auto size = file.size();
        if (size <= 0 || size > ExternalAttachments::max_file_bytes)
            throw std::invalid_argument{"Each attachment must be nonempty and at most 4 MiB."};
        QByteArray bytes;
        bytes.reserve(size);
        while (!file.atEnd()) {
            if (stop.stop_requested())
                throw std::runtime_error{"Attachment reading was cancelled."};
            const auto buffer = file.read(qMin<qsizetype>(64 * 1024, ExternalAttachments::max_file_bytes + 1 - bytes.size()));
            if (buffer.isEmpty())
                break;
            bytes.append(buffer);
            if (bytes.size() > ExternalAttachments::max_file_bytes)
                throw std::invalid_argument{"The attachment exceeds 4 MiB."};
        }
        if (file.error() != QFileDevice::NoError || size != bytes.size() || file.size() != size)
            throw std::invalid_argument{"The attachment could not be read or changed while open. Select the file again."};
        return bytes;
    }
};

QByteArray destination(const ProviderConfig &provider)
{
    return QCryptographicHash::hash(provider.endpoint.toEncoded() + '\n' +
        provider.options.value("chat_path").toString("/v1/chat/completions").toUtf8(), QCryptographicHash::Sha256);
}

QString allowed_mime(Modality type, const QByteArray &bytes)
{
    const auto mime = QMimeDatabase{}.mimeTypeForData(bytes.left(64 * 1024)).name();
    if ((type == Modality::Image && (mime == "image/png" || mime == "image/jpeg" ||
            mime == "image/gif" || mime == "image/bmp" || mime == "image/x-ms-bmp")) ||
        (type == Modality::Audio && (mime == "audio/mpeg" || mime == "audio/x-wav" ||
            mime == "audio/wav" || mime == "audio/flac" || mime == "audio/x-flac")) ||
        (type == Modality::Video && (mime == "video/mp4" || mime == "video/webm")))
        return mime == "image/x-ms-bmp" ? QStringLiteral("image/bmp") : mime;
    throw std::invalid_argument{"This attachment's file format is unavailable for the selected media type."};
}

} // namespace

bool ExternalAttachments::supported(const ModelDescriptor &model, Modality type)
{
    const auto reported = model.metadata.value("native_inputs").toObject()
        .value(QString::number(int(type))).toObject().value("supported");
    if (!reported.toBool())
        return false;
    const auto generation = std::ranges::find(model.operations, Operation::Generate, &OperationDescriptor::operation);
    return generation != model.operations.end() && std::ranges::any_of(generation->combinations, [type](const auto &mode) {
        return std::ranges::find(mode.requiredInput, type) != mode.requiredInput.end() ||
            std::ranges::find(mode.optionalInput, type) != mode.optionalInput.end();
    });
}

bool ExternalAttachments::verified(const ModelDescriptor &model, Modality type)
{
    const auto observation = model.metadata.value("native_inputs").toObject()
        .value(QString::number(int(type))).toObject();
    const auto timestamp = observation.value("observed_at").toInteger();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    return !observation.value("provisional").toBool() && timestamp > 0 && timestamp <= now &&
        now - timestamp < 90'000 && supported(model, type);
}

bool ExternalAttachments::present(const Message &message)
{
    return std::ranges::any_of(message.content, [](const auto &part) {
        return std::holds_alternative<AttachmentContent>(part);
    });
}

bool ExternalAttachments::present(const std::vector<Message> &messages)
{
    return std::ranges::any_of(messages, [](const auto &message) { return present(message); });
}

QCoro::Task<AttachmentContent> ExternalAttachments::authorize(QUrl file, Modality type, ProviderConfig provider)
{
    if (!file.isLocalFile() || !file.host().isEmpty() || file.hasQuery() || file.hasFragment() ||
        provider.deployment != ProviderConfig::Deployment::LocalServer)
        throw std::invalid_argument{"Select a local file for the configured private inference provider."};
    auto path = file.toLocalFile();
    if (path.isEmpty() || path.size() > 4096 || path.contains(QChar::Null) || !QFileInfo(path).isAbsolute())
        throw std::invalid_argument{"The attachment path is invalid."};
    const auto future = QtConcurrent::run(
        [path = std::move(path), type, provider = std::move(provider)](QPromise<AttachmentContent> &result) {
            try {
                OpenFile open{path};
                const auto bytes = open.read({});
                AttachmentContent attachment;
                attachment.type_ = type;
                attachment.mime_ = allowed_mime(type, bytes);
                attachment.filename_ = QFileInfo(path).fileName();
                attachment.path_ = path;
                attachment.size_ = bytes.size();
                attachment.identity_ = open.identity;
                attachment.digest_ = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
                attachment.provider_ = provider.id;
                attachment.destination_ = destination(provider);
                result.addResult(std::move(attachment));
            } catch (...) {
                result.setException(std::current_exception());
            }
        });
    co_return co_await future;
}

AttachmentContent ExternalAttachments::authorizeClipboardImage(QByteArray png, const ProviderConfig &provider)
{
    if (png.isEmpty() || png.size() > max_file_bytes || provider.deployment != ProviderConfig::Deployment::LocalServer ||
        allowed_mime(Modality::Image, png) != QStringLiteral("image/png"))
        throw std::invalid_argument{"The clipboard image must be a PNG no larger than 4 MiB."};
    AttachmentContent attachment;
    attachment.type_ = Modality::Image;
    attachment.mime_ = QStringLiteral("image/png");
    attachment.filename_ = QStringLiteral("clipboard.png");
    attachment.size_ = png.size();
    attachment.bytes_ = std::move(png);
    attachment.provider_ = provider.id;
    attachment.destination_ = destination(provider);
    return attachment;
}

QCoro::Task<void> ExternalAttachments::validateFiles(const std::vector<Message> &messages, std::stop_token stop)
{
    std::vector<AttachmentContent> attachments;
    for (const auto &message : messages)
        for (const auto &part : message.content)
            if (const auto *attachment = std::get_if<AttachmentContent>(&part))
                attachments.push_back(*attachment);
    if (attachments.empty())
        co_return;
    const auto future = QtConcurrent::run([attachments = std::move(attachments), stop](QPromise<void> &result) {
        try {
            for (const auto &attachment : attachments)
                read(attachment, stop);
        } catch (...) {
            result.setException(std::current_exception());
        }
    });
    co_await future;
}

void ExternalAttachments::validateDestination(const AttachmentContent &attachment, const ProviderConfig &provider)
{
    if (provider.deployment != ProviderConfig::Deployment::LocalServer ||
        attachment.provider_ != provider.id || attachment.destination_ != destination(provider))
        throw std::invalid_argument{"An attachment was selected for a different inference destination. Remove it or select it again for this destination."};
}

QByteArray ExternalAttachments::read(const AttachmentContent &attachment, std::stop_token stop)
{
    if (stop.stop_requested())
        throw std::runtime_error{"Attachment reading was cancelled."};
    if (attachment.storage() == AttachmentStorage::Memory)
        return attachment.bytes_;
    OpenFile open{attachment.path_};
    if (open.identity != attachment.identity_ || open.file.size() != attachment.size_)
        throw std::invalid_argument{"An original attachment was replaced or changed. Select it again to send the current file."};
    const auto bytes = open.read(stop);
    if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) != attachment.digest_ ||
        allowed_mime(attachment.type_, bytes) != attachment.mime_)
        throw std::invalid_argument{"An original attachment was replaced or changed. Select it again to send the current file."};
    return bytes;
}

QJsonObject ExternalAttachments::serialize(const AttachmentContent &attachment)
{
    if (attachment.storage() != AttachmentStorage::ExternalFile)
        throw std::invalid_argument{"An in-memory attachment cannot be saved in conversation history."};
    return {{"storage", "external_file"}, {"type", int(attachment.type_)}, {"mime", attachment.mime_},
        {"filename", attachment.filename_}, {"path", attachment.path_}, {"size", attachment.size_},
        {"identity", QString::fromLatin1(attachment.identity_.toHex())},
        {"digest", QString::fromLatin1(attachment.digest_.toHex())},
        {"provider", attachment.provider_.value.toString(QUuid::WithoutBraces)},
        {"destination", QString::fromLatin1(attachment.destination_.toHex())}};
}

AttachmentContent ExternalAttachments::restore(const QJsonObject &object)
{
    AttachmentContent attachment;
    attachment.type_ = Modality(object.value("type").toInt(-1));
    attachment.mime_ = object.value("mime").toString();
    attachment.filename_ = object.value("filename").toString();
    attachment.path_ = object.value("path").toString();
    attachment.size_ = object.value("size").toInteger();
    attachment.identity_ = QByteArray::fromHex(object.value("identity").toString().toLatin1());
    attachment.digest_ = QByteArray::fromHex(object.value("digest").toString().toLatin1());
    attachment.provider_ = ProviderId{QUuid{object.value("provider").toString()}};
    attachment.destination_ = QByteArray::fromHex(object.value("destination").toString().toLatin1());
    if (object.value("storage") != "external_file" || !attachment.provider_.isValid() ||
        (attachment.type_ != Modality::Image && attachment.type_ != Modality::Audio && attachment.type_ != Modality::Video) ||
        attachment.size_ <= 0 || attachment.size_ > max_file_bytes || attachment.identity_.size() > 128 ||
        attachment.digest_.size() != 32 || attachment.destination_.size() != 32 ||
        attachment.filename_.isEmpty() || attachment.filename_.size() > 4096 ||
        attachment.path_.size() > 4096 || attachment.path_.contains(QChar::Null) || !QFileInfo(attachment.path_).isAbsolute())
        throw std::runtime_error{"Invalid stored attachment reference."};
    return attachment;
}

} // namespace gloriosus
