#include "call_log.h"
#include "schema.h"
#include "../inference/session_log.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>

namespace gloriosus::tools {
namespace {

constexpr auto redacted = "[redacted]";

bool secretKey(QString key)
{
    key = key.toLower().remove(u'-').remove(u'_');
    static const QSet<QString> keys{
        "authorization", "proxyauthorization", "apikey", "accesstoken", "authtoken", "refreshtoken",
        "token", "bearer", "password", "passwd", "secret", "clientsecret", "privatekey", "sealedpayload",
        "cookie", "setcookie", "signature", "xamzsignature", "xamzcredential", "xamzsecuritytoken"
    };
    return keys.contains(key);
}

QString safeUrl(const QString &text)
{
    QUrl url{text};
    if (!url.isValid())
        return QStringLiteral("[invalid URL omitted]");
    bool changed = url.authority().contains(u'@');
    if (changed)
        url.setUserInfo({});
    const auto items = QUrlQuery{url}.queryItems(QUrl::FullyEncoded);
    QUrlQuery query{url};
    for (const auto &[key, value] : items) {
        if (secretKey(QUrl::fromPercentEncoding(key.toUtf8()))) {
            query.removeAllQueryItems(key);
            query.addQueryItem(key, QString::fromLatin1(redacted));
            changed = true;
        }
    }
    if (!changed)
        return text;
    url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

QString safeText(const QString &text)
{
    static const QRegularExpression secret_text(QStringLiteral(
        R"((?i)(PRIVATE KEY-----|-----BEGIN PGP MESSAGE-----|\bBearer\s+\S+|(?:^|\n)\s*(?:Proxy-Authorization|Authorization|Cookie|Set-Cookie)\s*:))"));
    if (secret_text.match(text).hasMatch())
        return QString::fromLatin1(redacted);
    static const QRegularExpression url_pattern(QStringLiteral(R"url((?i)https?://[^\s<>()"']+)url"));
    QString result;
    qsizetype start = 0;
    auto matches = url_pattern.globalMatch(text);
    while (matches.hasNext()) {
        const auto match = matches.next();
        result += QStringView(text).sliced(start, match.capturedStart() - start);
        result += safeUrl(match.captured());
        start = match.capturedEnd();
    }
    if (start == 0)
        return text;
    result += QStringView(text).sliced(start);
    return result;
}

QString statusName(ToolResult::Status status)
{
    using Status = ToolResult::Status;
    switch (status) {
    case Status::Completed: return QStringLiteral("completed");
    case Status::Invalid: return QStringLiteral("invalid");
    case Status::Denied: return QStringLiteral("denied");
    case Status::Unavailable: return QStringLiteral("unavailable");
    case Status::Failed: return QStringLiteral("failed");
    case Status::Cancelled: return QStringLiteral("cancelled");
    case Status::LimitExceeded: return QStringLiteral("limit_exceeded");
    }
    return QStringLiteral("unknown");
}

QJsonObject identity(ExecutionId execution, InferenceId inference, const QString &call_id,
                     ContentRetention retention)
{
    QJsonObject entry{{"execution_id", execution.value.toString(QUuid::WithoutBraces)},
        {"inference_id", inference.value.toString(QUuid::WithoutBraces)}};
    if (retention == ContentRetention::PersistentAllowed)
        entry.insert("call_id", safeText(call_id.left(256)));
    return entry;
}

QJsonArray effectNames(quint32 effects)
{
    using enum ToolEffect;
    static constexpr std::pair<ToolEffect, const char *> names[]{
        {ReadMemory, "read memory"}, {WriteMemory, "write memory"},
        {ReadFilesystem, "read filesystem"}, {WriteFilesystem, "write filesystem"},
        {NetworkAccess, "network access"}, {ExecuteCode, "execute code"},
        {ExternalMutation, "change external state"}, {FinancialCost, "financial cost"},
        {PersistentAction, "persistent action"}, {RestrictedComputation, "restricted computation"},
        {Unknown, "unknown effects"}
    };
    QJsonArray result;
    for (const auto &[effect, name] : names) {
        if (effects & quint32(effect))
            result.append(QString::fromLatin1(name));
    }
    return result;
}

} // namespace

QJsonValue redactSecrets(const QJsonValue &value)
{
    if (value.isObject()) {
        auto object = value.toObject();
        for (auto item = object.begin(); item != object.end(); ++item)
            item.value() = secretKey(item.key()) ? QJsonValue(QString::fromLatin1(redacted)) : redactSecrets(item.value());
        return object;
    }
    if (value.isArray()) {
        auto array = value.toArray();
        for (auto item = array.begin(); item != array.end(); ++item)
            *item = redactSecrets(*item);
        return array;
    }
    if (value.isString())
        return safeText(value.toString());
    return value;
}


bool CallLog::toViewer() const
{
    return viewer && viewer->level_ >= logfault::LogLevel::TRACE && enabled && enabled();
}

bool CallLog::toFile(bool persistent) const
{
    return file && file->level_ >= logfault::LogLevel::TRACE && enabled && enabled()
        && (persistent || (private_file && private_file()));
}

void CallLog::write(const QString &label, QJsonObject entry, bool persistent) const
{
    const bool in_app = toViewer();
    const bool on_disk = toFile(persistent);
    if (!in_app && !on_disk)
        return;

    const auto body = QString::fromUtf8(QJsonDocument(entry).toJson(QJsonDocument::Compact));
    if (on_disk)
        file->LogMessage(logfault::Message{(label + u' ' + body).toStdString(), logfault::LogLevel::TRACE});
    if (in_app) {
        const auto correlation = entry.value("execution_id").toString() + u'/' +
            entry.value("inference_id").toString();
        inference::SessionLog{viewer, enabled}.trace(label + u' ' + correlation, body);
    }
}

void CallLog::call(ExecutionId execution, const ToolInvocation &invocation, const ToolResult &result,
                   ContentRetention input_retention, bool persistent) const
{
    if (!toViewer() && !toFile(persistent))
        return;

    auto entry = identity(execution, invocation.inference, invocation.call.callId, input_retention);
    entry.insert("status", statusName(result.status));
    if (result.tool)
        entry.insert("tool", safeText(result.tool->name_space + u'/' + result.tool->name));
    if (!result.detail.isEmpty() && input_retention == ContentRetention::PersistentAllowed &&
        result.result.policy.retention == ContentRetention::PersistentAllowed)
        entry.insert("detail", safeText(result.detail));

    if (input_retention != ContentRetention::PersistentAllowed) {
        entry.insert("arguments_omitted", QStringLiteral("content retention policy"));
    } else {
        entry.insert("alias", safeText(invocation.call.name.left(256)));
        // Invalid calls can reach the logging boundary before structural validation.
        if (boundedJson(invocation.call.arguments, 18 * 1024 * 1024, 34))
            entry.insert("arguments", redactSecrets(invocation.call.arguments));
        else
            entry.insert("arguments_omitted", QStringLiteral("structural limit"));
    }
    if (result.result.policy.retention != ContentRetention::PersistentAllowed) {
        entry.insert("output_omitted", QStringLiteral("content retention policy"));
    } else if (result.status == ToolResult::Status::Completed) {
        QJsonArray output;
        for (const auto &part : result.result.content) {
            if (const auto *text = std::get_if<TextContent>(&part))
                output.append(QJsonObject{{"text", safeText(text->text)}});
            else if (const auto *data = std::get_if<StructuredContent>(&part))
                output.append(QJsonObject{{"structured", redactSecrets(data->value)}});
        }
        entry.insert("output", output);
    }
    write(QStringLiteral("Tool call"), std::move(entry), persistent);
}

void CallLog::approval(const ToolApproval &request, const QString &event, const QString &scope) const
{
    if (!toViewer() && !toFile(request.persistent_chat))
        return;
    auto entry = identity(request.execution, request.inference, request.call_id, request.input_retention);
    entry.insert("tool", safeText(request.tool.name_space + u'/' + request.tool.name));
    entry.insert("approval_id", request.id.toString(QUuid::WithoutBraces));
    entry.insert("event", event);
    if (!scope.isEmpty())
        entry.insert("scope", scope);
    entry.insert("kind", request.content_review ? "inbound content" : "outbound tool");
    if (request.content_review) {
        entry.insert("reasons", QJsonArray::fromStringList(request.content_review->reason_categories));
    } else {
        entry.insert("effects", effectNames(request.effects));
        entry.insert("reasons", QJsonArray::fromStringList(request.approval_reasons));
        entry.insert("one_shot_only", request.one_shot_only);
        if (request.input_retention == ContentRetention::PersistentAllowed && !request.destination.isEmpty())
            entry.insert("destination", safeText(request.destination));
    }
    write(QStringLiteral("Tool approval"), std::move(entry), request.persistent_chat);
}

void CallLog::dispatch(ExecutionId execution, const ToolInvocation &invocation, const ToolId &tool,
                       quint32 effects, const QString &reason, ContentRetention input_retention, bool persistent) const
{
    if (!toViewer() && !toFile(persistent))
        return;
    auto entry = identity(execution, invocation.inference, invocation.call.callId, input_retention);
    entry.insert("tool", safeText(tool.name_space + u'/' + tool.name));
    entry.insert("reason", reason);
    entry.insert("effects", effectNames(effects));
    write(QStringLiteral("Tool authorized"), std::move(entry), persistent);
}

} // namespace gloriosus::tools
