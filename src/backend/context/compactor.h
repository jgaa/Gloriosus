#pragma once

#include "manager.h"
#include "../execution/execution_registry.h"

namespace gloriosus::tools { class Gateway; }

namespace gloriosus::context {

struct HelperModel {
    ModelId model;
    InferenceOptions defaults;
    bool tools = false;
};

/** Bounded auxiliary inference for Compact and Smart. */
class InferenceCompactor final : public Compactor {
public:
    using Resolve = std::function<QCoro::Task<HelperModel>(assistant::AssistantId, ModelId, StoragePolicy, std::stop_token)>;
    InferenceCompactor(IInferenceService &inference, execution::Registry &registry, tools::Gateway *gateway, Resolve resolve)
        : inference_{inference}, registry_{registry}, gateway_{gateway}, resolve_{std::move(resolve)} {}

    QCoro::Task<Replacement> reduce(Reduction input, ExecutionContext execution) override;

private:
    IInferenceService &inference_;
    execution::Registry &registry_;
    tools::Gateway *gateway_;
    Resolve resolve_;
};

} // namespace gloriosus::context
