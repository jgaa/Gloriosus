#include "service.h"
#include "client.h"
#include "../gateway.h"
#include "../schema.h"
#include "../../storage/database_task.h"

#include <gloriosus/ieventsource.h>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopedValueRollback>

#include <algorithm>
#include <map>

namespace gloriosus::mcp {
namespace {

using namespace storage;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr std::size_t max_servers = 32;
constexpr qsizetype max_enabled_tools = 24;
constexpr qsizetype max_enabled_schema_bytes = 24 * 1024;

QString key(const QUuid &id) { return id.toString(QUuid::WithoutBraces); }
QString name_space(const QUuid &id) { return QStringLiteral("mcp.") + key(id).remove(u'-'); }

quint32 effects(McpTransport transport)
{
    using E = ToolEffect;
    // The operator enables a concrete tool. Server annotations never reduce
    // this conservative classification or the mandatory gateway approval.
    if (transport == McpTransport::Stdio)
        return quint32(E::ExecuteCode) | quint32(E::ReadFilesystem);
    return quint32(E::NetworkAccess) | quint32(E::ExternalMutation) | quint32(E::FinancialCost) |
        quint32(E::PersistentAction);
}

struct Entry {
    Connection connection;
    QUuid revision{QUuid::createUuid()};
    std::vector<QJsonObject> catalog;
    QSet<QString> selected;
    std::stop_source stop;
    bool stale = true;
};

QString dump(const QJsonValue &value)
{
    if (value.isObject())
        return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
}

bool supported(const QJsonObject &definition)
{
    const auto input = definition.value("inputSchema").toObject();
    const auto output = definition.value("outputSchema");
    return definition.value("description").toString().size() <= 1024 && tools::supportedSchema(input) &&
        (output.isUndefined() || (output.isObject() && tools::supportedSchema(output.toObject())));
}

QJsonObject sanitized(const QJsonObject &definition)
{
    QJsonObject result{{"name", definition.value("name")}, {"description", definition.value("description").toString().left(1025)},
        {"inputSchema", definition.value("inputSchema")}};
    if (const auto output = definition.value("outputSchema"); !output.isUndefined())
        result.insert("outputSchema", output);
    return result;
}

ToolDescriptor descriptor(const Entry &entry, const QJsonObject &tool)
{
    const auto digest = QCryptographicHash::hash(dump(tool).toUtf8(), QCryptographicHash::Sha256).toHex();
    return {{name_space(entry.connection.server.id), tool.value("name").toString()}, tool.value("description").toString(),
        tool.value("inputSchema").toObject(), key(entry.revision) + u'-' + QString::fromLatin1(digest),
        effects(entry.connection.server.transport)};
}

QJsonObject config(const Entry &entry)
{
    const auto &server = entry.connection.server;
    QJsonArray selected;
    for (const auto &name : entry.selected)
        selected.append(name);
    return {{"name", server.name}, {"transport", int(server.transport)}, {"enabled", server.enabled},
        {"executable", server.executable}, {"arguments", QJsonArray::fromStringList(server.arguments)},
        {"environment", QJsonArray::fromStringList(server.environment_allowlist)},
        {"endpoint", server.endpoint.toString(QUrl::FullyEncoded)}, {"auth", int(server.auth)},
        {"username", server.username}, {"revision", key(entry.revision)}, {"selected", selected}};
}

Entry decode(const Statement &row)
{
    Entry entry;
    auto &server = entry.connection.server;
    const auto cfg = QJsonDocument::fromJson(row.text(1).toUtf8());
    const auto catalog = QJsonDocument::fromJson(row.text(2).toUtf8());
    if (!cfg.isObject() || !catalog.isArray() || catalog.array().size() > max_tools)
        throw std::runtime_error{"Stored MCP settings are invalid."};
    const auto object = cfg.object();
    const auto strings = [&](const char *name) {
        QStringList result;
        for (const auto &value : object.value(QLatin1String(name)).toArray())
            result.push_back(value.toString());
        return result;
    };
    server.id = QUuid{row.text(0)};
    server.name = object.value("name").toString();
    server.transport = static_cast<McpTransport>(object.value("transport").toInt(-1));
    server.enabled = object.value("enabled").toBool();
    server.executable = object.value("executable").toString();
    server.arguments = strings("arguments");
    server.environment_allowlist = strings("environment");
    server.endpoint = QUrl{object.value("endpoint").toString(), QUrl::StrictMode};
    server.auth = static_cast<McpAuth>(object.value("auth").toInt(-1));
    server.username = object.value("username").toString();
    if (!row.isNull(3))
        entry.connection.secret = row.text(3);
    entry.revision = QUuid{object.value("revision").toString()};
    const auto selected = strings("selected");
    entry.selected = QSet<QString>{selected.begin(), selected.end()};
    for (const auto &tool : catalog.array())
        entry.catalog.push_back(tool.toObject());
    return entry;
}

class Provider final : public IToolProvider {
public:
    Provider(std::shared_ptr<Entry> entry, IEventSource &events) : entry_{std::move(entry)}, events_{events} {}

    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext) override
    {
        std::vector<ToolDescriptor> result;
        if (entry_->connection.server.enabled && !entry_->stale && !entry_->stop.stop_requested())
            for (const auto &tool : entry_->catalog)
                if (entry_->selected.contains(tool.value("name").toString()) && supported(tool))
                    result.push_back(descriptor(*entry_, tool));
        co_return result;
    }

