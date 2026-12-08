#pragma once

#include <gloriosus/provider.h>
#include <QCoroTask>

#include <chrono>
#include <functional>
#include <stop_token>

namespace gloriosus::inference::http {

/** @brief Backend-validated destination, payload and transfer limits for a single POST. */
struct Request {
    ProviderConfig provider;
    QUrl url;
    std::vector<QUrl> external_endpoints;
    QJsonObject authorized_payload;
    QByteArray encoded_body;
    QString secret;
    qsizetype max_request_bytes;
    qsizetype max_response_bytes;
    std::chrono::milliseconds inactivity;
    bool stream;
};

using Consumer = std::function<QCoro::Task<void>(QByteArray)>;

/** @brief Read bounded chunks through an awaited consumer. No automatic replay.
 *  Called on an event-loop thread. Cancellation actively aborts the owned reply.
 */
QCoro::Task<void> post(Request request, std::stop_token cancellation,
                       const std::function<void(const QByteArray &)> &before_post, const Consumer &consume);

} // namespace gloriosus::inference::http
