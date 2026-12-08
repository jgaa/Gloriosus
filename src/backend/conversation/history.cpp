#include "history.h"

#include "../models/catalog_values.h"
#include "../storage/database_task.h"

#include <QCoreApplication>

namespace gloriosus::chat {
namespace {

using storage::Access;
using storage::Database;
using storage::Statement;
using storage::database_task;

template<class Tag>
QString key(Id<Tag> id)
{
    return id.value.toString(QUuid::WithoutBraces);
}

QUuid read_id(const Statement &row, int column)
{
    const QUuid id{row.text(column)};
    if (id.isNull())
        throw std::runtime_error{"Invalid conversation history identifier."};
    return id;
}

template<class T>
std::optional<T> read_number(const Statement &row, int column)
{
    if (row.isNull(column))
        return std::nullopt;
    return T(row.integer64(column));
}

ConversationSummary read_summary(const Statement &row)
{
    ConversationOptions options;
    options.title = row.text(1);
    options.defaults = catalog::decode_defaults(row.text(3));
    options.root_prompt = row.text(4);
    options.context_tokens = read_number<quint64>(row, 5);
    options.timeouts.http = read_number<std::chrono::seconds>(row, 6);
    options.timeouts.answer = read_number<std::chrono::seconds>(row, 7);
    if (!row.isNull(8) && !row.isNull(9))
        options.model = ModelId{{read_id(row, 8)}, row.text(9)};
    return {{read_id(row, 0)}, std::move(options), row.integer64(2)};
}

std::optional<qint64> seconds(std::optional<std::chrono::seconds> value)
{
    if (!value)
        return std::nullopt;
    return value->count();
}

void write_summary(Database &db, const ConversationSummary &summary, const char *sql)
{
    const auto &options = summary.options;
    if (options.storage != StoragePolicy::Persistent || options.allowExternalTransfer)
        throw std::invalid_argument{"Only persistent private-provider conversations can be stored."};
    db.write(sql, key(summary.id), options.title, summary.updated_at,
        catalog::encode(options.defaults), options.root_prompt,
        std::optional<qint64>{options.context_tokens}, seconds(options.timeouts.http), seconds(options.timeouts.answer),
        options.model ? std::optional{key(options.model->provider)} : std::nullopt,
        options.model ? std::optional{options.model->model} : std::nullopt);
    if (db.changes() != 1)
        throw std::runtime_error{"This conversation no longer exists in the database."};
}

constexpr auto update_sql = R"sql(
    UPDATE conversations SET title=?2, updated_at=?3, defaults=?4, root_prompt=?5, context_tokens=?6,
        http_seconds=?7, answer_seconds=?8, provider_id=?9, model_id=?10 WHERE id=?1
)sql";

int encode_outcome(Outcome outcome)
{
    switch (outcome) {
        case Outcome::Completed: return 0;
        case Outcome::Cancelled: return 1;
        case Outcome::Failed: return 2;
    }
    throw std::invalid_argument{"Invalid conversation outcome."};
}

Outcome decode_outcome(int outcome)
{
    switch (outcome) {
        case 0: return Outcome::Completed;
        case 1: return Outcome::Cancelled;
        case 2: return Outcome::Failed;
    }
    throw std::runtime_error{"Invalid stored conversation outcome."};
}

} // namespace

QCoro::Task<std::vector<ConversationSummary>> History::list() const
{
    return database_task(path_, "list conversations", Access::Read, [](Database &db) {
        auto rows = db.prepare(R"sql(
            SELECT id, title, updated_at, defaults, root_prompt, context_tokens, http_seconds,
                answer_seconds, provider_id, model_id FROM conversations ORDER BY updated_at DESC
        )sql");
        std::vector<ConversationSummary> result;
        while (rows.next())
            result.push_back(read_summary(rows));
        return result;
    });
}

