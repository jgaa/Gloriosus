#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
build_dir="${1:-build/tests}"
# CMake validates that all required dependency submodules and Qt modules are available.
<<<<<<< HEAD
# CTest runs the capability and attachment checks, plus offscreen desktop scenarios.
# Assistant screenshots are written under the selected build directory.
=======
# CTest includes the standalone context selection test and runs the offscreen desktop scenarios and writes assistant screenshots under the selected build directory.
>>>>>>> 4cff6b3e06f78e05298b55522d59a1c7092c1db9

cmake -S . -B "$build_dir" -DBUILD_TESTING=ON
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error
