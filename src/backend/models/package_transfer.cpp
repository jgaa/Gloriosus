#include "package_transfer.h"

#include "model_download.h"

#include <gloriosus/logging.h>
#include <gloriosus/pinnedmodels.h>

#include <QCoroNetworkReply>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QStorageInfo>

#include <filesystem>
#include <memory>
#include <stdexcept>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#endif

namespace gloriosus::packages {
namespace {

using State = ModelDownloadStatus::State;
using Policy = IModelRepository::DownloadPolicy;
constexpr qint64 chunk_size = 256 * 1024;
constexpr qint64 disk_reserve = 32 * 1024 * 1024;
constexpr qsizetype max_receipt = 512 * 1024;
constexpr qint64 max_file_size = 16LL * 1024 * 1024 * 1024 * 1024;

void require(bool condition, const char *error)
{
    if (!condition)
        throw TransferError(error);
}

void check_stop(std::stop_token stop)
{
    require(!stop.stop_requested(), "Model download stopped.");
}

void synchronize_directory(const QString &path)
{
#ifdef Q_OS_UNIX
    const auto fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    require(fd >= 0, "Cannot open the model directory for synchronization.");
    const auto synced = ::fsync(fd);
    ::close(fd);
    require(synced == 0, "Cannot synchronize the model directory.");
#else
    Q_UNUSED(path);
#endif
}

// The caller starts at the canonical profile directory. Check each segment
// before using it, including the final filename, to reject symlink traversal.
QString checked_path(const QString &base, const QString &member, bool directory, bool create)
{
    require(safePackageMember(member), "Invalid package path.");
    const auto parts = member.split(u'/');
    QString path = base;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        path = QDir(path).filePath(parts[i]);
        const QFileInfo info(path);
        const bool folder = directory || i + 1 < parts.size();
        require(!info.isSymLink() && (!info.exists() || (folder ? info.isDir() : info.isFile())),
            "Unsafe package destination.");
        if (folder && create && !info.exists()) {
            require(QDir().mkdir(path), "Cannot create a package directory.");
            synchronize_directory(info.absolutePath());
        }
    }
    return path;
}

QString store(const TransferPaths &paths, bool create)
{
    require(!paths.profile.isEmpty() && QFileInfo(paths.profile).isDir(), "Missing profile directory.");
    return checked_path(paths.profile, QFileInfo(paths.root).fileName(), true, create);
}

QString scratch(const TransferPaths &paths, bool create)
{
    return checked_path(store(paths, create), QStringLiteral("staging/") +
        paths.job.value.toString(QUuid::WithoutBraces), true, create);
}

QString promoted(const TransferPaths &paths, bool create)
{
    if (!paths.specialist_folder.isEmpty())
        return checked_path(paths.profile, paths.specialist_folder, true, create);
    const auto packages = checked_path(store(paths, create), QStringLiteral("installed"), true, create);
    return checked_path(packages, paths.job.value.toString(QUuid::WithoutBraces), true, false);
}

void validate(const ModelPackage &package, const std::vector<ArtifactDigests> &digests, bool pinned)
{
    const auto &layout = package.layout;
    require(!layout.format.isEmpty() && layout.format.size() <= 128 &&
        layout.architecture.size() <= 256 && layout.quantization.size() <= 128 &&
        package.name.size() <= 4096 && !layout.files.empty() && layout.files.size() <= 256 &&
        layout.files.size() == digests.size(), "Invalid download manifest.");
    QSet<QString> members;
    QSet<QString> directories;
    for (size_t i = 0; i < layout.files.size(); ++i) {
        const auto &file = layout.files[i];
        require(safePackageMember(file.relative_path) && !file.role.isEmpty() && file.role.size() <= 128 &&
            (!file.bytes || (*file.bytes > 0 && *file.bytes <= quint64(max_file_size))) &&
            (digests[i].sha256.isEmpty() || digests[i].sha256.size() == 32) &&
            (digests[i].git_blob_sha1.isEmpty() || digests[i].git_blob_sha1.size() == 20) &&
            (!pinned || (file.bytes && !digests[i].sha256.isEmpty())), "Invalid download component.");
        const auto name = file.relative_path.normalized(QString::NormalizationForm_C).toCaseFolded();
        require(!members.contains(name) && !directories.contains(name), "Conflicting package destinations.");
        members.insert(name);
        auto parent = name;
        while (parent.contains(u'/')) {
            parent.truncate(parent.lastIndexOf(u'/'));
            require(!members.contains(parent), "Conflicting package destinations.");
            directories.insert(parent);
        }
    }
}

QByteArray read_record(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.read(max_receipt + 1);
}

void write_record(const QString &path, const QByteArray &record)
{
    require(record.size() <= max_receipt, "Package checkpoint is too large.");
    QSaveFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(record) == record.size() && file.commit(),
        "Cannot save the package checkpoint.");
    synchronize_directory(QFileInfo(path).absolutePath());
}

