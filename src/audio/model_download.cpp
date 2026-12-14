#include "model_download.h"

#include <gloriosus/logging.h>

#include <QCoroNetworkReply>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>

#include <memory>

namespace gloriosus {
namespace {
constexpr qint64 chunk_size = 256 * 1024;
}

bool verifyModelArtifact(QFile &file, const ModelArtifact &weights, std::stop_token stop,
    const std::function<void(int)> &progress)
{
    if ((!file.isOpen() && !file.open(QIODevice::ReadOnly)) || file.size() != weights.size || !file.seek(0))
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray block(1024 * 1024, Qt::Uninitialized);
    qint64 remaining = weights.size;
    int last_percent = 0;
    if (progress && !stop.stop_requested())
        progress(last_percent);
    while (remaining > 0 && !stop.stop_requested()) {
        const auto size = file.read(block.data(), std::min<qint64>(remaining, block.size()));
        if (size <= 0)
            return false;
        hash.addData(QByteArrayView(block.data(), size));
        remaining -= size;
        if (progress && !stop.stop_requested()) {
            const int percent = int(100 * (weights.size - remaining) / weights.size);
            if (percent > last_percent) {
                last_percent = percent;
                progress(percent);
            }
        }
    }
    return !stop.stop_requested() && hash.result() == weights.sha256 && file.seek(0);
}

class ModelDownloadWorker final : public QObject {
    Q_OBJECT
public:
    QCoro::Task<void> run(QString directory, ModelArtifact weights, std::stop_token stop)
    {
        running_ = true;
        const auto error = co_await download(std::move(directory), std::move(weights), stop);
        const auto stopped = stop.stop_requested();
        running_ = false;
        emit finished(error.isEmpty() && !stopped, stopped ? QString() : error);
        if (shutting_down_)
            QThread::currentThread()->quit();
    }

    void abort()
    {
        if (reply_)
            reply_->abort();
    }

    void shutdown()
    {
        shutting_down_ = true;
        if (running_)
            abort();
        else
            QThread::currentThread()->quit();
    }

signals:
    void progress(qint64 bytes, qint64 total);
    void finished(bool installed, QString error);

private:
    QCoro::Task<QString> download(QString directory, ModelArtifact weights, std::stop_token stop)
    {
        if (!QDir().mkpath(directory))
            co_return tr("Cannot create the model folder.");
        const auto destination = QDir(directory).filePath(weights.filename);
        QLockFile lock(destination + QStringLiteral(".lock"));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            co_return tr("The model folder is not writable or this model is in use by another download.");

        QFile installed(destination);
        if (installed.exists()) {
            emit progress(0, 0);
            if (verifyModelArtifact(installed, weights, stop))
                co_return QString();
            installed.close();
            if (stop.stop_requested())
                co_return QString();
            if (!installed.remove())
                co_return tr("Cannot replace the damaged model.");
        }

        QFile partial(destination + QStringLiteral(".part"));
        if (!partial.open(QIODevice::ReadWrite | QIODevice::Unbuffered))
            co_return tr("Cannot open the partial model file.");
        if (partial.size() > weights.size && !partial.resize(0))
            co_return tr("Cannot reset the partial model file.");
        const qint64 offset = partial.size();
        if (!partial.seek(offset))
            co_return tr("Cannot resume the partial model file.");
        if (offset < weights.size && !stop.stop_requested()) {
            const auto error = co_await transfer(partial, weights, offset, stop);
            if (!error.isEmpty())
                co_return error;
        }
        if (stop.stop_requested())
            co_return QString();
        if (!partial.flush())
            co_return tr("Cannot write the model to disk.");

        emit progress(0, 0);
        if (!verifyModelArtifact(partial, weights, stop)) {
            if (stop.stop_requested())
                co_return QString();
            partial.remove();
            LFLOG_ERROR << "Downloaded model failed SHA-256 verification";
            co_return tr("The downloaded model did not match its checksum. Please retry.");
        }
        partial.close();
        if (!partial.rename(destination))
            co_return tr("Cannot install the verified model.");
        LFLOG_DEBUG << "Installed verified model " << weights.filename.toStdString();
        co_return QString();
    }

