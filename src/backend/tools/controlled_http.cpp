#include "controlled_http.h"

#include <gloriosus/ip_address.h>
#include <gloriosus/logging.h>

#include <QHostInfo>
#include <QMetaEnum>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSslConfiguration>
#include <QSslError>
#include <QSslSocket>
#include <QTimer>
#include <QCoroNetworkReply>
#include <QCoroTimer>

#include <algorithm>
#include <stdexcept>

namespace gloriosus::tools {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr qsizetype max_body = 32 * 1024;

QCoro::Task<QHostAddress> resolve(const QUrl &url, ExecutionContext context)
{
    QHostAddress literal;
    if (literal.setAddress(url.host())) {
        if (!publicAddress(literal))
            throw std::invalid_argument{"The target address is not public."};
        co_return literal;
    }
    requireActive(context);
    const auto now = Clock::now();
    const auto expires = *context.deadline;
    QTimer wake;
    wake.setSingleShot(true);
    wake.setTimerType(Qt::PreciseTimer);
    QHostInfo resolved;
    int lookup = QHostInfo::lookupHost(url.host(QUrl::FullyEncoded) + u'.', &wake, [&](const QHostInfo &info) {
        resolved = info;
        wake.start(0ms);
    });
    if (lookup < 0)
        throw std::runtime_error{"The public host could not be resolved."};
    const std::stop_callback stop{context.cancellation, [&wake] {
        QMetaObject::invokeMethod(&wake, [&wake] { wake.start(0ms); }, Qt::QueuedConnection);
    }};
    wake.start(std::chrono::ceil<std::chrono::milliseconds>(expires - now));
    co_await qCoro(wake).waitForTimeout();
    QHostInfo::abortHostLookup(lookup);
    const auto addresses = resolved.addresses();
    requireActive(context);
    if (resolved.error() != QHostInfo::NoError || addresses.isEmpty()) {
        LFLOG_TRACE << "HTTPS DNS lookup returned no addresses, Qt host lookup error=" << resolved.error();
        throw std::runtime_error{"The destination hostname could not be resolved."};
    }
    if (!std::ranges::all_of(addresses, publicAddress))
        throw std::runtime_error{"The destination hostname resolved to a non-public address."};
    co_return addresses.first();
}

} // namespace

bool publicAddress(const QHostAddress &address)
{
    return is_public_internet_address(address);
}

QUrl publicUrl(const QString &input, bool plain_http)
{
    const QUrl url{input, QUrl::StrictMode};
    const auto host = url.host(QUrl::FullyEncoded);
    const auto scheme = plain_http ? "http" : "https";
    const auto port = plain_http ? 80 : 443;
    if (input.size() > 4096 || url.toEncoded().size() > 4096 ||
        !url.isValid() || url.scheme() != scheme || url.hasFragment() || url.authority().contains(u'@') ||
        (url.port() != -1 && url.port() != port))
        throw std::invalid_argument{plain_http ? "A public HTTP URL on port 80 is required." : "A public HTTPS URL on port 443 is required."};
    QHostAddress ip;
    if (ip.setAddress(host)) {
        if (!publicAddress(ip))
            throw std::invalid_argument{"The target address is not public."};
    } else {
        static const QRegularExpression domain{QStringLiteral(
            R"(\A(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z](?:[a-z0-9-]{0,61}[a-z0-9])?\z)")};
        if (host.size() > 253 || !domain.match(host).hasMatch() ||
            host.endsWith(".localhost") || host.endsWith(".local") || host.endsWith(".internal"))
            throw std::invalid_argument{"A public DNS name is required."};
    }
    return url;
}

void validateDestination(const QUrl &url, const ProxyRoute &route, HttpPurpose purpose)
{
    if (purpose == HttpPurpose::ConfiguredLocalSearch) {
        QHostAddress address;
        if (!url.isValid() || url.hasFragment() || url.authority().contains(u'@') ||
            (url.scheme() != "http" && url.scheme() != "https") || !address.setAddress(url.host()) ||
            !address.isLoopback() || route.kind != NetworkRoute::Direct)
            throw std::invalid_argument{"Configured local search requires a direct loopback endpoint."};
        return;
    }
    publicUrl(url.toString(QUrl::FullyEncoded), purpose == HttpPurpose::PublicHttpFetch);
    if ((purpose == HttpPurpose::PublicFetch || purpose == HttpPurpose::PublicHttpFetch) && route.kind != NetworkRoute::Direct)
        throw std::invalid_argument{"Public fetch requires a direct route to verify the destination address."};
    if (route.remote_dns) {
        auto proxy_host = route.proxy.hostName();
        if (proxy_host.endsWith(u'.'))
            proxy_host.chop(1);
        if (!route.proxy.capabilities().testFlag(QNetworkProxy::HostNameLookupCapability) ||
            proxy_host.compare(url.host(QUrl::FullyEncoded), Qt::CaseInsensitive) == 0)
            throw std::invalid_argument{"This route cannot guarantee proxy-side destination DNS."};
    }
}

