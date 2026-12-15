#include "assistant/service.h"
#include "conversation/conversation_service.h"
#include "conversation/history.h"
#include "storage/database_task.h"
#include "execution/execution_registry.h"
#include "tools/gateway.h"
#include "tools/native.h"
#include "inference/accounting.h"
#include "inference/inference_service.h"
#include "models/model_service.h"
#include "models/package_store.h"
#include "media/transcript_cleanup.h"
#include "storage/database.h"
#include "translation/service.h"

#include <qcoro/core/qcorosignal.h>
#include <QCoroTimer>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonArray>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <fstream>
#include <functional>
#include <gloriosus/itoolprovider.h>
#include <iostream>
#include <stdexcept>
#include <sstream>

namespace {

using namespace gloriosus;
using namespace std::chrono_literals;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

class Fixture {
public:
    Fixture()
    {
        expect(server.listen(QHostAddress::LocalHost), "Cannot start inference fixture.");
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket,
                [this, socket, incoming = QByteArray{}, handled = false]() mutable {
                    incoming += socket->readAll();
                    const auto split = incoming.indexOf("\r\n\r\n");
                    if (handled || split < 0)
                        return;
                    const auto headers = incoming.first(split).split('\n');
                    qsizetype size = -1;
                    for (const auto &header : headers) {
                        if (header.toLower().startsWith("content-length:"))
                            size = header.sliced(15).trimmed().toLongLong();
                    }
                    if (size < 0 || incoming.size() - split - 4 < size)
                        return;
                    handled = true;
                    request_headers = incoming.first(split);
                    request = QJsonDocument::fromJson(incoming.sliced(split + 4, size)).object();
                    ++requests;
                    if (on_request)
                        on_request(*socket);
                });
        });
    }

    QUrl endpoint() const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1/prefix/").arg(server.serverPort()));
    }

    QTcpServer server;
    QJsonObject request;
    QByteArray request_headers;
    int requests = 0;
    std::function<void(QTcpSocket &)> on_request;
};

void send(QTcpSocket &socket, QByteArray body, bool stream, bool truncate = false)
{
    socket.write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: " +
                 QByteArray(stream ? "text/event-stream; charset=utf-8" : "application/json") +
                 "\r\nContent-Length: " + QByteArray::number(body.size() + (truncate ? 200 : 0)) +
                 "\r\n\r\n" + body);
    socket.disconnectFromHost();
}

class Sink final : public IInferenceEventSink {
public:
    QCoro::Task<void> publish(InferenceEvent event, std::stop_token cancellation) override
    {
        expect(!busy, "Inference consumer was reentered before its previous event was consumed.");
        busy = true;
        if (slow && std::holds_alternative<InferenceEvent::ReasoningDelta>(event.payload)) {
            QTimer delay;
            delay.setSingleShot(true);
            delay.start(35);
            co_await qCoro(&delay, &QTimer::timeout);
        }
        if (on_event)
            on_event(event);
        if (wait_for_consumer)
            co_await wait_for_consumer();
        expect(!cancellation.stop_requested(), "Consumer was called after cancellation.");
        seen.push_back(std::move(event));
        busy = false;
    }

    bool slow = false;
    bool busy = false;
    std::vector<InferenceEvent> seen;
    std::function<void(const InferenceEvent &)> on_event;
    std::function<QCoro::Task<void>()> wait_for_consumer;
};

InferenceId next_id() { return {QUuid::createUuid()}; }

InferenceRequest make_request(ModelId id, bool streaming)
{
    InferenceRequest request;
    request.model = std::move(id);
    request.options.streaming = streaming;
    request.options.max_output_tokens = 20;
    request.messages.push_back({{}, Message::Role::User, {TextContent{QStringLiteral("Hello")}}});
    return request;
}

QCoro::Task<bool> rejected(IInferenceService &service, ExecutionContext context,
                           InferenceRequest request, Sink &sink, InferenceId id = next_id())
{
    try {
        co_await service.infer(id, std::move(request), sink, context);
    } catch (const std::exception &) {
        co_return true;
    }
    co_return false;
}

QCoro::Task<void> check_transcript_formatting(QString path)
{
    expect(co_await storage::initialize_database(path), "Cannot initialize transcript formatting fixture database.");
    Fixture server;
    IEventSource source;
    auto models = make_model_service(path, source);
    ProviderConfig draft;
    draft.type = QStringLiteral("openai-compatible");
    draft.deployment = ProviderConfig::Deployment::LocalServer;
    draft.name = QStringLiteral("Cleanup fixture");
    draft.endpoint = server.endpoint();
    ModelConfig config;
    config.manual = true;
    config.id.model = QStringLiteral("cleanup-fixture");
    config.id.provider = co_await models->addProviderWithModel(draft, {}, config);

    execution::Registry registry;
    inference::Accounting accounting(path);
    std::ostringstream diagnostics;
    logfault::StreamHandler trace{diagnostics, logfault::LogLevel::TRACE};
    const inference::SessionLog log{&trace, [] { return true; }, &trace, [] { return true; }};
    auto inference = inference::make_service(path, registry, accounting, log);
    TranscriptCleanup cleanup{*inference, *models, registry, [] { return InferenceTimeouts{}; }};
    server.on_request = [&](QTcpSocket &socket) {
        send(socket, R"({"choices":[{"index":0,"message":{"role":"assistant","content":"Sensitive fixture phrase."},"finish_reason":"stop"}]})", false);
    };
    bool checkpointed = false;
    const auto checkpoint = [&](qsizetype index, QString text, bool rejected) -> QCoro::Task<void> {
        expect(index == 0 && text == "Sensitive fixture phrase." && !rejected,
            "Transcript cleanup did not checkpoint validated text.");
        checkpointed = true;
        co_return;
    };
    QStringList blocks{QStringLiteral("sensitive fixture phrase")};
    const auto output = co_await cleanup.format(config.id, TranscriptCleanupPrompt::General,
        std::move(blocks), {}, false, {}, StoragePolicy::Persistent, checkpoint, {});
    expect(output.text == "Sensitive fixture phrase." && output.warning.isEmpty() && checkpointed && server.requests == 1,
        "Transcript cleanup did not dispatch as a standalone helper.");
    const auto messages = server.request.value("messages").toArray();
    expect(messages.size() == 2 && messages.first().toObject().value("role") == "system" &&
        messages.last().toObject().value("role") == "user" && !server.request.contains("tools"),
        "Transcript cleanup request included history or tools.");
    expect(diagnostics.str().empty(), "Transcript cleanup leaked speech or output to opted-in content diagnostics.");
}

