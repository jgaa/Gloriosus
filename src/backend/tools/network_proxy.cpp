#include "network_proxy.h"

#include <QCoreApplication>
#include <QFile>
#include <QFutureWatcher>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QPromise>
#include <QRegularExpression>
#include <QThreadPool>
#include <QTimer>
#include <QUuid>
#include <QCoroTimer>

#include <stdexcept>

namespace gloriosus::tools {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

QString key(ProxyScope scope, const QString &instance)
{
    switch (scope) {
    case ProxyScope::Global: return QStringLiteral("global");
    case ProxyScope::Search: return QStringLiteral("search");
    case ProxyScope::Fetch: return QStringLiteral("fetch");
    case ProxyScope::SearchInstance: {
        static const QRegularExpression id{QStringLiteral(R"(\A[a-z0-9][a-z0-9_-]{0,63}\z)")};
        if (!id.match(instance).hasMatch())
            throw std::invalid_argument{"Enter a valid search provider instance ID."};
        return QStringLiteral("searchInstances/") + instance;
    }
    }
    throw std::invalid_argument{"Invalid proxy settings scope."};
}

QString canonicalHost(const QString &host)
{
    QHostAddress ip;
    if (ip.setAddress(host) && ip.scopeId().isEmpty())
        return ip.toString();
    const auto ace = QString::fromLatin1(QUrl::toAce(host)).toLower();
    static const QRegularExpression pattern{QStringLiteral(
        R"(\A[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?(?:\.[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?)*\.?\z)")};
    if (host.size() > 253 || ace.size() > 253 || !pattern.match(ace).hasMatch())
        throw std::invalid_argument{"Enter a proxy hostname or IP address without a scheme or port."};
    return ace;
}

bool explicitProxy(ProxyMode mode)
{
    return mode == ProxyMode::Http || mode == ProxyMode::Socks5;
}

void validate(ProxyScope scope, ProxyPreference &value)
{
    switch (value.mode) {
    case ProxyMode::Inherit:
        if (scope == ProxyScope::Global)
            throw std::invalid_argument{"The global proxy cannot inherit."};
        return;
    case ProxyMode::System:
    case ProxyMode::Direct:
        return;
    case ProxyMode::Socks5:
    case ProxyMode::Http:
        break;
    default:
        throw std::invalid_argument{"Unsupported proxy mode."};
    }

    value.host = canonicalHost(value.host);
    if (value.port < 1 || value.port > 65535)
        throw std::invalid_argument{"Enter a proxy port from 1 to 65535."};
    const auto invalid = [&](const QString &field) {
        const auto limit = value.mode == ProxyMode::Socks5 ? 255 : 1024;
        return field.toUtf8().size() > limit || field.contains(QRegularExpression{QStringLiteral("[\\x00-\\x1f\\x7f]")});
    };
    if (invalid(value.username) || invalid(value.password) ||
        (value.username.isEmpty() && !value.password.isEmpty()) ||
        (value.mode == ProxyMode::Http && value.username.contains(u':')))
        throw std::invalid_argument{"Invalid proxy credentials."};
}

QList<QNetworkProxy> platformProxies(const QNetworkProxyQuery &query)
{
    return QNetworkProxyFactory::systemProxyForQuery(query);
}

QCoro::Task<QNetworkProxy> systemProxy(QUrl url, ProxySettings::SystemDiscovery discover,
                                       ExecutionContext context)
{
    requireActive(context);
    // Keep chat data and URL paths out of platform proxy discovery. Qt backends can
    // use the scheme and authority for bypass/PAC selection.
    url.setPath(QString{});
    url.setQuery(QString{});
    url.setPort(url.port(url.scheme() == "http" ? 80 : 443));
    QPromise<QList<QNetworkProxy>> promise;
    const auto future = promise.future();
    promise.start();
    if (!QThreadPool::globalInstance()->tryStart(
            [promise = std::move(promise), discover = std::move(discover), url = std::move(url)]() mutable {
                try {
                    promise.addResult(discover(QNetworkProxyQuery{url}));
                } catch (...) {
                    promise.setException(std::current_exception());
                }
                promise.finish();
            }))
        throw std::runtime_error{"System proxy discovery is busy."};

    QFutureWatcher<QList<QNetworkProxy>> watcher;
    QTimer wake;
    wake.setSingleShot(true);
    wake.setTimerType(Qt::PreciseTimer);
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &wake, [&wake] { wake.start(0ms); });
    const std::stop_callback stop{context.cancellation, [&wake] {
        QMetaObject::invokeMethod(&wake, [&wake] { wake.start(0ms); }, Qt::QueuedConnection);
    }};
    watcher.setFuture(future);
    if (!future.isFinished()) {
        wake.start(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(*context.deadline - Clock::now())));
        co_await qCoro(wake).waitForTimeout();
    }
    requireActive(context);
    if (!future.isFinished())
        throw std::runtime_error{"System proxy discovery did not finish."};
    QList<QNetworkProxy> proxies;
    try {
        proxies = future.result();
    } catch (const std::exception &) {
        throw std::runtime_error{"System proxy discovery failed."};
    }
    if (proxies.isEmpty())
        throw std::runtime_error{"The system returned no proxy route."};
    // A later DIRECT/PAC fallback cannot reuse approval for the first route.
    co_return proxies.first();
}

