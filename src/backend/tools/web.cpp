#include "web.h"

#include <gloriosus/logging.h>

#include <QCryptographicHash>
#include <QHostInfo>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStringDecoder>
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

bool in_subnets(const QHostAddress &host, const QList<QPair<QHostAddress, int>> &subnets)
{
    return std::ranges::any_of(subnets, [&](const auto &subnet) { return host.isInSubnet(subnet); });
}

QString origin(const QUrl &url)
{
    QUrl result;
    result.setScheme(url.scheme());
    result.setHost(url.host());
    result.setPort(url.port());
    return result.toString(QUrl::FullyEncoded);
}

QCoro::Task<QHostAddress> resolve(const QUrl &url, ExecutionContext context)
{
    QHostAddress literal;
    if (literal.setAddress(url.host())) {
        if (!publicAddress(literal))
            throw std::invalid_argument{"The target address is not public."};
        co_return literal;
    }
    const auto now = Clock::now();
    const auto expires = context.deadline.value_or(now);
    if (context.cancellation.stop_requested() || expires <= now)
        throw std::runtime_error{"The web lookup ended."};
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
    if (context.cancellation.stop_requested() || Clock::now() >= expires ||
        resolved.error() != QHostInfo::NoError || addresses.isEmpty() ||
        !std::ranges::all_of(addresses, publicAddress))
        throw std::runtime_error{"The host did not resolve exclusively to public addresses."};
    co_return addresses.first();
}

QCoro::Task<QJsonObject> get(QUrl url, const QByteArray &bearer, bool search, ExecutionContext context,
                             const std::function<bool()> &enabled)
{
    // Resolve only after approval. Replacing the connect address with the validated
    // literal prevents a second DNS lookup, while certificate verification keeps
    // using the approved authority. No fallback address, proxies or redirects.
    const auto address = co_await resolve(url, context);
    const auto expires = context.deadline.value_or(Clock::now());
    if (!publicAddress(address) || (enabled && !enabled()) || context.cancellation.stop_requested() || Clock::now() >= expires)
        throw std::runtime_error{"The web request is inactive."};
    const auto authority = url.authority(QUrl::FullyEncoded).toLatin1();
    auto connect_url = url;
    connect_url.setHost(address.toString());
    QNetworkRequest request{connect_url};
    request.setPeerVerifyName(url.host(QUrl::FullyEncoded));
    request.setRawHeader("Host", authority);
    request.setRawHeader("Accept", search ? "application/json" : "text/plain, application/json");
    request.setRawHeader("Accept-Encoding", "identity");
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    if (!bearer.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + bearer);

    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    auto *reply = network.get(request);
    reply->setReadBufferSize(8192);
    const std::stop_callback stop{context.cancellation, [reply] {
        QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    }};
    QTimer timeout;
    timeout.setTimerType(Qt::PreciseTimer);
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
    timeout.start(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(expires - Clock::now())));
    QByteArray body;
    QByteArray type;
    while (!reply->isFinished() || reply->bytesAvailable()) {
        if (context.cancellation.stop_requested() || Clock::now() >= expires)
            throw std::runtime_error{"The web request ended."};
        if (!reply->bytesAvailable()) {
            co_await qCoro(reply).waitForReadyRead(-1);
            continue;
        }
        if (type.isEmpty()) {
            type = reply->rawHeader("Content-Type").split(';').constFirst().trimmed().toLower();
            const auto encoding = reply->rawHeader("Content-Encoding").trimmed().toLower();
            if ((type != "application/json" && (search || type != "text/plain")) ||
                (!encoding.isEmpty() && encoding != "identity"))
                throw std::runtime_error{"The web response media type or encoding is unsupported."};
        }
        const auto room = max_body - body.size();
        if (reply->bytesAvailable() > room)
            throw std::runtime_error{"The web response exceeds the byte limit."};
        body += reply->read(room);
    }
    const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200 || reply->error() != QNetworkReply::NoError || type.isEmpty()) {
        LFLOG_TRACE << "Web tool HTTP request failed, status=" << status << ", Qt Network error=" << reply->error();
        throw std::runtime_error{"The web endpoint did not return a supported successful response."};
    }
    QStringDecoder decoder{QStringDecoder::Utf8};
    const QString text = decoder.decode(body);
    if (decoder.hasError())
        throw std::runtime_error{"The web response was not UTF-8."};
    co_return QJsonObject{{"content_type", QString::fromLatin1(type)}, {"text", text}};
}

