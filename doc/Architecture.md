# Gloriosus architecture

Status: agreed initial architecture; implementation is incremental.

Gloriosus is a native Qt Quick AI agent for local and cloud inference, with security and privacy as its first priorities. It is designed to work offline and eventually support shared conversations, remote backends, distributed inference, helper agents and workflows. Phase 1 is a useful desktop application, not a distributed system.

The companion [architecture specification for coding agents](../specs/architecture.ai) states the implementation constraints. Project-wide development rules are in [agents.md](../agents.md).

## 1. Modular monolith

Initially the frontend and backend are linked into one executable. The separation is a C++ interface boundary, not a process boundary. Neither serialization nor IPC is required.

```mermaid
graph TD
    subgraph Frontend
        UI[QML views] <--> VM[C++ view models]
    end
    subgraph API[Shared C++ API]
        SVC[Async service interfaces]
        EVT[Typed backend events]
    end
    subgraph Backend
        CHAT[Conversation service] --> AGENT[Agent runtime]
        CHAT --> ASST[Assistant service]
        ASST --> STORE
        AGENT --> ASST
        AGENT --> CTX[Context builder]
        AGENT --> INF[Inference service]
        AGENT --> TOOL[Tool service]
        AGENT --> MEDIA[Media service]
        CHAT --> STORE[Storage service]
        POLICY[Security and privacy policy]
        POLICY --> INF
        POLICY --> TOOL
        POLICY --> MEDIA
        POLICY --> STORE
        INF --> REG[Model registry and manager]
    end
    VM --> SVC
    EVT --> VM
    SVC --> CHAT
    SVC --> ASST
    SVC --> REG
    SVC --> MEDIA
    CHAT --> EVT
    AGENT --> EVT
    REG --> EVT
    MEDIA --> EVT
    INF --> OA[OpenAI]
    INF --> AN[Anthropic]
    INF --> LL[External llama-server]
    INF --> LOCAL[Embedded llama.cpp]
    INF --> WH[Local whisper.cpp]
```

These boxes identify responsibilities, not a mandatory class for each box. Implement only components needed by the current milestone.

### Dependency direction

| Component | Responsibility |
|---|---|
| Shared API | Native value types, service contracts and events |
| Frontend | QML, view models, user input, presentation and local media devices |
| Backend | Authoritative application state, orchestration, policy, inference, tools and storage |
| Composition root | Constructs services and connects them to the frontend |

The `gloriosus-api` library exports the shared contract and compiles the Qt meta-object for the event source. The `gloriosus-backend` static library implements backend functionality. The frontend consists of the `gloriosus-ui-models` static library and the `gloriosus-ui` static QML module. Model unit tests link the same C++ library as the app and can run without loading its QML module. Frontend and backend each depend on the API. The executable compiles `main.cpp`, links the libraries, and owns startup and composition.

## 2. Service boundary and events

Expose small cohesive asynchronous interfaces for commands and queries. A conversation service might offer list/get/create, submit a message and cancel an execution. A model service exposes available models, configuration and status. Media services provide asset access and transcription. Add other interfaces when there is a consumer.

Illustrative interface (not a frozen signature):

```cpp
class IConversationService {
public:
    virtual ~IConversationService() = default;
    virtual QCoro::Task<Conversation> getConversation(ConversationId id) = 0;
    virtual QCoro::Task<ExecutionId> submitMessage(
        ConversationId id, Message message) = 0;
    virtual QCoro::Task<void> cancelExecution(ExecutionId id) = 0;
};
```

Use ordinary C++ value types, typed identifiers and variants. Public request/result data must be representable across a process boundary; do not expose live backend objects, process-local handles or implementation callbacks in those payloads. Local interface references, internal callbacks and RAII handles are fine inside the implementation. Prefer moves and shared immutable buffers where useful.

The backend is authoritative for conversations and execution state. The frontend sends commands, queries snapshots and subscribes to typed events. A command starting a long-running operation returns an execution ID after acceptance; the backend owns that execution independently of the view that initiated it. A simple Qt signal is sufficient for local event delivery. Establish subscriptions before starting operations or use snapshots to recover from missed notifications.

```mermaid
sequenceDiagram
    participant UI as Frontend
    participant BE as Backend
    participant AI as Inference adapter
    UI->>BE: Submit message
    BE-->>UI: Execution ID
    BE->>AI: Infer
    loop Streaming
        AI-->>BE: Typed inference event
        BE-->>UI: Message delta or progress
    end
    AI-->>BE: Final result
    BE-->>UI: Message finalized
    BE-->>UI: Execution completed
```

Events carry relevant conversation, message, execution or model identifiers. Distinguish durable changes (message finalized, configuration changed) from transient deltas and progress. Batch frequent UI updates without losing content. Terminal outcomes include completion, failure and cancellation. The frontend can switch conversations without stopping their executions.

Phase 1 needs neither event sourcing nor a replay protocol. Queries return current authoritative state.

### Future remote implementation

```mermaid
graph LR
    UI[Frontend] -->|Direct calls| LOCAL[Local backend]
    UI2[Future remote frontend] --> PROXY[Remote service proxy]
    PROXY <-->|gRPC and event stream| RPC[RPC service wrapper]
    RPC --> BACK[Same backend implementation]
```

The future proxy implements the same frontend-facing service contracts. RPC wrappers convert native types into wire types and back. Introduce Qt Protobuf only when there is an actual benefit; do not require protobuf-generated types, serialization, sockets, a backend thread or a remote implementation for local calls. Remote authentication, mTLS, authorization, reconnect and synchronization semantics will be designed when distribution is implemented.

## 3. Asynchronous execution

QCoro and C++20 coroutines are the standard for operations that wait. Keep inexpensive synchronous functions synchronous. Express workflows with ordinary loops, conditions, local variables, RAII and `co_await`. Signals report observable state; they should not replace readable coroutine control flow.

Most orchestration can run on the main Qt event loop. Coroutines do not move computation to another thread. Blocking or expensive work belongs on workers or in separate processes.

| Work | Initial execution |
|---|---|
| QML and view models | Main Qt thread |
| Agent and service orchestration | Main event loop |
| HTTP transport | Qt Network with QCoro |
| Process I/O | Asynchronous Qt APIs |
| SQLite | Storage worker |
| Whisper inference | Dedicated worker |
| Heavy media processing and parsing | Worker or subprocess |
| Local LLM inference | Embedded llama.cpp library or external llama-server |

