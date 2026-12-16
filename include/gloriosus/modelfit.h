#pragma once

#include "parameter.h"
#include "gloriosus.h"

#include <QJsonObject>
#include <QStringList>
#include <optional>
#include <vector>

namespace gloriosus {

struct ModelDiscoveryPurpose {
    QString key;
    QString name;
    QStringList formats;
};

/** @brief Public runtime and the devices it can assess. */
struct ModelFitRuntime {
    struct Device {
        QString key;
        QString name;
        bool shared_memory = false;
        std::optional<quint64> vram_bytes;
    };
    QString key;
    QString name;
    std::vector<Device> devices;
    std::vector<ParameterDescriptor> workload_parameters;
    std::optional<quint64> ram_bytes;
    QString default_device;
    std::vector<ModelDiscoveryPurpose> discovery_purposes;
    std::optional<quint64> default_ram_budget_bytes;
};

struct ModelFitRequest {
    QString runtime; ///< Registered local runtime key.
    QString device; ///< Backend-defined device key. Empty uses the runtime default.
    QJsonObject workload; ///< Requested settings, validated and defaulted by the runtime.
    std::vector<Modality> required_inputs;
    bool inspect_remote = true; ///< Permit additional bounded artifact reads.
};

enum class ModelFitStatus { Unknown, Fits, Tight, Exceeds, Unavailable };

/** @brief Memory estimate for the specified placement and workload. */
struct ModelMemoryFit {
    ModelFitStatus status = ModelFitStatus::Unknown;
    std::optional<quint64> required_bytes;
    std::optional<quint64> budget_bytes;
    std::optional<quint64> known_bytes; ///< Accounted bytes when the full estimate is unknown.
    bool operator==(const ModelMemoryFit &) const = default;
};

struct ModelFitEstimate {
    Support compatibility = Support::Unknown;
    QString device;
    QJsonObject workload; ///< Effective settings used for the estimate.
    ModelMemoryFit ram; ///< CPU-only plan when the runtime supports CPU execution.
    ModelMemoryFit vram; ///< Device portion of full GPU placement. Check the host and shared limits too.
    std::optional<ModelMemoryFit> gpu_host_ram; ///< Host portion of that same GPU plan.
    std::optional<ModelMemoryFit> gpu_shared_memory; ///< Combined demand on unified memory.
    struct Hybrid {
        ModelMemoryFit ram;
        ModelMemoryFit vram;
        QString strategy;
        std::optional<ModelMemoryFit> shared_memory;
        std::optional<int> gpu_layers;
        bool cpu_experts = false;
        bool operator==(const Hybrid &) const = default;
    };
    std::optional<Hybrid> hybrid; ///< Both estimates refer to the same placement.
    bool compatibility_verified = false;
    bool inspection_retryable = false;
    QString compatibility_reason;
    bool out_of_scope = false; ///< Known incompatibility or all plausible placements exceed.
    QString memory_reason; ///< Why the runtime could not complete its memory estimate.
    bool operator==(const ModelFitEstimate &) const = default;
};

} // namespace gloriosus
