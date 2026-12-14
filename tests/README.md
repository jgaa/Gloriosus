# Tests

Run `bash tests/run-all-tests.sh` from the checkout to configure, build and run the complete CTest catalog. Set the build directory with the first argument and pass optional CMake settings after it.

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
- `local_gguf_discovery` exercises passive inspection, persistent multi-model registration, overlapping file and directory sources, companion files, malformed files, rescanning, relocation, and removal without deleting weights.
- `embedded_private_inference` exercises the inference gateway with memory-only requests, repeated streaming and JSON responses, independent residency groups, eviction, concurrent acquisition, cancellation, and manual unload.
- `embedded_split_inference` uses the pinned upstream splitter to put each shard in a different directory before registering it. It runs the same inference regression and checks Linux process mappings for every registered shard.
- `embedded_settings` exercises the native application’s Models page offscreen. It verifies the built-in provider starts empty, is absent from Add Provider, and can be configured without files. It runs without a weights fixture.

The source of the test fixture is independent of the model library. The test runner performs no model downloads. The full suite uses the original pinned shared GGML and Whisper boundary tests. Reasoning-specific, tool-call and multimodal weights are outside the stories fixture.

The Linux Vulkan build passed the same inference and coexistence checks. The embedded inference test also ran with Mesa Lavapipe selected and entered GGML's Vulkan graph compute function. Physical GPU access was unavailable on the test machine.


### Local library verification

The Linux CPU build ran the full CTest catalog and the QML lint target. Native Linux file selection was exercised through the GTK XDG portal in a virtual desktop. The KDE Flatpak 6.10 SDK built the inference probe, which ran in an installed test sandbox without host filesystem access. The same read-only grants worked on two launches. Three individually exported shards were memory-mapped and used for inference, and importing an overlapping directory grant reused the existing model ID.
