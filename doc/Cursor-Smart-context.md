# Implement the shared post-answer hook and Smart context management

Work in Gloriosus. Read agents.md and specs/context-management.ai first,
then the applicable architecture, chat-input, prompts, assistants, tools,
model capability and storage rules. Follow shared and Smart acceptance criteria.
Inspect the actual checkout. Treat the existing manager and tests as a
starting point. Plan briefly, then implement and test in this task.

Keep the existing brain toggle and helper selector. Replace the old
pre-send summary path for Smart. Preserve the other strategies and tests. Implement
the shared afterAnswer lifecycle for all five at the backend boundary.
Dispatch once to the active manager. Full history retains the turn, No
history carries nothing forward. FIFO, Compact and Smart append until
pressure warrants reduction. FIFO evicts locally, Compact uses the main
model, Smart uses its helper. Keep the decision outside Session. Test
all five paths. Only Smart needs new feature integration in the desktop. No five-mode menu, tiered memory, vector database or workflow work.

1. After each successful final main answer, publish it immediately and run
   the selected policy hook. For reducing policies use the local check. Use 80% to trigger and 60% as the target, with
   the specified cooldown. Below pressure, do no helper inference or full
   log serialization. Measure the working context, not transcript length.
2. Build a scoped read-only snapshot of the complete conversation event
   history from existing data. Include previously compacted material.
   Use bounded QCoro work under registered execution policy. Keep the UI
   responsive and prevent recursive, overlapping or stale jobs.
3. For a tool-capable helper, expose only the three scoped list/read/search
   operations through the authorized gateway. Otherwise supply the entire
   permitted history as JSON, batching safely when necessary. Use the same
   structured result contract in both paths.
4. Validate and atomically cache the proposed replacement prefix. Preserve
   the root, last four completed turns and original transcript. Use the
   result on the next regular main request and in the meter. Never trigger
   another main answer automatically. Keep valid state on failure.
5. Exercise the acceptance cases in specs/context-management.ai with
   deterministic fake providers. Inspect actual payloads and call counts.
   Build, run applicable tests and QML lint for UI changes. Maintain the
   test runner and update documentation to match shipped behavior.

Reuse existing services. Prefer small C++ components and QCoro coroutines.
Resolve routine details independently. Report changes, test results and
any remaining limitations. Do not claim completion for disconnected code.
