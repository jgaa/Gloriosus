#pragma once

#include "network_proxy.h"

#include <QHostAddress>

namespace gloriosus::tools {

enum class HttpPurpose { PublicFetch, ScopedService, ConnectionTest, ConfiguredLocalSearch, PublicHttpFetch };
enum class HttpFormat { Default, Html, Mcp };
enum class HttpCredential { Bearer, BraveKey };

struct HttpOptions {
    HttpFormat format = HttpFormat::Default;
    HttpCredential authentication = HttpCredential::Bearer;
    QByteArray json;
};

struct HttpResponse {
    QByteArray media_type;
    QByteArray body;
};

bool publicAddress(const QHostAddress &address);
QUrl publicUrl(const QString &input, bool plain_http = false);
void validateDestination(const QUrl &url, const ProxyRoute &route, HttpPurpose purpose);

/** One HTTPS request, with no redirects or route fallback. Scoped services must
 *  supply an endpoint from trusted configuration. Only their payload may come
 *  from the model. The optional check runs after local DNS and before dispatch.
 */
QCoro::Task<HttpResponse> controlledHttps(QUrl url, ProxyRoute route, HttpPurpose purpose,
    QByteArray bearer, ExecutionContext context,
    std::function<QCoro::Task<void>()> check = {}, HttpOptions options = {});

} // namespace gloriosus::tools
