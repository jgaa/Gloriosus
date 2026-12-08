#include "chatmodel.h"
#include "conversation/conversation_service.h"
#include "models/model_service.h"
#include "storage/database.h"
#include "themes.h"
#include "execution/execution_registry.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/iinferenceservice.h>
#include <gloriosus/logging.h>

#include <QClipboard>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QtQml/QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QTemporaryDir>
#include <QCoroTimer>
#include <QTimer>

#include <chrono>
#include <iostream>
#include <sstream>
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

class Inference final : public IInferenceService {
public:
    explicit Inference(execution::Registry &registry) : registry_{registry} {}

    QCoro::Task<InferenceResult> infer(InferenceId id, InferenceRequest request,
        IInferenceEventSink &sink, ExecutionContext context) override
    {
        auto lease = registry_.acquire(context.id, request.model);
        expect(lease.policy().storage == StoragePolicy::MemoryOnly &&
            lease.policy().external_endpoints.empty() && lease.policy().conversation.has_value(),
            "Chat did not register a private session execution.");
        expect(request.options.streaming == true && request.tools.empty(), "Chat did not force tool-free streaming.");
        expect(id.isValid(), "Chat did not assign an invocation ID.");
        ++calls;
        last_http_timeout = lease.policy().budget.inactivity;
        last_answer_timeout = lease.policy().budget.duration;
        last_context = lease.policy().chat_context_tokens;
        last_defaults = lease.policy().conversation_defaults;
        last_request = std::move(request);
        const auto cancellation = lease.cancellation();
        co_await sink.publish({0, InferenceEvent::ReasoningDelta{QStringLiteral("think")}}, cancellation);
        if (paced) {
            co_await wait_for_stage(1, cancellation);
            co_await sink.publish({0, InferenceEvent::ReasoningDelta{QStringLiteral(" more")}}, cancellation);
            co_await wait_for_stage(2, cancellation);
            co_await sink.publish({0, InferenceEvent::ReasoningDelta{QStringLiteral(" now")}}, cancellation);
            co_await sink.publish({1, InferenceEvent::TextDelta{QStringLiteral(
                "**partial**\n\n![description](https://example.invalid/probe.png)\n\n"
                "<img src=\"file:///tmp/fixture-chat-image.png\">")}}, cancellation);
        } else {
            co_await sink.publish({1, InferenceEvent::TextDelta{QStringLiteral("par")}}, cancellation);
            co_await sink.publish({1, InferenceEvent::TextDelta{QStringLiteral("tial")}}, cancellation);
        }

        QTimer wait;
        if (hold) {
            const std::stop_callback stop{cancellation, [&wait] { wait.start(0ms); }};
            wait.start(5s);
            co_await qCoro(wait).waitForTimeout();
            if (cancellation.stop_requested())
                throw std::runtime_error{"Cancelled by test."};
        }
        if (fail)
            throw std::runtime_error{"Safe server failure."};
        co_await sink.publish({1, Content{TextContent{QStringLiteral("final")}}}, cancellation);
        InferenceResult result;
        result.finish_reason = InferenceResult::FinishReason::Completed;
        result.statistics.usage.inputTokens = 12;
        result.statistics.usage.outputTokens = 3;
        result.statistics.cost = InferenceCost{QStringLiteral("USD"), QStringLiteral("0.001")};
        result.content = {ReasoningContent{QStringLiteral("think")}, TextContent{QStringLiteral("final")}};
        co_return result;
    }

    QCoro::Task<void> wait_for_stage(int stage, std::stop_token cancellation)
    {
        QTimer timer;
        timer.setSingleShot(true);
        while (next_stage < stage && !cancellation.stop_requested()) {
            timer.start(5ms);
            co_await qCoro(timer).waitForTimeout();
        }
        if (cancellation.stop_requested())
            throw std::runtime_error{"Cancelled by test."};
    }

    bool paced = false;
    int next_stage = 0;
    execution::Registry &registry_;
    InferenceRequest last_request;
    std::chrono::milliseconds last_http_timeout{};
    std::optional<std::chrono::milliseconds> last_answer_timeout;
    std::optional<quint64> last_context;
    InferenceOptions last_defaults;
    bool hold = true;
    bool fail = false;
    int calls = 0;
};

QCoro::Task<void> until(auto test, std::chrono::milliseconds timeout = 800ms)
{
    QTimer tick;
    tick.setSingleShot(true);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!test() && std::chrono::steady_clock::now() < deadline) {
        tick.start(2ms);
        co_await qCoro(tick).waitForTimeout();
    }
    expect(test(), "Timed out waiting for a chat event.");
}

