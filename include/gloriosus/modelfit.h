#pragma once

#include "parameter.h"
#include "gloriosus.h"

#include <QJsonObject>
#include <optional>
#include <vector>

namespace gloriosus {

/** @brief Public runtime and the devices it can assess. */
struct ModelFitRuntime {
    struct Device {
        QString key;
        QString name;
    };
    QString key;
    QString name;
    std::vector<Device> devices;
    std::vector<ParameterDescriptor> workload_parameters;
};

struct ModelFitRequest {
    QString runtime; ///< Registered local runtime key.
    QString device; ///< Backend-defined device key. Empty uses the runtime default.
    QJsonObject workload; ///< Validated runtime settings, such as context or frame count.
};

enum class ModelFitStatus { Unknown, Fits, Tight, Exceeds, Unavailable };

/** @brief Memory estimate for the specified placement and workload. */
struct ModelMemoryFit {
    ModelFitStatus status = ModelFitStatus::Unknown;
    std::optional<quint64> required_bytes;
    std::optional<quint64> budget_bytes;
};

struct ModelFitEstimate {
    Support compatibility = Support::Unknown;
    QString device;
    QJsonObject workload; ///< Effective settings used for the estimate.
    ModelMemoryFit ram; ///< CPU-only plan when the runtime supports CPU execution.
    ModelMemoryFit vram; ///< Full GPU placement on the selected device.
    struct Hybrid {
        ModelMemoryFit ram;
        ModelMemoryFit vram;
        QString strategy;
    };
    std::optional<Hybrid> hybrid; ///< Both estimates refer to the same placement.
};

} // namespace gloriosus
