#include "execution/execution_registry.h"
#include "storage/database.h"
#include "tools/gateway.h"
#include "tools/mcp/client.h"
#include "tools/mcp/service.h"

#include <gloriosus/ieventsource.h>

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QCoroTimer>

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {

using namespace gloriosus;
using namespace std::chrono_literals;

void expect(bool ok, const char *description)
{
    if (!ok)
        throw std::runtime_error{description};
}

class Fixture {
public:
    Fixture()
    {
        expect(server.listen(QHostAddress::LocalHost), "Cannot start MCP fixture.");
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            auto *socket = server.nextPendingConnection();
            socket->setParent(&server);
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, bytes = QByteArray{}]() mutable {
                bytes += socket->readAll();
                const auto split = bytes.indexOf("\r\n\r\n");
                if (split < 0)
                    return;
                const auto headers = bytes.first(split).toLower();
                qsizetype size = -1;
                for (auto line : headers.split('\n'))
                    if (line.startsWith("content-length:"))
                        size = line.sliced(15).trimmed().toInt();
                if (size < 0 || bytes.size() < split + 4 + size)
                    return;
                const auto request = QJsonDocument::fromJson(bytes.sliced(split + 4, size)).object();
                const auto method = request.value("method").toString();
                const auto params = request.value("params").toObject();
                const auto meta = params.value("_meta").toObject();
                wire_valid &= headers.startsWith("post /mcp http/") &&
                    headers.contains("mcp-protocol-version: 2026-07-28") &&
                    headers.contains("mcp-method: " + method.toUtf8()) &&
                    !headers.contains("mcp-session-id:") && !headers.contains("authorization:") &&
                    meta.value("io.modelcontextprotocol/protocolVersion") == QStringLiteral("2026-07-28");
                if (method == "tools/call") {
                    wire_valid &= headers.contains("mcp-name: echo") && params.value("name") == QStringLiteral("Echo");
                    ++calls;
                } else {
                    wire_valid &= method == "tools/list";
                    ++lists;
                }

                if (hang)
                    return;
                if (redirect) {
                    socket->write("HTTP/1.1 307 Temporary Redirect\r\nLocation: " + endpoint().toEncoded() +
                                  "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                    return;
                }

                QJsonObject result{{"resultType", "complete"}};
                if (method == "tools/list") {
                    result.insert("tools", QJsonArray{QJsonObject{{"name", "Echo"},
                        {"description", revised ? "Different tool description" : "Echo the supplied text"},
                        {"inputSchema", QJsonObject{{"type", "object"}, {"properties",
                            QJsonObject{{"value", QJsonObject{{"type", "string"}, {"maxLength", 16}}}}},
                            {"required", QJsonArray{"value"}}}}}});
                    result.insert("ttlMs", 0);
                    result.insert("cacheScope", "private");
                } else {
                    result.insert("content", QJsonArray{QJsonObject{{"type", "text"},
                        {"text", params.value("arguments").toObject().value("value")}}});
                }
                const auto id = wrong_id ? QJsonValue("bad") : request.value("id");
                auto payload = QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}})
                    .toJson(QJsonDocument::Compact);
                if (sse)
                    payload = "event: message\ndata: " + payload + "\n\n";
                socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: " +
                    QByteArray(sse ? "text/event-stream" : "application/json") +
                    (session ? "\r\nMcp-Session-Id: forbidden" : "") +
                    "\r\nContent-Length: " + QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
                socket->disconnectFromHost();
            });
        });
    }

    QUrl endpoint() const
    {
        return QUrl{QStringLiteral("http://127.0.0.1:%1/mcp").arg(server.serverPort())};
    }

    QTcpServer server;
    bool wire_valid = true;
    bool revised = false;
    bool sse = false;
    bool wrong_id = false;
    bool session = false;
    bool redirect = false;
    bool hang = false;
    int lists = 0;
    int calls = 0;
};

QCoro::Task<bool> rejects(const mcp::Connection &connection, std::stop_token stop = {})
{
    try {
        co_await mcp::list(connection, {{}, stop, std::chrono::steady_clock::now() + 2s});
    } catch (const std::exception &) {
        co_return true;
    }
    co_return false;
}

