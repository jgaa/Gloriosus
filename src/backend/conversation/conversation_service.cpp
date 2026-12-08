#include "conversation_service.h"

#include "../execution/execution_registry.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/iinferenceservice.h>
#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonDocument>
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
constexpr qsizetype max_prompt = 16 * 1024;
constexpr qsizetype max_transcript = 1024 * 1024;

QString status(const char *source)
{
    return QCoreApplication::translate("ConversationService", source);
}

template<class Tag>
std::string log_id(Id<Tag> id)
{
    return id.value.toString(QUuid::WithoutBraces).toStdString();
}

struct Chat {
    Conversation conversation;
    std::optional<QCoro::Task<void>> task;

    bool busy() const { return task && !task->isReady(); }
};

void validate(const ConversationOptions &options)
{
    if (options.storage != StoragePolicy::MemoryOnly || options.allowExternalTransfer)
        throw std::invalid_argument{"Session chat supports memory-only storage and private providers."};
    if (options.title.size() > 120)
        throw std::invalid_argument{"The chat name exceeds 120 characters."};
    if ((options.timeouts.http && (*options.timeouts.http <= 0s || *options.timeouts.http > max_inference_timeout)) ||
        (options.timeouts.answer && (*options.timeouts.answer < 0s || *options.timeouts.answer > max_inference_timeout)))
        throw std::invalid_argument{"Invalid chat timeout."};
    if (options.root_prompt.size() > max_prompt)
        throw std::invalid_argument{"The root prompt exceeds 16384 characters."};
    if (options.context_tokens && (*options.context_tokens == 0 || *options.context_tokens > 1'000'000))
        throw std::invalid_argument{"Enter a context budget between 1 and 1000000 tokens."};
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
    for (const auto &message : conversation.messages) {
        for (const auto &part : message.content) {
            if (const auto *text = std::get_if<TextContent>(&part))
                size += text->text.size();
            if (const auto *reasoning = std::get_if<ReasoningContent>(&part))
                size += reasoning->text.size();
        }
    }
    return size;
}

std::vector<Message> text_history(const Conversation &conversation)
{
    std::vector<Message> messages;
    for (std::size_t turn = 0; turn < conversation.executions.size(); ++turn) {
        if (conversation.executions[turn].outcome != Outcome::Completed)
            continue;
        auto reply = conversation.messages[turn * 2 + 1];
        std::erase_if(reply.content, [](const Content &part) {
            return !std::holds_alternative<TextContent>(part);
        });
        if (!reply.content.empty()) {
            messages.push_back(conversation.messages[turn * 2]);
            messages.push_back(std::move(reply));
        }
    }
    return messages;
}

