#pragma once

#include "assistant.h"
#include "iinferenceservice.h"

namespace gloriosus::assistant {

/** @brief Backend-local bounded invocation under an authorized parent execution. */
class IAssistantInvoker {
public:
    virtual ~IAssistantInvoker() = default;

    /** @brief Run one text generation without creating any conversation.
     *  The selected model must also be authorized by the parent execution.
     */
    virtual QCoro::Task<InferenceResult> invoke(AssistantId id, QString input,
        std::optional<ModelId> model, InferenceOptions options, RootTemplate root,
        IInferenceEventSink &sink, ExecutionContext parent) = 0;
};

} // namespace gloriosus::assistant
