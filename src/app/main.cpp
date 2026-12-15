#include "proxymodel.h"
#include "searchmodel.h"
#include "voicemodel.h"
#include "transcriptmodel.h"
#include "transcriptcleanupsettings.h"
#include "translatemodel.h"
#include "translation/service.h"
#include "tools/search_sources.h"
#include "approvalmodel.h"
#include "assistantmodel.h"
#include "assistant/service.h"
#include "chatmodel.h"
#include "conversation/conversation_service.h"
#include "execution/execution_registry.h"
#include "inference/accounting.h"
#include "inference/inference_service.h"
#include "logmodel.h"
#include "modelcatalog.h"
#include "modelhubmodel.h"
#include "statusmessages.h"
#include "mcpmodel.h"
#include "tools/mcp/service.h"
#include "models/model_service.h"
#include "models/package_store.h"
#include "storage/database.h"
#include "tools/gateway.h"
#include "tools/luau_provider.h"
#include "tools/native.h"
#include "tools/web.h"

#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFontInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QQmlApplicationEngine>
#include <QtQml/QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUrl>
#include <QWindow>

#include <gloriosus/logging.h>

#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>

Q_IMPORT_QML_PLUGIN(GloriosusQmlPlugin)

namespace {

using logfault::LogLevel;

/** The file sink is shared by the process logger and direct private diagnostics. */
class FileLogHandler final : public logfault::StreamHandler {
public:
    using logfault::StreamHandler::StreamHandler;

