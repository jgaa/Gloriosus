#include "history.h"

#include "../models/catalog_values.h"
#include "../media/attachments.h"
#include "../storage/database_task.h"

#include <QCoreApplication>
#include <QDateTime>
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

std::pair<QString, std::optional<QString>> encode_prompt(const Message &message)
{
    QJsonArray parts;
    QString plain;
    for (const auto &part : message.content) {
        if (const auto *text = std::get_if<TextContent>(&part)) {
            plain += text->text;
            parts.append(QJsonObject{{"text", text->text}});
        } else {
            parts.append(QJsonObject{{"attachment", ExternalAttachments::serialize(std::get<AttachmentContent>(part))}});
        }
    }
    return {plain, message.content.size() != 1 || ExternalAttachments::present(message)
        ? std::optional{QString::fromUtf8(QJsonDocument(parts).toJson(QJsonDocument::Compact))}
        : std::nullopt};
}

std::vector<Content> decode_prompt(const Statement &row)
{
    if (row.isNull(9))
        return {TextContent{row.text(3)}};
    const auto doc = QJsonDocument::fromJson(row.text(9).toUtf8());
    if (!doc.isArray() || doc.array().isEmpty() || doc.array().size() > 2 * ExternalAttachments::max_parts_per_prompt + 1)
        throw std::runtime_error{"Invalid stored chat prompt parts."};
    std::vector<Content> parts;
    for (const auto &part : doc.array()) {
        const auto item = part.toObject();
        if (item.value("text").isString())
            parts.emplace_back(TextContent{item.value("text").toString()});
        else
            parts.emplace_back(ExternalAttachments::restore(item.value("attachment").toObject()));
    }
    return parts;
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
    options.assistant = {read_id(row, 11)};
    std::optional<ModelId> last_model;
    if (!row.isNull(12) && !row.isNull(13))
        last_model = ModelId{{read_id(row, 12)}, row.text(13)};
    options.enabled_tools = row.integer(14);
    options.web_subset = row.integer(15);
    if (!row.isNull(16))
        options.context_helper = {read_id(row, 16)};
    if (!row.isNull(17))
        options.translation_helper = {read_id(row, 17)};
    options.context_mode = read_number<ContextMode>(row, 21);
    if (!row.isNull(19))
        options.effort_model = ModelId{{read_id(row, 19)}, row.text(20)};
    if (!row.isNull(23))
        options.workflow_instructions = row.text(23);
    return {{read_id(row, 0)}, std::move(options), row.integer64(2), std::move(last_model), read_number<ContextMode>(row, 22)};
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
        options.model ? std::optional{options.model->model} : std::nullopt, static_cast<int>(options.prompt_mode), key(options.assistant),
        summary.last_model ? std::optional{key(summary.last_model->provider)} : std::nullopt,
        summary.last_model ? std::optional{summary.last_model->model} : std::nullopt,
        int(options.enabled_tools), int(options.web_subset),
        options.context_helper.isValid() ? std::optional{key(options.context_helper)} : std::nullopt,
        options.translation_helper.isValid() ? std::optional{key(options.translation_helper)} : std::nullopt,
        0,
        options.effort_model ? std::optional{key(options.effort_model->provider)} : std::nullopt,
        options.effort_model ? std::optional{options.effort_model->model} : std::nullopt,
        options.context_mode ? std::optional{int(*options.context_mode)} : std::nullopt,
        summary.locked_context_mode ? std::optional{int(*summary.locked_context_mode)} : std::nullopt,
        options.workflow_instructions);
    if (db.changes() != 1)
        throw std::runtime_error{"This conversation no longer exists in the database."};
}

constexpr auto insert_sql = R"sql(
    INSERT INTO conversations (id, title, updated_at, defaults, root_prompt, context_tokens,
        http_seconds, answer_seconds, provider_id, model_id, prompt_mode, assistant_id, last_provider_id, last_model_id,
        enabled_tools, web_subset, context_helper, translation_helper, automatic_context, effort_provider, effort_model,
        context_mode, locked_context_mode, workflow_instructions)
    VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
)sql";