void save_receipt(const QString &directory, const VerifiedTransfer &verified)
{
    const auto &package = verified.package;
    const auto &id = package.id;
    QJsonArray files;
    for (size_t i = 0; i < package.layout.files.size(); ++i) {
        const auto &file = package.layout.files[i];
        files.append(QJsonObject{{"member", file.relative_path}, {"role", file.role},
            {"bytes", QString::number(*file.bytes)},
            {"sha256", QString::fromLatin1(verified.digests[i].sha256.toHex())},
            {"git_blob_sha1", QString::fromLatin1(verified.digests[i].git_blob_sha1.toHex())}});
    }
    const QJsonObject receipt{{"repository", id.model.repository.value.toString(QUuid::WithoutBraces)},
        {"entry", id.model.entry}, {"revision", id.revision}, {"variant", id.variant},
        {"name", package.name}, {"format", package.layout.format},
        {"architecture", package.layout.architecture}, {"quantization", package.layout.quantization},
        {"files", files}};
    write_record(checked_path(directory, QStringLiteral("verified.json"), false, false),
        QJsonDocument(receipt).toJson(QJsonDocument::Compact));
}

bool verified_file(const QString &path, const ModelPackageFile &file, const ArtifactDigests &digests,
    std::stop_token stop)
{
    QFile input(path);
    const bool valid = verifyModelArtifact(input,
        {file.relative_path, {}, file.bytes ? qint64(*file.bytes) : -1, digests.sha256, digests.git_blob_sha1}, stop);
    check_stop(stop);
    return valid;
}

void atomic_rename(const QString &from, const QString &to)
{
    std::error_code error;
    std::filesystem::rename(std::filesystem::path(from.toStdU16String()),
        std::filesystem::path(to.toStdU16String()), error);
    if (error) {
        LFLOG_ERROR << "Package promotion failed, filesystem error " << error.value();
        throw TransferError{"Cannot move the verified model into its install folder."};
    }
    const auto target_parent = QFileInfo(to).absolutePath();
    const auto source_parent = QFileInfo(from).absolutePath();
    synchronize_directory(target_parent);
    if (source_parent != target_parent)
        synchronize_directory(source_parent);
}

QByteArray strong_etag(const QByteArray &tag)
{
    if (tag.size() < 3 || tag.size() > 256 || !tag.startsWith('"') || !tag.endsWith('"') ||
        std::ranges::any_of(tag, [](unsigned char ch) { return ch <= 32 || ch >= 127; }))
        return {};
    return tag;
}

bool same_origin(const QUrl &left, const QUrl &right)
{
    const auto fallback = [](const QUrl &url) { return url.scheme() == u"https" ? 443 : 80; };
    return left.scheme() == right.scheme() && left.host() == right.host() &&
        left.port(fallback(left)) == right.port(fallback(right));
}

enum class TransferResult { Complete, Restart };

