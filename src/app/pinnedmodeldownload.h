#pragma once

#include <gloriosus/imodelhub.h>

#include <QObject>
#include <QTimer>

namespace gloriosus {

class IEventSource;

/** Observes the selected built-in package. The profile service owns its job. */
class PinnedModelDownload final : public QObject {
    Q_OBJECT

public:
    PinnedModelDownload(IModelHub *hub, IEventSource *events);
    ~PinnedModelDownload() override;
    void watch(ModelPackageId package);
    void start();
    void cancel();
    QCoro::Task<void> shutdown();

    bool active() const;
    const std::optional<ModelDownloadStatus> &status() const { return status_; }
    const QString &error() const { return error_; }

signals:
    void changed();

private:
    QCoro::Task<void> refresh();
    void invalidate();

    IModelHub *hub_;
    QTimer timer_;
    ModelPackageId package_;
    std::optional<ModelDownloadStatus> status_;
    std::optional<QCoro::Task<void>> task_;
    QString error_;
    bool starting_ = false;
    bool enqueue_pending_ = false;
    bool cancel_pending_ = false;
    bool pending_ = false;
    bool closing_ = false;
};

} // namespace gloriosus
