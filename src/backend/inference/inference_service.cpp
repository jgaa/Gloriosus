#include "inference_service.h"
#include "../media/attachments.h"
#include "token_estimate.h"
#include "../models/inference_options.h"

#include "accounting.h"
#include "openai_compatible/openai_provider.h"
#include "openai_compatible/model_discovery.h"
#ifdef GLORIOSUS_LOCAL_LLAMA
#include "embedded_llama_provider.h"
#endif
#include <QCoroTimer>
#include "../models/catalog_values.h"
#include "../models/model_service.h"

#include <gloriosus/logging.h>

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>

#include <algorithm>
#include <ranges>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

namespace gloriosus::inference {
namespace {

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;
using Deadline = std::optional<Clock::time_point>;

bool expired(Deadline deadline)
{
    return deadline && Clock::now() >= *deadline;
}

const char *finish_description(InferenceResult::FinishReason reason)
{
    using Reason = InferenceResult::FinishReason;
    switch (reason) {
    case Reason::Completed: return "completed";
    case Reason::ToolCalls: return "tool calls";
    case Reason::OutputLimit: return "output token limit reached";
    case Reason::ContentFiltered: return "content filtered";
    case Reason::Other: return "unrecognized finish reason";
    case Reason::Unknown: return "no finish reason";
    }
    return "no finish reason";
}

quint64 estimated_tokens(const QString &text)
{
    return (text.toUtf8().size() + 2) / 3;
}

quint64 estimated_tokens(const QJsonValue &value)
{
    return (QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact).size() + 2) / 3;
}

} // namespace

quint64 estimated_message_tokens(const Message &message)
{
    quint64 tokens = 8; // Message framing and role.
    for (const auto &part : message.content) {
        if (const auto *text = std::get_if<TextContent>(&part)) {
            tokens += estimated_tokens(text->text);
        } else if (const auto *attachment = std::get_if<AttachmentContent>(&part)) {
            // Patch counts or audio token rates depend on the deployment. Keep a
            // local estimate without putting bytes on the network to count them.
            tokens += 64 + quint64(attachment->size()) / 1024;
        } else if (const auto *reasoning = std::get_if<ReasoningContent>(&part)) {
            tokens += estimated_tokens(reasoning->text);
        } else if (const auto *call = std::get_if<ToolCallContent>(&part)) {
            tokens += 8 + estimated_tokens(call->callId) + estimated_tokens(call->name) + estimated_tokens(call->arguments);
        } else if (const auto *result = std::get_if<ToolResultContent>(&part)) {
            tokens += 8 + estimated_tokens(result->callId);
            for (const auto &content : result->content) {
                if (const auto *text = std::get_if<TextContent>(&content))
                    tokens += estimated_tokens(text->text);
                else if (const auto *structured = std::get_if<StructuredContent>(&content))
                    tokens += estimated_tokens(structured->value);
                else
                    throw std::invalid_argument{"The chat context cannot estimate this tool result modality."};
            }
        } else {
            throw std::invalid_argument{"The chat context cannot estimate this message part."};
        }
    }
    return tokens;
}

