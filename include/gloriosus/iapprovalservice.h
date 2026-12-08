#pragma once

#include "tools.h"
#include <QCoroTask>

namespace gloriosus {

enum class ApprovalDecision { Deny, Once, Chat, Always };
enum class ApprovalScope { Specific, Tool };

/** @brief User-visible pending tool approval, bound by backend to exact payload. */
struct ToolApproval {
    QUuid id;
    ExecutionId execution;
    InferenceId inference;
    QString call_id;
    ToolId tool;
    QString revision;
    QString destination;
    QJsonObject arguments;
    quint32 effects = static_cast<quint32>(ToolEffect::Unknown);
    QString payload_disclosure; ///< Exact outbound data, subject to UI privacy rules.
    std::optional<ConversationId> conversation;
    bool persistent_chat = false;
    bool can_remember = false;
    quint64 sequence = 0; ///< Session ordering only.
};

/** @brief Frontend-facing approval queries and decisions.
 *  Backend authenticates callers and validates pending request binding.
 *  This interface is never exposed as a model tool.
 */
class IApprovalService {
public:
    virtual ~IApprovalService() = default;
    virtual QCoro::Task<std::vector<ToolApproval>> pending(ExecutionId execution = {}) = 0;
    virtual QCoro::Task<void> resolve(QUuid id, ApprovalDecision decision, ApprovalScope scope) = 0;
    virtual QCoro::Task<void> resetGrants() = 0;
};

} // namespace gloriosus