QCoro::Task<void> check_network(QString path)
{
    using Status = ToolResult::Status;
    expect(co_await storage::initialize_database(path), "Cannot initialize MCP profile.");
    Fixture remote;
    IEventSource events;
    execution::Registry registry;
    tools::Approvals approvals{events};
    tools::Gateway gateway{registry, approvals};
    auto service = mcp::make_service(path, events, gateway);
    co_await service->restore();

    McpServer first;
    first.name = "Zulu";
    first.transport = McpTransport::Network;
    first.endpoint = remote.endpoint();
    const auto id = co_await service->save(first, {});
    auto second = first;
    second.name = "alpha";
    const auto second_id = co_await service->save(second, {});
    auto rows = co_await service->servers();
    expect(rows.size() == 2 && rows.front().id == second_id && !rows.back().enabled,
           "Server ordering or disabled-by-default setup is wrong.");
    co_await service->setServerEnabled(id, true);
    co_await service->refresh(id);
    rows = co_await service->servers();
    expect(!rows.back().stale && rows.back().tools.size() == 1 && rows.back().tools.front().supported &&
        !rows.back().tools.front().enabled && service->permissions().empty(), "Discovery incorrectly authorized a tool.");
    co_await service->setToolEnabled(id, "Echo", true);

    const ModelId model{{QUuid::createUuid()}, QStringLiteral("model")};
    const auto run = registry.registerExecution({.models = {model}, .budget = {.tool_calls = 6}, .tools = service->permissions()});
    const ExecutionContext context{run, {}, {}};
    const InferenceId inference{QUuid::createUuid()};
    const auto catalog = co_await gateway.advertise(inference, context);
    expect(catalog.size() == 1 && catalog.front().descriptor.id.name == "Echo", "The enabled MCP tool was not advertised.");
    const auto invoke = [&](const char *id) {
        return gateway.invoke({inference, {QLatin1String(id), catalog.front().definition.name, {{"value", "hello"}}}}, context);
    };
    auto waiting = invoke("denied");
    auto pending = co_await approvals.pending(run);
    if (!pending.empty())
        co_await approvals.resolve(pending.front().id, ApprovalDecision::Deny, ApprovalScope::Specific);
    const auto denied = co_await waiting;
    expect(pending.size() == 1 && denied.status == Status::Denied && remote.calls == 0,
           "A denied MCP request reached tools/call.");

    remote.sse = true;
    auto allowed = invoke("allowed");
    pending = co_await approvals.pending(run);
    if (!pending.empty())
        co_await approvals.resolve(pending.front().id, ApprovalDecision::Once, ApprovalScope::Specific);
    const auto result = co_await allowed;
    expect(result.status == Status::Completed && std::get<TextContent>(result.result.content.front()).text == "hello" &&
           remote.calls == 1 && remote.wire_valid, "The approved stateless MCP call did not round-trip via SSE.");

    remote.revised = true;
    auto changed = invoke("changed");
    pending = co_await approvals.pending(run);
    if (!pending.empty())
        co_await approvals.resolve(pending.front().id, ApprovalDecision::Once, ApprovalScope::Specific);
    const auto rejected = co_await changed;
    expect(rejected.status == Status::Unavailable && remote.calls == 1 &&
           (co_await service->servers()).back().stale, "A changed definition was invoked or kept marked fresh.");
    registry.retire(run);
    gateway.forget(run);

    // A real restart creates a new gateway. Share the fixture's event source only.
    tools::Gateway reopened_gateway{registry, approvals};
    auto reopened = mcp::make_service(path, events, reopened_gateway);
    co_await reopened->restore();
    rows = co_await reopened->servers();
    expect(rows.back().id == id && rows.back().stale && rows.back().tools.front().enabled && reopened->permissions().empty(),
           "Reopened MCP settings lost the switch or advertised stale definitions.");
    co_await reopened->remove(second_id);
    expect((co_await reopened->servers()).size() == 1, "Deleting an MCP server did not update configuration.");

    auto protected_server = first;
    protected_server.name = "Authenticated";
    protected_server.endpoint = QUrl{"https://example.test/mcp"};
    protected_server.auth = McpAuth::Basic;
    protected_server.username = "user";
    auto credentialed = co_await reopened->save(protected_server, QStringLiteral("fixture-password"));
    const auto credential_rows = co_await reopened->servers();
    expect(std::ranges::any_of(credential_rows, [&](const auto &row) {
        return row.id == credentialed && row.has_secret && row.username == "user";
    }), "Basic authentication configuration did not retain its write-only credential.");
    protected_server.id = credentialed;
    protected_server.endpoint = QUrl{"https://different.test/mcp"};
    bool credentials_scoped = false;
    try {
        co_await reopened->save(protected_server, {});
    } catch (const std::invalid_argument &) {
        credentials_scoped = true;
    }
    expect(credentials_scoped, "An MCP endpoint edit reused a credential from a different URL.");

    const mcp::Connection connection{first, {}};
    remote.sse = false;
    remote.session = true;
    expect(co_await rejects(connection), "A stateful MCP session was accepted.");
    remote.session = false;
    remote.wrong_id = true;
    expect(co_await rejects(connection), "An invalid response correlation ID was accepted.");
    remote.wrong_id = false;
    remote.redirect = true;
    const auto before = remote.lists;
    expect(co_await rejects(connection) && remote.lists == before + 1, "An MCP HTTP redirect was followed.");
    remote.redirect = false;
    remote.hang = true;
    std::stop_source stop;
    QTimer::singleShot(20ms, &events, [&stop] { stop.request_stop(); });
    const auto started = std::chrono::steady_clock::now();
    expect(co_await rejects(connection, stop.get_token()), "An aborted MCP HTTP request completed.");
    expect(std::chrono::steady_clock::now() - started < 1s, "Stopping MCP waited for its network timeout.");
}

