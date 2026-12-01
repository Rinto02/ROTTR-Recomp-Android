#!/usr/bin/env bash
# Checking system for Termux proot-distro Ubuntu. Never builds the APK.
#   bash tools/ubuntu_check.sh [env|files|game|dxvk|test|ci|all]
# Game folder: ROTTR_GAME_DIR (default /mnt/rottr). Read only; nothing is copied.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1
GAME_DIR=${ROTTR_GAME_DIR:-/mnt/rottr}
DXVK_COMMIT=1011dd97474a1c8c2608f3466429e4df45b36b7c
REPO=Rinto02/ROTTR-Recomp-Android
LOG_DIR="$ROOT/build/check-logs"
mkdir -p "$LOG_DIR"
PASS=0; FAIL=0; WARN=0
ok()   { echo "PASS  $*"; PASS=$((PASS+1)); }
bad()  { echo "FAIL  $*"; FAIL=$((FAIL+1)); }
warn() { echo "WARN  $*"; WARN=$((WARN+1)); }

check_env() {
    echo "== environment"
    grep -qi '^ID=ubuntu' /etc/os-release && ok "Ubuntu" || warn "not Ubuntu"
    echo "      arch: $(uname -m)"
    for t in git cmake ninja g++ python3 meson glslangValidator \
             x86_64-w64-mingw32-gcc x86_64-w64-mingw32-objdump gh unzip; do
        command -v "$t" >/dev/null && ok "tool $t" || bad "tool $t missing"
    done
    local free_kb; free_kb=$(df -Pk "$ROOT" | awk 'NR==2{print $4}')
    [ "${free_kb:-0}" -ge 3000000 ] && ok "at least 3 GB free" \
        || warn "less than 3 GB free"
}

check_files() {
    echo "== repository files"
    local f
    for f in ROTTR_MASTER_PLAN.md AGENTS.md IMPLEMENTATION_STEPS.md CMakeLists.txt cmake/DxvkNative.cmake \
             cmake/patch_dxvk.cmake cmake/android-arm64.meson.cross.in \
             android/build.gradle android/gradlew \
             android/src/main/cpp/CMakeLists.txt \
             android/src/main/java/com/rottr/recomp/MainActivity.java \
             runtime/dxvk_android/wsi/android/wsi_platform_android.cpp \
             tools/gen_com_thunks.py .github/workflows/build-android.yml; do
        [ -s "$f" ] && ok "$f" || bad "$f missing or empty"
    done
    local extra
    extra=$(git ls-files '*.md' | grep -vxE '(ROTTR_MASTER_PLAN|AGENTS|IMPLEMENTATION_STEPS)\.md' || true)
    [ -z "$extra" ] && ok "no extra tracked .md files" \
        || bad "extra .md files: $(echo "$extra" | tr '\n' ' ')"
    # Every runtime source must be named in CMakeLists.txt, or it is not linked.
    local src missing=""
    for src in $(git ls-files 'runtime/src/*.cpp' 'runtime/src/*.c'); do
        grep -qF "$(basename "$src")" CMakeLists.txt || missing="$missing $src"
    done
    [ -z "$missing" ] && ok "all runtime sources are listed in CMake" \
        || warn "not listed in CMakeLists.txt:$missing"
    local tracked
    tracked=$(git ls-files | grep -iE '\.(exe|dll|tiger|apk|keystore)$' || true)
    [ -z "$tracked" ] && ok "no game files, APKs or keys in git" \
        || bad "forbidden tracked files: $tracked"
    grep -q 'libdxvk_d3d11.so' .github/workflows/build-android.yml \
        && ok "CI verifies DXVK is in the APK" \
        || bad "CI does not verify DXVK in the APK"
}

check_game() {
    echo "== game folder: $GAME_DIR"
    if [ ! -d "$GAME_DIR" ]; then
        bad "folder not found (see plan section 3 for the bind mount)"
        return
    fi
    local exe
    exe=$(find "$GAME_DIR" -maxdepth 1 -iname 'ROTTR.exe' | head -n 1)
    if [ -z "$exe" ]; then
        bad "ROTTR.exe is not directly inside the folder"
        return
    fi
    ok "ROTTR.exe found"
    x86_64-w64-mingw32-objdump -f "$exe" 2>/dev/null | grep -q 'i386:x86-64' \
        && ok "ROTTR.exe is a 64-bit Windows program" \
        || bad "ROTTR.exe is not recognised as x86-64 PE"
    sha256sum "$exe" | awk '{print $1}' > "$LOG_DIR/rottr-exe.sha256"
    echo "      sha256: $(cat "$LOG_DIR/rottr-exe.sha256")"
    x86_64-w64-mingw32-objdump -p "$exe" 2>/dev/null \
        | awk '/DLL Name:/{print $3}' | sort -uf > "$LOG_DIR/imported-dlls.txt"
    echo "      imported DLLs: $LOG_DIR/imported-dlls.txt"
    local dll
    while read -r dll; do
        case "$(echo "$dll" | tr 'A-Z' 'a-z')" in
            steam_api64.dll|bink2w64.dll|eossdk*.dll)
                [ -n "$(find "$GAME_DIR" -maxdepth 1 -iname "$dll")" ] \
                    && ok "$dll present" || bad "$dll imported but not present" ;;
        esac
    done < "$LOG_DIR/imported-dlls.txt"
}

