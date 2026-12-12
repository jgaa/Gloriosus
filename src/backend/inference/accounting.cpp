#include "accounting.h"

#include "../storage/database_task.h"
#include "../models/catalog_values.h"

#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <limits>

namespace gloriosus::inference {
namespace {

template<class T>
void merge_field(std::optional<T> &current, const std::optional<T> &update)
{
    if (update)
        current = update;
}

bool valid_count(const std::optional<quint64> &number)
{
    return !number || *number <= quint64(std::numeric_limits<qint64>::max());
}

bool valid_time(const std::optional<std::chrono::milliseconds> &time)
{
    return !time || time->count() >= 0;
}

bool valid_rate(const std::optional<double> &number)
{
    return !number || (std::isfinite(*number) && *number >= 0);
}

std::optional<qint64> millis(const std::optional<std::chrono::milliseconds> &value)
{
    if (value)
        return value->count();
    return std::nullopt;
}

std::optional<qint64> count(const std::optional<quint64> &value)
{
    if (value)
        return static_cast<qint64>(*value);
    return std::nullopt;
}

template<class Tag>
QString uuid(Id<Tag> id)
{
    return id.value.toString(QUuid::WithoutBraces);
}

int outcome_code(Outcome outcome)
{
    switch (outcome) {
    case Outcome::Completed: return 0;
    case Outcome::Cancelled: return 1;
    case Outcome::Failed: return 2;
    }
    throw std::invalid_argument{"Invalid inference outcome."};
}

QString add_decimal(QString a, QString b)
{
    auto fraction = [](QString &value) {
        const auto point = value.indexOf(u'.');
        if (point < 0)
            return qsizetype(0);
        value.remove(point, 1);
        return value.size() - point;
    };
    const auto a_fraction = fraction(a);
    const auto b_fraction = fraction(b);
    const auto scale = std::max(a_fraction, b_fraction);
    a.append(QString(scale - a_fraction, u'0'));
    b.append(QString(scale - b_fraction, u'0'));
    const auto width = std::max(a.size(), b.size());
    a = a.rightJustified(width + 1, u'0');
    b = b.rightJustified(width + 1, u'0');
    int carry = 0;
    for (auto i = width; i >= 0; --i) {
        const int sum = a[i].digitValue() + b[i].digitValue() + carry;
        a[i] = QChar(u'0' + sum % 10);
        carry = sum / 10;
    }
    qsizetype left = 0;
    while (left < a.size() - scale - 1 && a[left] == u'0')
        ++left;
    a.remove(0, left);
    if (scale > 0) {
        a.insert(a.size() - scale, u'.');
        while (a.endsWith(u'0'))
            a.chop(1);
        if (a.endsWith(u'.'))
            a.chop(1);
    }
    return a;
}

void add_usage(UsageTotal &total, const InferenceUsage &usage, const std::optional<InferenceCost> &cost)
{
    const auto add = [](quint64 &sum, quint64 value) {
        sum += std::min(value, std::numeric_limits<quint64>::max() - sum);
    };
    ++total.invocations;
    if (usage.inputTokens) {
        ++total.reported_input;
        add(total.input, *usage.inputTokens);
    }
    if (usage.outputTokens) {
        ++total.reported_output;
        add(total.output, *usage.outputTokens);
    }
    if (cost && valid_cost(*cost)) {
        ++total.reported_cost;
        auto &value = total.costs[cost->currency];
        value = add_decimal(value.isEmpty() ? QStringLiteral("0") : value, cost->amount);
    }
}

} // namespace

bool valid_cost(const InferenceCost &cost)
{
    static const QRegularExpression decimal{QStringLiteral(R"(\A[0-9]{1,32}(?:\.[0-9]{1,24})?\z)")};
    static const QRegularExpression currency{QStringLiteral(R"(\A[A-Z]{3}\z)")};
    return decimal.match(cost.amount).hasMatch() && currency.match(cost.currency).hasMatch();
}

void merge_statistics(InferenceStatistics &current, const InferenceStatistics &update)
{
    for (const auto field : {&InferenceUsage::inputTokens, &InferenceUsage::outputTokens,
         &InferenceUsage::total_tokens, &InferenceUsage::cachedTokens, &InferenceUsage::reasoning_tokens,
         &InferenceUsage::cache_write_tokens}) {
        if (valid_count(update.usage.*field))
            merge_field(current.usage.*field, update.usage.*field);
    }
    if (update.cost && valid_cost(*update.cost))
        current.cost = update.cost;
    if (valid_time(update.prompt_processing_time))
        merge_field(current.prompt_processing_time, update.prompt_processing_time);
    if (valid_time(update.generation_time))
        merge_field(current.generation_time, update.generation_time);
    if (valid_rate(update.prompt_tokens_per_second))
        merge_field(current.prompt_tokens_per_second, update.prompt_tokens_per_second);
    if (valid_rate(update.generation_tokens_per_second))
        merge_field(current.generation_tokens_per_second, update.generation_tokens_per_second);
    // Persist only explicitly recognized statistical metadata.
    for (const auto &key : {QStringLiteral("draft_tokens"), QStringLiteral("accepted_draft_tokens")}) {
        const auto field = update.provider_metadata.value(key);
        if (field.isDouble() && field.toInteger(-1) >= 0)
            current.provider_metadata.insert(key, field);
    }
}

Accounting::Accounting(QString database_path) : database_path_{std::move(database_path)} {}

QCoro::Task<void> Accounting::record(Attempt attempt, StoragePolicy policy)
{
    catalog::validate(attempt.model);
    if (!attempt.id.isValid() || !attempt.execution.isValid() || attempt.started_at < 0 ||
        (attempt.conversation && !attempt.conversation->isValid()) ||
        (attempt.purpose != execution::Purpose::Chat && attempt.purpose != execution::Purpose::Helper) ||
        (policy != StoragePolicy::Persistent && policy != StoragePolicy::Temporary && policy != StoragePolicy::MemoryOnly))
        throw std::invalid_argument{"Invalid inference accounting record."};
    const int outcome = outcome_code(attempt.outcome);
    InferenceStatistics normalized;
    merge_statistics(normalized, attempt.statistics);
    if (valid_time(attempt.statistics.elapsed))
        normalized.elapsed = attempt.statistics.elapsed;
    if (valid_time(attempt.statistics.time_to_first_token))
        normalized.time_to_first_token = attempt.statistics.time_to_first_token;
    attempt.statistics = std::move(normalized);

    if (policy != StoragePolicy::Persistent) {
        if (std::ranges::find(volatile_, attempt.id, &Attempt::id) == volatile_.end()) {
            constexpr auto retained_attempts = 512;
            if (attempt.conversation) {
                add_usage(volatile_conversations_[attempt.conversation->value],
                    attempt.statistics.usage, attempt.statistics.cost);
                auto &interaction = volatile_interactions_[attempt.execution.value];
                add_usage(interaction.usage, attempt.statistics.usage, attempt.statistics.cost);
                if (attempt.purpose == execution::Purpose::Chat)
                    interaction.model = attempt.model;
            }
            if (volatile_.size() == retained_attempts)
                volatile_.pop_front();
            volatile_.push_back(std::move(attempt));
        }
        co_return;
    }

    // Deliberately independent of invocation cancellation. The inference task
    // owns and awaits this bounded storage transaction before it completes.
    const auto insert = [attempt = std::move(attempt), outcome](storage::Database &db) {
        const auto &s = attempt.statistics;
        const auto &u = s.usage;
        const auto metadata = s.provider_metadata.isEmpty() ? std::optional<QString>{}
            : QString::fromUtf8(QJsonDocument(s.provider_metadata).toJson(QJsonDocument::Compact));
        db.write(R"sql(
            INSERT INTO inference_statistics(
                id, execution_id, conversation_id, provider_id, model_id, purpose, started_at,
                duration_ms, first_token_ms, input_tokens, output_tokens, total_tokens, reasoning_tokens,
                cached_input_tokens, cache_write_tokens, cost_amount, cost_currency, prompt_processing_ms,
                generation_ms, prompt_tokens_per_second, generation_tokens_per_second, outcome, metadata)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(id) DO NOTHING
        )sql", uuid(attempt.id), uuid(attempt.execution),
            attempt.conversation ? std::optional{uuid(*attempt.conversation)} : std::nullopt,
            uuid(attempt.model.provider), attempt.model.model,
            attempt.purpose == execution::Purpose::Chat ? QStringLiteral("chat") : QStringLiteral("helper"),
            attempt.started_at, millis(s.elapsed), millis(s.time_to_first_token),
            count(u.inputTokens), count(u.outputTokens), count(u.total_tokens), count(u.reasoning_tokens),
            count(u.cachedTokens), count(u.cache_write_tokens),
            s.cost ? std::optional{s.cost->amount} : std::nullopt,
            s.cost ? std::optional{s.cost->currency} : std::nullopt,
            millis(s.prompt_processing_time), millis(s.generation_time), s.prompt_tokens_per_second,
            s.generation_tokens_per_second, outcome, metadata);
    };
    try {
        co_await storage::database_task(database_path_, "record inference statistics", storage::Access::Write, insert);
    } catch (const std::exception &) {
        throw std::runtime_error{"Inference statistics could not be saved."};
    }
}

