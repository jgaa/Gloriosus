#include "openai_provider.h"

#include "chat_request.h"
#include "chat_response.h"
#include "../http/http_transport.h"
#include "../http/sse_parser.h"
#include "model_discovery.h"
#include "../../media/attachments.h"
#include <QCoroFuture>
#include <QtConcurrentRun>

#include <QJsonDocument>

#include <stdexcept>
#include <utility>

namespace gloriosus::inference::openai {
namespace {

QUrl chat_url(const ProviderConfig &provider)
{
    auto url = provider.endpoint;
    auto prefix = url.path(QUrl::FullyEncoded);
    while (prefix.endsWith(u'/'))
        prefix.chop(1);
    url.setPath(prefix + provider.options.value(QStringLiteral("chat_path"))
        .toString(QStringLiteral("/v1/chat/completions")), QUrl::StrictMode);
    return url;
}

} // namespace

Provider::Provider(ProviderConfig config, QString secret, std::optional<Dispatch> dispatch)
    : config_{std::move(config)}, secret_{std::move(secret)}, dispatch_{std::move(dispatch)} {}

QCoro::Task<std::optional<std::vector<ModelDescriptor>>> Provider::discover(ExecutionContext context)
{
    if (!config_.discovery_enabled)
        co_return std::nullopt;
    co_return co_await discover_openai(config_, secret_, context.cancellation, context.deadline);
}

QCoro::Task<InferenceResult> Provider::infer(InferenceRequest request, IInferenceEventSink &events,
                                             ExecutionContext context)
{
    if (!dispatch_ || !dispatch_->before_post || request.model.provider != config_.id)
        throw std::invalid_argument{"The provider has no authorized inference dispatch."};

    const bool stream = request.options.streaming.value_or(false);
    const auto encode = [&request, bytes = dispatch_->max_request_bytes, stop = context.cancellation] {
        auto body = encode_chat(request, bytes, stop);
        auto json = QJsonDocument(body).toJson(QJsonDocument::Compact);
        if (json.size() > bytes)
            throw std::invalid_argument{"The encoded inference request exceeds its size limit."};
        return std::pair{std::move(body), std::move(json)};
    };
    std::pair<QJsonObject, QByteArray> wire;
    if (ExternalAttachments::present(request.messages)) {
        const auto future = QtConcurrent::run([&encode](QPromise<decltype(wire)> &result) {
            try {
                result.addResult(encode());
            } catch (...) {
                result.setException(std::current_exception());
            }
        });
        wire = co_await future;
    } else {
        wire = encode();
    }
    auto &[payload, encoded] = wire;
    http::Request post{config_, chat_url(config_), dispatch_->external_endpoints, std::move(payload), std::move(encoded),
        secret_, dispatch_->max_request_bytes, dispatch_->max_response_bytes, dispatch_->inactivity, stream};

    ChatResponse response{request, events, context.cancellation};
    http::SseParser parser;
    QByteArray json;
    bool terminal = false;
    const http::Consumer consume = [&](QByteArray chunk) -> QCoro::Task<void> {
        if (!stream) {
            json.append(chunk);
            co_return;
        }
        auto batch = parser.feed(chunk);
        for (const auto &event : batch.events) {
            if (terminal || event.type != "message")
                throw std::runtime_error{"Unexpected event from the inference server."};
            if (event.data == "[DONE]")
                terminal = true;
            else
                co_await response.json(event.data);
        }
        if (batch.failed)
            throw std::runtime_error{"The inference event stream exceeded a framing limit."};
    };
    co_await http::post(std::move(post), context.cancellation, dispatch_->before_post, consume);

    if (stream) {
        if (!parser.finish() || !terminal)
            throw std::runtime_error{"The inference event stream ended without a terminal marker."};
    } else {
        co_await response.json(json);
    }
    co_return co_await response.finish();
}

} // namespace gloriosus::inference::openai