check_dxvk() {
    echo "== DXVK source and Android patch"
    local src=${DXVK_SOURCE_DIR:-$ROOT/build/dxvk-src}
    if [ ! -f "$src/meson.build" ]; then
        git clone -q --depth 1 --branch v3.2 \
            https://github.com/doitsujin/dxvk.git "$src" \
            || { bad "could not clone DXVK v3.2"; return; }
    fi
    local head; head=$(git -C "$src" rev-parse HEAD 2>/dev/null)
    [ "$head" = "$DXVK_COMMIT" ] && ok "DXVK pinned commit" \
        || { bad "DXVK is at ${head:-unknown}, need $DXVK_COMMIT"; return; }
    # Patch a throwaway copy so the original source is never modified.
    local tmp; tmp=$(mktemp -d)
    cp -r "$src/." "$tmp/"
    if cmake -DDXVK_SRC="$tmp" \
             -DDXVK_ANDROID_WSI="$ROOT/runtime/dxvk_android/wsi/android" \
             -P cmake/patch_dxvk.cmake > "$LOG_DIR/dxvk-patch.log" 2>&1; then
        ok "Android WSI patch applies"
    else
        bad "Android WSI patch failed: $LOG_DIR/dxvk-patch.log"
    fi
    rm -rf "$tmp"
    echo "      DXVK is compiled for Android only in GitHub Actions."
}

run_step() {  # name, command...
    local name=$1; shift
    if "$@" > "$LOG_DIR/$name.log" 2>&1; then ok "$name"; return 0; fi
    bad "$name (log: $LOG_DIR/$name.log)"
    tail -n 25 "$LOG_DIR/$name.log"
    return 1
}

check_test() {
    echo "== host build and tests (no APK)"
    run_step configure cmake -S . -B build/host-tests -DCMAKE_BUILD_TYPE=Debug \
        || return
    run_step build cmake --build build/host-tests --parallel "${JOBS:-2}" \
        || return
    export ROTTR_TEST_TMP="${ROTTR_TEST_TMP:-$ROOT/build/test-tmp}"; mkdir -p "$ROTTR_TEST_TMP"
    run_step ctest ctest --test-dir build/host-tests --output-on-failure \
        --timeout 300
    grep -E 'tests passed|Skipped\)|\*\*\*' "$LOG_DIR/ctest.log" || true
    run_step windows-test-exe x86_64-w64-mingw32-gcc -O2 -Wall -Wextra \
        -std=c11 -o build/rottr-win64-test.exe tests/windows/rottr_win64_test.c \
        || return
    run_step import-report-build cmake --build build/host-tests \
        --target rottr_import_report || return
    run_step import-report build/host-tests/rottr_import_report \
        build/rottr-win64-test.exe
}

check_ci() {
    echo "== GitHub Actions (builds the APK)"
    gh auth status >/dev/null 2>&1 || { bad "run: gh auth login"; return; }
    local head line
    head=$(git rev-parse HEAD)
    line=$(gh api "repos/$REPO/actions/runs?head_sha=$head&per_page=1" \
        --jq '.workflow_runs[0] | "\(.status) \(.conclusion) \(.html_url)"' \
        2>/dev/null)
    case "$line" in
        "completed success"*) ok "APK build passed for $head: $line" ;;
        ""|"null null null") warn "no run for $head (push first)" ;;
        completed*) bad "APK build failed: $line" ;;
        *) warn "still running: $line" ;;
    esac
}

case "${1:-all}" in
    env) check_env ;;
    files) check_files ;;
    game) check_game ;;
    dxvk) check_dxvk ;;
    test) check_test ;;
    ci) check_ci ;;
    all) check_env; check_files; check_game; check_dxvk; check_test; check_ci ;;
    *) echo "usage: $0 [env|files|game|dxvk|test|ci|all]" >&2; exit 2 ;;
esac
echo
echo "Result: $PASS passed, $FAIL failed, $WARN warnings"
echo "Passing checks does not prove the game boots; only a phone boot report can."
[ "$FAIL" -eq 0 ]
