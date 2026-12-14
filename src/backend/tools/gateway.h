#pragma once

#include "approvals.h"
#include "call_log.h"
#include "../execution/execution_registry.h"

#include <gloriosus/itoolprovider.h>
#include <gloriosus/itoolservice.h>

#include <memory>

namespace gloriosus::tools {

/** Backend-owned catalog and dispatch, on the registry's event-loop thread. */
class Gateway final : public IToolService {
public:
    Gateway(execution::Registry &executions, Approvals &approvals, CallLog log = {})
        : executions_{executions}, approvals_{approvals}, log_{std::move(log)} {}

    void addProvider(QString name_space, std::shared_ptr<IToolProvider> provider);
    /** Bind read-only event tools exclusively to an authorized maintenance execution. */
    void bindConversationEvents(ExecutionId execution, std::shared_ptr<IToolProvider> provider);
    void removeProvider(const QString &name_space);
    std::vector<ToolDescriptor> builtInTools() const;
    void forget(ExecutionId execution);
    void logRejected(const ToolInvocation &invocation, ToolResult::Status status, const QString &detail,
                     const ExecutionContext &context) const;
    void forgetConversation(ConversationId id) { approvals_.forgetConversation(id); }
    bool matches(ExecutionId execution, InferenceId inference, const std::vector<ToolDefinition> &definitions) const;

    QCoro::Task<std::vector<AdvertisedTool>> advertise(InferenceId invocation, ExecutionContext context) override;
    QCoro::Task<ToolResult> invoke(ToolInvocation invocation, ExecutionContext context) override;

private:
    QCoro::Task<ToolResult> dispatch(const ToolInvocation &invocation, ExecutionContext context);

    struct Catalog {
        InferenceId inference;
        std::vector<AdvertisedTool> tools;
        QMap<QString, std::shared_ptr<IToolProvider>> origins;
        QSet<QString> call_ids; ///< Unique for the execution, even across inference steps.
        bool busy = false;
    };

    std::shared_ptr<IToolProvider> providerFor(ExecutionId execution, const QString &name_space) const;
    QCoro::Task<std::vector<ToolDescriptor>> discover(
        const QString &name_space, const std::shared_ptr<IToolProvider> &provider, ExecutionContext context);

    execution::Registry &executions_;
    Approvals &approvals_;
    CallLog log_;
    QMap<QString, std::shared_ptr<IToolProvider>> providers_;
    std::map<QUuid, std::shared_ptr<Catalog>> catalogs_;
    std::map<QUuid, std::shared_ptr<IToolProvider>> event_providers_;
};

} // namespace gloriosus::tools