namespace {

ContextUsage measure_context(const InferenceRequest &request, const InferenceTarget &target,
                             std::optional<quint64> chat_limit, bool explicit_output)
{
    ContextUsage usage;
    usage.capacity = chat_limit;
    const auto narrow = [](std::optional<quint64> &value, std::optional<quint64> limit) {
        if (limit)
            value = std::min(value.value_or(*limit), *limit);
    };
    const auto constrain = [&](const ModelDescriptor &model) {
        narrow(usage.capacity, model.contextTokens);
        narrow(usage.capacity, model.context_budget);
        narrow(usage.input_limit, model.max_input_tokens);
    };
    constrain(target.model.effective);
    if (target.model.discovered)
        constrain(*target.model.discovered);

    usage.reserved = request.options.max_output_tokens.value_or(0);
    if (usage.capacity) {
        if (!explicit_output)
            usage.reserved = std::min(usage.reserved, std::max<quint64>(1, *usage.capacity / 2));
        narrow(usage.input_limit, *usage.capacity - std::min(usage.reserved, *usage.capacity));
    } else {
        usage.capacity = usage.input_limit; // Separate input and output limits.
    }
    quint64 occupied = 4; // Reply framing.
    for (const auto &tool : request.tools)
        occupied += 8 + estimated_tokens(tool.name) + estimated_tokens(tool.description) + estimated_tokens(tool.inputSchema);
    for (const auto &state : request.continuation)
        occupied += 8 + (state.data.size() + 2) / 3;
    for (const auto &message : request.messages)
        occupied += estimated_message_tokens(message);
    usage.occupied = occupied;
    usage.estimated = true;
    return usage;
}

void apply_chat_context(InferenceRequest &request, const InferenceTarget &target, quint64 context, bool explicit_output)
{
    quint64 input_limit = context;
    const auto constrain = [&](const ModelDescriptor &model) {
        context = std::min(context, model.contextTokens.value_or(context));
        context = std::min(context, model.context_budget.value_or(context));
        input_limit = std::min(input_limit, model.max_input_tokens.value_or(input_limit));
    };
    constrain(target.model.effective);
    if (target.model.discovered)
        constrain(*target.model.discovered);

    auto &messages = request.messages;
    const auto history_begin = !messages.empty() && messages.front().role == Message::Role::System ? 1u : 0u;
    const auto first = messages.begin() + history_begin;
    const auto active = std::ranges::find(messages | std::views::reverse, Message::Role::User, &Message::role);
    if (active == messages.rend())
        throw std::invalid_argument{"A chat request has no user message."};
    auto history = active.base() - 1;
    quint64 input = 4;
    for (const auto &tool : request.tools)
        input += 8 + estimated_tokens(tool.name) + estimated_tokens(tool.description) + estimated_tokens(tool.inputSchema);
    for (const auto &state : request.continuation)
        input += 8 + (state.data.size() + 2) / 3;
    for (auto message = history; message != messages.end(); ++message)
        input += estimated_message_tokens(*message);
    if (history_begin)
        input += estimated_message_tokens(messages.front());
    if (input >= context || input > input_limit)
        throw std::invalid_argument{"The root prompt, tools, and active turn exceed the estimated chat context budget."};

    auto &output = *request.options.max_output_tokens;
    output = std::min(output, context - input);
    if (!explicit_output)
        output = std::min(output, std::max<quint64>(1, context / 2));
    input_limit = std::min(input_limit, context - output);
    while (history != first) {
        auto begin = history;
        quint64 turn = 0;
        do {
            --begin;
            turn += estimated_message_tokens(*begin);
        } while (begin != first && begin->role != Message::Role::User);
        if (begin->role != Message::Role::User || turn > input_limit - input)
            break;
        input += turn;
        history = begin;
    }
    messages.erase(first, history);
}

bool constrain_request(InferenceRequest &request, const InferenceTarget &target,
                       const execution::Registry::Lease &lease)
{
    const auto &effective = target.model.effective;
    const auto &policy = lease.policy();
    if (ExternalAttachments::present(request.messages)) {
        if (policy.purpose != execution::Purpose::Chat || request.stateless_helper)
            throw std::invalid_argument{"Only chat inference can send user-selected attachments."};
        qsizetype remaining = policy.budget.request_bytes;
        for (const auto &message : request.messages) {
            for (const auto &part : message.content) {
                const auto *attachment = std::get_if<AttachmentContent>(&part);
                if (!attachment)
                    continue;
                ExternalAttachments::validateDestination(*attachment, target.provider);
                if (attachment->storage() == AttachmentStorage::Memory && policy.storage != StoragePolicy::MemoryOnly)
                    throw std::invalid_argument{"Clipboard images require an in-memory execution."};
                if (message.role != Message::Role::User || !ExternalAttachments::supported(effective, attachment->type()))
                    throw std::invalid_argument{"This model does not support one of the selected attachments. Select a compatible model or remove the attachment."};
                remaining -= ((attachment->size() + 2) / 3) * 4 + 128;
                if (remaining < 0)
                    throw std::invalid_argument{"The attachments exceed the inference request size limit."};
            }
        }
    }
    InferenceOptions merged;
    const auto model_defaults = request.model_defaults.value_or(std::array{
        effective.defaults, target.provider.defaults, target.model.config.defaults});
    for (const auto &defaults : model_defaults)
        catalog::merge_options(merged, defaults);
    catalog::merge_options(merged, request.assistant_defaults);
    catalog::merge_options(merged, policy.task_defaults);
    if (!request.stateless_helper)
        catalog::merge_options(merged, policy.conversation_defaults);
    catalog::merge_options(merged, request.options);

    // Deployment constraints still apply if a catalog override raises a value.
    auto output_limit = std::min(lease.remainingOutputTokens(), policy.budget.per_attempt_output_tokens);
    auto constrain = [&](const ModelDescriptor &model) {
        for (const auto limit : {model.max_output_tokens, model.contextTokens, model.context_budget}) {
            if (limit)
                output_limit = std::min(output_limit, *limit);
        }
    };
    if (request.stateless_helper)
        output_limit = std::min<quint64>(output_limit, 4096);
    constrain(effective);
    if (target.model.discovered)
        constrain(*target.model.discovered);
    if (output_limit == 0 || (request.options.max_output_tokens && *request.options.max_output_tokens > output_limit))
        throw std::invalid_argument{"The inference output allowance is exhausted or exceeds a limit."};
    const bool output_configured = merged.max_output_tokens.has_value();
    merged.max_output_tokens = std::min(output_limit, merged.max_output_tokens.value_or(output_limit));

    if (merged.reasoning && (merged.reasoning->effort || merged.reasoning->provider_effort)) {
        const auto validate_effort = [&](const ModelDescriptor &model, bool require_advertised) {
            bool advertised = false;
            for (const auto &operation : model.operations) {
                if (operation.operation != request.operation)
                    continue;
                for (const auto &parameter : operation.parameters) {
                    if (parameter.parameter != InferenceParameter::ReasoningEffort)
                        continue;
                    advertised = true;
                    const auto value = catalog::parameter_value(merged, parameter);
                    if (parameter.support == Support::Unsupported ||
                        parameter.schema.value("rejected").toArray().contains(value) ||
                        (parameter.schema.value("enum").isArray() &&
                            !parameter.schema.value("enum").toArray().contains(value)))
                        throw std::invalid_argument{"The model does not accept this reasoning effort. Select Default or a supported effort."};
                }
            }
            if (require_advertised && !advertised)
                throw std::invalid_argument{"This model does not advertise reasoning effort. Select Default."};
        };
        validate_effort(effective, request.preserve_context);
        if (target.model.discovered)
            validate_effort(*target.model.discovered, false);
    }

    using Feature = OperationDescriptor::Feature;
    const auto operation = std::ranges::find(effective.operations, request.operation, &OperationDescriptor::operation);
    if (!effective.operations.empty() && operation == effective.operations.end())
        throw std::invalid_argument{"The model does not expose the requested operation."};
    if (operation != effective.operations.end()) {
        auto check_feature = [&](Feature feature, bool used) {
            const auto entry = std::ranges::find(operation->features, feature,
                &OperationDescriptor::FeatureSupport::feature);
            if (used && entry != operation->features.end() && entry->support == Support::Unsupported)
                throw std::invalid_argument{"The model does not support a requested inference feature."};
        };
        check_feature(Feature::StreamingOutput, merged.streaming.value_or(false));
        check_feature(Feature::ToolCalling, !request.tools.empty());
        check_feature(Feature::Reasoning, merged.reasoning.has_value());
        if (!accepts_text_exchange(*operation))
            throw std::invalid_argument{"The model does not expose text input and output together."};
    }
    request.options = std::move(merged);
    return output_configured;
}

class AccountingSink final : public IInferenceEventSink {
public:
    AccountingSink(IInferenceEventSink &sink, Attempt &attempt, quint64 output_limit, Deadline deadline,
                   const SessionLog &session_log, bool streaming, const std::string &log_id)
        : sink_{sink}, attempt_{attempt}, output_limit_{output_limit}, deadline_{deadline},
          session_log_{session_log}, streaming_{streaming}, log_id_{log_id} {}

