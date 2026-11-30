# MASTER_PLAN.md — ROTTR-Recomp-Android (Termux native)

This is the ONLY markdown file in the repo. The coding agent follows it top to bottom, inside **native Termux** (no proot by default).
The agent must SEARCH for and INSTALL anything missing by itself (section 3).
The APK is built ONLY by **GitHub Actions**. Termux builds and tests everything else.

---

## 0. Agent rules (strict)

1. Do phases in order. Do not start phase N+1 until phase N checks pass.
2. Write real code, run real commands, paste real output. Never claim success without output.
3. Run `bash tools/test_all.sh` after every phase and paste the last 15 lines.
4. Missing package/tool? Follow section 3. Do not ask the user unless section 3 fails.
5. Never commit game files (Steam assets, exe, dumps), keystores or tokens.
6. Keep replies short: what changed, output, next step.
7. No Codex/ChatGPT/OpenAI references anywhere in the repo.

## 1. Goal and definition of done

Native Android (arm64, Vulkan) port of the ROTTR Steam version.

Done when ALL are true:
- [ ] `bash tools/test_all.sh` ends with `ALL PASS` in Termux
- [ ] GitHub Actions builds a debug APK and uploads it as an artifact
- [ ] On the phone, `android/run_boot.sh 120` log contains `BOOT_OK`
- [ ] Repo has exactly one `.md` file: this one

## 2. What Termux can and cannot do (be honest, test don't assume)

| Task | In Termux native | Notes |
|---|---|---|
| Compile/check C/C++ with clang+cmake+ninja | YES | Termux clang targets aarch64 Android (bionic) |
| Run host-style unit tests | YES | Termux is aarch64 Android userland |
| Vulkan info / driver check | YES | Needs Vulkan packages (section 4) |
| Windows game reference run (original ROTTR exe) | EXPERIMENTAL | Wine + Box64 (+ DXVK, Turnip) via glibc packages; slow, device dependent |
| FEXCore | UNVERIFIED | Agent must search; treat as optional |
| Proton | UNVERIFIED | Valve Proton is built for Linux x86_64 + Steam runtime; use Wine+Box64 first |
| Full APK build (Gradle/aapt2) | AVOID | Done in GitHub Actions. Termux Gradle/aapt2 is fragile |
| Final NDK-correct native libs | CI | Termux clang links Termux libs; CI NDK builds the shipped `.so` |

Termux can also build native libs for correctness checks. The shipped APK libs come from CI.
Install Termux and Termux:X11 from **GitHub or F-Droid, NOT Play Store**.

## 3. Self-install protocol (the agent does this alone)

For EVERY missing tool or library, in this order:

1. `pkg search <name>`; also check repos: `x11-repo`, `tur-repo`, `root-repo`, `glibc-repo`.
2. If it needs glibc: `pkg install glibc-repo glibc-runner`, then search with `pacman -Ss <name>` (Termux glibc packages, github.com/termux-pacman/glibc-packages).
3. Web search the exact error or package: sources in order: Termux wiki / termux-packages issues, termux-pacman/glibc-packages, tur-repo, ptitSeb/box64 repo, doitsujin/dxvk, then community Termux Wine projects (e.g. ar37-rs/xow64-wine, olegos2/termux-box, alexvorxx/hangover-termux). Check each project's date and open issues before using it.
4. For Android SDK/NDK helpers inside Termux, search: `termux-sdk` (Maxython/termux-sdk), `lzhiyong/termux-ndk` / android-sdk-tools. Verify they exist and match the arch before use.
5. Read any install script BEFORE running it. Never `curl | bash` blindly. Prefer official Termux repos over random scripts.
6. After install, verify with a version command (e.g. `clang --version`, `box64 --version`). Paste it.
7. Record each success as one line in `tools/termux_requirements.txt`:
   `<tool> | <how installed: pkg/pacman/script url> | <version> | <date>`
   so the next run can reinstall everything with `bash tools/bootstrap_termux.sh`.
8. If a tool truly cannot be installed in Termux native, use fallback `proot-distro install ubuntu` for THAT tool only, and note it in `tools/termux_requirements.txt`.

