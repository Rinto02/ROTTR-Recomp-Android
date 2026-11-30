#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
# Build out-of-tree on ext4 ($HOME): the repo may live on /storage/emulated/0,
# a FUSE mount where symlinks cannot be created and cmake's tarball extraction
# of the pinned Zydis source fails. BUILD_DIR can override the location.
BUILD_DIR="${BUILD_DIR:-$HOME/rottr-build}"
export ROTTR_TEST_TMP="${ROTTR_TEST_TMP:-$BUILD_DIR/test-tmp}"
mkdir -p "$ROTTR_TEST_TMP"
fail=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1 (build dir: $BUILD_DIR, see android/out/test_native.log)"; fail=$((fail+1)); fi; }
step "cmake configure (termux)" "cmake -S . -B '$BUILD_DIR' -G Ninja -DCMAKE_BUILD_TYPE=Release > android/out/configure.log 2>&1"
step "cmake build"              "cmake --build '$BUILD_DIR' -j\$(nproc) > android/out/build.log 2>&1"
if [ -f "$BUILD_DIR/CTestTestfile.cmake" ]; then step "ctest" "ctest --test-dir '$BUILD_DIR' --output-on-failure > android/out/ctest.log 2>&1"
else echo "SKIP  ctest (no tests registered yet; add some)"; fi
echo "== native: $fail failed"
[ "$fail" -eq 0 ]
