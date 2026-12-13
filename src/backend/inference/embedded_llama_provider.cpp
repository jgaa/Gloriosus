#include "embedded_llama_provider.h"

#include "../media/attachments.h"
#include "openai_compatible/chat_request.h"
#include "openai_compatible/chat_response.h"
#include "gguf_discovery.h"
#include "local_chat.h"

#include <QJsonDocument>

#include <stdexcept>

namespace gloriosus::inference {

EmbeddedLlamaProvider::EmbeddedLlamaProvider(ProviderConfig config, const openai::Dispatch *dispatch)
    : config_{std::move(config)}, dispatch_{dispatch}
{
    if (config_.type != QLatin1String(embedded_llama_type) ||
        config_.deployment != ProviderConfig::Deployment::LocalLibrary || !config_.endpoint.isEmpty())
        throw std::invalid_argument{"Invalid embedded provider deployment."};
}

QCoro::Task<std::optional<std::vector<ModelDescriptor>>> EmbeddedLlamaProvider::discover(ExecutionContext context)
{
    if (!config_.discovery_enabled)
        co_return std::nullopt;
    auto profile = local_llama::default_profile(config_.id.isValid() ? config_.id : ProviderId{QUuid::createUuid()});
    profile.models.push_back({{profile.provider, QString::fromLatin1(embedded_llama_model)},
        profile.default_group, {config_.options.value("model_file").toString()}});
    auto models = co_await local_llama::inspect_models(std::move(profile), context);
    std::vector<ModelDescriptor> result;
    for (auto &model : models) {
        model.descriptor.id.provider = config_.id;
        result.push_back(std::move(model.descriptor));
    }
    co_return result;
}

QCoro::Task<InferenceResult> EmbeddedLlamaProvider::infer(InferenceRequest request, IInferenceEventSink &sink,
                                                          ExecutionContext context)
{
    if (!dispatch_ || !dispatch_->before_post || request.model.provider != config_.id ||
        request.model.model != QLatin1String(embedded_llama_model) || ExternalAttachments::present(request.messages))
        throw std::invalid_argument{"The embedded model requires an authorized local text inference request."};

    auto payload = openai::encode_chat(request, dispatch_->max_request_bytes, context.cancellation);
    payload.insert("cache_prompt", false);
    auto body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    if (body.size() > dispatch_->max_request_bytes)
        throw std::invalid_argument{"The encoded inference request exceeds its size limit."};
    openai::ChatResponse response{request, sink, context.cancellation};
    const local_llama::ChatChunk consume = [&](QByteArray chunk) {
        return response.consume(std::move(chunk));
    };
    dispatch_->before_post(body);
    co_await local_llama::run_chat(config_.options.value("model_file").toString(), request.model.model,
        std::move(body), dispatch_->max_response_bytes, context, consume);
    co_return co_await response.finish();
}

} // namespace gloriosus::inference