Propagate cancellation and deadlines to child operations and underlying I/O. Own tasks explicitly; join or cancel children before their dependencies disappear. Do not hold conventional mutexes across suspension points. Streaming queues must be bounded and support backpressure. Use existing Qt/QCoro mechanisms before adding reusable primitives. Persist logical checkpoints, not coroutine frames, for future durable workflows.

## 4. Model abstraction

The application owns its multimodal content and inference representation. Provider wire formats are adapter details. Separate:

| Concept | Meaning |
|---|---|
| Modality | Text, image, audio, video, document, vector |
| Operation | Generate, analyze, transcribe, translate, edit, embed, rerank, classify |
| Feature | Tools, reasoning, structured output, streaming, caching, timestamps |
| Protocol | How a particular endpoint is invoked |
| Deployment | Local library, local server, LAN or cloud |

Model identity combines provider instance ID and provider-specific model ID. A provider instance has configuration, endpoint and credential references; multiple instances of the same protocol are allowed. A model descriptor exposes operations with input/output modalities, supported combinations, features, constraints and typed parameters with defaults/ranges. Capabilities are those available through the selected deployment, not merely those advertised by the model family. Unknown capabilities are not assumed supported.

Keep provider-specific options and metadata available through validated extensions. Normalize reasoning controls (effort, budget or toggle) where appropriate without assuming all providers implement identical controls. Do not silently drop requested capabilities or substitute a different model.

### Provider selection and configuration

The Models page lists saved provider instances. **+ Add provider** offers **General OpenAI** for OpenAI-compatible servers such as llama.cpp. Users can save an instance with an empty catalog or preview its catalog first, then save both together. The selected provider shows grouped models, per-model settings and enable switches. Groups use the provider’s advertised family when available. Otherwise the catalog extracts a base family and major generation from the model name or native ID. A saved group override takes priority. **+ Add model** accepts a manual native ID for that provider. One configured instance can serve a single model or several models with distinct native IDs. Each configured instance has its own stable ID, display name, endpoint, credentials and options. Users may create multiple instances of the same type. The main model picker lists models from enabled, configured instances only; it does not advertise every supported provider. Provider credentials are write-only through the configuration API and never appear in catalog responses or events. The local catalog stores them in a separate table in the profile database, protected by the database file permissions.

### Embedded llama.cpp

Each profile in a supporting build has one configurable **Embedded llama** provider with a persistent ID. Its SQLite library can be empty or contain many registered GGUF models. Each model retains its own identity, overrides and residency group across rescans and relocation. External llama-server instances continue to use General OpenAI and can be configured independently.

The Models page registers files or directories by reference using the desktop’s native picker. On Flatpak it keeps the document paths returned by XDG Desktop Portal. The backend also accepts registrations for completed managed downloads. It inspects metadata on workers and keeps availability separate from runtime state. The residency manager holds a lease for each invocation, delegates slot scheduling to upstream, and evicts idle weights within the requested group. The default group holds one model. For the embedded provider, call the upstream Chat Completions handler in memory so upstream handles templates, sampling, reasoning and tool formatting. Reuse our JSON and streaming response handling without opening a listening socket. Prove this against a pinned revision before committing to its internal APIs. Keep llama.cpp and GGML behind a private module boundary.

```mermaid
graph TD
    P[Local provider] -->|Discover| I[GGUF inspector]
    P -->|Acquire lease| M[Residency manager]
    M --> R[Reasoning group]
    M --> C[Context group]
    M --> S[Security group]
    R --> A[Loaded reasoning model]
    C --> B[Loaded context model]
    S --> D[Loaded security model]
```

A task assignment selects a model. A residency group determines which loaded models can displace one another. The family groups on the Models page remain presentation settings. Each local provider starts with one default residency group, with capacity one. Users can add groups and increase capacity. For example, switching reasoning models waits for any active reasoning lease, then replaces the idle model while the context and security models stay loaded. Groups share physical hardware and do not reserve VRAM.

Each invocation holds a lease until generation and pending callbacks finish. Release it before calling tools or helpers. Keep idle models warm and evict the least recently used idle member when space is needed. The upstream context schedules inference slots within each model. QCoro bridges blocking work to the backend without blocking Qt's event loop.

Inspect GGUF metadata and templates before loading weights. Record evidence and uncertainty in model profiles, then refine capabilities on load. See [local-llama.ai](../specs/local-llama.ai) for implementation order, isolation limits and acceptance tests.

The initial public contracts live in `include/gloriosus/`, namespace `gloriosus`. Each interface has its own header. Shared values are separate from implementation-local execution controls. The event source is a Qt signal emitter; its implementation target must arrange MOC processing when it is first used.

### Configurable providers and models

Protocols are native C++ implementations. Provider types supply defaults and describe configurable properties; provider instances contain user settings (including base URL, endpoint paths, discovery and authentication configuration); model records contain discovery metadata, explicit overrides and inference defaults. Discovery is optional. Qt Network and QCoro fetch a bounded JSON catalog from the saved server base URL and model list path, which defaults to `/v1/models`. A successful refresh replaces the discovery snapshot in one SQLite transaction. Matching uses the exact native ID within the provider. User overrides, groups, enabled states and manual entries persist across refreshes. Absent discovered-only entries disappear from settings and selection while their user settings remain available if the IDs return. Failed and cancelled requests leave the catalog intact.

Capabilities, deployment constraints and preferences are distinct. The effective model descriptor advertises supported, unsupported or unknown features and options, with accepted ranges and values. The chat toolbar shows only supported controls; advanced model settings can override incomplete metadata and supply arbitrary provider-specific arguments. Common inference options are typed C++ values with optional fields, not wire JSON. Validated extensions accommodate unknown arguments, but may not replace protected identity, messages, tools, credentials, destination or streaming semantics.

Defaults resolve from provider/model defaults through instance preferences, user model preferences, assistant preferences, conversation and individual request; task constraints remain independent. Constraints and security policy are independent of preference precedence. Context window, input/output limits and the user's context budget are distinct. Optional token counting can be added when needed; estimates must account for tool definitions, instructions, continuation, media and reserved output.

```mermaid
graph TD
    TYPE[Native provider type] --> INST[Configured instance]
    INST --> DISC[Optional discovery]
    INST --> MAN[Manual models and overrides]
    DISC --> RES[Resolve effective model]
    MAN --> RES
    RES --> UI[Supported chat controls]
    RES --> INF[Inference service]
```

Use shared HTTP facilities and native C++ specialization for actual protocol differences. The Generic OpenAI adapter uses the bounded SSE parser and controlled HTTP transport under `src/backend/inference/http`, following `specs/sse.ai`. Defer scripting, generic REST engines, external provider profile formats and plugin ABI until real implementations justify them.

### Model profiles and output conventions