QCoro::Task<void> check_stdio(QString executable)
{
#ifdef Q_OS_LINUX
    QProcess probe;
    probe.setStandardErrorFile(QProcess::nullDevice());
    if (QFileInfo{"/usr/bin/bwrap"}.isExecutable() && QFileInfo{"/usr/bin/prlimit"}.isExecutable()) {
        probe.start("/usr/bin/bwrap", {"--unshare-user", "--unshare-all", "--disable-userns",
            "--ro-bind", "/usr", "/usr", "--ro-bind-try", "/lib", "/lib", "--ro-bind-try", "/lib64", "/lib64",
            "--", "/usr/bin/prlimit", "--nproc=512:512", "--", "/usr/bin/true"});
    }
    if (!probe.waitForFinished(2000) || probe.exitCode() != 0) {
        std::cout << "Isolated MCP stdio fixture skipped because Bubblewrap, user namespaces, or prlimit are unavailable.\n";
        co_return;
    }
    qputenv("MCP_SHOULD_NOT_INHERIT", "fixture");
    McpServer server;
    server.name = QStringLiteral("Stdio fixture");
    server.executable = std::move(executable);
    const mcp::Connection connection{server, {}};
    const auto results = co_await mcp::list(connection, {});
    expect(results.size() == 1 && results.front().value("name") == QStringLiteral("Echo"),
           "Isolated MCP stdio discovery did not negotiate legacy initialization.");
    const auto verified = co_await mcp::call_verified(connection, QStringLiteral("Echo"),
        QJsonObject{{"value", "stdio"}}, {}, [](const auto &tools) { return tools.size() == 1; });
    expect(verified && verified->value("content").toArray().at(0).toObject().value("text") == QStringLiteral("stdio"),
           "MCP stdio did not preserve sandboxing or list/call process ownership.");
#endif
    co_return;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QTemporaryDir directory;
    try {
        expect(directory.isValid(), "Cannot create MCP fixture directory.");
        QCoro::waitFor(check_network(directory.filePath(QStringLiteral("mcp.sqlite"))));
        if (argc > 1)
            QCoro::waitFor(check_stdio(QString::fromLocal8Bit(argv[1])));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
