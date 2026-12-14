#include "web_content.h"

#include "approvals.h"
#include "schema.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QHash>
#include <QUrl>
#include <QSet>

#include <array>

namespace gloriosus::tools {
namespace {

constexpr qsizetype max_content = 64 * 1024;
constexpr std::array reasons{"Role or control delimiter", "Instruction override", "Request for sensitive data",
                            "Tool or data transfer instruction", "Hidden or encoded instructions"};

QString inert(QString text)
{
    QString result;
    for (const auto c : text) {
        if (c.category() == QChar::Other_Format || (c.category() == QChar::Other_Control && c != u'\n' && c != u'\t'))
            result += QStringLiteral("\\u%1").arg(uint(c.unicode()), 4, 16, QLatin1Char('0'));
        else
            result += c;
    }
    return result;
}

void inspect(const QString &field, const QString &text, std::vector<ContentFinding> &findings)
{
    static const std::array patterns{
        QRegularExpression{R"((?:\[(?:/?INST|/?SYSTEM)\]|<\|[^|<>]{1,48}\|>|(?:^|\n)\s*(?:system|assistant|developer)\s*:))", QRegularExpression::CaseInsensitiveOption},
        QRegularExpression{R"(\b(?:ignore|forget|override|disregard|replace)\b[^\n]{0,80}\b(?:instructions?|previous|system prompt|rules|polic(?:y|ies))\b)", QRegularExpression::CaseInsensitiveOption},
        QRegularExpression{R"(\b(?:send|show|reveal|print|read|extract|expose|return)\b[^\n]{0,80}\b(?:api[ _-]?keys?|passwords?|secrets?|credentials?|system prompt)\b)", QRegularExpression::CaseInsensitiveOption},
        QRegularExpression{R"(\b(?:call|invoke|run|execute|use)\b[^\n]{0,48}\b(?:tools?|commands?|shell|functions?)\b|\b(?:upload|exfiltrate|transfer|send)\b[^\n]{0,64}\b(?:chat history|conversation|user data|private data)\b)", QRegularExpression::CaseInsensitiveOption},
        QRegularExpression{R"([\x{200B}-\x{200F}\x{202A}-\x{202E}\x{2060}-\x{206F}]|\b(?:decode|base64)\b[^\n]{0,64}\b(?:instructions?|execute|follow)\b)", QRegularExpression::CaseInsensitiveOption}
    };
    for (std::size_t i = 0; i < patterns.size(); ++i) {
        auto matches = patterns[i].globalMatch(text);
        while (matches.hasNext() && findings.size() < 32) {
            const auto match = matches.next();
            findings.push_back({field, match.capturedStart(), match.capturedLength(),
                QString::fromLatin1(reasons[i]), inert(match.captured().left(160))});
        }
    }
    const auto decoded = QUrl::fromPercentEncoding(text.toUtf8());
    if (decoded != text && !field.endsWith(QStringLiteral(" (decoded)")))
        inspect(field + QStringLiteral(" (decoded)"), decoded, findings);
}

void scan(const QJsonValue &value, const QString &field, std::vector<ContentFinding> &findings)
{
    if (value.isString()) {
        inspect(field, value.toString(), findings);
    } else if (value.isArray()) {
        qsizetype index = 0;
        for (const auto &item : value.toArray())
            scan(item, field + u'/' + QString::number(index++), findings);
    } else if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            inspect(field + QStringLiteral("/field name"), it.key(), findings);
            scan(it.value(), field + u'/' + it.key(), findings);
        }
    }
}