    void start()
    {
        attempt_.started_at = QDateTime::currentMSecsSinceEpoch();
        start_ = Clock::now();
    }

    bool started() const { return start_.has_value(); }

    void finish()
    {
        auto &statistics = attempt_.statistics;
        statistics.elapsed = elapsed();
        auto &usage = statistics.usage;
        if (usage.inputTokens && usage.cachedTokens && *usage.cachedTokens > *usage.inputTokens)
            usage.cachedTokens.reset();
        if (usage.outputTokens && usage.reasoning_tokens && *usage.reasoning_tokens > *usage.outputTokens)
            usage.reasoning_tokens.reset();
        if (usage.inputTokens && usage.outputTokens &&
            *usage.inputTokens <= quint64(std::numeric_limits<qint64>::max()) - *usage.outputTokens) {
            const auto inclusive = *usage.inputTokens + *usage.outputTokens;
            if (!usage.total_tokens || *usage.total_tokens < inclusive)
                usage.total_tokens = inclusive;
        }
    }

    QCoro::Task<void> publish(InferenceEvent event, std::stop_token cancellation) override
    {
        auto &statistics = attempt_.statistics;
        if (const auto *snapshot = std::get_if<InferenceStatistics>(&event.payload)) {
            merge_statistics(statistics, *snapshot);
            if (statistics.usage.outputTokens && *statistics.usage.outputTokens > output_limit_)
                throw std::runtime_error{"The inference server exceeded the requested output token budget."};
        } else if (!statistics.time_to_first_token &&
                   (std::holds_alternative<InferenceEvent::TextDelta>(event.payload) ||
                    std::holds_alternative<InferenceEvent::ReasoningDelta>(event.payload) ||
                    std::holds_alternative<InferenceEvent::ToolDelta>(event.payload) ||
                    std::holds_alternative<Content>(event.payload))) {
            statistics.time_to_first_token = elapsed();
            LFLOG_TRACE << "Inference " << log_id_
                        << " received first output after " << statistics.time_to_first_token->count() << " ms";
        }
        if (cancellation.stop_requested() || expired(deadline_))
            throw std::runtime_error{"Inference was interrupted."};
        if (session_log_.tracePrivateData()) {
            if (const auto *delta = std::get_if<InferenceEvent::TextDelta>(&event.payload))
                traceOutput(QStringLiteral("response"), delta->text);
            else if (const auto *delta = std::get_if<InferenceEvent::ReasoningDelta>(&event.payload))
                traceOutput(QStringLiteral("reasoning"), delta->text);
            else if (const auto *content = !streaming_ ? std::get_if<Content>(&event.payload) : nullptr) {
                if (const auto *text = std::get_if<TextContent>(content))
                    traceOutput(QStringLiteral("response"), text->text);
                else if (const auto *reasoning = std::get_if<ReasoningContent>(content))
                    traceOutput(QStringLiteral("reasoning"), reasoning->text);
            }
        }
        co_await sink_.publish(std::move(event), cancellation);
    }

private:
    void traceOutput(const QString &kind, const QString &text) const
    {
        session_log_.trace(QStringLiteral("Inference %1 %2").arg(attempt_.id.value.toString(QUuid::WithoutBraces), kind),
            QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact)));
    }

    Milliseconds elapsed() const { return std::chrono::duration_cast<Milliseconds>(Clock::now() - *start_); }

    IInferenceEventSink &sink_;
    Attempt &attempt_;
    quint64 output_limit_;
    Deadline deadline_;
    const SessionLog &session_log_;
    bool streaming_;
    const std::string &log_id_;
    std::optional<Clock::time_point> start_;
};

