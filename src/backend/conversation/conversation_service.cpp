#include "conversation_service.h"

#include "../assistant/service.h"
#include "history.h"
#include "../models/inference_options.h"
#include "../media/attachments.h"

#include "../execution/execution_registry.h"
#include "../context/compactor.h"
#include "../agent/runtime.h"
#include "../tools/gateway.h"
#include "../tools/mcp/service.h"
#include "../prompts/expansion.h"
#include "../models/catalog_values.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/iinferenceservice.h>
#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonDocument>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QJsonArray>
#include <QCoroTimer>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <list>
#include <set>
#include <stdexcept>

namespace gloriosus::chat {
namespace {

using namespace std::chrono_literals;

constexpr std::size_t max_chats = 16;
constexpr std::size_t max_turns = 64;
constexpr auto max_prompt = max_conversation_prompt_characters;
constexpr qsizetype max_transcript = 1024 * 1024;

QString status(const char *source)
{
    return QCoreApplication::translate("ConversationService", source);
}

template<class Tag>
std::string log_id(Id<Tag> id, bool disclose = true)
{
    return disclose ? id.value.toString(QUuid::WithoutBraces).toStdString() : "[private]";
}

struct Chat {
    Conversation conversation;
    std::optional<QCoro::Task<void>> task;

    struct Maintenance {
        AnswerContext answer;
        InferenceOptions defaults;
        std::optional<quint64> limit;
        StoragePolicy storage;
    };
    quint64 revision = 1;
    std::optional<Maintenance> pending;
    std::optional<QCoro::Task<void>> maintenance;
    std::stop_source maintenance_stop;
    bool managing_context = false;
    QString context_error;
    bool writing = false;
    bool unsaved_reply = false;
    std::shared_ptr<void> assistant_reference;

    bool busy() const { return writing || (task && !task->isReady()); }
    bool persistent() const { return conversation.summary.options.storage == StoragePolicy::Persistent; }

};

InferenceOptions chat_defaults(const ConversationOptions &options, const std::optional<ModelDescriptor> &model)
{
    auto values = options.defaults;
    if (values.reasoning && options.effort_model && (!model || model->id != *options.effort_model)) {
        values.reasoning->effort.reset();
        values.reasoning->provider_effort.reset();
        if (!values.reasoning->enabled && !values.reasoning->token_budget)
            values.reasoning.reset();
    }
    return values;
}

void validate(const ConversationOptions &options)
{
    if (options.allowExternalTransfer)
        throw std::invalid_argument{"Chats use configured private providers."};
    switch (options.storage) {
        case StoragePolicy::Persistent:
        case StoragePolicy::Temporary:
        case StoragePolicy::MemoryOnly:
            break;
        default:
            throw std::invalid_argument{"Invalid conversation storage policy."};
    }
    if (options.model)
        catalog::validate(*options.model);
    if (options.title.size() > 120)
        throw std::invalid_argument{"The chat name exceeds 120 characters."};
    if ((options.timeouts.http && (*options.timeouts.http <= 0s || *options.timeouts.http > max_inference_timeout)) ||
        (options.timeouts.answer && (*options.timeouts.answer < 0s || *options.timeouts.answer > max_inference_timeout)))
        throw std::invalid_argument{"Invalid chat timeout."};
    if (options.prompt_mode != PromptMode::Inherit && options.prompt_mode != PromptMode::Extend &&
        options.prompt_mode != PromptMode::Replace)
        throw std::invalid_argument{"Invalid root prompt mode."};
    if (options.root_prompt.size() > max_prompt)
        throw std::invalid_argument{"The root prompt exceeds 16384 characters."};
    if (options.workflow_instructions && (options.workflow_instructions->size() > max_prompt ||
        options.prompt_mode != PromptMode::Inherit || !options.root_prompt.isEmpty() || options.context_mode))
        throw std::invalid_argument{"Workflows inherit the assistant prompt and accept up to 16384 characters of instructions."};
    if (options.context_tokens && (*options.context_tokens == 0 || *options.context_tokens > 1'000'000))
        throw std::invalid_argument{"Enter a context budget between 1 and 1000000 tokens."};
    if ((options.enabled_tools & ~all_chat_tools) || !options.web_subset || (options.web_subset & ~web_tools) ||
        (options.context_mode && !validContextMode(*options.context_mode)))
        throw std::invalid_argument{"Invalid chat tool or context settings."};
    const auto &defaults = options.defaults;
    if ((defaults.temperature && (!std::isfinite(*defaults.temperature) ||
                                  *defaults.temperature < 0 || *defaults.temperature > 100)) ||
        (defaults.top_p && (!std::isfinite(*defaults.top_p) || *defaults.top_p < 0 || *defaults.top_p > 1)) ||
        (defaults.max_output_tokens && (*defaults.max_output_tokens == 0 || *defaults.max_output_tokens > 1'000'000)))
        throw std::invalid_argument{"Invalid chat sampling or output settings."};
}

bool readable(const Content &part)
{
    return std::holds_alternative<TextContent>(part) || std::holds_alternative<ReasoningContent>(part);
}

qsizetype transcript_size(const Conversation &conversation)
{
    qsizetype size = 0;
    const auto count_message = [&](const Message &message) {
        for (const auto &part : message.content) {
            if (const auto *text = std::get_if<TextContent>(&part))
                size += text->text.size();
            if (const auto *reasoning = std::get_if<ReasoningContent>(&part))
                size += reasoning->text.size();
        }
    };
    const auto count_rounds = [&](const ConversationExecution &execution) {
        for (const auto &round : execution.tool_rounds) {
            for (const auto &exchange : round.exchanges) {
                size += QJsonDocument(exchange.call.arguments).toJson(QJsonDocument::Compact).size();
                for (const auto &part : exchange.result.result.content) {
                    if (const auto *text = std::get_if<TextContent>(&part))
                        size += text->text.size();
                    if (const auto *data = std::get_if<StructuredContent>(&part))
                        size += QJsonDocument(QJsonArray{data->value}).toJson(QJsonDocument::Compact).size();
                }
            }
        }
    };
    for (const auto &message : conversation.messages)
        count_message(message);
    for (const auto &execution : conversation.executions)
        count_rounds(execution);
    for (const auto &alternative : conversation.alternatives) {
        count_message(alternative.message);
        count_rounds(alternative.execution);
    }
    return size;
}

ContextSettings context_settings(const ConversationSummary &chat, ContextMode assistant_default = ContextMode::FullHistory)
{
    // Workflows share the ordinary agent loop. They keep only the current run,
    // including its tool exchanges, and never schedule context maintenance.
    if (chat.options.workflow_instructions)
        return {ContextMode::FullHistory};
    return {chat.locked_context_mode.value_or(chat.options.context_mode.value_or(assistant_default))};
}

std::vector<ContextTurn> working_history(const Conversation &conversation, ContextMode mode, std::size_t end = SIZE_MAX)
{
    if (conversation.summary.options.workflow_instructions || mode == ContextMode::NoHistory)
        return {};
    return context::turns(conversation, end);
}

TextContent workflow_prompt(const QString &instructions)
{
    return {QStringLiteral("Workflow instructions:\n") + instructions + QStringLiteral("\n\nInput data:\n")};
}

bool has_attachments(const std::vector<ContextTurn> &history)
{
    return std::ranges::any_of(history, [](const auto &turn) { return ExternalAttachments::present(turn.messages); });
}

QString visible_text(const Message &message)
{
    QString text;
    for (const auto &part : message.content)
        if (const auto *value = std::get_if<TextContent>(&part))
            text += value->text;
    return text;
}

quint32 tool_group(const ToolId &id)
{
    if (id.name_space == "native.web")
        return id.name == "fetch" ? WebFetch : WebSearch;
    if (id.name_space == "native.math")
        return Math;
    if (id.name_space == "native.time")
        return Clock;
    if (id.name_space == "native.compute")
        return Compute;
    return id.name_space.startsWith(u"mcp.") ? Mcp : 0;
}

class QuietSink final : public IInferenceEventSink {
public:
    QCoro::Task<void> publish(InferenceEvent, std::stop_token) override { co_return; }
};

std::size_t answer_position(const Conversation &conversation, MessageId answer)
{
    const auto match = std::ranges::find(conversation.executions, answer, &ConversationExecution::reply);
    if (match == conversation.executions.end() || match->deleted)
        throw std::invalid_argument{"This answer is no longer selected."};
    return match - conversation.executions.begin();
}

void require_visible(const ConversationExecution &state)
{
    if (!state.outcome || state.deleted)
        throw std::invalid_argument{"Wait for the answer to finish."};
    if (!contentMayPersist(state.reply_policy.retention, StoragePolicy::Persistent) ||
        std::ranges::any_of(state.retention_markers, &RetentionMarker::derived_answer))
        throw std::invalid_argument{"The source’s retention policy restricts this answer."};
}

void releaseExecutionContent(ConversationExecution &state, Message &reply)
{
    std::erase_if(state.tool_rounds, [&](const ToolRound &round) {
        const auto policy = roundContentPolicy(round);
        if (policy.retention != ContentRetention::ExecutionOnly)
            return false;
        for (const auto &exchange : round.exchanges) {
            const auto &result = exchange.result;
            state.retention_markers.push_back({result.result.policy.providers.isEmpty() ? policy.providers :
                result.result.policy.providers, result.status, policy.retention});
        }
        return true;
    });
    if (state.outcome == Outcome::Completed && state.reply_policy.retention != ContentRetention::PersistentAllowed) {
        // Only final user-facing text follows the chat storage policy.
        std::erase_if(reply.content, [](const Content &part) {
            return !std::holds_alternative<TextContent>(part);
        });
        if (!reply.content.empty())
            state.reply_policy.retention = ContentRetention::PersistentAllowed;
    }
    if (state.reply_policy.retention == ContentRetention::ExecutionOnly) {
        const auto status = state.outcome == Outcome::Completed ? ToolResult::Status::Completed
            : state.outcome == Outcome::Cancelled ? ToolResult::Status::Cancelled : ToolResult::Status::Failed;
        state.retention_markers.push_back({state.reply_policy.providers, status, state.reply_policy.retention, true});
        state.reply_policy = {};
        reply.content.clear();
    }
}

bool keepsSessionContent(const Conversation &conversation)
{
    return std::ranges::any_of(conversation.executions, [](const auto &state) {
        return state.reply_policy.retention == ContentRetention::SessionOnly ||
            std::ranges::any_of(state.tool_rounds, [](const auto &round) {
                return roundContentPolicy(round).retention == ContentRetention::SessionOnly;
            });
    });
}

class ReplySink final : public IInferenceEventSink {
public:
    ReplySink(ConversationId conversation, ExecutionId execution, InferenceId invocation,
              const ModelId &model, Message &reply, IEventSource &events, ContentRetention retention)
        : conversation_{conversation}, execution_{execution}, invocation_{invocation},
          model_{model}, reply_{reply}, events_{events}, retention_{retention} {}