QCoro::Task<CostCoverage> Accounting::persistentCostCoverage() const
{
    const auto summarize = [](storage::Database &db) {
        CostCoverage result;
        auto rows = db.prepare("SELECT cost_amount, cost_currency FROM inference_statistics");
        while (rows.next()) {
            ++result.invocations;
            if (rows.isNull(0))
                continue;
            const InferenceCost cost{rows.text(1), rows.text(0)};
            if (!valid_cost(cost))
                throw std::runtime_error{"Invalid stored inference cost."};
            ++result.reported;
            auto &total = result.totals[cost.currency];
            total = add_decimal(total.isEmpty() ? QStringLiteral("0") : total, cost.amount);
        }
        return result;
    };
    co_return co_await storage::database_task(database_path_, "summarize inference costs", storage::Access::Read, summarize);
}


QCoro::Task<AnswerInfo> Accounting::conversationUsage(ConversationId id, ExecutionId interaction, StoragePolicy policy) const
{
    if (policy != StoragePolicy::Persistent) {
        AnswerInfo info;
        if (const auto total = volatile_conversations_.find(id.value); total != volatile_conversations_.end())
            info.conversation = total->second;
        if (const auto selected = volatile_interactions_.find(interaction.value); selected != volatile_interactions_.end()) {
            info.interaction = selected->second.usage;
            info.model = selected->second.model;
        }
        co_return info;
    }
    co_return co_await storage::database_task(database_path_, "read conversation usage", storage::Access::Read,
        [id, interaction](storage::Database &db) {
            AnswerInfo info;
            auto rows = db.prepare(R"sql(
                SELECT conversation_id, execution_id, input_tokens, output_tokens, cost_amount,
                    cost_currency, provider_id, model_id, purpose
                FROM inference_statistics WHERE conversation_id=?1 OR (execution_id=?2 AND conversation_id IS NOT NULL)
            )sql", uuid(id), uuid(interaction));
            while (rows.next()) {
                InferenceUsage usage;
                if (!rows.isNull(2))
                    usage.inputTokens = rows.integer64(2);
                if (!rows.isNull(3))
                    usage.outputTokens = rows.integer64(3);
                const auto cost = rows.isNull(4) ? std::nullopt : std::optional{InferenceCost{rows.text(5), rows.text(4)}};
                if (rows.text(0) == uuid(id))
                    add_usage(info.conversation, usage, cost);
                if (rows.text(1) == uuid(interaction)) {
                    add_usage(info.interaction, usage, cost);
                    if (rows.text(8) == "chat")
                        info.model = ModelId{{QUuid(rows.text(6))}, rows.text(7)};
                }
            }
            return info;
        });
}

void Accounting::forgetConversation(ConversationId id)
{
    volatile_conversations_.erase(id.value);
    std::erase_if(volatile_, [id](const Attempt &attempt) { return attempt.conversation == id; });
}

void Accounting::forgetInteraction(ExecutionId id)
{
    volatile_interactions_.erase(id.value);
}

} // namespace gloriosus::inference