    QCoro::Task<QString> transfer(QFile &partial, const ModelArtifact &weights, qint64 offset,
        std::stop_token stop)
    {
        if (!network_)
            network_ = new QNetworkAccessManager(this);
        QNetworkRequest request(weights.url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setMaximumRedirectsAllowed(5);
        request.setTransferTimeout(30000);
        request.setRawHeader("Accept-Encoding", "identity");
        if (offset > 0)
            request.setRawHeader("Range", "bytes=" + QByteArray::number(offset) + '-');

        LFLOG_DEBUG << "Downloading model from byte " << offset;
        emit progress(offset, weights.size);
        auto *reply = reply_ = network_->get(request);
        const std::unique_ptr<QNetworkReply, void (*)(QNetworkReply *)> cleanup(reply,
            [](QNetworkReply *request) { request->deleteLater(); });
        reply->setReadBufferSize(chunk_size);
        qint64 received = offset;
        bool accepted = false;
        QString error;
        QElapsedTimer last_update;
        last_update.start();
        const auto drain = [&] {
            if (stop.stop_requested() || !error.isEmpty())
                return;
            if (!accepted) {
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (status != 200 && status != 206)
                    return;
                if (status == 206) {
                    const auto range = "bytes " + QByteArray::number(offset) + '-'
                        + QByteArray::number(weights.size - 1) + '/' + QByteArray::number(weights.size);
                    if (reply->rawHeader("Content-Range") != range) {
                        error = tr("The model server sent an invalid resume range.");
                        return;
                    }
                } else if (offset > 0) {
                    if (!partial.resize(0) || !partial.seek(0)) {
                        error = tr("Cannot restart the partial model download.");
                        return;
                    }
                    received = 0;
                    emit progress(received, weights.size);
                }
                accepted = true;
            }
            while (reply->bytesAvailable() > 0 && !stop.stop_requested()) {
                const auto block = reply->read(chunk_size);
                if (block.isEmpty() || block.size() > weights.size - received) {
                    error = tr("The model server sent an unexpected file size.");
                    return;
                }
                if (partial.write(block) != block.size()) {
                    error = tr("Cannot write the model download. Check free disk space.");
                    // Keep the contiguous prefix so the next attempt can resume.
                    return;
                }
                received += block.size();
            }
            if (last_update.elapsed() >= 100) {
                emit progress(received, weights.size);
                last_update.restart();
            }
        };
        const auto ready_read = connect(reply, &QIODevice::readyRead, this, [&] {
            drain();
            if (!error.isEmpty())
                QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
        });
        co_await qCoro(reply).waitForFinished();
        disconnect(ready_read);
        reply_ = nullptr;
        if (stop.stop_requested())
            co_return QString();
        drain();
        if (!error.isEmpty())
            co_return error;
        if (reply->error() != QNetworkReply::NoError || !accepted) {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            LFLOG_ERROR << "Model download failed: HTTP " << status << ", Qt Network " << int(reply->error());
            if (status >= 400)
                co_return tr("The model server returned HTTP %1. Retry to resume.").arg(status);
            co_return tr("Model download interrupted (network error %1). Retry to resume.").arg(int(reply->error()));
        }
        if (received != weights.size)
            co_return tr("The model download ended early. Retry to resume.");
        co_return QString();
    }

    QNetworkAccessManager *network_ = nullptr;
    QNetworkReply *reply_ = nullptr;
    bool running_ = false;
    bool shutting_down_ = false;
};

ModelDownload::ModelDownload(QObject *parent) : QObject(parent), worker_(new ModelDownloadWorker)
{
    worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    connect(worker_, &ModelDownloadWorker::progress, this, &ModelDownload::progress);
    connect(worker_, &ModelDownloadWorker::finished, this, [this](bool installed, const QString &error) {
        active_ = false;
        emit finished(installed, error);
    });
    thread_.start();
}

ModelDownload::~ModelDownload()
{
    stop_.request_stop();
    QMetaObject::invokeMethod(worker_, &ModelDownloadWorker::shutdown, Qt::QueuedConnection);
    thread_.wait();
}

bool ModelDownload::start(QString directory, ModelArtifact weights)
{
    if (active_)
        return false;
    stop_ = std::stop_source{};
    active_ = true;
    QMetaObject::invokeMethod(worker_,
        [worker = worker_, directory = std::move(directory), weights = std::move(weights), stop = stop_.get_token()]() mutable {
            worker->run(std::move(directory), std::move(weights), stop);
        }, Qt::QueuedConnection);
    return true;
}

void ModelDownload::cancel()
{
    if (active_) {
        stop_.request_stop();
        QMetaObject::invokeMethod(worker_, &ModelDownloadWorker::abort, Qt::QueuedConnection);
    }
}

} // namespace gloriosus

#include "model_download.moc"