class Web final : public IToolProvider {
public:
    Web(std::optional<WebSearch> search, std::function<bool()> enabled)
        : search_{std::move(search)}, enabled_{std::move(enabled)}
    {
        if (!search_)
            return;
        static const QRegularExpression parameter{QStringLiteral(R"(\A[A-Za-z][A-Za-z0-9_-]{0,31}\z)")};
        static const QRegularExpression token{QStringLiteral(R"(\A[A-Za-z0-9_.~+/=-]{1,2048}\z)")};
        search_->endpoint = publicUrl(search_->endpoint.toString(QUrl::FullyEncoded));
        if (search_->endpoint.hasQuery() || !parameter.match(QString::fromLatin1(search_->query_parameter)).hasMatch() ||
            (!search_->bearer.isEmpty() && !token.match(QString::fromLatin1(search_->bearer)).hasMatch()))
            throw std::invalid_argument{"Invalid web search configuration."};
    }

    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext) override
    {
        if (enabled_ && !enabled_())
            co_return std::vector<ToolDescriptor>{};
        std::vector<ToolDescriptor> tools{descriptor("fetch", "Fetch UTF-8 text or JSON from a public HTTPS URL.", "url", 2048)};
        if (search_) {
            auto tool = descriptor("search", "Search using the configured service and return its UTF-8 JSON response.", "query", 512);
            tool.revision = searchRevision();
            tools.push_back(std::move(tool));
        }
        co_return tools;
    }

    ToolTarget prepare(const ToolId &id, const QJsonObject &args) const override
    {
        const auto url = endpoint(id, args);
        return {origin(url), QStringLiteral("GET ") + url.toString(QUrl::FullyEncoded)};
    }

    QCoro::Task<ToolResult> invoke(ToolId id, QString revision, ToolTarget target, ToolInvocation invocation,
                                  ExecutionContext context) override
    {
        const auto call = invocation.call.callId;
        const bool search = id.name == "search";
        if ((enabled_ && !enabled_()) || (search && !search_) ||
            revision != (search ? searchRevision() : QStringLiteral("1")) ||
            target != prepare(id, invocation.call.arguments))
            co_return ToolResult{{call, {}, true}, ToolResult::Status::Denied};
        const QByteArray bearer = search ? search_->bearer : QByteArray{};
        const auto output = co_await get(endpoint(id, invocation.call.arguments), bearer, search, context, enabled_);
        co_return ToolResult{{call, {StructuredContent{output}}, false}, ToolResult::Status::Completed};
    }

private:
    static ToolDescriptor descriptor(const char *id, const char *description, const char *field, int max)
    {
        return {{QStringLiteral("native.web"), QString::fromLatin1(id)}, QString::fromLatin1(description),
            {{"type", "object"}, {"additionalProperties", false}, {"required", QJsonArray{field}},
             {"properties", QJsonObject{{field, QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", max}}}}}},
            QStringLiteral("1"), static_cast<quint32>(ToolEffect::NetworkAccess)};
    }

    QUrl endpoint(const ToolId &id, const QJsonObject &args) const
    {
        if (id.name == "fetch")
            return publicUrl(args.value("url").toString());
        if (id.name != "search" || !search_)
            throw std::invalid_argument{"The web tool is unavailable."};
        return publicUrl(QString::fromLatin1(search_->endpoint.toEncoded() + '?' + search_->query_parameter + '=' +
                                             QUrl::toPercentEncoding(args.value("query").toString())));
    }

    QString searchRevision() const
    {
        const auto config = search_->endpoint.toEncoded() + '\n' + search_->query_parameter;
        return QStringLiteral("1-") + QString::fromLatin1(
            QCryptographicHash::hash(config, QCryptographicHash::Sha256).toHex());
    }

    std::optional<WebSearch> search_;
    std::function<bool()> enabled_;
};

} // namespace

bool publicAddress(const QHostAddress &address)
{
    if (!address.scopeId().isEmpty())
        return false;
    if (address.protocol() == QAbstractSocket::IPv4Protocol) {
        static const auto excluded = [] {
            QList<QPair<QHostAddress, int>> subnets;
            for (const auto block : {"0.0.0.0/8", "10.0.0.0/8", "100.64.0.0/10", "127.0.0.0/8",
                    "169.254.0.0/16", "172.16.0.0/12", "192.0.0.0/24", "192.0.2.0/24",
                    "192.88.99.0/24", "192.168.0.0/16", "198.18.0.0/15", "198.51.100.0/24",
                    "203.0.113.0/24", "224.0.0.0/3"})
                subnets.push_back(QHostAddress::parseSubnet(QLatin1String(block)));
            return subnets;
        }();
        return !in_subnets(address, excluded);
    }
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        static const QList<QPair<QHostAddress, int>> excluded{
            QHostAddress::parseSubnet("2001::/23"), QHostAddress::parseSubnet("2001:db8::/32"),
            QHostAddress::parseSubnet("2002::/16"), QHostAddress::parseSubnet("3fff::/20")
        };
        return address.isInSubnet(QHostAddress("2000::"), 3) && !in_subnets(address, excluded);
    }
    return false;
}

QUrl publicUrl(const QString &input)
{
    const QUrl url{input, QUrl::StrictMode};
    const auto host = url.host(QUrl::FullyEncoded);
    if (input.size() > 4096 || url.toEncoded().size() > 4096 ||
        !url.isValid() || url.scheme() != "https" || url.hasFragment() || url.authority().contains(u'@') ||
        (url.port() != -1 && url.port() != 443))
        throw std::invalid_argument{"A public HTTPS URL on port 443 is required."};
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

std::shared_ptr<IToolProvider> controlledWeb(std::optional<WebSearch> search, std::function<bool()> enabled)
{
    return std::make_shared<Web>(std::move(search), std::move(enabled));
}

} // namespace gloriosus::tools