## 4. Phase 1 — Bootstrap Termux

```bash
termux-setup-storage
pkg update -y && pkg upgrade -y
pkg install -y git cmake ninja clang lld make python pkg-config curl wget unzip zip jq binutils \
  openjdk-17 shellcheck android-tools
pkg install -y x11-repo tur-repo glibc-repo
pkg install -y termux-x11-nightly pulseaudio
# Vulkan (names change; verify with pkg search vulkan / mesa)
pkg search vulkan; pkg search mesa
pkg install -y vulkan-tools vulkan-loader-android
git config --global user.name  "Rinto02"
git config --global user.email "YOUR_EMAIL"
```
Windows-game testing stack (glibc side, experimental). Agent verifies names first:
```bash
pkg install -y glibc-runner
pacman -Ss box64            # expect box64-glibc
pacman -S  box64-glibc      # if present
# Wine + Box64 presets from community: read the script first, then follow its README
#   ar37-rs/xow64-wine   (Wine-WoW64 + Box64, Turnip/llvmpipe, DXVK)
#   olegos2/termux-box   (rootfs with Box64, Wine, DXVK)
```
Push auth: GitHub fine-grained token (Contents read/write), `git remote set-url origin https://Rinto02:TOKEN@github.com/Rinto02/ROTTR-Recomp-Android.git`. Never commit the token.

Create `tools/bootstrap_termux.sh` that replays all lines of `tools/termux_requirements.txt`.

## 5. Phase 0 — Audit and cleanup (run this FIRST, before Phase 1 if repo is messy)

```bash
cd ~/ROTTR-Recomp-Android
git status && git log --oneline -5 && git ls-files | head -200
```
Delete every other markdown file (skip vendored dirs):
```bash
find . -type f \( -iname '*.md' -o -iname '*.markdown' \) \
  -not -path './.git/*' -not -path './third_party/*' -not -path './external/*' \
  -not -path './node_modules/*' -not -name 'MASTER_PLAN.md' -print -delete
```
Remove Codex/ChatGPT leftovers:
```bash
rm -rf .codex .codex-* codex* .chatgpt 2>/dev/null
git ls-files | grep -iE 'codex|agents\.md|chatgpt|openai' | xargs -r git rm -rf --ignore-unmatch
grep -rIil -E 'codex|chatgpt|openai' . --exclude-dir=.git --exclude-dir=third_party --exclude-dir=external --exclude=MASTER_PLAN.md
```
Open every file the grep lists and delete those lines (or the file if it only exists for them). Repeat until it prints nothing.
List stale scripts/notes (`*.txt *.old *.bak`), delete unused ones. Keep CMakeLists.txt, licenses, requirement files.
Fill the Repo map (section 11). Commit: `git add -A && git commit -m "chore: single MASTER_PLAN.md"`.

## 6. Phase 2 — Check system (create, `chmod +x tools/*.sh`, commit)

### tools/check_env.sh
```bash
#!/usr/bin/env bash
set -u
pass=0; fail=0
ok(){ echo "PASS  $1"; pass=$((pass+1)); }
bad(){ echo "FAIL  $1"; fail=$((fail+1)); }
chk(){ if eval "$2" >/dev/null 2>&1; then ok "$1"; else bad "$1"; fi; }
chk "running in Termux"   '[ -n "${TERMUX_VERSION:-}" ] || [ -d /data/data/com.termux ]'
chk "arch aarch64"        'uname -m | grep -q aarch64'
for t in git cmake ninja clang python3 make pkg-config curl unzip jq; do chk "tool: $t" "command -v $t"; done
chk "clang targets android" 'clang -dumpmachine | grep -qi android'
chk "git identity"        'git config user.email'
chk "git remote origin"   'git remote get-url origin'
chk "disk >= 5GB free"    '[ "$(df -k . | awk "NR==2{print \$4}")" -ge 5000000 ]'
chk "requirements file"   '[ -f tools/termux_requirements.txt ]'
echo "== env: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
```