QCoro::Task<void> send(IConversationService &service, ConversationId chat, ModelId model, QString text)
{
    SubmitMessage message{{TextContent{std::move(text)}}, model, {}};
    co_await service.submit(chat, std::move(message));
}

QCoro::Task<void> check(chat::Service &service, IEventSource &events, Inference &inference)
{
    const ModelId model{{QUuid::createUuid()}, QStringLiteral("llama:model")};
    const ConversationOptions options{.storage = StoragePolicy::MemoryOnly};
    const auto first = co_await service.create(options);
    const auto second = co_await service.create(options);
    std::vector<BackendEvent::ExecutionFinished> finished;
    std::optional<BackendEvent::ExecutionStarted> started;
    int deltas = 0;
    QObject observer;
    QObject::connect(&events, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        if (const auto *start = std::get_if<BackendEvent::ExecutionStarted>(&event.payload))
            started = *start;
        if (const auto *terminal = std::get_if<BackendEvent::ExecutionFinished>(&event.payload))
            finished.push_back(*terminal);
        if (const auto *output = std::get_if<BackendEvent::Output>(&event.payload);
            output && output->conversation == first)
            ++deltas;
    });

    co_await send(service, first, model, QStringLiteral("first"));
    expect(inference.calls == 0 && started && started->conversation == first,
        "Submit waited for inference or did not report acceptance.");
    const auto cancelled_id = started->id;
    co_await until([&] { return deltas >= 3; });
    expect(inference.last_http_timeout == 5min && !inference.last_answer_timeout,
        "Session chat did not default to five-minute inactivity and no overall deadline.");
    auto snapshot = co_await service.get(first);
    expect(snapshot.messages.size() == 2 && !snapshot.executions.back().outcome &&
        std::get<ReasoningContent>(snapshot.messages.back().content.at(0)).text == "think" &&
        std::get<TextContent>(snapshot.messages.back().content.at(1)).text == "partial",
        "Active snapshot lost accumulated text or separate reasoning.");
    bool rejected = false;
    try {
        co_await send(service, first, model, QStringLiteral("overlap"));
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    expect(rejected, "An active chat accepted a second concurrent reply.");

    inference.hold = false;
    co_await send(service, second, model, QStringLiteral("elsewhere"));
    co_await until([&] { return finished.size() == 1; });
    snapshot = co_await service.get(second);
    expect(snapshot.executions.back().outcome == Outcome::Completed &&
        std::get<TextContent>(snapshot.messages.back().content.at(1)).text == "final",
        "Changing chats interrupted the second reply or appended the final content twice.");

    co_await service.cancel(cancelled_id);
    co_await until([&] { return finished.size() == 2; });
    snapshot = co_await service.get(first);
    expect(finished.back().id == cancelled_id && finished.back().outcome == Outcome::Cancelled &&
        std::get<TextContent>(snapshot.messages.back().content.at(1)).text == "partial",
        "Cancel lost the partial reply or reported the wrong terminal outcome.");

    co_await send(service, first, model, QStringLiteral("try again"));
    co_await until([&] { return finished.size() == 3; });
    expect(inference.last_request.messages.size() == 1, "An interrupted turn was sent as context.");

    inference.fail = true;
    co_await send(service, first, model, QStringLiteral("continue"));
    co_await until([&] { return finished.size() == 4; });
    snapshot = co_await service.get(first);
    expect(finished.back().outcome == Outcome::Failed &&
        snapshot.executions.back().detail == "Safe server failure." &&
        std::get<TextContent>(snapshot.messages.back().content.at(1)).text == "partial",
        "Failure lost its diagnostic or partial response.");
    expect(inference.last_request.messages.size() == 3 &&
        inference.last_request.messages.at(1).content.size() == 1 &&
        std::get<TextContent>(inference.last_request.messages.at(1).content.front()).text == "final",
        "Completed context dropped answer text or retransmitted reasoning.");

    inference.hold = true;
    const auto previous_deltas = deltas;
    co_await send(service, first, model, QStringLiteral("close window"));
    co_await until([&] { return deltas > previous_deltas; });
    co_await service.shutdown();
    expect(finished.size() == 5 && finished.back().outcome == Outcome::Cancelled,
        "Shutdown did not join the active task through its terminal event.");
    try {
        inference.registry_.acquire(finished.back().id, model);
        throw std::runtime_error{"Shutdown kept a retired execution registered."};
    } catch (const std::invalid_argument &) {
    }
}

