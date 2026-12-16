# Tests

Run `bash tests/run-all-tests.sh` from the checkout to configure, build and run the complete CTest catalog. Set the build directory with the first argument and pass optional CMake settings after it.

The `status_messages` test covers overlapping status handles, the three-second minimum display time and status color contrast on built-in theme backgrounds.

The `model_repository` test uses offline fixtures for Hugging Face search and package metadata, and a second in-memory repository to verify dispatch. It also tests the independent video fit adapter with a frame-count workload and runs with the embedded llama provider disabled.

The `model_download` test uses a loopback artifact server for restart, range handling, verification, cancellation, coalescing and atomic publication. It also covers promotion recovery and adoption of existing specialist files. The conversation test exercises explicit Voice settings actions using an in-memory download service.

The `model_hub_desktop` test opens the Hub offscreen with fake repositories, fit adapters and download jobs. It covers stale requests, provider sorts and filters, unknown and unsuitable variants, GPU and hybrid recommendations, scale and palette changes, explicit installation, restarted jobs and cancellation. It exercises Discover and Installed with no registered fit runtime. The real resident-model comparison remains in `embedded_private_inference`.

## In-process llama.cpp feasibility probe

The probe covers the upstream boundary in [the local llama.cpp spec](../specs/local-llama.ai). It builds by default with the Embedded llama provider. CMake fetches the pinned llama.cpp source archive at configure time. An offline build can use a local copy of that exact source with `-DFETCHCONTENT_SOURCE_DIR_GLORIOSUS_LLAMA_UPSTREAM=/absolute/path/to/llama.cpp`.

