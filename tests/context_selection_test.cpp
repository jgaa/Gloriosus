#include "../src/backend/context/selection.h"
#include <array>
#include <limits>

using namespace gloriosus;
using namespace gloriosus::context;

int main()
{
    constexpr std::array<std::uint64_t, 5> turns{30, 20, 20, 10, 10};
    const auto plan = [&](ContextMode mode, unsigned fixed = 20, unsigned recent = 2) {
        return context::select({mode, 20, recent}, 100, fixed, turns, 10, 15);
    };
    if (plan(ContextMode::FullHistory).action != Action::Overflow ||
        plan(ContextMode::FullHistory, 10).action != Action::Keep)
        return 1;
    if (plan(ContextMode::NoHistory).count != 5 ||
        plan(ContextMode::NoHistory, 101).action != Action::Overflow)
        return 2;
    const auto fifo = plan(ContextMode::Fifo);
    if (!fifo.pin_prompt || fifo.count != 2 || fifo.action != Action::Omit ||
        plan(ContextMode::Fifo, 91).action != Action::Overflow)
        return 3;
    if (plan(ContextMode::Compact).action != Action::Summarize ||
        plan(ContextMode::Smart).action != Action::ArchiveAndSummarize ||
        plan(ContextMode::Smart).count != 2 ||
        plan(ContextMode::Compact, 70).action != Action::Overflow ||
        plan(ContextMode::Compact, 10).action != Action::Keep)
        return 4;
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    constexpr std::array<std::uint64_t, 2> huge{max, max};
    if (context::select({ContextMode::Fifo}, max, 1, huge, 1, 0).count != 2)
        return 5;
}
