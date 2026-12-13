#pragma once

#include "gloriosus.h"

#include <chrono>
#include <optional>
#include <stop_token>

namespace gloriosus {

/** @brief Backend-local execution control, never a frontend/RPC payload.
 *  Authorization is enforced by backend services using the execution ID;
 *  callers must not be able to grant themselves permissions. The stop token
 *  and deadline can narrow the execution lifetime established by the backend.
 */
struct ExecutionContext {
    ExecutionId id;
    std::stop_token cancellation;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    ContentPolicy input_policy; ///< Additional source restrictions inherited by this operation.
    bool attribute_usage = false; ///< Include helper usage under the parent interaction.
    bool local_measurement = false; ///< Do not refresh media capabilities while estimating a maintenance candidate.
};

} // namespace gloriosus
