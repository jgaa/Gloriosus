#pragma once

#include "executioncontext.h"
#include "iinferenceeventsink.h"

namespace gloriosus {

/** @brief Exclusive ownership of one residency pin. Multiple pins can share a loaded model.
 *  Destroy after inference drains. Release must never block or throw.
 */
class ILocalModelLease {
public:
    virtual ~ILocalModelLease() = default;

    /** @brief Run the authorized invocation once on the pinned model.
     *  Require the same model and execution as acquire(). Follow IModelProvider sink,
     *  cancellation and terminal result semantics. Never retain the borrowed sink.
     */
    virtual QCoro::Task<InferenceResult> infer(InferenceRequest request,
        IInferenceEventSink& events, ExecutionContext context) = 0;
};

} // namespace gloriosus
