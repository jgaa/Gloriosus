#pragma once

#include <cstddef>

namespace gloriosus::tools::luau {

inline constexpr std::size_t source_bytes = 64 * 1024;
inline constexpr std::size_t input_bytes = 1024 * 1024;
inline constexpr std::size_t request_bytes = input_bytes + source_bytes * 6 + 1024;
inline constexpr std::size_t output_bytes = 64 * 1024;
inline constexpr std::size_t print_bytes = 16 * 1024;
inline constexpr std::size_t vm_bytes = 32 * 1024 * 1024;
inline constexpr unsigned json_depth = 32;
inline constexpr unsigned interrupts = 100'000; // VM safepoints, not instructions.

} // namespace gloriosus::tools::luau
