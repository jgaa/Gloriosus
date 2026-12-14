#pragma once

#include <tools/network_proxy.h>

#include <QObject>

namespace gloriosus {

class ProxyModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool testing READ testing NOTIFY testingChanged)
    Q_PROPERTY(QString testStatus READ testStatus NOTIFY testStatusChanged)

public:
    explicit ProxyModel(tools::ProxySettings &settings);
    QCoro::Task<void> shutdown();

    bool testing() const { return testing_; }
    QString testStatus() const { return status_; }

    Q_INVOKABLE QVariantMap form(int scope, const QString &instance) const;
    Q_INVOKABLE QString save(int scope, const QString &instance, const QVariantMap &form);
    Q_INVOKABLE void test(int scope, const QString &instance, const QString &address);
    Q_INVOKABLE void cancelTest();

signals:
    void testingChanged();
    void testStatusChanged();

private:
    QCoro::Task<void> probe(tools::ProxyScope scope, QString instance, QUrl url);

    tools::ProxySettings &settings_;
    bool testing_ = false;
    QString status_;
    std::stop_source stop_;
    std::optional<QCoro::Task<void>> probe_;
};

} // namespace gloriosus
