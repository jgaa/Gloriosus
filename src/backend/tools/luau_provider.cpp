#include "luau_provider.h"

#include "luau/limits.h"
#include "schema.h"

#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTimer>
#include <QtEndian>
#include <QCoroTimer>
#include <qcoro/core/qcorosignal.h>

namespace gloriosus::tools {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Reply {
    int code = -1;
    QByteArray bytes;
};

QCoro::Task<Reply> run_worker(const QString &path, QStringList args, QByteArray frame, ExecutionContext context)
{
    const auto deadline = std::min(context.deadline.value_or(Clock::now() + 2s), Clock::now() + 2s);
    if (!QFileInfo(path).isAbsolute() || !QFileInfo(path).isExecutable() ||
        context.cancellation.stop_requested() || Clock::now() >= deadline)
        co_return Reply{};

    QProcess process;
    QProcessEnvironment environment;
    environment.insert(QStringLiteral("LANG"), QStringLiteral("C"));
    process.setProcessEnvironment(environment);
    process.setProgram(path);
    process.setArguments(std::move(args));
    process.setWorkingDirectory(QStringLiteral("/"));
    process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_LINUX
    process.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors |
                                     QProcess::UnixProcessFlag::ResetIds |
                                     QProcess::UnixProcessFlag::DisableCoreDumps);
#endif

    QTimer wake;
    wake.setSingleShot(true);
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setTimerType(Qt::PreciseTimer);
    QByteArray output;
    bool limited = false;
    QObject::connect(&process, &QProcess::readyReadStandardOutput, &wake, [&] {
        const auto capacity = qsizetype(luau::output_bytes + 4) - output.size();
        if (limited || process.bytesAvailable() > capacity) {
            limited = true;
            process.closeReadChannel(QProcess::StandardOutput);
            process.kill();
        } else {
            output += process.readAllStandardOutput();
        }
    });
    QObject::connect(&process, &QProcess::started, &wake, [&] {
        if (process.write(frame) != frame.size())
            process.kill();
        process.closeWriteChannel();
    });
    QObject::connect(&process, &QProcess::stateChanged, &wake, [&](QProcess::ProcessState state) {
        if (state == QProcess::NotRunning)
            wake.start(0ms);
    });
    QObject::connect(&timeout, &QTimer::timeout, &process, [&process] { process.kill(); });
    const std::stop_callback stop{context.cancellation, [&process] {
        QMetaObject::invokeMethod(&process, [&process] { process.kill(); }, Qt::QueuedConnection);
    }};
    timeout.start(std::max(0ms, std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now())));
    process.start();
    if (process.state() != QProcess::NotRunning)
        co_await qCoro(&wake, &QTimer::timeout);

    if (context.cancellation.stop_requested() || Clock::now() >= deadline || limited ||
        process.exitStatus() != QProcess::NormalExit)
        co_return Reply{};
    co_return Reply{process.exitCode(), std::move(output)};
}

class RestrictedLuau final : public IToolProvider {
public:
    RestrictedLuau(QString path, bool verified, std::function<bool()> enabled)
        : path_{std::move(path)}, verified_{verified}, enabled_{std::move(enabled)} {}

    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext) override
    {
        if (!available())
            co_return std::vector<ToolDescriptor>{};
        co_return builtInTools();
    }

    std::vector<ToolDescriptor> builtInTools() const override
    {
        return {{
            {QStringLiteral("native.compute"), QStringLiteral("execute_luau")},
            QStringLiteral("Evaluate bounded Luau source in an isolated worker. Read JSON from input, use json_null for JSON null, and return a JSON-compatible value."),
            {{"type", "object"}, {"additionalProperties", false}, {"required", QJsonArray{"source", "input"}},
             {"properties", QJsonObject{{"source", QJsonObject{{"type", "string"}, {"maxLength", int(luau::source_bytes)},
                 {"minLength", 1}}}, {"input", QJsonObject{}}}}},
            QStringLiteral("1"), static_cast<quint32>(ToolEffect::RestrictedComputation),
            QCoreApplication::translate("BuiltInTools", "Runs a short Luau program to work with data. The program has limits on time and memory, and it cannot access your files or the internet.")
        }};
    }

    QCoro::Task<ToolResult> invoke(ToolId, QString, ToolTarget, ToolInvocation invocation, ExecutionContext context) override
    {
        using Status = ToolResult::Status;
        const auto fail = [&invocation](Status status) -> ToolResult {
            return {{invocation.call.callId, {}, true}, status};
        };
        if (!available())
            co_return fail(Status::Unavailable);

        const auto &args = invocation.call.arguments;
        const auto source = args.value("source").toString();
        if (source.toUtf8().size() > qsizetype(luau::source_bytes))
            co_return fail(Status::LimitExceeded);
        const auto bytes = QJsonDocument(args).toJson(QJsonDocument::Compact);
        if (bytes.size() > qsizetype(luau::request_bytes))
            co_return fail(Status::LimitExceeded);
        QByteArray frame(4, Qt::Uninitialized);
        qToBigEndian<quint32>(bytes.size(), frame.data());
        frame += bytes;
        const auto reply = co_await run_worker(path_, {}, std::move(frame), context);
        if (context.cancellation.stop_requested())
            co_return fail(Status::Cancelled);
        if (reply.code == 3)
            co_return fail(Status::Unavailable);
        if (reply.code == 4 || (context.deadline && Clock::now() >= *context.deadline))
            co_return fail(Status::LimitExceeded);
        if (reply.code != 0 || reply.bytes.size() < 4 ||
            qFromBigEndian<quint32>(reply.bytes.constData()) != reply.bytes.size() - 4)
            co_return fail(Status::Failed);

        const auto value = QJsonDocument::fromJson(reply.bytes.sliced(4));
        if (!value.isObject() || !boundedJson(value.object(), 6 * luau::output_bytes, luau::json_depth + 2))
            co_return fail(Status::Failed);
        co_return ToolResult{{invocation.call.callId, {StructuredContent{value.object()}}, false}, Status::Completed};
    }

private:
    bool available() const
    {
        return verified_ && (!enabled_ || enabled_()) && QFileInfo(path_).isExecutable();
    }

    const QString path_;
    const bool verified_;
    const std::function<bool()> enabled_;
};

} // namespace

QCoro::Task<bool> verifyLuauWorker(QString absolute_worker_path)
{
    const auto result = co_await run_worker(absolute_worker_path, {QStringLiteral("--self-test")}, {},
        ExecutionContext{{}, {}, Clock::now() + 2s});
    if (result.code != 0 || !result.bytes.isEmpty()) {
        LFLOG_TRACE << "Restricted Luau worker unavailable or isolation check failed";
        co_return false;
    }
    co_return true;
}

std::shared_ptr<IToolProvider> restrictedLuau(QString absolute_worker_path, bool verified, std::function<bool()> enabled)
{
    return std::make_shared<RestrictedLuau>(std::move(absolute_worker_path), verified, std::move(enabled));
}

} // namespace gloriosus::tools
