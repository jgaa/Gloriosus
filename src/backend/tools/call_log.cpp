#include "call_log.h"
#include "schema.h"

#include <QJsonArray>
#include <QJsonDocument>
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
        "cookie", "setcookie"
    };
    return keys.contains(key);
}

QString safeText(const QString &text)
{
    if (text.contains(QStringLiteral("PRIVATE KEY-----")) || text.contains(QStringLiteral("-----BEGIN PGP MESSAGE-----")))
        return QString::fromLatin1(redacted);
    if (!text.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) &&
        !text.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive))
        return text;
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

QJsonValue safeArguments(const QJsonValue &value)
{
    if (value.isObject()) {
        auto object = value.toObject();
        for (auto item = object.begin(); item != object.end(); ++item)
            item.value() = secretKey(item.key()) ? QJsonValue(QString::fromLatin1(redacted)) : safeArguments(item.value());
        return object;
    }
    if (value.isArray()) {
        auto array = value.toArray();
        for (auto item = array.begin(); item != array.end(); ++item)
            *item = safeArguments(*item);
        return array;
    }
    if (value.isString())
        return safeText(value.toString());
    return value;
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

} // namespace

void traceCall(const inference::SessionLog &log, ExecutionId execution, InferenceId inference,
               const ToolCallContent &call, ToolResult::Status status, const QString &detail,
               const std::optional<ToolId> &tool)
{
    if (!log.fileTraceEnabled())
        return;
    QJsonObject entry{
        {"execution_id", execution.value.toString(QUuid::WithoutBraces)},
        {"inference_id", inference.value.toString(QUuid::WithoutBraces)},
        {"call_id", safeText(call.callId.left(256))},
        {"alias", safeText(call.name.left(256))},
        {"status", statusName(status)}
    };
    if (tool)
        entry.insert("tool", tool->name_space + u'/' + tool->name);
    if (!detail.isEmpty())
        entry.insert("detail", detail);
    // Invalid calls can reach the logging boundary before structural validation.
    if (boundedJson(call.arguments, 18 * 1024 * 1024, 34))
        entry.insert("arguments", safeArguments(call.arguments));
    else
        entry.insert("arguments_omitted", QStringLiteral("structural limit"));
    log.traceFile(QStringLiteral("Tool call ") + QString::fromUtf8(QJsonDocument(entry).toJson(QJsonDocument::Compact)));
}

} // namespace gloriosus::tools
