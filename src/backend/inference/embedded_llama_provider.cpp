#include "embedded_llama_provider.h"

#include "../media/attachments.h"
#include "openai_compatible/chat_request.h"
#include "openai_compatible/chat_response.h"
#include "local_chat.h"

#include <gloriosus/logging.h>

#include <QJsonDocument>

#include <stdexcept>

namespace gloriosus::inference {

EmbeddedLlamaProvider::EmbeddedLlamaProvider(InferenceTarget target, QString database_path,
    local_llama::ResidencyManager &manager, const openai::Dispatch &dispatch)
    : target_{std::move(target)}, database_path_{std::move(database_path)}, manager_{manager}, dispatch_{dispatch}
{
    if (target_.provider.type != QLatin1String(embedded_llama_type) ||
        target_.provider.deployment != ProviderConfig::Deployment::LocalLibrary ||
        !target_.provider.endpoint.isEmpty() || !target_.local || !target_.residency_group)
        throw std::invalid_argument{"Invalid embedded provider deployment."};
}

QCoro::Task<std::optional<std::vector<ModelDescriptor>>> EmbeddedLlamaProvider::discover(ExecutionContext)
{
    co_return std::nullopt;
}

QCoro::Task<InferenceResult> EmbeddedLlamaProvider::infer(InferenceRequest request, IInferenceEventSink &sink,
                                                          ExecutionContext context)
{
    if (!dispatch_.before_post || request.model != target_.local->id || ExternalAttachments::present(request.messages))
        throw std::invalid_argument{"The embedded model requires an authorized local text inference request."};

    auto payload = openai::encode_chat(request, dispatch_.max_request_bytes, context.cancellation);
    payload.insert("cache_prompt", false);
    if (request.disable_local_template_thinking) {
        if (!request.stateless_helper)
            throw std::invalid_argument{"The embedded template override requires a stateless helper."};
        payload.insert("chat_template_kwargs", QJsonObject{{"enable_thinking", false}});
    }
    auto body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    if (body.size() > dispatch_.max_request_bytes)
        throw std::invalid_argument{"The encoded inference request exceeds its size limit."};
    openai::ChatResponse response{request, sink, context.cancellation};
    const local_llama::ChatChunk consume = [&](QByteArray chunk) {
        return response.consume(std::move(chunk));
    };
    const auto options = local_llama::resolve_load_options(target_.provider.options,
        target_.residency_group->load_defaults, target_.local->load_overrides);
    LFLOG_DEBUG << "Acquiring embedded model " << request.model.model.toStdString()
                << ", execution=" << context.id.value.toString(QUuid::WithoutBraces).toStdString();
    auto lease = co_await manager_.acquire(*target_.local, *target_.residency_group, options, context);
    LFLOG_TRACE << "Embedded model lease acquired for execution "
                << context.id.value.toString(QUuid::WithoutBraces).toStdString()
                << ", template thinking disabled=" << request.disable_local_template_thinking;
    const auto current = co_await load_inference_target(database_path_, request.model, false, true);
    if (!current.local || !current.residency_group || current.local->files != target_.local->files ||
        current.local->projector != target_.local->projector ||
        current.local->residency_group != target_.local->residency_group ||
        local_llama::resolve_load_options(current.provider.options, current.residency_group->load_defaults,
            current.local->load_overrides) != options)
        throw std::runtime_error{"The embedded model registration changed before dispatch."};
    dispatch_.before_post(body);
    co_await lease->run(std::move(body), dispatch_.max_response_bytes, context, consume);
    co_return co_await response.finish();
}

} // namespace gloriosus::inference
