# Implement Smart context management only

Work in Gloriosus. Read agents.md and specs/context-management.ai first,
then the applicable architecture, chat-input, prompts, assistants, tools,
model capability and storage rules. The Smart sections define acceptance.
Inspect the actual checkout. Treat the existing manager and tests as a
starting point. Plan briefly, then implement and test in this task.

Keep the existing brain toggle and helper selector. Replace the old
pre-send summary path for Smart. Leave other modes and unrelated features
alone. No five-mode menu, tiered memory, vector database or workflow work.

1. After each successful final main answer, publish it immediately and run
   the local pressure check. Use 80% to trigger and 60% as the target, with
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