### tools/check_repo.sh
```bash
#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
pass=0; fail=0
ok(){ echo "PASS  $1"; pass=$((pass+1)); }
bad(){ echo "FAIL  $1"; fail=$((fail+1)); }
chk(){ if eval "$2" >/dev/null 2>&1; then ok "$1"; else bad "$1"; fi; }
# Edit REQUIRED to match the Repo map (section 11)
REQUIRED="MASTER_PLAN.md CMakeLists.txt android/build.gradle android/gradlew android/run_boot.sh .github/workflows/android.yml tools/test_all.sh"
for f in $REQUIRED; do chk "exists: $f" "[ -e '$f' ]"; done
chk "exactly one .md"  '[ "$(git ls-files | grep -iE "\.(md|markdown)$" | grep -v "^third_party/" | wc -l)" -eq 1 ]'
chk "no codex/chatgpt refs" '! git grep -Iiq -E "codex|chatgpt|openai" -- . ":!MASTER_PLAN.md" ":!third_party"'
chk "no files >50MB"   '[ -z "$(git ls-files -z | xargs -0 -r du -k 2>/dev/null | awk "\$1>51200")" ]'
chk "no keystore/token" '! git ls-files | grep -Eiq "\.(jks|keystore)$|token|secret"'
chk "no game files"    '! git ls-files | grep -Eiq "\.(exe|tiger|drm|pak)$"'
for s in tools/*.sh android/*.sh; do [ -f "$s" ] && chk "syntax: $s" "bash -n '$s'"; done
echo "== repo: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
```

### tools/test_native.sh  (compile + unit tests with Termux clang)
```bash
#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
fail=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
step "cmake configure (termux)" "cmake -S . -B build-termux -G Ninja -DCMAKE_BUILD_TYPE=Release"
step "cmake build"              "cmake --build build-termux -j\$(nproc)"
if [ -f build-termux/CTestTestfile.cmake ]; then step "ctest" "ctest --test-dir build-termux --output-on-failure"
else echo "SKIP  ctest (no tests registered yet; add some)"; fi
echo "== native: $fail failed"
[ "$fail" -eq 0 ]
```
If the full project needs Android-only headers/libs that Termux lacks, add a CMake option `-DTERMUX_CHECK=ON` that builds only the portable core and unit tests. Do not hide failures.

### tools/test_vulkan.sh
```bash
#!/usr/bin/env bash
set -u
mkdir -p android/out
fail=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
step "vulkaninfo runs"            "vulkaninfo --summary > android/out/vulkaninfo.txt"
step "has a GPU/device"           "grep -qi 'deviceName' android/out/vulkaninfo.txt"
step "apiVersion >= 1.1"          "grep -Ei 'apiVersion' android/out/vulkaninfo.txt | grep -Eq '1\.[1-9]|[2-9]\.'"
echo "== vulkan: $fail failed (device: $(grep -i deviceName android/out/vulkaninfo.txt | head -1))"
[ "$fail" -eq 0 ]
```