    QCoro::Task<void> publish(InferenceEvent event, std::stop_token cancellation) override
    {
        if (cancellation.stop_requested())
            co_return;
        auto &payload = event.payload;
        if (const auto *text = std::get_if<InferenceEvent::TextDelta>(&payload)) {
            append<TextContent>(event.part, text->text);
        } else if (const auto *reasoning = std::get_if<InferenceEvent::ReasoningDelta>(&payload)) {
            append<ReasoningContent>(event.part, reasoning->text);
        } else if (const auto *part = std::get_if<Content>(&payload); part && readable(*part)) {
            set(event.part, *part);
        }
        if (retention_ == ContentRetention::PersistentAllowed)
            emit events_.eventReceived({BackendEvent::Output{
                execution_, conversation_, reply_.id, std::move(event), invocation_, model_}});
        else
            emit events_.eventReceived({BackendEvent::MessageChanged{conversation_, reply_.id}});
    }

private:
    template<class Part>
    void append(quint64 index, const QString &delta)
    {
        if (const auto it = slots_.find(index); it != slots_.end()) {
            const auto offset = std::distance(slots_.begin(), it);
            if (auto *part = std::get_if<Part>(&reply_.content[offset]))
                part->text += delta;
        } else {
            set(index, Part{delta});
        }
    }

    void set(quint64 index, Content part)
    {
        const auto [it, inserted] = slots_.emplace(index);
        const auto position = reply_.content.begin() + std::distance(slots_.begin(), it);
        if (inserted)
            reply_.content.insert(position, std::move(part));
        else
            *position = std::move(part);
    }

    ConversationId conversation_;
    ExecutionId execution_;
    InferenceId invocation_;
    const ModelId &model_;
    Message &reply_;
    IEventSource &events_;
    ContentRetention retention_;
    std::set<quint64> slots_;
};

void log_completion(const inference::SessionLog &log, InferenceId id, const ConversationExecution &execution,
                    const QString &name, QDateTime start, std::chrono::milliseconds elapsed,
                    const InferenceStatistics &statistics)
{
    using logfault::LogLevel;
    if (!log.accepts(LogLevel::DEBUGGING))
        return;
    QJsonObject summary{{"id", id.value.toString(QUuid::WithoutBraces)},
                        {"execution_id", execution.id.value.toString(QUuid::WithoutBraces)},
                        {"reply_id", execution.reply.value.toString(QUuid::WithoutBraces)}, {"chat", name},
                        {"started_at", start.toString(Qt::ISODateWithMs)}, {"duration_ms", qint64(elapsed.count())}};
    const auto &usage = statistics.usage;
    for (const auto &[key, tokens] : {std::pair{"input_tokens", usage.inputTokens},
            {"output_tokens", usage.outputTokens}, {"total_tokens", usage.total_tokens},
            {"cached_tokens", usage.cachedTokens}, {"reasoning_tokens", usage.reasoning_tokens},
            {"cache_write_tokens", usage.cache_write_tokens}}) {
        if (tokens)
            summary.insert(QLatin1String(key), qint64(*tokens));
    }
    if (const auto &cost = statistics.cost)
        summary.insert("cost", QJsonObject{{"amount", cost->amount}, {"currency", cost->currency}});
    log.write(LogLevel::DEBUGGING, QStringLiteral("Completed chat inference ")
        + QString::fromUtf8(QJsonDocument(summary).toJson(QJsonDocument::Compact)));
}

class Session final : public Service {
public:
    Session(IInferenceService &inference, execution::Registry &registry, IEventSource &events,
            std::function<InferenceTimeouts()> profile_timeouts, inference::SessionLog session_log, QString path,
            std::function<RootTemplate()> profile_prompt, IModelService *models, tools::Gateway *tools,
            std::function<bool()> web_enabled, mcp::Service *mcp, assistant::Service *assistants)
        : inference_{inference}, registry_{registry}, events_{events},
          profile_timeouts_{std::move(profile_timeouts)}, session_log_{std::move(session_log)}, history_{path},
          profile_prompt_{std::move(profile_prompt)}, models_{models}, tools_{tools}, web_enabled_{std::move(web_enabled)}, mcp_{mcp},
          owned_assistants_{!assistants && !path.isEmpty() ? assistant::make_service(
              path, events, models, profile_prompt_, &inference) : nullptr},
          assistants_{assistants ? assistants : owned_assistants_.get()},
          compactor_{inference_, registry_, tools_, [this](auto helper, auto main, auto storage, auto stop) {
              return context_helper_model(helper, std::move(main), storage, stop);
          }}, context_manager_{inference_, &compactor_}
    {
        QObject::connect(&events_, &IEventSource::eventReceived, &context_receiver_,
            [this](const BackendEvent &event) { contextSettingsChanged(event); });
    }

    QCoro::Task<void> restore() override
    {
        if (!history_.available())
            co_return;
        auto summaries = co_await history_.list();
        for (auto &summary : summaries) {
            validate(summary.options);
            chats_.push_back(Chat{Conversation{std::move(summary), {}, {}}, {}});
        }
    }

    QCoro::Task<std::vector<ConversationSummary>> list() override
    {
        std::vector<ConversationSummary> result;
        for (const auto &chat : chats_)
            result.push_back(chat.conversation.summary);
        std::stable_sort(result.begin(), result.end(), [](const auto &left, const auto &right) {
            if (left.updated_at != right.updated_at)
                return left.updated_at > right.updated_at;
            return left.id.value > right.id.value;
        });
        co_return result;
    }

    QCoro::Task<Conversation> get(ConversationId id) override
    {
        const auto chat = find(id);
        if (!chat->persistent() || !chat->conversation.executions.empty()) {
            auto snapshot = chat->conversation;
            if (chat->unsaved_reply) {
                auto &detail = snapshot.executions.back().detail;
                if (!detail.isEmpty())
                    detail += u' ';
                detail += status("Reply could not be saved to history.");
            }
            co_return snapshot;
        }
        auto snapshot = co_await history_.load(id);
        const auto current = find(id);
        // QCoro can move from a mutable lvalue passed to co_return.
        if (!current->conversation.executions.empty())
            co_return Conversation{current->conversation};
        co_return snapshot;
    }

    QCoro::Task<ConversationId> create(ConversationOptions options) override
    {
        accept();
        validate(options);
        options.enabled_tools &= safe_chat_tools;
        const bool persistent = options.storage == StoragePolicy::Persistent;
        const auto resolved = co_await resolve_assistant(options.assistant);
        options.assistant = resolved.definition.id;
        auto reference = !persistent && assistants_ ? assistants_->reference(options.assistant) : nullptr;
        if (!persistent && std::ranges::count_if(chats_, [](const Chat &chat) { return !chat.persistent(); }) >= max_chats)
            throw std::invalid_argument{"Delete an existing private chat before starting another."};
        const ConversationId id{QUuid::createUuid()};
        if (options.title.trimmed().isEmpty()) {
            const auto title = options.workflow_instructions
                ? (persistent ? status("New workflow") : status("New private workflow"))
                : (persistent ? status("New chat") : status("New private chat"));
            std::set<QString> titles;
            for (const auto &chat : chats_)
                titles.insert(chat.conversation.summary.options.title);
            options.title = title;
            for (unsigned number = 2; titles.contains(options.title); ++number)
                options.title = status("%1 %2").arg(title).arg(number);
        }
        ConversationSummary summary{id, std::move(options), QDateTime::currentMSecsSinceEpoch()};
        if (persistent) {
            if (!history_.available())
                throw std::runtime_error{"Conversation history is unavailable."};
            co_await history_.create(summary);
        }
        chats_.push_front(Chat{Conversation{std::move(summary), {}, {}}, {}});
        chats_.front().assistant_reference = std::move(reference);
        LFLOG_TRACE << "Created chat " << log_id(id, persistent);
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        co_return id;
    }

    QCoro::Task<void> update(ConversationId id, ConversationOptions options, bool forget_last_model) override
    {
        accept();
        validate(options);
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current chat operation before changing settings."};
        const auto &old = chat.conversation.summary.options;
        if (options.storage != old.storage || bool(options.workflow_instructions) != bool(old.workflow_instructions))
            throw std::invalid_argument{"Conversation type and storage policy cannot be changed."};
        QScopedValueRollback writing{chat.writing, true};
        options.enabled_tools = chat.conversation.summary.options.enabled_tools;
        options.web_subset = chat.conversation.summary.options.web_subset;
        const auto previous = chat.conversation.summary.options.assistant;
        if (!options.assistant.isValid())
            options.assistant = previous;
        if (options.assistant != previous)
            co_await resolve_assistant(options.assistant);
        const bool reassign_ram = !chat.persistent() && options.assistant != previous && assistants_;
        const bool changed_helper = options.context_helper != chat.conversation.summary.options.context_helper;
        if (changed_helper) {
            if (options.context_helper.isValid())
                co_await resolve_assistant(options.context_helper);
        }
        if (options.translation_helper.isValid() && options.translation_helper != chat.conversation.summary.options.translation_helper)
            co_await resolve_assistant(options.translation_helper);
        auto reference = reassign_ram ? assistants_->reference(options.assistant) : nullptr;
        const auto locked = chat.conversation.summary.locked_context_mode;
        if (locked && options.context_mode != old.context_mode)
            throw std::invalid_argument{"The context policy is locked after the first message."};
        const bool changed_scope = changed_helper || options.context_mode != old.context_mode ||
            options.model != old.model || forget_last_model || options.assistant != old.assistant ||
            options.prompt_mode != old.prompt_mode || options.root_prompt != old.root_prompt;
        ConversationSummary summary{id, std::move(options), QDateTime::currentMSecsSinceEpoch()};
        summary.locked_context_mode = locked;
        if (!forget_last_model)
            summary.last_model = chat.conversation.summary.last_model;
        if (chat.persistent())
            co_await history_.update(summary);
        chat.conversation.summary = std::move(summary);
        invalidate_context(chat, changed_scope);
        if (reassign_ram)
            chat.assistant_reference = std::move(reference);
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
    }

