#pragma once

#include <gloriosus/ieventsource.h>
#include <gloriosus/imcpservice.h>

#include <QObject>
#include <QVariantList>

namespace gloriosus {

class McpModel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList servers READ servers NOTIFY serversChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)

public:
    McpModel(IMcpService &service, IEventSource &events);
    QCoro::Task<void> shutdown();

    QVariantList servers() const { return servers_; }
    bool busy() const { return busy_; }
    QString error() const { return error_; }

    Q_INVOKABLE void save(const QVariantMap &form);
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void setServerEnabled(const QString &id, bool enabled);
    Q_INVOKABLE void setToolEnabled(const QString &id, const QString &name, bool enabled);
    Q_INVOKABLE void refresh(const QString &id);

signals:
    void serversChanged();
    void busyChanged();
    void errorChanged();
    void saved(const QString &id);

private:
    QCoro::Task<void> reload();
    QCoro::Task<void> run(QCoro::Task<void> task);
    QCoro::Task<void> saveForm(QVariantMap form);
    void queueReload();

    IMcpService &service_;
    QVariantList servers_;
    QString error_;
    QString saved_id_;
    bool busy_ = false;
    bool stopped_ = false;
    bool pending_ = false;
    std::stop_source stop_;
    std::optional<QCoro::Task<void>> command_;
    std::optional<QCoro::Task<void>> reload_;
};

} // namespace gloriosus
