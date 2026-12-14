#pragma once

#include <gloriosus/iapprovalservice.h>
#include <gloriosus/ieventsource.h>

#include <QObject>
#include <QSet>
#include <QVariantList>

namespace gloriosus {

class ApprovalModel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList requests READ requests NOTIFY requestsChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)

public:
    ApprovalModel(IApprovalService &approvals, IEventSource &events);
    QCoro::Task<void> shutdown();

    QVariantList requests() const { return requests_; }
    bool busy() const { return busy_; }
    QString error() const { return error_; }

    Q_INVOKABLE QString nextChat();
    Q_INVOKABLE void presented(int sequence) const;
    Q_INVOKABLE void resolve(const QString &id, int decision, int scope);
    Q_INVOKABLE void resolveContent(const QString &id, int decision);
    Q_INVOKABLE void resetGrants();

signals:
    void requestsChanged();
    void busyChanged();
    void errorChanged();
    void grantsReset();

private:
    void refreshSoon();
    QCoro::Task<void> refresh();
    QCoro::Task<void> run(QCoro::Task<void> command, bool reset);
    void setError(QString error);

    IApprovalService &approvals_;
    QVariantList requests_;
    QSet<QString> visited_;
    QString error_;
    bool busy_ = false;
    bool stopped_ = false;
    bool refresh_queued_ = false;
    std::optional<QCoro::Task<void>> refresh_task_;
    std::optional<QCoro::Task<void>> command_;
};

} // namespace gloriosus