class Service final : public IInferenceService {
public:
    Service(QString database_path, execution::Registry &registry, Accounting &accounting, SessionLog session_log,
            CatalogAuthorization catalog, IModelService *models)
        : database_path_{std::move(database_path)}, registry_{registry}, accounting_{accounting},
          session_log_{std::move(session_log)}, catalog_{std::move(catalog)}, models_{models} {}

    QCoro::Task<std::optional<std::array<InferenceOptions, 3>>> snapshotDefaults(ModelId model) override
    {
        const auto target = co_await load_inference_target(database_path_, std::move(model), false);
        co_return std::array{target.model.effective.defaults, target.provider.defaults, target.model.config.defaults};
    }

    QCoro::Task<ContextUsage> previewContext(InferenceRequest request, ExecutionContext context) override
    {
        LFLOG_TRACE << "Measuring model context for execution " << context.id.value.toString(QUuid::WithoutBraces).toStdString()
                    << ", local measurement=" << context.local_measurement << ", messages=" << request.messages.size();
        auto lease = registry_.acquire(context.id, request.model);
        auto target = co_await load_inference_target(database_path_, request.model, false);
        if (!context.local_measurement && models_ && lease.policy().storage != StoragePolicy::Persistent &&
            ExternalAttachments::present(request.messages)) {
            const auto observed = co_await models_->refreshCapabilities(request.model, lease.policy().storage,
                false, context.cancellation);
            if (observed)
                target.model = catalog::resolve_model(std::move(target.model.config), observed);
        }
        const bool output_configured = constrain_request(request, target, lease);
        auto usage = measure_context(request, target, lease.policy().chat_context_tokens, output_configured);
        LFLOG_TRACE << "Model context measurement, input tokens=" << usage.occupied.value_or(0)
                    << ", input limit=" << usage.input_limit.value_or(0)
                    << ", capacity=" << usage.capacity.value_or(0)
                    << ", reserved output tokens=" << usage.reserved
                    << ", estimated=" << usage.estimated << ", overflows=" << usage.overflows();
        co_return usage;
    }

