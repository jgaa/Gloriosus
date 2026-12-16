#include "client.h"
#include "../schema.h"
#include "../../inference/http/sse_parser.h"

#include <gloriosus/logging.h>

#include <QCoroNetworkReply>
#include <QCoroProcess>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <qcoro/core/qcorosignal.h>

#include <algorithm>
#include <stdexcept>
#ifdef Q_OS_LINUX
#include <sys/resource.h>
#endif

namespace gloriosus::mcp {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr qsizetype max_frame = 256 * 1024;
constexpr auto legacy_stdio = "2025-11-25";

bool printable(const QString &text, qsizetype limit)
{
    return text.size() <= limit && text.isValidUtf16() &&
        std::ranges::none_of(text, [](QChar c) { return c.category() == QChar::Other_Control; });
}

bool loopback(const QUrl &url)
{
    QHostAddress address;
    return address.setAddress(url.host()) && address.isLoopback() && address.scopeId().isEmpty();
}

QJsonObject request(const QString &method, QJsonObject params, const QString &id, bool modern)
{
    if (modern)
        params.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", version},
            {"io.modelcontextprotocol/clientInfo", QJsonObject{{"name", "Gloriosus"}, {"version", "0.1.0"}}},
            {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
    QJsonObject message{{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
    if (!id.isEmpty())
        message.insert("id", id);
    return message;
}

QByteArray encode(const QJsonObject &message)
{
    if (!tools::boundedJson(message, 6 * max_frame, 34))
        throw std::invalid_argument{"MCP request exceeds its structural limits."};
    auto frame = QJsonDocument(message).toJson(QJsonDocument::Compact);
    if (frame.size() > max_frame)
        throw std::invalid_argument{"MCP request exceeds its size limit."};
    return frame;
}

class RemoteError final : public std::runtime_error {
public:
    explicit RemoteError(int code)
        : std::runtime_error{code == -32022 ? "The server does not support stateless MCP 2026-07-28."
                                            : "The MCP server rejected the request."}, code_{code} {}
    int code() const { return code_; }

private:
    int code_;
};

std::optional<QJsonObject> response(const QByteArray &bytes, const QString &id, bool modern)
{
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(bytes, &error);
    const auto message = document.object();
    if (!document.isObject() || !tools::boundedJson(message, 6 * max_frame, 34) ||
        message.value("jsonrpc") != QStringLiteral("2.0")) {
        LFLOG_TRACE << "MCP invalid JSON-RPC envelope, Qt JSON error=" << error.error;
        throw std::runtime_error{"The MCP server sent an invalid JSON-RPC message."};
    }
    const auto method = message.value("method").toString();
    if (!method.isEmpty() && !message.contains("id") && !message.contains("result") && !message.contains("error")) {
        if (method == "notifications/tools/list_changed")
            throw std::runtime_error{"The MCP tool list changed. Refresh the server."};
        if (method == "notifications/message" || method == "notifications/progress")
            return std::nullopt;
    }
    if (message.value("id") != id || !method.isEmpty() ||
        message.contains("error") == message.contains("result"))
        throw std::runtime_error{"The MCP server sent an unexpected message or correlation ID."};
    if (const auto failure = message.value("error"); !failure.isUndefined()) {
        const auto code = failure.toObject().value("code").toInt();
        LFLOG_TRACE << "MCP request rejected, JSON-RPC code=" << code;
        throw RemoteError{code};
    }
    const auto result = message.value("result");
    const auto type = result.toObject().value("resultType");
    if (!result.isObject() || (modern && type != QStringLiteral("complete")) ||
        (!type.isUndefined() && type != QStringLiteral("complete")))
        throw std::runtime_error{"The MCP result is invalid or requires an unsupported client capability."};
    return result.toObject();
}

void ensure_active(const ExecutionContext &context)
{
    if (context.cancellation.stop_requested() ||
        (context.deadline && Clock::now() >= *context.deadline))
        throw std::runtime_error{"The MCP operation ended or timed out."};
}

QByteArray auth_value(const Connection &connection)
{
    switch (connection.server.auth) {
    case McpAuth::None: return {};
    case McpAuth::ApiKey: return connection.secret.toUtf8();
    case McpAuth::Bearer: return "Bearer " + connection.secret.toUtf8();
    case McpAuth::Basic:
        return "Basic " + (connection.server.username + u':' + connection.secret).toUtf8().toBase64();
    }
    throw std::invalid_argument{"Unknown MCP authentication mode."};
}

QByteArray name_header(const QString &name)
{
    const auto bytes = name.toUtf8();
    if (std::ranges::all_of(bytes, [](unsigned char ch) { return ch >= 0x20 && ch <= 0x7e; }) &&
        bytes == bytes.trimmed() && !(bytes.startsWith("=?base64?") && bytes.endsWith("?=")))
        return bytes;
    return "=?base64?" + bytes.toBase64() + "?=";
}

QCoro::Task<QJsonObject> http(const Connection &connection, QString method, QJsonObject params,
                             ExecutionContext context)
{
    ensure_active(context);
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto body = encode(request(method, params, id, true));
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest outbound{connection.server.endpoint};
    outbound.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    outbound.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    outbound.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    outbound.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    outbound.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    outbound.setRawHeader("Accept", "application/json, text/event-stream");
    outbound.setRawHeader("Accept-Encoding", "identity");
    outbound.setRawHeader("MCP-Protocol-Version", version);
    outbound.setRawHeader("Mcp-Method", method.toLatin1());
    if (method == "tools/call")
        outbound.setRawHeader("Mcp-Name", name_header(params.value("name").toString()));
    if (connection.server.auth != McpAuth::None)
        outbound.setRawHeader(connection.server.auth == McpAuth::ApiKey ? "X-API-Key" : "Authorization",
                              auth_value(connection));
    ensure_active(context);
    auto *reply = network.post(outbound, body);
    reply->setReadBufferSize(16 * 1024);
    QTimer expiry;
    expiry.setTimerType(Qt::PreciseTimer);
    expiry.setSingleShot(true);
    QObject::connect(&expiry, &QTimer::timeout, reply, &QNetworkReply::abort);
    expiry.start(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(*context.deadline - Clock::now())));
    const std::stop_callback stop{context.cancellation, [reply] {
        QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    }};

    inference::http::SseParser parser;
    QByteArray collected;
    QByteArray type;
    qsizetype received = 0;
    std::optional<QJsonObject> result;
    while (!reply->isFinished() || reply->bytesAvailable()) {
        ensure_active(context);
        if (!reply->bytesAvailable()) {
            co_await qCoro(reply).waitForReadyRead(-1);
            continue;
        }
        if (type.isEmpty()) {
            const auto code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto encoding = reply->rawHeader("Content-Encoding").trimmed().toLower();
            type = reply->rawHeader("Content-Type").split(';').constFirst().trimmed().toLower();
            if ((code != 200 && code != 400) || reply->hasRawHeader("Mcp-Session-Id") ||
                (!encoding.isEmpty() && encoding != "identity") ||
                (type != "application/json" && (code != 200 || type != "text/event-stream"))) {
                LFLOG_TRACE << "MCP HTTP response rejected, status=" << code << ", Qt Network error=" << reply->error();
                throw std::runtime_error{"Expected stateless MCP 2026-07-28 over HTTP. Check the URL and credentials."};
            }
        }
        const auto chunk = reply->read(8192);
        received += chunk.size();
        if (received > max_frame * 2)
            throw std::runtime_error{"The MCP response exceeds the byte limit."};
        if (type == "application/json") {
            collected += chunk;
            continue;
        }
        auto batch = parser.feed(chunk);
        if (batch.failed)
            throw std::runtime_error{"The MCP response stream is malformed."};
        for (const auto &event : batch.events) {
            if (event.type != "message" || !event.id.isEmpty() || result)
                throw std::runtime_error{"The MCP response stream sent an unexpected event."};
            result = response(event.data, id, true);
        }
        if (result)
            co_return *result;
    }
    ensure_active(context);
    if (type == "application/json") {
        result = response(collected, id, true);
        if (result && reply->error() == QNetworkReply::NoError)
            co_return *result;
    }
    throw std::runtime_error{"The MCP HTTP request ended without a complete response."};
}

#ifdef Q_OS_LINUX
constexpr auto process_limiter = "/usr/bin/prlimit";

QStringList sandbox_arguments(const McpServer &server)
{
    QStringList args{"--unshare-user", "--unshare-all", "--disable-userns", "--die-with-parent", "--new-session",
        "--cap-drop", "ALL", "--ro-bind", "/usr", "/usr",
        "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--chdir", "/tmp"};
    for (const QString &directory : {QStringLiteral("/bin"), QStringLiteral("/lib"), QStringLiteral("/lib64")})
        if (QFileInfo::exists(directory))
            args << "--ro-bind" << directory << directory;
    // The configuration explicitly selects this file. Keep its absolute path for
    // shebang programs while leaving all surrounding user files outside the namespace.
    if (!server.executable.startsWith("/usr/") && !server.executable.startsWith("/bin/"))
        args << "--ro-bind" << server.executable << server.executable;
    // Apply the per-UID process limit after Bubblewrap creates its namespaces.
    // Otherwise an active desktop session can block Bubblewrap's own clone.
    args << "--" << process_limiter << "--nproc=512:512" << "--" << server.executable;
    args.append(server.arguments);
    return args;
}

class Stdio {
public:
    Stdio(const McpServer &server, ExecutionContext context) : context_{context}
    {
        if (!QFileInfo{"/usr/bin/bwrap"}.isExecutable())
            throw std::runtime_error{"Isolated MCP stdio requires Bubblewrap."};
        if (!QFileInfo{process_limiter}.isExecutable())
            throw std::runtime_error{"Isolated MCP stdio requires prlimit to enforce its process limit."};
        const auto ambient = QProcessEnvironment::systemEnvironment();
        QProcessEnvironment environment;
        environment.insert("PATH", "/usr/bin:/bin");
        environment.insert("HOME", "/tmp");
        environment.insert("LANG", "C.UTF-8");
        for (const auto &key : server.environment_allowlist)
            if (ambient.contains(key))
                environment.insert(key, ambient.value(key));
        process_.setProcessEnvironment(environment);
        process_.setProgram("/usr/bin/bwrap");
        process_.setArguments(sandbox_arguments(server));
        process_.setWorkingDirectory("/");
        process_.setStandardErrorFile(QProcess::nullDevice());
        process_.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors |
                                          QProcess::UnixProcessFlag::ResetIds |
                                          QProcess::UnixProcessFlag::DisableCoreDumps);
        process_.setChildProcessModifier([this] {
            const rlimit address_space{rlim_t{4} * 1024 * 1024 * 1024, rlim_t{4} * 1024 * 1024 * 1024};
            const rlimit files{8 * 1024 * 1024, 8 * 1024 * 1024};
            const rlimit cpu{10, 10};
            if (setrlimit(RLIMIT_AS, &address_space) || setrlimit(RLIMIT_FSIZE, &files) ||
                setrlimit(RLIMIT_CPU, &cpu))
                process_.failChildProcessModifier("MCP process resource limits", errno);
        });
        timer_.setSingleShot(true);
        timer_.setTimerType(Qt::PreciseTimer);
        wake_.setSingleShot(true);
        QObject::connect(&process_, &QProcess::stateChanged, &wake_, [this](QProcess::ProcessState state) {
            if (state == QProcess::NotRunning)
                wake_.start(0ms);
        });
        QObject::connect(&timer_, &QTimer::timeout, &process_, &QProcess::kill);
        QObject::connect(&process_, &QProcess::readyReadStandardOutput, &process_, [this] {
            if (process_.bytesAvailable() > max_frame - incoming_.size()) {
                oversized_ = true;
                process_.closeReadChannel(QProcess::StandardOutput);
                process_.kill();
                return;
            }
            incoming_ += process_.readAllStandardOutput();
            wake_.start(0ms);
        });
    }

    QProcess &process() { return process_; }

    QCoro::Task<void> open()
    {
        timer_.start(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(*context_.deadline - Clock::now())));
        if (!co_await qCoro(process_).start(QIODevice::ReadWrite,
                std::max(1ms, std::chrono::ceil<std::chrono::milliseconds>(*context_.deadline - Clock::now()))))
            throw std::runtime_error{"The isolated MCP stdio process could not start."};
        try {
            const auto discovered = co_await send("server/discover", {});
            if (!discovered.value("capabilities").toObject().value("tools").isObject())
                throw std::runtime_error{"The stdio server does not advertise MCP tools."};
            co_return;
        } catch (const RemoteError &error) {
            if (error.code() == -32022 || error.code() == -32021)
                throw;
            // A correlated legacy error permits a stdio initialize handshake.
            modern_ = false;
        }
        const auto initialized = co_await send("initialize", {{"protocolVersion", legacy_stdio},
            {"capabilities", QJsonObject{}}, {"clientInfo", QJsonObject{{"name", "Gloriosus"}, {"version", "0.1.0"}}}});
        const auto preferred = initialized.value("protocolVersion").toString();
        if ((preferred != legacy_stdio && preferred != "2025-06-18" && preferred != "2025-03-26" &&
             preferred != "2024-11-05") || !initialized.value("capabilities").toObject().value("tools").isObject())
            throw std::runtime_error{"The stdio server did not negotiate a supported MCP tools protocol."};
        write(request("notifications/initialized", {}, {}, false));
    }

    QCoro::Task<void> close()
    {
        if (process_.state() != QProcess::NotRunning) {
            process_.kill();
            co_await qCoro(process_).waitForFinished(-1);
        }
    }

private:
    void write(const QJsonObject &message)
    {
        ensure_active(context_);
        const auto frame = encode(message) + '\n';
        if (process_.write(frame) != frame.size())
            throw std::runtime_error{"The MCP stdio request could not be written."};
    }

public:
    QCoro::Task<QJsonObject> send(QString method, QJsonObject params)
    {
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        write(request(method, std::move(params), id, modern_));
        qsizetype received = 0;
        for (;;) {
            ensure_active(context_);
            if (oversized_)
                throw std::runtime_error{"The MCP stdio response exceeds its limit."};
            while (const auto end = incoming_.indexOf('\n') + 1) {
                received += end;
                if (received > 2 * max_frame)
                    throw std::runtime_error{"The MCP stdio response exceeds its limit."};
                const auto line = incoming_.first(end - 1);
                incoming_.remove(0, end);
                if (auto result = response(line, id, modern_); result)
                    co_return *result;
            }
            if (process_.state() == QProcess::NotRunning)
                throw std::runtime_error{"The isolated MCP process exited before responding."};
            // A deferred wake lets QProcess finish updating its channel and
            // exit state before the coroutine reads them.
            co_await qCoro(&wake_, &QTimer::timeout);
        }
    }

private:
    ExecutionContext context_;
    QProcess process_;
    QTimer timer_;
    QTimer wake_;
    QByteArray incoming_;
    bool oversized_ = false;
    bool modern_ = true;
};
#endif

using Request = std::function<QCoro::Task<QJsonObject>(QString, QJsonObject)>;

template<class Result, class Work>
QCoro::Task<Result> with_connection(const Connection &connection, ExecutionContext context, Work work)
{
    validate(connection);
    const auto cap = Clock::now() + 10s;
    context.deadline = std::min(context.deadline.value_or(cap), cap);
    ensure_active(context);
    if (connection.server.transport == McpTransport::Network) {
        const Request send = [&](QString method, QJsonObject params) {
            return http(connection, std::move(method), std::move(params), context);
        };
        co_return co_await work(send);
    }
#ifdef Q_OS_LINUX
    Stdio process{connection.server, context};
    const std::stop_callback stop{context.cancellation, [&child = process.process()] {
        QMetaObject::invokeMethod(&child, &QProcess::kill, Qt::QueuedConnection);
    }};
    const Request send = [&process](QString method, QJsonObject params) {
        return process.send(std::move(method), std::move(params));
    };
    std::exception_ptr failure;
    Result result;
    try {
        co_await process.open();
        result = co_await work(send);
    } catch (...) {
        failure = std::current_exception();
    }
    co_await process.close();
    if (failure)
        std::rethrow_exception(failure);
    co_return result;
#else
    throw std::runtime_error{"Isolated MCP stdio is unavailable on this platform."};
#endif
}

QCoro::Task<std::vector<QJsonObject>> list_with(const Request &send)
{
    QSet<QString> cursors;
    QSet<QString> names;
    QJsonObject params;
    std::vector<QJsonObject> tools;
    for (int page = 0; page < 4; ++page) {
        const auto result = co_await send(QStringLiteral("tools/list"), params);
        if (result.contains("resultType") &&
            (result.value("ttlMs").toInteger(-1) < 0 ||
             (result.value("cacheScope") != QStringLiteral("public") &&
              result.value("cacheScope") != QStringLiteral("private"))))
            throw std::runtime_error{"The stateless MCP tool list is missing valid cache metadata."};
        const auto rows = result.value("tools");
        if (!rows.isArray() || rows.toArray().size() + std::ssize(tools) > max_tools)
            throw std::runtime_error{"The MCP server returned an invalid or oversized tool list."};
        for (const auto &row : rows.toArray()) {
            const auto tool = row.toObject();
            const auto name = tool.value("name").toString();
            if (name.isEmpty() || !printable(name, 256) || names.contains(name) || !tool.value("inputSchema").isObject())
                throw std::runtime_error{"The MCP server returned an invalid or duplicate tool definition."};
            names.insert(name);
            tools.push_back(tool);
        }
        const auto next = result.value("nextCursor");
        if (next.isUndefined())
            co_return tools;
        const auto cursor = next.toString();
        if (cursor.isEmpty() ||
            !printable(cursor, 512) || cursors.contains(cursor))
            throw std::runtime_error{"The MCP server returned unsupported or invalid pagination."};
        cursors.insert(cursor);
        params.insert("cursor", cursor);
    }
    throw std::runtime_error{"The MCP tool list exceeded its page limit."};
}

} // namespace