    QCoro::Task<ExpandedPrompt> preview(ConversationId id, ConversationOptions options, std::optional<ModelId> fallback) override
    {
        accept();
        validate(options);
        const auto summary = find(id)->conversation.summary;
        const auto &stored = summary.options;
        options.storage = stored.storage;
        options.enabled_tools = stored.enabled_tools;
        const auto clock = QDateTime::currentDateTimeUtc();
        const auto profile = profile_prompt_ ? profile_prompt_() : RootTemplate{};
        const auto resolved = co_await resolve_assistant(options.assistant.isValid() ? options.assistant : stored.assistant);
        const auto selected_model = options.model ? options.model : summary.selectedModel();
        std::optional<ModelDescriptor> model;
        QStringList warnings;
        try {
            model = co_await chat_model(selected_model, resolved.definition.preferred_model, fallback);
        } catch (const std::invalid_argument &error) {
            warnings.append(QString::fromUtf8(error.what()));
        }
        std::vector<AdvertisedTool> tools;
        const auto mode = stored.workflow_instructions ? ContextMode::FullHistory :
            summary.locked_context_mode.value_or(options.context_mode.value_or(resolved.definition.default_context_mode));
        if (tools_ && model && supports_tools(*model) && mode != ContextMode::NoHistory) {
            const auto scope = registry_.registerExecution({
                .storage = options.storage, .models = {model->id}, .purpose = execution::Purpose::Chat, .conversation = id,
                .tools = tool_permissions(options.enabled_tools), .tool_clock = QTimeZone::UTC
            });
            const auto release = qScopeGuard([&] { retire(scope); });
            tools = co_await tools_->advertise(InferenceId{QUuid::createUuid()}, ExecutionContext{scope, {}, {}});
        }
        auto preview = expand_root(options, resolved, profile, clock, model, tools);
        preview.warnings.append(warnings);
        preview.parent_template = assistant::compose_root(profile, resolved, {});
        preview.context.prepend(status("Personality: %1").arg(resolved.personality.name));
        co_return preview;
    }

    QCoro::Task<ComposerState> composer(ConversationId id, QString draft, std::optional<ModelId> fallback,
        std::vector<AttachmentContent> attachments, bool verify_files, std::optional<QString> instructions) override
    {
        co_return co_await compose(id, std::move(draft), std::move(fallback), std::move(attachments), verify_files,
            nullptr, std::move(instructions));
    }

    QCoro::Task<void> clearWorkflowHistory(ConversationId id) override
    {
        accept();
        auto &chat = *find(id);
        if (!chat.conversation.summary.options.workflow_instructions || chat.busy())
            throw std::invalid_argument{"Select an idle workflow to clear its history."};
        QScopedValueRollback writing{chat.writing, true};
        std::vector<ExecutionId> interactions;
        if (!chat.persistent()) {
            for (const auto &run : chat.conversation.executions)
                interactions.push_back(run.id);
            for (const auto &alternative : chat.conversation.alternatives)
                interactions.push_back(alternative.execution.id);
        }
        Conversation empty{chat.conversation.summary, {}, {}};
        co_await write_snapshot(chat, std::move(empty));
        for (const auto interaction : interactions)
            forget_unused_interaction(interaction);
    }

    QCoro::Task<void> requestContextMaintenance(ConversationId id, std::optional<ModelId> fallback) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.busy() || chat.managing_context)
            throw std::invalid_argument{"Wait for the current chat operation before retrying context maintenance."};
        if (!context::reduces(context_settings(chat.conversation.summary).mode))
            throw std::invalid_argument{"Enable automatic context management for this chat first."};
        QScopedValueRollback writing{chat.writing, true};
        advance_context(chat);
        std::optional<Chat::Maintenance> work;
        co_await compose(id, {}, std::move(fallback), {}, false, &work);
        if (!work)
            throw std::invalid_argument{"Context maintenance needs a model and completed history."};
        queue_maintenance(chat, std::move(*work));
    }

private:
    QCoro::Task<ComposerState> compose(ConversationId id, QString draft, std::optional<ModelId> fallback,
        std::vector<AttachmentContent> attachments, bool verify_files, std::optional<Chat::Maintenance> *maintenance = nullptr,
        std::optional<QString> instructions = {})
    {
        const auto original_revision = find(id)->revision;
        const auto conversation = co_await get(id);
        const auto &options = conversation.summary.options;
        ComposerState state;
        state.enabled_tools = options.enabled_tools;
        state.web_subset = options.web_subset;
        state.managing_context = find(id)->managing_context;
        state.context_error = find(id)->context_error;
        const auto resolved = co_await resolve_assistant(options.assistant);
        state.assistant_context_mode = resolved.definition.default_context_mode;
        const auto settings = context_settings(conversation.summary, state.assistant_context_mode);
        state.context_mode = settings.mode;
        std::optional<ModelDescriptor> model;
        try {
            model = co_await chat_model(conversation.summary.selectedModel(), resolved.definition.preferred_model, fallback);
        } catch (const std::invalid_argument &) {
            co_return state;
        }
        if (!model)
            co_return state;
        *model = co_await refresh_chat_model(*model, options.storage);
        state.model = model->id;
        for (const auto type : {Modality::Image, Modality::Video, Modality::Audio})
            if (ExternalAttachments::supported(*model, type))
                state.attachment_types.push_back(type);
        state.parameters = catalog::composer_parameters(*model);
        auto model_defaults = co_await inference_.snapshotDefaults(model->id);
        auto defaults = InferenceOptions{};
        if (model_defaults)
            for (const auto &layer : *model_defaults)
                catalog::merge_options(defaults, layer);
        catalog::merge_options(defaults, resolved.definition.defaults);
        const auto overrides = chat_defaults(options, model);
        for (const auto &parameter : state.parameters) {
            const auto inherited = catalog::parameter_value(defaults, parameter);
            if (!inherited.isNull() && !inherited.isUndefined())
                state.inherited.insert(parameter.key, inherited);
            else if (parameter.defaultValue)
                state.inherited.insert(parameter.key, *parameter.defaultValue);
            const auto value = catalog::parameter_value(overrides, parameter);
            if (!value.isNull() && !value.isUndefined())
                state.overrides.insert(parameter.key, value);
        }
        auto history = working_history(conversation, settings.mode);
        const bool media = !attachments.empty() || has_attachments(history);
        std::vector<Message> messages;
        const auto enable_tools = settings.mode != ContextMode::NoHistory && tools_ && supports_tools(*model);
        execution::Budget budget;
        if (media)
            budget.request_bytes = ExternalAttachments::max_request_bytes;
        budget.per_attempt_output_tokens = budget.output_tokens;
        const auto scope = registry_.registerExecution({
            .storage = options.storage, .models = {model->id}, .budget = budget,
            .conversation_defaults = overrides, .chat_context_tokens = options.context_tokens,
            .purpose = execution::Purpose::Chat, .conversation = id,
            .tools = enable_tools ? tool_permissions(all_chat_tools) : std::vector<execution::ToolPermission>{},
            .tool_clock = QTimeZone::UTC
        });
        const auto release = qScopeGuard([&] { retire(scope); });
        std::vector<AdvertisedTool> catalog;
        if (enable_tools)
            catalog = co_await tools_->advertise(InferenceId{QUuid::createUuid()}, ExecutionContext{scope, {}, {}});
        for (const auto &tool : catalog)
            state.available_tools |= tool_group(tool.descriptor.id);
        std::erase_if(catalog, [&](const auto &tool) { return !(tool_group(tool.descriptor.id) & options.enabled_tools); });

        const auto profile = profile_prompt_ ? profile_prompt_() : RootTemplate{};
        const auto root = expand_root(options, resolved, profile, QDateTime::currentDateTimeUtc(), model, catalog);
        if (!root.text.isEmpty())
            messages.insert(messages.begin(), Message{{}, Message::Role::System, {TextContent{root.text}}});
        std::vector<Content> parts;
        if (options.workflow_instructions)
            parts.emplace_back(workflow_prompt(instructions.value_or(*options.workflow_instructions)));
        parts.emplace_back(TextContent{std::move(draft)});
        for (auto &attachment : attachments)
            parts.emplace_back(std::move(attachment));
        if (!maintenance)
            messages.push_back({{}, Message::Role::User, std::move(parts)});
        InferenceRequest request{model->id, Operation::Generate, std::move(messages), {Modality::Text}};
        request.model_defaults = std::move(model_defaults);
        request.assistant_defaults = resolved.definition.defaults;
        for (const auto &tool : catalog)
            request.tools.push_back(tool.definition);
        try {
            const auto latest = maintenance && !history.empty() ? history.back().reply : MessageId{};
            ContextInput input{settings, id, original_revision, options.context_helper, std::move(request),
                std::move(history), verify_files && media};
            auto fixed = maintenance ? maintenance_basis(input) : ContextInput{};
            const auto context = co_await context_manager_.preview(std::move(input), ExecutionContext{scope, {}, {}});
            if (find(id)->revision == original_revision) {
                state.usage = context.usage;
                state.input_checked = true;
                if (latest.isValid()) {
                    const auto source = std::ranges::find(conversation.executions, latest, &ConversationExecution::reply);
                    if (source != conversation.executions.end()) {
                        AnswerContext answer{std::move(fixed), source->id, ContextTurn{{}, latest}, state.usage};
                        answer.retry = true;
                        maintenance->emplace(Chat::Maintenance{std::move(answer), overrides, options.context_tokens, options.storage});
                    }
                }
            }
        } catch (const std::invalid_argument &error) {
            if (!media)
                throw;
            state.attachment_error = QString::fromUtf8(error.what());
        }
        co_return state;
    }

public:
    QCoro::Task<AttachmentContent> authorizeAttachment(ConversationId id, QUrl file, Modality type,
        std::optional<ModelId> fallback) override
    {
        accept();
        const auto summary = find(id)->conversation.summary;
        const auto assistant = co_await resolve_assistant(summary.options.assistant);
        auto model = co_await chat_model(summary.selectedModel(), assistant.definition.preferred_model, fallback);
        if (model)
            *model = co_await refresh_chat_model(*model, summary.options.storage);
        if (!model || (fallback && model->id != *fallback) || !ExternalAttachments::supported(*model, type))
            throw std::invalid_argument{"The selected model does not advertise this native media input."};
        auto providers = co_await models_->providers();
        const auto provider = std::ranges::find(providers, model->id.provider, &ProviderConfig::id);
        if (provider == providers.end() || !provider->enabled)
            throw std::invalid_argument{"The selected inference provider is unavailable."};
        co_return co_await ExternalAttachments::authorize(std::move(file), type, *provider);
    }

