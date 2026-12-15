#pragma once

#include <gloriosus/ilocalmodelruntime.h>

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

std::unique_ptr<ILocalModelRuntime> make_fit_runtime(FitDefaultsReader defaults, FitHardwareReader hardware = {});

} // namespace gloriosus::local_llama