    ToolTarget prepare(const ToolId &id, const QJsonObject &arguments) const override
    {
        return {destination(entry_->connection.server), dump(callParams(id.name, arguments))};
    }

    QCoro::Task<ToolResult> invoke(ToolId id, QString revision, ToolTarget target, ToolInvocation invocation,
                                  ExecutionContext context) override
    {
        using Status = ToolResult::Status;
        const auto failure = [&](Status status) -> ToolResult { return {{invocation.call.callId, {}, true}, status}; };
        if (target != prepare(id, invocation.call.arguments) || entry_->stale || !entry_->connection.server.enabled ||
            entry_->stop.stop_requested() || !entry_->selected.contains(id.name))
            co_return failure(Status::Denied);
        std::stop_source linked;
        const auto cancel = [&linked] { linked.request_stop(); };
        const std::stop_callback invocation_stop{context.cancellation, cancel};
        const std::stop_callback settings_stop{entry_->stop.get_token(), cancel};
        context.cancellation = linked.get_token();

        try {
            const auto expected = std::ranges::find_if(entry_->catalog, [&](const auto &definition) {
                return definition.value("name") == id.name;
            });
            if (expected == entry_->catalog.end() || !supported(*expected) ||
                descriptor(*entry_, *expected).revision != revision)
                co_return failure(Status::Unavailable);
            const auto result = co_await call_verified(entry_->connection, id.name, invocation.call.arguments, context,
                [&](const std::vector<QJsonObject> &current) {
                    std::vector<QJsonObject> fresh;
                    fresh.reserve(current.size());
                    for (const auto &definition : current)
                        fresh.push_back(sanitized(definition));
                    std::ranges::sort(fresh, {}, [](const auto &definition) { return definition.value("name").toString(); });
                    return fresh == entry_->catalog && !entry_->stale && !linked.stop_requested();
                });
            if (!result) {
                stale();
                co_return failure(Status::Unavailable);
            }
            const auto had_error = result->value("isError");
            if (!had_error.isUndefined() && (!had_error.isBool() || had_error.toBool()))
                co_return failure(Status::Failed);

            std::vector<ToolResultPart> content;
            const auto parts = result->value("content");
            if ((!parts.isUndefined() && !parts.isArray()) || parts.toArray().size() > 31)
                co_return failure(Status::Failed);
            for (const auto &part : parts.toArray()) {
                const auto block = part.toObject();
                if (block.value("type") != QStringLiteral("text") || !block.value("text").isString())
                    co_return failure(Status::Unavailable);
                content.emplace_back(TextContent{block.value("text").toString()});
            }
            const auto structured = result->value("structuredContent");
            const auto schema = expected->value("outputSchema");
            if ((!schema.isUndefined() && !tools::matchesSchema(structured, schema.toObject())) ||
                (!structured.isUndefined() && !structured.isObject()))
                co_return failure(Status::Failed);
            if (!structured.isUndefined())
                content.emplace_back(StructuredContent{structured});
            if (content.empty())
                co_return failure(Status::Failed);
            co_return ToolResult{{invocation.call.callId, std::move(content), false}, Status::Completed};
        } catch (const std::exception &) {
            if (linked.stop_requested())
                co_return failure(Status::Cancelled);
            stale();
            co_return failure(Status::Failed);
        }
    }

private:
    void stale()
    {
        if (!entry_->stale) {
            entry_->stale = true;
            emit events_.eventReceived({BackendEvent::McpChanged{}});
        }
    }

    std::shared_ptr<Entry> entry_;
    IEventSource &events_;
};

class Configuration final : public Service {
public:
    Configuration(QString path, IEventSource &events, tools::Gateway &gateway)
        : path_{std::move(path)}, events_{events}, gateway_{gateway} {}

    QCoro::Task<void> restore() override
    {
        auto entries = co_await database_task(path_, "read configured MCP servers", Access::Read, [](Database &db) {
            auto rows = db.prepare("SELECT id, config, catalog, secret FROM mcp_servers LEFT JOIN mcp_credentials ON id=server_id");
            std::vector<Entry> entries;
            while (rows.next()) {
                if (entries.size() >= max_servers)
                    throw std::runtime_error{"Too many configured MCP servers."};
                entries.push_back(decode(rows));
            }
            return entries;
        });
        for (auto &entry : entries)
            install(std::move(entry));
    }