QCoro::Task<TransferResult> receive(QNetworkAccessManager &network, const QUrl &initial,
    const Policy &policy, QFile &partial, const QString &identity_path, const QByteArray &identity,
    qint64 expected, qint64 capacity, const std::function<void(qint64)> &progress, std::stop_token stop)
{
    auto offset = partial.size();
    const auto checkpoint = read_record(identity_path);
    const auto etag = offset > 0 ? strong_etag(checkpoint.mid(identity.size())) : QByteArray{};
    if (offset > 0 && (etag.isEmpty() || !checkpoint.startsWith(identity))) {
        require(partial.resize(0), "Cannot reset an untrusted partial model.");
        QFile::remove(identity_path);
        offset = 0;
    }
    require(partial.seek(offset), "Cannot seek in the partial model.");
    LFLOG_DEBUG << "Model component transfer started at byte " << offset;
    QUrl target = initial;
    for (int hop = 0; hop <= 5; ++hop) {
        check_stop(stop);
        // Signed URLs can grant temporary access. Keep full URLs at trace level only.
        LFLOG_TRACE << "Model transfer hop=" << hop << " url=" << target.toEncoded().toStdString();
        const auto authorization = policy ? policy(initial, target)
            : ((target.scheme() == u"https" && same_origin(initial, target))
                ? std::optional<QByteArray>{QByteArray{}} : std::nullopt);
        const bool allowed = authorization.has_value() && target.isValid() && !target.host().isEmpty() &&
            target.userInfo().isEmpty() && !target.hasFragment() &&
            (target.scheme() == u"https" || (target.scheme() == u"http" &&
                (target.host() == u"127.0.0.1" || target.host() == u"::1")));
        if (!allowed) {
            LFLOG_ERROR << "Blocked model transfer hop=" << hop << " host=" << target.host().toStdString()
                        << " scheme=" << target.scheme().toStdString() << " port=" << target.port(443)
                        << " policyAccepted=" << authorization.has_value();
            throw TransferError{"The repository blocked the model transfer destination."};
        }
        LFLOG_DEBUG << "Model transfer hop=" << hop << " host=" << target.host().toStdString();

        QNetworkRequest request(target);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
        request.setTransferTimeout(30000);
        request.setRawHeader("Accept-Encoding", "identity");
        if (!authorization->isEmpty() && same_origin(initial, target))
            request.setRawHeader("Authorization", *authorization);
        if (offset > 0) {
            request.setRawHeader("Range", "bytes=" + QByteArray::number(offset) + '-');
            request.setRawHeader("If-Range", etag);
        }

        auto *reply = network.get(request);
        const std::unique_ptr<QNetworkReply, void (*)(QNetworkReply *)> cleanup(reply,
            [](QNetworkReply *value) { value->deleteLater(); });
        reply->setReadBufferSize(chunk_size);
        bool accepted = false;
        bool restart = false;
        std::exception_ptr error;
        qint64 received = offset;
        QElapsedTimer last_update;
        last_update.start();
        const auto drain = [&] {
            if (stop.stop_requested() || restart || error)
                return;
            try {
                if (!accepted) {
                    const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    if (status != 200 && status != 206 && status != 416)
                        return;
                    const auto current = strong_etag(reply->rawHeader("ETag"));
                    if (offset > 0 && (status != 206 || current != etag ||
                            reply->rawHeader("Content-Range") !=
                                "bytes " + QByteArray::number(offset) + '-' + QByteArray::number(expected - 1) +
                                    '/' + QByteArray::number(expected))) {
                        restart = true;
                        return;
                    }
                    require(offset > 0 || (status == 200 && !reply->hasRawHeader("Content-Range")),
                        "The model server sent an unexpected range.");
                    const auto encoding = reply->rawHeader("Content-Encoding").trimmed().toLower();
                    require(encoding.isEmpty() || encoding == "identity", "The model server compressed the artifact.");
                    bool has_length = false;
                    const auto length = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong(&has_length);
                    require(!has_length || (length >= 0 && length <= capacity - offset &&
                        (expected < 0 || length == expected - offset)), "The model server sent an unexpected size.");
                    if (offset == 0 && !identity.isEmpty() && !current.isEmpty())
                        write_record(identity_path, identity + current);
                    accepted = true;
                }
                while (reply->bytesAvailable() > 0 && !stop.stop_requested()) {
                    const auto data = reply->read(chunk_size);
                    require(!data.isEmpty() && data.size() <= capacity - received &&
                        (expected < 0 || data.size() <= expected - received), "The model exceeded its allowed size.");
                    require(partial.write(data) == data.size(), "Cannot write the model download.");
                    received += data.size();
                }
                if (last_update.elapsed() >= 100) {
                    progress(received);
                    last_update.restart();
                }
            } catch (...) {
                error = std::current_exception();
            }
        };
        const auto reader = QObject::connect(reply, &QIODevice::readyRead, reply, [&] {
            drain();
            if (restart || error)
                QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
        });
        const std::stop_callback cancel{stop, [reply] {
            QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
        }};
        co_await qCoro(reply).waitForFinished();
        QObject::disconnect(reader);
        check_stop(stop);
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        if (status >= 300 && status < 400 && !redirect.isEmpty()) {
            target = target.resolved(redirect);
            continue;
        }
        drain();
        if (error)
            std::rethrow_exception(error);
        if (restart) {
            LFLOG_DEBUG << "Restarting model component after a rejected range response, HTTP " << status;
            require(partial.resize(0), "Cannot restart the partial model file.");
            QFile::remove(identity_path);
            co_return TransferResult::Restart;
        }
        if (reply->error() != QNetworkReply::NoError || !accepted) {
            LFLOG_ERROR << "Model transfer failed, HTTP " << status << ", Qt Network " << int(reply->error());
            throw TransferError{"Model transfer interrupted. Retry to resume."};
        }
        require(received > 0 && (expected < 0 || received == expected), "The model download ended early.");
        progress(received);
        co_return TransferResult::Complete;
    }
    throw TransferError{"The model server sent too many redirects."};
}

} // namespace

