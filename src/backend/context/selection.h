#pragma once

#include <gloriosus/context.h>

#include <cstdint>
#include <span>
#include <stdexcept>

namespace gloriosus::context {

enum class Action { Keep, Omit, Summarize, ArchiveAndSummarize, Overflow };

struct Selection {
    Action action;
    std::size_t count; ///< Oldest complete turns affected.
    bool pin_prompt = false; ///< Retain only the first user message of the removed prefix.
};

/** @brief Pure planning shared by preview and prepare. All costs include framing.
 *  fixed includes root, tools, continuation and active input. limit already
 *  excludes output reservation. first_prompt is included in turns.front().
 *  summary_budget reserves space for the replacement when planning compaction.
 *  Always measure the actual assembled request again before dispatch.
 */
inline Selection select(ContextSettings settings, std::uint64_t limit, std::uint64_t fixed,
                        std::span<const std::uint64_t> turns, std::uint64_t first_prompt,
                        std::uint64_t summary_budget)
{
    if (settings.free_percent >= 100)
        throw std::invalid_argument{"Invalid context headroom"};
    if (fixed > limit)
        return {Action::Overflow, 0};
    if (settings.mode == ContextMode::NoHistory)
        return {Action::Omit, turns.size()};
    const auto available = limit - fixed;
    auto remaining = available;
    auto start = turns.size();
    while (start && turns[start - 1] <= remaining)
        remaining -= turns[--start];
    if (!start)
        return {Action::Keep, 0};
    if (settings.mode == ContextMode::FullHistory)
        return {Action::Overflow, 0};

    const bool fifo = settings.mode == ContextMode::Fifo;
    const bool smart = settings.mode == ContextMode::Smart;
    if (!fifo && !smart && settings.mode != ContextMode::Compact)
        throw std::invalid_argument{"Unknown context mode"};
    const auto reserve = fifo ? first_prompt : summary_budget;
    if (reserve > available)
        return {Action::Overflow, 0};
    remaining = available - reserve;
    start = turns.size();
    const auto recent = fifo ? 0 : settings.recent_turns;
    while (start && turns.size() - start < recent) {
        if (turns[start - 1] > remaining)
            return {Action::Overflow, 0};
        remaining -= turns[--start];
    }
    const auto margin = limit / 100 * settings.free_percent +
                        (limit % 100 * settings.free_percent + 99) / 100;
    while (start > 1 && remaining >= margin && turns[start - 1] <= remaining - margin)
        remaining -= turns[--start];
    if (fifo)
        return {Action::Omit, start, true};
    return {smart ? Action::ArchiveAndSummarize : Action::Summarize, start};
}

} // namespace gloriosus::context