Model profiles distinguish capabilities, native model conventions and the effective output representation exposed by a provider. Initially, the llama.cpp adapter discovers available model-specific metadata and falls back to deterministic model-name matching for unknown fields. Guesses retain their provenance. The Chat properties allow explicit overrides, while specialized helper invocations can supply their own known conventions independently of the chat. The inference layer snapshots the effective profile for each invocation and prefers provider-normalized structured events over parsing raw text. Further discovery methods are added with providers; active inference probes come last. See [model-profiles.ai](../specs/model-profiles.ai) for the detailed requirements.

### Common inference service

Chat, media and stateless helper operations call the same backend-local inference service. It resolves model and options, authorizes canonical input, dispatches to a configured provider, normalizes events and records eligible statistics. Each invocation has an ID distinct from its parent execution. The inference service loads the current catalog entry for the selected, enabled model and resolves defaults before validating the request. The provider adapter encodes the request and parses JSON or SSE replies. It reports cumulative usage and performance snapshots through the backpressured sink. The inference service owns accounting and awaits terminal storage before returning. A helper can perform a bounded structured inference without creating a conversation or an autonomous agent. Use explicit task-to-model assignments when helpers are implemented; automatic routing is deferred.

Adapters encode and decode their wire protocol and never execute application tools. Use controlled HTTP transport to authorize the encoded destination, headers, redirects and final payload before injecting scoped credentials. Deployment (embedded, loopback, LAN or cloud) does not establish trust. Native code is still trusted process code; this interface is not a sandbox.

### Phase 1 inference backends

| Backend | Scope |
|---|---|
| OpenAI Responses | Native cloud adapter |
| Anthropic Messages | Native cloud adapter |
| Generic OpenAI Chat Completions / llama.cpp | Configurable local or remote endpoints; single-model and multi-model router support |
| whisper.cpp | Private transcription in the application via a library |

```mermaid
graph TD
    INF[Inference service] --> OPENAI[OpenAI adapter]
    INF --> ANTHROPIC[Anthropic adapter]
    INF --> COMPAT[OpenAI-compatible adapter]
    INF --> WHISPER[Whisper wrapper]
    COMPAT --> R1[Workstation llama-server]
    COMPAT --> R2[LAN llama-server]
    R1 --> M1[Model A]
    R1 --> M2[Model B]
    R2 --> M3[Model C]
```

The generic adapter discovers available model IDs where supported, permits manually configured IDs, and sends the exact native model ID with each Chat Completions request. The configured path defaults to `/v1/chat/completions`, relative to the provider base URL. It supports non-streaming JSON and streaming SSE, with separate typed text and reasoning and validated tool-call data. It sends a bearer header only when an API key is configured. Support llama-server router mode and distinguish available from loaded models where the server exposes that information. Keep llama.cpp-specific discovery, lifecycle and performance extensions separate from generic OpenAI-compatible behavior. Refresh reads explicit capability metadata and supported parameters when advertised. For llama.cpp it also reads model-specific properties passively and matches the returned alias. Router requests target loaded models with autoload disabled. The live per-slot context governs inference budgeting. The GGUF training context is shown separately in model Advanced settings and the discovery log, including when a model is unloaded. Discovered tool calling support controls eligibility for the existing tool catalog and approval checks. Model and chat preferences take precedence where the deployment permits them. Initially the user can configure an existing endpoint; managed local llama-server can follow. Let the server manage model loading and GPU resources. Do not build an independent GPU scheduler.

A model lease can be added when needed for managed model lifetimes; cloud and external endpoints must not pay for unnecessary resource-management machinery.

### Multimodal requests and results

A message has an identity, role, ordered typed content parts and metadata. The content model must accommodate text, images, audio, video, documents, transcripts, vectors, structured results, tool calls/results and reasoning content (including opaque continuation data when required by a provider). Reasoning is not ordinary user-visible text. Preserve tool correlation IDs and content ordering. Keep opaque continuation state separate from readable reasoning, scoped to its originating provider instance, model and applicable session. Do not automatically replay it to other models or allow context optimization to discard state required for an active execution. Apply the same privacy and storage policy as its source.

Use asset references for large media. Keep media metadata, source relationships and time ranges. A transcript contains language, timestamped segments, optional word timestamps, confidence and speaker labels when available, and a reference to its source asset when applicable.

Inference should be asynchronous and streaming-oriented. Typed events accommodate text/reasoning deltas, tool-call fragments and completed calls, transcript updates, audio chunks, media previews, completed assets, progress, usage, errors and completion. Validate complete tool calls before execution. Use cancellation and bounded buffering. Preserve validated provider-specific usage and performance metadata. Normalize completion reasons so truncated tool calls cannot be mistaken for completed calls. Await the event sink for backpressure and never publish after the invocation completes.

Design for both request/response inference and eventual bidirectional sessions, without implementing unused interfaces or a real-time session protocol in phase 1. The representation must support both input and output of audio, images and video, even where an adapter only implements a subset.

### Model Hub

The Model Hub owns repository discovery, managed downloads and the installed
package inventory. The inference catalog still describes runnable models in
configured providers. A published variant has a source, revision and complete
file set. Its installed package ID is independent of the provider's model ID.
Each profile stores one ordered set of file references per installed package.
External imports retain their native or portal references. Package availability
reflects whether the required files are accessible, independently of runtime
binding and residency.

An explicit search queries one repository. Its adapter exposes available
sorts and filters, keeps credentials scoped to that source, and bounds
metadata requests and continuations. Search results retain tentative publisher
or name claims and flag partial coverage. Discover scopes the repository query
to an intended use offered by a functional runtime integration. Embedded
llama.cpp contributes a GGUF purpose. Hugging Face maps it to its llama.cpp
application filter while retaining compound capability matching locally.
The query sends no hardware information or parameter bound. The parameter
index does not establish missing-value coverage or the total memory needed
by a specific variant.

The profile owns download jobs and emits typed invalidations as their snapshots
change. A job re-resolves its pinned manifest when it resumes and appends to a
partial file only when the repository metadata, strong entity tag and byte
range agree. Repository policy authorizes each redirect, and credentials stay
on their origin. Files are staged and verified together before promotion and
inventory publication. An install checkpoint lets the profile publish an
already promoted package after restart. A runtime binding failure leaves the
verified package in the inventory.

Voice settings submit the built-in Whisper and cleanup package IDs to the
same queue. The backend verifies existing specialist files in place and keeps
new installs at the paths used by Whisper and cleanup. The built-in artifact
pins include a size and SHA-256 for each file.

