#pragma once

#include "../models/model_service.h"
#include "openai_compatible/openai_provider.h"
#include "local_chat.h"

namespace gloriosus::inference {

class EmbeddedLlamaProvider final : public IModelProvider {
public:
    EmbeddedLlamaProvider(InferenceTarget target, QString database_path, local_llama::ResidencyManager &manager,
        const openai::Dispatch &dispatch);

    QCoro::Task<std::optional<std::vector<ModelDescriptor>>> discover(ExecutionContext context) override;
    QCoro::Task<InferenceResult> infer(InferenceRequest request, IInferenceEventSink &sink,
                                      ExecutionContext context) override;

private:
    InferenceTarget target_;
    QString database_path_;
    local_llama::ResidencyManager &manager_;
    const openai::Dispatch &dispatch_;
};

} // namespace gloriosus::inference