QCoro::Task<void> check_translation(QString path)
{
    expect(co_await storage::initialize_database(path), "Cannot initialize translation fixture database.");
    Fixture server;
    IEventSource source;
    auto models = make_model_service(path, source);
    ProviderConfig draft;
    draft.type = QStringLiteral("openai-compatible");
    draft.deployment = ProviderConfig::Deployment::LocalServer;
    draft.name = QStringLiteral("Translation fixture");
    draft.endpoint = server.endpoint();
    ModelConfig config;
    config.manual = true;
    config.id.model = QStringLiteral("translate-fixture");
    config.id.provider = co_await models->addProviderWithModel(draft, {}, config);
    execution::Registry registry;
    inference::Accounting accounting(path);
    std::ostringstream private_trace;
    std::ostringstream in_app_trace;
    logfault::StreamHandler file{private_trace, logfault::LogLevel::TRACE};
    logfault::StreamHandler in_app{in_app_trace, logfault::LogLevel::TRACE};
    bool trace_to_file = true;
    const inference::SessionLog log{&in_app, [] { return false; }, &file, [&] { return trace_to_file; }};
    std::vector<std::pair<logfault::LogLevel, std::string>> lifecycle;
    auto &logger = logfault::LogManager::Instance();
    logger.AddHandler(std::make_unique<logfault::ProxyHandler>("translation fixture",
        [&](const logfault::Message &message) {
            if (message.msg_.starts_with("Inference ") || message.msg_.starts_with("Dispatching inference ") ||
                message.msg_.starts_with("Translation rejected inference "))
                lifecycle.emplace_back(message.level_, message.msg_);
        }, logfault::LogLevel::INFO));
    const auto remove_handler = qScopeGuard([&] { logger.RemoveHandler("translation fixture"); });
    const auto logged = [&](logfault::LogLevel level, std::string_view text) {
        return std::ranges::any_of(lifecycle, [&](const auto &entry) {
            return entry.first == level && entry.second.find(text) != std::string::npos;
        });
    };
    auto inference = inference::make_service(path, registry, accounting, log);
    auto translate = translation::make_service(*inference, *models, registry, [] { return InferenceTimeouts{}; });
    const auto choices = co_await translate->models();
    expect(choices.size() == 1 && choices.front().id == config.id && !choices.front().image && !choices.front().audio,
        "Translation model eligibility or media gating was incorrect.");

    const QByteArray first_chunk = R"(data: {"choices":[{"index":0,"delta":{"reasoning_content":"Identified English","content":"en\nDer kleine "}}]})"
        "\n\n";
    const QByteArray last_chunk = R"(data: {"choices":[{"index":0,"delta":{"content":"Fuchs"},"finish_reason":"stop"}]})"
        "\n\ndata: [DONE]\n\n";
    QTcpSocket *stream_socket = nullptr;
    server.on_request = [&](QTcpSocket &socket) {
        stream_socket = &socket;
        socket.write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/event-stream\r\nContent-Length: " +
            QByteArray::number(first_chunk.size() + last_chunk.size()) + "\r\n\r\n" + first_chunk);
    };
    translation::Request request{config.id, {}, QStringLiteral("de"), QStringLiteral("The little fox")};
    auto pending = translate->translate(request, {});
    const auto early_output = [&] { return private_trace.str().find("Der kleine ") != std::string::npos; };
    for (int i = 0; i < 100 && !early_output(); ++i)
        co_await QCoro::sleepFor(5ms);
    const auto traced_while_running = early_output();
    if (stream_socket) {
        stream_socket->write(last_chunk);
        stream_socket->disconnectFromHost();
    }
    const auto detected = co_await pending;
    expect(detected.detected_language == "en" && detected.text == "Der kleine Fuchs", "Auto translation did not separate the detected language.");
    expect(traced_while_running && private_trace.str().find("Identified English") != std::string::npos &&
        private_trace.str().find("[\"Fuchs\"]") != std::string::npos && in_app_trace.str().empty() &&
        logged(logfault::LogLevel::INFO, "to model translate-fixture") &&
        logged(logfault::LogLevel::INFO, "(completed)"), "Live translation output or the inference lifecycle was missing from its authorized log.");
    auto wire_messages = server.request.value("messages").toArray();
    expect(wire_messages.size() == 2 && wire_messages.first().toObject().value("role") == "system" &&
        wire_messages.first().toObject().value("content").toString().contains("Identify the main source language") &&
        wire_messages.last().toObject().value("content") == "The little fox" && !server.request.contains("tools") &&
        server.request.value("stream").toBool(), "Auto translation did not send a single isolated, tool-free stream.");

    using Feature = OperationDescriptor::Feature;
    config.overrides.generation_features = {{Feature::StreamingOutput, Support::Unsupported}};
    co_await models->configureModel(config);
    auto response = QByteArray{R"({"choices":[{"index":0,"message":{"role":"assistant","content":"The big fox"},"finish_reason":"stop"}]})"};
    server.on_request = [&](QTcpSocket &socket) { send(socket, response, false); };
    request.from = QStringLiteral("de");
    request.to = QStringLiteral("en");
    request.text = QStringLiteral("Der große Fuchs");
    const auto explicit_source = co_await translate->translate(request, {});
    wire_messages = server.request.value("messages").toArray();
    expect(server.requests == 2 && explicit_source.detected_language.isEmpty() && explicit_source.text == "The big fox" &&
        wire_messages.size() == 2 && wire_messages.last().toObject().value("content") == request.text &&
        wire_messages.first().toObject().value("content").toString().contains("source language is German") &&
        !server.request.value("stream").toBool() && !QJsonDocument(server.request).toJson().contains("little fox") &&
        private_trace.str().find("[\"The big fox\"]") != std::string::npos,
        "A model without streaming support lost its response trace or received prior context.");

    request.from.clear();
    bool malformed = false;
    try {
        co_await translate->translate(request, {});
    } catch (const std::runtime_error &) {
        malformed = true;
    }
    expect(malformed && server.requests == 3 && logged(logfault::LogLevel::WARN, "valid detected language"),
        "Auto translation accepted or silently rejected an unrecognized detection response.");

    config.overrides.generation_features.reset();
    co_await models->configureModel(config);
    server.on_request = [&](QTcpSocket &socket) {
        send(socket, QByteArray{R"(data: {"choices":[{"index":0,"delta":{"content":"PARTIAL_TRANSLATION"}}]})"}
            + "\n\n" + R"(data: {"error":{"message":"RAW_PROVIDER_ERROR"}})" + "\n\n", true);
    };
    bool failed = false;
    try {
        co_await translate->translate(request, {});
    } catch (const std::runtime_error &) {
        failed = true;
    }
    const auto traced = private_trace.str();
    expect(failed && server.requests == 4 && traced.find("PARTIAL_TRANSLATION") != std::string::npos &&
        traced.find("RAW_PROVIDER_ERROR") == std::string::npos &&
        logged(logfault::LogLevel::WARN, "The inference server reported an error."),
        "An interrupted stream lost partial output or logged an unsafe provider error.");
    trace_to_file = false;
    try {
        co_await translate->translate(request, {});
    } catch (const std::runtime_error &) {
    }
    expect(private_trace.str() == traced && in_app_trace.str().empty(), "Private response output bypassed Trace opt-in settings.");

    server.on_request = [&](QTcpSocket &socket) {
        send(socket, QByteArray{R"(data: {"choices":[{"index":0,"delta":{"content":"en\nUnfinished"},"finish_reason":"length"}]})"}
            + "\n\ndata: [DONE]\n\n", true);
    };
    bool hit_token_limit = false;
    try {
        co_await translate->translate(request, {});
    } catch (const std::runtime_error &error) {
        hit_token_limit = std::string_view(error.what()).find("output token limit") != std::string_view::npos;
    }
    expect(hit_token_limit && logged(logfault::LogLevel::WARN, "output token limit reached"),
        "A length-limited translation did not report and log its finish reason.");

    std::stop_source stop;
    stop.request_stop();
    bool cancelled = false;
    try {
        co_await translate->translate(request, stop.get_token());
    } catch (const std::runtime_error &) {
        cancelled = true;
    }
    expect(cancelled && server.requests == 6 && logged(logfault::LogLevel::INFO, "cancelled"),
        "Cancelled translation reached the provider or lacked a terminal log.");
}

