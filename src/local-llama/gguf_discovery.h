#pragma once

#include <gloriosus/executioncontext.h>
#include "local_profile.h"
#include <gloriosus/model.h>

#include <QCoroTask>

namespace gloriosus::local_llama {

struct GgufModel {
    LocalModelConfig config; ///< Backend-only references, expanded into load order.
    ModelDescriptor descriptor;
    LoadOptions load_options;
};

// Blocking metadata-only classification for directory scanning workers.
bool is_projector_file(const QString &path, const ExecutionContext &context);

// Inspect explicitly registered GGUF files without constructing a model or
// initializing a backend. The whole batch succeeds or throws.
QCoro::Task<std::vector<GgufModel>> inspect_models(Profile profile, ExecutionContext context);

} // namespace gloriosus::local_llama