### tools/test_dxvk.sh  (DXVK/Wine reference stack, optional but must report honestly)
```bash
#!/usr/bin/env bash
set -u
DXVK_DIR="${DXVK_DIR:-third_party/dxvk}"
fail=0; skip=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
opt(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "SKIP  $1 (not installed)"; skip=$((skip+1)); fi; }
step "DXVK sources/dlls in repo"   "[ -d '$DXVK_DIR' ] && find '$DXVK_DIR' \( -iname 'd3d11*' -o -iname 'dxgi*' \) | grep -q ."
opt  "box64 present"               "command -v box64 || ls \$PREFIX/glibc/bin/box64"
opt  "wine present"                "command -v wine || ls ~/.xow64* ~/termux-box 2>/dev/null"
opt  "termux-x11 present"          "command -v termux-x11"
echo "== dxvk: $fail failed, $skip skipped"
[ "$fail" -eq 0 ]
```
Windows-game reference run (manual, user's own Steam files in `~/game`): start Termux:X11, start Wine via the chosen preset, run the original exe once to confirm the data files are valid. Log result in `android/out/wine_ref.log`. This proves assets, not the port.

### tools/test_boot.sh
```bash
#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
fail=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
step "BOOT_OK marker in code"   "grep -rq 'BOOT_OK' --include='*.c' --include='*.cpp' --include='*.h' --include='*.java' --include='*.kt' ."
step "native entry exists"      "grep -rqE 'JNI_OnLoad|SDL_main|android_main' --include='*.c' --include='*.cpp' --include='*.java' --include='*.kt' ."
step "manifest has activity"    "grep -q '<activity' android/app/src/main/AndroidManifest.xml"
step "loadLibrary called"       "grep -rq 'System.loadLibrary' android/"
if command -v adb >/dev/null && adb devices | grep -q 'device$'; then
  step "device boot (120s)" "android/run_boot.sh 120 && grep -q BOOT_OK android/out/boot.log"
else
  echo "SKIP  device boot (adb not connected: Settings > Developer options > Wireless debugging, then adb pair / adb connect in Termux)"
fi
echo "== boot: $fail failed"
[ "$fail" -eq 0 ]
```

### tools/test_all.sh
```bash
#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
mkdir -p android/out
rc=0
for t in check_env check_repo test_native test_vulkan test_dxvk test_boot; do
  echo "######## $t"
  bash "tools/$t.sh" 2>&1 | tee "android/out/$t.log"
  [ "${PIPESTATUS[0]}" -eq 0 ] || rc=1
done
[ $rc -eq 0 ] && echo "ALL PASS" || echo "SOME FAILED (see android/out/*.log)"
exit $rc
```
Add `android/out/` and `build-termux/` to `.gitignore`.

## 7. Phase 3 — Link everything into one build

```
Gradle (android/) → CMake (root CMakeLists.txt) → native libs → JNI/SDL entry → game init → BOOT_OK
```
1. Root `CMakeLists.txt` `add_subdirectory`s every native part and builds one shared lib for arm64-v8a.
2. `android/app/build.gradle`: `externalNativeBuild.cmake.path` → root CMakeLists; `abiFilters 'arm64-v8a'`; pin one NDK version (same in the workflow).
3. Activity calls `System.loadLibrary(<lib>)` and starts the native entry.
4. Native order: log start → filesystem paths → Vulkan init → load user's game folder → main loop.
5. Game data is never in the repo or APK; the user picks the folder on the phone.
6. Delete anything not reachable from CMake or Gradle (dead code, duplicate scripts).
7. After each task: `bash tools/test_all.sh`, commit.

## 8. Phase 4 — Boot code and device test

1. Log `BOOT_OK` after the first presented frame; `BOOT_FAIL <reason>` on any fatal error.
2. `android/run_boot.sh <seconds>`: `adb install -r` the APK, launch the activity, capture `adb logcat` to `android/out/boot.log`, exit 0 only if `BOOT_OK` appears.
3. Get the APK: download the artifact from GitHub Actions on the phone (or `gh run download` if `pkg install gh` works), install, run the script.
4. Log Vulkan instance version, device name and any missing extension. Fix those before game logic.

## 9. Phase 5 — GitHub Actions (APK)

`.github/workflows/android.yml`:
```yaml
name: android
on:
  push: { branches: [main] }
  pull_request:
  workflow_dispatch:
jobs:
  checks:
    runs-on: ubuntu-24.04
    steps:
      - uses: actions/checkout@v4
        with: { submodules: recursive }
      - run: sudo apt-get update && sudo apt-get install -y shellcheck jq
      - run: bash tools/check_repo.sh
  apk:
    needs: checks
    runs-on: ubuntu-24.04
    steps:
      - uses: actions/checkout@v4
        with: { submodules: recursive }
      - uses: actions/setup-java@v4
        with: { distribution: temurin, java-version: '17' }
      - uses: android-actions/setup-android@v3
      - run: sdkmanager "platforms;android-34" "build-tools;34.0.0" "ndk;27.1.12297006" "cmake;3.22.1"
      - uses: gradle/actions/setup-gradle@v4
      - name: Build debug APK
        working-directory: android
        run: ./gradlew --no-daemon assembleDebug
      - uses: actions/upload-artifact@v4
        with:
          name: rottr-debug-apk
          path: android/app/build/outputs/apk/debug/*.apk
```
Match SDK/NDK/CMake versions to `build.gradle`. Release signing only via repository secrets.

## 10. Phase 6 — Push and verify

```bash
bash tools/test_all.sh && git add -A
git commit -m "feat: termux-native checks, boot path, CI"
git push origin HEAD:main
```
Open the Actions tab: `checks` and `apk` green, artifact `rottr-debug-apk` present. If red: read log, fix, push.

## 11. Repo map (agent fills in after Phase 0)

| Area | Path | Notes |
|---|---|---|
| Root build | `CMakeLists.txt` | One CMake project: host test targets (`ctest`) plus `rottr_android` shared lib for arm64-v8a; fetches Zydis v4.1.1 and Berkeley SoftFloat |
| CMake presets | `CMakePresets.json` | `linux-debug` (host tests) and `android-arm64` (needs `ANDROID_NDK_HOME`) |
| Android app | `android/` | Gradle module, applicationId `com.rottr.recomp`, minSdk 31, arm64-v8a only; native source hook `android/src/main/cpp/CMakeLists.txt` includes the root CMakeLists |
| Android UI | `android/src/main/java/com/rottr/recomp/` | `MainActivity`, `LauncherScreen`, `BootScreen`, `GameFolder` (SAF folder picker), `NativeBridge` (JNI + `System.loadLibrary("rottr_android")`), `LogUtils` |
| Manifest | `android/src/main/AndroidManifest.xml` | Single launcher `MainActivity`, landscape, storage/log permission |
| Native runtime | `runtime/src/` | x64 interpret/translate runtime, Win32 host APIs, COM proxy, PE loader, D3D11 dispatch, Vulkan/audio/video/input |
| Native headers | `runtime/include/rottr/` | Public headers for every runtime module |
| Android WSI | `runtime/dxvk_android/wsi/android/` | Android window/monitor platform for DXVK Native |
| DXVK build | `cmake/DxvkNative.cmake`, `cmake/patch_dxvk.cmake`, `cmake/android-arm64.meson.cross.in` | Fetches and Meson-builds pinned DXVK v3.2 for Android inside CI |
| Headers input | `bin_input/` | mingw-w64 D3D11/DXGI headers used by `tools/gen_com_thunks.py`; game files here are gitignored |
| COM generator | `tools/gen_com_thunks.py` | Generates `com_thunks_gen.cpp` at configure time |
| Other tools | `tools/arm64_bench.cpp`, `tools/import_report.cpp` | Benchmark and PE import-coverage tools built by CMake |
| Tests | `tests/` | One C++ test binary per subsystem; `tests/windows/` holds mingw-built PE fixtures |
| Helper scripts | `scripts/` | Termux/box64 setup, log capture, device checks, D3D/ReMil lifting helpers |
| Config | `config/` | `box64.env`, `dxvk.conf`, `wine.reg` presets for the reference stack |
| Harness | `harness/shim.cpp` | Host shim used by the harness |
| Checks | `tools/*.sh` | `bootstrap_termux.sh`, `check_env.sh`, `check_repo.sh`, `test_native.sh`, `test_vulkan.sh`, `test_dxvk.sh`, `test_boot.sh`, `test_all.sh` |
| Termux requirements | `tools/termux_requirements.txt` | One line per tool: name, install source, version, date; replayed by `tools/bootstrap_termux.sh` |
| Boot script | `android/run_boot.sh` | adb install/launch + logcat capture, asserts `BOOT_OK` |
| CI | `.github/workflows/build-android.yml` | Host ctest, mingw PE fixture, DXVK, Gradle `assembleDebug`, APK artifact |

## 12. Status tracker (agent ticks as it goes)

- [ ] Phase 0 cleanup, one `.md` left, no Codex refs
- [ ] Phase 1 Termux bootstrapped, `tools/termux_requirements.txt` filled
- [ ] Phase 2 check scripts committed, `check_env` passes
- [ ] Phase 3 build chain linked, `test_native` passes
- [ ] Phase 4 boot code in, `test_boot` passes (device boot seen)
- [ ] Phase 5 workflow in, Actions green, APK artifact exists
- [ ] Phase 6 pushed
- [ ] Device: `BOOT_OK` in `android/out/boot.log`
