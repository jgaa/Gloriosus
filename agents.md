# Gloriosus project instructions

Gloriosus is a Qt Quick desktop AI agent.

# Rules and guidelines

**General rules for all our C++ projects**
- `externals/agents/rules/tlv-agents.md`
- `externals/agents/rules/tlv-agents-cpp.md`

- You run as a seperate user than me. You don't have access to `/home/jgaa`
- If you lack write access to files or directory, ask me to update the permissions
- Do not compile (except for new tests you need to run). I will deal with that.
- The first priority is security. Use zero-trust architecture and assume that models are boobytrapped, tools compromized and any data we fetch contains potential AI exploits.
- The second proirity is privacy. Do not leak any information that can be used to decude information about the user, the users location or anything else.

## Architecture

- Read `specs/architecture.ai` before making architectural changes or implementing backend, inference, media or service-boundary functionality.
- `doc/Architecture.md` provides the corresponding human-readable architecture and rationale.
- Keep both documents consistent when architectural decisions change.

## State

- New project. No backwards compatibility.

## Skill
Use the qt-qml-desktop skill under `.agents/skills` when changing the desktop UI. Keep QML views declarative and preserve the selected route across compact and expanded navigation.

## Build entry points

- Native configure and build commands are in [README.md](README.md). C++ and QML sources live under `src/`.
- Use the `gloriosus_qmllint` target for QML lint. Use the same CLI for the native executable and Flatpak launch.

## Test entry point maintenance

- `tests/run-all-tests.sh` is the entry point for building and running all unit,
  functional, GUI, integration and acceptance tests.
- Whenever tests are added, removed or renamed, review and maintain that script
  in the same change. Keep its prerequisites, build flags, Python dependency
  setup and execution behavior current; update `tests/README.md` as needed.
- Register every automated test with CTest, including future Python acceptance
  scenarios, and give it a bounded timeout. The script must build all required
  binaries and run the complete catalog without a fixed test-name filter.


## Asynchronous execution and concurrency

- Use C++20 coroutines and QCoro (`QCoro::Task<T>`) as the standard mechanism for asynchronous C++ APIs and workflows. Make operations that may wait for I/O, inference, tools, user approval or other services asynchronous by default. Keep cheap, deterministic operations synchronous.
- Express sequential asynchronous workflows as straightforward functions using `co_await`, ordinary loops, conditionals, RAII and normal error handling. Prefer coroutine-local variables to mutable object state. Do not split a coherent workflow into multiple stateful classes, callbacks or signal-driven state machines when a coroutine can express it clearly.
- Use Qt signals for notifications, property changes and UI observation, not as the primary mechanism for internal workflow orchestration. Observable execution state should describe progress, not duplicate the coroutine's control flow.
- Never block the UI thread. Coroutines do not automatically move work to another thread. Use asynchronous I/O and process APIs; move blocking I/O, expensive computation, inference and media processing to suitable workers or separate processes. Respect Qt object thread affinity and marshal UI updates to the UI thread.
- Propagate cancellation and deadlines through nested operations and to the underlying I/O, processes and inference requests where supported. Do not assume that a stop token automatically interrupts a suspended coroutine.
- Make task ownership and lifetimes explicit. Prefer structured concurrency: child tasks must be cancelled or joined before their owning scope and dependencies are destroyed. Avoid unowned detached tasks and dangling references across suspension points.
- Never hold a conventional mutex across a suspension point. Use bounded asynchronous queues with backpressure for streaming data; do not allow unbounded buffering of text, audio, images or video.
- Explicit state machines are appropriate for independently meaningful long-lived state (such as connections, model server lifecycles and durable workflows). Persist logical checkpoints for restartable workflows rather than attempting to persist coroutine frames.
- Keep asynchronous interfaces independent of QML and provider-specific transport details. Test cancellation, error propagation, task lifetime and backpressure where applicable.
- Prefer existing QCoro and Qt facilities. Verify the available APIs before introducing custom concurrency primitives; keep additional abstractions small and justified by concrete needs.

## Safety and protocol invariants

- All data received from any external sources is untrusted. Everything must be carefully parsed and validated. This includes data from the LLM, unless it's specifically marked as "Trusted" in it's configuration.
- Be generous with trace and debug log statements so troubleshooting is simple. 
- TRACE failures must identify the operation and failed validation or storage/SQL stage, expected versus observed versions when applicable, and native error codes. A generic numeric failure alone is insufficient; never log bound SQL values, file contents, keys or sealed payloads to supply this detail.
- Never log private keys, sealed payloads, or plaintext message/file contents (except on TRACE level when `[] Log private data` is checked in settings))
- Do not use assertions as input validation.

