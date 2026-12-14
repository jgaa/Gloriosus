#pragma once

#include "model_download.h"
#include "media/transcript_cleanup.h"

#include <QFileSystemWatcher>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <optional>

class QSettings;

namespace gloriosus {

class IEventSource;

struct TranscriptCleanupSelection {
    ModelId model;
    TranscriptCleanupPrompt prompt = TranscriptCleanupPrompt::General;
};

/** Profile preference and managed installs for the Transcript formatting model. */
class TranscriptCleanupSettings final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("The application owns the Transcript cleanup settings")
    Q_PROPERTY(QVariantList models READ models NOTIFY changed)
    Q_PROPERTY(QString selected READ selected WRITE setSelected NOTIFY changed)
    Q_PROPERTY(bool presetSelected READ presetSelected NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool downloadAvailable READ downloadAvailable NOTIFY changed)
    Q_PROPERTY(bool downloading READ downloading NOTIFY changed)
    Q_PROPERTY(bool registering READ registering NOTIFY changed)
    Q_PROPERTY(double downloadProgress READ downloadProgress NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)

public:
    TranscriptCleanupSettings(TranscriptCleanup &service, IEventSource &events, QSettings &settings,
        QString directory);
    QCoro::Task<void> shutdown();

    QVariantList models() const;
    QString selected() const;
    void setSelected(const QString &key);
    bool presetSelected() const;
    bool ready() const { return selection().has_value(); }
    bool downloadAvailable() const;
    bool downloading() const { return download_.active(); }
    bool registering() const { return registering_; }
    double downloadProgress() const { return progress_; }
    QString status() const;
    QString error() const { return error_; }
    std::optional<TranscriptCleanupSelection> selection() const;
    Q_INVOKABLE void downloadSelected();
    Q_INVOKABLE void cancelDownload();
    Q_INVOKABLE void refreshModels();

signals:
    void changed();

private:
    QCoro::Task<void> refresh();
    QCoro::Task<void> registerDownloaded(QString key);
    void downloadFinished(bool installed, QString error);

    TranscriptCleanup &service_;
    QSettings &settings_;
    QString directory_;
    ModelDownload download_;
    QTimer refresh_timer_;
    QFileSystemWatcher file_watcher_;
    TranscriptCleanupCatalog catalog_;
    QSet<QString> installed_;
    std::optional<QCoro::Task<void>> refresh_task_;
    std::optional<QCoro::Task<void>> install_task_;
    std::stop_source install_stop_;
    QString transfer_;
    QString error_;
    double progress_ = 0;
    bool refreshing_ = false;
    bool registering_ = false;
    bool refresh_pending_ = false;
    bool closing_ = false;
};

} // namespace gloriosus