QCoro::Task<void> check_embedded(QString path, QString model_file, QString splitter, QStringList document_parts = {})
{
    expect(co_await storage::initialize_database(path), "Cannot initialize embedded provider database.");
    IEventSource source;
    auto models = make_model_service(path, source);
    const auto types = co_await models->providerTypes();
    expect(std::ranges::none_of(types, [](const auto &type) {
        return type.key == QLatin1String(embedded_llama_type);
    }), "Embedded llama appeared in Add provider.");
    const auto settings = co_await models->providers();
    expect(settings.size() == 1 && settings.front().endpoint.isEmpty() &&
        private_inference_provider(settings.front().deployment), "The embedded provider was not provisioned.");
    const auto provider = settings.front().id;
    expect((co_await models->models()).empty(), "An empty embedded provider advertised a model.");

    const QTemporaryDir directory;
    const auto second_file = directory.filePath(QStringLiteral("second.gguf"));
    const auto third_file = directory.filePath(QStringLiteral("third.gguf"));
    expect(directory.isValid() && QFile::copy(model_file, second_file) && QFile::copy(model_file, third_file),
        "Could not create independent inference fixtures.");
    LocalModelConfig first;
    if (!document_parts.isEmpty()) {
        first.files = document_parts;
    } else if (splitter.isEmpty()) {
        first.files.append(model_file);
    } else {
        const QDir root(directory.path());
        QProcess split;
        split.start(splitter, {QStringLiteral("--split-max-tensors"), QStringLiteral("16"),
            model_file, root.filePath(QStringLiteral("weights"))});
        expect(split.waitForFinished(10000) && split.exitCode() == 0, "Could not split the real model fixture.");
        const auto parts = root.entryList({QStringLiteral("weights-*.gguf")}, QDir::Files, QDir::Name);
        expect(parts.size() > 1, "The fixture did not produce multiple GGUF parts.");
        for (const auto &part : parts) {
            const auto export_dir = QStringLiteral("document-%1").arg(first.files.size());
            expect(root.mkdir(export_dir), "Could not create separate document export roots.");
            const auto exported = root.filePath(export_dir + u'/' + part);
            expect(QFile::rename(root.filePath(part), exported), "Could not relocate a split GGUF fixture.");
            first.files.append(exported);
        }
    }
    first.load_overrides.insert("gpu_layers", 0);
    const auto first_id = co_await models->registerLocalModel(provider, first);
    LocalModelConfig second;
    second.files.append(second_file);
    const auto second_id = co_await models->registerLocalModel(provider, second);
    LocalModelConfig third;
    third.files.append(third_file);
    const auto third_id = co_await models->registerLocalModel(provider, third);
    expect((co_await models->models()).size() == 3 && first_id != second_id, "Expected three models under one provider.");
    if (const auto document_directory = qEnvironmentVariable("GLORIOSUS_TEST_DOCUMENT_DIRECTORY");
        !document_parts.isEmpty() && !document_directory.isEmpty()) {
        QStringList directories{document_directory};
        co_await models->importLocalModels(provider, directories, true);
        expect((co_await models->models()).size() == 3,
            "An overlapping directory export duplicated separately granted shards.");
    }

    ResidencyGroup helpers{{QUuid::createUuid()}, provider, QStringLiteral("Context management")};
    co_await models->configureLocalGroup(helpers);
    co_await models->configureLocalModel(second_id, helpers.id, {});

    const auto hub = make_model_hub(path);
    const auto inventory = co_await hub->installedPackages();
    const auto second_package = std::ranges::find_if(inventory, [](const auto &package) {
        return package.layout.files.size() == 1 && package.layout.files.front().relative_path == "second.gguf";
    });
    expect(second_package != inventory.end(), "Missing fit package for the second model.");
    const ModelFitRequest fit_request{"local-llama", "cpu", {}};
    const auto before_load = co_await hub->estimateFit(second_package->id, fit_request);
    expect(before_load.ram.required_bytes.has_value() || before_load.ram.known_bytes.has_value(),
        "Fit inspection did not account for the installed tensor data.");

    inference::Accounting accounting(path);
    execution::Registry registry;
    auto service = inference::make_service(path, registry, accounting, {}, {}, models.get());
    execution::Policy policy;
    policy.models = {first_id, second_id, third_id};
    policy.storage = StoragePolicy::MemoryOnly;
    policy.budget.attempts = 1;
    policy.budget.output_tokens = 32;
    const auto invoke = [&](ModelId id, bool streaming, Sink *controlled = nullptr) -> QCoro::Task<void> {
        const auto execution = registry.registerExecution(policy);
        auto request = make_request(id, streaming);
        request.options.max_output_tokens = 16;
        request.messages.back().content = {TextContent{QStringLiteral("Tell me a story about a dragon.")}};
        Sink sink;
        const auto result = co_await service->infer(next_id(), request, controlled ? *controlled : sink,
            ExecutionContext{execution, {}, {}});
        expect(!result.content.empty() && result.statistics.usage.outputTokens > 0,
               "The embedded private model returned no normalized inference output.");
        if (!controlled)
            expect(models->localModelState(id) == u"ready", "The requested model was not retained.");
    };
    auto cold_first = models->setLocalModelLoaded(first_id, true);
    auto cold_second = models->setLocalModelLoaded(first_id, true);
    co_await cold_first;
    co_await cold_second;
    expect(models->localModelState(first_id) == u"ready", "Concurrent cold acquisitions did not retain the model.");
    const auto after_load = co_await hub->estimateFit(second_package->id, fit_request);
    expect(before_load == after_load, "Fit estimate changed when another model loaded.");
    co_await invoke(first_id, true);
#ifdef Q_OS_LINUX
    QFile mappings(QStringLiteral("/proc/self/maps"));
    expect(mappings.open(QIODevice::ReadOnly), "Could not read the process memory maps.");
    const auto process_maps = mappings.readAll();
    const auto lines = process_maps.split('\n');
    for (const auto &part : first.files) {
        const QFileInfo file(part);
        // Flatpak mounts the per-app document subtree under a different prefix.
        // The FUSE mapping can carry Linux's " (deleted)" suffix while it is live.
        const auto suffix = QFile::encodeName(u'/' + file.dir().dirName() + u'/' + file.fileName());
        expect(std::ranges::any_of(lines, [&](const QByteArray &line) {
            return line.endsWith(suffix) || line.endsWith(suffix + " (deleted)");
        }), "A registered GGUF part was not memory-mapped.");
    }
#endif
    co_await invoke(first_id, false);
    co_await invoke(second_id, false);
    expect(models->localModelState(first_id) == u"ready", "Independent group evicted the first model.");
    co_await invoke(third_id, true);
    expect(models->localModelState(first_id) == u"unloaded" && models->localModelState(second_id) == u"ready",
        "Swapping models evicted the wrong residency group.");
    // Hold a streaming sink so the residency pin stays active while a conflicting
    // request queues. A later hit on the active model must wait behind it.
    using namespace std::chrono_literals;
    bool holding = false;
    bool release_stream = false;
    Sink blocked;
    blocked.wait_for_consumer = [&]() -> QCoro::Task<void> {
        holding = true;
        while (!release_stream)
            co_await QCoro::sleepFor(5ms);
    };
    auto stream = invoke(third_id, true, &blocked);
    for (int i = 0; i < 200 && !holding && !stream.isReady(); ++i)
        co_await QCoro::sleepFor(5ms);
    if (!holding) {
        release_stream = true;
        co_await stream;
        throw std::runtime_error{"The fixture did not hold an active residency pin."};
    }
    const auto release_on_error = qScopeGuard([&] { release_stream = true; });
    std::stop_source cancellation;
    auto queued = models->setLocalModelLoaded(first_id, true, cancellation.get_token());
    while (models->localModelState(first_id) != u"queued" && !queued.isReady())
        co_await QCoro::sleepFor(5ms);
    auto late_hit = models->setLocalModelLoaded(third_id, true);
    co_await QCoro::sleepFor(30ms);
    const bool waited = !late_hit.isReady();
    cancellation.request_stop();
    bool canceled = false;
    try {
        co_await queued;
    } catch (const std::exception &) {
        canceled = true;
    }
    co_await late_hit;
    release_stream = true;
    co_await stream;
    expect(waited && canceled, "Conflicting residency admission did not observe FIFO ordering or cancellation.");

    co_await models->setLocalModelLoaded(third_id, false);
    expect(models->localModelState(third_id) == u"unloaded", "Manual unload left the model resident.");
}

