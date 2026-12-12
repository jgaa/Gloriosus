#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
build_dir="${1:-build/tests}"
# CMake validates that all required dependency submodules and Qt modules are available.
# CTest includes the standalone context selection test and runs the offscreen desktop scenarios and writes assistant screenshots under the selected build directory.

cmake -S . -B "$build_dir" -DBUILD_TESTING=ON
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error