QCoro::Task<HttpResponse> controlledHttps(QUrl url, ProxyRoute route, HttpPurpose purpose,
    QByteArray bearer, ExecutionContext context, std::function<QCoro::Task<void>()> check, HttpOptions options)
{
    const bool test = purpose == HttpPurpose::ConnectionTest;
    const auto *method = test ? "HEAD" : (options.json.isEmpty() ? "GET" : "POST");
    const auto *route_type = route.kind == NetworkRoute::Http ? "HTTP CONNECT"
                           : route.kind == NetworkRoute::Socks5 ? "SOCKS5" : "direct";
    const auto *stage = "destination validation";
    const auto began = Clock::now();
    int status = 0;
    auto network_error = QNetworkReply::NoError;
    QStringList tls_errors;
    LFLOG_TRACE << "Controlled HTTPS request preparing: method=" << method << ", route=" << route_type
                << ", DNS=" << (route.remote_dns ? "proxy" : "local");
    try {
        requireActive(context);
        validateDestination(url, route, purpose);
        const auto expires = *context.deadline;
        auto connect_url = url;
        if (!route.remote_dns && purpose != HttpPurpose::ConfiguredLocalSearch) {
            stage = "destination DNS";
            // Pin the verified address while retaining the original TLS name and HTTP authority.
            const auto address = co_await resolve(url, context);
            connect_url.setHost(address.toString());
        }

        stage = "route revalidation";
        if (check)
            co_await check();
        requireActive(context);
        const bool search = purpose == HttpPurpose::ScopedService || purpose == HttpPurpose::ConfiguredLocalSearch;
        if (options.json.size() > 8192 || (!search && !options.json.isEmpty()) ||
            bearer.size() > 2048 || bearer.contains('\r') || bearer.contains('\n') ||
            (purpose == HttpPurpose::ConfiguredLocalSearch && !bearer.isEmpty()))
            throw std::invalid_argument{"The HTTPS request options are unsupported."};
        QNetworkRequest request{connect_url};
        request.setPeerVerifyName(url.host(QUrl::FullyEncoded));
        auto tls = QSslConfiguration::defaultConfiguration();
        tls.setPeerVerifyMode(QSslSocket::VerifyPeer);
        request.setSslConfiguration(tls);
        request.setRawHeader("Host", url.authority(QUrl::FullyEncoded).toLatin1());
        request.setRawHeader("User-Agent", "Gloriosus/0.1 (desktop AI client; https://github.com/opensource-jgaacom/Gloriosus)");
        request.setRawHeader("Accept", options.format == HttpFormat::Mcp ? "application/json, text/event-stream" :
            options.format == HttpFormat::Html ? "text/html" : search ? "application/json" :
            "text/markdown, text/plain;q=0.9, text/html;q=0.8, application/json;q=0.7");
        request.setRawHeader("Accept-Encoding", "identity");
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
        if (!bearer.isEmpty() && search) {
            if (options.authentication == HttpCredential::BraveKey)
                request.setRawHeader("X-Subscription-Token", bearer);
            else
                request.setRawHeader("Authorization", "Bearer " + bearer);
        }
        if (options.format == HttpFormat::Mcp) {
            request.setRawHeader("MCP-Protocol-Version", "2025-06-18");
            request.setRawHeader("Mcp-Method", "tools/call");
            request.setRawHeader("Mcp-Name", "web_search_exa");
        }
        if (!options.json.isEmpty())
            request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

        // Per-request ownership isolates both connection and authentication caches
        // across configurations, destinations and private/public executions.
        QNetworkAccessManager network;
        network.setProxy(route.proxy);
        stage = "HTTP transfer";
        LFLOG_TRACE << "Controlled HTTPS request dispatched: method=" << method << ", route=" << route_type;
        auto *reply = test ? network.head(request) : options.json.isEmpty()
            ? network.get(request) : network.post(request, options.json);
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [&](const QList<QSslError> &errors) {
            const auto codes = QMetaEnum::fromType<QSslError::SslError>();
            for (const auto &error : errors)
                tls_errors.append(QString::fromLatin1(codes.valueToKey(error.error())));
        });
        reply->setReadBufferSize(8192);
        const std::stop_callback stop{context.cancellation, [reply] {
            QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
        }};
        QTimer timeout;
        timeout.setTimerType(Qt::PreciseTimer);
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
        timeout.start(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(expires - Clock::now())));

        const auto observe_reply = [&] {
            status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            network_error = reply->error();
        };
        const auto accepted_status = [&] { return test ? status >= 200 && status < 300 : status == 200; };
        HttpResponse response;
        while (!reply->isFinished() || reply->bytesAvailable()) {
            observe_reply();
            requireActive(context);
            if ((status && !accepted_status()) || network_error != QNetworkReply::NoError)
                break;
            if (!reply->bytesAvailable()) {
                co_await qCoro(reply).waitForReadyRead(-1);
                continue;
            }
            if (response.media_type.isEmpty()) {
                response.media_type = reply->rawHeader("Content-Type").split(';').constFirst().trimmed().toLower();
                const auto encoding = reply->rawHeader("Content-Encoding").trimmed().toLower();
                const auto type = response.media_type;
                const bool allowed_type = options.format == HttpFormat::Mcp ? type == "application/json" || type == "text/event-stream"
                    : options.format == HttpFormat::Html ? type == "text/html"
                    : type == "application/json" || (!search && (type == "text/plain" || type == "text/markdown" || type == "text/html"));
                if (!allowed_type ||
                    (!encoding.isEmpty() && encoding != "identity")) {
                    stage = "response media type or encoding";
                    throw std::runtime_error{"The response media type or encoding is unsupported."};
                }
            }
            const auto room = max_body - response.body.size();
            if (reply->bytesAvailable() > room) {
                stage = "response byte limit";
                throw std::runtime_error{"The response exceeds the byte limit."};
            }
            response.body += reply->read(room);
        }

        observe_reply();
        requireActive(context);
        if (!tls_errors.isEmpty()) {
            stage = "TLS verification";
            throw std::runtime_error{"TLS certificate verification failed."};
        }
        if (status && !accepted_status()) {
            stage = "HTTP response status";
            throw std::runtime_error{"The server returned HTTP " + std::to_string(status) + "."};
        }
        if (network_error != QNetworkReply::NoError) {
            const auto *code = QMetaEnum::fromType<QNetworkReply::NetworkError>().valueToKey(network_error);
            throw std::runtime_error{std::string{"The HTTPS request failed ("} +
                                     (code ? code : "unknown network error") + ")."};
        }
        if (!accepted_status() || (!test && response.media_type.isEmpty())) {
            stage = "missing HTTP response or content";
            throw std::runtime_error{"The endpoint did not return a supported HTTP response."};
        }
        LFLOG_TRACE << "Controlled HTTPS request completed: method=" << method << ", route=" << route_type
                    << ", HTTP status=" << status << ", response bytes=" << response.body.size()
                    << ", elapsed ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count();
        co_return response;
    } catch (const std::exception &) {
        if (context.cancellation.stop_requested()) {
            LFLOG_TRACE << "Controlled HTTPS request cancelled: method=" << method << ", stage=" << stage;
        } else {
            const auto *code = QMetaEnum::fromType<QNetworkReply::NetworkError>().valueToKey(network_error);
            const auto expired = context.deadline && Clock::now() >= *context.deadline;
            // Only log application-defined stages and Qt enum names. Raw Qt error
            // strings, headers and URLs can include private request data.
            LFLOG_ERROR << "Controlled HTTPS request failed: method=" << method << ", route=" << route_type
                        << ", stage=" << stage << ", HTTP status=" << status
                        << ", Qt Network error=" << (code ? code : "unknown") << " (" << network_error << ")"
                        << ", TLS errors=" << tls_errors.join(u',').toStdString() << ", deadline expired=" << expired;
            if (expired)
                throw std::runtime_error{"The HTTPS request timed out."};
        }
        throw;
    }
}

} // namespace gloriosus::tools
