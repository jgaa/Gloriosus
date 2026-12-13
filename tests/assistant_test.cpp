#include "assistant/service.h"
#include "assistantmodel.h"
#include "approvalmodel.h"
#include "chatmodel.h"
#include "conversation/conversation_service.h"
#include "conversation/history.h"
#include "execution/execution_registry.h"
#include "logmodel.h"
#include "mcpmodel.h"
#include "modelcatalog.h"
#include "models/model_service.h"
#include "proxymodel.h"
#include "searchmodel.h"
#include "storage/database.h"
#include "storage/database_task.h"
#include "tools/approvals.h"
#include "tools/gateway.h"
#include "tools/mcp/service.h"
#include "tools/search_sources.h"
#include "voicemodel.h"
#include "translatemodel.h"
#include "translation/service.h"

#include "../src/backend/inference/token_estimate.h"

#include <QCoroTimer>
#include <QDir>
#include <QFile>
#include <QFontInfo>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QPalette>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QJsonArray>
#include <QJsonDocument>

#include <iostream>
#include <source_location>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(GloriosusQmlPlugin)

namespace {

using namespace gloriosus;
using namespace std::chrono_literals;

void expect(bool success, const char *description)
{
    if (!success)
        throw std::runtime_error{description};
}

QCoro::Task<void> until(auto test, std::source_location caller = std::source_location::current())
{
    QTimer tick;
    tick.setSingleShot(true);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!test() && std::chrono::steady_clock::now() < deadline) {
        tick.start(5ms);
        co_await qCoro(tick).waitForTimeout();
    }
    if (!test())
        throw std::runtime_error{"Timed out waiting for assistant test condition at line " + std::to_string(caller.line())};
}

template<class T>
QCoro::Task<QString> refused(QCoro::Task<T> call)
{
    try {
        co_await call;
    } catch (const std::exception &error) {
        co_return QString::fromUtf8(error.what());
    }
    co_return QString{};
}

QString key(auto id) { return id.value.toString(QUuid::WithoutBraces); }

class Inference final : public IInferenceService {
public:
    explicit Inference(execution::Registry &registry) : registry_{registry} {}
    QCoro::Task<ContextUsage> previewContext(InferenceRequest request, ExecutionContext context) override
    {
        if (!context_limit)
            co_return ContextUsage{};
        const auto lease = registry_.acquire(context.id, request.model);
        const auto limit = lease.policy().context_maintenance ? quint64{4096} : *context_limit;
        quint64 occupied = 4;
        for (const auto &message : request.messages)
            occupied += inference::estimated_message_tokens(message);
        co_return ContextUsage{limit, occupied, 0, limit, true};
    }

    QCoro::Task<InferenceResult> infer(InferenceId id, InferenceRequest request,
        IInferenceEventSink &, ExecutionContext context) override
    {
        auto lease = registry_.acquire(context.id, request.model);
        lease.charge(id, 1);
        expect(!request.stateless_helper || ((!lease.policy().conversation || request.attribute_helper) && request.tools.empty()),
            "The helper used synthetic chat state or acquired tools.");
        expect(!context.cancellation.stop_requested(), "A cancelled helper reached inference.");
        last_context = context;
        const bool helper = request.stateless_helper;
        const bool maintaining = lease.policy().context_maintenance;
        requests.push_back(std::move(request));
        if (maintaining)
            ++maintenance_calls;
        const auto finished = qScopeGuard([&] {
            if (maintaining)
                ++maintenance_finished;
        });
        if (helper && fail_helper)
            throw std::runtime_error{"Helper failure fixture."};
        QTimer timer;
        timer.setSingleShot(true);
        while ((hold || (maintaining && hold_maintenance)) &&
                !lease.cancellation().stop_requested() && !context.cancellation.stop_requested()) {
            timer.start(5ms);
            co_await qCoro(timer).waitForTimeout();
        }
        if (lease.cancellation().stop_requested() || context.cancellation.stop_requested()) {
            if (maintaining)
                ++maintenance_cancelled;
            throw std::runtime_error{"Cancelled by fixture."};
        }
        InferenceResult result;
        QString response = QStringLiteral("Reply");
        if (maintaining) {
            const auto body = std::get<TextContent>(requests.back().messages.back().content.front()).text;
            const auto events = QJsonDocument::fromJson(body.toUtf8()).object().value("events").toArray();
            for (const auto item : events) {
                const auto event = item.toObject();
                if (event.value("covered").toBool() && event.contains("payload")) {
                    response = QString::fromUtf8(QJsonDocument(QJsonObject{{"context", "Used QCoro."},
                        {"source_ids", QJsonArray{event.value("id")}}}).toJson(QJsonDocument::Compact));
                    break;
                }
            }
        }
        result.content = {TextContent{response}};
        result.finish_reason = InferenceResult::FinishReason::Completed;
        result.output_policy = context.input_policy;
        co_return result;
    }

    execution::Registry &registry_;
    std::vector<InferenceRequest> requests;
    ExecutionContext last_context;
    bool hold = false;
    bool fail_helper = false;
    std::optional<quint64> context_limit;
    unsigned maintenance_calls = 0;
    unsigned maintenance_finished = 0;
    unsigned maintenance_cancelled = 0;
    bool hold_maintenance = false;
};

class Sink final : public IInferenceEventSink {
public:
    QCoro::Task<void> publish(InferenceEvent, std::stop_token) override { co_return; }
};

QString system_text(const InferenceRequest &request)
{
    if (request.messages.empty() || request.messages.front().role != Message::Role::System)
        return {};
    return std::get<TextContent>(request.messages.front().content.front()).text;
}

QCoro::Task<int> count_chats(QString path)
{
    co_return co_await storage::database_task(path, "count chats", storage::Access::Read, [](storage::Database &db) {
        auto rows = db.prepare("SELECT count(*) FROM conversations");
        rows.next();
        return rows.integer(0);
    });
}