constexpr auto update_sql = R"sql(
    UPDATE conversations SET title=?2, updated_at=?3, defaults=?4, root_prompt=?5, context_tokens=?6,
        http_seconds=?7, answer_seconds=?8, provider_id=?9, model_id=?10, prompt_mode=?11, assistant_id=?12,
        last_provider_id=?13, last_model_id=?14, enabled_tools=?15, web_subset=?16,
        context_helper=?17, translation_helper=?18, automatic_context=?19, effort_provider=?20, effort_model=?21,
        context_mode=?22, locked_context_mode=?23, workflow_instructions=?24 WHERE id=?1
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

QString encode_rounds(const ConversationExecution &execution)
{
    QJsonArray rows;
    const auto append_marker = [&](const RetentionMarker &marker) {
        rows.append(QJsonObject{{"retention", int(marker.retention)}, {"status", int(marker.status)},
            {"providers", QJsonArray::fromStringList(marker.providers)}, {"answer", marker.derived_answer}});
    };
    for (const auto &marker : execution.retention_markers)
        append_marker(marker);
    for (const auto &round : execution.tool_rounds) {
        const auto policy = roundContentPolicy(round);
        if (!contentMayPersist(policy.retention, StoragePolicy::Persistent)) {
            for (const auto &exchange : round.exchanges) {
                const auto &result = exchange.result;
                append_marker({result.result.policy.providers.isEmpty() ? policy.providers : result.result.policy.providers,
                               result.status, policy.retention});
            }
            continue;
        }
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
            if (!tool.result.policy.providers.isEmpty())
                exchange.insert("providers", QJsonArray::fromStringList(tool.result.policy.providers));
            exchanges.append(exchange);
        }
        rows.append(QJsonObject{{"assistant", assistant}, {"exchanges", exchanges}});
    }
    if (execution.outcome && !contentMayPersist(execution.reply_policy.retention, StoragePolicy::Persistent)) {
        const auto status = execution.outcome == Outcome::Completed ? ToolResult::Status::Completed
            : execution.outcome == Outcome::Cancelled ? ToolResult::Status::Cancelled : ToolResult::Status::Failed;
        append_marker({execution.reply_policy.providers, status, execution.reply_policy.retention, true});
    }
    const auto encoded = QJsonDocument(rows).toJson(QJsonDocument::Compact);
    if (encoded.size() > 2 * 1024 * 1024)
        throw std::invalid_argument{"The stored tool exchanges exceed the transcript limit."};
    return QString::fromUtf8(encoded);
}

