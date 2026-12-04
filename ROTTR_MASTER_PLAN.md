# ROTTR Android: Master Plan

Setup, rules, checks and build reference. The coding work is tracked in [AGENTS.md](AGENTS.md) and described in [IMPLEMENTATION_STEPS.md](IMPLEMENTATION_STEPS.md). These are the only three Markdown files.
Repo: `Rinto02/ROTTR-Recomp-Android`, branch `main`.

**Give your coding agent this prompt:**

> Read AGENTS.md, then IMPLEMENTATION_STEPS.md and ROTTR_MASTER_PLAN.md. Work through the AGENTS.md checklist. Don't skip checks, and don't claim anything you haven't run.

## 1. Goal and current status

Goal: run the owner's own Steam copy of `ROTTR.exe` (Windows x64) on an arm64 Android phone, with graphics through DXVK to Vulkan.

**The game does not boot yet.** Completing this plan cannot guarantee that it will. Each boot attempt shows the next real blocker.

Status at commit `f871281` (1 Dec 2026):

| Fact | Evidence |
|---|---|
| The debug APK builds, and 53 of 53 CI host tests pass | [Actions run 46552804340](https://github.com/Rinto02/ROTTR-Recomp-Android/actions/runs/46552804340) |
| **DXVK is in that APK:** `libdxvk_d3d11.so` and `libdxvk_dxgi.so` | same run, step "Verify DXVK is inside the APK" |
| The diagnostic renderer draws on the phone (`HOST_RENDER_OK`). This is not a game frame | earlier plan's record of log `ROTTR_20261201_001604.log` |
| In that log the boot stopped at `BOOT_FAIL dll_entry_point_failed: bink2w64.dll`, with 10 images mapped, 2347 imports and 564 unresolved | same record |
| Missing KERNEL32 functions used by `bink2w64.dll` and `ucrtbase.dll` were added afterwards (`d24140b`). The import report then showed KERNEL32 86/86 for Bink, with its 9 `waveOut*` imports still listed | earlier plan's record; **not yet run on the phone** |
| The same log listed unresolved imports in KERNEL32, WS2_32, USER32, ADVAPI32, WINMM, CRYPT32, WLDAP32, GDI32, HID and dbghelp | counts predate `d24140b` |

**Next action: install the APK from the run above, tap Play, and keep the new log (section 8, P1).**

### What "boots" means
| Level | Proof required |
|---|---|
| M1 Loads | boot report shows `ROTTR.exe` and its DLLs loaded with no missing import |
| M2 Entry | the guest entry point runs and instructions execute |
| M3 Device | `D3D11CreateDevice` succeeds through DXVK |
| M4 Frame | the game itself presents a frame (not the diagnostic renderer) |
| M5 Menu | the main menu is visible and responds to input |

"Game boots" means M5. A green build or green tests prove none of M1-M5.

## 2. Rules and permissions

### Allowed without asking, in the development environment
- Install ordinary development tools with the desktop OS package manager; check versions.
- Let CMake and Gradle download dependencies the project already declares, including pinned DXVK v3.2.
- Read, edit, create and delete files **inside this repo**.
- Configure, build and run all host tests and checks.
- Commit, and push normally to `origin main` after confirming `origin` is `Rinto02/ROTTR-Recomp-Android`.
- Read GitHub Actions runs and logs.

### GitHub Actions budget (important)
- Every push to `main` starts an APK build. Put `[skip ci]` in the commit message unless you intend to build.
- Start a build only after local checks pass, and only for a change that affects it.
- One run at a time. Read the whole log before the next run. Cancel runs you no longer need.
- On HTTP 429 (Maven rate limit), don't rerun right away. Wait, or fix dependency caching first.
- After 2 failed runs in a row, stop and show the owner the error.

### Ask the owner first
- New third-party repositories, install scripts or binaries.
- Deleting or changing anything outside this repo.
- Force push, history rewrite, or resolving a diverged remote.
- Accepting any license (the owner accepts it).
- Removing or downgrading packages, upgrading all packages, or using root.
- Before a large download: report its size and check free space.

### Never
- Commit or upload game files, Steam files, keys or tokens. CI never receives game files.
- Write into the game folder.
- Bypass, patch or fake Steam, EOS, ownership or DRM checks. If startup requires them and they can't run legitimately, log `HG-1: ownership check could not be satisfied legitimately` in the boot report, tell the owner, and carry on only with work that doesn't depend on passing the check.
- Fake success: an unimplemented API returns its documented failure code and logs `UNIMPL dll!function`. Silent success is allowed only for cosmetic calls (window icon, cursor shape, thread priority, debug output, timer resolution, process priority).
- Patch `ROTTR.exe` or any DLL, emulate `steamclient`, or fake `SteamAPI_Init`.
- Disable DXVK or COM thunks, remove features to hide an error, or weaken tests.
- Say something works without having run it. If a command fails, show the command and the error.

If a test expects behaviour the code changed on purpose, show the owner both and explain before editing the test.

These permissions don't override your coding agent's own permission settings.

## 3. Development setup (desktop)

Use a normal desktop development environment (Linux recommended).

Install the host tools required by the CMake test build: Git, CMake, a C/C++ compiler, and Python 3. The Android APK is built by the GitHub Actions workflow using its pinned Android SDK/NDK container; a local Android SDK is not required for host tests.

```bash
git clone https://github.com/Rinto02/ROTTR-Recomp-Android.git
cd ROTTR-Recomp-Android
```

Keep game files outside the repository. Never commit or upload game files.

## 4. Host checks and CI

Run the host build and tests from the repository root:

```bash
cmake -S . -B build/host-tests -DCMAKE_BUILD_TYPE=Debug
cmake --build build/host-tests --parallel 2
ctest --test-dir build/host-tests --output-on-failure
bash tools/check_repo.sh
```

For the combined desktop and optional ADB smoke checks, run `bash tools/test_all.sh`.

On Android (Termux) there is no writable `/tmp` and SELinux hides `/proc/stat`,
so point the suite at a writable directory:

```bash
export ROTTR_TEST_TMP="$TMPDIR/rottr-tests"
ctest --test-dir build/host-tests --output-on-failure
```

The tests fall back to `/tmp`, where every filesystem case fails with
`Permission denied`. `GetProcessTimes`/`GetThreadTimes` no longer need
`/proc/stat`'s `btime` line: the runtime derives the boot instant from
`CLOCK_BOOTTIME` when the kernel hides it.

The CTest suite validates host-supported code. It does not prove Android-only graphics, audio, input, video, or phone behaviour.

The Android APK build runs in `.github/workflows/build-android.yml` on pushes to `main` and on manual dispatch. After pushing a change, inspect the newest run and its failed job logs. Do not report an APK build as successful until the workflow completes successfully.

The import report can be run against game files stored outside the repository:

```bash
cmake --build build/host-tests --target rottr_import_report
./build/host-tests/rottr_import_report /path/to/ROTTR.exe
./build/host-tests/rottr_import_report /path/to/bink2w64.dll
```

### Other scripts
- `tools/check_repo.sh`: repository hygiene; run before pushing.
- `tools/test_boot.sh` and `android/run_boot.sh`: marker checks and optional `adb` install/log test.

## 5. How the code links together

```
android/ (Java: MainActivity, LauncherScreen, BootScreen, GameFolder)
  -> NativeBridge.java
  -> runtime/src/jni_bridge.cpp          starts and stops the game session
       -> pe_loader.cpp                  loads ROTTR.exe and DLLs, imports, TLS, DllMain
       -> guest_mem.c, saf_fs.cpp        guest memory; game files
       -> x64_runtime.cpp -> x64_exec.cpp (x64_decode.cpp uses Zydis)
       |       arm64_*.cpp               partial ARM64 translator
       -> x64_bridge.cpp                 guest <-> host calls
            -> win32_*.cpp, exception_dispatch.cpp, se_unwind.cpp
            -> graphics/d3d11_host.cpp -> d3d11_dispatch.cpp -> com_proxy.cpp
            |       generated thunks (tools/gen_com_thunks.py) + aapcs64_call.S
            |       -> libdxvk_d3d11.so, libdxvk_dxgi.so -> phone Vulkan driver
            |       Android window code: runtime/dxvk_android/wsi/android/
            -> audio/, input/, video/
  boot_report.cpp writes boot_report_*.json and next_actions.txt
Boot markers: BOOT_FAIL <reason>; HOST_RENDER_OK (diagnostic frame); BOOT_OK (game's first Present only)
```

### Build targets
| Target | Content | Built where |
|---|---|---|
| `rottr_core` | CPU, loader, memory, Win32 | host and Android |
| `rottr_runtime` | graphics, audio, input, video, COM | Android only |
| `librottr_android.so` | JNI and diagnostic renderer; links `rottr_runtime` | Android only |
| `dxvk_native` | DXVK v3.2, commit `1011dd97474a1c8c2608f3466429e4df45b36b7c`, via Meson | Android only |

Linking rules: add every new source to `CMakeLists.txt`; give each Windows function one real implementation; register it under every DLL name that exports it; register Android-only modules explicitly. Host tests don't compile `rottr_runtime`, so only CI catches its errors.

Key files: root `CMakeLists.txt`, `cmake/DxvkNative.cmake`, `cmake/patch_dxvk.cmake` (also adds the `BOOT_OK` hook to DXVK's Present), `cmake/android-arm64.meson.cross.in`, `android/build.gradle`, `.github/workflows/build-android.yml`.

Fixed decisions: today the x86-64 guest runs on arm64 through the `x64_exec` interpreter (`ROTTR_X64_EXEC=ON` by default; for speed see P4); D3D11/DXGI through DXVK Native to Vulkan; no Wine, Winlator or Box64 packaging (changing this, even for the P4 fallback, needs the owner's approval).

## 6. APK build (GitHub Actions only)

The workflow uses the container `ghcr.io/rinto02/rottr-android-builder`, NDK `27.2.12479018`, installs Meson and glslang, runs host tests, copies mingw-w64 D3D11/DXGI headers into `bin_input/`, runs `./gradlew assembleDebug`, and fails unless the APK contains `librottr_android.so`, `libdxvk_d3d11.so` and `libdxvk_dxgi.so`. Don't remove that check.

```bash
gh workflow run build-android.yml --ref <branch>   # manual run
gh run list -L 3
gh run view <id> --log-failed
```
The artifact is `rottr-recomp-debug-apk`. Download it from the run page (kept for 30 days). A manual run on a branch lets you test without changing `main`.

## 7. Working loop

1. Take the first unfinished step in `AGENTS.md`.
2. Reproduce it. Add or extend a test when it can run on the host.
3. Fix the cause. Run:
   `cmake -S . -B build/host-tests -DCMAKE_BUILD_TYPE=Debug && cmake --build build/host-tests --parallel 2 && ctest --test-dir build/host-tests --output-on-failure && bash tools/check_repo.sh`
4. One blocker per commit, with its test. Commit with a clear message and `[skip ci]`, unless an APK is needed.
5. Verify the push with `git ls-remote origin main`.
6. Report separately: written, host-tested, APK-built, phone-tested.

## 8. Work list, in order

### P0. Desktop host baseline
- [ ] Run the CMake host configure/build and full CTest suite; record every failure.
- [ ] Fix host test failures without weakening tests. Android-only behaviour remains pending phone validation.

### P1. Phone run of the current APK
- [ ] Install `rottr-recomp-debug-apk`, grant the storage access it asks for, select the game folder, tap Play.
- [ ] Collect from `ROTTR-logs/` in internal storage: the newest log, `boot_report_*.json`, `next_actions.txt`, `missing_imports.txt`. `LogUtils.java` has an app-private fallback location.
- [ ] Confirm `bink2w64.dll` DllMain now completes and note the first `BOOT_FAIL` or `BOOT_OK`.
- Game folder: `/storage/emulated/0/Download/Maglev/ROTTR`. It needs the game's PE files and, if not already shipped, `ucrtbase.dll`, `vcruntime140.dll`, `msvcp140.dll`.

### P2. Boot loop (M1 to M5)
Repeat: read the new report, take the **first** blocker, fix its cause, add a test, run checks, build once, retest on the phone.
| Report shows | Look in |
|---|---|
| missing DLL or import | `pe_loader.cpp`, the matching `win32_*.cpp` |
| unsupported instruction | `x64_decode.cpp`, `x64_exec.cpp`, CPUID table `x64_capabilities.h` |
| crash or guest exception | `exception_dispatch.cpp`, `se_unwind.cpp`, `guest_mem.c` |
| hang | waits and threads in `win32_host.cpp` |
| graphics failure | `graphics/`, `d3d11_dispatch.cpp`, `com_proxy.cpp`, Android WSI |
| Steam, EOS or DRM requirement | don't bypass; follow the HG-1 rule |

Expect many cycles. Implement imports the game actually reaches; don't add success stubs to lower the unresolved count.

### P3. Graphics
- [ ] Confirm on the phone that both DXVK libraries load.
- [ ] M3: D3D11 device creation. Then M4: `BOOT_OK` from the game's first Present.
- [ ] Prove shader handling, D3D11 context coverage, swapchain presentation and guest COM callbacks. `D3DCompile` fails unless `ROTTR_HAS_VKD3D_SHADER` is available.

### P4. Speed
Recorded measurement from the earlier plan (Xiaomi 25053RT47C, Android arm64 environment, a 1024-instruction test block; not re-measured here):

| Path | Translator-supported code | Code the translator rejects |
|---|---|---|
| Interpreter | 20.4 MIPS | 19.8 MIPS |
| In-repo translator with block cache | 100.9 MIPS | 6.6 MIPS |
| In-repo translator as the runtime would call it | 0.7 MIPS | 6.6 MIPS |

Recorded decision: **don't extend the in-repo ARM64 translator for speed.** Try FEXCore as the CPU core, keeping the Win32 layer; Box64 is only a fallback. The default build already uses `x64_exec`, not the uncached translator.

FEXCore is a plan, not a proven path: it isn't in the repo, and nobody here has built it for Android.
- [ ] Ask the owner before adding it (new third-party dependency).
- [ ] Spike: build it for Android arm64 behind a CPU backend interface next to the interpreter.
- [ ] Keep it only if it measures at least 300 MIPS with no SSE/AVX correctness failures; otherwise bring the results to the owner. 300 MIPS is a spike threshold, not proof of playable speed.

### Remaining code work
The full list is in [IMPLEMENTATION_STEPS.md](IMPLEMENTATION_STEPS.md), with its checklist in [AGENTS.md](AGENTS.md).

## 9. Report format for the agent

```
Commit:
Written:
Host tests (command and result):
APK build (run link and result, or "not run"):
Phone test (milestone reached and report file, or "not run"):
Blockers:
Next:
```

---
Older plans and notes were removed so there is one source of truth. Git history keeps them: `git show f871281:<old path>`.
