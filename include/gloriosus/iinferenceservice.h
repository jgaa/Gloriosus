#pragma once

#include "executioncontext.h"
#include "iinferenceeventsink.h"

namespace gloriosus {

/** @brief Backend-local common inference gateway for chat and helper operations.
 *  Resolve model/defaults, enforce policy, dispatch, and record eligible statistics.
 *  Do not expose directly to frontend callers or execute tools here.
 */
class IInferenceService {
public:
    virtual ~IInferenceService() = default;

    /** @brief Capture nonsecret preferences once for an execution that can issue multiple requests. */
    virtual QCoro::Task<std::optional<std::array<InferenceOptions, 3>>> snapshotDefaults(ModelId)
    {
        co_return std::nullopt;
    }

    /** @brief Resolve and count locally without dispatch, charging or reading credentials. */
    virtual QCoro::Task<ContextUsage> previewContext(InferenceRequest, ExecutionContext)
    {
        co_return ContextUsage{};
    }

    virtual QCoro::Task<AnswerInfo> conversationUsage(ConversationId, ExecutionId, StoragePolicy)
    {
        co_return AnswerInfo{};
    }
    virtual void forgetConversationUsage(ConversationId) {}
    virtual void forgetInteractionUsage(ExecutionId) {}

    /** @brief Invoke an explicit model once; caller supplies a unique invocation ID.
     *  The backend validates ownership, purpose and storage policy using context.id.
     *  The sink is borrowed for the duration of the call; errors/cancellation
     *  propagate through the task. Record available statistics on all outcomes.
     *  A transport retry that may incur usage gets a separate accounting ID.
     */
    virtual QCoro::Task<InferenceResult> infer(
        InferenceId invocation, InferenceRequest request,
        IInferenceEventSink& events, ExecutionContext context) = 0;
};

} // namespace gloriosus
