#include "mcpmodel.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>

#include <stdexcept>

namespace gloriosus {
namespace {

QString key(const QUuid &id) { return id.toString(QUuid::WithoutBraces); }

} // namespace

McpModel::McpModel(IMcpService &service, IEventSource &events) : service_{service}
{
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        if (std::holds_alternative<BackendEvent::McpChanged>(event.payload))
            queueReload();
    });
    queueReload();
}

void McpModel::queueReload()
{
    if (stopped_ || std::exchange(pending_, true))
        return;
    QTimer::singleShot(0, this, [this] {
        pending_ = false;
        if (!stopped_ && !busy_ && (!reload_ || reload_->isReady()))
            reload_ = reload();
    });
}

QCoro::Task<void> McpModel::reload()
{
    try {
        QVariantList rows;
        for (const auto &server : co_await service_.servers()) {
            QVariantList tools;
            for (const auto &tool : server.tools)
                tools.push_back(QVariantMap{{"name", tool.name}, {"description", tool.description},
                                           {"enabled", tool.enabled}, {"supported", tool.supported}});
            rows.push_back(QVariantMap{{"key", key(server.id)}, {"label", server.name}, {"transport", int(server.transport)},
                {"icon", server.transport == McpTransport::Stdio ? "terminal" : "network"}, {"enabled", server.enabled},
                {"executable", server.executable}, {"arguments", QString::fromUtf8(
                    QJsonDocument(QJsonArray::fromStringList(server.arguments)).toJson(QJsonDocument::Compact))},
                {"environment", server.environment_allowlist.join(u'\n')}, {"endpoint", server.endpoint.toString(QUrl::FullyEncoded)},
                {"auth", int(server.auth)}, {"username", server.username}, {"hasSecret", server.has_secret},
                {"stale", server.stale}, {"tools", tools}});
        }
        if (rows != servers_) {
            servers_ = std::move(rows);
            emit serversChanged();
        }
    } catch (const std::exception &error) {
        error_ = QString::fromUtf8(error.what());
        emit errorChanged();
    }
}

QCoro::Task<void> McpModel::run(QCoro::Task<void> task)
{
    busy_ = true;
    emit busyChanged();
    error_.clear();
    emit errorChanged();
    try {
        co_await task;
    } catch (const std::exception &error) {
        error_ = QString::fromUtf8(error.what());
        emit errorChanged();
    }
    co_await reload();
    if (!saved_id_.isEmpty())
        emit saved(std::exchange(saved_id_, {}));
    busy_ = false;
    emit busyChanged();
}

QCoro::Task<void> McpModel::saveForm(QVariantMap form)
{
    McpServer server;
    server.id = QUuid{form.value("key").toString()};
    server.name = form.value("name").toString();
    server.transport = static_cast<McpTransport>(form.value("transport").toInt());
    if (server.transport == McpTransport::Stdio) {
        server.executable = form.value("executable").toString().trimmed();
        const auto args = QJsonDocument::fromJson(form.value("arguments").toString().toUtf8());
        if (!args.isArray())
            throw std::invalid_argument{"Enter the command arguments as a JSON array of strings."};
        for (const auto &argument : args.array()) {
            if (!argument.isString())
                throw std::invalid_argument{"Every command argument must be a JSON string."};
            server.arguments.append(argument.toString());
        }
        for (const auto &key : form.value("environment").toString().split(u'\n', Qt::SkipEmptyParts))
            if (!key.trimmed().isEmpty())
                server.environment_allowlist.append(key.trimmed());
    } else {
        server.endpoint = QUrl{form.value("endpoint").toString().trimmed(), QUrl::StrictMode};
        server.auth = static_cast<McpAuth>(form.value("auth").toInt());
        server.username = form.value("username").toString();
    }
    saved_id_ = key(co_await service_.save(std::move(server), form.value("secret").toString()));
}

void McpModel::save(const QVariantMap &form)
{
    if (!stopped_ && !busy_)
        command_ = run(saveForm(form));
}

void McpModel::remove(const QString &id)
{
    if (!stopped_ && !busy_)
        command_ = run(service_.remove(QUuid{id}));
}

void McpModel::setServerEnabled(const QString &id, bool enabled)
{
    if (!stopped_ && !busy_)
        command_ = run(service_.setServerEnabled(QUuid{id}, enabled));
}

void McpModel::setToolEnabled(const QString &id, const QString &name, bool enabled)
{
    if (!stopped_ && !busy_)
        command_ = run(service_.setToolEnabled(QUuid{id}, name, enabled));
}

void McpModel::refresh(const QString &id)
{
    if (!stopped_ && !busy_) {
        stop_ = std::stop_source{};
        command_ = run(service_.refresh(QUuid{id}, stop_.get_token()));
    }
}

QCoro::Task<void> McpModel::shutdown()
{
    stopped_ = true;
    stop_.request_stop();
    if (command_)
        co_await *command_;
    if (reload_)
        co_await *reload_;
}

} // namespace gloriosus
