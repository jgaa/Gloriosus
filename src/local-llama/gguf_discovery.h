#pragma once

#include <gloriosus/executioncontext.h>
#include "local_profile.h"
#include <gloriosus/model.h>

#include <QByteArray>
#include <QCoroTask>
#include <stdexcept>
#include <utility>

namespace gloriosus::local_llama {

struct GgufModel {
    LocalModelConfig config; ///< Backend-only references, expanded into load order.
    ModelDescriptor descriptor;
    LoadOptions load_options;
};

struct GgufMemoryInfo {
    struct Layer {
        quint64 weights = 0;
        quint64 experts = 0;
        bool recurrent = false;
        bool uses_cache = true;
    };
    QString architecture;
    quint64 context = 0;
    quint64 embedding = 0;
    quint64 feed_forward = 0;
    quint64 heads = 0;
    quint64 kv_heads = 0;
    quint64 key_length = 0;
    quint64 value_length = 0;
    quint64 vocabulary = 0;
    quint64 tensor_bytes = 0;
    quint64 host_weights = 0;
    quint64 output_weights = 0;
    quint64 tied_output = 0;
    quint64 projector_bytes = 0;
    quint64 recurrent_state = 0; ///< Float elements per slot and recurrent layer.
    quint64 recurrent_channels = 0;
    quint64 recurrent_heads = 0;
    QStringList projector_types;
    std::vector<Modality> projector_inputs;
    std::vector<Layer> layers;
    bool complete = false;
    bool incompatible = false;
};

bool supports_projector_type(const QString &name);

// Blocking passive inspection, for callers already on a worker.
GgufMemoryInfo inspect_memory(LocalModelConfig model, const ExecutionContext &context);

struct GgufPrefix {
    QString path;
    QByteArray data;
    quint64 size;
};

struct GgufPrefixTooShort : std::runtime_error {
    explicit GgufPrefixTooShort(QString artifact)
        : std::runtime_error{"The GGUF metadata extends beyond the inspected prefix."},
          path{std::move(artifact)} {}
    QString path;
};

GgufMemoryInfo inspect_memory(LocalModelConfig model, const std::vector<GgufPrefix> &prefixes,
    const ExecutionContext &context);

// Recheck registered files on the loading worker before llama.cpp builds its graph.
void validate_model_for_load(const LocalModelConfig &model, const ExecutionContext &context);

// Blocking metadata-only classification for directory scanning workers.
bool is_projector_file(const QString &path, const ExecutionContext &context);

// Inspect explicitly registered GGUF files without constructing a model or
// initializing a backend. The whole batch succeeds or throws.
QCoro::Task<std::vector<GgufModel>> inspect_models(Profile profile, ExecutionContext context);

} // namespace gloriosus::local_llama