The embedded llama.cpp adapter exposes compatible imported and installed GGUF
packages within the existing local provider. A package can also contain image,
video or audio model components for another runtime. Each runtime supplies its
own compatibility and memory estimates from stable machine budgets and workload
settings. Loading another model leaves the Hub's fit results unchanged.

The llama.cpp fit adapter reads installed tensor descriptors and uses the
pinned loader's context, slot, and cache defaults. Provider defaults and
per-model settings apply, with explicit fit workload settings taking priority.
For Llama and supported Qwen configurations the adapter budgets weights, KV
cache, scratch space, loading overhead and required projectors. For remote
GGUF packages it uses revision-pinned manifests, bounded model cards, and
byte ranges for passive tensor and shard inspection. The adapter reports a
manifest subtotal when tensor geometry is unavailable and can reject a
package whose conservative lower bound exceeds all available pools. It
derives projector names from the pinned runtime registry. Likely compatibility
uses passive evidence, while verified compatibility requires actual validation
for the relevant runtime build and purpose.

The fit budget reserves 2 GiB of system RAM and 512 MiB of GPU memory. On a
shared-memory device the GPU demand and the host portion must also fit within
the system RAM budget together. Full GPU placement includes a host portion
for input weights and buffers. Mixed placement can offload trailing layers
or keep eligible expert tensors on the CPU, and counts those tensors in the
host budget.

The desktop Settings navigator lists Models Hub after Models. The Hub has
Discover, Installed and Downloads. Its view model subscribes to inventory and job invalidations
before reading snapshots. Leaving the Hub cancels its repository and fit
requests. The profile keeps download jobs running. Discover shows a preliminary
RAM estimate from the reported total parameter count or known variant size.
Opening details loads the manifest. Explicit size filters also check manifests
in bounded batches. Verify fit reads bounded GGUF ranges for the selected
variant and assesses device placement under the configured workload. The
default view includes unverified candidates and Show unsuitable reveals
excluded candidates within the selected scope. The download confirmation
requires acknowledgement for tight or unknown estimates. Before enqueue the
backend resolves the displayed revision and variant again and checks runtime
evidence and transfer admission. Installed packages and downloads remain
available without a discovery integration. Native imports stay in Models and
specialist downloads stay in Settings.

The embedded load worker checks the actual registered files and current
memory independently before substantial allocation. Existing residency
eviction and reclaimable system memory inform the live check, and the worker
serializes model loads so concurrent loading does not consume the same
snapshot. Memory can still change after preflight. Other inference activity
and backend allocations can change peak use, and an in-process backend
failure can terminate the desktop app. A separate inference worker process
with an enforced memory limit would provide stronger containment.

## 5. Private speech and media

```mermaid
graph LR
    MIC[Microphone] --> CAP[Qt audio capture]
    CAP --> BUF[Bounded audio buffer]
    BUF --> WH[whisper.cpp worker]
    WH --> TR[Transcript with timestamps]
    TR --> EDIT[Message editor]
    TR --> ASSET[Transcript asset]
```

Whisper runs as a library through a dedicated wrapper, on a worker rather than the UI thread. Pin compatible dependencies and keep GGML details private. Verify that embedded llama.cpp and Whisper coexist without GGML symbol collisions. A module boundary alone provides no crash or security isolation. Do not introduce a general plugin framework solely for Whisper. Support local dictation and file transcription; dictation is editable before submission. No network service is required for transcription.

The download workflow checks the pinned model size and SHA-256 before installation. The local worker checks the size at each load. Settings → Voice offers optional per-use checksum verification and the explicit Verify or repair model action. Per-use checksum verification defaults to off.

Chat dictation uses a reusable Qt Multimedia microphone recorder and bounded in-memory PCM. Settings → Voice controls whether dictation is available, the input device, Whisper model, enabled languages, default language and recognition hints. The recording dialog shows elapsed recording time and input level, supports pause and cancel, and inserts completed text into the editable draft. The local transcription interface returns the detected language and timestamped segments for future reuse in the Transcript screen and file ingestion.

The planned Transcript workspace reuses the Dictation route. Capture writes to session storage independently of inference. Local Whisper processes the complete retained recording on demand. Optional cleanup produces a separate editable document. See the relevant stage in `specs/transcript-N.ai`.

The Translate workspace reuses the recording dialog and submits one generation to the private model selected in Settings → Translate. Each request contains the translation instruction and the current source text or media. It has no chat history, assistant settings, tools or provider continuation. The profile stores the model and language preferences. Source text, translations and clipboard images remain in memory. Dropped files and clipboard images both use the existing attachment authorization and transport checks. Clipboard images use a bounded in-memory PNG reference.

### Transcript

Transcript uses the existing Dictation route for long recordings and offline transcription. The profile shares a microphone lease between the workspace and short dictation. The Qt stream issues bounded reads and hands Transcript buffers to a serialized worker. The worker normalizes to 16 kHz mono PCM16, gates speech, and commits retained audio before notifying the optional live sink. An interruption stops capture until the user restarts it. Listening works without Whisper recognition weights. Skip silence uses incremental Silero when `ggml-silero-v5.1.2.bin` is installed in the profile’s Whisper directory. It uses a low-level gate when the Silero weights are unavailable. Users can disable gating.

The default Private setting keeps audio, indexes and all derived text in RAM. The budget is 256 MiB of retained private PCM per open profile. Private Temporary Disk uses an explicitly disclosed, profile-owned temporary directory for PCM and retains its metadata and text in RAM. An exclusive Transcript lock serializes access and startup cleanup. Saved sessions use profile SQLite for the session index, boundary offsets, completed recognition and formatting checkpoints. PCM lives in app-owned five-minute segments. The writer flushes audio before the database advances its offsets. Startup recovers complete samples written beyond the committed offset. Pause and silence markers use the retained timeline. As with other in-memory data, the application cannot control operating-system swap or crash dumps.

Import audio opens a native local file picker and uses Qt Multimedia’s audio decoder without an extension filter. The decoder owns its event loop and the storage worker normalizes one returned buffer at a time. Imports retain silent PCM and forward gaps in source timestamps. They can create a session or append under an existing session’s storage policy. The app adds an import boundary on success and keeps only its own normalized copy. A saved import records its starting offset and revision in SQLite before writing. Cancellation and restart recovery use that journal to trim the incomplete append before any ordinary recording recovery. Imports to Private remain in RAM unless the user selects temporary disk or saved storage.