QCoro::Task<void> check_profile_options()
{
    QTemporaryDir directory;
    expect(directory.isValid(), "Cannot create an inference settings test profile.");
    const auto path = directory.filePath("preferences.ini");
    QQmlEngine engine;
    QQmlComponent component{&engine};
    component.loadFromModule("Gloriosus", "SettingsPane");
    std::unique_ptr<QQuickItem> pane{qobject_cast<QQuickItem *>(component.createWithInitialProperties({
        {"preferencesUrl", QUrl::fromLocalFile(path)}, {"section", QStringLiteral("inference")},
        {"uiScale", 1.5}, {"defaultInternalLevel", QStringLiteral("trace")}, {"scales", QVariantList{100, 150}},
        {"scaleIndex", 1}, {"sidebarCollapsed", false}, {"themeId", QStringLiteral("Coffee")},
        {"colorMode", 1}, {"width", 480}, {"height", 540}
    }))};
    if (!pane)
        throw std::runtime_error{component.errorString().toStdString()};
    auto *http = pane->findChild<QObject *>("httpTimeoutSeconds");
    auto *answer = pane->findChild<QObject *>("answerTimeoutSeconds");
    auto *private_trace = pane->findChild<QObject *>("logPrivateData");
    auto *private_file = pane->findChild<QObject *>("logPrivateDataToFile");
    expect(http && answer && private_trace && private_file && http->property("value").toInt() == 300 &&
        answer->property("value").toInt() == 0 && !private_trace->property("checked").toBool() &&
        !private_file->property("checked").toBool(),
        "The profile inference defaults are incorrect.");
    http->setProperty("value", 520);
    QMetaObject::invokeMethod(http, "valueModified");
    answer->setProperty("value", 90);
    QMetaObject::invokeMethod(answer, "valueModified");
    private_trace->setProperty("checked", true);
    QMetaObject::invokeMethod(private_trace, "toggled");
    expect(!private_file->property("checked").toBool(), "In-app tracing enabled private file logging.");
    private_file->setProperty("checked", true);
    QMetaObject::invokeMethod(private_file, "toggled");
    QSettings settings{path, QSettings::IniFormat};
    co_await until([&] {
        settings.sync();
        return settings.value("inference/httpTimeoutSeconds").toInt() == 520 &&
            settings.value("inference/answerTimeoutSeconds").toInt() == 90 &&
            settings.value("inference/logPrivateData").toBool() &&
            settings.value("inference/logPrivateDataToFile").toBool();
    });
}

QQuickItem *find_item(QQuickItem &parent, const QString &name)
{
    for (auto *child : parent.childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *match = find_item(*child, name))
            return match;
    }
    return nullptr;
}

void copy_selection(QQuickWindow &window, QQuickItem &text, const QString &expected)
{
    text.forceActiveFocus();
    expect(text.property("readOnly").toBool() && text.property("selectByMouse").toBool() &&
        text.property("selectByKeyboard").toBool(), "Transcript text is not read-only and selectable.");
    QGuiApplication::clipboard()->clear();
    QMetaObject::invokeMethod(&text, "select", Q_ARG(int, 0), Q_ARG(int, int(expected.size())));
    QKeyEvent copy{QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier};
    QCoreApplication::sendEvent(&window, &copy);
    expect(QGuiApplication::clipboard()->text() == expected, "Ctrl+C did not copy the selected transcript text.");
    QMetaObject::invokeMethod(&text, "deselect");
}

