#pragma once

#include "local_profile.h"

#include <common.h>

namespace gloriosus::local_llama {

// Start inference and passive assessments from the same upstream defaults.
inline common_params load_parameters(const LoadOptions &options)
{
    common_params params;
    params.n_parallel = options.slot_count.value_or(1);
    if (options.context)
        params.n_ctx = *options.context;
    if (options.gpu_layers)
        params.n_gpu_layers = *options.gpu_layers;
    if (options.flash_attention == LoadOptions::FlashAttention::Enabled)
        params.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_ENABLED;
    else if (options.flash_attention == LoadOptions::FlashAttention::Disabled)
        params.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_DISABLED;
    return params;
}

} // namespace gloriosus::local_llama
