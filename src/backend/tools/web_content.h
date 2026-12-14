#pragma once

#include <gloriosus/iapprovalservice.h>
#include <gloriosus/executioncontext.h>

namespace gloriosus::tools {

class Approvals;
struct ContentFinding {
    QString field;
    qsizetype start;
    qsizetype length;
    QString reason;
    QString excerpt;
    bool operator==(const ContentFinding &) const = default;
};

/** Structural validation throws. Findings describe heuristic suspicions in UTF-16 offsets. */
std::vector<ContentFinding> scanWebContent(const QJsonObject &content);
QString externalText(const QByteArray &body);
QString htmlText(QString html);
QString htmlEvidence(const QString &html);

QCoro::Task<std::optional<DocumentResult>> reviewWebContent(QJsonObject content, ContentPolicy policy,
    ToolId tool, const ToolInvocation &invocation, ExecutionContext context, Approvals *approvals,
    std::optional<ConversationId> conversation, StoragePolicy storage, std::function<void()> abort,
    QString hidden_evidence = {});

} // namespace gloriosus::tools
