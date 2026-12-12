#pragma once

#include <cstddef>

namespace gloriosus {

/** @brief Selection policy for one chat or independent workflow step. */
enum class ContextMode { FullHistory, NoHistory, Fifo, Compact, Smart };

struct ContextSettings {
    ContextMode mode = ContextMode::FullHistory;
    unsigned free_percent = 20; ///< Soft target after pressure, excluding reserved output.
    std::size_t recent_turns = 4; ///< Complete turns before the protected active turn.
};

} // namespace gloriosus