    void LogMessage(const logfault::Message &message) LOGFAULT_NOEXCEPT override
    {
        const std::lock_guard lock(mutex_);
        logfault::StreamHandler::LogMessage(message);
    }

private:
    std::mutex mutex_;
};

std::optional<LogLevel> parse_log_level(const QString &name)
{
    if (name == "off") return LogLevel::DISABLED;
    if (name == "error") return LogLevel::ERROR;
    if (name == "warn") return LogLevel::WARN;
    if (name == "notice") return LogLevel::NOTICE;
    if (name == "info") return LogLevel::INFO;
    if (name == "debug") return LogLevel::DEBUGGING;
    if (name == "trace") return LogLevel::TRACE;
    return std::nullopt;
}

void logQtMessage(QtMsgType type, const QMessageLogContext &context, const QString &text)
{
    LogLevel level = LogLevel::ERROR;
    switch (type) {
    case QtDebugMsg: level = LogLevel::DEBUGGING; break;
    case QtInfoMsg: level = LogLevel::INFO; break;
    case QtWarningMsg: level = LogLevel::WARN; break;
    case QtCriticalMsg:
    case QtFatalMsg: break;
    }
    auto &logger = logfault::LogManager::Instance();
    if (logger.IsRelevant(level)) {
        const auto message = QStringLiteral("[Qt/%1] %2")
            .arg(QString::fromUtf8(context.category), text).toStdString();
        logger.LogMessage({message, level, context.file, context.line, context.function});
    }
    if (type == QtFatalMsg)
        std::cerr << text.toStdString() << '\n';
}

int fail(const QString &message)
{
    std::cerr << "gloriosus: " << message.toStdString() << '\n';
    return 2;
}

QString securityImpact(quint32 effects)
{
    using gloriosus::ToolEffect;
    constexpr auto medium_effects = static_cast<quint32>(ToolEffect::RestrictedComputation)
        | static_cast<quint32>(ToolEffect::ReadMemory);
    if (effects == 0)
        return QCoreApplication::translate("BuiltInTools", "Low");
    if ((effects & ~medium_effects) == 0)
        return QCoreApplication::translate("BuiltInTools", "Medium");
    return QCoreApplication::translate("BuiltInTools", "High");
}

QString markdownCell(QString text)
{
    return text.simplified().replace(u'\\', QStringLiteral("\\\\")).replace(u'|', QStringLiteral("\\|"));
}

QString builtInToolsMarkdown(const gloriosus::tools::Gateway &tools)
{
    QString markdown = QCoreApplication::translate("BuiltInTools", "Which tools a chat can use depends on your settings and the chat’s permissions.");
    markdown += QStringLiteral("\n\n| %1 | %2 | %3 |\n| --- | --- | --- |\n")
        .arg(markdownCell(QCoreApplication::translate("BuiltInTools", "Tool name")),
             markdownCell(QCoreApplication::translate("BuiltInTools", "Security impact")),
             markdownCell(QCoreApplication::translate("BuiltInTools", "What it does")));

    for (const auto &tool : tools.builtInTools()) {
        const auto &description = tool.user_description.isEmpty() ? tool.description : tool.user_description;
        markdown += QStringLiteral("| `%1` | %2 | %3 |\n")
            .arg(markdownCell(tool.id.name_space + u'/' + tool.id.name),
                 markdownCell(securityImpact(tool.effects)), markdownCell(description));
    }
    return markdown;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication::setOrganizationName("Gloriosus");
    QCoreApplication::setApplicationName("Gloriosus");
    QCoreApplication::setApplicationVersion(GLORIOSUS_VERSION);

    QCommandLineParser cli;
    cli.setApplicationDescription("Gloriosus AI agent desktop application");
    const auto help = cli.addHelpOption();
    const auto version = cli.addVersionOption();
    const QCommandLineOption profile({"p", "profile"},
        "Use an isolated profile by name or explicit directory path.", "name-or-directory");
    const QCommandLineOption log_file("log-file", "Enable file logging. Relative paths resolve under the profile log directory.", "path");
    const QCommandLineOption log_level("log-level", "Override the file log level (error, warn, notice, info, debug, trace).", "level");
    cli.addOptions({profile, log_file, log_level});

    QStringList arguments;
    for (int i = 0; i < argc; ++i)
        arguments.append(QString::fromLocal8Bit(argv[i]));
    if (!cli.parse(arguments))
        return fail(cli.errorText());
    if (!cli.positionalArguments().isEmpty())
        return fail("Unexpected positional arguments.");

    for (const auto &option : {profile, log_file, log_level}) {
        if (cli.isSet(option) &&
            (cli.values(option).size() != 1 || cli.value(option).trimmed().isEmpty() ||
             cli.value(option).startsWith('-'))) {
            return fail("Expected one value for --" + option.names().constLast());
        }
    }

    const auto level_override = parse_log_level(cli.value(log_level));
    if (cli.isSet(log_level) && (!level_override || *level_override == LogLevel::DISABLED))
        return fail("Invalid --log-level. Use error, warn, notice, info, debug, or trace.");

    if (cli.isSet(help)) {
        std::cout << cli.helpText().toStdString();
        return 0;
    }
    if (cli.isSet(version)) {
        std::cout << "Gloriosus " << GLORIOSUS_VERSION << '\n';
        return 0;
    }

    const bool isolated = cli.isSet(profile);
    QString profile_root;
    if (isolated) {
        const auto value = QDir::fromNativeSeparators(cli.value(profile));
        if (QDir::isAbsolutePath(value) || value.contains('/')) {
            profile_root = QDir(value).absolutePath();
        } else {
            const QRegularExpression profile_name(QStringLiteral("\\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\\z"));
            if (!profile_name.match(value).hasMatch())
                return fail("Invalid profile name. Use 1 to 64 letters, digits, hyphens or underscores, "
                            "starting with a letter or digit. For a directory, pass an explicit path.");
            const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
            if (base.isEmpty())
                return fail("Cannot locate the application data directory for named profiles.");
            profile_root = QDir(base).filePath("profiles/" + value);
        }
    }
    const QDir root(profile_root);
    const QString cache = isolated ? root.filePath("cache") : QString();
#ifdef Q_OS_LINUX
    if (isolated)
        qputenv("XDG_CACHE_HOME", QFile::encodeName(cache));
#endif

    // The application CLI was parsed before Qt could initialize the platform or cache.
    int qt_argc = 1;
    char *qt_argv[] = {argv[0], nullptr};
    QGuiApplication app(qt_argc, qt_argv);
    app.setApplicationDisplayName("Gloriosus");
    app.setDesktopFileName("eu.lastviking.Gloriosus");
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/eu.lastviking.Gloriosus.png")));
    QQuickStyle::setStyle("Fusion");

    const QString config = isolated ? root.filePath("config")
        : QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    const QString data = isolated ? root.filePath("data")
        : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString logs = QDir(data).filePath("logs");

    QStringList directories{config, data, logs};
    if (isolated)
        directories.append(cache);
    for (const auto &directory : directories) {
        if (directory.isEmpty() || !QDir().mkpath(directory))
            return fail("Cannot create profile directory " + directory);
        QTemporaryFile probe(QDir(directory).filePath(".write-check-XXXXXX"));
        if (!probe.open())
            return fail("Cannot write to " + directory + ": " + probe.errorString());
    }

    // Hold ownership until all profile services have finished shutting down.
    const QDir profileData(data);
    QLockFile instanceLock(profileData.filePath(".gloriosus.lock"));
    instanceLock.setStaleLockTime(0);
    const auto profileHash = QCryptographicHash::hash(profileData.canonicalPath().toUtf8(),
        QCryptographicHash::Sha256).toHex().left(32);
    const auto endpoint = QStringLiteral("gloriosus-") + QString::fromLatin1(profileHash);
    if (!instanceLock.tryLock(0)) {
        if (instanceLock.error() != QLockFile::LockFailedError)
            return fail("Cannot lock the Gloriosus profile. Check directory permissions.");

        QLocalSocket existing;
        existing.connectToServer(endpoint);
        if (!existing.waitForConnected(1000))
            return fail("Gloriosus is already using this profile but could not be activated.");
        return 0;
    }

    QLocalServer activation;
    activation.setSocketOptions(QLocalServer::UserAccessOption);
    // Only the lock owner may clean up a socket left behind by a crash.
    if (!activation.listen(endpoint)) {
        if (activation.serverError() != QAbstractSocket::AddressInUseError ||
            !QLocalServer::removeServer(endpoint) || !activation.listen(endpoint))
            return fail("Cannot listen for Gloriosus activation requests: " + activation.errorString());
    }

    QSettings settings(QDir(config).filePath("preferences.ini"), QSettings::IniFormat);
    settings.setFallbacksEnabled(false);
    const auto console_level = parse_log_level(settings.value("logging/consoleLevel", "info").toString())
                                   .value_or(LogLevel::INFO);
    const auto saved_file_level = parse_log_level(settings.value("logging/fileLevel", "off").toString())
                                      .value_or(LogLevel::DISABLED);

#ifdef NDEBUG
    const QString default_internal_level = "info";
#else
    const QString default_internal_level = "debug";
#endif
    const auto internal_level = parse_log_level(
        settings.value("logging/internalLevel", default_internal_level).toString())
        .value_or(*parse_log_level(default_internal_level));
    LogModel log_model;

    // Keep the stream alive until after the logfault manager is destroyed.
    static std::ofstream output;
    auto &logger = logfault::LogManager::Instance();
    FileLogHandler *file_handler = nullptr;
    if (console_level != LogLevel::DISABLED)
        logger.AddHandler(std::make_unique<logfault::StreamHandler>(std::cout, console_level));
    if (cli.isSet(log_file) || saved_file_level != LogLevel::DISABLED) {
        QString path = cli.isSet(log_file) ? cli.value(log_file)
            : settings.value("logging/filePath", "run.log").toString();
        if (path.trimmed().isEmpty())
            path = "run.log";
        const QString destination = QDir(logs).absoluteFilePath(path);
        const bool truncate = settings.value("logging/truncateFile", true).toBool();
        output.open(QFile::encodeName(destination).constData(), truncate ? std::ios::trunc : std::ios::app);
        if (!output)
            return fail("Cannot open log file " + destination);
        const auto threshold = level_override.value_or(
            saved_file_level == LogLevel::DISABLED ? LogLevel::INFO : saved_file_level);
        auto file = std::make_unique<FileLogHandler>(output, threshold);
        file_handler = file.get();
        logger.AddHandler(std::move(file));
    }

    if (internal_level != LogLevel::DISABLED)
        logger.AddHandler(log_model.makeHandler(internal_level));

    qInstallMessageHandler(logQtMessage);
    LFLOG_INFO << "Gloriosus " << GLORIOSUS_VERSION << " started";
    LFLOG_DEBUG << "Using " << (isolated ? "an isolated" : "the default") << " profile";

    const auto database_path = QDir(data).filePath("gloriosus.sqlite3");
    if (!QCoro::waitFor(gloriosus::storage::initialize_database(database_path)))
        return fail("Cannot initialize the profile database. Enable trace logging for SQLite diagnostics.");

    gloriosus::IEventSource events;
    const auto model_service = gloriosus::make_model_service(database_path, events);
    gloriosus::execution::Registry executions;
    gloriosus::inference::Accounting accounting{database_path};
    const auto session_handler = log_model.makeHandler(internal_level);
    const gloriosus::inference::SessionLog session_log{
        .handler = session_handler.get(),
        .private_data = [&settings] { return settings.value("inference/logPrivateData", false).toBool(); },
        .file_handler = file_handler,
        .private_file = [&settings] { return settings.value("inference/logPrivateDataToFile", false).toBool(); }
    };
    const gloriosus::tools::CallLog tool_log{
        .viewer = session_handler.get(),
        .file = file_handler,
        .enabled = [&settings] { return settings.value("logging/logToolDetails", false).toBool(); },
        .private_file = session_log.private_file
    };
    gloriosus::tools::Approvals approvals{events, database_path, [&settings] {
        using gloriosus::tools::Approvals;
        bool valid = false;
        const auto seconds = settings.value("notifications/toolApprovalTimeoutSeconds",
            qlonglong(Approvals::default_timeout.count())).toLongLong(&valid);
        return valid ? std::chrono::seconds{seconds} : Approvals::default_timeout;
    }, tool_log};
    const auto web_enabled = [&settings] { return settings.value("tools/webEnabled", false).toBool(); };
    gloriosus::tools::ProxySettings proxy_settings{QDir(config).filePath("network-proxy.ini")};
    gloriosus::ProxyModel proxy_model{proxy_settings};
    gloriosus::tools::SearchSources search_sources{QDir(config).filePath("web-search.ini"),
        QDir(config).filePath("web-search-credentials.ini")};
    gloriosus::SearchModel search_model{search_sources, proxy_settings};
    gloriosus::tools::Gateway tools{executions, approvals, tool_log};
    tools.addProvider(QStringLiteral("native.math"), gloriosus::tools::calculator());
    tools.addProvider(QStringLiteral("native.time"), gloriosus::tools::timeTools(executions));
    tools.addProvider(QStringLiteral("native.web"), gloriosus::tools::searchWeb(search_sources, proxy_settings, approvals, executions, web_enabled, database_path));
#ifdef Q_OS_LINUX
    const auto worker_path = QDir(QCoreApplication::applicationDirPath()).filePath("gloriosus-luau-worker");
    const auto luau_available = QCoro::waitFor(gloriosus::tools::verifyLuauWorker(worker_path));
    if (luau_available) {
        const auto luau_enabled = [&settings] { return settings.value("tools/luauEnabled", true).toBool(); };
        tools.addProvider(QStringLiteral("native.compute"), gloriosus::tools::restrictedLuau(worker_path, true, luau_enabled));
    }
#else
    constexpr bool luau_available = false;
#endif

    const auto mcp = gloriosus::mcp::make_service(database_path, events, tools);
    try {
        QCoro::waitFor(mcp->restore());
    } catch (const std::exception &exception) {
        LFLOG_ERROR << "Could not restore MCP configuration: " << exception.what();
        return fail("Could not restore MCP configuration. See the log for details.");
    }

    const auto inference = gloriosus::inference::make_service(database_path, executions, accounting, session_log,
        [&tools](auto execution, auto invocation, const auto &definitions) {
            return tools.matches(execution, invocation, definitions);
        }, model_service.get());
    const auto profile_timeouts = [&settings] {
        using namespace gloriosus;
        const auto read_timeout = [&settings](const char *key, std::chrono::seconds fallback,
                                              std::chrono::seconds minimum) {
            bool valid = false;
            const auto value = std::chrono::seconds{settings.value(QLatin1String(key), qlonglong(fallback.count())).toLongLong(&valid)};
            return valid && value >= minimum && value <= max_inference_timeout ? value : fallback;
        };
        return InferenceTimeouts{
            read_timeout("inference/httpTimeoutSeconds", default_http_timeout, std::chrono::seconds{1}),
            read_timeout("inference/answerTimeoutSeconds", std::chrono::seconds::zero(), std::chrono::seconds::zero())
        };
    };
    const auto profile_prompt = [&settings] {
        using namespace gloriosus;
        return RootTemplate{static_cast<PromptMode>(settings.value("prompts/rootMode", 0).toInt()),
                            settings.value("prompts/rootTemplate").toString()};
    };
    const auto assistants = gloriosus::assistant::make_service(database_path, events, model_service.get(), profile_prompt, inference.get());
    const auto conversations = gloriosus::chat::make_service(*inference, executions, events,
        profile_timeouts, session_log, database_path, profile_prompt, model_service.get(), &tools, web_enabled, mcp.get(), assistants.get());
    try {
        QCoro::waitFor(conversations->restore());
    } catch (const std::exception &exception) {
        LFLOG_ERROR << "Cannot restore conversation history: " << exception.what();
        return fail("Cannot restore conversation history. See the log for details.");
    }
    gloriosus::ChatModel chat_model{*conversations, *model_service, events, conversations.get(), &settings};
    gloriosus::ChatModel workflow_model{*conversations, *model_service, events, conversations.get(), &settings, true};
    gloriosus::AssistantModel assistant_model{*assistants, events};
    gloriosus::ApprovalModel approval_model{approvals, events};
    gloriosus::McpModel mcp_model{*mcp, events};
    gloriosus::ModelCatalog model_catalog{*model_service, events};
    const auto translation = gloriosus::translation::make_service(*inference, *model_service, executions, profile_timeouts);
    gloriosus::TranslateModel translate_model{*translation, events, settings};

    const auto model_hub = gloriosus::make_model_hub(database_path, &events, model_service.get());
    gloriosus::ModelHubModel hub_model{*model_hub, events};
    try {
        QCoro::waitFor(model_hub->restoreDownloads());
    } catch (const std::exception &) {
        LFLOG_ERROR << "Could not restore the profile's model download jobs";
    }
    gloriosus::MicrophoneLease microphone;
    gloriosus::VoiceModel voice_model{settings, QDir(data).filePath("whisper"), &microphone, model_hub.get(), &events};
    gloriosus::TranscriptCleanup transcript_cleanup{*inference, *model_service, executions, profile_timeouts};
    gloriosus::TranscriptCleanupSettings cleanup_settings{transcript_cleanup, events, settings,
        QDir(data).filePath("cleanup-models"), *model_hub};
    gloriosus::TranscriptModel transcript_model{voice_model, microphone, database_path,
        QDir(data).filePath("transcripts"), transcript_cleanup, cleanup_settings};
    QQmlApplicationEngine engine;
    engine.setInitialProperties({
        {"factoryRootPrompt", gloriosus::factory_root_prompt},
        {"baseFontPointSize", QFontInfo(QGuiApplication::font()).pointSizeF()},
        {"preferencesUrl", QUrl::fromLocalFile(settings.fileName())},
        {"logModel", QVariant::fromValue(&log_model)},
        {"modelCatalog", QVariant::fromValue(&model_catalog)},
        {"statusMessages", QVariant::fromValue(&gloriosus::StatusMessages::instance())},
        {"modelHubModel", QVariant::fromValue(&hub_model)},
        {"mcpModel", QVariant::fromValue(&mcp_model)},
        {"proxyModel", QVariant::fromValue(&proxy_model)},
        {"searchModel", QVariant::fromValue(&search_model)},
        {"voiceModel", QVariant::fromValue(&voice_model)},
        {"transcriptModel", QVariant::fromValue(&transcript_model)},
        {"transcriptCleanupSettings", QVariant::fromValue(&cleanup_settings)},
        {"translateModel", QVariant::fromValue(&translate_model)},
        {"chatModel", QVariant::fromValue(&chat_model)},
        {"workflowModel", QVariant::fromValue(&workflow_model)},
        {"assistantModel", QVariant::fromValue(&assistant_model)},
        {"approvalModel", QVariant::fromValue(&approval_model)},
        {"builtInToolsMarkdown", builtInToolsMarkdown(tools)},
        {"luauAvailable", luau_available},
        {"defaultInternalLevel", default_internal_level},
        {"qtVersion", QString::fromLatin1(qVersion())}
    });
    engine.loadFromModule("Gloriosus", "Main");
    const auto loaded = !engine.rootObjects().isEmpty();
    if (loaded) {
        LFLOG_DEBUG << "Application window loaded";
        if (auto *window = qobject_cast<QWindow *>(engine.rootObjects().first())) {
            const auto activate = [&activation, window] {
                if (!activation.hasPendingConnections())
                    return;
                while (auto *socket = activation.nextPendingConnection())
                    socket->deleteLater();
                LFLOG_DEBUG << "Activating the existing window after a second launch";
                if (window->windowState() == Qt::WindowMinimized)
                    window->setWindowStates(window->windowStates() & ~Qt::WindowMinimized);
                window->setVisible(true);
                window->raise();
                window->requestActivate();
            };
            QObject::connect(&activation, &QLocalServer::newConnection, window, activate);
            activate(); // A second launch may have arrived during startup.
        }
    }
    const auto exit_code = loaded ? app.exec() : fail("Cannot load the application window.");
    activation.close();
    QCoro::waitFor(translate_model.shutdown());
    QCoro::waitFor(transcript_model.shutdown());
    QCoro::waitFor(cleanup_settings.shutdown());
    QCoro::waitFor(voice_model.shutdown());
    QCoro::waitFor(hub_model.shutdown());
    QCoro::waitFor(model_hub->shutdownDownloads());
    QCoro::waitFor(search_model.shutdown());
    QCoro::waitFor(proxy_model.shutdown());
    QCoro::waitFor(mcp_model.shutdown());
    QCoro::waitFor(approval_model.shutdown());
    QCoro::waitFor(chat_model.shutdown());
    QCoro::waitFor(workflow_model.shutdown());
    QCoro::waitFor(assistant_model.shutdown());
    QCoro::waitFor(conversations->shutdown());
    model_catalog.stop();
    QCoro::waitFor(model_service->shutdownLocalModels());
    return exit_code;
}