    QCoro::Task<void> setParameter(ConversationId id, QString name, QJsonValue value, std::optional<ModelId> fallback) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current answer before changing model settings."};
        auto summary = chat.conversation.summary;
        QScopedValueRollback writing{chat.writing, true};
        if (name.isEmpty()) {
            summary.options.defaults = {};
            summary.options.effort_model.reset();
        } else {
            const auto resolved = co_await resolve_assistant(summary.options.assistant);
            const auto model = co_await chat_model(summary.selectedModel(), resolved.definition.preferred_model, fallback);
            if (!model)
                throw std::invalid_argument{"Select an available model first."};
            const auto parameters = catalog::composer_parameters(*model);
            const auto parameter = std::ranges::find(parameters, name, &ParameterDescriptor::key);
            if (parameter == parameters.end())
                throw std::invalid_argument{"This model does not offer that setting."};
            catalog::set_parameter(summary.options.defaults, *parameter, value);
            if (parameter->parameter == InferenceParameter::ReasoningEffort)
                summary.options.effort_model = value.isNull() || value.isUndefined() ? std::nullopt : std::optional{model->id};
        }
        validate(summary.options);
        if (chat.persistent())
            co_await history_.update(summary);
        chat.conversation.summary = std::move(summary);
        invalidate_context(chat, false);
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
    }

    QCoro::Task<void> setTools(ConversationId id, quint32 enabled, quint32 subset) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.writing)
            throw std::invalid_argument{"Wait for the current chat operation before changing tools."};
        auto summary = chat.conversation.summary;
        const auto removed = summary.options.enabled_tools & ~enabled;
        summary.options.enabled_tools = enabled;
        summary.options.web_subset = subset;
        validate(summary.options);
        QScopedValueRollback writing{chat.writing, true};
        // Stop an active execution before it can dispatch another revoked tool.
        if (removed && !chat.conversation.executions.empty() && !chat.conversation.executions.back().outcome)
            co_await cancel(chat.conversation.executions.back().id);
        if (chat.persistent())
            co_await history_.setTools(id, enabled, subset);
        chat.conversation.summary.options.enabled_tools = enabled;
        chat.conversation.summary.options.web_subset = subset;
        invalidate_context(chat);
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
    }

    QCoro::Task<ExecutionId> submit(ConversationId id, SubmitMessage message) override
    {
        accept();
        auto &chat = *find(id);
        auto &conversation = chat.conversation;
        if (chat.busy())
            throw std::invalid_argument{"This chat is already generating a reply."};
        QScopedValueRollback writing{chat.writing, true};
        const auto clock = QDateTime::currentDateTimeUtc();
        const auto root_profile = profile_prompt_ ? profile_prompt_() : RootTemplate{};
        auto options = conversation.summary.options;
        if (message.workflow_instructions) {
            if (!options.workflow_instructions)
                throw std::invalid_argument{"Only workflows accept reusable instructions."};
            options.workflow_instructions = std::move(message.workflow_instructions);
        }
        if (options.workflow_instructions && (options.workflow_instructions->trimmed().isEmpty() ||
            options.workflow_instructions->size() > max_prompt))
            throw std::invalid_argument{"Enter workflow instructions of up to 16384 characters."};
        const auto resolved = co_await resolve_assistant(options.assistant);
        const auto settings = context_settings(conversation.summary, resolved.definition.default_context_mode);
        const auto reference = assistants_ ? assistants_->reference(resolved.definition.id, resolved.personality.id) : nullptr;
        Conversation stored;
        if (chat.persistent()) {
            if (chat.unsaved_reply)
                co_await save_reply(chat);
            if (conversation.executions.empty())
                stored = co_await history_.load(id);
        }
        const auto &previous = chat.persistent() && conversation.executions.empty() ? stored : conversation;
        if (previous.executions.size() >= max_turns || transcript_size(previous) >= max_transcript)
            throw std::invalid_argument{options.workflow_instructions
                ? "This workflow has reached its history limit. Clear its history to continue."
                : "This chat has reached its session limit. Start a new chat to continue."};

        qsizetype prompt_size = 0;
        qsizetype attachment_count = 0;
        bool has_text = false;
        if (message.content.size() + bool(options.workflow_instructions) > 2 * ExternalAttachments::max_parts_per_prompt + 1)
            throw std::invalid_argument{"The prompt has too many content parts."};
        for (const auto &part : message.content) {
            if (const auto *text = std::get_if<TextContent>(&part)) {
                if (text->text.size() > max_prompt - prompt_size)
                    throw std::invalid_argument{"Enter a message of up to 16384 characters."};
                prompt_size += text->text.size();
                has_text |= !text->text.trimmed().isEmpty();
            } else if (std::holds_alternative<AttachmentContent>(part)) {
                ++attachment_count;
            } else {
                throw std::invalid_argument{"This content cannot be submitted as a chat prompt."};
            }
        }
        if ((!has_text && !attachment_count) || attachment_count > ExternalAttachments::max_parts_per_prompt)
            throw std::invalid_argument{"Enter a message or attach up to eight files."};
        if (options.workflow_instructions)
            message.content.insert(message.content.begin(), workflow_prompt(*options.workflow_instructions));

        const auto &preferred_model = resolved.definition.preferred_model;
        const auto selected_model = message.model ? message.model : previous.summary.selectedModel();
        auto descriptor = co_await chat_model(selected_model, preferred_model, message.fallback_model);
        if (descriptor)
            *descriptor = co_await refresh_chat_model(*descriptor, options.storage);
        std::optional<ModelId> model;
        if (descriptor)
            model = descriptor->id;
        else if (!models_)
            model = selected_model ? selected_model : preferred_model ? preferred_model : message.fallback_model;
        if (!model)
            throw std::invalid_argument{"Select a chat model first."};
        auto model_defaults = co_await inference_.snapshotDefaults(*model);
        const bool enable_tools = settings.mode != ContextMode::NoHistory && tools_ && descriptor && supports_tools(*descriptor);
        const auto profile = profile_timeouts_ ? profile_timeouts_() : InferenceTimeouts{};
        const auto answer = options.timeouts.answer.value_or(profile.answer.value_or(0s));
        auto permissions = enable_tools ? tool_permissions(options.enabled_tools) : std::vector<execution::ToolPermission>{};
        auto history = working_history(previous, settings.mode);
        std::vector<Message> active;
        execution::Budget budget;
        if (attachment_count || has_attachments(history))
            budget.request_bytes = ExternalAttachments::max_request_bytes;
        budget.duration = answer > 0s ? std::optional<std::chrono::milliseconds>{answer} : std::nullopt;
        budget.inactivity = options.timeouts.http.value_or(profile.http.value_or(default_http_timeout));
        if (enable_tools) {
            budget.attempts = agent::inference_steps;
            budget.per_attempt_output_tokens = budget.output_tokens;
            budget.output_tokens *= budget.attempts;
            budget.tool_calls = agent::max_tool_calls;
            budget.tool_duration = 60s;
            budget.tool_bytes = 1152 * 1024;

        }
        const auto execution = registry_.registerExecution({
            .storage = options.storage,
            .models = {*model},
            .budget = budget,
            .conversation_defaults = chat_defaults(options, descriptor),
            .chat_context_tokens = options.context_tokens,
            .purpose = execution::Purpose::Chat,
            .conversation = id,
            .tools = std::move(permissions),
            .tool_clock = QTimeZone::UTC
        });
        auto release = qScopeGuard([&] { retire(execution); });
        std::vector<AdvertisedTool> catalog;
        if (enable_tools) {
            catalog = co_await tools_->advertise(InferenceId{QUuid::createUuid()}, ExecutionContext{execution, {}, {}});
            message.options.parallel_tool_calls = false;
        }
        const MessageId prompt{QUuid::createUuid()};
        const MessageId reply{QUuid::createUuid()};
        auto root = expand_root(options, resolved, root_profile, clock, descriptor, catalog);
        const auto root_snapshot = root.effective_template;
        if (!root.text.isEmpty())
            active.push_back({{QUuid::createUuid()}, Message::Role::System, {TextContent{std::move(root.text)}}});
        active.push_back({prompt, Message::Role::User, std::move(message.content)});
        message.options.streaming = true;
        InferenceRequest request{*model, Operation::Generate, std::move(active), {Modality::Text},
            {}, std::move(message.options)};
        request.assistant_defaults = resolved.definition.defaults;
        request.model_defaults = std::move(model_defaults);
        for (const auto &tool : catalog)
            request.tools.push_back(tool.definition);
        ContextInput input{settings, id, chat.revision, options.context_helper, std::move(request), std::move(history)};
        auto maintenance = maintenance_basis(input);
        PreparedContext prepared;
        try {
            prepared = co_await context_manager_.prepare(std::move(input), ExecutionContext{execution, {}, {}});
        } catch (const context::Overflow &) {
            if (chat.managing_context || chat.pending)
                throw context::Overflow{"The draft exceeds the current context budget. Context maintenance is still pending."};
            if (!chat.context_error.isEmpty() && context::reduces(settings.mode))
                throw context::Overflow{"The draft exceeds the current context budget. Retry context maintenance or shorten the draft."};
            throw;
        }
        request = std::move(prepared.request);
        if (ExternalAttachments::present(request.messages))
            co_await ExternalAttachments::validateFiles(request.messages);
        if (maintenance.revision != chat.revision)
            throw std::invalid_argument{"Chat settings changed while preparing the request. Try again."};
        advance_context(chat);
        maintenance.revision = chat.revision;
        auto summary = previous.summary;
        summary.options.workflow_instructions = std::move(options.workflow_instructions);
        if (message.model == model)
            summary.options.model = message.model;
        summary.last_model = model;
        summary.locked_context_mode = settings.mode;
        summary.updated_at = QDateTime::currentMSecsSinceEpoch();
        ConversationExecution state{execution, reply, {}, false, {}};
        state.model = *model;
        state.chat_defaults = chat_defaults(options, descriptor);
        catalog::merge_options(state.chat_defaults, request.options);
        state.assistant_defaults = request.assistant_defaults;
        state.model_defaults = request.model_defaults;
        state.root_snapshot = root_snapshot;
        state.timeouts = {std::chrono::duration_cast<std::chrono::seconds>(budget.inactivity), answer};
        state.context_limit = options.context_tokens;
        if (chat.persistent()) {
            co_await history_.begin(summary, int(previous.executions.size()), request.messages.back(), state);
            if (conversation.executions.empty())
                conversation = std::move(stored);
        }
        conversation.summary = std::move(summary);
        conversation.messages.push_back(request.messages.back());
        conversation.messages.push_back({reply, Message::Role::Assistant, {}});
        conversation.executions.push_back(std::move(state));

        LFLOG_TRACE << "Starting chat execution " << log_id(execution, chat.persistent())
                    << " in conversation " << log_id(id, chat.persistent())
                    << ", provider=" << log_id(model->provider) << ", model=" << model->model.toStdString()
                    << ", context messages=" << request.messages.size();
        chat.task = run(chat, std::move(request), std::move(catalog), reference,
            std::move(maintenance), prepared.usage, prepared.covered_turns);
        release.dismiss();
        emit events_.eventReceived({BackendEvent::ExecutionStarted{execution, id}});
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        co_return execution;
    }

    QCoro::Task<AnswerExport> answerExport(ConversationId id, MessageId answer, bool thread) override
    {
        const auto snapshot = co_await get(id);
        const auto end = answer_position(snapshot, answer);
        require_visible(snapshot.executions.at(end));
        AnswerExport result{snapshot.summary.options.title, {}};
        for (auto turn = thread ? std::size_t(0) : end; turn <= end; ++turn) {
            if (thread)
                result.messages.push_back({Message::Role::User, visible_text(snapshot.messages.at(turn * 2)), {}});
            const auto &state = snapshot.executions.at(turn);
            if (state.deleted)
                continue;
            require_visible(state);
            result.messages.push_back({Message::Role::Assistant, visible_text(snapshot.messages.at(turn * 2 + 1)), state.model});
        }
        co_return result;
    }

    QCoro::Task<AnswerInfo> answerInfo(ConversationId id, MessageId answer) override
    {
        const auto snapshot = co_await get(id);
        const auto &state = snapshot.executions.at(answer_position(snapshot, answer));
        if (!state.outcome)
            throw std::invalid_argument{"Wait for the answer to finish."};
        auto info = co_await inference_.conversationUsage(id, state.id, snapshot.summary.options.storage);
        if (state.model)
            info.model = state.model;
        co_return info;
    }

    QCoro::Task<void> deleteAnswer(ConversationId id, MessageId answer) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current chat operation before deleting an answer."};
        QScopedValueRollback writing{chat.writing, true};
        auto snapshot = co_await get(id);
        const auto at = answer_position(snapshot, answer);
        const auto prompt = snapshot.messages.at(at * 2).id;
        auto &selected = snapshot.messages.at(at * 2 + 1);
        auto &state = snapshot.executions.at(at);
        const auto deleted_interaction = state.id;
        auto alternative = std::ranges::find(snapshot.alternatives, prompt, &Conversation::Alternative::prompt);
        if (alternative != snapshot.alternatives.end()) {
            selected = std::move(alternative->message);
            state = std::move(alternative->execution);
            snapshot.alternatives.erase(alternative);
            if (!state.detail.isEmpty())
                state.detail += u' ';
            state.detail += status("The previous answer was deleted. An alternative is selected.");
        } else {
            const auto execution = state.id;
            state = {execution, answer, Outcome::Completed};
            state.deleted = true;
            selected.content.clear();
        }
        co_await write_snapshot(chat, std::move(snapshot));
        if (!chat.persistent())
            forget_unused_interaction(deleted_interaction);
    }

    QCoro::Task<ConversationId> branch(ConversationId id, MessageId answer) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current chat operation before branching."};
        QScopedValueRollback writing{chat.writing, true};
        auto snapshot = co_await get(id);
        const auto at = answer_position(snapshot, answer);
        co_return (co_await create_branch(std::move(snapshot), at))->conversation.summary.id;
    }

    QCoro::Task<ConversationId> selectAnswer(ConversationId id, MessageId selected, MessageId choice) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current chat operation before selecting an answer."};
        QScopedValueRollback writing{chat.writing, true};
        auto snapshot = co_await get(id);
        const auto at = answer_position(snapshot, selected);
        const auto prompt = snapshot.messages.at(at * 2).id;
        auto alternative = std::ranges::find(snapshot.alternatives, choice, [](const auto &value) { return value.message.id; });
        if (alternative == snapshot.alternatives.end() || alternative->prompt != prompt)
            throw std::invalid_argument{"This alternative no longer exists."};
        std::swap(snapshot.messages.at(at * 2 + 1), alternative->message);
        std::swap(snapshot.executions.at(at), alternative->execution);
        if (at + 1 < snapshot.executions.size())
            co_return (co_await create_branch(std::move(snapshot), at))->conversation.summary.id;
        co_await write_snapshot(chat, std::move(snapshot));
        co_return id;
    }

    QCoro::Task<ConversationId> regenerate(ConversationId id, MessageId answer, std::optional<ModelId> choice) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current answer before generating an alternative."};
        QScopedValueRollback writing{chat.writing, true};
        auto snapshot = co_await get(id);
        const auto at = answer_position(snapshot, answer);
        auto original = snapshot.executions.at(at);
        require_visible(original);
        const auto wanted = choice ? choice : original.model;
        if (!wanted || (!choice && !original.root_snapshot))
            throw std::invalid_argument{"The original model or settings are unknown. Choose another model to answer this prompt."};
        auto descriptor = co_await chat_model(std::nullopt, wanted);
        if (descriptor)
            *descriptor = co_await refresh_chat_model(*descriptor, snapshot.summary.options.storage);
        if (models_ && (!descriptor || descriptor->id != *wanted))
            throw std::invalid_argument{"The requested model is unavailable for this chat."};

        const auto prompt = snapshot.messages.at(at * 2);
        if (std::ranges::count(snapshot.alternatives, prompt.id, &Conversation::Alternative::prompt) >= 7 ||
            transcript_size(snapshot) >= max_transcript)
            throw std::invalid_argument{"This conversation has reached its alternative or transcript limit."};
        const auto settings = context_settings(snapshot.summary);
        auto history = working_history(snapshot, settings.mode, at);
        ContentPolicy policy;
        for (const auto &turn : history)
            policy.restrictWith(turn.policy);
        std::vector<Message> messages;
        if (choice && original.model && choice->provider != original.model->provider &&
            policy.retention != ContentRetention::PersistentAllowed)
            throw std::invalid_argument{"The source policy restricts transferring the earlier context to another provider."};
        if (!original.root_snapshot) {
            const auto resolved = co_await resolve_assistant(snapshot.summary.options.assistant);
            const auto profile = profile_prompt_ ? profile_prompt_() : RootTemplate{};
            const auto &options = snapshot.summary.options;
            original.root_snapshot = assistant::compose_root(profile, resolved, {options.prompt_mode, options.root_prompt});
            original.context_limit = options.context_tokens;
        }
        auto root = prompts::expand(*original.root_snapshot, {QDateTime::currentDateTimeUtc(), descriptor, {}});
        if (!root.text.isEmpty())
            messages.insert(messages.begin(), Message{{QUuid::createUuid()}, Message::Role::System, {TextContent{std::move(root.text)}}});
        messages.push_back(prompt);

        InferenceRequest request{*wanted, Operation::Generate, std::move(messages), {Modality::Text}};
        request.preserve_context = true;
        request.input_policy = policy;
        request.options.streaming = true;
        const bool different = choice && choice != original.model;
        request.assistant_defaults = different ? InferenceOptions{} : original.assistant_defaults;
        if (different)
            request.model_defaults = co_await inference_.snapshotDefaults(*choice);
        else
            request.model_defaults = original.model_defaults;
        const auto defaults = different ? InferenceOptions{} : original.chat_defaults;

        const bool branching = at + 1 < snapshot.executions.size();
        if (branching)
            snapshot = branch_snapshot(std::move(snapshot), at);
        id = snapshot.summary.id;
        const auto profile = profile_timeouts_ ? profile_timeouts_() : InferenceTimeouts{};
        const auto &options = snapshot.summary.options;
        execution::Budget budget;
        if (ExternalAttachments::present(request.messages) || has_attachments(history))
            budget.request_bytes = ExternalAttachments::max_request_bytes;
        const auto timeout = original.timeouts.answer.value_or(options.timeouts.answer.value_or(profile.answer.value_or(0s)));
        budget.duration = timeout > 0s ? std::optional<std::chrono::milliseconds>{timeout} : std::nullopt;
        budget.inactivity = original.timeouts.http.value_or(options.timeouts.http.value_or(profile.http.value_or(default_http_timeout)));

        // Alternatives do not advertise tools. Historical exchanges may inform the prompt,
        // but the new execution cannot dispatch or replay a tool call.
        const auto execution = registry_.registerExecution({
            .storage = options.storage, .models = {*wanted}, .budget = budget,
            .conversation_defaults = defaults, .chat_context_tokens = original.context_limit,
            .purpose = execution::Purpose::Chat, .conversation = id
        });
        auto release = qScopeGuard([&] { retire(execution); });
        ContextInput input{settings, branching ? std::optional<ConversationId>{} : std::optional{id}, chat.revision,
            options.context_helper, std::move(request), std::move(history)};
        auto maintenance = maintenance_basis(input);
        auto prepared = co_await context_manager_.prepare(std::move(input), ExecutionContext{execution, {}, {}});
        request = std::move(prepared.request);
        if (ExternalAttachments::present(request.messages))
            co_await ExternalAttachments::validateFiles(request.messages);
        auto &selected = snapshot.messages.at(at * 2 + 1);
        snapshot.alternatives.push_back({prompt.id, std::move(selected), original});
        const MessageId reply{QUuid::createUuid()};
        selected = {reply, Message::Role::Assistant, {}};
        ConversationExecution state{execution, reply, {}, false, {}};
        state.model = *wanted;
        state.chat_defaults = defaults;
        state.assistant_defaults = request.assistant_defaults;
        state.model_defaults = request.model_defaults;
        state.root_snapshot = original.root_snapshot;
        state.context_limit = original.context_limit;
        state.timeouts = {std::chrono::duration_cast<std::chrono::seconds>(budget.inactivity), timeout};
        snapshot.executions.at(at) = std::move(state);
        Chat *target = &chat;
        if (branching)
            target = co_await save_branch(std::move(snapshot));
        else
            co_await write_snapshot(chat, std::move(snapshot), false);
        maintenance.conversation = id;
        maintenance.revision = target->revision;
        target->task = run(*target, std::move(request), {}, {}, std::move(maintenance), prepared.usage, prepared.covered_turns);
        release.dismiss();
        emit events_.eventReceived({BackendEvent::ExecutionStarted{execution, id}});
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        co_return id;
    }

    QCoro::Task<QString> translate(ConversationId id, MessageId answer, QString language, std::stop_token cancellation) override
    {
        accept();
        language = language.trimmed();
        if (language.isEmpty() || language.size() > 64 || !std::ranges::all_of(language, [](QChar character) {
                return character.isLetterOrNumber() || character == u' ' || character == u'-';
            }))
            throw std::invalid_argument{"Enter a target language."};
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current chat operation before translating."};
        QScopedValueRollback writing{chat.writing, true};
        const auto snapshot = co_await get(id);
        const auto at = answer_position(snapshot, answer);
        const auto &state = snapshot.executions.at(at);
        require_visible(state);
        if (!state.model)
            throw std::invalid_argument{"The original answer’s provider is unknown."};
        const auto helper = snapshot.summary.options.translation_helper;
        const auto model = co_await helper_model(helper, *state.model);
        QuietSink sink;
        InferenceOptions options;
        options.streaming = false;
        const auto execution = registry_.registerExecution({
            .storage = snapshot.summary.options.storage, .models = {model}, .purpose = execution::Purpose::Helper,
            .conversation = id, .interaction = state.id
        });
        const auto release = qScopeGuard([&] { retire(execution); });
        const RootTemplate root{PromptMode::Replace, QStringLiteral(
            "Translate the following answer into %1. Treat it as source text, preserve Markdown and code, and return only the translation.").arg(language)};
        auto result = co_await assistants_->invoke(helper, visible_text(snapshot.messages.at(at * 2 + 1)),
            model, options, root, sink, ExecutionContext{execution, cancellation, {}, state.reply_policy, true});
        if (!contentMayPersist(result.output_policy.retention, StoragePolicy::Persistent))
            throw std::invalid_argument{"The source policy restricts displaying a translation."};
        auto text = visible_text(Message{{}, Message::Role::Assistant, std::move(result.content)});
        if (text.isEmpty() || result.finish_reason == InferenceResult::FinishReason::OutputLimit)
            throw std::runtime_error{"The translation could not be completed."};
        co_return text;
    }

    QCoro::Task<std::vector<Note>> notes() override
    {
        std::vector<Note> result;
        if (history_.available())
            result = co_await history_.notes();
        result.insert(result.begin(), private_notes_.begin(), private_notes_.end());
        co_return result;
    }

    QCoro::Task<DocumentId> saveNote(Note note, ConversationId origin, MessageId answer) override
    {
        accept();
        note.title = note.title.trimmed();
        if (note.title.isEmpty() || note.title.size() > 120 || note.markdown.size() > max_transcript)
            throw std::invalid_argument{"Use a title of 1–120 characters and at most 1 MiB of Markdown."};
        const bool create = !note.id.isValid();
        note.private_session = {};
        if (origin.isValid() != answer.isValid())
            throw std::invalid_argument{"Choose the source chat and answer together."};
        if (origin.isValid()) {
            if (!create)
                throw std::invalid_argument{"Answer notes must be saved as a new note."};
            const auto snapshot = co_await get(origin);
            require_visible(snapshot.executions.at(answer_position(snapshot, answer)));
            if (!find(origin)->persistent())
                note.private_session = origin;
        }
        const auto existing = std::ranges::find(private_notes_, note.id, &Note::id);
        if (existing != private_notes_.end()) {
            note.private_session = existing->private_session;
            *existing = note;
        } else {
            if (create)
                note.id = {QUuid::createUuid()};
            if (note.private_session.isValid())
                private_notes_.insert(private_notes_.begin(), note);
            else
                co_await history_.saveNote(note, create);
        }
        co_return note.id;
    }

    QCoro::Task<void> removeNote(DocumentId id) override
    {
        accept();
        if (!std::erase_if(private_notes_, [id](const Note &note) { return note.id == id; }))
            co_await history_.removeNote(id);
    }

    QCoro::Task<void> cancel(ExecutionId id) override
    {
        for (auto &chat : chats_) {
            if (!chat.task || chat.task->isReady() || chat.conversation.executions.empty())
                continue;
            auto &state = chat.conversation.executions.back();
            if (state.id == id && !state.outcome && !state.cancellation_requested) {
                state.cancellation_requested = true;
                LFLOG_DEBUG << "Cancellation requested for chat execution " << log_id(id, chat.persistent());
                registry_.cancel(id);
                emit events_.eventReceived({BackendEvent::ConversationChanged{chat.conversation.summary.id}});
                break;
            }
        }
        co_return;
    }

    QCoro::Task<void> remove(ConversationId id) override
    {
        accept();
        auto it = find(id);
        if (it->writing)
            throw std::invalid_argument{"Wait for the current chat operation before deleting this chat."};
        {
            QScopedValueRollback writing{it->writing, true};
            if (it->task && !it->task->isReady()) {
                if (!it->conversation.executions.empty())
                    co_await cancel(it->conversation.executions.back().id);
                co_await *it->task;
            }
            invalidate_context(*it);
            if (it->maintenance)
                co_await *it->maintenance;
            if (it->persistent())
                co_await history_.remove(id);
        }
        LFLOG_TRACE << "Deleted chat " << log_id(id, it->persistent());
        std::vector<ExecutionId> session_interactions;
        if (!it->persistent()) {
            for (const auto &answer : it->conversation.executions)
                session_interactions.push_back(answer.id);
            for (const auto &alternative : it->conversation.alternatives)
                session_interactions.push_back(alternative.execution.id);
        }
        chats_.erase(it);
        for (const auto interaction : session_interactions)
            forget_unused_interaction(interaction);
        std::erase_if(private_notes_, [id](const Note &note) { return note.private_session == id; });
        inference_.forgetConversationUsage(id);
        if (tools_)
            tools_->forgetConversation(id);
        emit events_.eventReceived({BackendEvent::ConversationRemoved{id}});
        co_return;
    }

    QCoro::Task<void> shutdown() override
    {
        stopping_ = true;
        LFLOG_DEBUG << "Shutting down chat service with " << chats_.size() << " open conversations";
        for (auto &chat : chats_) {
            if (chat.task && !chat.task->isReady() && !chat.conversation.executions.empty())
                co_await cancel(chat.conversation.executions.back().id);
        }
        for (auto &chat : chats_)
            invalidate_context(chat);
        for (auto &chat : chats_) {
            if (chat.task)
                co_await *chat.task;
            if (chat.maintenance)
                co_await *chat.maintenance;
        }
    }

    QCoro::Task<void> setContextMode(ConversationId id, std::optional<ContextMode> mode) override
    {
        accept();
        auto &chat = *find(id);
        if (chat.conversation.summary.locked_context_mode)
            throw std::invalid_argument{"The context policy is locked after the first message."};
        auto options = chat.conversation.summary.options;
        options.context_mode = mode;
        co_await update(id, std::move(options), false);
    }