ProxyRoute route(QNetworkProxy proxy, bool remote_dns, ProxyMode mode, QJsonArray revisions)
{
    NetworkRoute kind;
    QString description;
    const bool system = mode == ProxyMode::System;
    switch (proxy.type()) {
    case QNetworkProxy::NoProxy:
        kind = NetworkRoute::Direct;
        remote_dns = false;
        description = QCoreApplication::translate("ProxyRoute", "Direct");
        break;
    case QNetworkProxy::HttpProxy:
        kind = NetworkRoute::Http;
        remote_dns = true;
        description = QCoreApplication::translate("ProxyRoute", "HTTP CONNECT");
        break;
    case QNetworkProxy::Socks5Proxy:
#if !QT_CONFIG(socks5)
        throw std::runtime_error{"SOCKS5 is unavailable in this Qt build."};
#endif
        kind = NetworkRoute::Socks5;
        description = remote_dns ? QCoreApplication::translate("ProxyRoute", "SOCKS5 with proxy DNS")
                                 : QCoreApplication::translate("ProxyRoute", "SOCKS5 with local DNS");
        break;
    default:
        throw std::runtime_error{"The selected system proxy type is unsupported."};
    }

    if (kind != NetworkRoute::Direct) {
        ProxyPreference checked{kind == NetworkRoute::Http ? ProxyMode::Http : ProxyMode::Socks5,
            proxy.hostName(), proxy.port(), remote_dns, proxy.user(), proxy.password(), {}};
        validate(ProxyScope::Global, checked);
        // Rebuild using only the allowed proxy credentials and capabilities. The
        // HTTPS URL must use CONNECT and never become a plaintext proxy request.
        const auto type = proxy.type();
        proxy = QNetworkProxy{type, checked.host, proxy.port(), proxy.user(), proxy.password()};
        auto capabilities = QNetworkProxy::Capabilities{QNetworkProxy::TunnelingCapability};
        if (remote_dns)
            capabilities |= QNetworkProxy::HostNameLookupCapability;
        proxy.setCapabilities(capabilities);
        QUrl authority;
        authority.setHost(checked.host);
        authority.setPort(proxy.port());
        description += QStringLiteral(" (%1)").arg(authority.authority(QUrl::FullyEncoded));
    }
    if (system)
        description = QCoreApplication::translate("ProxyRoute", "System: %1").arg(description);

    revisions.append(int(mode));
    revisions.append(int(kind));
    revisions.append(remote_dns);
    revisions.append(proxy.hostName());
    revisions.append(proxy.port());
    // Saved explicit credentials are covered by the opaque revision of their
    // scope. System credentials have no revision, so bind them with a session
    // key without persisting a reusable password verifier.
    if (system && (!proxy.user().isEmpty() || !proxy.password().isEmpty())) {
        static const auto session_key = QUuid::createUuid().toRfc4122() + QUuid::createUuid().toRfc4122();
        const auto secret = QJsonDocument(QJsonArray{proxy.user(), proxy.password()}).toJson(QJsonDocument::Compact);
        revisions.append(QString::fromLatin1(
            QMessageAuthenticationCode::hash(secret, session_key, QCryptographicHash::Sha256).toHex()));
    }
    const auto encoded = QJsonDocument(revisions).toJson(QJsonDocument::Compact);
    return {std::move(proxy), kind, remote_dns, description,
        QString::fromLatin1(QCryptographicHash::hash(encoded, QCryptographicHash::Sha256).toHex())};
}

} // namespace

void requireActive(ExecutionContext context)
{
    if (context.cancellation.stop_requested() || !context.deadline || Clock::now() >= *context.deadline)
        throw std::runtime_error{"The network request ended."};
}

ProxySettings::ProxySettings(const QString &path, SystemDiscovery discovery)
    : settings_{path, QSettings::IniFormat},
      discovery_{discovery ? std::move(discovery) : SystemDiscovery{platformProxies}}
{
    settings_.setFallbacksEnabled(false);
}

ProxyPreference ProxySettings::read(ProxyScope scope, const QString &instance) const
{
    const auto name = key(scope, instance);
    const auto saved = settings_.value(name);
    if (settings_.status() != QSettings::NoError)
        throw std::runtime_error{"Proxy settings could not be read."};
    if (!saved.isValid())
        return {scope == ProxyScope::Global ? ProxyMode::System : ProxyMode::Inherit, {}, 0, true, {}, {}, {}};
    const auto fields = saved.toMap();
    bool ok = false;
    const auto mode = fields.value("mode").toInt(&ok);
    if (!ok || QUuid{fields.value("revision").toString()}.isNull())
        throw std::invalid_argument{"Invalid saved proxy settings."};
    return {static_cast<ProxyMode>(mode), fields.value("host").toString(), fields.value("port").toInt(),
        fields.value("remoteDns", true).toBool(), fields.value("username").toString(),
        fields.value("password").toString(), fields.value("revision").toString()};
}

