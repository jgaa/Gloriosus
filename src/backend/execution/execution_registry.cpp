#include "execution_registry.h"

#include "../models/catalog_values.h"

#include <gloriosus/logging.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace gloriosus::execution {

ExecutionId Registry::registerExecution(Policy policy)
{
    using namespace std::chrono_literals;
    const auto &budget = policy.budget;
    const auto reject = [](const char *reason) {
        LFLOG_TRACE << "Inference execution registration rejected: " << reason;
        throw std::invalid_argument{"Invalid inference execution policy."};
    };
    LFLOG_TRACE << "Registering inference execution, purpose=" << int(policy.purpose)
                << ", storage=" << int(policy.storage) << ", models=" << policy.models.size()
                << ", existing conversation=" << policy.conversation.has_value()
                << ", parent interaction=" << policy.interaction.has_value()
                << ", context maintenance=" << policy.context_maintenance
                << ", duration ms=" << (budget.duration ? budget.duration->count() : -1)
                << ", inactivity ms=" << budget.inactivity.count()
                << ", output tokens=" << budget.output_tokens
                << ", tokens per attempt=" << budget.per_attempt_output_tokens
                << ", attempt limit=" << budget.attempts
                << ", request bytes=" << budget.request_bytes << ", response bytes=" << budget.response_bytes;
    if (policy.models.empty() || policy.models.size() > 256 || policy.external_endpoints.size() > 256)
        reject("expected 1–256 authorized models and at most 256 external endpoints");
    if ((budget.duration && (*budget.duration <= 0ms || *budget.duration > 1h)) ||
        budget.inactivity <= 0ms || budget.inactivity > 1h)
        reject("execution duration and inactivity limits must be positive and at most one hour");
    if (budget.attempts == 0 || budget.attempts > 256 || budget.per_attempt_output_tokens == 0 ||
        budget.per_attempt_output_tokens > 1'000'000 || budget.output_tokens == 0 || budget.output_tokens > 1'000'000)
        reject("attempt count or output token budget is out of range");
    if (budget.request_bytes <= 0 || budget.request_bytes > 8 * 1024 * 1024 ||
        budget.response_bytes <= 0 || budget.response_bytes > 16 * 1024 * 1024)
        reject("request or response byte budget is out of range");
    if (budget.tool_calls > 64 || budget.tool_bytes < 0 || budget.tool_bytes > 4 * 1024 * 1024 ||
        budget.tool_duration <= 0ms || budget.tool_duration > 60s || policy.tools.size() > 32)
        reject("tool permissions or budgets are out of range");
    if (policy.conversation && !policy.conversation->isValid())
        reject("conversation ID is invalid");
    if (policy.context_maintenance && (!policy.interaction || policy.purpose != Purpose::Helper))
        reject("context maintenance requires a parent interaction and helper purpose");
    if (policy.interaction && (!policy.interaction->isValid() || !policy.conversation || policy.purpose != Purpose::Helper))
        reject("parented helper requires a valid interaction ID and conversation");
    if (policy.chat_context_tokens && (*policy.chat_context_tokens == 0 || *policy.chat_context_tokens > 1'000'000))
        reject("chat context token budget is out of range");
    if (policy.purpose != Purpose::Chat && policy.purpose != Purpose::Helper)
        reject("unsupported execution purpose");
    if (policy.storage != StoragePolicy::Persistent && policy.storage != StoragePolicy::Temporary &&
        policy.storage != StoragePolicy::MemoryOnly)
        reject("unsupported storage policy");

    for (const auto &model : policy.models)
        catalog::validate(model);
    for (const auto &url : policy.external_endpoints) {
        if (!url.isValid() || url.scheme() != QStringLiteral("https") || url.host().isEmpty() ||
            url.authority().contains(u'@') || url.hasQuery() || url.hasFragment() || url.port() == 0)
            throw std::invalid_argument{"Invalid authorized inference endpoint."};
    }

    const ExecutionId id{QUuid::createUuid()};
    const auto expires = budget.duration ? std::optional{std::chrono::steady_clock::now() + *budget.duration}
                                         : std::nullopt;
    active_.emplace(id.value, std::make_shared<State>(State{std::move(policy), expires}));
    return id;
}