void decode_rounds(const QString &data, ConversationExecution &execution)
{
    const auto invalid = [] { return std::runtime_error{"Invalid stored tool exchanges."}; };
    if (data.size() > 2 * 1024 * 1024)
        throw invalid();
    const auto document = QJsonDocument::fromJson(data.toUtf8());
    if (!document.isArray() || document.array().size() > 12)
        throw invalid();
    QSet<QString> ids;
    for (const auto &row : document.array()) {
        const auto stored = row.toObject();
        if (const auto retention = stored.value("retention"); !retention.isUndefined()) {
            const auto policy = retention.toInt(-1);
            const auto status = stored.value("status").toInt(-1);
            if (policy < int(ContentRetention::SessionOnly) || policy > int(ContentRetention::ExecutionOnly) ||
                status < 0 || status > int(ToolResult::Status::LimitExceeded))
                throw invalid();
            QStringList providers;
            for (const auto &provider : stored.value("providers").toArray()) {
                if (!provider.isString() || provider.toString().size() > 256)
                    throw invalid();
                providers.append(provider.toString());
            }
            execution.retention_markers.push_back({std::move(providers), ToolResult::Status(status),
                ContentRetention(policy), stored.value("answer").toBool()});
            continue;
        }
        if (execution.tool_rounds.size() >= 3)
            throw invalid();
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
            for (const auto &provider : exchange.value("providers").toArray()) {
                if (!provider.isString() || provider.toString().size() > 256)
                    throw invalid();
                result.result.policy.providers.append(provider.toString());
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
        execution.tool_rounds.push_back(std::move(round));
    }
}

QString encode_answer(const ConversationExecution &answer)
{
    QJsonObject data{{"deleted", answer.deleted},
        {"chat", catalog::encode(answer.chat_defaults)}, {"assistant", catalog::encode(answer.assistant_defaults)}};
    if (answer.root_snapshot)
        data.insert("root", *answer.root_snapshot);
    if (answer.timeouts.http)
        data.insert("http", qint64(answer.timeouts.http->count()));
    if (answer.timeouts.answer)
        data.insert("answer", qint64(answer.timeouts.answer->count()));
    if (answer.context_limit)
        data.insert("context", qint64(*answer.context_limit));
    if (answer.model) {
        data.insert("provider", key(answer.model->provider));
        data.insert("model", answer.model->model);
    }
    if (answer.model_defaults) {
        QJsonArray options;
        for (const auto &defaults : *answer.model_defaults)
            options.append(catalog::encode(defaults));
        data.insert("defaults", options);
    }
    return QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
}

void decode_answer(const QString &source, ConversationExecution &answer)
{
    const auto data = QJsonDocument::fromJson(source.toUtf8()).object();
    answer.deleted = data.value("deleted").toBool();
    if (data.value("root").isString())
        answer.root_snapshot = data.value("root").toString();
    if (data.value("http").isDouble())
        answer.timeouts.http = std::chrono::seconds{data.value("http").toInteger()};
    if (data.value("answer").isDouble())
        answer.timeouts.answer = std::chrono::seconds{data.value("answer").toInteger()};
    if (data.value("context").isDouble())
        answer.context_limit = data.value("context").toInteger();
    if (data.contains("model")) {
        answer.model = ModelId{{QUuid(data.value("provider").toString())}, data.value("model").toString()};
        catalog::validate(*answer.model);
    }
    if (data.contains("chat"))
        answer.chat_defaults = catalog::decode_defaults(data.value("chat").toString());
    if (data.contains("assistant"))
        answer.assistant_defaults = catalog::decode_defaults(data.value("assistant").toString());
    const auto defaults = data.value("defaults").toArray();
    if (defaults.size() == 3)
        answer.model_defaults = std::array{catalog::decode_defaults(defaults.at(0).toString()),
            catalog::decode_defaults(defaults.at(1).toString()), catalog::decode_defaults(defaults.at(2).toString())};
}

QString safe_detail(const ConversationExecution &answer)
{
    return contentMayPersist(answer.reply_policy.retention, StoragePolicy::Persistent) &&
        !std::ranges::any_of(answer.retention_markers, &RetentionMarker::derived_answer) ? answer.detail : QString{};
}

void write_parts(Database &db, ConversationId id, int turn, const Message &reply, const ConversationExecution &state)
{
    if (!contentMayPersist(state.reply_policy.retention, StoragePolicy::Persistent))
        return;
    int position = 0;
    for (const auto &part : reply.content) {
        const auto *reasoning = std::get_if<ReasoningContent>(&part);
        db.write("INSERT INTO conversation_reply_parts VALUES (?, ?, ?, ?, ?)", key(id), turn, position++,
            int(reasoning != nullptr), reasoning ? reasoning->text : std::get<TextContent>(part).text);
    }
}

QString encode_parts(const Message &reply, const ConversationExecution &state)
{
    QJsonArray parts;
    if (contentMayPersist(state.reply_policy.retention, StoragePolicy::Persistent)) {
        for (const auto &part : reply.content) {
            if (const auto *text = std::get_if<TextContent>(&part))
                parts.append(QJsonObject{{"text", text->text}});
            else if (const auto *reasoning = std::get_if<ReasoningContent>(&part))
                parts.append(QJsonObject{{"reasoning", reasoning->text}});
        }
    }
    return QString::fromUtf8(QJsonDocument(parts).toJson(QJsonDocument::Compact));
}

} // namespace

