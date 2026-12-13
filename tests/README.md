# Tests

Run `tests/run-all-tests.sh` from the checkout to configure, build and run the complete CTest catalog. Set the build directory with the first argument and pass optional CMake settings after it.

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
- `local_gguf_discovery` passed with synthetic fixtures. It covers bounded offline inspection of headers and tensor descriptors, ordered split models, directory registration for a single model, absent projectors, malformed or truncated input, cancellation, and local residency and load-option validation. A registration that points to a directory with multiple primary models must instead identify a specific GGUF file.
- `embedded_private_inference` tests saving an Embedded llama provider and using its discovered GGUF model through the inference gateway in a memory-only execution. It covers both streaming and ordinary JSON responses with an empty endpoint-grant list.
- `embedded_settings` opens the real Models pane offscreen, chooses Embedded llama, checks the local-only form, and saves the GGUF provider through the UI.

The current provider loads one model file or one shard set per provider instance and releases the model between invocations. Residency scheduling and GPU settings are pending. The results above cover Linux CPU builds. Reasoning, tool-call and multimodal model fixtures were not exercised.

The Linux Vulkan build passed the same inference and coexistence checks. The embedded inference test also ran with Mesa Lavapipe selected and entered GGML's Vulkan graph compute function. Physical GPU access was unavailable on the test machine.
