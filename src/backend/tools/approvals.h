#pragma once

#include <gloriosus/executioncontext.h>
#include <gloriosus/iapprovalservice.h>

#include <QHash>
#include <QSet>
#include <QTimer>
#include <map>

namespace gloriosus {
class IEventSource;

namespace tools {

class Approvals final : public IApprovalService {
public:
    explicit Approvals(IEventSource &events, QString database_path = {})
        : events_{events}, path_{std::move(database_path)} {}

    struct Authorization {
        ApprovalDecision decision = ApprovalDecision::Deny;
        quint64 generation = 0;
        qint64 database_epoch = -1;
        QString digest;
        std::optional<ConversationId> conversation;
        bool existing = false;
    };

    QCoro::Task<Authorization> request(ToolApproval approval, QJsonObject schema, ExecutionContext context);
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
        bool active() const;
    };

    IEventSource &events_;
    const QString path_;
    std::map<QUuid, Request *> pending_;
    QHash<QUuid, QSet<QString>> private_grants_;
    const QString session_salt_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    quint64 generation_ = 0;
    quint64 sequence_ = 0;
    bool resetting_ = false;
};

} // namespace tools
} // namespace gloriosus