The pinned Whisper stream example offers overlapping fixed steps and a VAD-triggered mode. Transcript uses the existing capture gate’s utterance boundaries to avoid decoding speech repeatedly on fixed steps. Continuous speech uses 12-second ranges with a one-second overlap on each available side. Timestamp midpoints assign overlapping segments to one range so repeated phrases can appear at distinct times. The independent worker loads local weights once, processes retained audio from a bounded queue and marks gaps when it falls behind. Pause keeps the preview available. Offline transcription collapses it once an authoritative result is available.

Transcribe releases the input and snapshots the retained recording. The local worker reads successive PCM blocks into one contiguous Float32 buffer, loads the selected model with a fresh inference state, and submits all retained samples in one call following the pinned Whisper CLI’s single-processor path. Whisper owns long-form windowing, seek positions, decoder context and timestamps. The worker validates the recording against Whisper’s input and buffer limits. Long recordings require enough memory for the full input, model and Whisper’s working buffers.

Successful recognition atomically replaces the stored language and timestamped segments for the source revision. Cancellation and failure preserve the recording, earlier recognition and edited text. The recognition key invalidates results from older implementations for audio coverage. Appending audio or rerunning starts recognition at sample zero. Legacy text remains readable until a successful replacement.

Settings → Voice offers temporary offline recognition controls for vocabulary, sampling, initial prompt, decoder context, token timestamps, backend, flash attention and internal logging. Reset restores the pinned CLI inference defaults with the user’s selected model, language, vocabulary and Voice backend preference. Internal logging defaults to off because it may contain private speech and vocabulary.

Settings → Voice selects the Transcript cleanup model independently of Translate. Format is enabled for available text-generation models from the embedded provider or configured private servers. Voice offers explicit, resumable downloads for S1-mini by Superwhisper Q4_K_M and OpenWhispr Text Edit 2B Q4_K_M. The downloader validates the pinned byte size and SHA-256 before installation. The existing GGUF registration path inspects and registers the managed file in the profile's embedded catalog. The presets use their transcript input formats and disable thinking in the embedded template. General models receive a complete-segment block and a read-only preceding excerpt. Formatting uses the inference service without tools or conversation history. The service validates normalized words and keeps the original block on suspicious output, truncation or policy rejection. Per-block checkpoints follow the session’s storage policy.

Playback seeks through bounded PCM reads. Explicit WAV, RF64, plain-text and Markdown exports write user-chosen copies from any session at new destinations. Archive commits text before removing owned PCM and working files. The raw and edited documents are retained unless the user chooses final text only. Deleting the session and archiving audio leave original imported files and explicit exports in place.

The Workflows workspace shares the chat composer and agent loop. It lists saved and private workflows separately. Each run starts with the expanded assistant prompt, literal reusable instructions and the current input. Tool calls use the chat permission and approval path. Tool exchanges and provider continuation belong to the active run. Earlier inputs, outputs and tool exchanges stay out of subsequent requests.

Saved workflows retain their settings and run history in the profile database. Private workflows keep both in memory. Clearing run history preserves the reusable instructions, assistant, model and tool settings. The chat transcript bounds also apply to workflow history. A workflow can continue after clearing its history.

Send to workflow copies the current edited Transcript text into an existing workflow’s draft after checking the destination and the combined draft against the ordinary composer limits. It appends to existing draft text. Copying private text into a saved workflow requires confirmation that subsequently running the workflow retains the input under the saved policy. Drafts remain in memory. The user reviews the copy and starts the run through the workflow composer.

Model weights live under the active profile’s data directory. Explicit downloads from the Whisper.cpp model repository expose progress, keep partial files for retry, and check the pinned size and SHA-256 before installation. The local worker verifies the model before loading. Recordings and recognition hints stay on the device. A dictated draft follows the chat’s existing storage and inference behavior when the user sends it.

Media adaptation is separate from model orchestration and transport. Adapters describe accepted formats, sizes, resolution, duration and other constraints. Use FFmpeg as needed for audio extraction/resampling, video transcoding, reduced resolution or frame rate, timestamped frame extraction and segmentation.

```mermaid
graph TD
    V[Original video] --> A[Media adaptation]
    A --> N[Native or reduced-resolution video]
    A --> F[Timestamped frames]
    A --> S[Extracted audio]
    S --> T[Local transcription]
    N --> M[Selected multimodal model]
    F --> M
    T --> M
```

A model with image-only vision may receive selected frames plus transcript; a native video-capable model may receive a low-resolution video. Preserve provenance and timestamps. Do not silently replace native video input with a lossy substitute without surfacing the adaptation. Ensure all derived data follows the original privacy policy. Future speech synthesis, native audio output, image generation, video generation and real-time duplex sessions use the same content and event foundations.

## 6. Agent runtime and tools

The conversation service owns transcripts and registers one execution for the selected model using the conversation’s storage policy. New saved and private chats start with the last eligible model used to submit a message. The last model used in a saved chat is a profile preference. Model use in private chats updates the default for the current session. Submitting a text message returns the execution ID while a backend-owned coroutine streams the reply. The chat picker lists enabled text models on configured private servers. The conversation service grants no external destinations for desktop chat. It exposes safe native tools through the gateway only when the effective model on a configured private server supports tool calling. Different chats can stream independently, with one active reply per chat.

Settings / Inference saves a profile-wide HTTP inactivity timeout and an optional overall answer timeout. The defaults are five minutes of HTTP inactivity and no overall answer deadline. Chat properties can override either limit, set a root prompt and tune sampling and output. A chat context budget estimates text tokens, including the expanded root and tool schemas, and reserves space for the reply. It estimates the full next request locally and surfaces overflow before sending it to the provider. A configured context assistant can summarize an older group of text-only turns while preserving the original turns and complete tool exchanges. Chat settings apply to subsequent turns. Saved chats retain their settings between sessions.

The common inference gateway logs model dispatch and completion at Info, and failures at Warning or Error. The in-app log shows chat completion details at Debug, including available token counts and provider-reported cost. At Trace with **Log private data in app** enabled, it records eligible outbound JSON and model text and reasoning as the adapter receives them. A separate **Log private data to file** opt-in sends those diagnostics to the configured file at its corresponding Debug and Trace levels. It is off by default. The file can retain private inference data after the app closes or the setting is disabled. These diagnostics exclude credentials and request headers.

Transcript snapshots preserve the answer, readable reasoning and the per-reply outcome. The desktop batches updates for the visible chat and renders reasoning in a separate expandable section. Stopping a reply requests registry cancellation and leaves partial output visible. Later turns include completed prompts, replies, and complete correlated tool exchanges. Readable reasoning and compatible opaque provider state can support the active turn. Interrupted and failed turns are excluded from later inference. Closing the application cancels and joins chat executions before tearing down inference dependencies.