Supply the upstream [`stories260K-f32.gguf` test fixture](https://huggingface.co/ggml-org-dev/test-model-stories260K/blob/0724641ef52d46f564590e6121ceaa22dc97e5d0/stories260K-f32.gguf) by local path. Its SHA-256 is `270cba1bd5109f42d03350f60406024560464db173c0e387d91f0426d3bd256d`. The probe also uses `externals/whisper.cpp/models/for-tests-ggml-tiny.en.bin` and generates two seconds of silence. Test execution uses local files. CTest skips the inference, private-chat and logging tests if the GGUF path is unset. The link and synthetic GGUF tests run without that fixture.

```sh
cmake -S . -B build/local-llama-tests -DBUILD_TESTING=ON \
  -DGLORIOSUS_LLAMA_TEST_GGUF=/absolute/path/to/stories260K-f32.gguf
cmake --build build/local-llama-tests \
  --target gloriosus_local_llama_boundary_test local_gguf_discovery_test inference_test conversation_test audio_test --parallel
ctest --test-dir build/local-llama-tests -R '^(local_llama_|local_gguf_discovery$|embedded_.*|audio$)' --output-on-failure
```

To run the entire catalog in the same configuration, pass the build directory and the `GLORIOSUS_LLAMA_TEST_GGUF` setting to `tests/run-all-tests.sh`.

### Recorded results

Tested on Linux x86-64 with GCC 15.2, CMake 4.2 and a Release CPU build. llama.cpp is pinned to [`5acd922cd4bfe0322bdfb310bdab9cb07e5db035`](https://github.com/ggml-org/llama.cpp/tree/5acd922cd4bfe0322bdfb310bdab9cb07e5db035). Both static libraries use GGML `4b326040f9303c302abf1ab9703261be2286b167` and Whisper is `c331e9ca30b539cb5104150cabd654b6d6cd011c`. The probe linked `server-context` directly with CPU-only fixture settings and upstream subprocess support, OpenSSL and UI downloads disabled. Compile commands for both engines pointed to `externals/ggml/include` and the link map contained only the root `externals/ggml` archives. The symbol test found one definition each for `ggml_log_set` and `ggml_backend_reg_count`, and the router and listener entry points were absent. `strace` recorded zero network system calls for both initialization-order runs.

- `local_llama_llama-first` and `local_llama_whisper-first` passed. Each exercises both teardown orders with a surviving engine that runs again. The tests cover JSON, SSE including the nonempty final chunk, cancellation and slot reuse, errors, shutdown and reload. The two concurrent llama contexts reproduced their separate baseline outputs while the Whisper encoder was active.
- `local_llama_log-isolation` passed. With the optional module enabled, the build copies the pinned Whisper source into the build tree and removes its two writes to the shared GGML logger. The common runtime installs a quiet callback once. Whisper keeps its own logger and its normal inference code. The regression checks that configuring and initializing Whisper during a llama stream preserves the GGML callback and its data pointer.
- `local_gguf_discovery` exercises passive inspection, persistent multi-model registration, overlapping file and directory sources, companion files, malformed files, rescanning, relocation, and removal without deleting weights. The synthetic fit fixture covers CPU and full GPU placements, expert tensor migration, context and slots, unified memory, incomplete metadata, and a disabled runtime.
- `embedded_private_inference` exercises the inference gateway with memory-only requests, repeated streaming and JSON responses, independent residency groups, eviction, concurrent acquisition, cancellation, and manual unload.
- `embedded_split_inference` uses the pinned upstream splitter to put each shard in a different directory before registering it. It runs the same inference regression and checks Linux process mappings for every registered shard.
- `embedded_settings` exercises the native application’s Models page offscreen. It verifies the built-in provider starts empty, is absent from Add Provider, and can be configured without files. It runs without a weights fixture.

The source of the test fixture is independent of the model library. The test runner performs no model downloads. The full suite uses the original pinned shared GGML and Whisper boundary tests. Reasoning-specific, tool-call and multimodal weights are outside the stories fixture.

The Linux Vulkan build passed the same inference and coexistence checks. The embedded inference test also ran with Mesa Lavapipe selected and entered GGML's Vulkan graph compute function. Physical GPU access was unavailable on the test machine.


### Local library verification

The Linux CPU build ran the full CTest catalog and the QML lint target. Native Linux file selection was exercised through the GTK XDG portal in a virtual desktop. The KDE Flatpak 6.10 SDK built the inference probe, which ran in an installed test sandbox without host filesystem access. The same read-only grants worked on two launches. Three individually exported shards were memory-mapped and used for inference, and importing an overlapping directory grant reused the existing model ID.


## Transcript verification

Build `transcript_test` in Qt Creator with `BUILD_TESTING=ON`. Its deterministic cases cover quiet short utterances, long silence, pause and append, segment joins, restart and torn-sample recovery, explicit private WAV export, archival, deletion, a writer failure and cancelled export. The 24-hour case uses sparse PCM segments to exercise recovery and 64-bit seeks without allocating 24 hours of working PCM. The forced-cut case checks midpoint ownership with synthetic endpoints. It does not measure Whisper word recognition.

The import cases check stereo downmix and resampling, retained pauses, source boundaries, cancellation across PCM segments, restart recovery for incomplete imports, private storage, and source-file preservation. Build `storage_test` to check the import journal migration.

For hardware and model verification, use a disposable profile.

- Record from a real microphone for an extended session with quiet phrases, long silence and a device disconnect. Check the indicator from another route, return to Transcript, then manually restart capture. Check Pause, Resume, Stop, seek, playback and append. Repeat with Skip silence disabled. Try microphone capture from Chat and Translate while Transcript is listening, then verify both dictation paths independently.
- Record an identifiable phrase across a forced cut and a longer pause. Transcribe with the installed Voice model and compare words directly around both cuts for omissions and duplicates. Cancel partway through and retry. Append more audio, change the language or model, and verify continuation, full rerun and preservation of edits.
- Record to a small disposable filesystem until it fills. Verify the error and the ability to play or export committed audio. For a sustained throughput check, use a 24-hour PCM source and monitor the process working set and recording index.
- Check that a Memory Only session creates no profile audio or text files and that temporary PCM disappears after normal exit and recovery from abnormal exit. Export the private audio explicitly. Archive a saved copy with incomplete transcription and check the warning and space estimate, then verify that exports survive archive and delete.
- In Settings → Voice, select None, an installed private text model, and each cleanup preset. Check that Format requires an available selection. Verify download progress and cancellation, checksum failure, embedded registration, and the saved selection after restart. Disable the selected provider and confirm that Format becomes unavailable.
- Format with a configured private model using speech containing instructions, similar technical terms, repeated words, decimal numbers and negations. Simulate a truncated or failed reply and verify the affected block uses original text. Interrupt formatting and retry to verify completed blocks resume without changing the original.
- Import a phone recording, including AAC/M4A where the installed Qt Multimedia decoder supports it, a stereo recording with known pauses, and a long recording with an unusual extension. Monitor memory and progress. Cancel a new import and an append, then try corrupt and unsupported files. Check that the selected transcript, original PCM and edits survive failed appends. Move the original after a successful import and verify playback, offline transcription, archive and delete. Repeat using Private and Private Temporary Disk, checking the chosen storage behavior.
- Enable Live preview, speak continuously across several forced cuts including the same phrase on both sides, then pause and resume. Repeat with silence gating on and off. Use a slow local model to force preview backlog and trigger a model-load failure with damaged weights in a disposable profile. Check that the saved audio remains complete, gaps are labeled, preview text stays readable while paused, and offline transcription collapses the preview.
- Edit the final transcript and send it to an existing workflow with a draft. Check that the edited snapshot is appended and the earlier draft and workflow instructions are preserved. Cancel the picker and the private-to-saved confirmation, then confirm the transfer and verify that nothing runs or enters history until you run the workflow. Try a chapter above the character limit, a model with a smaller context, and a workflow without a compatible provider.