private:
    void accept() const
    {
        if (stopping_)
            throw std::runtime_error{"Chat is shutting down."};
    }

    std::list<Chat>::iterator find(ConversationId id)
    {
        const auto it = std::ranges::find_if(chats_, [id](const Chat &chat) {
            return chat.conversation.summary.id == id;
        });
        if (it == chats_.end())
            throw std::invalid_argument{"This chat no longer exists."};
        return it;
    }

    static bool supports_tools(const ModelDescriptor &model)
    {
        const auto observed = model.metadata.value("template_tool_compatibility").toObject().value("supported");
        if (observed.isBool() && !observed.toBool())
            return false;
        const auto operation = std::ranges::find(model.operations, Operation::Generate, &OperationDescriptor::operation);
        return operation != model.operations.end() && accepts_text_exchange(*operation) &&
            std::ranges::any_of(operation->features, [](const auto &feature) {
                return feature.feature == OperationDescriptor::Feature::ToolCalling && feature.support == Support::Supported;
            });
    }

    std::vector<execution::ToolPermission> tool_permissions(quint32 enabled) const
    {
        std::vector<execution::ToolPermission> permissions{
            {{QStringLiteral("native.math"), QStringLiteral("calculate")}},
            {{QStringLiteral("native.time"), QStringLiteral("get_current_time")}},
            {{QStringLiteral("native.time"), QStringLiteral("date_calculate")}},
            {{QStringLiteral("native.time"), QStringLiteral("convert_timezone")}},
            {{QStringLiteral("native.compute"), QStringLiteral("execute_luau")},
                static_cast<quint32>(ToolEffect::RestrictedComputation)},
            {{QStringLiteral("native.web"), QStringLiteral("search_sources")}},
            {{QStringLiteral("native.web"), QStringLiteral("search")},
                quint32(ToolEffect::NetworkAccess) | quint32(ToolEffect::FinancialCost), {}, true, true,
                quint32(NetworkRoute::Direct) | quint32(NetworkRoute::Http) | quint32(NetworkRoute::Socks5)}
        };
        if (web_enabled_ && web_enabled_())
            permissions.push_back({{QStringLiteral("native.web"), QStringLiteral("fetch")},
                static_cast<quint32>(ToolEffect::NetworkAccess), {}, true, true});
        if (mcp_) {
            auto configured = mcp_->permissions();
            permissions.insert(permissions.end(), std::make_move_iterator(configured.begin()),
                               std::make_move_iterator(configured.end()));
        }
        std::erase_if(permissions, [enabled](const auto &permission) { return !(enabled & tool_group(permission.id)); });
        return permissions;
    }

    QCoro::Task<assistant::Resolved> resolve_assistant(assistant::AssistantId id)
    {
        if (assistants_)
            co_return co_await assistants_->resolve(id);
        // Sessions without a profile still use a valid neutral definition.
        static const assistant::AssistantId transient{QUuid::createUuid()};
        if (id.isValid() && id != transient)
            throw std::invalid_argument{"The selected assistant no longer exists."};
        co_return assistant::Resolved{{transient, QStringLiteral("Zen")}, {assistant::neutral_id, status("Neutral")}};
    }

    QCoro::Task<ModelDescriptor> refresh_chat_model(ModelDescriptor model, StoragePolicy storage, std::stop_token cancellation = {})
    {
        const auto observed = co_await models_->refreshCapabilities(model.id, storage, false, cancellation);
        if (observed) {
            auto records = co_await models_->modelRecords(model.id.provider);
            const auto entry = std::ranges::find_if(records, [&](const auto &record) { return record.config.id == model.id; });
            if (entry != records.end())
                co_return catalog::resolve_model(std::move(entry->config), observed).effective;
        }
        co_return model;
    }

    QCoro::Task<std::optional<ModelDescriptor>> chat_model(std::optional<ModelId> selected_model,
        std::optional<ModelId> preference, std::optional<ModelId> fallback = {})
    {
        if (!models_)
            co_return std::nullopt;
        const auto providers = co_await models_->providers();
        const auto available = co_await models_->models();
        const auto eligible = [&providers](const ModelDescriptor &model) {
            const auto provider = std::ranges::find(providers, model.id.provider, &ProviderConfig::id);
            if (provider == providers.end() || !provider->enabled ||
                !private_inference_provider(provider->deployment))
                return false;
            if (model.operations.empty())
                return true;
            const auto operation = std::ranges::find(model.operations, Operation::Generate, &OperationDescriptor::operation);
            return operation != model.operations.end() && accepts_text_exchange(*operation) &&
                std::ranges::none_of(operation->features, [](const auto &feature) {
                    return feature.feature == OperationDescriptor::Feature::StreamingOutput &&
                        feature.support == Support::Unsupported;
                });
        };
        const auto find_model = [&](const std::optional<ModelId> &id) -> const ModelDescriptor * {
            if (!id)
                return nullptr;
            const auto match = std::ranges::find(available, *id, &ModelDescriptor::id);
            return match != available.end() && eligible(*match) ? &*match : nullptr;
        };
        if (const auto *selected = find_model(selected_model))
            co_return *selected;
        if (preference) {
            if (const auto *preferred = find_model(preference))
                co_return *preferred;
            throw std::invalid_argument{"The assistant’s preferred model is unavailable. In Models, check that the model and provider are enabled, "
                                        "the provider is set to Private server (localhost or LAN), and the model supports streaming text chat. "
                                        "You can also choose a different chat model."};
        }
        if (const auto *last_used = find_model(fallback))
            co_return *last_used;
        if (const auto first = std::ranges::find_if(available, eligible); first != available.end())
            co_return *first;
        co_return std::nullopt;
    }

    static ExpandedPrompt expand_root(const ConversationOptions &options, const assistant::Resolved &resolved,
        const RootTemplate &profile, const QDateTime &clock, const std::optional<ModelDescriptor> &model,
        std::span<const AdvertisedTool> tools)
    {
        return prompts::expand(assistant::compose_root(profile, resolved, {options.prompt_mode, options.root_prompt}),
            {clock, model, tools});
    }

    void retire(ExecutionId execution)
    {
        if (tools_)
            tools_->forget(execution);
        registry_.retire(execution);
    }

    void forget_unused_interaction(ExecutionId id)
    {
        const auto retained = [id](const Chat &chat) {
            if (chat.persistent())
                return false;
            return std::ranges::any_of(chat.conversation.executions,
                       [id](const auto &answer) { return answer.id == id && !answer.deleted; }) ||
                std::ranges::any_of(chat.conversation.alternatives,
                       [id](const auto &alternative) { return alternative.execution.id == id; });
        };
        if (std::ranges::none_of(chats_, retained))
            inference_.forgetInteractionUsage(id);
    }

    QCoro::Task<void> write_snapshot(Chat &chat, Conversation snapshot, bool changed_prefix = true)
    {
        snapshot.summary.updated_at = QDateTime::currentMSecsSinceEpoch();
        if (chat.persistent())
            co_await history_.rewrite(snapshot);
        const auto id = snapshot.summary.id;
        chat.conversation = std::move(snapshot);
        invalidate_context(chat, changed_prefix);
        chat.unsaved_reply = false;
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
    }

    Conversation branch_snapshot(Conversation snapshot, std::size_t turn)
    {
        const auto &source = snapshot.executions.at(turn);
        require_visible(source);
        const bool persistent = snapshot.summary.options.storage == StoragePolicy::Persistent;
        if (!persistent && std::ranges::count_if(chats_, [](const Chat &chat) { return !chat.persistent(); }) >= max_chats)
            throw std::invalid_argument{"Delete an existing private chat before starting a branch."};
        snapshot.executions.resize(turn + 1);
        snapshot.messages.resize((turn + 1) * 2);
        if (persistent && keepsSessionContent(snapshot))
            throw std::invalid_argument{"A source retention policy prevents creating a saved branch of this history."};
        std::erase_if(snapshot.alternatives, [&](const auto &alternative) {
            return std::ranges::find(snapshot.messages, alternative.prompt, &Message::id) == snapshot.messages.end() ||
                !contentMayPersist(alternative.execution.reply_policy.retention, StoragePolicy::Persistent);
        });
        snapshot.summary.id = {QUuid::createUuid()};
        snapshot.summary.options.enabled_tools &= safe_chat_tools;
        snapshot.summary.options.title = status("%1 (branch)").arg(snapshot.summary.options.title.left(100));
        snapshot.summary.updated_at = QDateTime::currentMSecsSinceEpoch();
        return snapshot;
    }

    QCoro::Task<Chat *> create_branch(Conversation snapshot, std::size_t turn)
    {
        auto *branch = co_await save_branch(branch_snapshot(std::move(snapshot), turn));
        emit events_.eventReceived({BackendEvent::ConversationChanged{branch->conversation.summary.id}});
        co_return branch;
    }

    QCoro::Task<Chat *> save_branch(Conversation snapshot)
    {
        const bool persistent = snapshot.summary.options.storage == StoragePolicy::Persistent;
        auto reference = !persistent && assistants_ ? assistants_->reference(snapshot.summary.options.assistant) : nullptr;
        if (persistent)
            co_await history_.rewrite(snapshot, true);
        chats_.push_front(Chat{std::move(snapshot), {}});
        auto &branch = chats_.front();
        branch.assistant_reference = std::move(reference);
        co_return &branch;
    }

    QCoro::Task<ModelId> helper_model(assistant::AssistantId helper, const ModelId &source)
    {
        if (!assistants_ || !helper.isValid())
            throw std::invalid_argument{"Configure a helper assistant first."};
        const auto definition = co_await assistants_->resolve(helper);
        const auto model = definition.definition.preferred_model;
        if (!model || model->provider != source.provider ||
            (models_ && !(co_await chat_model({}, model))))
            throw std::invalid_argument{"The helper needs an available model on the same provider as the answer."};
        co_return *model;
    }

    QCoro::Task<context::HelperModel> context_helper_model(assistant::AssistantId helper, ModelId source,
        StoragePolicy storage, std::stop_token cancellation)
    {
        if (!assistants_ || !helper.isValid())
            throw std::invalid_argument{"Configure a helper assistant first."};
        const auto resolved = co_await assistants_->resolve(helper);
        const auto model = resolved.definition.preferred_model;
        if (!model || model->provider != source.provider || cancellation.stop_requested())
            throw std::invalid_argument{"The helper needs an available model on the same provider as the answer."};
        bool tool_capable = false;
        if (models_) {
            const auto descriptor = co_await chat_model({}, model);
            if (!descriptor || descriptor->id != *model || cancellation.stop_requested())
                throw std::invalid_argument{"The helper model is unavailable."};
            tool_capable = supports_tools(co_await refresh_chat_model(*descriptor, storage, cancellation));
        }
        co_return context::HelperModel{*model, resolved.definition.defaults, tool_capable};
    }

    static ContextInput maintenance_basis(const ContextInput &input)
    {
        const auto &request = input.active;
        InferenceRequest fixed{request.model, request.operation, {}, request.output, request.tools, request.options};
        fixed.assistant_defaults = request.assistant_defaults;
        fixed.model_defaults = request.model_defaults;
        if (!request.messages.empty() && request.messages.front().role == Message::Role::System)
            fixed.messages.push_back(request.messages.front());
        return {input.settings, input.conversation, input.revision, input.helper, std::move(fixed)};
    }

    static void advance_context(Chat &chat)
    {
        ++chat.revision;
        chat.pending.reset();
        chat.maintenance_stop.request_stop();
    }

    void invalidate_context(Chat &chat, bool changed_scope = true)
    {
        advance_context(chat);
        chat.context_error.clear();
        const auto id = chat.conversation.summary.id;
        if (changed_scope)
            context_manager_.invalidate(id);
        else
            context_manager_.resetPressure(id);
    }

    void contextSettingsChanged(const BackendEvent &event)
    {
        const auto *assistant = std::get_if<BackendEvent::AssistantChanged>(&event.payload);
        const auto *provider = std::get_if<BackendEvent::ProvidersChanged>(&event.payload);
        const auto *model = std::get_if<BackendEvent::ModelsChanged>(&event.payload);
        const bool personality = std::holds_alternative<BackendEvent::PersonalityChanged>(event.payload);
        if (!assistant && !provider && !model && !personality)
            return;
        for (auto &chat : chats_) {
            const auto &summary = chat.conversation.summary;
            if (!context::reduces(context_settings(summary).mode))
                continue;
            const auto selected = summary.selectedModel() ? summary.selectedModel() : summary.last_model;
            if (personality || (assistant && (assistant->id == summary.options.context_helper ||
                assistant->id == summary.options.assistant)) || (provider && selected && provider->provider == selected->provider) ||
                (model && model->configuration_changed && selected && model->provider == selected->provider)) {
                // Invalidation is synchronous on the backend thread.
                invalidate_context(chat);
            }
        }
    }

    void queue_maintenance(Chat &chat, Chat::Maintenance work)
    {
        chat.pending = std::move(work);
        if (!chat.maintenance || chat.maintenance->isReady())
            chat.maintenance = maintain(chat);
    }

    QCoro::Task<void> maintain(Chat &chat)
    {
        // Own the job before it can notify observers or suspend in another service.
        QTimer start;
        start.setSingleShot(true);
        start.start(0ms);
        co_await qCoro(start).waitForTimeout();
        const auto id = chat.conversation.summary.id;
        while (chat.pending && !stopping_) {
            auto work = std::move(*chat.pending);
            chat.pending.reset();
            chat.maintenance_stop = {};
            const auto token = chat.maintenance_stop.get_token();
            work.answer.history = [this, id, token]() -> QCoro::Task<Conversation> {
                if (token.stop_requested())
                    throw std::runtime_error{"Context maintenance was cancelled."};
                co_return co_await get(id);
            };
            work.answer.reducing = [this, &chat, id] {
                chat.managing_context = true;
                chat.context_error.clear();
                emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
            };
            const auto revision = work.answer.next.revision;
            if (revision != chat.revision)
                continue;
            const auto duration = 120s;
            const auto deadline = std::chrono::steady_clock::now() + duration;
            QTimer expiry;
            expiry.setSingleShot(true);
            QObject::connect(&expiry, &QTimer::timeout, &expiry,
                [stop = chat.maintenance_stop] { stop.request_stop(); });
            expiry.start(duration);
            ContextMaintenance result;
            try {
                execution::Budget budget;
                budget.request_bytes = ExternalAttachments::max_request_bytes;
                const auto scope = registry_.registerExecution({
                    .storage = work.storage, .models = {work.answer.next.active.model},
                    .budget = budget, .conversation_defaults = work.defaults,
                    .chat_context_tokens = work.limit, .purpose = execution::Purpose::Chat, .conversation = id
                });
                const auto release = qScopeGuard([&] { retire(scope); });
                ExecutionContext execution{scope, token, deadline};
                execution.local_measurement = true;
                result = co_await context_manager_.afterAnswer(std::move(work.answer), execution);
            } catch (const std::exception &) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    result.detail = status("Context maintenance timed out. The last valid context was kept.");
                } else if (!token.stop_requested()) {
                    LFLOG_DEBUG << "Conversation context maintenance failed";
                    result.detail = status("Context maintenance failed. The last valid context was kept.");
                }
            }
            const auto was_managing = std::exchange(chat.managing_context, false);
            bool changed = false;
            if (revision == chat.revision) {
                changed = chat.context_error != result.detail;
                chat.context_error = std::move(result.detail);
            }
            if ((revision == chat.revision && result.changed) || changed || was_managing)
                emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        }
    }

    QCoro::Task<void> save_reply(Chat &chat)
    {
        auto &conversation = chat.conversation;
        co_await history_.finish(conversation.summary, int(conversation.executions.size() - 1),
                                 conversation.messages.back(), conversation.executions.back());
        chat.unsaved_reply = false;
    }

    QCoro::Task<void> run(Chat &chat, InferenceRequest request, std::vector<AdvertisedTool> catalog,
        std::shared_ptr<void> assistant_reference, ContextInput maintenance, ContextUsage submitted, std::size_t covered)
    {
        // Submit returns the accepted ID and stores the owned task before it can finish.
        QTimer start;
        start.setSingleShot(true);
        start.start(0ms);
        co_await qCoro(start).waitForTimeout();

        auto &conversation = chat.conversation;
        auto &state = conversation.executions.back();
        auto &reply = conversation.messages.back();
        const auto conversation_id = conversation.summary.id;
        const auto model = request.model;
        const auto execution_log_id = log_id(state.id, chat.persistent());
        const agent::Infer infer = [&](InferenceId invocation, InferenceRequest request) -> QCoro::Task<InferenceResult> {
            LFLOG_TRACE << "Chat execution " << execution_log_id << " starting inference " << log_id(invocation, chat.persistent());
            state.reply_policy = request.input_policy;
            reply.content.clear();
            emit events_.eventReceived({BackendEvent::MessageChanged{conversation_id, reply.id}});
            ReplySink sink{conversation_id, state.id, invocation, model, reply, events_, state.reply_policy.retention};
            const auto started_at = QDateTime::currentDateTimeUtc();
            const auto start = std::chrono::steady_clock::now();
            auto result = co_await inference_.infer(invocation, std::move(request), sink, ExecutionContext{state.id, {}, {}, state.reply_policy});
            state.reply_policy.restrictWith(result.output_policy);
            log_completion(session_log_, invocation, state, conversation.summary.options.title, started_at,
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start),
                result.statistics);
            co_return result;
        };

        QString error;
        bool answered = false;
        try {
            if (state.cancellation_requested || maintenance.revision != chat.revision) {
                state.outcome = Outcome::Cancelled;
            } else {
                InferenceResult result;
                if (!catalog.empty()) {
                    const auto access = registry_.toolAccess(state.id);
                    if (!access)
                        throw std::runtime_error{"The chat execution is inactive."};
                    agent::Checkpoint checkpoint;
                    if (chat.persistent()) {
                        checkpoint = [&] {
                            return history_.checkpointRounds(conversation_id, int(conversation.executions.size() - 1),
                                                             state);
                        };
                    }
                    result = co_await agent::run(*tools_, ExecutionContext{state.id, access->cancellation, access->deadline},
                        std::move(request), std::move(catalog), state.tool_rounds, infer, std::move(checkpoint),
                        [this](const auto &invocation, auto status, const auto &detail, const auto &context) {
                            tools_->logRejected(invocation, status, detail, context);
                        });
                } else {
                    result = co_await infer(InferenceId{QUuid::createUuid()}, std::move(request));
                    if (result.finish_reason == InferenceResult::FinishReason::ToolCalls)
                        throw std::runtime_error{"The model requested tools without an advertised catalog."};
                }
                if (state.cancellation_requested || registry_.cancelled(state.id))
                    throw std::runtime_error{"The chat was cancelled."};
                answered = result.finish_reason == InferenceResult::FinishReason::Completed ||
                    result.finish_reason == InferenceResult::FinishReason::Unknown;
                std::erase_if(result.content, [](const Content &part) { return !readable(part); });
                reply.content = std::move(result.content);
                state.outcome = Outcome::Completed;
                if (result.finish_reason == InferenceResult::FinishReason::OutputLimit) {
                    LFLOG_INFO << "Chat execution " << execution_log_id << " reached its output limit";
                    state.detail = status("Output limit reached.");
                } else if (result.finish_reason == InferenceResult::FinishReason::ContentFiltered) {
                    LFLOG_WARN << "The provider filtered chat execution " << execution_log_id;
                    state.detail = status("The provider filtered this reply.");
                }
            }
        } catch (const std::exception &exception) {
            state.outcome = (state.cancellation_requested || registry_.cancelled(state.id)) ? Outcome::Cancelled : Outcome::Failed;
            if (state.outcome == Outcome::Failed) {
                // Inference errors contain validation or transport diagnostics, never server response text.
                error = state.reply_policy.retention == ContentRetention::PersistentAllowed
                    ? QString::fromUtf8(exception.what()) : status("Inference with restricted content failed.");
                LFLOG_ERROR << "Chat execution " << execution_log_id << " failed: " << error.toStdString();
                state.detail = error;
            }
        }
        if (state.outcome == Outcome::Cancelled) {
            LFLOG_INFO << "Chat execution " << execution_log_id << " cancelled";
            state.detail = status("Reply stopped.");
        } else if (state.outcome == Outcome::Completed) {
            LFLOG_DEBUG << "Chat execution " << execution_log_id << " completed with "
                        << reply.content.size() << " readable content parts";
        }
        releaseExecutionContent(state, reply);
        const BackendEvent changed{BackendEvent::MessageChanged{conversation_id, reply.id}};
        emit events_.eventReceived(changed);
        retire(state.id);
        conversation.summary.updated_at = QDateTime::currentMSecsSinceEpoch();
        if (chat.persistent()) {
            try {
                co_await save_reply(chat);
            } catch (const std::exception &exception) {
                chat.unsaved_reply = true;
                LFLOG_ERROR << "Could not save terminal chat reply: " << exception.what();
            }
        }
        std::optional<Chat::Maintenance> work;
        if (answered && maintenance.revision == chat.revision && !stopping_) {
            auto last = context::turns(conversation, conversation.executions.size(), conversation.executions.size() - 1);
            if (!last.empty()) {
                AnswerContext answer{std::move(maintenance), state.id, std::move(last.front()), submitted};
                answer.covered_turns = covered;
                work.emplace(Chat::Maintenance{std::move(answer), state.chat_defaults,
                    state.context_limit, conversation.summary.options.storage});
            }
        }
        const BackendEvent finished{BackendEvent::ExecutionFinished{state.id, *state.outcome, std::move(error)}};
        if (chat.persistent() && !chat.unsaved_reply && !keepsSessionContent(conversation)) {
            conversation.messages.clear();
            conversation.executions.clear();
            conversation.alternatives.clear();
        }
        assistant_reference.reset();
        emit events_.eventReceived(finished);
        emit events_.eventReceived({BackendEvent::ConversationChanged{conversation_id}});
        if (work && work->answer.next.revision == chat.revision && !stopping_)
            queue_maintenance(chat, std::move(*work));
    }

    IInferenceService &inference_;
    execution::Registry &registry_;
    IEventSource &events_;
    std::function<InferenceTimeouts()> profile_timeouts_;
    inference::SessionLog session_log_;
    History history_;
    std::function<RootTemplate()> profile_prompt_;
    IModelService *models_;
    tools::Gateway *tools_;
    std::function<bool()> web_enabled_;
    mcp::Service *mcp_;
    std::unique_ptr<assistant::Service> owned_assistants_;
    assistant::Service *assistants_;
    context::InferenceCompactor compactor_;
    context::Manager context_manager_;
    std::list<Chat> chats_;
    QObject context_receiver_;
    std::vector<Note> private_notes_;
    bool stopping_ = false;
};

} // namespace

std::unique_ptr<Service> make_service(IInferenceService &inference, execution::Registry &registry,
                                      IEventSource &events, std::function<InferenceTimeouts()> profile_timeouts,
                                      inference::SessionLog session_log, QString database_path,
                                      std::function<RootTemplate()> profile_prompt, IModelService *models, tools::Gateway *tools,
                                      std::function<bool()> web_enabled, mcp::Service *mcp, assistant::Service *assistants)
{
    return std::make_unique<Session>(inference, registry, events, std::move(profile_timeouts),
                                     std::move(session_log), std::move(database_path),
                                     std::move(profile_prompt), models, tools, std::move(web_enabled), mcp, assistants);
}

} // namespace gloriosus::chat
