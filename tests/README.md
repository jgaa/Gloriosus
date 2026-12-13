# Tests

Run `tests/run-all-tests.sh` from the checkout to configure, build and run the complete CTest catalog. Set the build directory with the first argument and pass optional CMake settings after it.

## In-process llama.cpp feasibility probe

The probe covers the upstream boundary in [the local llama.cpp spec](../specs/local-llama.ai). It is disabled by default and has no desktop or provider integration. Enabling it fetches the pinned llama.cpp source archive at configure time. An offline build can use a local copy of that exact source with `-DFETCHCONTENT_SOURCE_DIR_GLORIOSUS_LLAMA_UPSTREAM=/absolute/path/to/llama.cpp`.

Supply the upstream [`stories260K-f32.gguf` test fixture](https://huggingface.co/ggml-org-dev/test-model-stories260K/blob/0724641ef52d46f564590e6121ceaa22dc97e5d0/stories260K-f32.gguf) by local path. Its SHA-256 is `270cba1bd5109f42d03350f60406024560464db173c0e387d91f0426d3bd256d`. The probe also uses `externals/whisper.cpp/models/for-tests-ggml-tiny.en.bin` and generates two seconds of silence. Test execution uses local files. CTest skips the probe if the GGUF path is unset.

```sh
cmake -S . -B build/local-llama-tests -DBUILD_TESTING=ON \
  -DGLORIOSUS_LOCAL_LLAMA=ON \
  -DGLORIOSUS_LLAMA_TEST_GGUF=/absolute/path/to/stories260K-f32.gguf
cmake --build build/local-llama-tests --target gloriosus_local_llama_boundary_test --parallel
ctest --test-dir build/local-llama-tests -R '^local_llama_' --output-on-failure
```

To run the entire catalog in the same configuration, pass the build directory and the two `GLORIOSUS` settings to `tests/run-all-tests.sh`. The `local_llama_log-isolation` test currently fails for the pinned dependencies and serves as the coexistence gate.

### Recorded results

Tested on Linux x86-64 with GCC 15.2, CMake 4.2 and a Release CPU build. llama.cpp was pinned to [`5acd922cd4bfe0322bdfb310bdab9cb07e5db035`](https://github.com/ggml-org/llama.cpp/tree/5acd922cd4bfe0322bdfb310bdab9cb07e5db035). Both static libraries use the checkout's GGML `4b326040f9303c302abf1ab9703261be2286b167`. Whisper was `c331e9ca30b539cb5104150cabd654b6d6cd011c`. The probe linked `server-context` directly with CPU-only fixture settings and upstream subprocess support, OpenSSL and UI downloads disabled. Linux `nm` found one definition each for `ggml_log_set` and `ggml_backend_reg_count`, and the router entry point was absent. `strace` recorded zero network system calls for the in-memory fixture runs.

- `local_llama_llama-first` and `local_llama_whisper-first` passed. They exercised JSON, SSE including the nonempty final chunk, cancellation and slot reuse, errors, shutdown and reload. Concurrent contexts reproduced their separate baseline outputs while Whisper inference ran. One llama context survived unloading the other mid-stream.
- `local_llama_log-isolation` reproduced a shared GGML blocker. Whisper's `whisper_backend_init_gpu()` calls `ggml_log_set()` on every Whisper context initialization, including with GPU use disabled. The probe observes the Whisper callback through `llama_log_get()` after starting a llama context. In the pinned GGML, the setter writes ordinary process-global callback and user-data fields that the logger reads without synchronization. Using the same no-op callback in both libraries would still allow concurrent reads and writes.

The provider, settings, discovery and residency work are gated on resolving this coexistence issue. Windows, macOS, GPU backends, and reasoning, tool-call and multimodal model fixtures were not exercised.
