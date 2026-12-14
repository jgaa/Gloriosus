#include "web.h"

#include "approvals.h"
#include "search_sources.h"
#include "web_content.h"
#include "../execution/execution_registry.h"
#include "../storage/database_task.h"

#include <gloriosus/logging.h>

#include <QJsonDocument>
#include <QCoreApplication>
#include <QDateTime>

namespace gloriosus::tools {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto web = "native.web";
constexpr auto network = quint32(ToolEffect::NetworkAccess);

QJsonObject schema(QJsonObject properties = {}, QJsonArray required = {})
{
    return {{"type", "object"}, {"additionalProperties", false}, {"properties", properties}, {"required", required}};
}

QJsonObject stringField(int maximum)
{
    return {{"type", "string"}, {"minLength", 1}, {"maxLength", maximum}};
}

QString origin(const QUrl &url)
{
    QUrl authority;
    authority.setScheme(url.scheme());
    authority.setHost(url.host());
    authority.setPort(url.port());
    return authority.toString(QUrl::FullyEncoded);
}

struct PlannedSearch {
    SearchSource source;
    SearchRequest request;
    ProxyRoute route;

    ToolTarget target() const
    {
        const auto method = request.http.json.isEmpty() ? QStringLiteral("GET ") : QStringLiteral("POST ");
        auto disclosure = method + request.url.toString(QUrl::FullyEncoded);
        if (!request.http.json.isEmpty())
            disclosure += u'\n' + QString::fromUtf8(request.http.json);
        return {origin(request.url), disclosure, route.description, route.binding + u'/' + source.id, route.kind,
            source.type->metered ? QStringLiteral("This request may incur metered search charges.") : QString{},
            request.purpose == HttpPurpose::ConfiguredLocalSearch};
    }
};

class SearchWeb final : public IToolProvider {
public:
    SearchWeb(SearchSources &sources, ProxySettings &proxies, Approvals &approvals,
              execution::Registry &executions, std::function<bool()> fetch_enabled, QString database_path)
        : sources_{sources}, proxies_{proxies}, approvals_{approvals}, executions_{executions},
          fetch_enabled_{std::move(fetch_enabled)}, database_path_{std::move(database_path)} {}