bool safePackageMember(const QString &member)
{
    if (member.isEmpty() || member.size() > 1024 || QDir::isAbsolutePath(member))
        return false;
    return std::ranges::all_of(member.split(u'/'), [](const QString &part) {
        return !part.isEmpty() && part.size() <= 255 && !part.endsWith(u'.') && !part.endsWith(u' ') &&
            std::ranges::none_of(part, [](QChar ch) {
                return ch.unicode() < 32 || QStringView(u"\\:*?\"<>|").contains(ch);
            });
    });
}

QString installDirectory(const TransferPaths &paths)
{
    return QStringLiteral("installed/") + paths.job.value.toString(QUuid::WithoutBraces);
}

std::optional<PinnedTransfer> pinnedTransfer(const ModelPackageId &id)
{
    const auto artifact = [&]() -> std::optional<ModelArtifact> {
        for (const auto model : {WhisperModel::Small, WhisperModel::Medium, WhisperModel::Large}) {
            if (id == whisperPackage(model))
                return whisperWeights(model);
        }
        if (id == cleanupPackage(QStringLiteral("preset/s1-mini")))
            return ModelArtifact{QStringLiteral("s1-mini-q4_k_m.gguf"),
                QUrl(QStringLiteral("https://huggingface.co/superwhisper/s1-mini-GGUF/resolve/")
                    + id.revision + "/s1-mini-q4_k_m.gguf"), 484219808,
                QByteArray::fromHex("3b41ebe2502cbd03e811d5d16b022f5ab551eda58d62597d152f89535003c634")};
        if (id == cleanupPackage(QStringLiteral("preset/openwhispr")))
            return ModelArtifact{QStringLiteral("openwhispr-text-edit-2b-v1-Q4_K_M.gguf"),
                QUrl(QStringLiteral("https://huggingface.co/OpenWhispr/openwhispr-text-edit-2b-GGUF/resolve/")
                    + id.revision + "/openwhispr-text-edit-2b-v1-Q4_K_M.gguf"), 1274396960,
                QByteArray::fromHex("2e5df29a27a68d005b2fc32cc65c879f36b0f3cedf1d38f2e82bc838b6723f98")};
        return std::nullopt;
    }();
    if (!artifact)
        return std::nullopt;
    const bool whisper = id.model.entry == u"whisper";
    ModelPackageLayout layout{whisper ? QStringLiteral("whisper-ggml") : QStringLiteral("gguf"),
        whisper ? QStringLiteral("whisper") : QString{}, whisper ? QString{} : id.variant,
        {{artifact->filename, QStringLiteral("weights"), quint64(artifact->size)}}};
    return PinnedTransfer{{{id, artifact->filename, std::move(layout)}, {{artifact->url, artifact->sha256}}},
        whisper ? QStringLiteral("whisper") : QStringLiteral("cleanup-models")};
}

