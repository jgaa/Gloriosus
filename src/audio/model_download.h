#pragma once

#include <QObject>
#include <QThread>
#include <QUrl>

#include <functional>
#include <stop_token>

class QFile;

namespace gloriosus {

struct ModelArtifact {
    QString filename;
    QUrl url;
    qint64 size;
    QByteArray sha256;
};

bool verifyModelArtifact(QFile &file, const ModelArtifact &artifact, std::stop_token stop,
    const std::function<void(int)> &progress = {});

class ModelDownloadWorker;

/** One asynchronous transfer at a time, with file I/O and verification off the UI thread. */
class ModelDownload final : public QObject {
    Q_OBJECT

public:
    explicit ModelDownload(QObject *parent = nullptr);
    ~ModelDownload() override;

    bool start(QString directory, ModelArtifact weights);
    void cancel();
    bool active() const { return active_; }

signals:
    void progress(qint64 bytes, qint64 total); ///< A zero total indicates verification.
    void finished(bool installed, QString error);

private:
    QThread thread_;
    ModelDownloadWorker *worker_;
    std::stop_source stop_;
    bool active_ = false;
};

} // namespace gloriosus