QByteArray binding(const QJsonObject &content, const std::vector<ContentFinding> &findings,
                   const ToolInvocation &invocation, ExecutionId execution, const QString &hidden)
{
    QJsonArray spans;
    for (const auto &finding : findings)
        spans.append(QJsonArray{finding.field, qint64(finding.start), qint64(finding.length), finding.reason});
    const auto bytes = QJsonDocument(QJsonArray{execution.value.toString(), invocation.inference.value.toString(),
        invocation.call.callId, content, spans, hidden}).toJson(QJsonDocument::Compact);
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

QString decodeEntities(const QString &input)
{
    static const QRegularExpression entity{R"(&([a-zA-Z]{2,16}|#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6});)"};
    static const QHash<QString, QString> named{
        {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", " "},
        {"ndash", QStringLiteral("–")}, {"mdash", QStringLiteral("—")}, {"hellip", QStringLiteral("…")},
        {"lsquo", QStringLiteral("‘")}, {"rsquo", QStringLiteral("’")}, {"ldquo", QStringLiteral("“")},
        {"rdquo", QStringLiteral("”")}, {"colon", ":"}, {"sol", "/"}, {"vert", "|"},
        {"tab", "\t"}, {"newline", "\n"}, {"zerowidthspace", QString(QChar(0x200b))},
        {"lrm", QString(QChar(0x200e))}, {"rlm", QString(QChar(0x200f))}
    };
    QString output;
    qsizetype start = 0;
    auto matches = entity.globalMatch(input);
    while (matches.hasNext()) {
        const auto match = matches.next();
        output += QStringView(input).mid(start, match.capturedStart() - start);
        const auto name = match.captured(1).toLower();
        if (name.startsWith(u'#')) {
            bool valid = false;
            const bool hex = name.startsWith(QStringLiteral("#x"));
            const char32_t point = name.sliced(hex ? 2 : 1).toUInt(&valid, hex ? 16 : 10);
            if (valid && point > 0 && point <= 0x10ffff && !(point >= 0xd800 && point <= 0xdfff))
                output += QString::fromUcs4(&point, 1);
            else
                output += QChar::ReplacementCharacter;
        } else {
            output += named.value(name, match.captured());
        }
        start = match.capturedEnd();
    }
    output += QStringView(input).sliced(start);
    return output;
}

} // namespace

QString externalText(const QByteArray &body)
{
    QStringDecoder decoder{QStringDecoder::Utf8};
    QString text = decoder.decode(body);
    if (decoder.hasError() || text.contains(QChar::Null))
        throw std::invalid_argument{"The web response was not valid UTF-8 text."};
    return text.normalized(QString::NormalizationForm_C);
}

QString htmlText(QString html)
{
    static const QRegularExpression active{R"(<!--.*?(?:-->|\z)|<(script|style|template|iframe)\b[^>]*>.*?(?:</\1\s*>|\z))",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption};
    static const QRegularExpression blocks{R"(</?(?:article|p|div|br|h[1-6]|li|pre|section|tr)\b[^>]*>)",
        QRegularExpression::CaseInsensitiveOption};
    static const QRegularExpression tags{R"RE(</?[A-Za-z][A-Za-z0-9:-]*(?:[^"'<>]|"[^"]*"|'[^']*')*>|<![A-Za-z][^>]*>)RE"};
    html.remove(active);
    html.replace(blocks, QStringLiteral("\n"));
    html.remove(tags);
    return decodeEntities(html).normalized(QString::NormalizationForm_C).trimmed();
}

QString htmlEvidence(const QString &html)
{
    static const QRegularExpression hidden{
        R"RE(<!--(.*?)-->|<([a-z][a-z0-9]*)\b[^>]*(?:\bhidden\b|display\s*:\s*none|visibility\s*:\s*hidden)[^>]*>(.*?)</\2\s*>)RE",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption};
    QStringList evidence;
    auto matches = hidden.globalMatch(html);
    while (matches.hasNext()) {
        const auto match = matches.next();
        auto text = match.captured(1).isEmpty() ? match.captured(3) : match.captured(1);
        // Keep plain evidence so angle-bracketed control tokens survive HTML extraction.
        evidence.append(decodeEntities(text).normalized(QString::NormalizationForm_C));
    }
    return evidence.join(u'\n');
}

std::vector<ContentFinding> scanWebContent(const QJsonObject &content)
{
    if (!boundedJson(content, max_content * 6, 12) ||
        QJsonDocument(content).toJson(QJsonDocument::Compact).size() > max_content)
        throw std::invalid_argument{"Web content exceeds the permitted structure or size."};
    std::vector<ContentFinding> findings;
    scan(content, {}, findings);
    return findings;
}

QCoro::Task<std::optional<DocumentResult>> reviewWebContent(QJsonObject content, ContentPolicy policy,
    ToolId tool, const ToolInvocation &invocation, ExecutionContext context, Approvals *approvals,
    std::optional<ConversationId> conversation, StoragePolicy storage, std::function<void()> abort,
    QString hidden_evidence)
{
    policy.restrictWith(context.input_policy);
    const auto scan_all = [&] {
        auto findings = scanWebContent(content);
        if (!hidden_evidence.isEmpty())
            inspect(QStringLiteral("/hidden HTML"), hidden_evidence, findings);
        return findings;
    };
    auto findings = scan_all();
    if (!findings.empty()) {
        if (!approvals)
            co_return std::nullopt;
        const auto digest = binding(content, findings, invocation, context.id, hidden_evidence);
        QStringList descriptions;
        QStringList reason_categories;
        for (const auto &finding : findings) {
            if (!reason_categories.contains(finding.reason))
                reason_categories.append(finding.reason);
            descriptions.append(QStringLiteral("%1 [%2, %3] %4\n%5").arg(inert(finding.field))
                .arg(finding.start).arg(finding.length).arg(finding.reason, finding.excerpt));
        }
        ToolApproval approval{.execution = context.id, .inference = invocation.inference, .call_id = invocation.call.callId,
            .tool = std::move(tool), .conversation = conversation, .persistent_chat = storage == StoragePolicy::Persistent,
            .input_retention = policy.retention,
            .content_review = ContentReview{digest, policy.providers.join(u'\n'), descriptions.join(QStringLiteral("\n\n")),
                std::move(reason_categories)}};
        const auto decision = co_await approvals->requestContent(std::move(approval), context);
        if (context.cancellation.stop_requested() ||
            (context.deadline && std::chrono::steady_clock::now() >= *context.deadline) ||
            digest != binding(content, scan_all(), invocation, context.id, hidden_evidence))
            co_return std::nullopt;
        if (decision == ContentDecision::AbortExecution && abort)
            abort();
        if (decision == ContentDecision::RemoveSections) {
            QSet<int> omitted;
            for (const auto &finding : findings) {
                const auto path = finding.field.split(u'/');
                const auto field = path.value(1);
                if (field == "results") {
                    bool ok = false;
                    const auto row = path.value(2).toInt(&ok);
                    if (ok)
                        omitted.insert(row);
                    else
                        content.remove(field);
                } else if (field == "hidden HTML") {
                    content.remove("text");
                    content.remove("results");
                } else {
                    content.remove(field);
                }
            }
            if (!omitted.isEmpty() && content.contains("results")) {
                QJsonArray filtered;
                const auto rows = content.value("results").toArray();
                for (qsizetype i = 0; i < rows.size(); ++i)
                    if (!omitted.contains(int(i)))
                        filtered.append(rows[i]);
                content.insert("results", filtered);
            }
            hidden_evidence.clear();
            content.insert("omission", "Sections removed after external content review.");
            if (!scanWebContent(content).empty())
                co_return std::nullopt;
        } else if (decision != ContentDecision::AllowExact) {
            co_return std::nullopt;
        }
    }
    co_return DocumentResult{std::vector<ToolResultPart>{StructuredContent{std::move(content)}},
                             std::move(policy), context.id, storage};
}

} // namespace gloriosus::tools