QCoro::Task<Conversation> History::load(ConversationId id) const
{
    const auto interrupted = QCoreApplication::translate("ConversationService", "Reply interrupted before it was saved.");
    return database_task(path_, "load conversation", Access::Read, [id, interrupted](Database &db) {
        db.execute("BEGIN", "begin conversation read");
        auto header = db.prepare(R"sql(
            SELECT id, title, updated_at, defaults, root_prompt, context_tokens, http_seconds,
                answer_seconds, provider_id, model_id FROM conversations WHERE id=?
        )sql", key(id));
        if (!header.next())
            throw std::runtime_error{"This conversation no longer exists in the database."};
        Conversation result{read_summary(header), {}, {}};
        auto turns = db.prepare(R"sql(
            SELECT position, execution_id, prompt_id, prompt, reply_id, outcome, detail
            FROM conversation_turns WHERE conversation_id=? ORDER BY position
        )sql", key(id));
        while (turns.next()) {
            if (turns.integer(0) != std::ssize(result.executions))
                throw std::runtime_error{"Invalid conversation turn sequence."};
            const MessageId reply{read_id(turns, 4)};
            result.messages.push_back({{read_id(turns, 2)}, Message::Role::User, {TextContent{turns.text(3)}}});
            result.messages.push_back({reply, Message::Role::Assistant, {}});
            const bool unfinished = turns.isNull(5);
            result.executions.push_back({{read_id(turns, 1)}, reply,
                unfinished ? Outcome::Failed : decode_outcome(turns.integer(5)), false,
                unfinished ? interrupted : turns.text(6)});
        }
        auto parts = db.prepare(R"sql(
            SELECT turn, position, reasoning, text FROM conversation_reply_parts WHERE conversation_id=?
            ORDER BY turn, position
        )sql", key(id));
        while (parts.next()) {
            auto &content = result.messages.at(parts.integer(0) * 2 + 1).content;
            if (parts.integer(1) != std::ssize(content))
                throw std::runtime_error{"Invalid conversation reply sequence."};
            if (parts.integer(2))
                content.emplace_back(ReasoningContent{parts.text(3)});
            else
                content.emplace_back(TextContent{parts.text(3)});
        }
        return result;
    });
}

QCoro::Task<void> History::create(ConversationSummary summary) const
{
    return database_task(path_, "create conversation", Access::Write,
        [summary = std::move(summary)](Database &db) {
            write_summary(db, summary, R"sql(
                INSERT INTO conversations (id, title, updated_at, defaults, root_prompt, context_tokens,
                    http_seconds, answer_seconds, provider_id, model_id) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            )sql");
        });
}

QCoro::Task<void> History::update(ConversationSummary summary) const
{
    return database_task(path_, "update conversation settings", Access::Write,
        [summary = std::move(summary)](Database &db) { write_summary(db, summary, update_sql); });
}

QCoro::Task<void> History::begin(ConversationSummary summary, int position, Message prompt,
                                ConversationExecution execution) const
{
    return database_task(path_, "save conversation prompt", Access::Write,
        [summary = std::move(summary), position, prompt = std::move(prompt), execution](Database &db) {
            write_summary(db, summary, update_sql);
            db.write(R"sql(
                INSERT INTO conversation_turns (conversation_id, position, execution_id, prompt_id, prompt, reply_id)
                VALUES (?, ?, ?, ?, ?, ?)
            )sql", key(summary.id), position, key(execution.id), key(prompt.id),
                std::get<TextContent>(prompt.content.at(0)).text, key(execution.reply));
        });
}

QCoro::Task<void> History::finish(ConversationSummary summary, int position, Message reply,
                                 ConversationExecution execution) const
{
    return database_task(path_, "save conversation reply", Access::Write,
        [summary = std::move(summary), position, reply = std::move(reply), execution = std::move(execution)]
        (Database &db) {
            if (summary.options.storage != StoragePolicy::Persistent)
                throw std::invalid_argument{"Only persistent replies can be stored."};
            db.write(R"sql(
                UPDATE conversation_turns SET outcome=?, detail=?
                WHERE conversation_id=? AND position=? AND execution_id=? AND outcome IS NULL
            )sql", encode_outcome(execution.outcome.value()), execution.detail, key(summary.id),
                position, key(execution.id));
            if (db.changes() != 1)
                throw std::runtime_error{"The conversation turn could not be finalized."};
            int part = 0;
            for (const auto &content : reply.content) {
                const auto *reasoning = std::get_if<ReasoningContent>(&content);
                db.write("INSERT INTO conversation_reply_parts VALUES (?, ?, ?, ?, ?)",
                    key(summary.id), position, part++, int(reasoning != nullptr),
                    reasoning ? reasoning->text : std::get<TextContent>(content).text);
            }
            db.write("UPDATE conversations SET updated_at=MAX(updated_at, ?) WHERE id=?",
                summary.updated_at, key(summary.id));
        });
}

QCoro::Task<void> History::remove(ConversationId id) const
{
    return database_task(path_, "delete conversation", Access::Write,
        [id](Database &db) { db.write("DELETE FROM conversations WHERE id=?", key(id)); });
}

} // namespace gloriosus::chat
