#include "inference_service.h"

#include "accounting.h"
#include "openai_compatible/openai_provider.h"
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

quint64 estimated_tokens(const QString &text)
{
    return (text.toUtf8().size() + 2) / 3;
}

quint64 estimated_tokens(const QJsonValue &value)
{
    return (QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact).size() + 2) / 3;
}

quint64 estimated_message_tokens(const Message &message)
{
    quint64 tokens = 8; // Message framing and role.
    for (const auto &part : message.content) {
        if (const auto *text = std::get_if<TextContent>(&part)) {
            tokens += estimated_tokens(text->text);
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

void merge_options(InferenceOptions &current, const InferenceOptions &next)
{
    auto apply = [](auto &current, const auto &next) {
        if (next)
            current = next;
    };
    apply(current.temperature, next.temperature);
    apply(current.top_p, next.top_p);
    apply(current.top_k, next.top_k);
    apply(current.max_output_tokens, next.max_output_tokens);
    apply(current.frequency_penalty, next.frequency_penalty);
    apply(current.presence_penalty, next.presence_penalty);
    apply(current.repetition_penalty, next.repetition_penalty);
    apply(current.seed, next.seed);
    apply(current.streaming, next.streaming);
    apply(current.parallel_tool_calls, next.parallel_tool_calls);
    if (next.reasoning) {
        if (!current.reasoning)
            current.reasoning.emplace();
        apply(current.reasoning->enabled, next.reasoning->enabled);
        apply(current.reasoning->effort, next.reasoning->effort);
        apply(current.reasoning->token_budget, next.reasoning->token_budget);
    }
    for (auto it = next.extensions.begin(); it != next.extensions.end(); ++it)
        current.extensions.insert(it.key(), it.value());
}

void constrain_request(InferenceRequest &request, const InferenceTarget &target,
                       const execution::Registry::Lease &lease)
{
    const auto &effective = target.model.effective;
    const auto &policy = lease.policy();
    InferenceOptions merged;
    const InferenceOptions *layers[]{&effective.defaults, &target.provider.defaults, &target.model.config.defaults,
        &policy.task_defaults, &policy.conversation_defaults, &request.options};
    for (const auto *defaults : layers)
        merge_options(merged, *defaults);

    // Deployment constraints still apply if a catalog override raises a value.
    auto output_limit = std::min(lease.remainingOutputTokens(), policy.budget.per_attempt_output_tokens);
    auto constrain = [&](const ModelDescriptor &model) {
        for (const auto limit : {model.max_output_tokens, model.contextTokens, model.context_budget}) {
            if (limit)
                output_limit = std::min(output_limit, *limit);
        }
    };
    constrain(effective);
    if (target.model.discovered)
        constrain(*target.model.discovered);
    if (output_limit == 0 || (request.options.max_output_tokens && *request.options.max_output_tokens > output_limit))
        throw std::invalid_argument{"The inference output allowance is exhausted or exceeds a limit."};
    merged.max_output_tokens = std::min(output_limit, merged.max_output_tokens.value_or(output_limit));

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
        const auto *delta = std::get_if<InferenceEvent::ReasoningDelta>(&event.payload);
        const auto *content = !streaming_ ? std::get_if<Content>(&event.payload) : nullptr;
        const auto *final_reasoning = content ? std::get_if<ReasoningContent>(content) : nullptr;
        if ((delta || final_reasoning) && session_log_.tracePrivateData()) {
            const auto &text = delta ? delta->text : final_reasoning->text;
            session_log_.trace(QStringLiteral("Inference %1 reasoning").arg(attempt_.id.value.toString(QUuid::WithoutBraces)),
                QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact)));
        }
        co_await sink_.publish(std::move(event), cancellation);
    }

private:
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
            CatalogAuthorization catalog)
        : database_path_{std::move(database_path)}, registry_{registry}, accounting_{accounting},
          session_log_{std::move(session_log)}, catalog_{std::move(catalog)} {}

    QCoro::Task<InferenceResult> infer(InferenceId id, InferenceRequest request,
        IInferenceEventSink &events, ExecutionContext context) override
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
        auto target = co_await load_inference_target(database_path_, request.model);
        if (stopped())
            throw std::runtime_error{"Inference was interrupted before dispatch."};
        if (!request.tools.empty() && (!catalog_ || !catalog_(context.id, id, request.tools)))
            throw std::invalid_argument{"Inference tools do not match the authorized invocation catalog."};
        const bool tool_content = std::ranges::any_of(request.messages, [](const auto &message) {
            return message.role == Message::Role::Tool ||
                std::ranges::any_of(message.content, [](const auto &part) {
                    return std::holds_alternative<ToolCallContent>(part) || std::holds_alternative<ToolResultContent>(part);
                });
        });
        if ((!request.tools.empty() || tool_content) && target.provider.deployment != ProviderConfig::Deployment::LocalServer)
            throw std::invalid_argument{"The execution does not authorize external transfer of tool declarations or exchanges."};
        const bool explicit_output = request.options.max_output_tokens || policy.conversation_defaults.max_output_tokens;
        constrain_request(request, target, lease);
        const auto has_context_limit = [](const ModelDescriptor &model) {
            return model.contextTokens || model.context_budget || model.max_input_tokens;
        };
        if (policy.purpose == execution::Purpose::Chat &&
            (policy.chat_context_tokens || has_context_limit(target.model.effective) ||
             (target.model.discovered && has_context_limit(*target.model.discovered))))
            apply_chat_context(request, target, policy.chat_context_tokens.value_or(1'000'000), explicit_output);
        const auto streaming = request.options.streaming.value_or(false);
        const std::string log_id = policy.storage == StoragePolicy::Persistent
            ? id.value.toString(QUuid::WithoutBraces).toStdString() : "[private]";
        LFLOG_TRACE << "Inference " << log_id
                    << " resolved provider type=" << target.provider.type.toStdString()
                    << ", private deployment=" << (target.provider.deployment == ProviderConfig::Deployment::LocalServer)
                    << ", streaming=" << request.options.streaming.value_or(false);

        Attempt attempt{id, context.id, request.model, policy.purpose, policy.conversation, 0};
        const auto output_tokens = *request.options.max_output_tokens;
        AccountingSink sink(events, attempt, output_tokens, deadline, session_log_, streaming, log_id);
        openai::Dispatch dispatch{policy.external_endpoints, policy.budget.request_bytes, policy.budget.response_bytes,
            policy.budget.inactivity,
            [&](const QByteArray &body) {
                if (stopped())
                    throw std::runtime_error{"Inference was interrupted before dispatch."};
                lease.charge(id, output_tokens);
                sink.start();
                LFLOG_DEBUG << "Dispatching inference " << log_id
                            << " with " << output_tokens << " reserved output tokens";
                if (session_log_.tracePrivateData())
                    session_log_.trace(QStringLiteral("Inference %1 outbound JSON").arg(id.value.toString(QUuid::WithoutBraces)),
                                       QString::fromUtf8(body));
            }};
        if (target.provider.type != QLatin1String(catalog::openai_compatible))
            throw std::invalid_argument{"The selected inference protocol is unavailable."};
        openai::Provider provider{std::move(target.provider), std::move(target.secret), std::move(dispatch)};
        IModelProvider &adapter = provider;
        InferenceResult result;
        std::exception_ptr failure;
        try {
            result = co_await adapter.infer(std::move(request), sink,
                ExecutionContext{context.id, linked.get_token(), deadline});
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
                failure = std::current_exception();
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
        co_return result;
    }

private:
    QString database_path_;
    execution::Registry &registry_;
    Accounting &accounting_;
    SessionLog session_log_;
    CatalogAuthorization catalog_;
};

} // namespace

std::unique_ptr<IInferenceService> make_service(QString database_path, execution::Registry &registry,
                                                Accounting &accounting, SessionLog session_log, CatalogAuthorization catalog)
{
    return std::make_unique<Service>(std::move(database_path), registry, accounting, std::move(session_log), std::move(catalog));
}

} // namespace gloriosus::inference