Registry::Lease Registry::acquire(ExecutionId id, const ModelId &model)
{
    const auto execution = active_.find(id.value);
    if (execution == active_.end()) {
        LFLOG_TRACE << "Inference lease rejected for " << id.value.toString(QUuid::WithoutBraces).toStdString()
                    << ": execution was not registered";
        throw std::invalid_argument{"Unknown inference execution."};
    }
    const auto &state = execution->second;
    const auto expired = state->deadline && std::chrono::steady_clock::now() >= *state->deadline;
    if (state->stop.stop_requested() || expired) {
        LFLOG_TRACE << "Inference lease rejected: cancelled=" << state->stop.stop_requested() << ", expired=" << expired;
        throw std::invalid_argument{"The inference execution is inactive."};
    }
    if (state->in_use || std::ranges::find(state->policy.models, model) == state->policy.models.end()) {
        LFLOG_TRACE << "Inference lease rejected for " << id.value.toString(QUuid::WithoutBraces).toStdString()
                    << (state->in_use ? ": execution is already in use" : ": model is outside its authorization");
        throw std::invalid_argument{"The model is not authorized for this invocation."};
    }
    return Lease(state);
}

std::optional<Registry::ToolAccess> Registry::toolAccess(ExecutionId id) const
{
    const auto execution = active_.find(id.value);
    if (execution == active_.end())
        return std::nullopt;
    const auto &state = *execution->second;
    if (state.stop.stop_requested() || (state.deadline && std::chrono::steady_clock::now() >= *state.deadline))
        return std::nullopt;
    return ToolAccess{state.policy.tools, state.stop.get_token(), state.deadline, state.policy.budget.tool_duration,
                      state.policy.tool_clock, state.policy.storage, state.policy.conversation, state.policy.context_maintenance};
}

bool Registry::chargeTool(ExecutionId id, qsizetype bytes, bool begin)
{
    if (!toolAccess(id))
        return false;
    auto &state = *active_.at(id.value);
    if (bytes < 0 || bytes > state.remaining_tool_bytes || (begin && !state.remaining_tool_calls))
        return false;
    state.remaining_tool_calls -= begin;
    state.remaining_tool_bytes -= bytes;
    return true;
}

void Registry::cancel(ExecutionId id)
{
    if (auto execution = active_.find(id.value); execution != active_.end())
        execution->second->stop.request_stop();
}

bool Registry::cancelled(ExecutionId id) const
{
    const auto it = active_.find(id.value);
    return it != active_.end() && it->second->stop.stop_requested();
}

void Registry::retire(ExecutionId id)
{
    cancel(id);
    active_.erase(id.value);
}

Registry::Lease::Lease(std::shared_ptr<State> state) : state_{std::move(state)}
{
    state_->in_use = true;
}

Registry::Lease::~Lease()
{
    if (state_)
        state_->in_use = false;
}

const Policy &Registry::Lease::policy() const { return state_->policy; }
std::stop_token Registry::Lease::cancellation() const { return state_->stop.get_token(); }
std::optional<std::chrono::steady_clock::time_point> Registry::Lease::deadline() const { return state_->deadline; }
quint64 Registry::Lease::remainingOutputTokens() const { return state_->remaining_tokens; }

void Registry::Lease::charge(InferenceId id, quint64 output_tokens)
{
    if (!id.isValid() || state_->attempts.contains(id.value) ||
        std::cmp_greater_equal(state_->attempts.size(), policy().budget.attempts) ||
        output_tokens == 0 || output_tokens > state_->remaining_tokens ||
        output_tokens > policy().budget.per_attempt_output_tokens)
        throw std::invalid_argument{"Duplicate invocation or exhausted inference budget."};
    state_->attempts.insert(id.value);
    state_->remaining_tokens -= output_tokens;
}

} // namespace gloriosus::execution
