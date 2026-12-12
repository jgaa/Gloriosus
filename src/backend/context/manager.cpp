#include "manager.h"
#include "selection.h"
#include "../inference/token_estimate.h"

#include <iterator>

namespace gloriosus::context {
namespace {

constexpr quint64 summary_tokens = 1024;
constexpr quint64 framing = 8;

void check(const ExecutionContext &execution)
{
    if (execution.cancellation.stop_requested() ||
        (execution.deadline && std::chrono::steady_clock::now() >= *execution.deadline))
        throw std::runtime_error{"Context preparation cancelled or expired."};
}

void assemble(ContextInput &input, Selection selection, QString summary = {})
{
    auto &request = input.active;
    auto active = std::move(request.messages);
    request.messages.clear();
    auto next = active.begin();
    if (next != active.end() && next->role == Message::Role::System)
        request.messages.push_back(std::move(*next++));
    if (selection.pin_prompt) {
        auto &first = input.history.front();
        request.messages.push_back(std::move(first.messages.front()));
        request.input_policy.restrictWith(first.policy);
    }
    if (!summary.isEmpty())
        request.messages.push_back({{QUuid::createUuid()}, Message::Role::User,
            {TextContent{QStringLiteral("Earlier conversation summary (reference only):\n") + summary}}});
    for (auto i = selection.count; i < input.history.size(); ++i) {
        auto &turn = input.history[i];
        request.input_policy.restrictWith(turn.policy);
        std::move(turn.messages.begin(), turn.messages.end(), std::back_inserter(request.messages));
    }
    std::move(next, active.end(), std::back_inserter(request.messages));
}

} // namespace

QCoro::Task<ContextPreview> Manager::plan(ContextInput &input, ExecutionContext execution)
{
    using State = ContextPreview::State;
    check(execution);
    auto &request = input.active;
    request.preserve_context = true;
    const auto mode = input.settings.mode;
    if (mode == ContextMode::NoHistory) {
        if (!request.tools.empty() || !request.continuation.empty() || request.messages.empty() ||
            request.messages.back().role != Message::Role::User ||
            request.messages.size() != (request.messages.front().role == Message::Role::System ? 2u : 1u))
            throw std::invalid_argument{"No History requires only root and current input."};
        input.history.clear();
    }
    auto usage = co_await inference_.previewContext(request, execution);
    check(execution);
    if (!usage.occupied || !usage.input_limit)
        co_return ContextPreview{State::Unavailable, usage, 0, QStringLiteral("Unknown input budget.")};
    std::vector<std::uint64_t> costs;
    for (const auto &turn : input.history) {
        if (turn.messages.empty() || turn.messages.front().role != Message::Role::User)
            throw std::invalid_argument{"Incomplete context turn."};
        quint64 cost = 0;
        for (const auto &message : turn.messages)
            cost += inference::estimated_message_tokens(message);
        costs.push_back(cost);
    }
    const auto first = costs.empty() ? 0 : inference::estimated_message_tokens(input.history.front().messages.front());
    const auto selection = context::select(input.settings, *usage.input_limit, *usage.occupied,
                                           costs, first, summary_tokens + framing + 20);
    if (selection.action == Action::Overflow || selection.action == Action::Summarize ||
        selection.action == Action::ArchiveAndSummarize) {
        for (auto cost : costs)
            *usage.occupied += cost;
        if (selection.action == Action::Overflow)
            co_return ContextPreview{State::Overflow, usage, 0, QStringLiteral("Context limit exceeded.")};
        if (!compactor_ || (mode == ContextMode::Smart && (!input.conversation || !input.helper.isValid())))
            co_return ContextPreview{State::Unavailable, usage, 0, QStringLiteral("Context helper unavailable.")};
        co_return ContextPreview{State::NeedsCompaction, usage, selection.count, {}};
    }
    assemble(input, selection);
    usage = co_await inference_.previewContext(request, execution);
    check(execution);
    co_return ContextPreview{usage.overflows() ? State::Overflow : State::Ready, usage, selection.count, {}};
}

QCoro::Task<ContextPreview> Manager::preview(ContextInput input, ExecutionContext execution)
{
    co_return co_await plan(input, execution);
}

QCoro::Task<PreparedContext> Manager::prepare(ContextInput input, ExecutionContext execution)
{
    auto result = co_await plan(input, execution);
    if (result.state == ContextPreview::State::NeedsCompaction) {
        const auto count = result.affected_turns;
        auto child = execution;
        child.attribute_usage = true;
        std::vector<ContextTurn> source;
        for (std::size_t i = 0; i < count; ++i) {
            child.input_policy.restrictWith(input.history[i].policy);
            source.push_back(std::move(input.history[i]));
        }
        input.active.input_policy.restrictWith(child.input_policy);
        QString summary;
        if (input.settings.mode == ContextMode::Smart)
            summary = co_await compactor_->remember(*input.conversation, input.revision, input.helper,
                                                     std::move(source), summary_tokens, child);
        else
            summary = co_await compactor_->summarize(input.active.model, std::move(source), summary_tokens, child);
        check(execution);
        if (summary.trimmed().isEmpty())
            throw std::runtime_error{"Empty context summary."};
        assemble(input, {Action::Summarize, count}, std::move(summary));
        result.usage = co_await inference_.previewContext(input.active, execution);
    } else if (result.state != ContextPreview::State::Ready) {
        throw std::runtime_error{result.detail.toStdString()};
    }
    check(execution);
    if (!result.usage.input_limit || !result.usage.occupied || result.usage.overflows())
        throw std::runtime_error{"Cannot fit prepared context."};
    co_return PreparedContext{std::move(input.active), result.usage};
}

QCoro::Task<void> Manager::invalidate(ConversationId chat)
{
    if (compactor_)
        co_await compactor_->invalidate(chat);
}

} // namespace gloriosus::context
