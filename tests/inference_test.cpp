#include "conversation/conversation_service.h"
#include "execution/execution_registry.h"
#include "tools/gateway.h"
#include "tools/native.h"
#include "inference/accounting.h"
#include "inference/inference_service.h"
#include "models/model_service.h"
#include "storage/database.h"

#include <qcoro/core/qcorosignal.h>
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <fstream>
#include <functional>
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
        expect(!cancellation.stop_requested(), "Consumer was called after cancellation.");
        seen.push_back(std::move(event));
        busy = false;
    }

    bool slow = false;
    bool busy = false;
    std::vector<InferenceEvent> seen;
    std::function<void(const InferenceEvent &)> on_event;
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

QCoro::Task<void> check_agent_chat(QString path)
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
    config.id.provider = co_await models->addProviderWithModel(provider, {}, config);

    execution::Registry registry;
    inference::Accounting accounting(path);
    tools::Approvals approvals{source};
    tools::Gateway gateway{registry, approvals};
    gateway.addProvider("native.math", tools::calculator());
    const auto inference = inference::make_service(path, registry, accounting, {},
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
    options.context_tokens = 4096;
    const auto id = co_await chat->create(options);
    options.prompt_mode = PromptMode::Extend;
    options.root_prompt = QStringLiteral("Use the configured calculation tool.");
    const auto preview = co_await chat->preview(id, options);
    expect(preview.text.contains("native_math__calculate") &&
           preview.text.endsWith(options.root_prompt) && server.requests == 0,
           "Prompt preview omitted the authorized catalog or performed inference.");
    co_await chat->update(id, options);

    QString root;
    bool correct_followup = false;
    bool surviving_history = false;
    server.on_request = [&](QTcpSocket &socket) {
        const auto messages = server.request.value("messages").toArray();
        const auto system = messages.first().toObject().value("content").toString();
        if (server.requests == 1) {
            root = system;
            send(socket, "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"calc\","
                         "\"function\":{\"name\":\"native_math__calculate\",\"arguments\":\"{\\\"expression\\\":\\\"2+3\\\"}\"}}]},"
                         "\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n", true);
            return;
        }
        const auto tool = messages.at(3).toObject();
        const bool content = tool.value("role") == QStringLiteral("tool") &&
            tool.value("tool_call_id") == QStringLiteral("calc") &&
            QJsonDocument::fromJson(tool.value("content").toString().toUtf8()).object().value("value").toInt() == 5;
        if (server.requests == 2)
            correct_followup = root == system && messages.size() == 4 && content;
        if (server.requests == 3)
            surviving_history = messages.size() == 6 && content;
        send(socket, "data: {\"choices\":[{\"delta\":{\"content\":\"Five.\"},\"finish_reason\":\"stop\"}]}\n\n"
                     "data: [DONE]\n\n", true);
    };
    const auto run_turn = [&](QString prompt) -> QCoro::Task<void> {
        co_await chat->submit(id, {{TextContent{std::move(prompt)}}, {}, {}});
        QTimer poll;
        poll.setSingleShot(true);
        for (int attempt = 0; attempt < 100; ++attempt) {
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
    expect(correct_followup && server.requests == 2, "The agent did not complete the first tool round over Chat Completions.");
    chat = make_chat();
    co_await chat->restore();
    const auto stored = co_await chat->get(id);
    const auto &rounds = stored.executions.front().tool_rounds;
    expect(rounds.size() == 1 && rounds.front().exchanges.front().result.tool == ToolId{"native.math", "calculate"} &&
           rounds.front().exchanges.front().call.callId == "calc", "Tool exchange lost canonical identity on reopen.");
    co_await run_turn(QStringLiteral("Repeat the result."));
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
        QCoro::waitFor(check_inference(directory.filePath(QStringLiteral("test.sqlite3"))));
        QCoro::waitFor(check_agent_chat(directory.filePath(QStringLiteral("agent.sqlite3"))));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