    QCoro::Task<AnswerInfo> conversationUsage(ConversationId id, ExecutionId interaction, StoragePolicy storage) override
    {
        co_return co_await accounting_.conversationUsage(id, interaction, storage);
    }

    void forgetConversationUsage(ConversationId id) override { accounting_.forgetConversation(id); }
    void forgetInteractionUsage(ExecutionId id) override { accounting_.forgetInteraction(id); }

    QCoro::Task<InferenceResult> infer(InferenceId id, InferenceRequest request,
        IInferenceEventSink &events, ExecutionContext context) override
    {
        const auto log_id = id.value.toString(QUuid::WithoutBraces).toStdString();
        LFLOG_DEBUG << "Preparing inference " << log_id
                    << ", execution=" << context.id.value.toString(QUuid::WithoutBraces).toStdString()
                    << ", provider=" << request.model.provider.value.toString(QUuid::WithoutBraces).toStdString()
                    << ", model=" << request.model.model.toStdString()
                    << ", stateless helper=" << request.stateless_helper
                    << ", messages=" << request.messages.size();
        const auto start = Clock::now();
        try {
            auto result = co_await invoke(id, std::move(request), events, context, log_id);
            const auto elapsed = std::chrono::duration_cast<Milliseconds>(Clock::now() - start).count();
            using Reason = InferenceResult::FinishReason;
            const auto reason = result.finish_reason;
            if (reason == Reason::Completed || reason == Reason::ToolCalls) {
                LFLOG_INFO << "Inference " << log_id << " finished after " << elapsed << " ms (" << finish_description(reason) << ')';
            } else {
                LFLOG_WARN << "Inference " << log_id << " finished after " << elapsed << " ms (" << finish_description(reason) << ')';
            }
            co_return result;
        } catch (const std::exception &error) {
            if (context.cancellation.stop_requested() || registry_.cancelled(context.id)) {
                LFLOG_INFO << "Inference " << log_id << " cancelled";
            } else {
                LFLOG_WARN << "Inference " << log_id << " failed: " << error.what();
            }
            throw;
        } catch (...) {
            LFLOG_ERROR << "Inference " << log_id << " failed with an unexpected error";
            throw;
        }
    }

private:
    QCoro::Task<InferenceResult> invoke(InferenceId id, InferenceRequest request,
        IInferenceEventSink &events, ExecutionContext context, const std::string &log_id)
    {
        if (!id.isValid())
            throw std::invalid_argument{"Invalid inference invocation ID."};
        auto lease = registry_.acquire(context.id, request.model);
        const auto &policy = lease.policy();
        auto deadline = lease.deadline();
        if (context.deadline && (!deadline || *context.deadline < *deadline))
            deadline = context.deadline;
        const auto registry_stop = lease.cancellation();
        std::stop_source linked;
        const auto stop = [&linked] { linked.request_stop(); };
        const std::stop_callback registry_callback{registry_stop, stop};
        const std::stop_callback caller_callback{context.cancellation, stop};
        const auto stopped = [&] {
            return linked.stop_requested() || expired(deadline);
        };
        if (stopped())
            throw std::runtime_error{"Inference was interrupted before dispatch."};
        QTimer timer;
        timer.setSingleShot(true);
        timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer, &QTimer::timeout, &timer, stop);
        if (deadline)
            timer.start(std::max(Milliseconds::zero(), std::chrono::ceil<Milliseconds>(*deadline - Clock::now())));

