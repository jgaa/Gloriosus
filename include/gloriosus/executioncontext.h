#pragma once

#include "gloriosus.h"

#include <chrono>
#include <optional>
#include <stop_token>

namespace gloriosus {

/** @brief Backend-local execution control, never a frontend/RPC payload.
 *  Authorization is enforced by backend services using the execution ID;
 *  callers must not be able to grant themselves permissions.
 */
struct ExecutionContext {
    ExecutionId id;
    std::stop_token cancellation;
    std::optional<std::chrono::steady_clock::time_point> deadline;
};

} // namespace gloriosus
