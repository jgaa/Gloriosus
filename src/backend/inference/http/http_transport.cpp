#include "http_transport.h"

#include "../../models/catalog_values.h"

#include <gloriosus/logging.h>

#include <QCoroNetworkReply>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>

#include <algorithm>
#include <stdexcept>

namespace gloriosus::inference::http {
namespace {

void check_cancelled(std::stop_token token)
{
    if (token.stop_requested())
        throw std::runtime_error{"Inference was interrupted."};
}

void authorize(const Request &request)
{
    catalog::validate(request.provider);
    const auto &base = request.provider.endpoint;
    const auto &url = request.url;
    auto prefix = base.path(QUrl::FullyEncoded);
    while (prefix.endsWith(u'/'))
        prefix.chop(1);
    const auto path = url.path(QUrl::FullyEncoded);
    if (!request.provider.enabled || !url.isValid() ||
        url.scheme() != base.scheme() || url.authority() != base.authority() ||
        url.hasQuery() || url.hasFragment() || !path.startsWith(prefix + u'/'))
        throw std::invalid_argument{"The outbound inference URL does not match the provider configuration."};

    if (request.provider.deployment != ProviderConfig::Deployment::LocalServer &&
        (url.scheme() != QStringLiteral("https") ||
         std::ranges::find(request.external_endpoints, url) == request.external_endpoints.end()))
        throw std::invalid_argument{"External inference requires an authorized HTTPS endpoint."};

    if (request.encoded_body.isEmpty() || request.encoded_body.size() > request.max_request_bytes ||
        QJsonDocument::fromJson(request.encoded_body) != QJsonDocument(request.authorized_payload))
        throw std::invalid_argument{"The encoded inference payload does not match the authorized request."};
    if (!request.secret.isEmpty())
        catalog::validate(CredentialUpdate{CredentialUpdate::Action::Replace, request.secret});
}

void check_headers(const QNetworkReply &reply, bool stream)
{
    const auto status = reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto expected = stream ? QByteArrayLiteral("text/event-stream") : QByteArrayLiteral("application/json");
    const auto content_type = reply.rawHeader("Content-Type").split(';').constFirst().trimmed().toLower();
    if (status != 200 || content_type != expected) {
        LFLOG_TRACE << "Inference HTTP response: expected HTTP 200 and configured media type, observed status "
                    << status << ", media-type match " << (content_type == expected)
                    << ", Qt Network error " << reply.error();
        throw std::runtime_error{"The inference server returned an unexpected HTTP status or content type."};
    }
}

} // namespace

QCoro::Task<void> post(Request request, std::stop_token cancellation,
                       const std::function<void(const QByteArray &)> &before_post, const Consumer &consume)
{
    check_cancelled(cancellation);
    authorize(request);

    QNetworkAccessManager network;
    // Do not forward inference content or credentials through an ambient system proxy.
    network.setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest outbound{request.url};
    outbound.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    outbound.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    outbound.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    outbound.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    outbound.setRawHeader("Accept", request.stream ? "text/event-stream" : "application/json");
    outbound.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!request.secret.isEmpty())
        outbound.setRawHeader("Authorization", "Bearer " + request.secret.toUtf8());

    check_cancelled(cancellation);
    before_post(request.encoded_body);
    auto *reply = network.post(outbound, request.encoded_body);
    reply->setReadBufferSize(64 * 1024);
    // The local manager owns the reply and outlives the callback. Queued
    // cancellation runs on the reply's owning thread, including cross-thread stops.
    const std::stop_callback stop{cancellation, [reply] {
        QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    }};

    qsizetype received = 0;
    bool checked_headers = false;
    for (;;) {
        check_cancelled(cancellation);
        if (reply->bytesAvailable() > 0) {
            if (!checked_headers) {
                check_headers(*reply, request.stream);
                checked_headers = true;
            }
            const auto remaining = request.max_response_bytes - received;
            if (remaining <= 0)
                throw std::runtime_error{"The inference response exceeds its byte budget."};
            const auto buffer = reply->read(std::min<qsizetype>(8192, remaining));
            if (buffer.isEmpty())
                throw std::runtime_error{"The inference reply could not be read."};
            received += buffer.size();
            co_await consume(buffer);
            continue;
        }
        if (reply->isFinished())
            break;
        // QCoro wakes for readyRead, finished and errors. A suspended consumer
        // is not treated as network inactivity. The execution deadline still runs.
        if (!co_await qCoro(reply).waitForReadyRead(request.inactivity) &&
            !reply->isFinished() && reply->bytesAvailable() == 0) {
            check_cancelled(cancellation);
            throw std::runtime_error{"The inference connection was inactive for too long."};
        }
    }
    if (!checked_headers)
        check_headers(*reply, request.stream);
    if (reply->error() != QNetworkReply::NoError) {
        LFLOG_TRACE << "Inference HTTP transfer failed, Qt Network error " << reply->error();
        throw std::runtime_error{"The inference server disconnected before completing the response."};
    }
}

} // namespace gloriosus::inference::http
