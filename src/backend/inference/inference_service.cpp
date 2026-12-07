#include "inference_service.h"

#include "accounting.h"
#include "openai_compatible/openai_provider.h"
#include "../models/catalog_values.h"
#include "../models/model_service.h"

#include <QDateTime>
#include <QTimer>

#include <algorithm>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

namespace gloriosus::inference {
namespace {

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;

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
    auto output_limit = lease.remainingOutputTokens();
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
        const auto text = Modality::Text;
        if (!operation->combinations.empty() && std::ranges::none_of(operation->combinations, [&](const auto &mode) {
            const bool text_input = std::ranges::find(mode.requiredInput, text) != mode.requiredInput.end() ||
                std::ranges::find(mode.optionalInput, text) != mode.optionalInput.end();
            const bool requires_other = std::ranges::any_of(mode.requiredInput, [text](Modality input) {
                return input != text;
            });
            const bool text_output = mode.output.empty() || std::ranges::find(mode.output, text) != mode.output.end();
            return !requires_other && text_output && (text_input ||
                (mode.requiredInput.empty() && mode.optionalInput.empty()));
        }))
            throw std::invalid_argument{"The model does not expose text input and output together."};
    }
    request.options = std::move(merged);
}

class AccountingSink final : public IInferenceEventSink {
public:
    AccountingSink(IInferenceEventSink &sink, Attempt &attempt, quint64 output_limit, Clock::time_point deadline)
        : sink_{sink}, attempt_{attempt}, output_limit_{output_limit}, deadline_{deadline} {}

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
        }
        if (cancellation.stop_requested() || Clock::now() >= deadline_)
            throw std::runtime_error{"Inference was interrupted."};
        co_await sink_.publish(std::move(event), cancellation);
    }

private:
    Milliseconds elapsed() const { return std::chrono::duration_cast<Milliseconds>(Clock::now() - *start_); }

    IInferenceEventSink &sink_;
    Attempt &attempt_;
    quint64 output_limit_;
    Clock::time_point deadline_;
    std::optional<Clock::time_point> start_;
};

class Service final : public IInferenceService {
public:
    Service(QString database_path, execution::Registry &registry, Accounting &accounting)
        : database_path_{std::move(database_path)}, registry_{registry}, accounting_{accounting} {}

    QCoro::Task<InferenceResult> infer(InferenceId id, InferenceRequest request,
        IInferenceEventSink &events, ExecutionContext context) override
    {
        if (!id.isValid())
            throw std::invalid_argument{"Invalid inference invocation ID."};
        auto lease = registry_.acquire(context.id, request.model);
        const auto &policy = lease.policy();
        const auto deadline = std::min(lease.deadline(), context.deadline.value_or(lease.deadline()));
        const auto registry_stop = lease.cancellation();
        std::stop_source linked;
        const auto stop = [&linked] { linked.request_stop(); };
        const std::stop_callback registry_callback{registry_stop, stop};
        const std::stop_callback caller_callback{context.cancellation, stop};
        const auto stopped = [&] {
            return linked.stop_requested() || Clock::now() >= deadline;
        };
        if (stopped())
            throw std::runtime_error{"Inference was interrupted before dispatch."};
        QTimer timer;
        timer.setSingleShot(true);
        timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer, &QTimer::timeout, &timer, stop);
        timer.start(std::max(Milliseconds::zero(), std::chrono::ceil<Milliseconds>(deadline - Clock::now())));

        // Resolve current settings once per actual request, including the
        // destination's classification and credentials. No caller-supplied URL.
        auto target = co_await load_inference_target(database_path_, request.model);
        if (stopped())
            throw std::runtime_error{"Inference was interrupted before dispatch."};
        constrain_request(request, target, lease);

        Attempt attempt{id, context.id, request.model, policy.purpose, policy.conversation, 0};
        const auto output_tokens = *request.options.max_output_tokens;
        AccountingSink sink(events, attempt, output_tokens, deadline);
        openai::Dispatch dispatch{policy.external_endpoints, policy.budget.request_bytes, policy.budget.response_bytes,
            policy.budget.inactivity,
            [&] {
                if (stopped())
                    throw std::runtime_error{"Inference was interrupted before dispatch."};
                lease.charge(id, output_tokens);
                sink.start();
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
};

} // namespace

std::unique_ptr<IInferenceService> make_service(QString database_path, execution::Registry &registry,
                                                Accounting &accounting)
{
    return std::make_unique<Service>(std::move(database_path), registry, accounting);
}

} // namespace gloriosus::inference