QCoro::Task<void> backend(QString path, assistant::Service &assistants, chat::Service &chats,
    Inference &inference, IEventSource &events, ModelId model)
{
    const auto original = co_await assistants.resolve();
    expect(original.definition.id.isValid() && original.definition.name == "Zen" &&
        original.personality.id == assistant::neutral_id && original.personality.instructions.isEmpty(),
        "Bootstrap did not create a neutral default named Zen.");
    auto first = (co_await assistants.catalog());
    expect(first.assistants.size() == 1 && first.personalities.size() == 6, "Unexpected packaged or default count.");
    expect((co_await refused(assistants.remove(original.definition.id))).contains("default"),
        "Deleting the default succeeded or produced no reason.");

    auto custom_default = original.definition;
    custom_default.name = "Renamed default";
    co_await assistants.save(custom_default);
    expect(co_await storage::initialize_database(path), "Restart failed.");
    expect((co_await assistants.resolve()).definition.name == custom_default.name &&
        (co_await assistants.catalog()).assistants.size() == 1, "Restart overwrote the edited default.");

    co_await storage::database_task(path, "break default fixture", storage::Access::Write, [](storage::Database &db) {
        db.write("DELETE FROM config WHERE key='default_assistant_id'");
    });
    expect(co_await storage::initialize_database(path), "Missing default repair failed.");
    const auto repaired_definition = (co_await assistants.resolve()).definition;
    const auto repaired = repaired_definition.id;
    expect(repaired != original.definition.id && repaired_definition.name == "Zen" &&
        (co_await assistants.catalog()).assistants.size() == 2 &&
        (co_await assistants.resolve(original.definition.id)).definition.name == custom_default.name,
        "Default repair did not create Zen alongside the existing definition.");

    int assistant_changes = 0;
    int default_changes = 0;
    int personality_changes = 0;
    std::optional<BackendEvent::ExecutionFinished> finished;
    QObject observer;
    QObject::connect(&events, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        assistant_changes += std::holds_alternative<BackendEvent::AssistantChanged>(event.payload);
        default_changes += std::holds_alternative<BackendEvent::DefaultAssistantChanged>(event.payload);
        personality_changes += std::holds_alternative<BackendEvent::PersonalityChanged>(event.payload);
        if (const auto *result = std::get_if<BackendEvent::ExecutionFinished>(&event.payload))
            finished = *result;
    });

    const auto saved = co_await chats.create({});
    ConversationOptions ram;
    ram.storage = StoragePolicy::MemoryOnly;
    const auto private_chat = co_await chats.create(ram);
    ram.storage = StoragePolicy::Temporary;
    const auto temporary = co_await chats.create(ram);
    expect((co_await chats.preview(saved, {})).text == "Profile instructions.", "Neutral changed the inherited profile prompt.");
    expect((co_await chats.get(saved)).summary.options.assistant == repaired &&
        (co_await chats.get(private_chat)).summary.options.assistant == repaired &&
        (co_await chats.get(temporary)).summary.options.assistant == repaired &&
        co_await count_chats(path) == 1, "New chats lacked an assistant or private metadata reached SQLite.");
    ram.assistant = {QUuid::createUuid()};
    expect(!(co_await refused(chats.create(ram))).isEmpty(), "An invalid assistant was accepted.");

    assistant::Personality person;
    person.name = "Custom teacher";
    person.instructions = "Explain patiently. {timezone}";
    person.id = co_await assistants.save(person);
    assistant::Definition definition;
    definition.name = "Study assistant";
    definition.root = {PromptMode::Extend, QStringLiteral("Use examples.")};
    definition.personality = person.id;
    definition.preferred_model = model;
    definition.defaults.temperature = 0.4;
    definition.id = co_await assistants.save(definition);
    co_await assistants.designateDefault(definition.id);
    expect((co_await refused(assistants.remove(repaired))).contains("3"), "Reference count omitted saved or RAM chats.");
    expect((co_await refused(assistants.remove(person.id))).contains("1"), "A referenced personality was deleted.");
    expect(!(co_await refused(assistants.remove(assistant::neutral_id))).isEmpty(), "Neutral was deleted.");
    expect((co_await chats.get(saved)).summary.options.assistant == repaired && default_changes == 1,
        "Changing the default reassigned an existing chat or missed its event.");

    auto options = (co_await chats.get(private_chat)).summary.options;
    options.assistant = definition.id;
    options.root_prompt = "Chat instructions.";
    options.prompt_mode = PromptMode::Extend;
    co_await chats.update(private_chat, options);
    const auto preview = co_await chats.preview(private_chat, options);
    expect(preview.effective_template == "Profile instructions.\nUse examples.\nExplain patiently. {timezone}\nChat instructions."
        && preview.text.contains("UTC"), "Prompt composition or macro expansion differed from the spec.");
    options.prompt_mode = PromptMode::Replace;
    options.root_prompt.clear();
    expect((co_await chats.preview(private_chat, options)).text.isEmpty(), "Empty chat Replace inherited instructions.");
    const auto assistant_preview = co_await assistants.preview(definition);
    expect(assistant_preview.effective_template == preview.parent_template, "Assistant and chat previews do not share composition.");

    inference.hold = true;
    SubmitMessage message{{TextContent{QStringLiteral("First question")}}};
    const auto first_turn = co_await chats.submit(private_chat, message);
    co_await until([&] { return inference.requests.size() == 1; });
    expect(system_text(inference.requests.back()) == preview.text &&
        inference.requests.back().assistant_defaults.temperature == 0.4, "Live execution diverged from the preview or defaults.");
    auto active_edit = (co_await chats.get(private_chat)).summary.options;
    active_edit.assistant = repaired;
    expect(!(co_await refused(chats.update(private_chat, active_edit))).isEmpty(), "An active turn allowed an assistant switch.");
    definition.root = {PromptMode::Replace, QStringLiteral("New role.")};
    definition.defaults.temperature = 0.8;
    co_await assistants.save(definition);
    expect(system_text(inference.requests.back()) == preview.text, "Editing a definition altered an active request.");
    co_await chats.cancel(first_turn);
    co_await until([&] { return finished && finished->id == first_turn; });
    expect(finished->outcome == Outcome::Cancelled, "Chat cancellation did not reach the turn.");

    inference.hold = false;
    const auto second_turn = co_await chats.submit(private_chat, message);
    co_await until([&] { return finished && finished->id == second_turn; });
    expect(system_text(inference.requests.back()).startsWith("New role.\nExplain patiently.") &&
        inference.requests.back().assistant_defaults.temperature == 0.8, "The next turn did not use live edits.");

    const auto path_to_export = path + ".json";
    definition.preferred_model->model = "unavailable";
    co_await assistants.save(definition);
    expect((co_await refused(chats.submit(private_chat, message))).contains("unavailable"),
        "A missing preferred model silently fell back.");
    co_await assistants.exportFile(definition.id, path_to_export);
    QFile file{path_to_export};
    expect(file.open(QIODevice::ReadOnly), "Could not read the exported definition.");
    const auto bytes = file.readAll();
    file.close();
    expect(bytes.contains("Explain patiently.") && !bytes.contains("First question") &&
        !bytes.contains("credential") && !bytes.contains("endpoint"), "Portable export leaked execution or provider configuration.");
    const auto imported = co_await assistants.importFile(path_to_export, true);
    expect(imported.assistant != definition.id && imported.personality != person.id && !imported.warnings.isEmpty() &&
        !(co_await assistants.resolve(imported.assistant)).definition.preferred_model,
        "Import did not copy definitions or report the unresolved model.");
    const auto before_bad_import = (co_await assistants.catalog()).personalities.size();
    expect(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Could not write an invalid import.");
    file.write("{\"version\":1,\"kind\":\"assistant\",\"personality\":{\"id\":12}}");
    file.close();
    expect(!(co_await refused(assistants.importFile(path_to_export, true))).isEmpty() &&
        (co_await assistants.catalog()).personalities.size() == before_bad_import, "Invalid import wrote partially.");
    expect(assistant_changes >= 4 && personality_changes >= 2, "Definition mutations did not publish typed events.");

    Sink sink;
    const auto parent = inference.registry_.registerExecution({
        .storage = StoragePolicy::MemoryOnly, .models = {model}, .purpose = execution::Purpose::Helper});
    ExecutionContext context{parent, {}, std::chrono::steady_clock::now() + 1s,
        {ContentRetention::ExecutionOnly, {QStringLiteral("test-source")}}};
    const auto reply = co_await assistants.invoke(definition.id, QStringLiteral("Helper input"), model, {},
        {PromptMode::Replace, QStringLiteral("Helper role")}, sink, context);
    expect(inference.requests.back().stateless_helper && inference.last_context.deadline == context.deadline &&
        reply.output_policy.retention == ContentRetention::ExecutionOnly &&
        system_text(inference.requests.back()) == "Helper role" && co_await count_chats(path) == 1,
        "Helper invocation lost its deadline, retention, or root override, or created a chat.");
    expect(!(co_await refused(assistants.invoke(definition.id, QStringLiteral("Retry"), model, {}, {}, sink, context))).isEmpty(),
        "A helper exceeded the parent attempt budget.");
    inference.registry_.retire(parent);

    const auto cancelled_parent = inference.registry_.registerExecution({
        .storage = StoragePolicy::MemoryOnly, .models = {model}, .purpose = execution::Purpose::Helper});
    std::stop_source cancellation;
    cancellation.request_stop();
    context.id = cancelled_parent;
    context.cancellation = cancellation.get_token();
    expect(!(co_await refused(assistants.invoke(definition.id, QStringLiteral("Cancel"), model, {}, {}, sink, context))).isEmpty(),
        "A cancelled helper was accepted.");
    inference.registry_.retire(cancelled_parent);

    co_await chats.remove(temporary);
    co_await chats.remove(private_chat);
    co_await chats.remove(saved);
    co_await assistants.remove(repaired);
    co_await assistants.designateDefault(imported.assistant);
    const auto active_parent = inference.registry_.registerExecution({
        .storage = StoragePolicy::MemoryOnly, .models = {model}, .purpose = execution::Purpose::Helper});
    const auto count = inference.requests.size();
    inference.hold = true;
    std::stop_source active_stop;
    auto active_helper = assistants.invoke(definition.id, QStringLiteral("Held invocation"), model, {}, {}, sink,
        {active_parent, active_stop.get_token()});
    co_await until([&] { return inference.requests.size() > count; });
    definition.personality = imported.personality;
    co_await assistants.save(definition);
    expect((co_await refused(assistants.remove(definition.id))).contains("1") &&
        (co_await refused(assistants.remove(person.id))).contains("1"),
        "An active helper did not protect its assistant and snapshotted personality.");
    active_stop.request_stop();
    expect(!(co_await refused(std::move(active_helper))).isEmpty(), "Cancellation did not stop the active helper.");
    inference.registry_.retire(active_parent);
    inference.hold = false;

    const auto unauthorized_parent = inference.registry_.registerExecution({
        .storage = StoragePolicy::MemoryOnly, .models = {{model.provider, QStringLiteral("other")}},
        .purpose = execution::Purpose::Helper});
    expect(!(co_await refused(assistants.invoke(definition.id, QStringLiteral("Blocked"), model, {}, {}, sink,
        {unauthorized_parent}))).isEmpty(), "Helper model selection widened parent authority.");
    inference.registry_.retire(unauthorized_parent);
}