    std::vector<ToolDescriptor> builtInTools() const override
    {
        return {
            {{web, "search"}, "Search the web. Use search_sources to discover source IDs. Omit source or use auto for the user’s default.",
                schema({{"query", stringField(512)}, {"source", stringField(64)},
                    {"max_results", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 10}}}}, {"query"}),
                sources_.revision(), network, QCoreApplication::translate("BuiltInTools", "Sends your search words to a selected service and returns matching pages. The service can see those words.")},
            {{web, "search_sources"}, "List enabled usable web search sources and their cost classifications. Local only.", schema(),
                sources_.revision(), 0, QCoreApplication::translate("BuiltInTools", "Lists the search services you can use without contacting them.")},
            {{web, "fetch"}, "Read text from a public HTTPS page. Use search_sources to find search services.",
                schema({{"url", stringField(2048)}}, {"url"}), "2", network,
                QCoreApplication::translate("BuiltInTools", "Asks a website for the text at a link. The website can see the full address you request.")}
        };
    }

    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext) override
    {
        auto result = builtInTools();
        if (!fetch_enabled_())
            result.pop_back();
        if (!std::ranges::any_of(sources_.sources(), &SearchSource::available))
            std::erase_if(result, [](const ToolDescriptor &tool) { return tool.id.name != "fetch"; });
        co_return result;
    }

    QCoro::Task<ToolTarget> prepareTarget(const ToolId &id, const QJsonObject &args,
                                          ExecutionContext context) const override
    {
        if (id.name == "search_sources")
            co_return ToolTarget{};
        if (id.name == "fetch") {
            if (!fetch_enabled_())
                throw std::invalid_argument{"Public fetch is disabled."};
            const auto [url, purpose] = fetchUrl(args.value("url").toString());
            const auto route = co_await proxies_.resolve(ProxyScope::Fetch, {}, url, context);
            validateDestination(url, route, purpose);
            co_return fetchTarget(url, route, purpose, sources_.plainHttpHost());
        }
        const auto entries = candidates(args, context.id);
        LFLOG_TRACE << "Web search target preparation, selection="
                    << (args.value("source").toString().isEmpty() || args.value("source") == "auto" ? "default" : "explicit")
                    << ", eligible sources=" << entries.size();
        for (const auto &source : entries) {
            if (auto plan = co_await planSearch(source, args, context))
                co_return plan->target();
        }
        co_return ToolTarget{.unavailable = QStringLiteral("The selected search source or route is unavailable. Check your search settings.")};
    }

    QCoro::Task<ToolResult> invoke(ToolId id, QString revision, ToolTarget target, ToolInvocation invocation,
                                  ExecutionContext context) override
    {
        if (id.name == "fetch")
            co_return co_await fetch(id, target, invocation, context);
        const auto call = invocation.call.callId;
        if (revision != sources_.revision() || !executions_.toolAccess(context.id))
            co_return failure(call, "The search configuration changed.", ToolResult::Status::Denied);
        if (id.name == "search_sources") {
            const auto result = sources_.discovery(meteredPermitted(context.id));
            co_return ToolResult{{call, {StructuredContent{result}}, false}, ToolResult::Status::Completed};
        }
        const auto args = invocation.call.arguments;
        const auto entries = candidates(args, context.id);
        if (target.destination.isEmpty())
            co_return failure(call, "The selected search source is unavailable. Check your search settings.");
        bool first = true;
        QString last_error = QStringLiteral("No configured search source completed the request.");
        for (const auto &source : entries) {
            requireActive(networkScope(context));
            if (sources_.revision() != revision)
                co_return failure(call, "The search configuration changed.", ToolResult::Status::Denied);
            const auto plan = co_await planSearch(source, args, networkScope(context));
            if (!plan)
                continue;
            const auto prepared = plan->target();
            const bool is_fallback = !first;
            if (first) {
                if (prepared != target)
                    co_return failure(call, "The search destination or route changed.", ToolResult::Status::Denied);
            } else {
                if (!executions_.chargeTool(context.id, prepared.payload_disclosure.toUtf8().size(), true))
                    co_return failure(call, "The search request budget was exhausted.", ToolResult::Status::LimitExceeded);
                const auto authorized = co_await approveFallback(id, revision, invocation, prepared, context);
                if (!authorized)
                    co_return failure(call, "The fallback request was not authorized.", ToolResult::Status::Denied);
            }
            first = false;

            const auto network_scope = networkScope(context);
            const auto check = [&]() -> QCoro::Task<void> {
                const auto actual = co_await planSearch(source, args, network_scope);
                if (sources_.revision() != revision || !actual || actual->target() != prepared)
                    throw std::runtime_error{"The approved search configuration changed."};
            };
            LFLOG_TRACE << "Web search dispatch, provider type=" << source.type->key << ", fallback=" << is_fallback;
            const auto limit = args.value("max_results").toInt(5);
            const auto start = Clock::now();
            QJsonObject output;
            QString hidden;
            bool succeeded = false;
            try {
                if (QLatin1String(source.type->key) == "wikipedia") {
                    if (wiki_request_ && start - *wiki_request_ < 1s)
                        throw std::runtime_error{"Wikipedia search is limited to one request per second."};
                    wiki_request_ = start;
                }
                const auto response = co_await controlledHttps(plan->request.url, plan->route,
                    plan->request.purpose, source.credential, network_scope, check, plan->request.http);
                output = searchContent(source, response, limit, &hidden);
                succeeded = true;
            } catch (const std::exception &error) {
                // Both the controlled transport and provider parsers emit fixed text only.
                last_error = QString::fromUtf8(error.what()).left(256);
                if (QLatin1String(source.type->key) == "duckduckgo" &&
                    (last_error.contains("HTTP 403") || last_error.contains("HTTP 429") || last_error.contains("HTTP 202")))
                    last_error = QStringLiteral("DuckDuckGo blocked the request or returned a CAPTCHA.");
            }
            requireActive(networkScope(context));
            const auto latency = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
            co_await record(context.id, source.id, succeeded, latency);
            if (!succeeded) {
                LFLOG_ERROR << "Web search provider attempt failed, type=" << source.type->key;
                continue;
            }
            output.insert("latency_ms", qint64(latency.count()));
            ContentPolicy policy{source.type->retention, {QString::fromLatin1(source.type->key) + u'/' + source.id}};
            policy.restrictWith(context.input_policy);
            co_return co_await deliver(std::move(output), std::move(policy), id, invocation, context, std::move(hidden));
        }
        co_return failure(call, last_error);
    }