        // Resolve current settings once per actual request, including the
        // destination's classification and credentials. No caller-supplied URL.
        const auto model = request.model;
        std::optional<ModelDescriptor> observed;
        if (models_)
            observed = co_await models_->refreshCapabilities(model, policy.storage, false, linked.get_token());
        auto target = co_await load_inference_target(database_path_, model);
        if (observed && policy.storage != StoragePolicy::Persistent)
            target.model = catalog::resolve_model(std::move(target.model.config), observed);
        if (stopped())
            throw std::runtime_error{"Inference was interrupted before dispatch."};
        LFLOG_TRACE << "Inference " << log_id << " resolved model, provider type=" << target.provider.type.toStdString()
                    << ", deployment=" << int(target.provider.deployment)
                    << ", load state=" << int(target.model.effective.loadState)
                    << ", refreshed capabilities=" << observed.has_value();
        if (request.disable_local_template_thinking &&
            (!request.stateless_helper || target.provider.deployment != ProviderConfig::Deployment::LocalLibrary))
            throw std::invalid_argument{"The template override requires an embedded stateless helper."};
        const bool media = ExternalAttachments::present(request.messages);
        const auto asks_effort = [](const InferenceOptions &options) {
            return options.reasoning && (options.reasoning->effort || options.reasoning->provider_effort);
        };
        const bool explicit_feature = media || asks_effort(request.options) ||
            (!request.stateless_helper && asks_effort(policy.conversation_defaults));
        const auto &deployment = target.model.discovered;
        if (models_ && explicit_feature && deployment && deployment->metadata.value("llama_cpp").toBool()) {
            using State = ModelDescriptor::LoadState;
            const auto prior_state = deployment->loadState;
            if (prior_state == State::Unloaded || prior_state == State::Loading) {
                for (const auto &message : request.messages)
                    for (const auto &part : message.content)
                        if (const auto *attachment = std::get_if<AttachmentContent>(&part))
                            ExternalAttachments::validateDestination(*attachment, target.provider);
                LFLOG_DEBUG << "Inference " << log_id << " waiting for provider model capabilities, load state="
                            << int(prior_state);
                if (prior_state == State::Unloaded)
                    co_await openai::load_for_inference(target.provider, target.secret, model, linked.get_token());
                const auto load_deadline = Clock::now() + std::chrono::seconds{12};
                while (!stopped() && Clock::now() < load_deadline) {
                    const auto refreshed = co_await models_->refreshCapabilities(model, policy.storage, true, linked.get_token());
                    if (refreshed && refreshed->loadState == State::Loaded &&
                        !refreshed->metadata.value("props_provisional").toBool() &&
                        refreshed->metadata.contains("props_observed_at")) {
                        auto current = co_await load_inference_target(database_path_, model);
                        if (current.provider.endpoint != target.provider.endpoint ||
                            current.provider.options != target.provider.options || current.secret != target.secret)
                            throw std::runtime_error{"Provider settings changed while the model was loading."};
                        current.model = catalog::resolve_model(std::move(current.model.config), refreshed);
                        target = std::move(current);
                        break;
                    }
                    if (refreshed && refreshed->loadState == State::Failed)
                        throw std::runtime_error{"The inference provider failed to load the selected model."};
                    co_await QCoro::sleepFor(Milliseconds{250});
                }
                if (stopped() || target.model.effective.loadState != State::Loaded)
                    throw std::runtime_error{"The selected model's capabilities could not be validated after loading."};
            }
        }
        if (media && models_) {
            for (const auto &message : request.messages)
                for (const auto &part : message.content)
                    if (const auto *attachment = std::get_if<AttachmentContent>(&part);
                        attachment && !ExternalAttachments::verified(target.model.effective, attachment->type()))
                        throw std::invalid_argument{"The provider's current support for an attachment could not be verified. Select a compatible model or remove the attachment."};
        }
        if (!request.tools.empty() && (!catalog_ || !catalog_(context.id, id, request.tools)))
            throw std::invalid_argument{"Inference tools do not match the authorized invocation catalog."};
        const bool tool_content = std::ranges::any_of(request.messages, [](const auto &message) {
            return message.role == Message::Role::Tool ||
                std::ranges::any_of(message.content, [](const auto &part) {
                    return std::holds_alternative<ToolCallContent>(part) || std::holds_alternative<ToolResultContent>(part);
                });
        });
        if (request.stateless_helper && (!request.tools.empty() || tool_content))
            throw std::invalid_argument{"Assistant helpers cannot execute tools."};
        if ((!request.tools.empty() || tool_content) && !private_inference_provider(target.provider.deployment))
            throw std::invalid_argument{"The execution does not authorize external transfer of tool declarations or exchanges."};
        const bool explicit_output = request.options.max_output_tokens ||
            (!request.stateless_helper && policy.conversation_defaults.max_output_tokens);
        const bool output_configured = constrain_request(request, target, lease);
        const auto has_context_limit = [](const ModelDescriptor &model) {
            return model.contextTokens || model.context_budget || model.max_input_tokens;
        };
        if (request.preserve_context) {
            const auto context_usage = measure_context(request, target, policy.chat_context_tokens, output_configured);
            LFLOG_TRACE << "Inference " << log_id << " preserved-context check, input tokens="
                        << context_usage.occupied.value_or(0) << ", input limit=" << context_usage.input_limit.value_or(0)
                        << ", reserved output tokens=" << context_usage.reserved
                        << ", overflows=" << context_usage.overflows();
            if (context_usage.overflows())
                throw std::invalid_argument{"The estimated input and reply reservation exceed this model’s context. Shorten the draft, change models, or manage context."};
            request.options.max_output_tokens = context_usage.reserved;
        } else if ((policy.purpose == execution::Purpose::Chat || request.stateless_helper) &&
            (policy.chat_context_tokens || has_context_limit(target.model.effective) ||
             (target.model.discovered && has_context_limit(*target.model.discovered))))
            apply_chat_context(request, target, policy.chat_context_tokens.value_or(1'000'000), explicit_output);
        const auto streaming = request.options.streaming.value_or(false);
        auto output_policy = request.input_policy;
        output_policy.restrictWith(context.input_policy);
        for (const auto &message : request.messages)
            for (const auto &part : message.content)
                if (const auto *result = std::get_if<ToolResultContent>(&part))
                    output_policy.restrictWith(result->policy);
        const bool content_logging = !policy.context_maintenance && !policy.suppress_content_logging &&
            output_policy.retention == ContentRetention::PersistentAllowed &&
            target.provider.deployment != ProviderConfig::Deployment::LocalLibrary;
        const bool log_request = content_logging && !media;
        const SessionLog no_content_log;
        Attempt attempt{id, policy.interaction.value_or(context.id), request.model,
            request.stateless_helper ? execution::Purpose::Helper : policy.purpose,
            request.stateless_helper && !request.attribute_helper ? std::nullopt : policy.conversation, 0};
        const auto output_tokens = *request.options.max_output_tokens;
        LFLOG_TRACE << "Inference " << log_id << " request constrained, output tokens=" << output_tokens
                    << ", streaming=" << streaming << ", content diagnostics allowed=" << content_logging
                    << ", request byte limit=" << policy.budget.request_bytes
                    << ", response byte limit=" << policy.budget.response_bytes;
        AccountingSink sink(events, attempt, output_tokens, deadline, content_logging ? session_log_ : no_content_log, streaming, log_id);
        openai::Dispatch dispatch{policy.external_endpoints, policy.budget.request_bytes, policy.budget.response_bytes,
            policy.budget.inactivity,
            [&](const QByteArray &body) {
                if (stopped())
                    throw std::runtime_error{"Inference was interrupted before dispatch."};
                LFLOG_TRACE << "Inference " << log_id << " authorizing dispatch, encoded bytes=" << body.size();
                lease.charge(id, output_tokens);
                sink.start();
                LFLOG_INFO << "Dispatching inference " << log_id << " to model " << model.model.toStdString()
                           << " with " << output_tokens << " reserved output tokens, streaming=" << streaming;
                if (log_request && session_log_.tracePrivateData())
                    session_log_.trace(QStringLiteral("Inference %1 outbound JSON").arg(id.value.toString(QUuid::WithoutBraces)),
                                       QString::fromUtf8(body));
            }};
        InferenceResult result;
        std::exception_ptr failure;
        try {
            const ExecutionContext invocation{context.id, linked.get_token(), deadline};
#ifdef GLORIOSUS_LOCAL_LLAMA
            if (target.provider.type == QLatin1String(embedded_llama_type)) {
                if (!target.secret.isEmpty())
                    throw std::invalid_argument{"Embedded llama does not accept API credentials."};
                auto *manager = local_residency_manager(models_);
                if (!manager) {
                    if (!local_manager_)
                        local_manager_ = std::make_unique<local_llama::ResidencyManager>();
                    manager = local_manager_.get();
                }
                EmbeddedLlamaProvider provider{std::move(target), database_path_, *manager, dispatch};
                result = co_await provider.infer(std::move(request), sink, invocation);
            } else
#endif
            {
                if (target.provider.type != QLatin1String(catalog::openai_compatible))
                    throw std::invalid_argument{"The selected inference protocol is unavailable."};
                openai::Provider provider{std::move(target.provider), std::move(target.secret), std::move(dispatch)};
                result = co_await provider.infer(std::move(request), sink, invocation);
            }
            merge_statistics(attempt.statistics, result.statistics);
            if (stopped())
                throw std::runtime_error{"Inference was interrupted."};
            attempt.outcome = Outcome::Completed;
        } catch (...) {
            if (registry_stop.stop_requested() || context.cancellation.stop_requested()) {
                attempt.outcome = Outcome::Cancelled;
                failure = std::make_exception_ptr(std::runtime_error{"Inference was cancelled."});
            } else if (stopped()) {
                failure = std::make_exception_ptr(std::runtime_error{"Inference exceeded its execution deadline."});
            } else {
                failure = content_logging ? std::current_exception() :
                    std::make_exception_ptr(std::runtime_error{"Inference with restricted content failed."});
            }
        }
        if (models_ && sink.started() && !stopped()) {
            try {
                co_await models_->refreshCapabilities(model, policy.storage, true, linked.get_token());
            } catch (const std::exception &) {
                // Inference already completed. Metadata failures do not change its outcome.
            }
        }
        timer.stop();

        if (sink.started()) {
            sink.finish();
            result.statistics = attempt.statistics;
            co_await accounting_.record(std::move(attempt), policy.storage);
        }
        if (failure)
            std::rethrow_exception(failure);
        result.output_policy.restrictWith(output_policy);
        co_return result;
    }

    QString database_path_;
    execution::Registry &registry_;
    Accounting &accounting_;
    SessionLog session_log_;
    CatalogAuthorization catalog_;
    IModelService *models_;
#ifdef GLORIOSUS_LOCAL_LLAMA
    std::unique_ptr<local_llama::ResidencyManager> local_manager_;
#endif
};

} // namespace

std::unique_ptr<IInferenceService> make_service(QString database_path, execution::Registry &registry,
                                                Accounting &accounting, SessionLog session_log, CatalogAuthorization catalog, IModelService *models)
{
    return std::make_unique<Service>(std::move(database_path), registry, accounting, std::move(session_log), std::move(catalog), models);
}

} // namespace gloriosus::inference
