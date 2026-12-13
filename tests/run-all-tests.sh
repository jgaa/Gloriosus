#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
build_dir="${1:-build/tests}"
if (($#)); then
    shift
fi
# CMake validates that all required dependency submodules and Qt modules are available.
# CTest runs the complete test catalog, including offscreen desktop scenarios.
# Assistant screenshots are written under the selected build directory.
# Arguments after the build directory configure optional tests and local fixtures.

cmake -S . -B "$build_dir" -DBUILD_TESTING=ON "$@"
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error
