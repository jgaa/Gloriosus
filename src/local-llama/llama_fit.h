#pragma once

#include <gloriosus/ilocalmodelruntime.h>
#include "local_profile.h"

#include <functional>
#include <memory>

namespace gloriosus::local_llama {

struct FitLoadDefaults {
    bool enabled = false;
    QJsonObject provider;
    QJsonObject model;
};

struct FitHardware {
    struct Gpu {
        ModelFitRuntime::Device device;
        std::optional<quint64> total_bytes;
    };
    std::optional<quint64> ram_bytes;
    std::vector<Gpu> gpus;
};

using FitDefaultsReader = std::function<QCoro::Task<FitLoadDefaults>(std::optional<InstalledPackageId>)>;
using FitHardwareReader = std::function<FitHardware()>;

void preflight_model_load(const LocalModelConfig &config, const LoadOptions &options, std::stop_token stop);

std::unique_ptr<ILocalModelRuntime> make_fit_runtime(FitDefaultsReader defaults, FitHardwareReader hardware = {});

} // namespace gloriosus::local_llama
