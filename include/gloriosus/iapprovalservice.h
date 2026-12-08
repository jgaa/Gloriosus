#pragma once

#include "tools.h"
#include <QCoroTask>

namespace gloriosus {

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
};

/** @brief Frontend-facing approval queries and decisions.
 *  Backend authenticates callers and validates pending request binding.
 *  This interface is never exposed as a model tool.
 */
class IApprovalService {
public:
    virtual ~IApprovalService() = default;
    virtual QCoro::Task<std::vector<ToolApproval>> pending(ExecutionId execution) = 0;
    virtual QCoro::Task<void> resolve(QUuid id, bool approve) = 0;
};

} // namespace gloriosus
