#include "search_sources.h"

#include "web_content.h"

#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>

#include <limits>
#include <stdexcept>

namespace gloriosus::tools {
namespace {

constexpr SearchType types_list[]{
    {"duckduckgo", "DuckDuckGo", "General web results from the public HTML search page.", ContentRetention::ExecutionOnly},
    {"searxng", "SearXNG", "Web results from your configured metasearch server.", ContentRetention::ExecutionOnly},
    {"wikipedia", "Wikipedia", "Articles from a selected Wikipedia edition.", ContentRetention::PersistentAllowed},
    {"brave", "Brave Search", "Web excerpts from the Brave LLM Context API.", ContentRetention::ExecutionOnly, true},
    {"cloudflare", "Cloudflare Web Search", "Web results from a configured Cloudflare AI Gateway.", ContentRetention::ExecutionOnly, true},
    {"exa", "Exa", "Web results via the keyless Exa MCP search tool.", ContentRetention::ExecutionOnly},
};

bool match(const QString &value, const char *pattern)
{
    return QRegularExpression{QString::fromLatin1(pattern)}.match(value).hasMatch();
}

QString instanceKey(const QString &id)
{
    if (!match(id, R"(\A[a-f0-9]{32}\z)"))
        throw std::invalid_argument{"Invalid search source ID."};
    return QStringLiteral("instances/") + id + u'/';
}

QString credentialScope(const SearchType &type, const QString &account)
{
    const auto key = QString::fromLatin1(type.key);
    return key == "cloudflare" ? key + u'/' + account.toLower() : key;
}

void checkSettings(QSettings &settings)
{
    settings.sync();
    if (settings.status() != QSettings::NoError)
        throw std::runtime_error{"Could not save search settings."};
}

QString freshId()
{
    auto id = QUuid::createUuid().toString(QUuid::Id128);
    return id;
}

const SearchType *typeFor(const QString &key)
{
    const auto it = std::ranges::find_if(types_list, [&](const auto &type) { return key == QLatin1String(type.key); });
    return it == std::end(types_list) ? nullptr : it;
}

void checkEndpoint(const QString &endpoint, bool local)
{
    const QUrl url{endpoint, QUrl::StrictMode};
    if (url.hasQuery() || endpoint.size() > 1024)
        throw std::invalid_argument{"The SearXNG endpoint must exclude query parameters."};
    validateDestination(url, {}, local ? HttpPurpose::ConfiguredLocalSearch : HttpPurpose::ScopedService);
}

[[noreturn]] void malformed()
{
    throw std::runtime_error{"The search provider returned an unsupported response."};
}

QJsonArray array(const QJsonValue &value)
{
    if (!value.isArray() || value.toArray().size() > 100)
        malformed();
    return value.toArray();
}

QString field(const QJsonObject &item, const char *name, bool optional = false)
{
    const auto value = item.value(QLatin1String(name));
    if (optional && (value.isNull() || value.isUndefined()))
        return {};
    if (!value.isString() || value.toString().contains(QChar::Null))
        malformed();
    return value.toString().normalized(QString::NormalizationForm_C);
}

QString safeResultUrl(const QString &input)
{
    const QUrl url{input, QUrl::StrictMode};
    if (!url.isValid() || input.size() > 4096 || url.host().isEmpty() || url.authority().contains(u'@') ||
        (url.scheme() != "https" && url.scheme() != "http"))
        malformed();
    return url.toString(QUrl::FullyEncoded);
}

QJsonObject item(const SearchSource &source, QString title, QString url, QString snippet)
{
    if (title.size() > 2048 || snippet.size() > 24 * 1024)
        malformed();
    return {{"source_id", source.id}, {"title", std::move(title)},
        {"url", safeResultUrl(url)}, {"snippet", std::move(snippet)}};
}

QJsonObject jsonResponse(const HttpResponse &response)
{
    auto body = response.body;
    if (response.media_type == "text/event-stream") {
        // Only accept one JSON-RPC response event. Ignore bounded SSE comments/metadata.
        body.clear();
        for (auto line : response.body.split('\n')) {
            if (line.endsWith('\r'))
                line.chop(1);
            if (line.startsWith("data:")) {
                if (!body.isEmpty())
                    malformed();
                body = line.sliced(5).trimmed();
            }
        }
    }
    externalText(body);
    const auto parsed = QJsonDocument::fromJson(body);
    if (!parsed.isObject())
        malformed();
    return parsed.object();
}

QJsonArray exaRows(const QJsonObject &payload, QJsonObject &result)
{
    const auto value = payload.value("result");
    const auto envelope = value.toObject();
    if (payload.value("jsonrpc") != "2.0" || payload.value("id") != QJsonValue(1) ||
        payload.contains("error") || !value.isObject() ||
        (envelope.contains("isError") && envelope.value("isError") != QJsonValue(false)))
        malformed();

    if (envelope.contains("structuredContent"))
        return array(envelope.value("structuredContent").toObject().value("results"));

    // Exa's hosted tool normally returns one formatted MCP text block.
    const auto content = array(envelope.value("content"));
    if (content.size() != 1 || content.first().toObject().value("type") != "text")
        malformed();
    auto text = field(content.first().toObject(), "text");
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    if (text.startsWith(QLatin1String("Note: "))) {
        const auto end = text.indexOf(QStringLiteral("\n\n"));
        if (end < 0)
            malformed();
        QJsonArray notices;
        for (const auto &line : text.left(end).split(u'\n')) {
            if (!line.startsWith(QLatin1String("Note: ")))
                malformed();
            notices.append(line.sliced(6));
        }
        result.insert("notices", notices);
        text = text.sliced(end + 2);
    }

    if (text == "No search results found. Please try a different query.")
        return {};

    static const QRegularExpression separator{R"(\n\n---\n\n(?=Title: [^\n]*\nURL: ))"};
    static const QRegularExpression entry{
        R"(\ATitle: ([^\n]*)\nURL: ([^\n]+)\nPublished: ([^\n]*)\nAuthor: ([^\n]*)(?:\n(?:Highlights:\n|Text: )(.*))?\z)",
        QRegularExpression::DotMatchesEverythingOption};
    QJsonArray rows;
    const auto sections = text.split(separator);
    if (sections.size() > 100)
        malformed();
    for (const auto &section : sections) {
        const auto match = entry.match(section);
        if (!match.hasMatch())
            malformed();
        QJsonObject row{{"title", match.captured(1)}, {"url", match.captured(2)}, {"text", match.captured(5)}};
        if (const auto published = match.captured(3); published != "N/A")
            row.insert("publishedDate", published);
        if (const auto author = match.captured(4); author != "N/A")
            row.insert("author", author);
        rows.append(row);
    }
    return rows;
}

QJsonArray duckResults(const SearchSource &source, const HttpResponse &response, int limit)
{
    const auto html = externalText(response.body);
    static const QRegularExpression challenge{R"((?:anomaly-modal|challenge-form|captcha-form|bots use DuckDuckGo))",
        QRegularExpression::CaseInsensitiveOption};
    if (challenge.match(html).hasMatch())
        throw std::runtime_error{"DuckDuckGo blocked the request or returned a CAPTCHA."};
    static const QRegularExpression link{
        R"RE(<a\b[^>]*\bclass=["'][^"']*\bresult__a\b[^"']*["'][^>]*\bhref=["']([^"']+)["'][^>]*>(.*?)</a>)RE",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption};
    static const QRegularExpression snippet{
        R"RE(<(?:a|div)\b[^>]*\bclass=["'][^"']*\bresult__snippet\b[^"']*["'][^>]*>(.*?)</(?:a|div)>)RE",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption};
    auto links = link.globalMatch(html);
    QJsonArray rows;
    auto current = links.hasNext() ? links.next() : QRegularExpressionMatch{};
    while (current.hasMatch() && rows.size() < limit) {
        const auto next = links.hasNext() ? links.next() : QRegularExpressionMatch{};
        auto url = current.captured(1).replace(QStringLiteral("&amp;"), QStringLiteral("&"));
        const QUrl href = QUrl("https://duckduckgo.com").resolved(QUrl(url));
        if (href.host() == "duckduckgo.com" && href.path() == "/l/")
            url = QUrlQuery(href).queryItemValue("uddg", QUrl::FullyDecoded);
        const auto end = next.hasMatch() ? next.capturedStart() : html.size();
        const auto description = snippet.match(html.mid(current.capturedEnd(), end - current.capturedEnd()));
        rows.append(item(source, htmlText(current.captured(2)), url, htmlText(description.captured(1))));
        current = next;
    }
    if (rows.isEmpty() && !html.contains("no-results"))
        malformed();
    return rows;
}

} // namespace

std::span<const SearchType> SearchSources::types() { return types_list; }

SearchSources::SearchSources(const QString &settings_path, const QString &credentials_path)
    : settings_{settings_path, QSettings::IniFormat}, credentials_{credentials_path, QSettings::IniFormat}
{
    settings_.setFallbacksEnabled(false);
    credentials_.setFallbacksEnabled(false);
    if (settings_.contains("default")) {
        // Older profiles seeded blank placeholders for types now offered by Add provider.
        const auto fallback = fallbackIds();
        bool removed = false;
        for (const auto &source : sources()) {
            const auto key = instanceKey(source.id);
            if (!source.configured() && source.id != defaultId() && !fallback.contains(source.id) &&
                source.name == QLatin1String(source.type->name) && !settings_.contains(key + "edition")) {
                settings_.remove(key.chopped(1));
                removed = true;
            }
        }
        if (removed) {
            settings_.setValue("revision", freshId());
            checkSettings(settings_);
        }
        return;
    }
    for (const auto &type : types()) {
        const QLatin1String name(type.key);
        const bool enabled = name == "duckduckgo" || name == "exa" || name == "wikipedia";
        const bool preferred = name == QLatin1String(GLORIOSUS_DEFAULT_SEARCH_PROVIDER);
        if (!enabled && !preferred)
            continue;
        const auto id = freshId();
        const auto key = instanceKey(id);
        settings_.setValue(key + "type", QString::fromLatin1(type.key));
        settings_.setValue(key + "name", QString::fromLatin1(type.name));
        settings_.setValue(key + "enabled", enabled);
        if (preferred)
            settings_.setValue("default", id);
    }
    checkSettings(settings_);
}

bool SearchSource::configured() const
{
    if (!type || name.simplified().isEmpty() || name.size() > 80)
        return false;
    const QLatin1String key(type->key);
    if (type->metered && (!metered || !match(QString::fromLatin1(credential), R"(\A[A-Za-z0-9_.~+/=-]{1,2048}\z)")))
        return false;
    if (key == "searxng") {
        try {
            checkEndpoint(endpoint, local);
        } catch (const std::invalid_argument &) {
            return false;
        }
    }
    if (key == "wikipedia")
        return match(edition, R"(\A[a-z][a-z0-9-]{0,20}\z)");
    if (key == "cloudflare")
        return match(account, R"(\A[a-fA-F0-9]{32}\z)") && match(gateway, R"(\A[A-Za-z0-9_-]{1,64}\z)") &&
            (upstream == "ceramic" || upstream == "exa" || upstream == "linkup");
    return true;
}

QList<SearchSource> SearchSources::sources() const
{
    settings_.beginGroup("instances");
    const auto ids = settings_.childGroups();
    settings_.endGroup();
    QList<SearchSource> result;
    for (const auto &id : ids) {
        auto source = get(id);
        if (source.type)
            result.append(std::move(source));
    }
    std::ranges::sort(result, {}, &SearchSource::name);
    return result;
}

SearchSource SearchSources::get(const QString &id) const
{
    if (!match(id, R"(\A[a-f0-9]{32}\z)"))
        return {};
    const auto key = instanceKey(id);
    const auto *type = typeFor(settings_.value(key + "type").toString());
    const auto account = settings_.value(key + "account").toString();
    const auto prefix = id + u'/';
    QByteArray credential;
    if (type && type->metered && credentials_.value(prefix + "scope").toString() == credentialScope(*type, account))
        credential = credentials_.value(prefix + "secret").toByteArray();
    return {id, type, settings_.value(key + "name").toString(),
        settings_.value(key + "endpoint").toString(), account,
        settings_.value(key + "upstream", "ceramic").toString(), settings_.value(key + "gateway", "default").toString(),
        settings_.value(key + "edition", "en").toString(), std::move(credential),
        settings_.value(key + "enabled").toBool(), settings_.value(key + "metered").toBool(),
        settings_.value(key + "local").toBool()};
}

QString SearchSources::defaultId() const { return settings_.value("default").toString(); }
QStringList SearchSources::fallbackIds() const { return settings_.value("fallback").toStringList(); }
QString SearchSources::revision() const { return settings_.value("revision", "1").toString(); }

QString SearchSources::plainHttpHost() const { return settings_.value("plain_http_host").toString(); }

void SearchSources::setPlainHttpHost(const QString &host)
{
    const auto requested = host.trimmed().toLower();
    if (!requested.isEmpty()) {
        const auto url = publicUrl(QStringLiteral("http://") + requested, true);
        if (url.host(QUrl::FullyEncoded) != requested || !url.path().isEmpty() || url.hasQuery() ||
            url.port() != -1 || QHostAddress{requested}.protocol() != QAbstractSocket::UnknownNetworkLayerProtocol)
            throw std::invalid_argument{"Enter a public DNS hostname without a scheme, port or path."};
    }
    settings_.setValue("plain_http_host", requested);
    settings_.setValue("revision", freshId());
    checkSettings(settings_);
}

void SearchSources::setSelection(const QString &id, const QStringList &fallback)
{
    if (!get(id).type || fallback.size() > 2)
        throw std::invalid_argument{"Choose a configured default and at most two fallback sources."};
    QStringList seen{id};
    for (const auto &source : fallback) {
        const auto entry = get(source);
        if (!entry.type || seen.contains(source) || QLatin1String(entry.type->key) == "wikipedia")
            throw std::invalid_argument{"Choose distinct general web sources for fallback."};
        seen.append(source);
    }
    settings_.setValue("default", id);
    settings_.setValue("fallback", fallback);
    settings_.setValue("revision", freshId());
    checkSettings(settings_);
}

QString SearchSources::save(const QString &id, const QVariantMap &form, QByteArray credential, bool clear)
{
    const auto existing = get(id);
    const auto *type = existing.type ? existing.type : typeFor(form.value("type").toString());
    const auto name = form.value("name").toString().simplified();
    if ((!id.isEmpty() && !existing.type) || !type || name.isEmpty() || name.size() > 80 ||
        (!credential.isEmpty() && (!type->metered || !match(QString::fromLatin1(credential), R"(\A[A-Za-z0-9_.~+/=-]{1,2048}\z)"))))
        throw std::invalid_argument{"Invalid search provider settings."};
    if (id.isEmpty() && sources().size() >= 32)
        throw std::invalid_argument{"The profile can contain up to 32 search sources."};
    const auto key = QLatin1String(type->key);
    const auto endpoint = form.value("endpoint").toString().trimmed();
    const auto local = form.value("local").toBool();
    const auto account = form.value("account").toString().trimmed();
    const auto gateway = form.value("gateway", "default").toString();
    const auto edition = form.value("edition", "en").toString().toLower();
    const auto upstream = form.value("upstream", "ceramic").toString();
    if (key == "searxng" && !endpoint.isEmpty())
        checkEndpoint(endpoint, local);
    if ((key == "wikipedia" && !match(edition, R"(\A[a-z][a-z0-9-]{0,20}\z)")) ||
        (key == "cloudflare" && ((!account.isEmpty() && !match(account, R"(\A[a-fA-F0-9]{32}\z)")) ||
         !match(gateway, R"(\A[A-Za-z0-9_-]{1,64}\z)") || (upstream != "ceramic" && upstream != "exa" && upstream != "linkup"))))
        throw std::invalid_argument{"The provider-specific fields are invalid."};
    const auto instance = id.isEmpty() ? freshId() : id;
    const auto path = instanceKey(instance);
    if (clear || (key == "cloudflare" && !existing.account.isEmpty() && account != existing.account))
        credentials_.remove(instance);
    if (!credential.isEmpty()) {
        QFile file(credentials_.fileName());
        if (!file.exists()) {
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                throw std::runtime_error{"Could not create search credential storage."};
            file.close();
        }
#ifdef Q_OS_UNIX
        if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            throw std::runtime_error{"Could not restrict search credential permissions."};
#endif
        credentials_.setValue(instance + "/scope", credentialScope(*type, account));
        credentials_.setValue(instance + "/secret", credential);
    }
    checkSettings(credentials_);
    settings_.setValue(path + "type", QString::fromLatin1(type->key));
    settings_.setValue(path + "name", name);
    settings_.setValue(path + "metered", type->metered && form.value("metered").toBool());
    settings_.setValue(path + "endpoint", key == "searxng" ? endpoint : QString{});
    settings_.setValue(path + "local", key == "searxng" && local);
    settings_.setValue(path + "account", key == "cloudflare" ? account : QString{});
    settings_.setValue(path + "upstream", upstream);
    settings_.setValue(path + "gateway", gateway);
    settings_.setValue(path + "edition", edition);
    settings_.setValue(path + "enabled", form.value("enabled", key == "searxng").toBool() && get(instance).configured());
    settings_.setValue("revision", freshId());
    checkSettings(settings_);
    return instance;
}

void SearchSources::setEnabled(const QString &id, bool enabled)
{
    const auto source = get(id);
    if (!source.type)
        throw std::invalid_argument{"The search provider no longer exists."};
    if (enabled && !source.configured())
        throw std::invalid_argument{"Complete the provider configuration before enabling it."};
    if (enabled == source.enabled)
        return;
    settings_.setValue(instanceKey(id) + "enabled", enabled);
    settings_.setValue("revision", freshId());
    checkSettings(settings_);
}

void SearchSources::remove(const QString &id)
{
    const auto key = instanceKey(id);
    credentials_.remove(id);
    checkSettings(credentials_);
    settings_.remove(key.chopped(1));
    auto fallback = fallbackIds();
    fallback.removeAll(id);
    settings_.setValue("fallback", fallback);
    settings_.setValue("revision", freshId());
    checkSettings(settings_);
}

QJsonObject SearchSources::discovery(bool permit_metered) const
{
    QJsonArray rows;
    auto preferred = defaultId();
    for (const auto &source : sources()) {
        if (!source.available() || (source.type->metered && !permit_metered))
            continue;
        QJsonArray capabilities{"indexed_results"};
        if (QLatin1String(source.type->key) == "wikipedia")
            capabilities.append("encyclopedia");
        rows.append(QJsonObject{{"id", source.id}, {"name", source.name}, {"description", source.type->description},
            {"capabilities", capabilities}, {"cost", source.type->metered ? "metered" :
                 QLatin1String(source.type->key) == "searxng" ? "server-managed" : "keyless"}});
    }
    return {{"default", preferred}, {"sources", rows}};
}

SearchRequest searchRequest(const SearchSource &source, const QString &query, int limit)
{
    if (!source.available() || query.trimmed().isEmpty() || query.contains(QChar::Null) || query.size() > 512 || limit < 1 || limit > 10)
        throw std::invalid_argument{"The selected search source is unavailable or parameters are invalid."};
    const QLatin1String type(source.type->key);
    SearchRequest result;
    QUrlQuery params;
    QJsonObject body;
    if (type == "duckduckgo") {
        result.url = QUrl("https://html.duckduckgo.com/html/");
        result.http.format = HttpFormat::Html;
        params.addQueryItem("q", query);
    } else if (type == "searxng") {
        checkEndpoint(source.endpoint, source.local);
        result.url = QUrl(source.endpoint, QUrl::StrictMode);
        if (source.local)
            result.purpose = HttpPurpose::ConfiguredLocalSearch;
        params.addQueryItem("q", query);
        params.addQueryItem("format", "json");
    } else if (type == "wikipedia") {
        if (!match(source.edition, R"(\A[a-z][a-z0-9-]{0,20}\z)"))
            throw std::invalid_argument{"The Wikipedia language edition is invalid."};
        result.url = QUrl(QStringLiteral("https://%1.wikipedia.org/w/rest.php/v1/search/page").arg(source.edition));
        params.addQueryItem("q", query);
        params.addQueryItem("limit", QString::number(limit));
    } else if (type == "brave") {
        result.url = QUrl("https://api.search.brave.com/res/v1/llm/context");
        result.http.authentication = HttpCredential::BraveKey;
        body = {{"q", query}, {"maximum_number_of_urls", limit}, {"maximum_number_of_tokens", 2048}};
    } else if (type == "cloudflare") {
        if (!match(source.gateway, R"(\A[A-Za-z0-9_-]{1,64}\z)") ||
            (source.upstream != "ceramic" && source.upstream != "exa" && source.upstream != "linkup"))
            throw std::invalid_argument{"The Cloudflare gateway or upstream is invalid."};
        result.url = QUrl(QStringLiteral("https://api.cloudflare.com/client/v4/accounts/%1/ai/websearch").arg(source.account));
        body = {{"query", query}, {"limit", limit}, {"provider", source.upstream},
            {"options", QJsonObject{{"gateway", QJsonObject{{"id", source.gateway}}}}}};
    } else if (type == "exa") {
        result.url = QUrl("https://mcp.exa.ai/mcp?tools=web_search_exa");
        result.http.format = HttpFormat::Mcp;
        body = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params",
            QJsonObject{{"name", "web_search_exa"}, {"arguments", QJsonObject{{"query", query}, {"numResults", limit}}}}}};
    }
    if (!params.isEmpty()) {
        // QUrlQuery does not escape plus signs, which form-query parsers treat as spaces.
        QByteArray encoded;
        for (const auto &[name, value] : params.queryItems()) {
            if (!encoded.isEmpty())
                encoded += '&';
            encoded += QUrl::toPercentEncoding(name) + '=' + QUrl::toPercentEncoding(value);
        }
        result.url.setQuery(QString::fromLatin1(encoded), QUrl::StrictMode);
    }
    if (!body.isEmpty())
        result.http.json = QJsonDocument(body).toJson(QJsonDocument::Compact);
    return result;
}

QJsonObject searchContent(const SearchSource &source, const HttpResponse &response, int limit, QString *hidden_evidence)
{
    const QLatin1String type(source.type->key);
    QJsonObject result{{"trust", "untrusted"}, {"source_id", source.id}, {"status", "completed"}};
    if (type == "duckduckgo") {
        if (hidden_evidence)
            *hidden_evidence = htmlEvidence(externalText(response.body));
        result.insert("results", duckResults(source, response, limit));
        return result;
    }
    const auto payload = jsonResponse(response);
    QJsonArray rows;
    if (type == "searxng")
        rows = array(payload.value("results"));
    else if (type == "wikipedia")
        rows = array(payload.value("pages"));
    else if (type == "brave")
        rows = array(payload.value("grounding").toObject().value("generic"));
    else if (type == "cloudflare")
        rows = array(payload.value("items"));
    else if (type == "exa")
        rows = exaRows(payload, result);
    if (type == "searxng") {
        if (!payload.value("unresponsive_engines").toArray().isEmpty())
            result.insert("status", "partial");
        if (payload.contains("answers")) {
            QJsonArray answers;
            for (const auto &answer : array(payload.value("answers"))) {
                if (answers.size() == limit)
                    break;
                const auto text = answer.isString() ? answer.toString() : field(answer.toObject(), "answer", true);
                if (!text.isEmpty())
                    answers.append(QJsonObject{{"source_id", source.id}, {"kind", "provider_answer"}, {"text", text}});
            }
            if (!answers.isEmpty())
                result.insert("answers", answers);
        }
    }
    if (type == "cloudflare") {
        const auto provider_latency = payload.value("metadata").toObject().value("latencyMs").toDouble(-1);
        if (provider_latency >= 0 && provider_latency <= 60'000)
            result.insert("provider_latency_ms", provider_latency);
    }
    QJsonArray normalized;
    for (const auto &row : rows) {
        if (normalized.size() == limit)
            break;
        if (!row.isObject())
            malformed();
        const auto entry = row.toObject();
        QString url;
        QString snippet;
        if (type == "wikipedia") {
            const auto key = QUrl::toPercentEncoding(field(entry, "key"));
            url = QStringLiteral("https://%1.wikipedia.org/w/rest.php/v1/page/%2/html")
                .arg(source.edition, QString::fromLatin1(key));
            const auto excerpt = field(entry, "excerpt");
            if (hidden_evidence)
                *hidden_evidence += htmlEvidence(excerpt);
            snippet = htmlText(excerpt);
        } else {
            url = field(entry, "url");
            if (type == "brave" || type == "exa") {
                QStringList snippets;
                const auto highlights = entry.value(type == "brave" ? "snippets" : "highlights");
                for (const auto &part : highlights.isUndefined() ? QJsonArray{} : array(highlights)) {
                    if (!part.isString())
                        malformed();
                    snippets.append(part.toString());
                }
                snippet = snippets.isEmpty() && type == "exa" ? field(entry, "text", true) : snippets.join(u'\n');
            } else {
                snippet = field(entry, type == "searxng" ? "content" : "description", true);
            }
        }
        auto normalized_item = item(source, field(entry, "title", type == "exa"), std::move(url), std::move(snippet));
        if (type == "wikipedia") {
            normalized_item.insert("attribution", QStringLiteral("Wikipedia contributors (%1 edition)").arg(source.edition));
            normalized_item.insert("article", QStringLiteral("https://%1.wikipedia.org/wiki/%2").arg(source.edition,
                QString::fromLatin1(QUrl::toPercentEncoding(field(entry, "key")))));
        }
        if (type == "exa") {
            for (const auto name : {"author", "publishedDate"})
                if (const auto value = field(entry, name, true); !value.isEmpty())
                    normalized_item.insert(QLatin1String(name), value);
        }
        normalized.append(normalized_item);
    }
    result.insert("results", normalized);
    return result;
}

} // namespace gloriosus::tools