Saved chats use the profile SQLite database through the storage worker. The service restores the index at startup and loads transcripts on demand. It saves the prompt before inference, then commits the terminal outcome, readable reply, and complete tool rounds together. Each complete persistable tool round is checkpointed before the next inference. The saved exchange metadata includes the canonical tool identity and original call ID. Partial readable output from a stopped reply is retained. After an abrupt exit, a pending turn is shown as interrupted and is never rerun automatically. Private chats use MemoryOnly storage. Both MemoryOnly and Temporary chats expire with the backend session and keep their settings and history in RAM. The storage mode is fixed when the chat is created. Deleting a saved chat removes its transcript and leaves inference accounting independent.

The agent runtime is independent of the UI, persistence and individual model adapters. A conversation is message history; an execution is a finite operation with its own lifetime, permissions and resource budget. Not every execution needs a visible conversation.

```mermaid
graph TD
    START[Execution request] --> CTX[Build context]
    CTX --> AUTH[Authorize inference payload]
    AUTH --> INF[Run inference]
    INF --> CHECK{Tool calls?}
    CHECK -->|No| DONE[Finalize output]
    CHECK -->|Yes| VALID[Validate and authorize calls]
    VALID --> APPROVE[Approval when required]
    APPROVE --> TOOL[Execute authorized tool]
    TOOL --> CTX
```

The agent loop is a coroutine. Desktop chat allows up to four inference attempts and eight sequential tool calls per turn and applies the execution registry’s token, time, and byte budgets. Stream output into the authoritative conversation state and publish events. Tool results are untrusted data. A tool request from a model is not authorization. Native and MCP tools and explicit approval are part of phase 1; provider-native tools require their own policy checks before the provider receives permission to use them.

### Tool gateway and namespaces

The [tools specification](../specs/tools.ai) defines the common registry, provider and gateway interfaces. Native, network and MCP providers share the same gateway; no MCP serialization is needed for native tools. A canonical identity consists of a namespace and a local name, such as `native.math/calculate`, `native.time/get_current_time`, or `mcp.<server-id>/<remote-name>`. Provider-specific aliases are collision-free and mapped back to the exact canonical identity from the advertised catalog. Display names are not identities.

```mermaid
graph TD
    AG[Agent runtime] --> GW[Tool gateway]
    GW --> POL[Execution policy and approval]
    GW --> REG[Tool registry]
    REG --> NAT[Safe native tools]
    REG --> WEB[Controlled network tools]
    REG --> MCP[MCP providers]
    NAT --> LUA[Isolated Luau worker]
    MCP --> PIPE[Stdio pipes]
    MCP --> HTTP[Stateless Streamable HTTP]
```

Start with calculator, clock, calendar arithmetic, time-zone conversion and restricted Luau computation. Luau is a pinned submodule under externals/; link its compiler and VM into an isolated worker, use a fresh bounded VM per call, accept only source and JSON data, and expose no IO or system capabilities. Enforce OS isolation, external deadlines and resource ceilings; do not enable it by default until the restrictions are verified. Python is a later unsafe tool requiring a separate OS sandbox and authorization. See the [Luau worker limits and platform constraints](LuauWorker.md).

Network search and fetch are separately authorized; usable keyless search sources are enabled by default while fetch retains explicit enablement, with controlled destinations, no implicit credentials, strict resource limits and untrusted results. MCP uses explicit configured server instances, stable namespaces and bounded catalogs. Server annotations are hints, not authority. All calls are checked at execution time. One-shot approval binds the execution, invocation, canonical tool, revision, destination and validated payload. The approval timeout in **Settings → Notifications** defaults to five minutes for new outbound approvals and web content reviews. A shorter execution deadline takes precedence. The timeout for tool I/O is independent. A user can remember an exact request or canonical tool for a saved chat or the profile. Saved grants use salted fingerprints, and Settings / Data resets them. Private chat grants stay in memory and apply only to the same chat. Public fetch can request approval after explicit enablement in Settings / Built-in. Public fetch accepts bounded uncompressed UTF-8 text, Markdown, HTML and JSON. Its direct route pins a validated public address and verifies TLS for HTTPS. Plain HTTP requires a configured exact hostname and one-shot approval. Native computation is not permission to invoke other tools.

Implement [network proxy support](../specs/network-proxy.ai) first: system proxy by default, independent search/fetch settings, per-source overrides, HTTP and SOCKS5, with fail-closed routing and DNS safeguards. The [web search setup guide](WebSearch.md) covers provider configuration and retention. The [web search specification](../specs/web-search.ai) defines DuckDuckGo (compile-time selectable initial default), external SearXNG, Wikipedia, Brave, Exa and Cloudflare. Google is deferred. Source discovery is local and optional for models. All incoming web content passes deterministic validation; suspicious content is quarantined pending a one-shot user decision to abort the execution, fail the tool, redact and revalidate, or allow the exact content as untrusted data. A small document-result contract initially passes bounded validated data inline; document storage and restricted Luau extraction are deferred, as is agentic validation.