QVariantMap ProxySettings::form(ProxyScope scope, const QString &instance) const
{
    settings_.sync();
    auto value = read(scope, instance);
    validate(scope, value);
    return {{"mode", int(value.mode)}, {"host", value.host}, {"port", value.port},
        {"remoteDns", value.remote_dns}, {"hasCredentials", !value.username.isEmpty()}};
}

void ProxySettings::save(ProxyScope scope, const QString &instance, ProxyPreference preference, bool clear_credentials)
{
    const auto name = key(scope, instance);
    settings_.sync();
    const auto old = read(scope, instance);
    if (explicitProxy(preference.mode)) {
        preference.host = canonicalHost(preference.host);
        if (!clear_credentials && preference.username.isEmpty() && preference.password.isEmpty() &&
            preference.mode == old.mode && preference.host == old.host && preference.port == old.port) {
            preference.username = old.username;
            preference.password = old.password;
        }
    } else {
        preference.host.clear();
        preference.port = 0;
        preference.username.clear();
        preference.password.clear();
    }
    if (clear_credentials) {
        preference.username.clear();
        preference.password.clear();
    }
    validate(scope, preference);

    // Keep proxy credentials out of preferences.ini and create their file with
    // owner-only permissions before QSettings writes any data on Unix.
    QFile file{settings_.fileName()};
    if (!file.exists()) {
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            throw std::runtime_error{"The proxy settings file could not be created."};
        file.close();
    }
#ifdef Q_OS_UNIX
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        throw std::runtime_error{"The proxy settings file could not be made private."};
#endif
    settings_.setValue(name, QVariantMap{{"mode", int(preference.mode)}, {"host", preference.host},
        {"port", preference.port}, {"remoteDns", preference.remote_dns}, {"username", preference.username},
        {"password", preference.password}, {"revision", QUuid::createUuid().toString(QUuid::WithoutBraces)}});
    settings_.sync();
    if (settings_.status() != QSettings::NoError)
        throw std::runtime_error{"Proxy settings could not be saved."};
}

QList<ProxyPreference> ProxySettings::preferences(ProxyScope scope, const QString &instance) const
{
    settings_.sync();
    QList<ProxyPreference> values;
    if (scope == ProxyScope::SearchInstance)
        values.append(read(scope, instance));
    if (scope == ProxyScope::SearchInstance || scope == ProxyScope::Search)
        values.append(read(ProxyScope::Search, {}));
    if (scope == ProxyScope::Fetch)
        values.append(read(scope, {}));
    values.append(read(ProxyScope::Global, {}));
    return values;
}

QCoro::Task<ProxyRoute> ProxySettings::resolve(ProxyScope scope, QString instance, QUrl url,
                                               ExecutionContext context) const
{
    requireActive(context);
    const auto values = preferences(scope, instance);
    QJsonArray revisions{key(scope, instance)};
    ProxyPreference selected;
    for (qsizetype i = 0; i < values.size(); ++i) {
        auto value = values.at(i);
        validate(i == values.size() - 1 ? ProxyScope::Global : scope, value);
        revisions.append(value.revision);
        if (selected.mode == ProxyMode::Inherit)
            selected = std::move(value);
    }

    QNetworkProxy proxy{QNetworkProxy::NoProxy};
    bool remote_dns = selected.remote_dns;
    if (selected.mode == ProxyMode::System) {
        proxy = co_await systemProxy(url, discovery_, context);
        const auto current = preferences(scope, instance);
        for (qsizetype i = 0; i < values.size(); ++i)
            if (values.at(i).revision != current.at(i).revision)
                throw std::runtime_error{"The proxy settings changed during discovery."};
        remote_dns = proxy.capabilities().testFlag(QNetworkProxy::HostNameLookupCapability);
    } else if (explicitProxy(selected.mode)) {
        const auto type = selected.mode == ProxyMode::Http ? QNetworkProxy::HttpProxy : QNetworkProxy::Socks5Proxy;
        proxy = QNetworkProxy{type, selected.host, static_cast<quint16>(selected.port),
                              selected.username, selected.password};
    }
    co_return route(std::move(proxy), remote_dns, selected.mode, std::move(revisions));
}

QCoro::Task<ProxyRoute> systemProxyRoute(QUrl url, ExecutionContext context)
{
    const auto proxy = co_await systemProxy(std::move(url), platformProxies, context);
    co_return route(proxy, proxy.capabilities().testFlag(QNetworkProxy::HostNameLookupCapability),
                    ProxyMode::System, {});
}

} // namespace gloriosus::tools
