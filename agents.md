# Gloriosus project instructions

Gloriosus is a Qt Quick desktop AI agent.

If `.agents-local.md` exists in the repository root, read it and follow its instructions for the local checkout.

# Rules and guidelines

**Shared C++ guidelines**
- `externals/agents/rules/tlv-agents.md`
- `externals/agents/rules/tlv-agents-cpp.md`

- Prioritize security. Use a zero-trust architecture and assume that models, tools, and fetched data may be compromised or adversarial.
- Protect privacy. Do not disclose information that could reveal the user's identity, location, or other private details.

## Architecture

- For the Model Hub, read only the requested stage in `specs/model-hub-N.ai` (1 inventory, 2 repositories, 3 downloads, 4 fit, 5 desktop). Default to 1. Inspect earlier implementation and shared headers as needed.
- For the Transcript workspace read only the requested stage in `specs/transcript-N.ai` (1 recording and offline transcription, 2 import, live preview and workflow handoff, 3 compression and capture reuse). Default to 1.
- Read `specs/architecture.ai` before making architectural changes or implementing backend, inference, media or service-boundary functionality.
- `doc/Architecture.md` provides the corresponding human-readable architecture and rationale.
- Keep both documents consistent when architectural decisions change.
- Read `specs/local-llama.ai` for embedded llama.cpp, GGUF inspection, model residency or the in-process chat adapter. Start with its feasibility checks.
- Read `specs/sse.ai` only when implementing, modifying, reviewing or testing SSE parsing or its HTTP streaming integration. Do not load it for unrelated tasks.

- Read `specs/model-profiles.ai` when implementing, modifying, reviewing or testing model discovery, capability classification, output normalization, compatibility overrides or chat-specific inference configuration. Do not load it for unrelated tasks.

- Read `specs/model-capability-discovery.ai` when implementing or reviewing automatic capability refresh, per-chat unsafe-tool enablement, multimodal attachment controls, attachment storage references or media request serialization. Follow it together with model-profiles.ai and chat-input.ai.

- Read `specs/tools.ai` when implementing or reviewing tool contracts, registry, native/network/MCP tools, approvals or agent loop.
- Read `specs/assistants.ai` when implementing or reviewing assistants, personalities, default bootstrap, chat association, assistant invocation or related UI. Follow its explicit layout and acceptance criteria.
- Read `specs/context-management.ai` for context selection, compaction, memory tools and workflow isolation.
- Read `specs/prompts.ai` when implementing or reviewing root prompts, macro expansion, chat prompt settings or context construction.

- Read `specs/network-proxy.ai` for proxy settings, controlled HTTP routing and related tests. Implement this before expanding web tools.
- Read `specs/web-search.ai` for web search/fetch providers, source discovery, inbound content authorization and document-result interface; do not load for unrelated tasks.

- Read `specs/chat-input.ai` when implementing or reviewing the chat composer, context meter, answer actions, usage popup or Notes.

## State

- New project. No backwards compatibility.

## Skill
Use the qt-qml-desktop skill under `.agents/skills` when changing the desktop UI. Keep QML views declarative and preserve the selected route across compact and expanded navigation.

Models Hub Discover uses full-width model cards and on-demand details as specified in `specs/model-hub-5.ai`. Exempt it from the list-detail convention below.

For pages that manage a collection of items, use the MCP Servers list-detail pattern unless the user asks for a different layout. Put the item list and add action on the left and the selected item's details or editor on the right. Show a short empty-state message in the detail pane when no item is selected. Reuse the shared sidebar components where applicable.

All new or changed UI components must support the app themes, Auto/Light/Dark modes, and UI scale.
Use inherited semantic Qt palette roles for backgrounds, text, borders, and icons, including
hover, focus, selection, and disabled states. Define theme colors centrally in `src/app/theme_data.h`.
Use the shared `window.uiScale` for component dimensions and spacing, inherit the app font,
and use `Themes.cornerRadius` for custom rounded surfaces. Verify readability and layout in
both light and dark palettes and at narrow widths with increased scale.

## Build entry points

- Native configure and build commands are in [README.md](README.md). The desktop app and its CMake file live in `src/app/`.
- Add new libraries in their own `src/` subdirectories with module-local CMake files. Put shared headers, including the logging entry point and abstract interfaces, under `include/gloriosus/`. Keep implementation headers alongside their source files.
- Use the `gloriosus_qmllint` target for QML lint. Use the same CLI for the native executable and Flatpak launch.
- Preserve `-p|--profile <name>` and explicit profile paths. Resolve profile paths before opening settings, logs, or the database.
- Append SQLite migrations in `src/backend/storage/database.cpp`. Retain released steps, advance `config.schema_version` in the same transaction, and test upgrades from older schemas when adding a step.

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

- All data received from any external sources is untrusted. Everything must be carefully parsed and validated, including data from models marked trusted. Trust configuration never bypasses structural validation or authorization.
- Be generous with trace and debug log statements so troubleshooting is simple. 
- TRACE failures must identify the operation and failed validation or storage/SQL stage, expected versus observed versions when applicable, and native error codes. A generic numeric failure alone is insufficient; never log bound SQL values, file contents, keys or sealed payloads to supply this detail.
- Never log private keys, sealed payloads, or plaintext message/file contents (except on TRACE level when `[] Log private data` is checked in settings))
- Do not use assertions as input validation.