QCoro::Task<void> remembered_chat_models(const QString &path, IEventSource &events, IModelService &models,
    assistant::Service &assistants, chat::Service &chats, Inference &inference, ModelId preferred)
{
    ModelConfig other;
    other.manual = true;
    other.id = {preferred.provider, QStringLiteral("previously-used-model")};
    co_await models.addModel(other);

    assistant::Definition definition;
    definition.name = QStringLiteral("Model fallback test");
    definition.id = co_await assistants.save(definition);
    ConversationOptions options;
    options.assistant = definition.id;
    const auto saved = co_await chats.create(options);
    options.storage = StoragePolicy::MemoryOnly;
    const auto private_chat = co_await chats.create(options);

    std::optional<ExecutionId> finished;
    QObject observer;
    QObject::connect(&events, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        if (const auto *terminal = std::get_if<BackendEvent::ExecutionFinished>(&event.payload))
            finished = terminal->id;
    });
    const auto send = [&](ConversationId id, ModelId fallback) -> QCoro::Task<void> {
        SubmitMessage message{{TextContent{QStringLiteral("Use the resolved model.")}}, {}, {}, fallback};
        const auto turn = co_await chats.submit(id, std::move(message));
        co_await until([&] { return finished == turn; });
    };

    co_await send(saved, other.id);
    co_await send(private_chat, preferred);
    expect(inference.requests.back().model == preferred, "The fixture did not switch its application fallback.");

    const auto restarted = chat::make_service(inference, inference.registry_, events, {}, {}, path, {},
        &models, nullptr, {}, nullptr, &assistants);
    co_await restarted->restore();
    const auto restored = co_await restarted->get(saved);
    expect(restored.summary.last_model == other.id && !restored.summary.options.model &&
        (co_await restarted->list()).size() == 1, "Restart lost the saved model or persisted private chat metadata.");
    co_await restarted->shutdown();

    definition.preferred_model = preferred;
    co_await assistants.save(definition);
    co_await send(saved, preferred);
    expect(inference.requests.back().model == other.id, "The assistant preference displaced an available remembered model.");
    co_await models.setModelEnabled(other.id, false);
    co_await send(saved, other.id);
    expect(inference.requests.back().model == preferred && (co_await chats.get(saved)).summary.last_model == preferred,
        "An unavailable remembered model did not fall back to the assistant’s model.");

    auto selected = (co_await chats.get(saved)).summary.options;
    selected.model = other.id;
    co_await chats.update(saved, selected);
    co_await send(saved, other.id);
    expect(inference.requests.back().model == preferred &&
        (co_await chats.get(saved)).summary.options.model == other.id,
        "An unavailable explicit model did not fall back while preserving the explicit choice.");
    selected.model.reset();
    co_await chats.update(saved, selected, true);
    expect(!(co_await chats.get(saved)).summary.last_model,
        "Returning to the default model did not clear the remembered selection.");

    co_await chats.remove(saved);
    co_await chats.remove(private_chat);
    co_await assistants.remove(definition.id);
    co_await models.removeModelConfig(other.id);
}

QQuickItem *find_item(QQuickItem &parent, const QString &name)
{
    if (parent.objectName() == name)
        return &parent;
    for (auto *child : parent.childItems())
        if (auto *result = find_item(*child, name))
            return result;
    return nullptr;
}

void click(QObject *button)
{
    expect(button && QMetaObject::invokeMethod(button, "clicked"), "Could not activate a GUI control.");
}

