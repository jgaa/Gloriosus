#include "history.h"

#include "../models/catalog_values.h"
#include "../storage/database_task.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>

#include <QSet>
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
    options.prompt_mode = static_cast<PromptMode>(row.integer(10));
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
        options.model ? std::optional{options.model->model} : std::nullopt, static_cast<int>(options.prompt_mode));
    if (db.changes() != 1)
        throw std::runtime_error{"This conversation no longer exists in the database."};
}

constexpr auto update_sql = R"sql(
    UPDATE conversations SET title=?2, updated_at=?3, defaults=?4, root_prompt=?5, context_tokens=?6,
        http_seconds=?7, answer_seconds=?8, provider_id=?9, model_id=?10, prompt_mode=?11 WHERE id=?1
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

QString encode_rounds(const std::vector<ToolRound> &rounds)
{
    QJsonArray rows;
    for (const auto &round : rounds) {
        QJsonArray assistant;
        QJsonArray exchanges;
        for (const auto &part : round.assistant)
            if (const auto *text = std::get_if<TextContent>(&part))
                assistant.append(text->text);
        for (const auto &[call, tool] : round.exchanges) {
            QJsonArray contents;
            for (const auto &part : tool.result.content) {
                if (const auto *text = std::get_if<TextContent>(&part))
                    contents.append(QJsonObject{{"text", text->text}});
                else if (const auto *json = std::get_if<StructuredContent>(&part))
                    contents.append(QJsonObject{{"json", json->value}});
                else
                    throw std::invalid_argument{"Cannot store this tool result modality."};
            }
            QJsonObject exchange{{"id", call.callId}, {"alias", call.name}, {"args", call.arguments},
                {"status", static_cast<int>(tool.status)}, {"detail", tool.detail}, {"parts", contents},
                {"error", tool.result.error}};
            if (tool.tool)
                exchange.insert("tool", QJsonArray{tool.tool->name_space, tool.tool->name});
            exchanges.append(exchange);
        }
        rows.append(QJsonObject{{"assistant", assistant}, {"exchanges", exchanges}});
    }
    const auto encoded = QJsonDocument(rows).toJson(QJsonDocument::Compact);
    if (encoded.size() > 2 * 1024 * 1024)
        throw std::invalid_argument{"The stored tool exchanges exceed the transcript limit."};
    return QString::fromUtf8(encoded);
}

std::vector<ToolRound> decode_rounds(const QString &data)
{
    const auto invalid = [] { return std::runtime_error{"Invalid stored tool exchanges."}; };
    if (data.size() > 2 * 1024 * 1024)
        throw invalid();
    const auto document = QJsonDocument::fromJson(data.toUtf8());
    if (!document.isArray() || document.array().size() > 3)
        throw invalid();
    std::vector<ToolRound> rounds;
    QSet<QString> ids;
    for (const auto &row : document.array()) {
        const auto stored = row.toObject();
        ToolRound round;
        const auto assistant = stored.value("assistant").toArray();
        const auto exchanges = stored.value("exchanges").toArray();
        if (exchanges.isEmpty() || qsizetype(ids.size()) + exchanges.size() > 8 || assistant.size() > 32)
            throw invalid();
        for (const auto &text : assistant) {
            if (!text.isString())
                throw invalid();
            round.assistant.emplace_back(TextContent{text.toString()});
        }
        for (const auto &value : exchanges) {
            const auto exchange = value.toObject();
            const auto id = exchange.value("id").toString();
            const auto alias = exchange.value("alias").toString();
            const auto args = exchange.value("args");
            const auto status = exchange.value("status").toInt(-1);
            const auto parts = exchange.value("parts").toArray();
            if (id.isEmpty() || alias.isEmpty() || ids.contains(id) || !args.isObject() ||
                status < 0 || status > static_cast<int>(ToolResult::Status::LimitExceeded) || parts.size() > 32)
                throw invalid();
            ids.insert(id);
            ToolResult result{{id, {}, exchange.value("error").toBool()}, static_cast<ToolResult::Status>(status),
                              exchange.value("detail").toString(), {}};
            if (const auto tool = exchange.value("tool"); !tool.isUndefined()) {
                const auto identity = tool.toArray();
                if (identity.size() != 2 || identity.at(0).toString().isEmpty() || identity.at(1).toString().isEmpty())
                    throw invalid();
                result.tool = ToolId{identity.at(0).toString(), identity.at(1).toString()};
            }
            for (const auto &part : parts) {
                const auto contents = part.toObject();
                if (const auto text = contents.value("text"); text.isString())
                    result.result.content.emplace_back(TextContent{text.toString()});
                else if (const auto json = contents.value("json"); !json.isUndefined())
                    result.result.content.emplace_back(StructuredContent{json});
                else
                    throw invalid();
            }
            round.exchanges.push_back({{id, alias, args.toObject()}, std::move(result)});
        }
        rounds.push_back(std::move(round));
    }
    return rounds;
}

} // namespace

QCoro::Task<std::vector<ConversationSummary>> History::list() const
{
    return database_task(path_, "list conversations", Access::Read, [](Database &db) {
        auto rows = db.prepare(R"sql(
            SELECT id, title, updated_at, defaults, root_prompt, context_tokens, http_seconds,
                answer_seconds, provider_id, model_id, prompt_mode FROM conversations ORDER BY updated_at DESC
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
                answer_seconds, provider_id, model_id, prompt_mode FROM conversations WHERE id=?
        )sql", key(id));
        if (!header.next())
            throw std::runtime_error{"This conversation no longer exists in the database."};
        Conversation result{read_summary(header), {}, {}};
        auto turns = db.prepare(R"sql(
            SELECT position, execution_id, prompt_id, prompt, reply_id, outcome, detail, tool_rounds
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
                unfinished ? interrupted : turns.text(6), decode_rounds(turns.text(7))});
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
                    http_seconds, answer_seconds, provider_id, model_id, prompt_mode) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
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

QCoro::Task<void> History::checkpointRounds(ConversationId id, int position, ExecutionId execution,
                                            std::vector<ToolRound> rounds) const
{
    return database_task(path_, "save completed tool round", Access::Write,
        [id, position, execution, rounds = std::move(rounds)](Database &db) {
            db.write(R"sql(
                UPDATE conversation_turns SET tool_rounds=?
                WHERE conversation_id=? AND position=? AND execution_id=? AND outcome IS NULL
            )sql", encode_rounds(rounds), key(id), position, key(execution));
            if (db.changes() != 1)
                throw std::runtime_error{"The completed tool exchange could not be saved."};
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
                UPDATE conversation_turns SET outcome=?, detail=?, tool_rounds=?
                WHERE conversation_id=? AND position=? AND execution_id=? AND outcome IS NULL
            )sql", encode_outcome(execution.outcome.value()), execution.detail, encode_rounds(execution.tool_rounds), key(summary.id),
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