private:
    ExecutionContext networkScope(ExecutionContext context) const
    {
        const auto access = executions_.toolAccess(context.id);
        if (!access)
            throw std::runtime_error{"The web tool execution ended."};
        const auto limit = Clock::now() + std::min(access->tool_duration, std::chrono::milliseconds{8s});
        context.deadline = std::min(context.deadline.value_or(limit), limit);
        return context;
    }

    static ToolResult failure(const QString &call, QString detail, ToolResult::Status status = ToolResult::Status::Failed)
    {
        return {{call, {}, true}, status, std::move(detail)};
    }

    std::pair<QUrl, HttpPurpose> fetchUrl(const QString &input) const
    {
        if (QUrl(input).scheme() != "http")
            return {publicUrl(input), HttpPurpose::PublicFetch};
        const auto url = publicUrl(input, true);
        if (sources_.plainHttpHost().isEmpty() || url.host(QUrl::FullyEncoded) != sources_.plainHttpHost())
            throw std::invalid_argument{"Plain HTTP fetch requires an explicitly configured exact hostname."};
        return {url, HttpPurpose::PublicHttpFetch};
    }

    static ToolTarget fetchTarget(const QUrl &url, const ProxyRoute &route, HttpPurpose purpose, const QString &http_host)
    {
        const bool plain = purpose == HttpPurpose::PublicHttpFetch;
        return {origin(url), QStringLiteral("GET ") + url.toString(QUrl::FullyEncoded), route.description,
            plain ? route.binding + u'/' + http_host : route.binding, route.kind, {}, false, plain};
    }

    std::optional<execution::ToolPermission> searchPermission(ExecutionId id) const
    {
        const auto access = executions_.toolAccess(id);
        if (!access)
            return {};
        for (const auto &permission : access->permissions)
            if (permission.id == ToolId{web, "search"})
                return permission;
        return {};
    }

    bool meteredPermitted(ExecutionId id) const
    {
        const auto permission = searchPermission(id);
        return permission && (permission->effects & quint32(ToolEffect::FinancialCost));
    }

    QList<SearchSource> candidates(const QJsonObject &args, ExecutionId execution) const
    {
        const auto requested = args.value("source").toString();
        QStringList ids;
        if (requested.isEmpty() || requested == "auto") {
            ids.append(sources_.defaultId());
            ids.append(sources_.fallbackIds().mid(0, 2));
        } else {
            ids.append(requested);
        }
        ids.removeDuplicates();
        QList<SearchSource> result;
        for (const auto &id : ids) {
            auto source = sources_.get(id);
            if (source.available() && (!source.type->metered || meteredPermitted(execution)))
                result.append(std::move(source));
        }
        return result;
    }

    QCoro::Task<std::optional<PlannedSearch>> planSearch(const SearchSource &source, const QJsonObject &args,
                                                       ExecutionContext context) const
    {
        const auto permission = searchPermission(context.id);
        if (!permission)
            co_return std::nullopt;
        try {
            auto request = searchRequest(source, args.value("query").toString(), args.value("max_results").toInt(5));
            auto route = co_await proxies_.resolve(ProxyScope::SearchInstance, source.id, request.url, context);
            validateDestination(request.url, route, request.purpose);
            if (!(permission->network_routes & quint32(route.kind)) ||
                (!permission->destinations.contains(origin(request.url)) && !(permission->public_https && (request.url.scheme() == "https" ||
                    request.purpose == HttpPurpose::ConfiguredLocalSearch))))
                co_return std::nullopt;
            co_return PlannedSearch{source, std::move(request), std::move(route)};
        } catch (const std::exception &) {
            requireActive(context);
            co_return std::nullopt;
        }
    }

    QCoro::Task<bool> approveFallback(const ToolId &id, const QString &revision, const ToolInvocation &invocation,
                                    const ToolTarget &target, ExecutionContext context)
    {
        const auto access = executions_.toolAccess(context.id);
        if (!access)
            co_return false;
        const auto permission = co_await approvals_.request({.execution = context.id, .inference = invocation.inference,
            .call_id = invocation.call.callId, .tool = id, .revision = revision,
            .destination = target.destination, .arguments = invocation.call.arguments,
            .effects = network | (target.cost_notice.isEmpty() ? 0u : quint32(ToolEffect::FinancialCost)),
            .payload_disclosure = target.cost_notice + u'\n' + target.payload_disclosure, .conversation = access->conversation,
            .persistent_chat = access->storage == StoragePolicy::Persistent, .route_description = target.route_description,
            .route_binding = target.route_binding, .input_retention = context.input_policy.retention,
            .one_shot_only = true,
            .approval_reasons = {QStringLiteral("A separate search source is being used as a fallback")}}, {}, context);
        if (!approvals_.current(permission))
            co_return false;
        co_return co_await approvals_.finalize(permission);
    }

    QCoro::Task<void> record(ExecutionId id, const QString &source, bool success, std::chrono::milliseconds latency)
    {
        const auto access = executions_.toolAccess(id);
        if (database_path_.isEmpty() || !access || access->storage != StoragePolicy::Persistent)
            co_return;
        try {
            co_await storage::database_task(database_path_, "record web search statistics", storage::Access::Write,
                [source, success, latency](storage::Database &db) {
                    db.write("INSERT INTO web_search_statistics(source_id, timestamp, success, latency_ms) VALUES (?, ?, ?, ?)",
                        source, QDateTime::currentMSecsSinceEpoch(), int(success), qint64(latency.count()));
                });
        } catch (const std::exception &) {
            LFLOG_ERROR << "Could not record web search statistics";
        }
    }

    QCoro::Task<ToolResult> deliver(QJsonObject output, ContentPolicy policy, ToolId id,
                                  const ToolInvocation &invocation, ExecutionContext context, QString hidden = {})
    {
        const auto access = executions_.toolAccess(context.id);
        if (!access)
            co_return failure(invocation.call.callId, "The execution ended.", ToolResult::Status::Cancelled);
        const auto revision = sources_.revision();
        std::optional<DocumentResult> document;
        try {
            document = co_await reviewWebContent(std::move(output), std::move(policy), std::move(id), invocation, context,
                &approvals_, access->conversation, access->storage, [&] { executions_.cancel(context.id); }, std::move(hidden));
        } catch (const std::exception &) {
            co_return failure(invocation.call.callId, "The response failed structural validation or exceeded the content limit.");
        }
        if (!document || !executions_.toolAccess(context.id) || revision != sources_.revision() ||
            (invocation.call.arguments.contains("url") && !fetch_enabled_()))
            co_return failure(invocation.call.callId, "External content was withheld after security review.");
        co_return ToolResult{{invocation.call.callId, std::get<std::vector<ToolResultPart>>(std::move(document->content)), false,
            std::move(document->policy)}, ToolResult::Status::Completed};
    }

    QCoro::Task<ToolResult> fetch(const ToolId &id, const ToolTarget &target,
                                const ToolInvocation &invocation, ExecutionContext context)
    {
        const auto input = invocation.call.arguments.value("url").toString();
        const auto [url, purpose] = fetchUrl(input);
        const auto network_scope = networkScope(context);
        const auto route = co_await proxies_.resolve(ProxyScope::Fetch, {}, url, network_scope);
        if (!fetch_enabled_() || fetchTarget(url, route, purpose, sources_.plainHttpHost()) != target)
            co_return failure(invocation.call.callId, "The fetch route changed.", ToolResult::Status::Denied);
        const auto check = [&]() -> QCoro::Task<void> {
            const auto current = co_await proxies_.resolve(ProxyScope::Fetch, {}, url, network_scope);
            if (!fetch_enabled_() || fetchTarget(url, current, purpose, sources_.plainHttpHost()) != target)
                throw std::runtime_error{"The approved fetch route changed."};
        };
        const auto response = co_await controlledHttps(url, route, purpose, {}, network_scope, check);
        const auto text = externalText(response.body);
        if (response.media_type == "application/json" && QJsonDocument::fromJson(response.body).isNull())
            co_return failure(invocation.call.callId, "The page returned invalid JSON.");
        const bool wiki = purpose == HttpPurpose::PublicFetch && url.host().endsWith(".wikipedia.org") && url.path().startsWith("/w/rest.php/v1/page/");
        ContentPolicy policy{wiki ? ContentRetention::PersistentAllowed : ContentRetention::ExecutionOnly,
            {wiki ? QStringLiteral("wikipedia") : QStringLiteral("public-web")}};
        policy.restrictWith(context.input_policy);
        QJsonObject result{{"trust", "untrusted"}, {"source_id", policy.providers.front()}, {"url", url.toString(QUrl::FullyEncoded)},
            {"content_type", QString::fromLatin1(response.media_type)},
            {"text", response.media_type == "text/html" ? htmlText(text) : text}};
        if (wiki) {
            result.insert("attribution", "Wikipedia contributors. See the article for applicable attribution and license.");
            const auto page = url.path(QUrl::FullyEncoded).sliced(QStringLiteral("/w/rest.php/v1/page/").size());
            result.insert("article", origin(url) + QStringLiteral("/wiki/") + page.section(u'/', 0, 0));
        }
        const auto hidden = response.media_type == "text/html" ? htmlEvidence(text) : QString{};
        co_return co_await deliver(std::move(result), std::move(policy), id, invocation, context, hidden);
    }

    SearchSources &sources_;
    ProxySettings &proxies_;
    Approvals &approvals_;
    execution::Registry &executions_;
    std::function<bool()> fetch_enabled_;
    QString database_path_;
    std::optional<Clock::time_point> wiki_request_;
};

} // namespace

std::shared_ptr<IToolProvider> searchWeb(SearchSources &sources, ProxySettings &proxies, Approvals &approvals,
    execution::Registry &executions, std::function<bool()> fetch_enabled, QString database_path)
{
    return std::make_shared<SearchWeb>(sources, proxies, approvals, executions, std::move(fetch_enabled),
                                        std::move(database_path));
}

} // namespace gloriosus::tools