External results carry provenance and a retention limit independently of chat storage and security classification. PersistentAllowed content follows the chat storage policy. SessionOnly content expires with the backend session. ExecutionOnly content expires when the originating execution finishes, fails or is cancelled. Brave Search uses ExecutionOnly under its [standard API terms](https://api-dashboard.search.brave.com/terms-of-service) and is available for every chat type.

The active model can use the complete authorized exchange within its resource limits. Checkpoints and saved transcripts record provider, status and reason markers for omitted content. Transformations, in-flight inference, reasoning and tool rounds inherit source restrictions. The final model answer text from a completed turn follows the chat storage policy. A saved chat restores and exports the answer alongside the tool-result retention notice. Later inference includes the completed answer as ordinary assistant text and omits affected exchanges as whole rounds, including continuation. Restoration never repeats the search. Private-data logging cannot override a provider restriction. The default-off **Log tool calls, output, and approvals** checkbox in **Settings → Logging** adds correlated Trace entries for eligible arguments and validated output, authorization decisions, and the rules that triggered inbound security review. Configure Trace on the in-app or file sink. Private and temporary chats additionally require the private file opt-in to write these diagnostics to disk. Restricted payloads, review excerpts, and grant bindings stay out of the diagnostics. Cache, document, asset and workflow persistence follow the same limits. These rules govern application-managed data and do not guarantee erasure from process memory, swap or crash dumps.

The **Tools** page lists saved MCP servers by name and shows each server's transport, configuration, and discovered tool switches. A saved catalog is display-only until refreshed in the current app session. Gateway dispatch revalidates the live tool definition and requires approval. Stdio uses a fresh Bubblewrap-isolated Linux process and checks the live catalog in the same process that executes the approved call. The network client uses the [MCP 2026-07-28 stateless Streamable HTTP binding](https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/streamable-http), including request-scoped SSE responses. Network credentials are scoped to one saved HTTPS endpoint.

### Assistants and personalities

Every chat references an assistant, including private and temporary chats. The backend ensures a default assistant exists after profile migration and before frontend readiness. Assistants are reusable definitions, independent of chat history and execution state. A definition contains role instructions, optional model and inference preferences, and a reference to a reusable personality. Packaged personalities are read-only resources; custom personalities are profile-owned. Neutral adds no instructions. The default is an ordinary editable assistant, not a distinct runtime.

Schema version 11 adds assistant and custom personality records and backfills saved chats to the default assistant in the migration transaction. Schema version 12 remembers the last model used by each saved chat. An available explicit chat choice takes priority, and a missing selected model falls back to the assistant preference. The assistant service owns configuration, reference integrity and events. Chats use live references for future turns; each execution snapshots the resolved definition and personality. A bounded helper invocation can use the same service and runtime without creating a chat. Existing authorization, cancellation, storage and accounting rules remain authoritative. Assistant instructions and personalities cannot grant permissions.

Settings contains an Assistants section with Assistants and Personalities tabs, using the existing MCP Servers list-detail layout. The chat header and properties expose assistant selection independently of model selection. See [assistants.ai](../specs/assistants.ai) for mandatory lifecycle, persistence, prompt composition, UI and acceptance requirements.

### User-owned root prompt

The [prompt specification](../specs/prompts.ai) defines inheritance and single-pass expansion. The profile and chat settings support inherit, extend and replace, including an explicitly empty root. The profile inherits from the factory template, the assistant inherits from the profile, and the chat inherits from the assistant including its personality. Chat Replace suppresses the entire inherited root. Existing stored chat templates migrate to Replace, including empty templates because they previously suppressed the root message. The factory default is:

```text
You are a helpful AI assistant.

{tool-discovery}

{current-timeinfo}
```

Macros supply only authorized runtime information and describe tools actually available. The root template and expansion are snapshotted for the turn, stable across tool/inference iterations to preserve prefix caching. Users may remove every macro; tool availability and authorization remain independent. The chat settings preview shows the composed template, expanded text, warnings and the available context without running inference. Chat clock values use UTC until users can choose an authorized time zone. Provider/model chat templates and mandatory provider instructions are distinct from the user-controlled application root. Later runtime-message injection and project/workflow inheritance are deferred.

### Context management

The backend-local [IContextManager](../include/gloriosus/icontextmanager.h)
separates the conversation we store from the request we send. Preview and
dispatch share the same selection, including the expanded root and any active
tool exchanges. The session publishes each successful final answer before
notifying the selected policy through `afterAnswer()`.
See [Context management](../specs/context-management.ai).

| Mode | Behaviour |
|---|---|
| Full history | Keep eligible history and report overflow before dispatch. |
| No history | Use the optional root and explicit input alone. |
| FIFO | Evict older completed turns locally and retain the first user message once. |
| Compact | Merge newly displaced turns into a summary using the selected main model. |
| Smart | Use the configured helper assistant to propose a replacement for the older prefix. |

FIFO, Compact and Smart check the working context after each completed answer.
They start reduction at 80% of the effective input allowance and aim for 60%.
A failed or partial reduction above the threshold waits for 5% growth, a
settings change or a new crossing from below. At hard overflow a new completed
revision can trigger another attempt.

The assistant editor sets a default context policy. The brain menu lets a new
chat inherit that default or choose an override. The first accepted prompt
locks the effective policy for the chat, and hovering over the brain shows
which policy is active. The existing helper selector chooses the model for
Smart. The composer offers a retry against completed history when a reducing
policy fails or the draft exceeds the allowance.

Smart rebuilds a read-only event view from the selected branch, including
earlier turns already replaced in working context. A tool-capable helper can
list, read and search that view through its own authorized gateway scope.
Other helpers receive the permitted events as JSON. Oversized snapshots are
batched at event boundaries while each tool call stays with its result.
Both paths return replacement text and supporting event IDs. The backend
checks coverage, provenance and the size of the assembled request before it
commits the replacement in memory.

The next normal answer and the meter use the cached prefix with the original
latest four turns. The source transcript stays intact. The helper is
attributed to the original interaction and sends no extra main-model request.

Context construction, knowledge retrieval, classification helpers and future workflows can use the same inference interface. Keep the model layer free of conversation and tool-execution logic.


### Composer controls, answer actions and Notes

Chat controls change only the selected chat. The composer applies the effective endpoint's available parameters and local tool catalog. Turning off a tool group stops an affected active turn and excludes those tools from subsequent prompts. Translation and context management use explicitly selected assistants with available models on the same configured private provider. Derived summaries are held in memory and invalidated when the source history changes.

Answer alternatives have separate interaction IDs. Regeneration keeps the original model and settings and disables tools for the new answer. An alternative for a turn with later messages is generated on a branch through that turn. Schema version 13 stores answer selection, alternate replies, settings snapshots and persistent Notes. Deleting an answer removes its associated history in one transaction. Notes are independent Markdown documents. Notes copied from private chats last only as long as their source session. Read aloud uses a locally available eSpeak client when installed.

## 7. Security and privacy

Security takes precedence over convenience, followed by privacy. Treat model output, tools, external content and media as potentially hostile. Validate inputs and enforce deterministic authorization at actual execution boundaries, including outbound inference requests, tool execution, storage and asset access. Model trust configuration must not bypass structural validation or authorization.

```mermaid
graph TD
    A[Untrusted model decisions] --> I[Inference gateway]
    A --> T[Tool gateway]
    A --> S[Storage gateway]
    A --> M[Media gateway]
    P[Execution policy] --> I
    P --> T
    P --> S
    P --> M
```

The in-memory execution registry is backend-local. Trusted backend components register each execution with an immutable policy containing permitted model IDs, storage policy, authorized external destinations, budgets, purpose and optional conversation ID. Cancellation and resource use are mutable registry state. The execution context identifies an existing execution and can narrow its deadline or cancel its work. Unknown, expired, cancelled and retired executions are rejected. Child executions may only narrow authority.

An enabled provider configured as a **Private server (localhost or LAN)** authorizes ordinary inference to that configured infrastructure. In provider setup, **Automatic (by address)** uses the endpoint to select a default when saving or previewing a new provider. Loopback and private-use addresses select Private server. Public Internet addresses select Cloud server. Hostnames use a bounded, asynchronous lookup, and unresolved results or results with mixed scopes select External server. Saving records the resolved deployment. A manual selection takes precedence.

An external or cloud provider requires an exact HTTPS inference URL authorized in the execution policy, independently of whether that execution stores data. Each dispatch reloads the enabled model and provider and revalidates the current deployment and destination. An external grant is specific to its authorized URL. The transport validates the encoded payload before adding credentials, uses normal TLS verification and refuses redirects.

Milestone 3 allows one in-flight invocation per execution. It enforces attempts, request and response bytes, network inactivity, an overall deadline and an output-token allowance. Each dispatch reserves its full requested output allowance from the execution budget. Provider usage is recorded separately. The reply-byte cap bounds output from servers that omit usage or ignore the requested limit. The current Chat Completions adapter has no tokenizer. Local transcription has no cloud fallback, and network tools require their own authorization.

No telemetry. Follow existing logging rules; never log secrets. Private-data trace logging is explicitly opt-in. Use normal TLS verification for network services. In-process interfaces are not a sandbox: hostile native code can access process memory. Isolate untrusted native extensions and high-risk tools before supporting them. Security helper models may recommend or classify, but cannot grant authority.

## 8. Persistence and assets

Use SQLite for structured application data and an asset store for larger media. The backend owns conversation history, model configuration and asset metadata. Keep credentials out of ordinary exported content.

The database is `gloriosus.sqlite3` in the selected profile's data directory. Named profiles live under `profiles/` in the standard app data directory. The CLI also accepts an explicit profile directory. Each isolated profile has its own configuration, data, and cache directories.

Startup opens and migrates the database on a worker before loading the frontend. The `config` table stores the integer schema version under `schema_version`. An empty database starts at version zero. Migrations ship in the binary and run in order inside one SQLite write transaction, with each step recording its new version in the same transaction. An unsupported or malformed schema stops startup. Version 1 creates the configuration table. Version 2 adds provider, credential and model configuration. Version 3 adds the discovery snapshot. Version 4 adds the independent inference statistics table.

Support persistent, temporary and memory-only storage policies. Keep memory-only data out of persistent databases, caches, logs and temporary files. The private file logging opt-in permits eligible inference diagnostics in the configured log file. Account for subprocess behavior, swap and crash dumps when defining the actual guarantees. Do not claim stronger protection than the operating system and configured mode provide. Asset references rather than local file paths cross the public API; streaming or bounded access retrieves their contents.

### Inference accounting

Collect available provider-reported input/output/cache/reasoning token counts, costs and performance metrics for every inference attempt, including failed and cancelled attempts and helper invocations. Measure elapsed time and time to first token locally; keep these separate from provider-reported timings. Streaming statistics are cumulative snapshots, not additive updates.

The inference service writes one eligible terminal record per invocation to SQLite, independently of conversation history, indexed by provider instance ID, native model ID and timestamp. Retries that may incur usage are accounted for separately. Unknown statistics remain absent rather than zero. Ordinary catalog or conversation removal does not cascade to historical accounting; explicit deletion and privacy rules still apply. Accounting records for Temporary and MemoryOnly conversations stay in RAM until their session ends. Each interaction groups its tool-loop and attributed helper invocations. Conversation totals include discarded answers and count each invocation once. Branches show usage for inherited answers without adding those invocations to their own totals. Store only bounded validated statistical metadata, never raw provider responses, prompts or credentials.

Costs are recorded only when explicitly reported by the provider, using exact decimal amounts and currency. No local price catalogs or estimated monetary costs. Summaries aggregate separately by currency and show incomplete coverage; reported cost is not necessarily the final invoice. See [database specification](../specs/database.ai) for the schema, migration and validation requirements. No analytics service or dashboard is required yet.

No distributed filesystem, event store, vector database or deduplication subsystem is required initially.

## 9. Source organization

The desktop app and shared headers use the following layout. Add libraries incrementally, each with its own CMake file and implementation headers alongside its sources.

```text
include/gloriosus/    # Shared headers for logging, interfaces, types, and events
src/
  app/                 # Desktop application, QML, and app-local headers
    models/            # Frontend C++ models and their CMake target
  api/                 # CMake target for the shared contract
  backend/
    conversation/
    agent/
    inference/
      openai/
      anthropic/
      openai-compatible/
      whisper/
    media/
    security/
    storage/
    tools/
  common/              # Small shared utilities when justified
tests/
doc/
specs/
```

Respect current source/build conventions during migration. The existing `agents.md` governs coding, testing and build behavior.

## 10. Implementation sequence

| Milestone | Deliverable |
|---|---|
| 1 | QCoro integration, shared content types, direct service interfaces and events |
| 2 | Provider configuration, manual overrides and optional discovery |
| 3 | Backend execution registry, common inference service, Generic OpenAI adapter and inference statistics |
| 4 | In-memory session chat with streaming, separate reasoning and cancellation |
| 5 | SQLite history and temporary/private conversations |
| 6 | MCP, agent loop and approvals: common tool gateway and prompt contracts; safe native tools; proxy support before expanded controlled network tools; agent loop and UI; MCP stdio and stateless Streamable HTTP clients last |
| 7 | Assistants and personalities, mandatory chat association, bounded helper invocation; structured inference contracts follow |
| 8 | Local Whisper dictation and timestamped transcription |
| 9 | Anthropic Messages and OpenAI Responses adapters |
| 10 | Image, audio and attachment inputs; media adaptation where needed |
| 11 | Embedded llama.cpp and model residency groups |

Security, privacy, validation and tests are part of every milestone, not a final phase. The order is a working plan, not a requirement to build unused infrastructure first.

Defer gRPC transport, distributed synchronization, automatic node scheduling, general plugin infrastructure, workflow languages, persistent autonomous agents, advanced knowledge bases, image/video generation adapters and real-time duplex voice sessions until there is a concrete implementation need. The initial data representation must not preclude these capabilities.

## 11. Distributed evolution

```mermaid
graph TD
    D[Desktop] --> B[Gloriosus backend]
    L[Laptop] --> B
    M[Future mobile client] --> B
    B --> DB[Conversation and asset storage]
    B --> AG[Agent runtime and scheduler]
    AG --> N1[Inference node A]
    AG --> N2[Inference node B]
```

Frontend/backend distribution and backend/inference distribution are independent. Remote llama-server endpoints already provide the latter in phase 1. A later backend service can share conversations and workflows across clients over gRPC and mTLS, with explicit synchronization and security design. No remote transport is needed to establish the service boundary today.

The guiding principle is to make the boundaries real and their local implementations as simple and inexpensive as possible.
