#pragma once

#include "openai_compatible/openai_provider.h"

namespace gloriosus::inference {

class EmbeddedLlamaProvider final : public IModelProvider {
public:
    explicit EmbeddedLlamaProvider(ProviderConfig config, const openai::Dispatch *dispatch = nullptr);

    QCoro::Task<std::optional<std::vector<ModelDescriptor>>> discover(ExecutionContext context) override;
    QCoro::Task<InferenceResult> infer(InferenceRequest request, IInferenceEventSink &sink,
                                      ExecutionContext context) override;

private:
    ProviderConfig config_;
    const openai::Dispatch *dispatch_;
};

} // namespace gloriosus::inference
