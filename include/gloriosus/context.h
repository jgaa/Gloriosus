#pragma once

#include <cstddef>

namespace gloriosus {

/** @brief Selection policy for one chat or independent workflow step. */
enum class ContextMode { FullHistory = 0, NoHistory = 1, Fifo = 2, Compact = 3, Smart = 4 };

constexpr bool validContextMode(ContextMode mode)
{
    return mode >= ContextMode::FullHistory && mode <= ContextMode::Smart;
}

struct ContextSettings {
    ContextMode mode = ContextMode::FullHistory;
    unsigned free_percent = 40; ///< Soft target after pressure, excluding reserved output.
    std::size_t recent_turns = 4; ///< Complete turns before the protected active turn.
};

} // namespace gloriosus