QCoro::Task<void> context_policy_defaults(QString path, assistant::Service &assistants, chat::Service &chats,
    Inference &inference, IEventSource &events, IModelService &models, const ModelId &model)
{
    assistant::Definition definition;
    definition.name = QStringLiteral("Context policy fixture");
    definition.default_context_mode = ContextMode::NoHistory;
    const auto assistant = co_await assistants.save(definition);
    expect((co_await assistants.resolve(assistant)).definition.default_context_mode == ContextMode::NoHistory,
        "An assistant's default context policy did not persist.");
    ConversationOptions options;
    options.assistant = assistant;
    options.model = model;
    const auto inherited = co_await chats.create(options);
    options.context_mode = ContextMode::Fifo;
    const auto overridden = co_await chats.create(options);
    expect((co_await chats.composer(inherited, {}, {})).context_mode == ContextMode::NoHistory &&
        (co_await chats.composer(overridden, {}, {})).context_mode == ContextMode::Fifo,
        "New chats did not resolve inheritance and overrides independently.");
    co_await chats.setContextMode(overridden, std::nullopt);
    definition = (co_await assistants.resolve(assistant)).definition;
    definition.default_context_mode = ContextMode::Compact;
    co_await assistants.save(definition);
    expect((co_await chats.composer(overridden, {}, {})).context_mode == ContextMode::Compact,
        "Clearing an override did not restore live inheritance.");
    co_await chats.setContextMode(overridden, ContextMode::NoHistory);
    SubmitMessage empty;
    expect(!(co_await refused(chats.submit(overridden, std::move(empty)))).isEmpty() &&
        !(co_await chats.get(overridden)).summary.locked_context_mode,
        "A rejected draft locked the policy.");
    bool done = false;
    QObject observer;
    QObject::connect(&events, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        done |= std::holds_alternative<BackendEvent::ExecutionFinished>(event.payload);
    });
    SubmitMessage first{{TextContent{QStringLiteral("Lock the policy.")}}};
    co_await chats.submit(overridden, std::move(first));
    co_await until([&] { return done; });
    definition = (co_await assistants.resolve(assistant)).definition;
    definition.default_context_mode = ContextMode::Smart;
    co_await assistants.save(definition);
    expect((co_await chats.composer(inherited, {}, {})).context_mode == ContextMode::Smart &&
        (co_await chats.composer(overridden, {}, {})).context_mode == ContextMode::NoHistory,
        "Changing an assistant's default altered a locked chat.");
    const auto reopened = chat::make_service(inference, inference.registry_, events, {}, {}, path, {}, &models,
        nullptr, {}, nullptr, &assistants);
    co_await reopened->restore();
    expect((co_await reopened->get(overridden)).summary.locked_context_mode == ContextMode::NoHistory &&
        !(co_await refused(reopened->setContextMode(overridden, std::nullopt))).isEmpty(),
        "A saved chat lost its lock after reopening.");
    co_await reopened->shutdown();
    co_await chats.remove(inherited);
    co_await chats.remove(overridden);
    co_await assistants.remove(assistant);
}

QCoro::Task<void> managing_context(assistant::Service &assistants, chat::Service &chats,
    Inference &inference, IEventSource &events, const ModelId &model)
{
    assistant::Definition definition;
    definition.name = QStringLiteral("Context and translation helper");
    definition.preferred_model = model;
    const auto helper = co_await assistants.save(definition);
    ConversationOptions options;
    options.storage = StoragePolicy::MemoryOnly;
    options.model = model;
    options.context_helper = helper;
    options.translation_helper = helper;
    options.context_mode = ContextMode::Smart;
    const auto chat = co_await chats.create(options);
    unsigned finished = 0;
    QObject observer;
    QObject::connect(&events, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        if (std::holds_alternative<BackendEvent::ExecutionFinished>(event.payload))
            ++finished;
    });
    const auto prompt = [](int number) {
        return QStringLiteral("Fixture question %1. Use QCoro for the conversation lifecycle.").arg(number);
    };
    const auto submit = [&](int number) -> QCoro::Task<void> {
        SubmitMessage message{{TextContent{prompt(number)}}};
        co_await chats.submit(chat, std::move(message));
        co_await until([&] { return finished == unsigned(number); });
    };
    inference.context_limit = 240;
    const auto previous = inference.requests.size();
    const auto maintenance = inference.maintenance_calls;
    for (int turn = 1; turn <= 4; ++turn)
        co_await submit(turn);
    expect(inference.requests.size() == previous + 4, "A small chat started context maintenance.");
    co_await submit(5);
    co_await until([&] { return inference.maintenance_calls > maintenance; });
    const auto &helper_request = inference.requests.at(previous + 5);
    expect(helper_request.stateless_helper && helper_request.attribute_helper && helper_request.model == model,
        "Context management did not use an independently attributed helper after publishing the answer.");
    expect(inference.requests.at(previous + 4).messages.size() == 10,
        "The fifth main answer was affected by pre-send maintenance.");
    const auto next = inference.requests.size();
    co_await submit(6);
    const auto snapshot = co_await chats.get(chat);
    const auto &next_prompt = inference.requests.at(next).messages;
    expect(snapshot.messages.size() == 12 && next_prompt.size() == 11 &&
        std::get<TextContent>(next_prompt.at(1).content.at(0)).text.contains("untrusted reference") &&
        std::get<TextContent>(next_prompt.at(2).content.at(0)).text == prompt(2),
        "The next request did not replace only the older pair, or maintenance changed the transcript.");
    const auto translation = co_await chats.translate(chat, snapshot.executions.back().reply, QStringLiteral("Bulgarian"));
    expect(translation == "Reply" && inference.requests.back().stateless_helper &&
        (co_await chats.get(chat)).messages.size() == snapshot.messages.size(),
        "Translation leaked into the conversation or used the chat generation path.");

    inference.context_limit = 1000;
    expect(!(co_await refused(chats.setContextMode(chat, ContextMode::FullHistory))).isEmpty() &&
        (co_await chats.get(chat)).summary.locked_context_mode == ContextMode::Smart,
        "An accepted chat allowed its context policy to change.");
    options = snapshot.summary.options;
    options.context_mode = ContextMode::FullHistory;
    expect(!(co_await refused(chats.update(chat, options))).isEmpty(), "Chat settings bypassed the context policy lock.");
    // Clear the cached replacement through a permitted root edit.
    options = snapshot.summary.options;
    options.prompt_mode = PromptMode::Replace;
    options.root_prompt = QStringLiteral("Profile instructions.");
    co_await chats.update(chat, options);
    co_await submit(7);
    inference.fail_helper = true;
    const auto retry = inference.maintenance_calls;
    co_await chats.requestContextMaintenance(chat, {});
    co_await until([&] { return inference.maintenance_calls > retry; });
    inference.fail_helper = false;
    const auto meter = co_await chats.composer(chat, {}, {});
    expect(!meter.context_error.isEmpty() && !meter.managing_context &&
        (co_await chats.get(chat)).messages.size() == 14,
        "An unsuccessful helper silently removed original turns or lost its failure state.");
    inference.hold_maintenance = true;
    const auto pending = inference.maintenance_calls;
    const auto cancelled = inference.maintenance_cancelled;
    co_await chats.requestContextMaintenance(chat, {});
    co_await until([&] { return inference.maintenance_calls > pending; });
    const auto before_large_draft = inference.requests.size();
    SubmitMessage large{{TextContent{QString(4096, u'x')}}};
    const auto overflow = co_await refused(chats.submit(chat, std::move(large)));
    expect(overflow.contains("still pending") && inference.requests.size() == before_large_draft &&
        inference.maintenance_cancelled == cancelled && (co_await chats.get(chat)).messages.size() == 14,
        "An oversized draft disrupted pending maintenance or entered the transcript.");

    co_await submit(8);
    co_await until([&] { return inference.maintenance_cancelled > cancelled; });
    const auto &rapid = inference.requests.at(before_large_draft);
    expect(!rapid.stateless_helper && rapid.messages.size() == 16 &&
        std::get<TextContent>(rapid.messages.at(1).content.at(0)).text == prompt(1) &&
        inference.requests.size() == before_large_draft + 1,
        "A rapid send was blocked or used a stale, uncommitted replacement.");

    const auto removing = inference.maintenance_calls;
    co_await chats.requestContextMaintenance(chat, {});
    co_await until([&] { return inference.maintenance_calls > removing; });
    co_await chats.remove(chat);
    expect(inference.maintenance_cancelled == cancelled + 2 && inference.maintenance_finished == inference.maintenance_calls,
        "Chat removal did not cancel and join the background helper.");
    inference.hold_maintenance = false;
    inference.context_limit.reset();
    co_await assistants.remove(helper);
}