void validateDownloadAdmission(const QString &profile, const ModelDownloadManifest &manifest,
    const IModelRepository::DownloadPolicy &policy)
{
    std::vector<ArtifactDigests> digests;
    for (const auto &source : manifest.sources) {
        require(policy && policy(source.url, source.url).has_value(), "The artifact download destination is forbidden.");
        digests.push_back({source.sha256, source.git_blob_sha1});
    }
    validate(manifest.package, digests, false);
    quint64 total = 0;
    for (const auto &file : manifest.package.layout.files) {
        require(file.bytes.has_value(), "The model download size is unknown.");
        total += *file.bytes; // validate() bounds the number and size of components.
    }
    const QStorageInfo storage(profile);
    require(storage.isValid() && storage.isReady() && storage.bytesAvailable() >= disk_reserve &&
        quint64(storage.bytesAvailable() - disk_reserve) >= total, "There is not enough free disk space for the package.");
}

QCoro::Task<VerifiedTransfer> stagePackage(TransferPaths paths, ModelDownloadManifest manifest,
    Policy policy, TransferProgress progress, std::stop_token stop, bool existing_only)
{
    VerifiedTransfer result{std::move(manifest.package), {}, false};
    for (const auto &source : manifest.sources)
        result.digests.push_back({source.sha256, source.git_blob_sha1});
    validate(result.package, result.digests, !paths.specialist_folder.isEmpty());
    auto &files = result.package.layout.files;
    if (!paths.specialist_folder.isEmpty()) {
        require(files.size() == 1, "Invalid specialist package layout.");
        const auto destination = checked_path(promoted(paths, !existing_only), files[0].relative_path, false, false);
        if (QFileInfo::exists(destination)) {
            progress(State::Verifying, 0, files[0].bytes);
            if (verified_file(destination, files[0], result.digests[0], stop)) {
                result.promoted = true;
                co_return result;
            }
        }
    }

    require(!existing_only, "The existing Voice model did not match its pinned size or checksum.");
    const auto directory = scratch(paths, true);
    const auto payload = checked_path(directory, QStringLiteral("payload"), true, true);
    const auto parts = checked_path(directory, QStringLiteral("parts"), true, true);
    quint64 known_total = 0;
    bool all_sizes_known = true;
    quint64 received = 0;
    QNetworkAccessManager network;
    quint64 new_bytes = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        const auto &file = files[i];
        known_total += file.bytes.value_or(0);
        all_sizes_known &= file.bytes.has_value();
        if (file.bytes) {
            const QFileInfo completed(checked_path(payload, file.relative_path, false, false));
            const QFileInfo partial(checked_path(parts, QString::number(qulonglong(i)), false, false));
            const auto occupied = quint64(std::max(completed.size(), partial.size()));
            new_bytes += *file.bytes - std::min(*file.bytes, occupied);
        }
    }
    const QStorageInfo budget(directory);
    require(budget.isValid() && budget.isReady() && budget.bytesAvailable() >= disk_reserve &&
        quint64(budget.bytesAvailable() - disk_reserve) >= new_bytes,
        "There is not enough free disk space for the package.");
    const auto total = all_sizes_known ? std::optional{known_total} : std::nullopt;
    for (size_t i = 0; i < files.size(); ++i) {
        check_stop(stop);
        auto &file = files[i];
        const auto &source = manifest.sources[i];
        const auto final_file = checked_path(payload, file.relative_path, false, true);
        const auto index = QString::number(qulonglong(i));
        const auto partial_path = checked_path(parts, index, false, false);
        const auto identity_path = checked_path(parts, index + ".identity", false, false);
        const auto expected = file.bytes ? qint64(*file.bytes) : -1;
        const auto &digests = result.digests[i];
        const QByteArray identity = expected > 0 && !digests.empty()
            ? digests.sha256.toHex() + ':' + digests.git_blob_sha1.toHex() + ':' + QByteArray::number(expected)
                + ':' + file.relative_path.toUtf8().toBase64() + ':' + file.role.toUtf8().toBase64() + '\n'
            : QByteArray{};

        // An unpublished component must still agree with the newly resolved manifest.
        if (QFileInfo::exists(final_file)) {
            progress(State::Verifying, received, total);
            if (!identity.isEmpty() && verified_file(final_file, file, digests, stop)) {
                LFLOG_DEBUG << "Reusing verified model component, bytes=" << *file.bytes;
                received += *file.bytes;
                continue;
            }
            require(QFile::remove(final_file), "Cannot discard an obsolete package component.");
        }
        QFile partial(partial_path);
        require(partial.open(QIODevice::ReadWrite | QIODevice::Unbuffered), "Cannot open the partial download.");
        const auto resumable = [&] {
            const auto checkpoint = read_record(identity_path);
            return !identity.isEmpty() && checkpoint.startsWith(identity) &&
                !strong_etag(checkpoint.mid(identity.size())).isEmpty() && partial.size() > 0 &&
                partial.size() <= expected;
        };
        const auto discard_unsafe = qScopeGuard([&] {
            if (QFileInfo::exists(partial_path) && !resumable()) {
                partial.remove();
                QFile::remove(identity_path);
            }
        });
        if (!resumable()) {
            require(partial.resize(0), "Cannot discard an obsolete partial download.");
            QFile::remove(identity_path);
        }
        const QStorageInfo disk(directory);
        require(disk.isValid() && disk.isReady(), "Cannot check space for the model download.");
        const auto available = std::max<qint64>(0, disk.bytesAvailable() - disk_reserve);
        const auto capacity = partial.size() + std::min(max_file_size - partial.size(), available);
        require((expected >= 0 && expected <= capacity) || (expected < 0 && capacity > 0),
            "There is not enough free disk space for the model.");
        const auto update = [&](qint64 bytes) { progress(State::Downloading, received + quint64(bytes), total); };
        const auto same_size = expected >= 0 && partial.size() == expected;
        if (!same_size) {
            update(partial.size());
            const auto outcome = co_await receive(network, source.url, policy, partial, identity_path,
                identity, expected, capacity, update, stop);
            if (outcome == TransferResult::Restart) {
                update(0);
                const auto restarted_capacity = std::min(max_file_size,
                    std::max<qint64>(0, QStorageInfo(directory).bytesAvailable() - disk_reserve));
                co_await receive(network, source.url, policy, partial, identity_path, identity, expected,
                    restarted_capacity, update, stop);
            }
        }
        require(partial.flush(), "Cannot flush the model download.");
#ifdef Q_OS_UNIX
        require(::fsync(partial.handle()) == 0, "Cannot synchronize the model download.");
#endif
        progress(State::Verifying, received + quint64(partial.size()), total);
        const auto size = partial.size();
        require(size > 0, "The model server returned an empty file.");
        LFLOG_DEBUG << "Verifying model component, bytes=" << size << " expected=" << expected;
        const bool verified = verifyModelArtifact(partial, {file.relative_path, {}, expected, digests.sha256,
            digests.git_blob_sha1}, stop);
        check_stop(stop);
        partial.close();
        if (!verified) {
            QFile::remove(identity_path);
            QFile::remove(partial_path);
            throw TransferError{"The downloaded model did not match its size or checksum. Retry to download it again."};
        }
        file.bytes = quint64(size);
        received += quint64(size);
        atomic_rename(partial_path, final_file);
        QFile::remove(identity_path);
    }
    save_receipt(directory, result);
    co_return result;
}