QCoro::Task<void> check_ui(chat::Service &service, IEventSource &events, IModelService &models, Inference &inference)
{
    ProviderConfig draft;
    draft.type = QStringLiteral("openai-compatible");
    draft.deployment = ProviderConfig::Deployment::RemoteServer;
    draft.name = QStringLiteral("Loopback server");
    draft.endpoint = QUrl{QStringLiteral("http://127.0.0.1:8080")};
    ModelConfig model;
    model.manual = true;
    model.id.model = QStringLiteral("Variant");
    draft.id = co_await models.addProviderWithModel(draft, {}, model);

    ChatModel chat{service, models, events};
    QQmlEngine engine;
    QQuickWindow window;
    Themes themes;
    themes.apply(QStringLiteral("Coffee"), 1);
    window.resize(390, 540);
    QQmlComponent component{&engine};
    component.loadFromModule("Gloriosus", "ChatPane");
    auto *pane = qobject_cast<QQuickItem *>(component.createWithInitialProperties({
        {"chat", QVariant::fromValue(&chat)}, {"uiScale", 1.5},
        {"width", window.width()}, {"height", window.height()}
    }));
    std::unique_ptr<QQuickItem> root{pane};
    std::exception_ptr failure;
    try {
        if (!pane)
            throw std::runtime_error{component.errorString().toStdString()};
        pane->setParentItem(window.contentItem());
        window.show();
        auto *prompt = pane->findChild<QQuickItem *>("chatPrompt");
        auto *button = pane->findChild<QQuickItem *>("chatSendStop");
        auto *transcript = pane->findChild<QQuickItem *>("chatTranscript");
        auto *picker = pane->findChild<QQuickItem *>("chatModelPicker");
        auto *availability = pane->findChild<QQuickItem *>("chatModelAvailability");
        expect(prompt && button && transcript && picker && availability, "The chat pane did not create its controls.");
        co_await until([&] { return !chat.loadingModels() && !chat.currentChat().isEmpty(); });
        expect(!picker->isVisible() && availability->isVisible() &&
            availability->property("text").toString().contains("set Deployment to Private server"),
            "The excluded loopback provider did not have an actionable explanation.");

        draft.deployment = ProviderConfig::Deployment::LocalServer;
        co_await models.updateProvider(draft, {});
        co_await until([&] { return chat.models().size() == 1; });
        expect(picker->isVisible() && !availability->isVisible() &&
            transcript->height() > 0 && prompt->width() > 0,
            "The picker did not update after explicitly classifying the provider as private.");
        using namespace Qt::StringLiterals;
        auto *settings_button = pane->findChild<QQuickItem *>("chatSettingsButton");
        expect(settings_button && settings_button->isEnabled(), "Chat settings were unavailable.");
        QMetaObject::invokeMethod(settings_button, "clicked");
        auto *name = pane->findChild<QQuickItem *>("chatName");
        auto *root_prompt = pane->findChild<QQuickItem *>("chatRootPrompt");
        auto *save_settings = pane->findChild<QQuickItem *>("saveChatSettings");
        expect(name && root_prompt && save_settings && name->isVisible(), "The chat settings dialog did not open.");
        name->setProperty("text", QStringLiteral("Test chat name"));
        root_prompt->setProperty("text", QStringLiteral("Keep answers brief."));
        QMetaObject::invokeMethod(save_settings, "clicked");
        expect(chat.chatSettings().value("rootPrompt") == "Keep answers brief.", "The dialog did not save its root prompt.");
        const QVariantMap overrides{{"name", u"Test chat name"_s}, {"rootPrompt", u"Keep answers brief."_s},
            {"httpTimeout", u"404"_s}, {"answerTimeout", u"0"_s}, {"contextTokens", u"4096"_s},
            {"temperature", u"0.25"_s}, {"maxOutputTokens", u"800"_s}, {"topP", u"0.9"_s}};
        chat.saveChatSettings(overrides);
        prompt->forceActiveFocus();
        prompt->setProperty("text", QStringLiteral("private diagnostic test prompt"));
        expect(chat.draft() == "private diagnostic test prompt" && button->isEnabled(), "Editing the prompt did not enable Send.");
        inference.paced = true;
        QMetaObject::invokeMethod(button, "clicked");
        QQuickItem *reasoning = nullptr;
        QQuickItem *toggle = nullptr;
        QQuickItem *answer_view = nullptr;
        co_await until([&] {
            reasoning = find_item(*transcript, QStringLiteral("chatReasoningText"));
            toggle = find_item(*transcript, QStringLiteral("chatReasoningToggle"));
            answer_view = find_item(*transcript, QStringLiteral("chatAnswerText"));
            return reasoning && toggle && answer_view && reasoning->isVisible() &&
                reasoning->property("text").toString() == "think";
        });
        expect(chat.generating() && !answer_view->isVisible(), "Reasoning and answer were not displayed in separate phases.");
        copy_selection(window, *reasoning, QStringLiteral("think"));
        inference.next_stage = 1;
        QTimer short_delay;
        short_delay.setSingleShot(true);
        short_delay.start(120ms);
        co_await qCoro(short_delay).waitForTimeout();
        expect(reasoning->property("text").toString() == "think", "Reasoning updates were not batched.");
        co_await until([&] { return reasoning->property("text").toString() == "think more"; }, 3s);

        inference.next_stage = 2;
        co_await until([&] { return answer_view->isVisible() && !reasoning->isVisible(); });
        expect(toggle->isVisible(), "The reasoning toggle disappeared when the answer started.");
        const auto rendered = answer_view->property("text").toString();
        expect(rendered.contains("font-weight:700") && rendered.contains("partial") &&
            !rendered.contains("**partial**") && !rendered.contains("<img") && !rendered.contains("probe.png") &&
            rendered.contains("&lt;img"),
            "The reply did not render Markdown safely.");
        copy_selection(window, *answer_view, QStringLiteral("partial"));
        QMetaObject::invokeMethod(toggle, "clicked");
        expect(reasoning->isVisible() && reasoning->property("text").toString() == "think more now",
            "Reopening reasoning did not show all accumulated text.");
        expect(inference.last_http_timeout == 404s && !inference.last_answer_timeout && inference.last_context == 4096 &&
            inference.last_defaults.temperature == 0.25 && inference.last_defaults.max_output_tokens == 800 &&
            inference.last_request.messages.size() == 2 && inference.last_request.messages.front().role == Message::Role::System &&
            std::get<TextContent>(inference.last_request.messages.front().content.front()).text == "Keep answers brief.",
            "The chat request did not honor the per-chat timeout, sampling and root prompt settings.");
        expect(prompt->property("text").toString().isEmpty() && button->property("text") == "Stop",
            "The accepted prompt was not cleared or Stop was unavailable.");
        themes.apply(QStringLiteral("Coffee"), 2);
        QMetaObject::invokeMethod(button, "clicked");
        co_await until([&] { return !chat.generating(); });
        expect(chat.data(chat.index(1), Qt::UserRole + 2).toString().startsWith("**partial**") &&
            chat.data(chat.index(1), Qt::UserRole + 3).toString() == "think more now" &&
            chat.data(chat.index(1), Qt::UserRole + 4).toString() == "Reply stopped.",
            "The transcript lost stopped output, separate reasoning or cancellation status.");
    } catch (...) {
        failure = std::current_exception();
    }
    co_await chat.shutdown();
    co_await service.shutdown();
    if (failure)
        std::rethrow_exception(failure);
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app{argc, argv};
    QQuickStyle::setStyle("Fusion");
    static std::ostringstream logs;
    logfault::LogManager::Instance().AddHandler(
        std::make_unique<logfault::StreamHandler>(logs, logfault::LogLevel::TRACE));
    IEventSource events;
    execution::Registry registry;
    Inference inference{registry};
    std::ostringstream session_logs;
    logfault::StreamHandler session_handler{session_logs, logfault::LogLevel::TRACE};
    const inference::SessionLog session_log{&session_handler, {}};
    const auto service = chat::make_service(inference, registry, events, {}, session_log);
    try {
        QCoro::waitFor(check(*service, events, inference));
        QCoro::waitFor(check_profile_options());

        QTemporaryDir directory;
        expect(directory.isValid(), "Cannot create a chat fixture profile.");
        const auto database_path = directory.filePath("test.sqlite");
        expect(QCoro::waitFor(storage::initialize_database(database_path)), "Cannot create the fixture database.");
        const auto models = make_model_service(database_path, events);
        const auto ui_service = chat::make_service(inference, registry, events,
            [] { return InferenceTimeouts{303s, 80s}; }, session_log);
        inference.fail = false;
        QCoro::waitFor(check_ui(*ui_service, events, *models, inference));

        const auto diagnostics = logs.str();
        const auto completed = session_logs.str();
        const auto contains = [](const std::string &text, const char *entry) {
            return text.find(entry) != std::string::npos;
        };
        expect(contains(diagnostics, "/Variant: provider is not configured as a private server") &&
            contains(diagnostics, "/Variant: eligible for chat") && contains(diagnostics, "Starting chat execution") &&
            contains(diagnostics, "Safe server failure.") && !contains(diagnostics, "private diagnostic test prompt"),
            "Chat diagnostics did not record eligibility and execution outcomes safely.");
        expect(contains(completed, "Completed chat inference") && contains(completed, "started_at") &&
            contains(completed, "duration_ms") && contains(completed, "input_tokens") &&
            contains(completed, "USD") && !contains(diagnostics, "Completed chat inference"),
            "Completion statistics did not stay in the session log.");
    } catch (const std::exception &exception) {
        QCoro::waitFor(service->shutdown());
        std::cerr << exception.what() << '\n';
        return 1;
    }
    return 0;
}