void validate(const Connection &connection)
{
    const auto &server = connection.server;
    if (!printable(server.name, 128) || server.name.trimmed().isEmpty())
        throw std::invalid_argument{"Enter a name for the MCP server."};
    if (server.transport == McpTransport::Stdio) {
        const QFileInfo program{server.executable};
        if (!program.isAbsolute() || !program.isFile() || !program.isExecutable() ||
            program.canonicalFilePath().startsWith("/proc/") || !printable(server.executable, 1024) ||
            server.arguments.size() > 32 || server.environment_allowlist.size() > 16 || destination(server).size() > 2048 ||
            server.auth != McpAuth::None || !connection.secret.isEmpty() || !server.username.isEmpty())
            throw std::invalid_argument{"Use an absolute executable path and bounded stdio arguments."};
        for (const auto &argument : server.arguments)
            if (!printable(argument, 1024))
                throw std::invalid_argument{"An MCP command argument is invalid."};
        static const QRegularExpression environment{QStringLiteral(R"(\A[A-Z_][A-Z_0-9]{0,63}\z)")};
        for (const auto &key : server.environment_allowlist) {
            if (!environment.match(key).hasMatch() || key.startsWith("LD_") || key.startsWith("GLIBC_") ||
                key.startsWith("MALLOC_") || key == "PATH" || key == "HOME" || key == "GCONV_PATH")
                throw std::invalid_argument{"An MCP environment variable name is invalid or reserved."};
        }
        return;
    }
    const auto &url = server.endpoint;
    if (server.transport != McpTransport::Network || !url.isValid() || url.host().isEmpty() ||
        url.authority().contains(u'@') || url.hasFragment() || url.hasQuery() || url.port() == 0 ||
        url.toEncoded().size() > 2048 || (url.scheme() != "https" &&
        (url.scheme() != "http" || !loopback(url) || server.auth != McpAuth::None)))
        throw std::invalid_argument{"Use an HTTPS MCP endpoint or an unauthenticated loopback HTTP endpoint."};
    if (!printable(connection.secret, 2048) || !printable(server.username, 128))
        throw std::invalid_argument{"The MCP credential is invalid."};
    if (server.auth == McpAuth::Basic) {
        if (server.username.isEmpty() || server.username.contains(u':') || connection.secret.isEmpty())
            throw std::invalid_argument{"Enter the Basic authentication username and password."};
    } else if (server.auth == McpAuth::ApiKey || server.auth == McpAuth::Bearer) {
        const auto key = connection.secret.toUtf8();
        if (key.isEmpty() || !std::ranges::all_of(key, [](unsigned char c) { return c >= 0x21 && c <= 0x7e; }))
            throw std::invalid_argument{"Enter a valid API key."};
    } else if (server.auth != McpAuth::None || !connection.secret.isEmpty()) {
        throw std::invalid_argument{"Invalid MCP authentication settings."};
    }
}

QString destination(const McpServer &server)
{
    return server.transport == McpTransport::Network ? server.endpoint.toString(QUrl::FullyEncoded)
        : QStringLiteral("stdio: ") + QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(
            QStringList{server.executable} + server.arguments)).toJson(QJsonDocument::Compact));
}

QJsonObject callParams(const QString &tool, const QJsonObject &arguments)
{
    return {{"name", tool}, {"arguments", arguments}};
}

QCoro::Task<std::vector<QJsonObject>> list(const Connection &connection, ExecutionContext context)
{
    return with_connection<std::vector<QJsonObject>>(connection, context, list_with);
}

QCoro::Task<std::optional<QJsonObject>> call_verified(const Connection &connection, QString tool, QJsonObject arguments,
    ExecutionContext context, std::function<bool(const std::vector<QJsonObject> &)> verify)
{
    co_return co_await with_connection<std::optional<QJsonObject>>(connection, context,
        [&](const Request &send) -> QCoro::Task<std::optional<QJsonObject>> {
            const auto catalog = co_await list_with(send);
            if (!verify(catalog))
                co_return std::nullopt;
            co_return co_await send(QStringLiteral("tools/call"), callParams(tool, arguments));
        });
}

} // namespace gloriosus::mcp