    QCoro::Task<std::vector<McpServer>> servers() override
    {
        std::vector<McpServer> result;
        for (const auto &[id, entry] : entries_) {
            auto server = entry->connection.server;
            server.has_secret = !entry->connection.secret.isEmpty();
            server.stale = entry->stale;
            for (const auto &definition : entry->catalog) {
                const auto name = definition.value("name").toString();
                server.tools.push_back({name, definition.value("description").toString(),
                    entry->selected.contains(name), supported(definition)});
            }
            result.push_back(std::move(server));
        }
        std::ranges::sort(result, [](const auto &a, const auto &b) {
            const auto comparison = QString::localeAwareCompare(a.name.toCaseFolded(), b.name.toCaseFolded());
            return comparison == 0 ? a.id < b.id : comparison < 0;
        });
        co_return result;
    }

    std::vector<execution::ToolPermission> permissions() const override
    {
        std::vector<execution::ToolPermission> result;
        for (const auto &[id, entry] : entries_) {
            const auto &server = entry->connection.server;
            if (!server.enabled || entry->stale || entry->stop.stop_requested())
                continue;
            for (const auto &tool : entry->catalog) {
                const auto name = tool.value("name").toString();
                if (entry->selected.contains(name) && supported(tool))
                    result.push_back({{name_space(id), name}, effects(server.transport), {destination(server)}, true});
            }
        }
        return result;
    }

    QCoro::Task<QUuid> save(McpServer server, QString replacement_secret) override
    {
        check_idle();
        QScopedValueRollback writing{busy_, true};
        const auto old = server.id.isNull() ? nullptr : find(server.id);
        if (!old && entries_.size() >= max_servers)
            throw std::invalid_argument{"The profile has reached its MCP server limit."};
        server.name = server.name.trimmed();
        server.tools.clear();
        server.has_secret = false;
        server.stale = true;
        server.enabled = old && old->connection.server.enabled;
        if (!old)
            server.id = QUuid::createUuid();
        if (server.transport == McpTransport::Stdio) {
            server.endpoint = QUrl{};
            server.auth = McpAuth::None;
            server.username.clear();
        } else {
            server.executable.clear();
            server.arguments.clear();
            server.environment_allowlist.clear();
            if (server.auth != McpAuth::Basic)
                server.username.clear();
        }
        QString secret;
        if (server.auth != McpAuth::None) {
            secret = std::move(replacement_secret);
            if (secret.isEmpty() && old && old->connection.server.auth == server.auth &&
                old->connection.server.endpoint == server.endpoint &&
                old->connection.server.username == server.username)
                secret = old->connection.secret;
        }
        Entry entry;
        entry.connection = {std::move(server), std::move(secret)};
        validate(entry.connection);
        const auto id = entry.connection.server.id;
        if (old) {
            const auto &a = entry.connection.server;
            const auto &b = old->connection.server;
            if (a.transport == b.transport && a.endpoint == b.endpoint && a.auth == b.auth && a.username == b.username &&
                entry.connection.secret == old->connection.secret && a.executable == b.executable &&
                a.arguments == b.arguments && a.environment_allowlist == b.environment_allowlist) {
                entry.revision = old->revision;
                entry.catalog = old->catalog;
                entry.stale = old->stale;
                entry.selected = old->selected;
            }
        }
        co_await persist(entry);
        install(std::move(entry));
        emit events_.eventReceived({BackendEvent::McpChanged{}});
        co_return id;
    }

    QCoro::Task<void> remove(QUuid id) override
    {
        check_idle();
        QScopedValueRollback writing{busy_, true};
        const auto existing = find(id);
        co_await database_task(path_, "remove MCP server", Access::Write, [id](Database &db) {
            db.write("DELETE FROM mcp_servers WHERE id=?", key(id));
        });
        existing->stop.request_stop();
        gateway_.removeProvider(name_space(id));
        entries_.erase(id);
        emit events_.eventReceived({BackendEvent::McpChanged{}});
    }

    QCoro::Task<void> setServerEnabled(QUuid id, bool enabled) override
    {
        check_idle();
        QScopedValueRollback writing{busy_, true};
        auto entry = *find(id);
        entry.connection.server.enabled = enabled;
        co_await persist(entry);
        install(std::move(entry));
        emit events_.eventReceived({BackendEvent::McpChanged{}});
    }