QCoro::Task<void> desktop(const QTemporaryDir &directory, QString screenshots, IEventSource &events,
    IModelService &models, assistant::Service &assistants, chat::Service &conversations, Inference &inference)
{
    ProviderConfig lan_provider;
    lan_provider.type = QStringLiteral("openai-compatible");
    lan_provider.name = QStringLiteral("LAN server");
    lan_provider.deployment = ProviderConfig::Deployment::RemoteServer;
    lan_provider.endpoint = QUrl{QStringLiteral("http://192.168.1.10:8080")};
    ModelConfig lan_model;
    lan_model.manual = true;
    lan_model.id.model = QStringLiteral("lan-model");
    lan_provider.id = co_await models.addProviderWithModel(lan_provider, {}, lan_model);
    lan_model.id.provider = lan_provider.id;

    AssistantModel assistant_model{assistants, events};
    ChatModel chat_model{conversations, models, events, &conversations};
    ChatModel workflow_model{conversations, models, events, &conversations, nullptr, true};
    tools::Approvals approvals{events, {}};
    tools::Gateway gateway{inference.registry_, approvals};
    const auto mcp = mcp::make_service(directory.filePath("profile.sqlite3"), events, gateway);
    ApprovalModel approval_model{approvals, events};
    McpModel mcp_model{*mcp, events};
    ModelCatalog catalog{models, events};
    LogModel log;
    tools::ProxySettings proxies{directory.filePath("proxy.ini")};
    ProxyModel proxy_model{proxies};
    tools::SearchSources sources{directory.filePath("search.ini"), directory.filePath("search-secrets.ini")};
    SearchModel search_model{sources, proxies};
    QSettings settings{directory.filePath("gui.ini"), QSettings::IniFormat};
    VoiceModel voice{settings, directory.filePath("voice")};
    const auto translation = translation::make_service(inference, models, inference.registry_, [] { return InferenceTimeouts{}; });
    TranslateModel translator{*translation, events, settings};
    QQmlApplicationEngine engine;
    engine.setInitialProperties({
        {"factoryRootPrompt", factory_root_prompt}, {"baseFontPointSize", QFontInfo(QGuiApplication::font()).pointSizeF()},
        {"preferencesUrl", QUrl::fromLocalFile(settings.fileName())}, {"logModel", QVariant::fromValue(&log)},
        {"modelCatalog", QVariant::fromValue(&catalog)}, {"mcpModel", QVariant::fromValue(&mcp_model)},
        {"proxyModel", QVariant::fromValue(&proxy_model)}, {"searchModel", QVariant::fromValue(&search_model)},
        {"voiceModel", QVariant::fromValue(&voice)}, {"chatModel", QVariant::fromValue(&chat_model)},
        {"workflowModel", QVariant::fromValue(&workflow_model)},
        {"translateModel", QVariant::fromValue(&translator)},
        {"approvalModel", QVariant::fromValue(&approval_model)}, {"assistantModel", QVariant::fromValue(&assistant_model)},
        {"builtInToolsMarkdown", QString{}}, {"defaultInternalLevel", QStringLiteral("info")},
        {"qtVersion", QString::fromLatin1(qVersion())}
    });
    engine.loadFromModule("Gloriosus", "Main");
    expect(!engine.rootObjects().isEmpty(), "Main.qml failed to load.");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().front());
    expect(window, "The application did not create its main window.");
    const auto item = [window](const char *name) { return find_item(*window->contentItem(), QLatin1String(name)); };
    const auto object = [window](const char *name) { return window->findChild<QObject *>(QLatin1String(name)); };
    std::exception_ptr failure;
    try {
        co_await until([&] { return !assistant_model.assistants().isEmpty() && !chat_model.loadingModels(); });
        expect(!item("nav-assistants"), "Assistants still appeared in the main navigation.");
        auto *navigation = item("navigationPane");
        auto *settings_button = item("nav-settings");
        auto *github_button = item("nav-github");
        auto *about_button = item("nav-about");
        auto *notes_button = item("nav-notes");
        auto *about = object("aboutDialog");
        expect(navigation && settings_button && github_button && about_button && notes_button && about,
            "The navigation footer did not expose Settings, GitHub and About.");
        const auto top = [navigation](const QQuickItem *button) { return button->mapToItem(navigation, QPointF{}).y(); };
        co_await until([&] {
            return top(settings_button) > top(notes_button) + notes_button->height() + 20 &&
                top(settings_button) < top(github_button) && top(github_button) < top(about_button) &&
                top(about_button) + about_button->height() >= navigation->height() - 12;
        });
        click(about_button);
        co_await until([&] { return about->property("opened").toBool(); });
        expect(window->property("route") == "chat", "Opening About changed the selected route.");
        expect(QMetaObject::invokeMethod(about, "close"), "Could not dismiss the About dialog.");
        co_await until([&] { return !about->property("visible").toBool(); });

        const auto original_size = window->size();
        window->resize(480, 340);
        co_await until([&] {
            return window->property("compact").toBool() &&
                top(about_button) + about_button->height() > navigation->height();
        });
        about_button->forceActiveFocus(Qt::TabFocusReason);
        co_await until([&] { return top(about_button) + about_button->height() <= navigation->height(); });
        window->resize(original_size);
        co_await until([&] { return !window->property("compact").toBool(); });

        click(item("nav-settings"));
        auto *settings_pane = item("settingsPane");
        expect(settings_pane, "Settings did not open.");
        const auto assistants_active = [&] {
            return window->property("route") == "settings" && settings_pane->property("section") == "assistants";
        };
        click(item("settings-assistants"));
        expect(assistants_active(), "Settings did not open the Assistants section.");
        click(item("addAssistantDefinition"));
        auto *name = item("assistantDefinitionName");
        auto *save = item("saveAssistantDefinition");
        auto *preferred = item("assistantPreferredModel");
        const auto initial_model_count = chat_model.models().size();
        const auto available_models = co_await models.models();
        expect(std::ranges::find(available_models, lan_model.id, &ModelDescriptor::id) != available_models.end(),
            "The external LAN provider's model was missing from the enabled catalog.");
        expect(preferred && preferred->property("count").toInt() == initial_model_count + 1,
            "The assistant picker listed a catalog model excluded from chat.");
        lan_provider.deployment = ProviderConfig::Deployment::LocalServer;
        co_await models.updateProvider(lan_provider, {});
        co_await until([&] { return preferred->property("count").toInt() == initial_model_count + 2; });
        co_await models.removeProvider(lan_provider.id);
        co_await until([&] { return preferred->property("count").toInt() == initial_model_count + 1; });

        expect(name && save && !save->isEnabled(), "A blank draft could be saved.");
        name->setProperty("text", QStringLiteral("GUI assistant"));
        auto *default_policy = item("assistantContextPolicy");
        expect(default_policy && default_policy->setProperty("currentIndex", 2), "The assistant policy picker was unavailable.");
        expect(save->isEnabled(), "A named assistant draft could not be saved.");
        click(item("settings-models"));
        auto *guard = object("assistantDirtyDialog");
        expect(guard && guard->property("opened").toBool() && assistants_active(),
            "A dirty editor allowed a settings section change without prompting.");
        click(item("saveBeforeLeavingAssistant"));
        co_await until([&] { return settings_pane->property("section") == "models"; });
        QString created_key;
        for (const auto &row : assistant_model.assistants()) {
            const auto entry = row.toMap();
            if (entry.value("name") == "GUI assistant")
                created_key = entry.value("key").toString();
        }
        expect(!created_key.isEmpty() && (co_await assistants.resolve({QUuid{created_key}})).definition.default_context_mode == ContextMode::Fifo,
            "Save before navigating did not commit the assistant context policy.");

        click(item("settings-assistants"));
        co_await until([&] { return name->property("text") == "GUI assistant"; });
        name->setProperty("text", QStringLiteral("Discard me"));
        click(item("revertAssistantDefinition"));
        expect(name->property("text") == "GUI assistant" && !save->isEnabled(), "Revert did not restore the saved draft.");

        name->setProperty("text", QStringLiteral("Conflicting local draft"));
        auto external = (co_await assistants.resolve({QUuid{created_key}})).definition;
        external.description = QStringLiteral("Updated by another editor");
        co_await assistants.save(external);
        click(item("nav-chat"));
        co_await until([&] { return guard->property("opened").toBool(); });
        click(item("saveBeforeLeavingAssistant"));
        co_await until([&] { return !assistant_model.error().isEmpty(); });
        expect(assistants_active() && name->property("text") == "Conflicting local draft",
            "A failed save discarded the draft or navigated away.");
        click(item("revertAssistantDefinition"));
        expect(name->property("text") == "GUI assistant", "Revert did not recover from a conflicting edit.");

        auto *appearance = object("appearanceSettings");
        expect(appearance, "Appearance settings were unavailable.");
        appearance->setProperty("theme", QStringLiteral("Coffee"));
        QDir{}.mkpath(screenshots);
        const struct { int width, height, scale, mode; bool compact; const char *file; } cases[]{
            {1366, 768, 100, 1, false, "desktop-light.png"},
            {800, 600, 100, 2, true, "narrow-dark-100.png"},
            {800, 600, 150, 1, true, "narrow-light-150.png"},
            {800, 600, 150, 2, true, "narrow-dark-150.png"}
        };
        for (const auto &test : cases) {
            window->resize(test.width, test.height);
            appearance->setProperty("scale", test.scale);
            appearance->setProperty("mode", test.mode);
            appearance->setProperty("sidebarCollapsed", test.compact);
            name->setProperty("text", QStringLiteral("GUI assistant draft"));
            co_await until([&] {
                return window->property("uiScale").toReal() == test.scale / 100.0 &&
                    window->property("compact").toBool() == test.compact && save->isVisible() && save->isEnabled() &&
                    (QGuiApplication::palette().window().color().lightness() < 128) == (test.mode == 2);
            });
            QTimer frame;
            frame.setSingleShot(true);
            frame.start(30ms);
            co_await qCoro(frame).waitForTimeout();
            const auto button_bounds = save->mapRectToScene(save->boundingRect());
            const auto field_bounds = name->mapRectToScene(name->boundingRect());
            expect(assistants_active() && name->property("text") == "GUI assistant draft" &&
                button_bounds.left() >= 0 && button_bounds.right() <= window->width() &&
                button_bounds.bottom() <= window->height() && button_bounds.top() >= 0 &&
                field_bounds.left() >= 0 && field_bounds.right() <= window->width(), "Resize clipped the editor or lost its draft.");
            const auto shot = window->grabWindow();
            expect(!shot.isNull() && shot.save(QDir{screenshots}.filePath(QLatin1String(test.file))),
                "Could not capture or save the GUI screenshot.");
            click(item("revertAssistantDefinition"));
        }

        name->forceActiveFocus();
        QKeyEvent tab{QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier};
        QCoreApplication::sendEvent(window, &tab);
        expect(window->activeFocusItem() && window->activeFocusItem() != name,
            "Tab did not advance keyboard focus through the editor.");

        click(item("personalitiesTab"));
        auto *list = item("assistantDefinitionList");
        expect(list && QMetaObject::invokeMethod(list, "activated", Q_ARG(QString, assistant_model.neutralKey())),
            "Could not select the packaged personality.");
        co_await until([&] { return name->property("readOnly").toBool(); });
        expect(!save->isVisible(), "A packaged personality exposed a Save action.");
        const auto duplicate = object("duplicateAssistantDefinition");
        expect(duplicate && QMetaObject::invokeMethod(duplicate, "triggered"), "Could not duplicate the packaged personality.");
        expect(!name->property("readOnly").toBool() && save->isEnabled(), "Duplicate did not produce an editable draft.");
        click(save);
        co_await until([&] { return assistant_model.personalities().size() == 9 && !assistant_model.busy(); });

        click(item("assistantsTab"));
        auto *actions_button = item("assistantEditorActions");
        click(actions_button);
        auto *designate = object("designateDefaultAssistant");
        expect(designate && designate->property("enabled").toBool() && QMetaObject::invokeMethod(designate, "triggered"),
            "The default designation action did not run.");
        co_await until([&] { return assistant_model.assistants().front().toMap().value("key") == created_key; });
        auto *protected_delete = object("deleteAssistantDefinition");
        expect(protected_delete && !protected_delete->property("enabled").toBool(),
            "The default assistant exposed an enabled deletion action.");
        if (auto *menu = object("assistantEditorMenu"))
            QMetaObject::invokeMethod(menu, "close");
        click(item("nav-chat"));
        click(item("newPrivateChatButton"));
        co_await until([&] { return chat_model.chatSettings().value("assistant") == created_key; });
        auto *picker = item("chatAssistantPicker");
        expect(picker && picker->isVisible() && picker->isEnabled(), "The chat assistant selector was unavailable.");
        auto *model_picker = item("chatModelPicker");
        auto *assistant_label = item("chatAssistantLabel");
        auto *model_label = item("chatModelLabel");
        expect(model_picker && model_picker->isVisible() && assistant_label && model_label &&
            !assistant_label->isVisible() && !model_label->isVisible(),
            "The narrow chat header did not keep both pickers visible without labels.");
        window->resize(1366, 768);
        appearance->setProperty("scale", 100);
        co_await until([&] { return assistant_label->isVisible() && model_label->isVisible(); });
        expect(assistant_label->property("text") == "Assistant:" && model_label->property("text") == "Model:" &&
            assistant_label->mapRectToScene(assistant_label->boundingRect()).right() < picker->mapToScene({}).x() &&
            model_label->mapRectToScene(model_label->boundingRect()).right() < model_picker->mapToScene({}).x(),
            "The wide chat header did not label the two pickers.");
        window->resize(800, 600);
        appearance->setProperty("scale", 150);
        co_await until([&] { return !assistant_label->isVisible() && !model_label->isVisible(); });

        const auto replacement = assistant_model.assistants().at(1).toMap().value("key").toString();
        chat_model.selectAssistant(replacement);
        co_await until([&] { return chat_model.chatSettings().value("assistant") == replacement; });
        auto *brain = item("chatContextManagement");
        expect(brain && brain->isVisible(), "The narrow composer hid the context policy control.");
        click(brain);
        auto *policy_menu = object("chatContextPolicyMenu");
        co_await until([&] { return policy_menu && policy_menu->property("opened").toBool(); });
        QQuickItem *policy_choice = nullptr;
        for (int index = 0; index < policy_menu->property("count").toInt(); ++index) {
            QQuickItem *entry = nullptr;
            if (QMetaObject::invokeMethod(policy_menu, "itemAt", Q_RETURN_ARG(QQuickItem *, entry), Q_ARG(int, index)) &&
                entry && entry->objectName() == "chatContextPolicyChoice1") {
                policy_choice = entry;
                break;
            }
        }
        expect(policy_choice && policy_choice->isVisible() && policy_choice->isEnabled() &&
            QMetaObject::invokeMethod(policy_choice, "triggered"), "Could not choose a chat policy in the popup.");
        QMetaObject::invokeMethod(policy_menu, "close");
        co_await until([&] { return chat_model.chatSettings().value("contextPolicyOverride").toInt() == 1; });

        inference.hold = true;
        chat_model.setDraft(QStringLiteral("Check selector state during a turn"));
        chat_model.send();
        co_await until([&] { return chat_model.generating() && !picker->isEnabled(); });
        chat_model.stop();
        co_await until([&] { return !chat_model.generating() && picker->isEnabled() &&
            chat_model.chatSettings().value("lockedContextPolicy").toInt() == 1; });
        expect(brain->property("help").toString().contains("No history") && brain->property("help").toString().contains("Locked"),
            "The brain tooltip did not show the locked policy.");
        inference.hold = false;
        auto *chat_pane = item("pane-chat");
        expect(chat_pane && QMetaObject::invokeMethod(chat_pane, "editChat", Q_ARG(QString, chat_model.currentChat())),
            "Could not open chat settings.");
        co_await until([&] {
            const auto manage = item("manageChatAssistants");
            return manage && manage->isVisible();
        });
        auto *prompt_mode = item("chatPromptMode");
        auto *root_prompt = item("chatRootPrompt");
        expect(prompt_mode && root_prompt, "Chat prompt settings were unavailable.");
        prompt_mode->setProperty("currentIndex", int(PromptMode::Replace));
        const auto template_text = QStringLiteral("Use **literal** text in {timezone}. {unknown-preview-macro}");
        root_prompt->setProperty("text", template_text);

        click(item("previewChatPrompt"));
        auto *chat_preview = object("chatRootPromptPreview");
        expect(chat_preview, "Chat root prompt preview was unavailable.");
        co_await until([&] { return chat_preview->property("opened").toBool(); });
        auto *preview_content = chat_preview->property("contentItem").value<QQuickItem *>();
        expect(preview_content, "The preview did not open its content.");
        auto *expanded = find_item(*preview_content, QStringLiteral("expandedPromptText"));
        auto *effective = find_item(*preview_content, QStringLiteral("promptTemplateText"));
        auto *tabs = find_item(*preview_content, QStringLiteral("rootPromptPreviewTabs"));
        expect(expanded && effective && tabs && expanded->isVisible() && !effective->isVisible() &&
            expanded->property("readOnly").toBool() &&
            expanded->property("text").toString().contains("**literal** text in UTC.") &&
            !expanded->property("text").toString().contains("Unknown macro") &&
            effective->property("text") == template_text,
            "The chat preview mixed the prompt, original template, or warnings.");
        tabs->setProperty("currentIndex", 1);
        co_await until([&] { return effective->isVisible() && !expanded->isVisible(); });
        tabs->setProperty("currentIndex", 2);
        co_await until([&] {
            auto *warning = find_item(*preview_content, QStringLiteral("promptPreviewWarning"));
            auto *context = find_item(*preview_content, QStringLiteral("promptPreviewContext"));
            return warning && warning->isVisible() && warning->property("text").toString().contains("unknown-preview-macro") &&
                context && context->isVisible() && !effective->isVisible() && !expanded->isVisible();
        });
        expect(QMetaObject::invokeMethod(chat_preview, "close"), "Could not close the prompt preview.");
        co_await until([&] { return !chat_preview->property("visible").toBool(); });

        click(item("manageChatAssistants"));
        co_await until(assistants_active);
        click(item("previewAssistantPrompt"));
        auto *assistant_preview = object("assistantRootPromptPreview");
        expect(assistant_preview, "Assistant root prompt preview was unavailable.");
        co_await until([&] { return assistant_preview->property("opened").toBool(); });
        auto *assistant_content = assistant_preview->property("contentItem").value<QQuickItem *>();
        expect(assistant_content, "The assistant preview did not open its content.");
        auto *assistant_expanded = find_item(*assistant_content, QStringLiteral("expandedPromptText"));
        expect(assistant_expanded && assistant_expanded->isVisible() &&
            assistant_expanded->property("text") == "Profile instructions.",
            "The assistant preview did not show the expanded prompt on its own.");
        expect(QMetaObject::invokeMethod(assistant_preview, "close"), "Could not close the assistant prompt preview.");
        co_await until([&] { return !assistant_preview->property("visible").toBool(); });

        click(item("nav-notes"));
        co_await until([&] { return window->property("route") == "notes" && !chat_model.commandPending(); });
        click(item("addNote"));
        auto *note_title = item("noteTitle");
        auto *note_body = item("noteMarkdown");
        expect(note_title && note_body && note_body->isVisible(), "The Notes editor did not open.");
        note_title->setProperty("text", QStringLiteral("Draft note"));
        note_body->setProperty("text", QStringLiteral("Markdown draft: **bold**"));
        window->resize(800, 600);
        co_await until([&] { return item("pane-notes")->property("compact").toBool(); });
        expect(note_body->property("text") == "Markdown draft: **bold**" && note_body->isVisible(),
            "Switching Notes to a single pane lost the unsaved draft.");
        click(item("saveNote"));
        co_await until([&] { return chat_model.notes().size() == 1 && !chat_model.commandPending(); });
        const auto shot = window->grabWindow();
        expect(!shot.isNull() && shot.save(QDir{screenshots}.filePath(QStringLiteral("notes-narrow.png"))),
            "Could not capture and save the Notes screenshot.");
        click(item("nav-chat"));
        co_await until([&] { return window->property("route") == "chat"; });
        click(item("nav-translate"));
        co_await until([&] { return window->property("route") == "translate" && !translator.models().isEmpty(); });
        auto *translate_pane = item("pane-translate");
        auto *translation_source = item("translationSource");
        auto *translation_result = item("translationResult");
        expect(translate_pane && translation_source && translation_result &&
            translate_pane->property("compact").toBool(), "Translate did not open with a usable compact layout.");
        click(item("translationSettings"));
        co_await until([&] { return settings_pane->property("section") == "translate"; });
        expect(item("translationDefaultModel"), "The default translation model picker did not open.");
        click(item("translationChooseLanguages"));
        auto *languages = object("translationLanguagePicker");
        expect(languages && languages->property("opened").toBool() &&
            translator.languageCodes().contains("de") && translator.languageCodes().contains("zh") &&
            translator.languages().size() > 80, "Translation language defaults or catalog were unavailable.");
        QMetaObject::invokeMethod(languages, "reject");
        translator.setModelKey(translator.models().front().toMap().value("key").toString());
        click(item("nav-translate"));
        co_await until([&] { return window->property("route") == "translate"; });
        translate_pane->setProperty("fromCode", QStringLiteral("de"));
        translate_pane->setProperty("toCode", QStringLiteral("en"));
        translation_source->setProperty("text", QStringLiteral("Der Fuchs"));
        click(item("startTranslation"));
        co_await until([&] { return translation_result->property("text") == "Reply"; });
        click(item("swapTranslationLanguages"));
        expect(translate_pane->property("fromCode") == "en" &&
            translate_pane->property("targetCode") == "de" && translation_source->property("text") == "Reply",
            "Swapping languages did not move the translation to the source.");
        window->resize(1366, 768);
        appearance->setProperty("scale", 100);
        appearance->setProperty("mode", 1);
        co_await until([&] {
            return !translate_pane->property("compact").toBool() &&
                translation_source->mapRectToScene(translation_source->boundingRect()).right() <
                translation_result->mapRectToScene(translation_result->boundingRect()).left();
        });
        expect(translation_source->property("text") == "Reply" && translation_result->isVisible(),
            "The wide translation layout lost the current draft or result pane.");

        click(item("nav-workflows"));
        auto *workflow_pane = item("pane-workflows");
        const auto workflow_item = [workflow_pane](const char *name) { return find_item(*workflow_pane, QLatin1String(name)); };
        expect(workflow_pane && workflow_pane->isVisible(), "The Workflows route did not open.");
        click(workflow_item("newChatButton"));
        co_await until([&] { return !workflow_model.currentChat().isEmpty() && !workflow_model.commandPending() &&
            !workflow_model.loadingModels() && !workflow_model.chatSettings().isEmpty(); });
        const auto saved = workflow_model.currentChat();
        expect(workflow_model.chats().size() == 1 && !workflow_model.chatSettings().value("private").toBool() &&
            std::ranges::none_of(chat_model.chats(), [&](const auto &row) { return row.toMap().value("key") == saved; }),
            "A saved workflow appeared in normal Chat or used private storage.");
        auto *instructions = workflow_item("workflowInstructions");
        auto *workflow_input = workflow_item("chatPrompt");
        expect(instructions && instructions->isVisible() && workflow_input && workflow_input->isVisible() &&
            !workflow_item("chatContextManagement")->isVisible(), "The workflow composer was missing independent instructions or input.");
        instructions->forceActiveFocus();
        instructions->setProperty("text", QStringLiteral("Summarize each input"));
        click(workflow_item("saveWorkflowInstructions"));
        co_await until([&] { return !workflow_model.commandPending() &&
            workflow_model.chatSettings().value("workflowInstructions") == "Summarize each input"; });
        workflow_model.setDraft(QStringLiteral("First workflow input"));
        click(workflow_item("chatSendStop"));
        co_await until([&] { return workflow_model.rowCount() == 2 && !workflow_model.generating() && !workflow_model.commandPending(); });
        expect(instructions->property("text") == "Summarize each input" && workflow_input->property("text").toString().isEmpty(),
            "Running the workflow discarded instructions or left the old input as the next draft.");
        click(workflow_item("clearWorkflowHistory"));
        auto *clear_dialog = workflow_pane->findChild<QObject *>("clearWorkflowHistoryDialog");
        expect(clear_dialog && QMetaObject::invokeMethod(clear_dialog, "accept"), "Could not confirm workflow history clearing.");
        co_await until([&] { return workflow_model.rowCount() == 0 && !workflow_model.commandPending(); });
        expect(workflow_model.workflowInstructions() == "Summarize each input", "Clearing workflow history removed its instructions.");

        click(workflow_item("newPrivateChatButton"));
        co_await until([&] { return workflow_model.currentChat() != saved && !workflow_model.commandPending() &&
            workflow_model.chatSettings().value("private").toBool(); });
        const auto private_workflow = ConversationId{QUuid{workflow_model.currentChat()}};
        const chat::History history(directory.filePath("profile.sqlite3"));
        const auto persisted = co_await history.list();
        expect(std::ranges::none_of(persisted, [&](const auto &entry) { return entry.id == private_workflow; }),
            "A private workflow appeared in persistent storage.");
    } catch (...) {
        failure = std::current_exception();
    }
    co_await translator.shutdown();
    co_await voice.shutdown();
    co_await search_model.shutdown();
    co_await proxy_model.shutdown();
    co_await mcp_model.shutdown();
    co_await approval_model.shutdown();
    co_await chat_model.shutdown();
    co_await workflow_model.shutdown();
    co_await assistant_model.shutdown();
    if (failure)
        std::rethrow_exception(failure);
}