class ReplySink final : public IInferenceEventSink {
public:
    ReplySink(ConversationId conversation, ExecutionId execution, InferenceId invocation,
              const ModelId &model, Message &reply, IEventSource &events)
        : conversation_{conversation}, execution_{execution}, invocation_{invocation},
          model_{model}, reply_{reply}, events_{events} {}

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
        emit events_.eventReceived({BackendEvent::Output{
            execution_, conversation_, reply_.id, std::move(event), invocation_, model_}});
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
            std::function<InferenceTimeouts()> profile_timeouts, inference::SessionLog session_log)
        : inference_{inference}, registry_{registry}, events_{events},
          profile_timeouts_{std::move(profile_timeouts)}, session_log_{std::move(session_log)} {}

    QCoro::Task<std::vector<ConversationSummary>> list() override
    {
        std::vector<ConversationSummary> result;
        for (const auto &chat : chats_)
            result.push_back(chat.conversation.summary);
        co_return result;
    }

    QCoro::Task<Conversation> get(ConversationId id) override
    {
        co_return Conversation{find(id)->conversation};
    }

    QCoro::Task<ConversationId> create(ConversationOptions options) override
    {
        accept();
        validate(options);
        if (chats_.size() == max_chats)
            throw std::invalid_argument{"Close an existing chat before starting another."};
        const ConversationId id{QUuid::createUuid()};
        if (options.title.trimmed().isEmpty())
            options.title = status("Chat %1").arg(next_chat_++);
        chats_.emplace_back(Conversation{{id, std::move(options)}, {}, {}}, std::nullopt);
        LFLOG_TRACE << "Created session chat " << log_id(id);
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        co_return id;
    }

    QCoro::Task<void> update(ConversationId id, ConversationOptions options) override
    {
        accept();
        validate(options);
        auto &chat = *find(id);
        if (chat.busy())
            throw std::invalid_argument{"Wait for the current reply before changing chat settings."};
        chat.conversation.summary.options = std::move(options);
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        co_return;
    }

    QCoro::Task<ExecutionId> submit(ConversationId id, SubmitMessage message) override
    {
        accept();
        auto &chat = *find(id);
        auto &conversation = chat.conversation;
        if (chat.busy())
            throw std::invalid_argument{"This chat is already generating a reply."};
        if (conversation.executions.size() >= max_turns || transcript_size(conversation) >= max_transcript)
            throw std::invalid_argument{"This chat has reached its session limit. Start a new chat to continue."};

        const auto *text = message.content.size() == 1
            ? std::get_if<TextContent>(&message.content.front()) : nullptr;
        if (!text || text->text.size() > max_prompt || text->text.trimmed().isEmpty())
            throw std::invalid_argument{"Enter a text message of up to 16384 characters."};

        const auto &options = conversation.summary.options;
        const auto model = message.model ? message.model : options.model;
        if (!model)
            throw std::invalid_argument{"Select a chat model first."};
        const MessageId prompt{QUuid::createUuid()};
        const MessageId reply{QUuid::createUuid()};
        auto history = text_history(conversation);
        if (!options.root_prompt.trimmed().isEmpty())
            history.insert(history.begin(), Message{{QUuid::createUuid()}, Message::Role::System,
                                                    {TextContent{options.root_prompt}}});
        history.push_back({prompt, Message::Role::User, std::move(message.content)});
        message.options.streaming = true;
        InferenceRequest request{*model, Operation::Generate, std::move(history), {Modality::Text},
            {}, std::move(message.options), {}};

        const auto profile = profile_timeouts_ ? profile_timeouts_() : InferenceTimeouts{};
        const auto answer = options.timeouts.answer.value_or(profile.answer.value_or(0s));
        execution::Budget budget;
        budget.duration = answer > 0s ? std::optional<std::chrono::milliseconds>{answer} : std::nullopt;
        budget.inactivity = options.timeouts.http.value_or(profile.http.value_or(default_http_timeout));
        const auto execution = registry_.registerExecution({
            .storage = options.storage,
            .models = {*model},
            .budget = budget,
            .conversation_defaults = options.defaults,
            .chat_context_tokens = options.context_tokens,
            .purpose = execution::Purpose::Chat,
            .conversation = id
        });
        conversation.summary.options.model = *model;
        conversation.messages.push_back(request.messages.back());
        conversation.messages.push_back({reply, Message::Role::Assistant, {}});
        conversation.executions.push_back({execution, reply, {}, false, {}});

        LFLOG_TRACE << "Starting chat execution " << log_id(execution) << " in conversation " << log_id(id)
                    << ", provider=" << log_id(model->provider) << ", model=" << model->model.toStdString()
                    << ", context messages=" << request.messages.size();
        chat.task = run(chat, std::move(request));
        emit events_.eventReceived({BackendEvent::ExecutionStarted{execution, id}});
        emit events_.eventReceived({BackendEvent::ConversationChanged{id}});
        co_return execution;
    }

    QCoro::Task<void> cancel(ExecutionId id) override
    {
        for (auto &chat : chats_) {
            if (!chat.busy())
                continue;
            auto &state = chat.conversation.executions.back();
            if (state.id == id && !state.outcome && !state.cancellation_requested) {
                state.cancellation_requested = true;
                LFLOG_DEBUG << "Cancellation requested for chat execution " << log_id(id);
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
        if (it->busy())
            throw std::invalid_argument{"Stop and wait for the current reply before closing this chat."};
        chats_.erase(it);
        LFLOG_TRACE << "Closed session chat " << log_id(id);
        emit events_.eventReceived({BackendEvent::ConversationRemoved{id}});
        co_return;
    }

    QCoro::Task<void> shutdown() override
    {
        stopping_ = true;
        LFLOG_DEBUG << "Shutting down chat service with " << chats_.size() << " open conversations";
        for (auto &chat : chats_) {
            if (chat.busy())
                co_await cancel(chat.conversation.executions.back().id);
        }
        for (auto &chat : chats_) {
            if (chat.task)
                co_await *chat.task;
        }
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

    QCoro::Task<void> run(Chat &chat, InferenceRequest request)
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
        const InferenceId invocation{QUuid::createUuid()};
        ReplySink sink{conversation_id, state.id, invocation, model, reply, events_};

        QString error;
        try {
            if (state.cancellation_requested) {
                state.outcome = Outcome::Cancelled;
            } else {
                LFLOG_TRACE << "Chat execution " << log_id(state.id) << " starting inference " << log_id(invocation);
                const auto started_at = QDateTime::currentDateTimeUtc();
                const auto start = std::chrono::steady_clock::now();
                auto result = co_await inference_.infer(invocation, std::move(request), sink,
                    ExecutionContext{state.id, {}, {}});
                std::erase_if(result.content, [](const Content &part) { return !readable(part); });
                reply.content = std::move(result.content);
                state.outcome = Outcome::Completed;
                log_completion(session_log_, invocation, state, conversation.summary.options.title, started_at,
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start),
                    result.statistics);
                if (result.finish_reason == InferenceResult::FinishReason::OutputLimit) {
                    LFLOG_INFO << "Chat execution " << log_id(state.id) << " reached its output limit";
                    state.detail = status("Output limit reached.");
                } else if (result.finish_reason == InferenceResult::FinishReason::ContentFiltered) {
                    LFLOG_WARN << "The provider filtered chat execution " << log_id(state.id);
                    state.detail = status("The provider filtered this reply.");
                }
            }
        } catch (const std::exception &exception) {
            state.outcome = state.cancellation_requested ? Outcome::Cancelled : Outcome::Failed;
            if (state.outcome == Outcome::Failed) {
                // Inference errors contain validation or transport diagnostics, never server response text.
                LFLOG_ERROR << "Chat execution " << log_id(state.id) << ", inference " << log_id(invocation)
                            << " failed: " << exception.what();
                error = QString::fromUtf8(exception.what());
                state.detail = error;
            }
        }
        if (state.outcome == Outcome::Cancelled) {
            LFLOG_INFO << "Chat execution " << log_id(state.id) << " cancelled";
            state.detail = status("Reply stopped.");
        } else if (state.outcome == Outcome::Completed) {
            LFLOG_DEBUG << "Chat execution " << log_id(state.id) << " completed with "
                        << reply.content.size() << " readable content parts";
        }
        registry_.retire(state.id);
        emit events_.eventReceived({BackendEvent::MessageChanged{conversation_id, reply.id}});
        emit events_.eventReceived({BackendEvent::ExecutionFinished{state.id, *state.outcome, std::move(error)}});
    }

    IInferenceService &inference_;
    execution::Registry &registry_;
    IEventSource &events_;
    std::function<InferenceTimeouts()> profile_timeouts_;
    inference::SessionLog session_log_;
    std::list<Chat> chats_;
    unsigned next_chat_ = 1;
    bool stopping_ = false;
};

} // namespace

std::unique_ptr<Service> make_service(IInferenceService &inference, execution::Registry &registry,
                                      IEventSource &events, std::function<InferenceTimeouts()> profile_timeouts,
                                      inference::SessionLog session_log)
{
    return std::make_unique<Session>(inference, registry, events, std::move(profile_timeouts), std::move(session_log));
}

} // namespace gloriosus::chat
