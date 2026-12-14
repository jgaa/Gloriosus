#pragma once

#include "call_log.h"

#include <gloriosus/executioncontext.h>
#include <gloriosus/iapprovalservice.h>

#include <QHash>
#include <QSet>
#include <QTimer>
#include <functional>
#include <map>

namespace gloriosus {
class IEventSource;

namespace tools {

class Approvals final : public IApprovalService {
public:
    static constexpr std::chrono::seconds default_timeout{300};
    static constexpr std::chrono::seconds max_timeout{3600};
    using Timeout = std::function<std::chrono::seconds()>;

    explicit Approvals(IEventSource &events, QString database_path = {}, Timeout timeout = {}, CallLog log = {})
        : events_{events}, path_{std::move(database_path)}, timeout_{std::move(timeout)}, log_{std::move(log)} {}

    struct Authorization {
        ApprovalDecision decision = ApprovalDecision::Deny;
        quint64 generation = 0;
        qint64 database_epoch = -1;
        QString digest;
        std::optional<ConversationId> conversation;
        bool existing = false;
    };

    QCoro::Task<Authorization> request(ToolApproval approval, QJsonObject schema, ExecutionContext context);
    QCoro::Task<ContentDecision> requestContent(ToolApproval approval, ExecutionContext context);
    QCoro::Task<void> resolveContent(QUuid id, ContentDecision decision) override;
    QCoro::Task<bool> finalize(const Authorization &authorization);
    bool current(const Authorization &authorization) const;
    void forgetConversation(ConversationId id);

    QCoro::Task<std::vector<ToolApproval>> pending(ExecutionId execution = {}) override;
    QCoro::Task<void> resolve(QUuid id, ApprovalDecision decision, ApprovalScope scope) override;
    QCoro::Task<void> resetGrants() override;

private:
    struct Request {
        ToolApproval approval;
        ExecutionContext context;
        std::chrono::steady_clock::time_point expires;
        QTimer wake;
        std::optional<std::pair<ApprovalDecision, ApprovalScope>> decision;
        quint64 decision_generation = 0;
        std::optional<ContentDecision> content_decision;
        bool active() const;
    };

    std::chrono::steady_clock::time_point expiry(const ExecutionContext &context) const;
    QCoro::Task<void> awaitDecision(Request &request);

    IEventSource &events_;
    const QString path_;
    const Timeout timeout_;
    const CallLog log_;
    std::map<QUuid, Request *> pending_;
    QHash<QUuid, QSet<QString>> private_grants_;
    const QString session_salt_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    quint64 generation_ = 0;
    quint64 sequence_ = 0;
    bool resetting_ = false;
};

} // namespace tools
} // namespace gloriosus