QCoro::Task<void> check_inference(QString path)
{
    expect(co_await storage::initialize_database(path), "Cannot initialize inference fixture database.");
    Fixture server;
    IEventSource source;
    auto models = make_model_service(path, source);
    ProviderConfig draft;
    draft.type = QStringLiteral("openai-compatible");
    draft.deployment = ProviderConfig::Deployment::LocalServer;
    draft.name = QStringLiteral("Private LAN");
    draft.endpoint = server.endpoint();
    draft.defaults.temperature = 0.3;
    ModelConfig first;
    first.manual = true;
    first.id.model = QStringLiteral("Variant");
    const auto provider = co_await models->addProviderWithModel(draft, {}, first);
    first.id.provider = provider;
    auto second = first;
    second.id.model = QStringLiteral("variant");
    second.defaults.temperature = 0.4;
    co_await models->addModel(second);

    execution::Registry registry;
    inference::Accounting accounting(path);
    std::ostringstream private_trace;
    logfault::StreamHandler trace_handler{private_trace, logfault::LogLevel::TRACE};
    const auto trace_path = path + QStringLiteral(".trace");
    std::ofstream trace_file{QFile::encodeName(trace_path).constData()};
    expect(trace_file.good(), "Cannot open the fixture's private log file.");
    logfault::StreamHandler trace_file_handler{trace_file, logfault::LogLevel::TRACE};
    bool trace_private = false;
    bool trace_to_file = false;
    const inference::SessionLog session_log{&trace_handler, [&] { return trace_private; },
        &trace_file_handler, [&] { return trace_to_file; }};
    const auto read_file_trace = [&] {
        trace_file.flush();
        QFile log{trace_path};
        expect(log.open(QIODevice::ReadOnly), "Cannot read the fixture's private log file.");
        return log.readAll();
    };
    InferenceId allowed_tool_invocation;
    ExecutionId allowed_tool_execution;
    auto service = inference::make_service(path, registry, accounting, session_log,
        [&](ExecutionId execution, InferenceId invocation, const auto &definitions) {
            return execution == allowed_tool_execution && invocation == allowed_tool_invocation &&
                definitions.size() == 1 && definitions.front().name == "lookup";
        });
    execution::Policy policy;
    policy.models = {first.id, second.id};
    policy.storage = StoragePolicy::Persistent;
    policy.budget.attempts = 4;
    policy.budget.output_tokens = 80;
    policy.task_defaults.temperature = 0.6;
    policy.conversation_defaults.temperature = 0.7;
    const auto execution = registry.registerExecution(policy);
    ExecutionContext context{execution, {}, {}};

    Sink sink;
    const QByteArray complete = R"({"model":"variant","choices":[{"index":0,"message":{"role":"assistant","content":"answer"},"finish_reason":"stop"}],"usage":{"prompt_tokens":12,"completion_tokens":3,"prompt_tokens_details":{"cached_tokens":0},"cost":{"amount":"0.00100000000000000001","currency":"USD"}},"timings":{"prompt_ms":12.7,"predicted_ms":14.1,"predicted_per_second":10.25}})";
    server.on_request = [&](QTcpSocket &socket) { send(socket, complete, false); };
    const auto first_attempt = next_id();
    auto request = make_request(second.id, false);
    request.options.top_p = 0.8;
    const auto result = co_await service->infer(first_attempt, request, sink, context);
    expect(result.finish_reason == InferenceResult::FinishReason::Completed &&
           std::get<TextContent>(result.content.at(0)).text == QStringLiteral("answer") &&
           result.statistics.usage.total_tokens == 15 && result.statistics.usage.cachedTokens == 0 &&
           result.statistics.generation_time == 14ms && result.statistics.time_to_first_token &&
           result.statistics.elapsed >= result.statistics.time_to_first_token,
           "Non-streaming content or normalized statistics were incorrect.");
    expect(server.requests == 1 && server.request_headers.startsWith("POST /prefix/v1/chat/completions ") &&
           !server.request_headers.toLower().contains("authorization:") &&
           server.request.value("model").toString() == second.id.model && server.request.value("temperature").toDouble() == 0.7 &&
           server.request.value("top_p").toDouble() == 0.8 && server.request.value("max_tokens").toInt() == 20,
           "Request did not respect model identity, config, budget or optional authentication.");
    expect(co_await rejected(*service, context, request, sink, first_attempt), "Duplicate invocation was replayed.");

    draft.id = provider;
    const CredentialUpdate credential{CredentialUpdate::Action::Replace, QStringLiteral("fixture-key")};
    co_await models->updateProvider(draft, credential);
    sink.slow = true;
    sink.seen.clear();
    const QByteArray stream =
        "data: {\"model\":\"Variant\",\"choices\":[{\"delta\":{\"reasoning_content\":\"think\"}}],\"usage\":{\"prompt_tokens\":8}}\r\n\r\n"
        "data: {\"model\":\"Variant\",\"choices\":[{\"delta\":{\"content\":\"win\"},\"finish_reason\":\"length\"}]}\n\n"
        "data: {\"choices\":[],\"usage\":{\"completion_tokens\":2,\"completion_tokens_details\":{\"reasoning_tokens\":1},\"cost\":{\"amount\":\"0.009\",\"currency\":\"USD\"}}}\n\n"
        "data: [DONE]\n\n";
    server.on_request = [&](QTcpSocket &socket) { send(socket, stream, true); };
    const auto streamed = co_await service->infer(next_id(), make_request(first.id, true), sink, context);
    expect(server.requests == 2 && server.request_headers.toLower().contains("authorization: bearer fixture-key") &&
           server.request.value("model").toString() == first.id.model &&
           server.request.value("stream_options").toObject().value("include_usage").toBool() &&
           streamed.content.size() == 2 && std::holds_alternative<ReasoningContent>(streamed.content[0]) &&
           std::holds_alternative<TextContent>(streamed.content[1]) &&
           streamed.finish_reason == InferenceResult::FinishReason::OutputLimit &&
           streamed.statistics.usage.total_tokens == 10 && streamed.statistics.usage.reasoning_tokens == 1,
           "Streaming, backpressure, API key or cumulative usage were incorrect.");

    // A fully framed upstream statistics event must count even when the reply
    // disconnects before [DONE] and before its advertised Content-Length.
    const QByteArray usage = "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":0}}\n\n";
    server.on_request = [&](QTcpSocket &socket) { send(socket, usage, true, true); };
    expect(co_await rejected(*service, context, make_request(first.id, true), sink),
           "Premature disconnect completed a stream.");
    const auto sums = co_await accounting.persistentCostCoverage();
    expect(sums.invocations == 3 && sums.reported == 2 && sums.totals.value("USD") == QStringLiteral("0.01000000000000000001"),
           "Exact cost or failed-attempt coverage was incorrect.");

    // Deadline while waiting for bytes. No result or statistics were reported.
    server.on_request = [](QTcpSocket &) {};
    auto short_context = context;
    short_context.deadline = std::chrono::steady_clock::now() + 200ms;
    expect(co_await rejected(*service, short_context, make_request(first.id, true), sink),
           "The absolute deadline did not abort a waiting reply.");
    expect((co_await accounting.persistentCostCoverage()).invocations == 4, "Deadline was not accounted for.");
    expect(co_await rejected(*service, context, make_request(first.id, false), sink) && server.requests == 4,
           "Exhaustion of execution budgets did not prevent dispatch.");

    policy.storage = StoragePolicy::MemoryOnly;
    const auto memory = registry.registerExecution(policy);
    std::stop_source cancellation;
    ExecutionContext private_context{memory, cancellation.get_token(), {}};
    server.on_request = [&](QTcpSocket &socket) {
        socket.write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                     "Content-Length: 900\r\n\r\n" + usage);
        socket.flush();
    };
    sink.on_event = [&](const InferenceEvent &event) {
        if (std::holds_alternative<InferenceStatistics>(event.payload))
            QTimer::singleShot(10, &server.server, [&] { registry.cancel(memory); });
    };
    expect(co_await rejected(*service, private_context, make_request(first.id, true), sink), "Registry cancellation did not interrupt the reply.");
    expect(accounting.recentVolatile().size() == 1 && accounting.recentVolatile().back().outcome == Outcome::Cancelled &&
           accounting.recentVolatile().back().statistics.usage.inputTokens == 0 &&
           !accounting.recentVolatile().back().statistics.usage.outputTokens &&
           (co_await accounting.persistentCostCoverage()).invocations == 4,
           "A cancelled private invocation lost usage, confused unknown with zero, or reached SQLite.");
    expect(co_await rejected(*service, private_context, make_request(first.id, true), sink) && server.requests == 5,
           "Inactive execution was granted authority.");
    registry.retire(memory);
    expect(co_await rejected(*service, private_context, make_request(first.id, true), sink),
           "Retired execution was granted authority.");

    policy.storage = StoragePolicy::Temporary;
    const auto temporary = registry.registerExecution(policy);
    const ExecutionContext temporary_context{temporary, {}, {}};
    draft.deployment = ProviderConfig::Deployment::RemoteServer;
    co_await models->updateProvider(draft, {});
    expect(co_await rejected(*service, temporary_context, make_request(first.id, true), sink) && server.requests == 5,
           "An external deployment was trusted because its address was loopback.");

    draft.deployment = ProviderConfig::Deployment::LocalServer;
    Fixture moved;
    draft.endpoint = moved.endpoint();
    draft.options.insert("chat_path", "/api/chat");
    co_await models->updateProvider(draft, {});
    sink.on_event = {};
    moved.on_request = [&](QTcpSocket &socket) { send(socket, complete, false); };
    co_await service->infer(next_id(), make_request(second.id, false), sink, temporary_context);
    expect(server.requests == 5 && moved.requests == 1 && moved.request_headers.startsWith("POST /prefix/api/chat ") &&
           accounting.recentVolatile().size() == 2,
           "A changed provider endpoint was not revalidated or temporary accounting was lost.");
    // A redirect to a reachable local server must still fail without sending
    // the encoded prompt or scoped credentials to the Location.
    moved.on_request = [&](QTcpSocket &socket) {
        socket.write("HTTP/1.1 307 Temporary Redirect\r\nConnection: close\r\n"
                     "Content-Length: 0\r\nLocation: " + server.endpoint().toEncoded() + "\r\n\r\n");
        socket.disconnectFromHost();
    };
    expect(co_await rejected(*service, temporary_context, make_request(second.id, false), sink) &&
           moved.requests == 2 && server.requests == 5,
           "The transport accepted or followed a redirect.");

    auto protected_request = make_request(second.id, false);
    protected_request.options.extensions.insert("model", "different-model");
    expect(co_await rejected(*service, temporary_context, protected_request, sink) && moved.requests == 2,
           "A raw extension could change routing or reach the transport.");

    // A valid fragmented tool call is returned as typed content. Invalid input
    // parts and a truncated call cannot become completed calls.
    auto tool_request = make_request(second.id, true);
    tool_request.tools.push_back({QStringLiteral("lookup"), {}, QJsonObject{{"type", "object"}}});
    const QByteArray tool_header =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"function\":{\"name\":\"lookup\",\"arguments\":\"{\"}}]}}]}\n\n";
    const QByteArray tool_finish =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    moved.on_request = [&](QTcpSocket &socket) { send(socket, tool_header + tool_finish, true); };
    expect(co_await rejected(*service, temporary_context, tool_request, sink),
           "Unadvertised tools reached the inference transport.");
    allowed_tool_execution = temporary_context.id;
    allowed_tool_invocation = next_id();
    const auto tools = co_await service->infer(allowed_tool_invocation, tool_request, sink, temporary_context);
    expect(tools.finish_reason == InferenceResult::FinishReason::ToolCalls &&
           tools.content.size() == 1 && std::get<ToolCallContent>(tools.content.front()).callId == QStringLiteral("call_1"),
           "A complete fragmented tool call was not reconstructed.");
    moved.on_request = [&](QTcpSocket &socket) { send(socket, tool_header + "data: [DONE]\n\n", true); };
    sink.seen.clear();
    allowed_tool_invocation = next_id();
    expect(co_await rejected(*service, temporary_context, tool_request, sink, allowed_tool_invocation) &&
           std::ranges::none_of(sink.seen, [](const InferenceEvent &event) {
               const auto *content = std::get_if<Content>(&event.payload);
               return content && std::holds_alternative<ToolCallContent>(*content);
           }), "An unfinished tool call was published as complete.");

    expect(private_trace.str().empty(), "Private inference content was traced without opt-in.");
    trace_private = true;
    auto bounded_policy = policy;
    bounded_policy.storage = StoragePolicy::MemoryOnly;
    bounded_policy.budget.duration = std::nullopt;
    bounded_policy.chat_context_tokens = 128;
    const auto bounded = registry.registerExecution(bounded_policy);
    auto bounded_request = make_request(first.id, true);
    bounded_request.messages.insert(bounded_request.messages.begin(), {
        {{}, Message::Role::System, {TextContent{QStringLiteral("root prompt")}}},
        {{}, Message::Role::User, {TextContent{QString(500, u'o')}}},
        {{}, Message::Role::Assistant, {TextContent{QStringLiteral("old answer")}}},
        {{}, Message::Role::User, {TextContent{QStringLiteral("recent user")}}},
        {{}, Message::Role::Assistant, {TextContent{QStringLiteral("recent answer")}}}
    });
    moved.on_request = [&](QTcpSocket &socket) { send(socket, stream, true); };
    const ExecutionContext bounded_context{bounded, {}, {}};
    auto strict = bounded_request;
    strict.preserve_context = true;
    const auto requests_before_preview = moved.requests;
    const auto usage_preview = co_await service->previewContext(strict, bounded_context);
    expect(usage_preview.estimated && usage_preview.capacity == 128 && usage_preview.overflows() &&
           usage_preview.free() == 0 && usage_preview.usable() == 0 && moved.requests == requests_before_preview,
        "The context meter ignored overflowing history or dispatched a request.");
    expect(co_await rejected(*service, bounded_context, strict, sink) && moved.requests == requests_before_preview,
        "A chat request silently trimmed overflowing history or reached the endpoint.");
    co_await service->infer(next_id(), bounded_request, sink, bounded_context);
    const auto traced = private_trace.str();
    expect(traced.find("outbound JSON") != std::string::npos && traced.find("root prompt") != std::string::npos &&
        traced.find("recent answer") != std::string::npos && traced.find("old answer") == std::string::npos &&
        traced.find("reasoning [offset 0]: [\"think\"]") != std::string::npos &&
        traced.find("fixture-key") == std::string::npos,
        "The context budget or private inference trace did not match the authorized outbound request.");
    expect(read_file_trace().isEmpty(), "In-app private tracing also wrote to disk.");
    trace_private = false;
    trace_to_file = true;
    co_await service->infer(next_id(), bounded_request, sink, bounded_context);
    expect(private_trace.str() == traced, "File opt-in also enabled in-app private tracing.");
    session_log.write(logfault::LogLevel::DEBUGGING, QStringLiteral("Fixture completion summary"));
    const auto traced_file = read_file_trace();
    expect(traced_file.contains("outbound JSON") && traced_file.contains("root prompt") &&
        traced_file.contains("reasoning [offset 0]: [\"think\"]") &&
        traced_file.contains("Fixture completion summary") && !traced_file.contains("fixture-key"),
        "File opt-in did not record private diagnostics or included credentials.");
    trace_to_file = false;
    co_await service->infer(next_id(), bounded_request, sink, bounded_context);
    expect(read_file_trace() == traced_file, "Turning off private file logging did not stop new entries.");
    registry.retire(bounded);

    // Inactivity is enforced separately from the invocation deadline.
    policy.budget.duration = std::nullopt;
    policy.budget.inactivity = 40ms;
    const auto idle = registry.registerExecution(policy);
    const ExecutionContext idle_context{idle, {}, {}};
    moved.on_request = [](QTcpSocket &) {};
    const auto idle_started = std::chrono::steady_clock::now();
    expect(co_await rejected(*service, idle_context, make_request(first.id, true), sink) &&
           std::chrono::steady_clock::now() - idle_started < 2s,
           "An inactivity timeout was not enforced independently of the execution deadline.");
    registry.retire(idle);

    // A caller stop token can narrow its execution. Terminal accounting awaits
    // SQLite even after the invocation's token has fired.
    policy.storage = StoragePolicy::Persistent;
    policy.budget.inactivity = 60s;
    const auto stopped = registry.registerExecution(policy);
    std::stop_source caller_stop;
    const ExecutionContext stopped_context{stopped, caller_stop.get_token(), {}};
    moved.on_request = [](QTcpSocket &socket) {
        socket.write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: 900\r\n\r\n"
                     "data: {\"choices\":[],\"usage\":{\"cost\":{\"amount\":\"0\",\"currency\":\"EUR\"}}}\n\n");
        socket.flush();
    };
    sink.on_event = [&](const InferenceEvent &event) {
        if (std::holds_alternative<InferenceStatistics>(event.payload))
            QTimer::singleShot(10, &moved.server, [&] { caller_stop.request_stop(); });
    };
    expect(co_await rejected(*service, stopped_context, make_request(first.id, true), sink),
           "Caller cancellation did not abort inference.");
    const auto after_stop = co_await accounting.persistentCostCoverage();
    expect(after_stop.invocations == 5 && after_stop.reported == 3 &&
           after_stop.totals.value("EUR") == QStringLiteral("0") && after_stop.totals.value("USD") == sums.totals.value("USD"),
           "Cancelled persistent inference was not saved or reported zero lost its currency.");
    registry.retire(stopped);

    co_await models->removeProvider(provider);
    expect((co_await accounting.persistentCostCoverage()).invocations == 5,
           "Deleting a provider also deleted its historical accounting.");
    registry.retire(temporary);
    registry.retire(execution);
}

