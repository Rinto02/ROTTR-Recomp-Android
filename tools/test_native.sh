#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/host-tests}"
export ROTTR_TEST_TMP="${ROTTR_TEST_TMP:-$BUILD_DIR/test-tmp}"
mkdir -p "$ROTTR_TEST_TMP"
cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$BUILD_DIR" --parallel "${JOBS:-2}"
ctest --test-dir "$BUILD_DIR" --output-on-failure
