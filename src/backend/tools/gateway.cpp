#include "gateway.h"
#include "call_log.h"
#include "schema.h"

#include <gloriosus/logging.h>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QScopedValueRollback>

#include <algorithm>
#include <stdexcept>

namespace gloriosus::tools {
namespace {

using Clock = std::chrono::steady_clock;
constexpr qsizetype max_arguments = 3 * 1024 * 1024;
constexpr qsizetype max_result = 64 * 1024;

bool portable(const QString &token)
{
    static const QRegularExpression pattern{QStringLiteral(R"(\A[A-Za-z0-9_-]+\z)")};
    return pattern.match(token).hasMatch();
}

QString alias(const ToolId &id)
{
    auto prefix = id.name_space;
    prefix.replace(u'.', u'_');
    const auto full = prefix + QStringLiteral("__") + id.name;
    if (full.size() <= 64 && portable(full) && prefix.startsWith(QStringLiteral("native_")))
        return full;
    const auto digest = QCryptographicHash::hash((id.name_space + u'/' + id.name).toUtf8(), QCryptographicHash::Sha256);
    return QStringLiteral("tool_") + QString::fromLatin1(digest.toHex().first(48));
}

const execution::ToolPermission *permission(const execution::Registry::ToolAccess &access, const ToolDescriptor &tool)
{
    const auto it = std::ranges::find(access.permissions, tool.id, &execution::ToolPermission::id);
    if (it == access.permissions.end() || (tool.effects & ~it->effects) ||
        (tool.effects & static_cast<quint32>(ToolEffect::Unknown)))
        return nullptr;
    return &*it;
}

bool same(const ToolDescriptor &a, const ToolDescriptor &b)
{
    return a.id == b.id && a.revision == b.revision && a.effects == b.effects &&
           a.description == b.description && a.input_schema == b.input_schema;
}

qsizetype result_size(const ToolResultContent &result)
{
    if (result.content.size() > 32)
        return -1;
    qsizetype remaining = max_result;
    for (const auto &part : result.content) {
        if (const auto *text = std::get_if<TextContent>(&part)) {
            if (text->text.size() > remaining / 4)
                return -1;
            remaining -= text->text.toUtf8().size();
        } else if (const auto *data = std::get_if<StructuredContent>(&part)) {
            if (!boundedJson(data->value, 6 * remaining, 34))
                return -1;
            remaining -= QJsonDocument(QJsonArray{data->value}).toJson(QJsonDocument::Compact).size();
        } else {
            // The common contract retains these types. Dispatch stays closed until
            // an asset service can validate provenance and storage policy.
            return -1;
        }
        if (remaining < 0)
            return -1;
    }
    return max_result - remaining;
}

} // namespace

void Gateway::addProvider(QString name_space, std::shared_ptr<IToolProvider> provider)
{
    static const QRegularExpression supported{QStringLiteral(
        R"(\A(?:native\.(?:math|time|compute|text|web|discovery)|mcp\.[0-9a-f]{32})\z)")};
    if (!provider || !supported.match(name_space).hasMatch() || providers_.contains(name_space))
        throw std::invalid_argument{"Invalid or duplicate tool provider."};
    providers_.insert(std::move(name_space), std::move(provider));
}

void Gateway::removeProvider(const QString &name_space)
{
    providers_.remove(name_space);
}

void Gateway::forget(ExecutionId execution)
{
    catalogs_.erase(execution.value);
}

bool Gateway::matches(ExecutionId execution, InferenceId inference, const std::vector<ToolDefinition> &definitions) const
{
    const auto it = catalogs_.find(execution.value);
    return it != catalogs_.end() && !it->second->busy && it->second->inference == inference &&
        executions_.toolAccess(execution) &&
        std::ranges::equal(it->second->tools, definitions, [this, &it](const AdvertisedTool &entry, const ToolDefinition &definition) {
            const auto &expected = entry.definition;
            const auto &name_space = entry.descriptor.id.name_space;
            const auto provider = providers_.value(name_space);
            return provider && provider == it->second->origins.value(name_space) && expected.name == definition.name &&
                expected.description == definition.description && expected.inputSchema == definition.inputSchema;
        });
}

QCoro::Task<std::vector<ToolDescriptor>> Gateway::discover(
    const QString &name_space, const std::shared_ptr<IToolProvider> &provider, ExecutionContext context)
{
    auto descriptors = co_await provider->discover(context);
    if (providers_.value(name_space) != provider || descriptors.size() > 32 ||
        context.cancellation.stop_requested() || (context.deadline && Clock::now() >= *context.deadline))
        co_return std::vector<ToolDescriptor>{};

    QSet<QString> seen;
    for (const auto &tool : descriptors) {
        if (tool.id.name_space != name_space || tool.id.name.isEmpty() || tool.id.name.size() > 256 ||
            tool.id.name.contains(QChar::Null) || tool.revision.isEmpty() || tool.revision.size() > 128 ||
            tool.description.size() > 1024 || !supportedSchema(tool.input_schema) || seen.contains(tool.id.name)) {
            LFLOG_TRACE << "Tool catalog rejected invalid descriptor, duplicate identity, or unsupported schema";
            co_return std::vector<ToolDescriptor>{};
        }
        seen.insert(tool.id.name);
    }
    co_return descriptors;
}

QCoro::Task<std::vector<AdvertisedTool>> Gateway::advertise(InferenceId invocation, ExecutionContext context)
{
    std::erase_if(catalogs_, [this](const auto &entry) {
        return !entry.second->busy && !executions_.toolAccess(ExecutionId{entry.first});
    });
    const auto access = executions_.toolAccess(context.id);
    if (!invocation.isValid() || !access || context.cancellation.stop_requested() ||
        (context.deadline && Clock::now() >= *context.deadline) ||
        (catalogs_.size() >= 128 && !catalogs_.contains(context.id.value)))
        throw std::invalid_argument{"Tool catalog unavailable for this execution."};
    auto &entry = catalogs_[context.id.value];
    if (!entry)
        entry = std::make_shared<Catalog>();
    const auto catalog = entry;
    if (catalog->busy || catalog->inference == invocation)
        throw std::invalid_argument{"A tool operation or catalog is already active."};
    QScopedValueRollback busy{catalog->busy, true};
    catalog->inference = {};
    catalog->tools.clear();
    catalog->origins.clear();

    auto deadline = Clock::now() + access->tool_duration;
    if (access->deadline)
        deadline = std::min(deadline, *access->deadline);
    if (context.deadline)
        deadline = std::min(deadline, *context.deadline);
    std::stop_source linked;
    const auto stop = [&linked] { linked.request_stop(); };
    const std::stop_callback registry_stop{access->cancellation, stop};
    const std::stop_callback caller_stop{context.cancellation, stop};
    const ExecutionContext scoped{context.id, linked.get_token(), deadline};
    QSet<QString> aliases;
    qsizetype total_schema_bytes = 0;
    const auto providers = providers_;
    for (auto item = providers.begin(); item != providers.end(); ++item) {
        const auto name_space = item.key();
        if (std::ranges::none_of(access->permissions, [&name_space](const auto &p) { return p.id.name_space == name_space; }))
            continue;
        for (auto &tool : co_await discover(name_space, item.value(), scoped)) {
            if (!permission(*access, tool))
                continue;
            const auto wire_name = alias(tool.id);
            total_schema_bytes += QJsonDocument(tool.input_schema).toJson(QJsonDocument::Compact).size() +
                                  tool.description.toUtf8().size();
            if (aliases.contains(wire_name) || total_schema_bytes > 32 * 1024)
                throw std::invalid_argument{"Tool catalog alias or size limit exceeded."};
            aliases.insert(wire_name);
            ToolDefinition definition{wire_name, tool.description, tool.input_schema};
            catalog->tools.push_back({std::move(tool), std::move(definition)});
            catalog->origins.insert(name_space, item.value());
        }
    }
    const auto current = catalogs_.find(context.id.value);
    if (linked.stop_requested() || Clock::now() >= deadline || current == catalogs_.end() ||
        current->second != catalog)
        throw std::runtime_error{"Tool catalog discovery ended before completion."};
    for (auto item = catalog->origins.begin(); item != catalog->origins.end(); ++item)
        if (providers_.value(item.key()) != item.value())
            throw std::runtime_error{"A tool provider changed during catalog discovery."};
    catalog->inference = invocation;
    co_return std::as_const(catalog->tools);
}

QCoro::Task<ToolResult> Gateway::invoke(ToolInvocation invocation, ExecutionContext context)
{
    auto result = co_await dispatch(invocation, context);
    traceCall(log_, context.id, invocation.inference, invocation.call, result.status, result.detail, result.tool);
    co_return result;
}

QCoro::Task<ToolResult> Gateway::dispatch(const ToolInvocation &invocation, ExecutionContext context)
{
    using Status = ToolResult::Status;
    const auto call_id = invocation.call.callId;
    std::optional<ToolId> audit;
    const auto fail = [&](Status status, const char *detail) -> ToolResult {
        return {{call_id, {}, true}, status, QString::fromLatin1(detail), audit};
    };
    const auto access = executions_.toolAccess(context.id);
    const auto found = catalogs_.find(context.id.value);
    if (!access || found == catalogs_.end() || context.cancellation.stop_requested() ||
        (context.deadline && Clock::now() >= *context.deadline))
        co_return fail(Status::Denied, "Tool execution is inactive.");
    const auto catalog = found->second;
    if (catalog->busy || !invocation.inference.isValid() || catalog->inference != invocation.inference)
        co_return fail(Status::Denied, "Tool call does not belong to the active catalog.");
    if (call_id.isEmpty() || call_id.size() > 128 || !portable(call_id) || catalog->call_ids.contains(call_id))
        co_return fail(Status::Invalid, "Invalid or duplicate tool call ID.");
    QScopedValueRollback busy{catalog->busy, true};
    if (!boundedJson(invocation.call.arguments, 6 * max_arguments, 34))
        co_return fail(Status::LimitExceeded, "Tool arguments exceeded their limit.");
    const auto argument_bytes = QJsonDocument(invocation.call.arguments).toJson(QJsonDocument::Compact).size();
    if (argument_bytes > max_arguments || !executions_.chargeTool(context.id, argument_bytes, true))
        co_return fail(Status::LimitExceeded, "Tool call budget exhausted.");
    catalog->call_ids.insert(call_id);
    const auto it = std::ranges::find_if(catalog->tools, [&invocation](const auto &tool) {
        return tool.definition.name == invocation.call.name;
    });
    if (it == catalog->tools.end())
        co_return fail(Status::Denied, "Tool alias was not advertised.");
    const auto &tool = it->descriptor;
    audit = tool.id;
    const auto allowed = permission(*access, tool);
    if (!allowed)
        co_return fail(Status::Denied, "Tool is not permitted.");
    if (!matchesSchema(invocation.call.arguments, tool.input_schema))
        co_return fail(Status::Invalid, "Tool arguments do not match the advertised schema.");

    auto overall = access->deadline;
    if (context.deadline)
        overall = std::min(overall.value_or(*context.deadline), *context.deadline);
    std::stop_source linked;
    const auto stop = [&linked] { linked.request_stop(); };
    const std::stop_callback registry_stop{access->cancellation, stop};
    const std::stop_callback caller_stop{context.cancellation, stop};
    const auto scope = [&] {
        const auto limit = Clock::now() + access->tool_duration;
        return ExecutionContext{context.id, linked.get_token(), std::min(overall.value_or(limit), limit)};
    };
    const auto provider = providers_.value(tool.id.name_space);
    if (!provider || provider != catalog->origins.value(tool.id.name_space))
        co_return fail(Status::Unavailable, "Tool provider changed or is unavailable.");
    const auto unchanged = [&]() -> QCoro::Task<bool> {
        const auto definitions = co_await discover(tool.id.name_space, provider, scope());
        const auto active = catalogs_.find(context.id.value);
        co_return active != catalogs_.end() && active->second == catalog &&
            std::ranges::any_of(definitions, [&tool](const auto &definition) { return same(definition, tool); });
    };

    try {
        if (!(co_await unchanged()))
            co_return fail(Status::Unavailable, "Tool definition changed or became unavailable.");
        const auto target = provider->prepare(tool.id, invocation.call.arguments);
        if (target.destination.size() > 2048 || target.payload_disclosure.size() > 16 * 1024 ||
            (!target.destination.isEmpty() && !allowed->destinations.contains(target.destination) &&
             !(allowed->public_https && tool.id.name_space == "native.web" && target.destination.startsWith("https://"))) ||
            (target.destination.isEmpty() && !target.payload_disclosure.isEmpty()))
            co_return fail(Status::Denied, "Tool destination or disclosure was not authorized.");
        const bool external = !target.destination.isEmpty() || tool.id.name_space.startsWith(QStringLiteral("mcp."));
        constexpr auto unprivileged = static_cast<quint32>(ToolEffect::RestrictedComputation);
        if (external && target.destination.isEmpty())
            co_return fail(Status::Denied, "Tool has no validated destination.");
        if (allowed->approval_required || external || (tool.effects & ~unprivileged)) {
            const auto authorization = co_await approvals_.request({{}, context.id, invocation.inference, call_id,
                tool.id, tool.revision, target.destination, invocation.call.arguments, tool.effects, target.payload_disclosure,
                access->conversation, access->storage == StoragePolicy::Persistent},
                tool.input_schema, {context.id, linked.get_token(), overall});
            if (!approvals_.current(authorization))
                co_return fail(linked.stop_requested() ? Status::Cancelled : Status::Denied, "Tool approval ended or was denied.");
            if (!(co_await unchanged()) || provider->prepare(tool.id, invocation.call.arguments) != target)
                co_return fail(Status::Denied, "Tool changed after approval.");
            if (!(co_await approvals_.finalize(authorization)) || !(co_await unchanged()) ||
                provider->prepare(tool.id, invocation.call.arguments) != target || !approvals_.current(authorization))
                co_return fail(Status::Denied, "Tool permission changed before dispatch.");
        }
        if (linked.stop_requested() || (overall && Clock::now() >= *overall) || !executions_.toolAccess(context.id))
            co_return fail(Status::Cancelled, "Tool execution ended.");
        const auto dispatch = scope();
        auto result = co_await provider->invoke(tool.id, tool.revision, target, invocation, dispatch);
        if (linked.stop_requested() || !executions_.toolAccess(context.id))
            co_return fail(Status::Cancelled, "Tool execution ended.");
        if (Clock::now() >= *dispatch.deadline)
            co_return fail(Status::LimitExceeded, "Tool deadline exceeded.");
        if (result.result.callId != call_id)
            co_return fail(Status::Failed, "Tool returned an invalid correlation ID.");
        if (result.status != Status::Completed || result.result.error)
            co_return fail(result.status == Status::Completed ? Status::Failed : result.status, "Tool could not complete the request.");
        const auto size = result_size(result.result);
        if (size < 0 || !executions_.chargeTool(context.id, size, false))
            co_return fail(Status::LimitExceeded, "Tool result exceeded its limit or content policy.");
        result.detail.clear();
        result.tool = audit;
        co_return result;
    } catch (const std::exception &) {
        LFLOG_TRACE << "Tool call failed during discovery, preparation, or dispatch";
        co_return fail(linked.stop_requested() ? Status::Cancelled : Status::Failed, "Tool could not complete the request.");
    }
}

} // namespace gloriosus::tools