QCoro::Task<std::vector<ConversationSummary>> History::list() const
{
    return database_task(path_, "list conversations", Access::Read, [](Database &db) {
        auto rows = db.prepare(R"sql(
            SELECT id, title, updated_at, defaults, root_prompt, context_tokens, http_seconds,
                answer_seconds, provider_id, model_id, prompt_mode, assistant_id, last_provider_id, last_model_id,
                enabled_tools, web_subset, context_helper, translation_helper, automatic_context, effort_provider, effort_model,
                context_mode, locked_context_mode, workflow_instructions
            FROM conversations ORDER BY updated_at DESC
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
                answer_seconds, provider_id, model_id, prompt_mode, assistant_id, last_provider_id, last_model_id,
                enabled_tools, web_subset, context_helper, translation_helper, automatic_context, effort_provider, effort_model,
                context_mode, locked_context_mode, workflow_instructions
            FROM conversations WHERE id=?
        )sql", key(id));
        if (!header.next())
            throw std::runtime_error{"This conversation no longer exists in the database."};
        Conversation result{read_summary(header), {}, {}};
        auto turns = db.prepare(R"sql(
            SELECT position, execution_id, prompt_id, prompt, reply_id, outcome, detail, tool_rounds, answer_snapshot, prompt_parts
            FROM conversation_turns WHERE conversation_id=? ORDER BY position
        )sql", key(id));
        while (turns.next()) {
            if (turns.integer(0) != std::ssize(result.executions))
                throw std::runtime_error{"Invalid conversation turn sequence."};
            const MessageId reply{read_id(turns, 4)};
            result.messages.push_back({{read_id(turns, 2)}, Message::Role::User, decode_prompt(turns)});
            result.messages.push_back({reply, Message::Role::Assistant, {}});
            const bool unfinished = turns.isNull(5);
            result.executions.push_back({{read_id(turns, 1)}, reply,
                unfinished ? Outcome::Failed : decode_outcome(turns.integer(5)), false,
                unfinished ? interrupted : turns.text(6)});
            auto &state = result.executions.back();
            decode_rounds(turns.text(7), state);
            decode_answer(turns.text(8), state);
            if (!state.model) {
                auto recorded = db.prepare(R"sql(
                    SELECT provider_id, model_id FROM inference_statistics
                    WHERE execution_id=? AND purpose='chat' ORDER BY started_at LIMIT 1
                )sql", key(state.id));
                if (recorded.next())
                    state.model = ModelId{{read_id(recorded, 0)}, recorded.text(1)};
            }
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
        auto alternatives = db.prepare(R"sql(
            SELECT turn, reply_id, execution_id, outcome, detail, tool_rounds, answer_snapshot, parts
            FROM conversation_alternatives WHERE conversation_id=? ORDER BY turn, position
        )sql", key(id));
        while (alternatives.next()) {
            const auto turn = alternatives.integer(0);
            const MessageId reply{read_id(alternatives, 1)};
            ConversationExecution state{{read_id(alternatives, 2)}, reply, decode_outcome(alternatives.integer(3)),
                false, alternatives.text(4)};
            decode_rounds(alternatives.text(5), state);
            decode_answer(alternatives.text(6), state);
            Message message{reply, Message::Role::Assistant, {}};
            for (const auto &part : QJsonDocument::fromJson(alternatives.text(7).toUtf8()).array()) {
                const auto data = part.toObject();
                if (data.contains("text"))
                    message.content.emplace_back(TextContent{data.value("text").toString()});
                else
                    message.content.emplace_back(ReasoningContent{data.value("reasoning").toString()});
            }
            result.alternatives.push_back({result.messages.at(turn * 2).id, std::move(message), std::move(state)});
        }
        return result;
    });
}

QCoro::Task<void> History::create(ConversationSummary summary) const
{
    return database_task(path_, "create conversation", Access::Write,
        [summary = std::move(summary)](Database &db) {
            write_summary(db, summary, insert_sql);
        });
}

QCoro::Task<void> History::update(ConversationSummary summary) const
{
    return database_task(path_, "update conversation settings", Access::Write,
        [summary = std::move(summary)](Database &db) { write_summary(db, summary, update_sql); });
}

QCoro::Task<void> History::setTools(ConversationId id, quint32 enabled, quint32 subset) const
{
    return database_task(path_, "save conversation tool settings", Access::Write, [id, enabled, subset](Database &db) {
        db.write("UPDATE conversations SET enabled_tools=?, web_subset=? WHERE id=?", int(enabled), int(subset), key(id));
        if (db.changes() != 1)
            throw std::runtime_error{"This conversation no longer exists in the database."};
    });
}

QCoro::Task<void> History::begin(ConversationSummary summary, int position, Message prompt,
                                ConversationExecution execution) const
{
    return database_task(path_, "save conversation prompt", Access::Write,
        [summary = std::move(summary), position, prompt = std::move(prompt), execution](Database &db) {
            write_summary(db, summary, update_sql);
            const auto [plain, parts] = encode_prompt(prompt);
            db.write(R"sql(
                INSERT INTO conversation_turns (conversation_id, position, execution_id, prompt_id, prompt, reply_id, answer_snapshot, prompt_parts)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?)
            )sql", key(summary.id), position, key(execution.id), key(prompt.id),
                plain, key(execution.reply), encode_answer(execution), parts);
        });
}

