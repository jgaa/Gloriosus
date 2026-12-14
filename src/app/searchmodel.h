#pragma once

#include <QObject>
#include <QVariantList>
#include <QCoroTask>

#include <optional>
#include <stop_token>

namespace gloriosus::tools { class SearchSources; class ProxySettings; }

namespace gloriosus {

class SearchModel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList sources READ sources NOTIFY changed FINAL)
    Q_PROPERTY(QVariantList types READ types CONSTANT FINAL)
    Q_PROPERTY(QString defaultId READ defaultId NOTIFY changed FINAL)
    Q_PROPERTY(QStringList fallbackIds READ fallbackIds NOTIFY changed FINAL)
    Q_PROPERTY(QString plainHttpHost READ plainHttpHost NOTIFY changed FINAL)
    Q_PROPERTY(bool testing READ testing NOTIFY testChanged FINAL)
    Q_PROPERTY(QString testStatus READ testStatus NOTIFY testChanged FINAL)

public:
    SearchModel(tools::SearchSources &sources, tools::ProxySettings &proxies)
        : sources_{sources}, proxies_{proxies} {}
    QVariantList sources() const;
    QVariantList types() const;
    QString defaultId() const;
    QStringList fallbackIds() const;
    QString plainHttpHost() const;
    Q_INVOKABLE QString setPlainHttpHost(const QString &host);
    bool testing() const { return testing_; }
    QString testStatus() const { return status_; }

    Q_INVOKABLE QVariantMap form(const QString &id) const;
    Q_INVOKABLE QVariantMap save(const QString &id, const QVariantMap &form, const QString &credential, bool clear);
    Q_INVOKABLE QString setEnabled(const QString &id, bool enabled);
    Q_INVOKABLE QString select(const QString &id, const QStringList &fallback);
    Q_INVOKABLE QString remove(const QString &id);
    Q_INVOKABLE void test(const QString &id);
    Q_INVOKABLE void cancelTest() { stop_.request_stop(); }
    QCoro::Task<void> shutdown();

signals:
    void changed();
    void testChanged();

private:
    QCoro::Task<void> probe(QString id);
    tools::SearchSources &sources_;
    tools::ProxySettings &proxies_;
    bool testing_ = false;
    QString status_;
    std::stop_source stop_;
    std::optional<QCoro::Task<void>> task_;
};

} // namespace gloriosus
