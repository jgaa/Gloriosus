#pragma once

#include <gloriosus/executioncontext.h>
#include <gloriosus/tools.h>

#include <QCoroTask>
#include <QNetworkProxy>
#include <QSettings>
#include <QUrl>

#include <functional>

namespace gloriosus::tools {

enum class ProxyScope { Global, Search, Fetch, SearchInstance };
enum class ProxyMode { Inherit, System, Direct, Http, Socks5 };

struct ProxyPreference {
    ProxyMode mode = ProxyMode::Inherit;
    QString host;
    int port = 0;
    bool remote_dns = true;
    QString username;
    QString password;
    QString revision;
};

struct ProxyRoute {
    QNetworkProxy proxy;
    NetworkRoute kind = NetworkRoute::Direct;
    bool remote_dns = false;
    QString description; ///< Safe for approval UI. No credentials.
    QString binding;     ///< Opaque route and configuration identity.
};

class ProxySettings {
public:
    using SystemDiscovery = std::function<QList<QNetworkProxy>(const QNetworkProxyQuery &)>;

    explicit ProxySettings(const QString &path, SystemDiscovery discovery = {});
    QVariantMap form(ProxyScope scope, const QString &instance) const;
    void save(ProxyScope scope, const QString &instance, ProxyPreference preference,
              bool clear_credentials);
    QCoro::Task<ProxyRoute> resolve(ProxyScope scope, QString instance, QUrl url,
                                    ExecutionContext context) const;

private:
    ProxyPreference read(ProxyScope scope, const QString &instance) const;
    QList<ProxyPreference> preferences(ProxyScope scope, const QString &instance) const;

    mutable QSettings settings_;
    SystemDiscovery discovery_;
};

QCoro::Task<ProxyRoute> systemProxyRoute(QUrl url, ExecutionContext context);
void requireActive(ExecutionContext context);

} // namespace gloriosus::tools