QCoro::Task<void> run(const QTemporaryDir &directory, QString screenshots)
{
    const auto path = directory.filePath("profile.sqlite3");
    expect(co_await storage::initialize_database(path), "Cannot create profile database.");
    IEventSource events;
    execution::Registry registry;
    Inference inference{registry};
    const auto models = make_model_service(path, events);
    ProviderConfig draft;
    draft.type = QStringLiteral("openai-compatible");
    draft.deployment = ProviderConfig::Deployment::LocalServer;
    draft.name = QStringLiteral("Test private model");
    draft.endpoint = QStringLiteral("http://127.0.0.1:8080");
    ModelConfig manual;
    manual.manual = true;
    manual.id.model = QStringLiteral("test-model");
    manual.id.provider = co_await models->addProviderWithModel(draft, {}, manual);
    const auto prompt = [] { return RootTemplate{PromptMode::Replace, QStringLiteral("Profile instructions.")}; };
    const auto assistants = assistant::make_service(path, events, models.get(), prompt, &inference);
    const auto conversations = chat::make_service(inference, registry, events, {}, {}, path, prompt,
        models.get(), nullptr, {}, nullptr, assistants.get());
    co_await conversations->restore();
    std::exception_ptr failure;
    try {
        co_await backend(path, *assistants, *conversations, inference, events, manual.id);
        co_await remembered_chat_models(path, events, *models, *assistants, *conversations, inference, manual.id);
        co_await context_policy_defaults(path, *assistants, *conversations, inference, events, *models, manual.id);
        co_await managing_context(*assistants, *conversations, inference, events, manual.id);
        co_await desktop(directory, std::move(screenshots), events, *models, *assistants, *conversations, inference);
    } catch (...) {
        failure = std::current_exception();
    }
    co_await conversations->shutdown();
    if (failure)
        std::rethrow_exception(failure);
}

} // namespace

int main(int argc, char **argv)
{
    QQuickStyle::setStyle(QStringLiteral("Fusion"));
    QGuiApplication app{argc, argv};
    QTemporaryDir directory;
    try {
        expect(directory.isValid() && argc == 2, "Missing test directory or screenshot destination.");
        QCoro::waitFor(run(directory, QString::fromLocal8Bit(argv[1])));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