QCoro::Task<void> History::checkpointRounds(ConversationId id, int position,
                                             const ConversationExecution &execution) const
{
    auto rounds = encode_rounds(execution);
    return database_task(path_, "save completed tool round", Access::Write,
        [id, position, execution = execution.id, rounds = std::move(rounds)](Database &db) {
            db.write(R"sql(
                UPDATE conversation_turns SET tool_rounds=?
                WHERE conversation_id=? AND position=? AND execution_id=? AND outcome IS NULL
            )sql", rounds, key(id), position, key(execution));
            if (db.changes() != 1)
                throw std::runtime_error{"The completed tool exchange could not be saved."};
        });
}

QCoro::Task<void> History::finish(ConversationSummary summary, int position, const Message &reply,
                                 const ConversationExecution &execution) const
{
    auto rounds = encode_rounds(execution);
    auto contents = contentMayPersist(execution.reply_policy.retention, summary.options.storage)
        ? reply.content : std::vector<Content>{};
    const bool withheld_answer = !contentMayPersist(execution.reply_policy.retention, StoragePolicy::Persistent) ||
        std::ranges::any_of(execution.retention_markers, &RetentionMarker::derived_answer);
    return database_task(path_, "save conversation reply", Access::Write,
        [summary = std::move(summary), position, contents = std::move(contents), id = execution.id,
         outcome = execution.outcome.value(), detail = withheld_answer ? QString{} : execution.detail, rounds = std::move(rounds)]
        (Database &db) {
            if (summary.options.storage != StoragePolicy::Persistent)
                throw std::invalid_argument{"Only persistent replies can be stored."};
            db.write(R"sql(
                UPDATE conversation_turns SET outcome=?, detail=?, tool_rounds=?
                WHERE conversation_id=? AND position=? AND execution_id=? AND outcome IS NULL
            )sql", encode_outcome(outcome), detail, rounds, key(summary.id),
                position, key(id));
            if (db.changes() != 1)
                throw std::runtime_error{"The conversation turn could not be finalized."};
            int part = 0;
            for (const auto &content : contents) {
                const auto *reasoning = std::get_if<ReasoningContent>(&content);
                db.write("INSERT INTO conversation_reply_parts VALUES (?, ?, ?, ?, ?)",
                    key(summary.id), position, part++, int(reasoning != nullptr),
                    reasoning ? reasoning->text : std::get<TextContent>(content).text);
            }
            db.write("UPDATE conversations SET updated_at=MAX(updated_at, ?) WHERE id=?",
                summary.updated_at, key(summary.id));
        });
}

