#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
build_dir="${1:-build/tests}"
if (($#)); then
    shift
fi
# CMake validates that all required dependency submodules and Qt modules are available.
# CTest runs the complete catalog, including offscreen desktop and simulated Transcript recovery.
# Assistant screenshots are written under the selected build directory.
# Arguments after the build directory configure optional tests and local fixtures.
# Embedded llama builds by default with offline GGUF and link checks. Its inference tests use
# a supplied GLORIOSUS_LLAMA_TEST_GGUF fixture and skip when that path is unset.
# The split-loading test uses the upstream splitter built as a dependency of inference_test.

cmake -S . -B "$build_dir" -DBUILD_TESTING=ON "$@"
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error