    QCoro::Task<void> setToolEnabled(QUuid id, QString name, bool enabled) override
    {
        check_idle();
        QScopedValueRollback writing{busy_, true};
        auto entry = *find(id);
        if (enabled) {
            const auto tool = std::ranges::find_if(entry.catalog, [&](const auto &definition) {
                return definition.value("name") == name && supported(definition);
            });
            if (tool == entry.catalog.end())
                throw std::invalid_argument{"This MCP tool does not have a supported schema."};
            entry.selected.insert(name);
            validate_selection(entry);
        } else {
            entry.selected.remove(name);
        }
        co_await persist(entry);
        install(std::move(entry));
        emit events_.eventReceived({BackendEvent::McpChanged{}});
    }

    QCoro::Task<void> refresh(QUuid id, std::stop_token stop) override
    {
        check_idle();
        QScopedValueRollback writing{busy_, true};
        const auto previous = find(id);
        if (!previous->connection.server.enabled)
            throw std::invalid_argument{"Enable this MCP server before refreshing its tools."};
        auto entry = *previous;
        try {
            const auto current = co_await list(entry.connection, {{}, stop, Clock::now() + 10s});
            entry.catalog.clear();
            for (const auto &definition : current)
                entry.catalog.push_back(sanitized(definition));
            const auto by_name = [](const auto &definition) { return definition.value("name").toString(); };
            std::ranges::sort(entry.catalog, {}, by_name);
            entry.selected.removeIf( [&](const auto &name) {
                const auto tool = std::ranges::find(entry.catalog, name, by_name);
                return tool == entry.catalog.end() || !supported(*tool);
            });
            validate_selection(entry);
            entry.stale = false;
            co_await persist(entry);
        } catch (...) {
            if (!stop.stop_requested()) {
                previous->stale = true;
                previous->stop.request_stop();
                emit events_.eventReceived({BackendEvent::McpChanged{}});
            }
            throw;
        }
        install(std::move(entry));
        emit events_.eventReceived({BackendEvent::McpChanged{}});
    }

private:
    void validate_selection(const Entry &changed) const
    {
        qsizetype count = 0;
        qsizetype bytes = 0;
        for (const auto &[id, existing] : entries_) {
            const auto &entry = id == changed.connection.server.id ? changed : *existing;
            count += entry.selected.size();
            for (const auto &tool : entry.catalog)
                if (entry.selected.contains(tool.value("name").toString()))
                    bytes += QJsonDocument(tool.value("inputSchema").toObject()).toJson(QJsonDocument::Compact).size() +
                        tool.value("description").toString().toUtf8().size();
        }
        if (count > max_enabled_tools || bytes > max_enabled_schema_bytes)
            throw std::invalid_argument{"Disable an MCP tool to stay within the catalog limits."};
    }

    void check_idle() const
    {
        if (busy_)
            throw std::runtime_error{"Another MCP configuration operation is in progress."};
    }

    std::shared_ptr<Entry> find(const QUuid &id) const
    {
        const auto entry = entries_.find(id);
        if (entry == entries_.end())
            throw std::invalid_argument{"The MCP server no longer exists."};
        return entry->second;
    }

    void install(Entry entry)
    {
        const auto id = entry.connection.server.id;
        if (const auto old = entries_.find(id); old != entries_.end()) {
            old->second->stop.request_stop();
            gateway_.removeProvider(name_space(id));
        }
        entry.stop = std::stop_source{};
        auto installed = std::make_shared<Entry>(std::move(entry));
        gateway_.addProvider(name_space(id), std::make_shared<Provider>(installed, events_));
        entries_[id] = std::move(installed);
    }

    QCoro::Task<void> persist(const Entry &entry) const
    {
        QJsonArray catalog;
        for (const auto &tool : entry.catalog)
            catalog.append(tool);
        const auto encoded = dump(catalog);
        if (encoded.size() > 512 * 1024)
            throw std::invalid_argument{"The MCP metadata exceeds the configured limit."};
        return database_task(path_, "save MCP configuration", Access::Write,
            [id = key(entry.connection.server.id), cfg = dump(config(entry)), encoded, secret = entry.connection.secret](Database &db) {
                db.write("INSERT INTO mcp_servers (id, config, catalog) VALUES (?, ?, ?) "
                         "ON CONFLICT(id) DO UPDATE SET config=excluded.config, catalog=excluded.catalog", id, cfg, encoded);
                if (secret.isEmpty())
                    db.write("DELETE FROM mcp_credentials WHERE server_id=?", id);
                else
                    db.write("INSERT INTO mcp_credentials VALUES (?, ?) "
                             "ON CONFLICT(server_id) DO UPDATE SET secret=excluded.secret", id, secret);
            });
    }

    const QString path_;
    IEventSource &events_;
    tools::Gateway &gateway_;
    std::map<QUuid, std::shared_ptr<Entry>> entries_;
    bool busy_ = false;
};

} // namespace

std::unique_ptr<Service> make_service(QString database_path, IEventSource &events, tools::Gateway &gateway)
{
    return std::make_unique<Configuration>(std::move(database_path), events, gateway);
}

} // namespace gloriosus::mcp