// A deterministic Brave stand-in for the normal native search entry point.
class RestrictedSearchFixture final : public IToolProvider {
public:
    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext) override
    {
        co_return std::vector<ToolDescriptor>{{{"native.web", "search"}, "Fake Brave search",
            {{"type", "object"}, {"additionalProperties", false}, {"required", QJsonArray{"query"}},
             {"properties", QJsonObject{{"query", QJsonObject{{"type", "string"}, {"maxLength", 512}}}}}}, "fixture",
             quint32(ToolEffect::NetworkAccess)}};
    }

    QCoro::Task<ToolTarget> prepareTarget(const ToolId &, const QJsonObject &args, ExecutionContext) const override
    {
        co_return ToolTarget{"https://example.test", args.value("query").toString()};
    }

    QCoro::Task<ToolResult> invoke(ToolId, QString, ToolTarget, ToolInvocation invocation, ExecutionContext) override
    {
        ++calls;
        co_return ToolResult{{invocation.call.callId, {StructuredContent{QJsonObject{
            {"title", "RESTRICTED_SEARCH_SNIPPET"}, {"url", "https://example.test/restricted"}}}}, false,
            {ContentRetention::ExecutionOnly, {"brave"}}}, ToolResult::Status::Completed};
    }

    int calls = 0;
};