std::optional<VerifiedTransfer> recoverPackage(const TransferPaths &paths, const ModelPackageId &id,
    std::stop_token stop)
{
    // Specialist artifacts can always be reconciled using their built-in pins.
    if (!paths.specialist_folder.isEmpty())
        return std::nullopt;
    const auto directory = promoted(paths, false);
    if (!QFileInfo(directory).isDir())
        return std::nullopt;
    const auto checkpoint = checked_path(scratch(paths, false), QStringLiteral("verified.json"), false, false);
    const auto data = read_record(checkpoint);
    require(data.size() <= max_receipt, "Invalid verified-package checkpoint.");
    const auto receipt = QJsonDocument::fromJson(data).object();
    require(QUuid{receipt.value("repository").toString()} == id.model.repository.value &&
        receipt.value("entry").toString() == id.model.entry &&
        receipt.value("revision").toString() == id.revision && receipt.value("variant").toString() == id.variant,
        "Missing or invalid verified-package checkpoint.");
    VerifiedTransfer result{{id, receipt.value("name").toString(), {receipt.value("format").toString(),
        receipt.value("architecture").toString(), receipt.value("quantization").toString(), {}}}, {}, true};
    for (const auto &value : receipt.value("files").toArray()) {
        const auto component = value.toObject();
        bool valid = false;
        const auto bytes = component.value("bytes").toString().toULongLong(&valid);
        require(valid, "Invalid verified-package size.");
        result.package.layout.files.push_back({component.value("member").toString(),
            component.value("role").toString(), bytes});
        const auto parse_hash = [&component](const char *key) {
            const auto encoded = component.value(QLatin1String(key)).toString().toLatin1();
            auto digest = QByteArray::fromHex(encoded);
            require(digest.toHex() == encoded, "Invalid verified-package checksum.");
            return digest;
        };
        result.digests.push_back({parse_hash("sha256"), parse_hash("git_blob_sha1")});
    }
    validate(result.package, result.digests, false);
    for (size_t i = 0; i < result.digests.size(); ++i) {
        const auto &file = result.package.layout.files[i];
        require(verified_file(checked_path(directory, file.relative_path, false, false), file,
            result.digests[i], stop), "A promoted package component failed verification.");
    }
    return result;
}

