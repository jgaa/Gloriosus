#pragma once

#include "executioncontext.h"
#include "iinferenceeventsink.h"
#include "provider.h"

namespace gloriosus {

/** @brief Backend-local adapter for one configured provider instance.
 *  HTTP endpoints and embedded libraries implement the same contract.
 *  This interface is not a stable shared-library ABI or an RPC interface.
 */
class IModelProvider {
public:
    virtual ~IModelProvider() = default;

    /** @brief Discover models available through this instance, including unloaded models.
     *  Discovery must not implicitly load every model. nullopt means unsupported;
     *  an empty vector means successful discovery with no available models.
     */
    virtual QCoro::Task<std::optional<std::vector<ModelDescriptor>>> discover(
        ExecutionContext context) = 0;

    /** @brief Execute one authorized invocation.
     *  @param request Explicit model selection belonging to this instance.
     *  @param events Consumer that must outlive the invocation.
     *  @param context Backend-owned cancellation/deadline and execution identity.
     *  @return Final output, including any tool calls; never execute tools here.
     *  @note Await the sink for backpressure. No implicit model/cloud fallback.
     *  Authorize the final encoded payload before dispatch. HTTP uses controlled
     *  transport. Embedded inference uses a backend-local check and holds a
     *  residency lease for this invocation only. See specs/local-llama.ai.
     *  Publish available statistics even if inference later fails or is cancelled.
     *  Do not retain the sink or publish after completion.
     */
    virtual QCoro::Task<InferenceResult> infer(InferenceRequest request,
        IInferenceEventSink& events, ExecutionContext context) = 0;
};

} // namespace gloriosus