QCoro::Task<void> History::rewrite(Conversation conversation, bool create) const
{
    return database_task(path_, create ? "create conversation branch" : "edit conversation answers", Access::Write,
        [conversation = std::move(conversation), create](Database &db) {
            const auto id = conversation.summary.id;
            write_summary(db, conversation.summary, create ? insert_sql : update_sql);
            if (!create)
                db.write("DELETE FROM conversation_turns WHERE conversation_id=?", key(id));
            for (int i = 0; i < std::ssize(conversation.executions); ++i) {
                const auto &prompt = conversation.messages.at(i * 2);
                const auto &reply = conversation.messages.at(i * 2 + 1);
                const auto &state = conversation.executions.at(i);
                const auto [plain, parts] = encode_prompt(prompt);
                db.write(R"sql(
                    INSERT INTO conversation_turns (conversation_id, position, execution_id, prompt_id, prompt,
                        reply_id, outcome, detail, tool_rounds, answer_snapshot, prompt_parts) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                )sql", key(id), i, key(state.id), key(prompt.id), plain,
                    key(reply.id), state.outcome ? std::optional{encode_outcome(*state.outcome)} : std::nullopt,
                    safe_detail(state), encode_rounds(state), encode_answer(state), parts);
                write_parts(db, id, i, reply, state);
                int position = 0;
                for (const auto &alternative : conversation.alternatives) {
                    if (alternative.prompt != prompt.id)
                        continue;
                    const auto &answer = alternative.execution;
                    db.write("INSERT INTO conversation_alternatives VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        key(id), i, position++, key(answer.reply), key(answer.id), encode_outcome(answer.outcome.value()),
                        safe_detail(answer), encode_rounds(answer), encode_answer(answer), encode_parts(alternative.message, answer));
                }
            }
        });
}

QCoro::Task<std::vector<Note>> History::notes() const
{
    return database_task(path_, "list notes", Access::Read, [](Database &db) {
        std::vector<Note> notes;
        auto rows = db.prepare("SELECT id, title, markdown FROM notes ORDER BY updated_at DESC, id");
        while (rows.next())
            notes.push_back({{read_id(rows, 0)}, rows.text(1), rows.text(2), {}});
        return notes;
    });
}

QCoro::Task<void> History::saveNote(Note note, bool create) const
{
    return database_task(path_, "save note", Access::Write, [note = std::move(note), create](Database &db) {
        db.write(create ? "INSERT INTO notes VALUES (?1, ?2, ?3, ?4)" :
            "UPDATE notes SET title=?2, markdown=?3, updated_at=?4 WHERE id=?1", key(note.id),
            note.title, note.markdown, QDateTime::currentMSecsSinceEpoch());
        if (db.changes() != 1)
            throw std::invalid_argument{"The note no longer exists."};
    });
}

QCoro::Task<void> History::removeNote(DocumentId id) const
{
    return database_task(path_, "delete note", Access::Write, [id](Database &db) {
        db.write("DELETE FROM notes WHERE id=?", key(id));
        if (db.changes() != 1)
            throw std::invalid_argument{"The note no longer exists."};
    });
}

QCoro::Task<void> History::remove(ConversationId id) const
{
    return database_task(path_, "delete conversation", Access::Write,
        [id](Database &db) { db.write("DELETE FROM conversations WHERE id=?", key(id)); });
}

} // namespace gloriosus::chat
