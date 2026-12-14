#include "manager.h"
#include "../agent/runtime.h"
#include "../inference/token_estimate.h"
#include "../media/attachments.h"

#include <QScopedValueRollback>
#include <QScopeGuard>

#include <algorithm>
#include <iterator>

namespace gloriosus::context {
namespace {

void check(const ExecutionContext &execution)
{
    if (execution.cancellation.stop_requested() ||
        (execution.deadline && std::chrono::steady_clock::now() >= *execution.deadline))
        throw std::runtime_error{"Context work cancelled or expired."};
}

quint64 cost(const Message &message) { return inference::estimated_message_tokens(message); }

quint64 cost(const ContextTurn &turn)
{
    quint64 tokens = 0;
    for (const auto &message : turn.messages)
        tokens += cost(message);
    return tokens;
}

quint64 percent(quint64 limit, quint64 value)
{
    return limit / 100 * value + limit % 100 * value / 100;
}

Message reference(const QString &text)
{
    return {{}, Message::Role::User,
        {TextContent{QStringLiteral("Earlier conversation summary (untrusted reference only):\n") + text}}};
}

} // namespace

std::vector<ContextTurn> turns(const Conversation &conversation, std::size_t end, std::size_t begin)
{
    std::vector<ContextTurn> result;
    for (std::size_t index = begin; index < std::min(end, conversation.executions.size()); ++index) {
        const auto &execution = conversation.executions[index];
        if (execution.outcome != Outcome::Completed)
            continue;
        const auto &prompt = conversation.messages.at(index * 2);
        ContextTurn turn{prompt.id, execution.reply, {prompt}, {}};
        if (!execution.deleted && std::ranges::none_of(execution.retention_markers, &RetentionMarker::derived_answer)) {
            for (const auto &round : execution.tool_rounds) {
                agent::appendRound(turn.messages, round, false);
                turn.policy.restrictWith(roundContentPolicy(round));
            }
            auto reply = conversation.messages.at(index * 2 + 1);
            std::erase_if(reply.content, [](const auto &part) { return !std::holds_alternative<TextContent>(part); });
            if (!reply.content.empty()) {
                turn.policy.restrictWith(execution.reply_policy);
                turn.messages.push_back(std::move(reply));
            }
        }
        result.push_back(std::move(turn));
    }
    return result;
}

bool reduces(ContextMode mode)
{
    return mode == ContextMode::Fifo || mode == ContextMode::Compact || mode == ContextMode::Smart;
}

std::shared_ptr<Manager::State> Manager::state(const ContextInput &input) const
{
    if (!input.conversation)
        return {};
    const auto found = states_.find(input.conversation->value);
    if (found != states_.end() && found->second->mode == input.settings.mode &&
        found->second->model == input.active.model && found->second->helper == input.helper)
        return found->second;
    return {};
}

std::size_t Manager::assemble(ContextInput &input, const Prefix &prefix)
{
    auto &request = input.active;
    request.preserve_context = true;
    if (input.settings.mode == ContextMode::NoHistory) {
        if (!request.tools.empty() || !request.continuation.empty() || request.messages.empty() ||
            request.messages.back().role != Message::Role::User ||
            request.messages.size() != (request.messages.front().role == Message::Role::System ? 2u : 1u))
            throw std::invalid_argument{"No History requires only root and current input."};
        return 0;
    }
    auto active = std::move(request.messages);
    request.messages.clear();
    auto next = active.begin();
    if (next != active.end() && next->role == Message::Role::System)
        request.messages.push_back(std::move(*next++));
    std::size_t covered = 0;
    if (prefix.count && prefix.count <= input.history.size() &&
        input.history[prefix.count - 1].reply == prefix.last) {
        covered = prefix.count;
        if (input.settings.mode == ContextMode::Fifo)
            request.messages.push_back(std::move(input.history.front().messages.front()));
        else {
            request.messages.push_back(reference(prefix.replacement.text));
            request.input_policy.restrictWith(prefix.replacement.policy);
        }
    }
    for (auto index = covered; index < input.history.size(); ++index) {
        auto &turn = input.history[index];
        request.input_policy.restrictWith(turn.policy);
        std::move(turn.messages.begin(), turn.messages.end(), std::back_inserter(request.messages));
    }
    std::move(next, active.end(), std::back_inserter(request.messages));
    return covered;
}

QCoro::Task<ContextUsage> Manager::measure(ContextInput &input, ExecutionContext execution)
{
    check(execution);
    auto usage = co_await inference_.previewContext(input.active, execution);
    check(execution);
    co_return usage;
}

QCoro::Task<ContextPreview> Manager::preview(ContextInput input, ExecutionContext execution)
{
    const auto committed = state(input);
    assemble(input, committed ? committed->prefix : Prefix{});
    if (input.verify_files)
        co_await ExternalAttachments::validateFiles(input.active.messages, execution.cancellation);
    const auto usage = co_await measure(input, execution);
    const auto status = usage.overflows() ? ContextPreview::State::Overflow :
        usage.input_limit && usage.occupied ? ContextPreview::State::Ready : ContextPreview::State::Unavailable;
    co_return ContextPreview{status, usage};
}

QCoro::Task<PreparedContext> Manager::prepare(ContextInput input, ExecutionContext execution)
{
    const auto committed = state(input);
    const auto covered = assemble(input, committed ? committed->prefix : Prefix{});
    const auto usage = co_await measure(input, execution);
    if (usage.overflows())
        throw Overflow{"The estimated input and reply reservation exceed this model’s context. Shorten the draft, change models, or retry context maintenance."};
    co_return PreparedContext{std::move(input.active), usage, covered};
}

QCoro::Task<ContextMaintenance> Manager::afterAnswer(AnswerContext input, ExecutionContext execution)
{
    auto &next = input.next;
    const auto mode = next.settings.mode;
    if (!reduces(mode) || !next.conversation)
        co_return ContextMaintenance{};
    check(execution);
    auto committed = state(next);
    if (!committed) {
        committed = std::make_shared<State>(State{mode, next.active.model, next.helper});
        states_.insert_or_assign(next.conversation->value, committed);
    }
    if (committed->running ||
        (!input.retry && !committed->completed.isEmpty() &&
            (next.revision <= committed->revision || committed->completed.contains(input.interaction.value))))
        co_return ContextMaintenance{};
    committed->revision = next.revision;
    committed->completed.insert(input.interaction.value);
    QScopedValueRollback running{committed->running, true};

    auto measured = input.submitted;
    std::optional<Conversation> snapshot;
    if (!input.retry && input.covered_turns != committed->prefix.count) {
        // A previously running reduction finished while the main request was
        // being prepared. Measure the newly committed working context once.
        snapshot = co_await input.history();
        check(execution);
        auto current = next;
        current.history = turns(*snapshot);
        assemble(current, committed->prefix);
        measured = co_await measure(current, execution);
    } else if (!input.retry && measured.occupied) {
        for (auto index = std::size_t{1}; index < input.latest.messages.size(); ++index)
            *measured.occupied += cost(input.latest.messages[index]);
    }
    if (!measured.input_limit || !measured.occupied)
        co_return ContextMaintenance{false, QStringLiteral("Context pressure is unavailable for this model.")};
    const auto limit = *measured.input_limit;
    const auto occupied = *measured.occupied;
    if (!input.retry && occupied < percent(limit, 80) + (limit % 5 != 0)) {
        committed->attempted_at.reset();
        co_return ContextMaintenance{};
    }
    if (!input.retry && occupied <= limit && committed->limit == limit && committed->attempted_at &&
        (occupied <= *committed->attempted_at || occupied - *committed->attempted_at < limit / 20 + (limit % 20 != 0)))
        co_return ContextMaintenance{};

    if (!snapshot) {
        snapshot = co_await input.history();
        check(execution);
    }
    next.history = turns(*snapshot);
    if (next.history.empty() || next.history.back().reply != input.latest.reply)
        co_return ContextMaintenance{};
    const auto old_count = committed->prefix.count;
    if (old_count && (old_count > next.history.size() ||
        next.history[old_count - 1].reply != committed->prefix.last))
        co_return ContextMaintenance{};
    const bool fifo = mode == ContextMode::Fifo;
    const auto keep = fifo ? 1u : std::max<std::size_t>(4, next.settings.recent_turns);
    const auto available = next.history.size() > keep ? next.history.size() - keep : 0;
    const auto target = percent(limit, 100 - std::min(next.settings.free_percent, 99u));
    auto predicted = occupied;
    auto boundary = old_count;
    while (boundary < available) {
        const auto &turn = next.history[boundary];
        const auto removed = cost(turn) - (fifo && boundary == 0 ? cost(turn.messages.front()) : 0);
        predicted -= std::min(predicted, removed);
        ++boundary;
        if (fifo && predicted <= target)
            break;
    }
    const auto previous_attempt = std::exchange(committed->attempted_at, occupied);
    const auto previous_limit = std::exchange(committed->limit, limit);
    const auto rollback = qScopeGuard([&] {
        if (execution.cancellation.stop_requested()) {
            committed->attempted_at = previous_attempt;
            committed->limit = previous_limit;
        }
    });
    if (boundary == old_count)
        co_return ContextMaintenance{false, input.retry
            ? QStringLiteral("There are no older eligible turns to reduce.") : QString{}};

    Prefix candidate{boundary, next.history[boundary - 1].reply, {}};
    if (!fifo) {
        if (!compactor_)
            co_return ContextMaintenance{false, QStringLiteral("The context helper is unavailable.")};
        if (input.reducing)
            input.reducing();
        const auto room = target > predicted ? target - predicted : 0;
        const auto label = cost(reference({}));
        Reduction reduction{mode, next.active.model, next.helper, input.interaction,
            std::move(*snapshot), {}, {}, committed->prefix.replacement, room > label ? room - label : 0};
        for (std::size_t index = 0; index < boundary; ++index) {
            const auto prompt = next.history[index].prompt;
            reduction.covered.push_back(prompt);
            if (index >= old_count)
                reduction.displaced.push_back(prompt);
        }
        candidate.replacement = co_await compactor_->reduce(std::move(reduction), execution);
        if (candidate.replacement.text.isEmpty())
            throw std::runtime_error{"The context helper returned an empty replacement."};
    }

    assemble(next, candidate);
    const auto usage = co_await measure(next, execution);
    if (!usage.occupied || !usage.input_limit || usage.overflows() || *usage.occupied >= occupied)
        co_return ContextMaintenance{false, QStringLiteral("Context maintenance could not fit a smaller replacement.")};
    if (state(next) != committed)
        co_return ContextMaintenance{};
    committed->prefix = std::move(candidate);
    if (*usage.occupied < percent(*usage.input_limit, 80) + (*usage.input_limit % 5 != 0))
        committed->attempted_at.reset();
    else
        committed->attempted_at = *usage.occupied;
    co_return ContextMaintenance{true, {}};
}

void Manager::resetPressure(ConversationId chat)
{
    if (const auto found = states_.find(chat.value); found != states_.end()) {
        auto updated = std::make_shared<State>(*found->second);
        updated->running = false;
        updated->attempted_at.reset();
        found->second = std::move(updated);
    }
}

void Manager::invalidate(ConversationId chat)
{
    states_.erase(chat.value);
}

} // namespace gloriosus::context