QCoro::Task<void> check_restricted_checkpoint(const QString &path)
{
    expect(co_await storage::initialize_database(path), "Cannot initialize restricted checkpoint fixture.");
    chat::History history{path};
    const ConversationId id{QUuid::createUuid()};
    const MessageId reply_id{QUuid::createUuid()};
    IEventSource source;
    const auto assistants = assistant::make_service(path, source, nullptr, {});
    const auto definition = co_await assistants->resolve();
    const ConversationSummary summary{id, {.title = "Checkpoint fixture", .assistant = definition.definition.id}};
    ConversationExecution state{.id = {QUuid::createUuid()}, .reply = reply_id};
    const Message message{{QUuid::createUuid()}, Message::Role::User, {TextContent{"Visible prompt"}}};
    co_await history.create(summary);
    co_await history.begin(summary, 0, message, state);
    ToolExchange exchange{{"kept-correlation-only-in-memory", "native_web__search", {{"query", "RESTRICTED_QUERY"}}},
        {{QStringLiteral("kept-correlation-only-in-memory"), {TextContent{"RESTRICTED_SNIPPET"}}, false,
            {ContentRetention::ExecutionOnly, {"brave"}}}, ToolResult::Status::Completed, {}, ToolId{"native.web", "search"}}};
    state.tool_rounds.push_back({{ReasoningContent{"RESTRICTED_REASON"}, TextContent{"RESTRICTED_ASSISTANT"}}, {exchange}});
    co_await history.checkpointRounds(id, 0, state);
    const auto row = co_await storage::database_task(path, "inspect test checkpoint", storage::Access::Read,
        [](storage::Database &db) {
            auto row = db.prepare("SELECT tool_rounds FROM conversation_turns");
            return row.next() ? row.text(0) : QString{};
        });
    const auto recovered = co_await history.load(id);
    expect(row.contains("brave") && !row.contains("RESTRICTED_") && !row.contains("kept-correlation") &&
        recovered.executions.front().tool_rounds.empty() && recovered.executions.front().retention_markers.size() == 1 &&
        recovered.executions.front().outcome == Outcome::Failed,
        "An interrupted checkpoint retained restricted content or restored an incomplete exchange.");
}

void check_retention_matrix()
{
    for (const auto storage : {StoragePolicy::Persistent, StoragePolicy::Temporary, StoragePolicy::MemoryOnly}) {
        using Retention = ContentRetention;
        expect(effectiveRetention(Retention::PersistentAllowed, storage) ==
            (storage == StoragePolicy::Persistent ? Retention::PersistentAllowed : Retention::SessionOnly) &&
            effectiveRetention(Retention::SessionOnly, storage) == Retention::SessionOnly &&
            effectiveRetention(Retention::ExecutionOnly, storage) == Retention::ExecutionOnly,
            "The content retention and storage policy intersection was incorrect.");
    }
    ContentPolicy joined{ContentRetention::SessionOnly, {"one"}};
    joined.restrictWith({ContentRetention::ExecutionOnly, {"two"}});
    joined.restrictWith({ContentRetention::PersistentAllowed, {"one"}});
    expect(joined.retention == ContentRetention::ExecutionOnly && joined.providers == QStringList{"one", "two"},
        "Combining provenance weakened content retention.");
}

QCoro::Task<void> check_composer(QString path)
{
    expect(co_await storage::initialize_database(path), "Cannot initialize composer fixture database.");
    Fixture server;
    IEventSource source;
    auto models = make_model_service(path, source);
    ModelConfig config;
    config.manual = true;
    config.id.model = QStringLiteral("Effort model");
    config.overrides.context_tokens = 32768;
    OperationDescriptor generation;
    generation.parameters = {
        {QStringLiteral("temperature"), QStringLiteral("Temperature"), {}, QJsonObject{
            {"minimum", 0}, {"maximum", 2}, {"multipleOf", 0.1}},
            {}, InferenceParameter::Temperature, Support::Supported},
        {QStringLiteral("reasoning_effort"), QStringLiteral("Reasoning effort"), {},
            QJsonObject{{"enum", QJsonArray{"low", "high"}}},
            {}, InferenceParameter::ReasoningEffort, Support::Supported}
    };
    config.overrides.operations = std::vector{generation};
    ProviderConfig provider;
    provider.type = QStringLiteral("openai-compatible");
    provider.deployment = ProviderConfig::Deployment::LocalServer;
    provider.name = QStringLiteral("Composer fixture");
    provider.endpoint = server.endpoint();
    provider.discovery_enabled = false;
    provider.defaults.temperature = 0.3;
    config.id.provider = co_await models->addProviderWithModel(provider, {}, config);
    auto unsupported = config;
    unsupported.id.model = QStringLiteral("Other model");
    unsupported.overrides.operations = std::vector{OperationDescriptor{}};
    co_await models->addModel(unsupported);

    execution::Registry registry;
    inference::Accounting accounting(path);
    auto inference = inference::make_service(path, registry, accounting);
    auto chats = chat::make_service(*inference, registry, source, {}, {}, path, {}, models.get());
    co_await chats->restore();
    ConversationOptions options;
    options.model = config.id;
    options.prompt_mode = PromptMode::Replace;
    options.enabled_tools = 0;
    const auto id = co_await chats->create(options);
    const auto meter = co_await chats->composer(id, QString(12276, QChar(0x754c)), {});
    expect(meter.usage.capacity == 32768 && meter.usage.estimated && meter.usage.occupied == 12288 &&
        meter.usage.free() == 20480 && meter.usage.usable() == 16384 && meter.usage.reserved == 4096 &&
        meter.parameters.size() == 2 && meter.inherited.value("temperature").toDouble() == 0.3 &&
        meter.available_tools == 0 && server.requests == 0, "Composer occupancy, inherited values, or offline counting is incorrect.");

    co_await chats->setParameter(id, QStringLiteral("temperature"), QJsonValue(0.7), {});
    co_await chats->setParameter(id, QStringLiteral("reasoning_effort"), QJsonValue(QStringLiteral("high")), {});
    bool invalid = false;
    try {
        co_await chats->setParameter(id, QStringLiteral("reasoning_effort"), QJsonValue(QStringLiteral("medium")), {});
    } catch (const std::invalid_argument &) {
        invalid = true;
    }
    expect(invalid, "The composer accepted an effort the model does not offer.");
    unsigned finished = 0;
    QObject observer;
    QObject::connect(&source, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        if (std::holds_alternative<BackendEvent::ExecutionFinished>(event.payload))
            ++finished;
    });
    const auto submit = [&](unsigned count) -> QCoro::Task<Conversation> {
        SubmitMessage message{{TextContent{QStringLiteral("Fixture draft")}}};
        co_await chats->submit(id, std::move(message));
        QTimer timer;
        timer.setSingleShot(true);
        for (auto n = 0; finished < count && n < 100; ++n) {
            timer.start(5ms);
            co_await qCoro(timer).waitForTimeout();
        }
        expect(finished == count, "Composer fixture did not finish its turn.");
        co_return co_await chats->get(id);
    };
    server.on_request = [&](QTcpSocket &socket) {
        send(socket, "data: {\"choices\":[{\"delta\":{\"content\":\"Answer\"},\"finish_reason\":\"stop\"}],"
            "\"usage\":{\"prompt_tokens\":12,\"completion_tokens\":0},\"cost\":{\"currency\":\"EUR\",\"amount\":\"0\"}}\n\ndata: [DONE]\n\n", true);
    };
    auto initial = co_await submit(1);
    expect(initial.executions.back().outcome == Outcome::Completed &&
        server.request.value("temperature").toDouble() == 0.7 && server.request.value("reasoning_effort") == "high",
        "Supported composer parameters did not reach the endpoint.");
    co_await chats->setParameter(id, QStringLiteral("temperature"), QJsonValue(), {});
    const auto reset = co_await chats->composer(id, {}, {});
    expect(!reset.overrides.contains("temperature") && reset.inherited.value("temperature").toDouble() == 0.3 &&
        reset.overrides.value("reasoning_effort") == "high", "Resetting temperature changed inherited values or effort.");
    options = initial.summary.options;
    options.model = unsupported.id;
    options.defaults.temperature.reset();
    co_await chats->update(id, options);
    const auto second = co_await submit(2);
    expect(second.executions.back().outcome == Outcome::Completed && !server.request.contains("reasoning_effort") &&
        server.request.value("temperature").toDouble() == 0.3, "Switching models forwarded stale effort.");
    co_await chats->setParameter(id, {}, QJsonValue(), {});
    expect(!(co_await chats->get(id)).summary.options.defaults.reasoning,
        "Reset all did not remove the chat's effort override.");
    const auto info = co_await chats->answerInfo(id, initial.executions.front().reply);
    expect(info.model == config.id && info.interaction.invocations == 1 && info.interaction.output == 0 &&
        info.interaction.reported_output == 1 && info.interaction.costs.value("EUR") == "0" &&
        info.conversation.invocations == 2 && info.conversation.input == 24,
        "Older answer usage lost reported zeroes, cost, identity, or conversation coverage.");
    co_await chats->deleteAnswer(id, initial.executions.front().reply);
    const auto remaining = co_await chats->answerInfo(id, second.executions.back().reply);
    expect(remaining.conversation.invocations == 2, "Deletion rewrote the conversation usage totals.");
    const ConversationId private_chat{QUuid::createUuid()};
    const ExecutionId old_interaction{QUuid::createUuid()};
    const ExecutionId current_interaction{QUuid::createUuid()};
    const auto record = [&](ExecutionId interaction, execution::Purpose purpose, const QString &currency) {
        inference::Attempt attempt{next_id(), interaction, config.id, purpose, private_chat, 1, Outcome::Completed};
        attempt.statistics.usage.inputTokens = 1;
        attempt.statistics.cost = InferenceCost{currency, QStringLiteral("0.001")};
        return accounting.record(std::move(attempt), StoragePolicy::MemoryOnly);
    };
    co_await record(old_interaction, execution::Purpose::Chat, QStringLiteral("USD"));
    for (int i = 0; i < 513; ++i)
        co_await record(current_interaction, execution::Purpose::Helper, QStringLiteral("EUR"));
    const auto private_usage = co_await accounting.conversationUsage(private_chat, old_interaction, StoragePolicy::MemoryOnly);
    expect(accounting.recentVolatile().size() == 512 && private_usage.interaction.invocations == 1 &&
        private_usage.conversation.invocations == 514 && private_usage.conversation.input == 514 &&
        private_usage.conversation.costs.value("EUR") == "0.513" && private_usage.conversation.costs.value("USD") == "0.001",
        "Bounded accounting lost an older interaction, mixed currencies, or rewrote conversation totals.");
    accounting.forgetInteraction(old_interaction);
    const auto deleted_usage = co_await accounting.conversationUsage(private_chat, old_interaction, StoragePolicy::MemoryOnly);
    expect(deleted_usage.interaction.invocations == 0 && deleted_usage.conversation.invocations == 514,
        "An expired session answer changed actual conversation usage.");
    accounting.forgetInteraction(current_interaction);
    accounting.forgetConversation(private_chat);
    expect((co_await accounting.conversationUsage(private_chat, current_interaction, StoragePolicy::MemoryOnly))
               .conversation.invocations == 0 && accounting.recentVolatile().empty(),
        "Ending a private session kept its accounting data.");
    co_await chats->shutdown();
}

