#pragma once

#include <gloriosus/localmodel.h>

#include <vector>

namespace gloriosus::local_llama {

struct LoadOptions {
    enum class FlashAttention { Auto, Enabled, Disabled };
    std::optional<int> context;
    std::optional<int> threads;
    std::optional<int> gpu_layers;
    std::optional<FlashAttention> flash_attention;
    std::optional<int> slot_count;
    bool operator==(const LoadOptions &) const = default;
};

struct Profile {
    ProviderId provider;
    ResidencyGroupId default_group;
    QJsonObject load_defaults;
    std::vector<ResidencyGroup> groups;
    std::vector<LocalModelConfig> models;
};

Profile default_profile(ProviderId provider);

// Validate a whole candidate profile before changing its stored configuration.
void validate_profile(const Profile &profile);

// An unset field leaves the embedded engine's default in effect.
LoadOptions resolve_load_options(const QJsonObject &provider, const QJsonObject &group, const QJsonObject &model);

} // namespace gloriosus::local_llama