void promotePackage(const TransferPaths &paths, const VerifiedTransfer &verified)
{
    const auto target = promoted(paths, true);
    if (verified.promoted)
        return;
    const auto payload = checked_path(scratch(paths, false), QStringLiteral("payload"), true, false);
    for (const auto &file : verified.package.layout.files) {
        const auto source = checked_path(payload, file.relative_path, false, false);
        const QFileInfo info{source};
        require(info.isFile() && quint64(info.size()) == *file.bytes, "A verified model component changed before install.");
        if (!paths.specialist_folder.isEmpty())
            atomic_rename(source, checked_path(target, file.relative_path, false, true));
    }
    if (paths.specialist_folder.isEmpty()) {
        require(!QFileInfo::exists(target), "A package already occupies the install folder.");
        atomic_rename(payload, target);
    }
}

void removeInstalledFiles(const TransferPaths &paths, const ModelPackageLayout &layout)
{
    const auto base = promoted(paths, false);
    QStringList files;
    for (const auto &member : layout.files)
        files.append(checked_path(base, member.relative_path, false, false));

    // Remove only registered components. Other files in the folder belong to the user.
    for (const auto &file : files) {
        if (QFileInfo::exists(file))
            require(QFile::remove(file), "Cannot delete a downloaded model file.");
        if (paths.specialist_folder.isEmpty()) {
            auto parent = QFileInfo(file).absolutePath();
            while (parent != base && parent.startsWith(base + u'/') && QDir().rmdir(parent))
                parent = QFileInfo(parent).absolutePath();
        }
    }
    if (paths.specialist_folder.isEmpty())
        QDir().rmdir(base);
}

void discardStaging(const TransferPaths &paths)
{
    const auto directory = scratch(paths, false);
    if (QFileInfo::exists(directory) && !QDir(directory).removeRecursively())
        LFLOG_ERROR << "Could not remove a model download staging directory";
}

} // namespace gloriosus::packages