QCoro::Task<void> check_agent_chat(QString path, bool restricted = false,
                                   StoragePolicy chat_storage = StoragePolicy::Persistent, Outcome terminal = Outcome::Completed,
                                   bool revoke_before_approval = false, bool workflow = false)
{
    expect(co_await storage::initialize_database(path), "Cannot initialize the agent fixture database.");
    Fixture server;
    IEventSource source;
    auto models = make_model_service(path, source);
    ModelConfig config;
    config.manual = true;
    config.id.model = QStringLiteral("Agent fixture");
    config.overrides.generation_features = std::vector<OperationDescriptor::FeatureSupport>{
        {OperationDescriptor::Feature::ToolCalling, Support::Supported}};
    ProviderConfig provider;
    provider.type = QStringLiteral("openai-compatible");
    provider.deployment = ProviderConfig::Deployment::LocalServer;
    provider.name = QStringLiteral("Agent fixture");
    provider.endpoint = server.endpoint();
    provider.discovery_enabled = false;
    config.id.provider = co_await models->addProviderWithModel(provider, {}, config);

    execution::Registry registry;
    inference::Accounting accounting(path);
    tools::Approvals approvals{source};
    tools::Gateway gateway{registry, approvals};
    const auto fixture = std::make_shared<RestrictedSearchFixture>();
    if (restricted)
        gateway.addProvider("native.web", fixture);
    else
        gateway.addProvider("native.math", tools::calculator());
    std::ostringstream private_logs;
    logfault::StreamHandler handler{private_logs, logfault::LogLevel::TRACE};
    const inference::SessionLog log{&handler, [] { return true; }, &handler, [] { return true; }};
    const auto inference = inference::make_service(path, registry, accounting, log,
        [&gateway](auto execution, auto invocation, const auto &definitions) {
            return gateway.matches(execution, invocation, definitions);
        });
    const auto make_chat = [&] {
        return chat::make_service(*inference, registry, source, {}, {}, path, {}, models.get(), &gateway);
    };
    auto chat = make_chat();
    co_await chat->restore();
    ConversationOptions options;
    options.model = config.id;
    options.storage = chat_storage;
    options.context_tokens = 4096;
    if (workflow)
        options.workflow_instructions = QStringLiteral("Use the configured calculation tool. Keep {{literal}} intact.");
    const auto id = co_await chat->create(options);
    expect((co_await chat->get(id)).summary.options.enabled_tools == safe_chat_tools,
        "A new chat inherited unsafe tool permissions.");
    const auto independent = co_await chat->create({.title = "Independent tool permissions", .storage = chat_storage});
    if (restricted)
        co_await chat->setTools(id, safe_chat_tools | WebSearch, WebSearch);
    auto independent_options = (co_await chat->get(independent)).summary.options;
    independent_options.enabled_tools = all_chat_tools;
    independent_options.model = config.id;
    co_await chat->update(independent, independent_options);
    expect((co_await chat->get(independent)).summary.options.enabled_tools == safe_chat_tools,
        "An opt-in leaked into another chat or a model selection widened its permissions.");
    co_await chat->remove(independent);

    if (!workflow) {
        options.prompt_mode = PromptMode::Extend;
        options.root_prompt = QStringLiteral("Use the configured calculation tool.");
    }
    const auto preview = co_await chat->preview(id, options);
    expect(preview.text.contains(restricted ? "native_web__search" : "native_math__calculate") &&
           (workflow || preview.text.endsWith(options.root_prompt)) && server.requests == 0,
           "Prompt preview omitted the authorized catalog or performed inference.");
    co_await chat->update(id, options);

    QString root;
    bool correct_followup = false;
    bool surviving_history = false;
    bool exact_first_workflow_input = false;
    bool isolated_workflow_input = false;
    server.on_request = [&](QTcpSocket &socket) {
        const auto messages = server.request.value("messages").toArray();
        const auto system = messages.first().toObject().value("content").toString();
        if (server.requests == 1) {
            root = system;
            if (workflow)
                exact_first_workflow_input = messages.size() == 2 &&
                    messages.at(1).toObject().value("content").toString() ==
                    "Workflow instructions:\nUse the configured calculation tool. Keep {{literal}} intact.\n\nInput data:\nWhat is 2 + 3?";
            const QJsonObject function{{"name", restricted ? "native_web__search" : "native_math__calculate"},
                {"arguments", restricted ? R"({"query":"fixture"})" : R"({"expression":"2+3"})"}};
            const QJsonArray calls{QJsonObject{{"index", 0}, {"id", "calc"}, {"function", function}}};
            const QJsonArray choices{QJsonObject{{"delta", QJsonObject{{"tool_calls", calls}}}, {"finish_reason", "tool_calls"}}};
            send(socket, QByteArray("data: ") + QJsonDocument(QJsonObject{{"choices", choices}}).toJson(QJsonDocument::Compact) +
                "\n\ndata: [DONE]\n\n", true);
            return;
        }
        const auto tool = messages.size() > 3 ? messages.at(3).toObject() : QJsonObject{};
        const bool content = tool.value("role") == QStringLiteral("tool") &&
            tool.value("tool_call_id") == QStringLiteral("calc") &&
            (restricted ? tool.value("content").toString().contains("RESTRICTED_SEARCH_SNIPPET")
                        : QJsonDocument::fromJson(tool.value("content").toString().toUtf8()).object().value("value").toInt() == 5);
        if (server.requests == 2)
            correct_followup = root == system && messages.size() == 4 && content;
        if (server.requests == 3) {
            if (workflow) {
                isolated_workflow_input = messages.size() == 2 && !server.request.value("tools").toArray().isEmpty() &&
                    messages.at(1).toObject().value("content").toString() ==
                    "Workflow instructions:\nUse the configured calculation tool. Keep {{literal}} intact.\n\nInput data:\nRepeat the result.";
            } else if (restricted) {
                const auto reply = messages.size() == 4 ? messages.at(2).toObject() : QJsonObject{};
                surviving_history = messages.size() == 4 && messages.at(1).toObject().value("role") == "user" &&
                    reply.value("role") == "assistant" && reply.value("content") == "RETAINED_FINAL_ANSWER" &&
                    !reply.contains("tool_calls") && messages.at(3).toObject().value("role") == "user" &&
                    !QJsonDocument(messages).toJson(QJsonDocument::Compact).contains("RESTRICTED_");
            } else {
                surviving_history = messages.size() == 6 && content;
            }
        }
        if (restricted && server.requests == 2 && terminal != Outcome::Completed) {
            if (terminal == Outcome::Failed)
                socket.disconnectFromHost();
            return;
        }
        if (restricted && server.requests == 2) {
            send(socket, "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"RESTRICTED_REASONING\"}}]}\n\n"
                "data: {\"choices\":[{\"delta\":{\"content\":\"RETAINED_FINAL_ANSWER\"},\"finish_reason\":\"stop\"}]}\n\n"
                "data: [DONE]\n\n", true);
            return;
        }
        send(socket, "data: {\"choices\":[{\"delta\":{\"content\":\"Five.\"},\"finish_reason\":\"stop\"}]}\n\n"
                     "data: [DONE]\n\n", true);
    };
    const auto run_turn = [&](QString prompt) -> QCoro::Task<void> {
        const auto execution = co_await chat->submit(id, {{TextContent{std::move(prompt)}}, {}, {}});
        bool cancelled = false;
        QTimer poll;
        poll.setSingleShot(true);
        for (int attempt = 0; attempt < 100; ++attempt) {
            if (restricted && server.requests == 1) {
                const auto pending = co_await approvals.pending(execution);
                if (!pending.empty()) {
                    if (revoke_before_approval)
                        co_await chat->setTools(id, safe_chat_tools, WebSearch);
                    else
                        co_await approvals.resolve(pending.front().id, ApprovalDecision::Once, ApprovalScope::Specific);
                }
            }
            if (terminal == Outcome::Cancelled && server.requests == 2 && !cancelled) {
                co_await chat->cancel(execution);
                cancelled = true;
            }
            const auto snapshot = co_await chat->get(id);
            if (!snapshot.executions.empty() && snapshot.executions.back().outcome)
                co_return;
            poll.start(10ms);
            co_await qCoro(&poll, &QTimer::timeout);
        }
        throw std::runtime_error{"The agent fixture turn did not finish."};
    };
    co_await run_turn(QStringLiteral("What is 2 + 3?"));
    co_await chat->shutdown();
    if (revoke_before_approval) {
        const auto snapshot = co_await chat->get(id);
        expect(snapshot.executions.back().outcome == Outcome::Cancelled && fixture->calls == 0 &&
            snapshot.summary.options.enabled_tools == safe_chat_tools && server.requests == 1,
            "Disabling a tool allowed the pending invocation to dispatch.");
        co_return;
    }
    expect(correct_followup && server.requests == 2, "The agent did not complete the first tool round over Chat Completions.");
    if (workflow)
        expect(exact_first_workflow_input, "Workflow instructions did not reach the model literally with the current input.");
    if (restricted) {
        const auto check_result = [&] (const Conversation &snapshot) {
            const auto &execution = snapshot.executions.front();
            const auto &reply = snapshot.messages.at(1).content;
            const bool completed = terminal == Outcome::Completed;
            expect(execution.outcome == terminal && execution.tool_rounds.empty() &&
                execution.retention_markers.size() == (completed ? 1 : 2) &&
                execution.retention_markers.front().providers == QStringList{"brave"},
                "Restricted search rounds survived execution or their markers were missing.");
            if (completed) {
                const auto *answer = reply.size() == 1 ? std::get_if<TextContent>(&reply.front()) : nullptr;
                expect(answer && answer->text == "RETAINED_FINAL_ANSWER" && !execution.retention_markers.front().derived_answer,
                    "The final answer was lost or restricted reasoning was retained.");
            } else {
                expect(reply.empty() && execution.retention_markers.back().derived_answer,
                    "Restricted partial output survived a failed or cancelled execution.");
            }
        };
        check_result(co_await chat->get(id));
        if (chat_storage == StoragePolicy::Persistent) {
            chat = make_chat();
            co_await chat->restore();
            check_result(co_await chat->get(id));
            expect(server.requests == 2 && fixture->calls == 1, "Restoring the chat replayed the search.");
            if (terminal == Outcome::Completed) {
                co_await run_turn(QStringLiteral("Next turn."));
                co_await chat->shutdown();
                expect(surviving_history && fixture->calls == 1, "Restored context lost the answer or included a restricted exchange.");
            }
        }
        expect(private_logs.str().find("RESTRICTED_") == std::string::npos, "Restricted content entered private diagnostics.");
        co_return;
    }
    chat = make_chat();
    co_await chat->restore();
    const auto stored = co_await chat->get(id);
    const auto &rounds = stored.executions.front().tool_rounds;
    expect(rounds.size() == 1 && rounds.front().exchanges.front().result.tool == ToolId{"native.math", "calculate"} &&
           rounds.front().exchanges.front().call.callId == "calc", "Tool exchange lost canonical identity on reopen.");
    co_await run_turn(QStringLiteral("Repeat the result."));
    if (workflow) {
        const auto runs = co_await chat->get(id);
        expect(isolated_workflow_input && runs.executions.size() == 2 &&
            runs.summary.options.workflow_instructions == options.workflow_instructions,
            "Workflow instructions were expanded, or earlier runs entered the next request.");
        co_await chat->clearWorkflowHistory(id);
        co_await chat->shutdown();
        chat = make_chat();
        co_await chat->restore();
        const auto cleared = co_await chat->get(id);
        expect(cleared.executions.empty() && cleared.messages.empty() &&
            cleared.summary.options.workflow_instructions == options.workflow_instructions &&
            cleared.summary.options.model == options.model && cleared.summary.options.enabled_tools == options.enabled_tools,
            "Clearing saved workflow history deleted settings or failed to persist.");
        co_await chat->shutdown();
        co_return;
    }
    co_await chat->shutdown();
    expect(surviving_history && server.requests == 3, "The complete tool exchange was not available after restart.");
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QTemporaryDir directory;
    try {
        expect(directory.isValid(), "Cannot create inference fixture directory.");
        if ((argc == 3 || argc == 4) && QByteArrayView(argv[1]) == "--embedded") {
            if (QByteArrayView(argv[2]).isEmpty())
                return 77;
            QCoro::waitFor(check_embedded(directory.filePath("embedded.sqlite3"), QString::fromLocal8Bit(argv[2]),
                argc == 4 ? QString::fromLocal8Bit(argv[3]) : QString{}));
            return 0;
        }
        if (argc >= 4 && QByteArrayView(argv[1]) == "--embedded-documents") {
            QStringList parts;
            for (int i = 3; i < argc; ++i)
                parts.append(QString::fromLocal8Bit(argv[i]));
            QCoro::waitFor(check_embedded(directory.filePath("embedded.sqlite3"), QString::fromLocal8Bit(argv[2]),
                {}, std::move(parts)));
            return 0;
        }
        QCoro::waitFor(check_translation(directory.filePath(QStringLiteral("translate.sqlite3"))));
        QCoro::waitFor(check_transcript_formatting(directory.filePath(QStringLiteral("cleanup.sqlite3"))));
        QCoro::waitFor(check_inference(directory.filePath(QStringLiteral("test.sqlite3"))));
        QCoro::waitFor(check_composer(directory.filePath(QStringLiteral("composer.sqlite3"))));
        QCoro::waitFor(check_agent_chat(directory.filePath(QStringLiteral("agent.sqlite3"))));
        QCoro::waitFor(check_agent_chat(directory.filePath(QStringLiteral("workflow.sqlite3")), false,
            StoragePolicy::Persistent, Outcome::Completed, false, true));
        QCoro::waitFor(check_agent_chat(directory.filePath(QStringLiteral("private-workflow.sqlite3")), true,
            StoragePolicy::MemoryOnly, Outcome::Completed, false, true));
        check_retention_matrix();
        QCoro::waitFor(check_restricted_checkpoint(directory.filePath("checkpoint.sqlite3")));
        for (const auto storage : {StoragePolicy::Persistent, StoragePolicy::Temporary, StoragePolicy::MemoryOnly})
            QCoro::waitFor(check_agent_chat(directory.filePath(QStringLiteral("restricted-%1.sqlite3").arg(int(storage))), true, storage));
        QCoro::waitFor(check_agent_chat(directory.filePath("failed.sqlite3"), true, StoragePolicy::Persistent, Outcome::Failed));
        QCoro::waitFor(check_agent_chat(directory.filePath("cancelled.sqlite3"), true, StoragePolicy::Persistent, Outcome::Cancelled));
        QCoro::waitFor(check_agent_chat(directory.filePath("revoked.sqlite3"), true, StoragePolicy::Persistent,
            Outcome::Cancelled, true));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
