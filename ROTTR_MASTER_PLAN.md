# ROTTR Android: Master Plan

The only Markdown file in this repo. It replaces all earlier plans, status files and notes.
Repo: `Rinto02/ROTTR-Recomp-Android`, branch `main`.

**Give your coding agent this prompt:**

> Read ROTTR_MASTER_PLAN.md completely. Follow its rules. Run `bash tools/ubuntu_check.sh all`, then work through section 8 in order. Don't skip the checks, and don't claim anything you haven't run.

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

### Allowed without asking, inside proot Ubuntu
- Install tools with `apt-get` and `pip`; check versions.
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

## 3. Setup: Termux and proot Ubuntu

In **Termux**:
```bash
pkg update && pkg install proot-distro git
termux-setup-storage
proot-distro install ubuntu
proot-distro login ubuntu --bind /storage/emulated/0/Download/Maglev/ROTTR:/mnt/rottr
```
Use the same `login` command every time. proot can't enforce a read-only bind, so the rule "never write into the game folder" matters.

In **Ubuntu**:
```bash
apt-get update && apt-get install -y git
git clone https://github.com/Rinto02/ROTTR-Recomp-Android.git
cd ROTTR-Recomp-Android
bash tools/ubuntu_setup.sh
gh auth login
git config user.name "YOUR NAME" && git config user.email "YOUR EMAIL"
```
Keep the clone inside Ubuntu's own file system, not on shared storage.

**Don't build the APK here.** Google's Android NDK host tools target x86-64 computers, and this project builds the APK in GitHub Actions. No Android SDK or NDK is needed in Ubuntu.

Your DXVK copy was recorded at `/storage/emulated/0/Download/dxvk-3.2` (an older note says `~/dxvk-3.2`). To use it, add a second `--bind` and set `DXVK_SOURCE_DIR`. It must be a git checkout at the pinned commit. Otherwise the check script clones the pinned version into `build/dxvk-src`. The check patches a temporary copy only.

## 4. Checking system (inside proot Ubuntu)

```bash
bash tools/ubuntu_check.sh all     # or one of the modes below
```
| Mode | Checks | Doesn't prove |
|---|---|---|
| `env` | tools and free space | |
| `files` | key files exist, one `.md`, runtime sources named in CMake, no game files in git, CI checks for DXVK | that code is correct or linked |
| `game` | `ROTTR.exe` present, x86-64, SHA-256, imported DLL list, Steam/Bink/EOS DLLs if imported | that the game will run |
| `dxvk` | pinned DXVK commit and that the Android patch applies | that DXVK compiles (only the APK build proves that) |
| `test` | host build, all CTest tests, Windows test program, import report on it | phone behaviour, graphics |
| `ci` | result of the Actions run for your current commit | that the game boots |

Logs go to `build/check-logs/` (ignored by git). `JOBS=1` lowers memory use if the build is killed. `ci` only warns when no run exists for a `[skip ci]` commit.

**The Ubuntu scripts haven't been run on a phone yet.** In the cloud (x86-64), `files` and `dxvk` were run; `env`, `game`, `test` and `ci` were not. Fix script problems before trusting results.

Import coverage for the real game files (read only):
```bash
cmake --build build/host-tests --target rottr_import_report   # the build dir is created by the `test` mode
./build/host-tests/rottr_import_report /mnt/rottr/ROTTR.exe
./build/host-tests/rottr_import_report /mnt/rottr/bink2w64.dll
```

### Other scripts
- `tools/check_repo.sh`: repo hygiene; run before pushing.
- `tools/test_all.sh`, `check_env.sh`, `test_native.sh`, `test_vulkan.sh`, `test_dxvk.sh`, `bootstrap_termux.sh`: for **plain Termux**, not Ubuntu (`check_env.sh` requires Termux).
- `tools/test_boot.sh` and `android/run_boot.sh`: marker checks, and an optional `adb` install-and-log test.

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

1. Take the first unfinished item in section 8.
2. Reproduce it. Add or extend a test when it can run on the host.
3. Fix the cause. Run:
   `bash tools/ubuntu_check.sh files && bash tools/ubuntu_check.sh test && bash tools/check_repo.sh`
4. One blocker per commit, with its test. Commit with a clear message and `[skip ci]`, unless an APK is needed.
5. Verify the push with `git ls-remote origin main`.
6. Report separately: written, host-tested, APK-built, phone-tested.

## 8. Work list, in order

### P0. Baseline in Ubuntu
- [ ] Run `bash tools/ubuntu_check.sh all` and record each failure.
- [ ] Fix arm64-only test failures without weakening tests. These tests are skipped on x86-64 CI.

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
Recorded measurement from the earlier plan (Xiaomi 25053RT47C, Termux, a 1024-instruction test block; not re-measured here):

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

### P5. Incomplete features (take one when the boot report points to it)
Copied from the old coding plan. `[P]` means partial. Some text is older than later commits, so **check the code first**. K9 translator items are paused by the P4 decision. Where K7 names Oboe, check what the code and build actually use.

- [P] **K3.1 (C5)** PARTIAL — most KERNEL32 file/directory functions are implemented and registered: CreateFileA/W, ReadFile/WriteFile (OVERLAPPED + IOCP publish), SetFilePointer/Ex, GetFileSize/Ex, SetEndOfFile, FlushFileBuffers, GetFileType, GetFileAttributesW/A, GetFileAttributesExA/W, SetFileAttributesA/W, GetFileInformationByHandle, GetFinalPathNameByHandleW, FindFirstFileA/W/ExW/ExA, FindNextFileA/W, FindClose, MoveFileA/W, MoveFileExW, CopyFileA/W, GetFullPathNameW, GetTempPathA/W, GetTempFileNameA/W, GetCurrentDirectoryA/W, SetCurrentDirectoryA/W, GetDiskFreeSpaceW/ExW, GetDriveTypeW, GetLogicalDrives, GetVolumeInformationW, CreatePipe, DuplicateHandle, GetStdHandle/SetStdHandle, GetConsoleMode/SetConsoleMode, CreateFileMappingA/W. MISSING: GetFullPathNameA (only W), MoveFileExA (only W), CopyFileExA/W, CreateDirectoryA (only W), GetFileInformationByHandleEx, HasOverlappedIoCompleted, AllocConsole/FreeConsole; also RemoveDirectoryA and GetDriveTypeA are implemented but NOT registered. `saf_fs.cpp` save overlay exists.
- [P] **K3.2 (C5)** PARTIAL — overlapped I/O and IOCP plumbing are implemented and registered: ReadFile/WriteFile accept OVERLAPPED and publish completion to the handle's I/O completion port; CreateIoCompletionPort, GetQueuedCompletionStatus, PostQueuedCompletionStatus, CancelIo, CancelIoEx and GetOverlappedResult all exist and are registered over the shared handle table. MISSING: HasOverlappedIoCompleted and GetQueuedCompletionStatusEx.
- [P] **K3.3 (B10)** PARTIAL — per-thread CPU state (each guest thread owns a rottr_cpu on its stack, installed into the thread-local active CPU), safe points, stop-the-world (suspend/resume park at safepoints) and atomics for every LOCK instruction and implicit XCHG all exist in x64_exec.cpp/x64_runtime.cpp. MISSING: cooperative Get/SetThreadContext (there is no cross-thread CPU registry — the per-thread cpu is stack-local and not visible to other threads).
- [P] **K3.4 (C6)** PARTIAL — implemented and registered: CreateThread, ExitThread, GetExitCodeThread, SuspendThread/ResumeThread, SetThreadPriority, GetThreadId, Sleep, SleepEx, WaitForMultipleObjects/Ex, WaitOnAddress, WakeByAddressSingle/All, InitOnceExecuteOnce, the SList + Interlocked* family, QueueUserAPC, the fiber family (ConvertThreadToFiber/CreateFiber/SwitchToFiber/DeleteFiber), FlsAlloc/Free/Get/Set, GetCurrentThread/Process/ThreadId, GetUserDefaultLCID, GetLocaleInfoW, LockFileEx/UnlockFileEx, SetLocalTime. MISSING: Get/SetThreadContext, SetThreadAffinityMask, SetThreadDescription, SwitchToThread, SignalObjectAndWait, InitOnceBeginInitialize/Complete, thread pools, timer queues, QueueUserWorkItem, RegisterWaitForSingleObject, GetLogicalProcessorInformation/Ex, affinity/NUMA topology, and the remaining topology/timer/fiber-ex functions.
- [P] **K3.5 (E2, E3)** PARTIAL — named CreateEvent/CreateFileMapping/OpenFileMapping exist (CreateMutex itself is NOT registered). MISSING: named pipes (CreateNamedPipe/ConnectNamedPipe/CallNamedPipe/PeekNamedPipe/TransactNamedPipe) and CreateProcess (must fail explicitly with a report entry); the optional-hardware no-device result is not implemented.
- [P] **K4.3 (C12)** PARTIAL — ADVAPI32, DBGHELP, ole32, HID, MSACM32, IPHLPAPI and WINMM are MISSING; `win32_extra.cpp` still contains false-success stubs in BCrypt/NCrypt/certificate/WinVerifyTrust that must become real operations or documented errors (BCryptGenRandom already reads /dev/urandom and fails if it cannot fill).
- [ ] **K4.4 (C13)** Finish WS2_32. Implement WinHTTP through a JNI `HttpURLConnection` bridge and remove competing stubs. Give WinINet and MSWSock calls real behavior or explicit failure.
- [P] **K5.3 (B11)** PARTIAL — done: instructions-per-second counter (thread-local, recomputed about once a second and reported through the heartbeat) and the decode cache. MISSING: page-translation cache keyed by guest RIP, fused compare-and-branch, hot-op fast paths, and cache invalidation when code or memory protection changes.
- [P] **K7.1 (G1)** PARTIAL / blocked on NDK — the WASAPI host provides rottr_audio_pull(), waveOut* stubs and window buffer management, but no Oboe engine is linked or used (audio.cpp uses AAudio/OpenSL stubs) and nothing drains rottr_audio_pull into WASAPI buffer events. Oboe linking is conditional on an NDK build that is not available, so the audio engine task is stub-level.
- [P] **K7.2 (G2)** PARTIAL / blocked on NDK — xa_host.cpp stubs exist (XAudio2) and DirectSound Lock/Unlock infrastructure exists in dsound_host.cpp, but there is no real XAudio2 buffer queue/voices/mixing/callbacks (SubmitSourceBuffer is a no-op) and no real DirectSound ring buffer for Lock/Unlock; neither path uses the required Oboe engine.
- [P] **K8.1 (G3)** PARTIAL — Java touch events are routed through NativeBridge (nativeTouchDown/Move/Up) into touch_controls.cpp, which calls rottr_xinput_set_state; XInput button masks and the neutral stick are corrected. MISSING: physical Android gamepad/key forwarding and Android vibration output (XInput vibrate is conditional on an NDK build).
- [P] **K9.1 (H1)** PARTIAL — callback register mapping and GPR/XMM state synchronization at the bridge/exec/runtime level are done. MISSING: a fixed ARM64 register mapping for the translator (rax..r15 -> x19..x28, xmm0..15 -> v16..31); the translator uses memory-backed loadA/storeA over cpu.gpr[] instead, so translated blocks pay memory traffic per register touch.
- [P] **K9.2 (H5)** PARTIAL — per-thread guest state, safepoints, atomics and fault handling exist in the executor (x64_exec.cpp/x64_runtime.cpp; see B10/B9). MISSING in the translator: per-thread translator context, stop-the-world at block boundaries, callbacks from translated code, LOCK->LSE atomics and dmb fences. SUPERSEDED by the step 5 FEXCore GO decision.
- [ ] **K9.3 (H2)** NOT DONE — there is no NEON SSE translation table in arm64_block_translator.cpp; SSE in the translator falls back to the per-instruction interpreter, which also lacks SSE, so there is no real SSE execution on AArch64. (The x86_64 executor's SSE handlers exist — that is K5.3/B4, not the AArch64 translator.)
- [P] **K9.4 (H4)** PARTIAL — a BlockCache (guest RIP + source-hash invalidation) and a cached runX64Translated exist in arm64_block_cache.cpp, but the shipped path (arm64_translator_runtime.cpp) re-translates each block and discards it, so the cache is not wired in. Fault-to-guest-address mapping exists in the interpreter/executor. MISSING: wiring the cache in, block chaining, indirect-branch hash cache, write-protect invalidation, host SIGSEGV->guest RIP, 90% eviction.

### P6. Review lists from the old coding plan
**Verify each entry against the code** before changing it. A listed function isn't necessarily broken, and line numbers may have moved.

### Appendix A. Short-body functions to review (226)

These came from an automated text scan: each body is empty or just returns a simple value. **They are candidates, not 226 confirmed placeholders.** Some are correct as written (for example `GetLastError`). For each one: keep it if correct, implement it, make it fail explicitly, or delete it.

- [ ] `runtime/src/win32_window.cpp` (2): `host_TranslateMessage`, `host_DefWindowProcA`
- [ ] `runtime/src/win32_net.cpp` (2): `host_WSACleanup`, `host_WSAGetLastError`
- [ ] `runtime/src/win32_system.cpp` (3): `host_GetDriveTypeA`, `host_IsProcessorFeaturePresent`, `host_SetThreadAffinityMask`
- [ ] `runtime/src/win32_host.cpp` (45): `host_IsProcessorFeaturePresent`, `host_GetLastError`, `host_IsDebuggerPresent`, `host_DisableThreadLibraryCalls`, `host_AddDllDirectory`, `host_SetDllDirectoryW`, `host_SetDefaultDllDirectories`, `host_UnhandledExceptionFilter`, `host_RtlAddFunctionTable`, `host_RtlDeleteFunctionTable`, `host_RtlCaptureStackBackTrace`, `host_VirtualLock`, `host_VirtualUnlock`, `host_SetProcessWorkingSetSize`, `host_GetLargePageMinimum`, `host_GetEnvironmentStringsW`, `host_FreeEnvironmentStringsW`, `host_GetModuleFileNameA`, `host_GetModuleFileNameW`, `host_GetStartupInfoW`, `host_TerminateProcess`, `host_FlsAlloc`, `host_FlsFree`, `host_FlsGetValue`, `host_FlsSetValue`, `host_GetACP`, `host_GetOEMCP`, `host_GetStringTypeW`, `host_LCMapStringW`, `host_CompareStringW`, `host_GetUserDefaultLCID`, `host_GetSystemDefaultLangID`, `host_IsValidLocale`, `host_FormatMessageW`, `host_FormatMessageA`, `host_GetNativeSystemInfo`, `host_GetProductInfo`, `host_VerifyVersionInfoW`, `host_GetFileAttributesA`, `host_SetFileAttributesA`, `host_SetThreadPriority`, `host_SuspendThread`, `host_ResumeThread`, `host_UCRTBASE_Init`, `host_CRT_LoadDLLs`
- [ ] `runtime/src/win32_extra.cpp` (80): `host_CoInitializeEx`, `host_CoUninitialize`, `host_CoInitialize`, `host_SysAllocString`, `host_SysFreeString`, `host_SysStringLen`, `host_VariantInit`, `host_VariantClear`, `host_SafeArrayCreate`, `host_SafeArrayDestroy`, `host_BCryptOpenAlgorithmProvider`, `host_BCryptCloseAlgorithmProvider`, `host_BCryptGenRandom`, `host_BCryptCreateHash`, `host_BCryptHashData`, `host_BCryptFinishHash`, `host_BCryptDestroyHash`, `host_BCryptGenerateSymmetricKey`, `host_BCryptEncrypt`, `host_BCryptDecrypt`, `host_NCryptOpenStorageProvider`, `host_NCryptCloseStorageProvider`, `host_NCryptCreatePersistedKey`, `host_CertOpenStore`, `host_CertCloseStore`, `host_WinVerifyTrust`, `host_DeleteSecurityContext`, `host_FreeCredentialsHandle`, `host_ldap_init`, `host_ldap_sslinit`, `host_ldap_unbind`, `host_NormalizeString`, `host_GetProcessMemoryInfo`, `host_EnumProcessModules`, `host_GetModuleFileNameExW`, `host_MiniDumpWriteDump`, `host_StackWalk64`, `host_SymInitialize`, `host_Direct3DCreate9`, `host_D3DPERF_SetOptions`, `host_X3DAudioInitialize`, `host_X3DAudioCalculate`, `host_DWIN7Start`, `host_mono_get_root_domain`, `host_mono_thread_attach`, `host_SetupDiGetClassDevsW`, `host_SetupDiEnumDeviceInterfaces`, `host_SetupDiGetDeviceInterfaceDetailW`, `host_SetupDiDestroyDeviceInfoList`, `host_CallNtPowerInformation`, `host_ReportFault`, `host_GetFileVersionInfoSizeW`, `host_GetFileVersionInfoW`, `host_VerQueryValueW`, `host_timeGetTime`, `host_timeBeginPeriod`, `host_timeEndPeriod`, `host_PlaySoundW`, `host_waveOutOpen`, `host_ImmGetContext`, `host_ImmReleaseContext`, `host_ImmGetOpenStatus`, `host_ImmSetOpenStatus`, `host_DwmIsCompositionEnabled`, `host_DwmSetWindowAttribute`, `host_DwmGetWindowAttribute`, `host_WSARecvEx`, `host_TransmitFile`, `host_WinHttpOpen`, `host_WinHttpConnect`, `host_WinHttpOpenRequest`, `host_WinHttpSendRequest`, `host_WinHttpReceiveResponse`, `host_WinHttpCloseHandle`, `host_InternetOpenW`, `host_InternetConnectW`, `host_InternetOpenUrlW`, `host_HttpOpenRequestW`, `host_HttpSendRequestW`, `host_InternetCloseHandle`
- [ ] `runtime/src/d3d11_dispatch.cpp` (2): `rottr_d3d11_create_device`, `rottr_d3d11_create_device_and_swap_chain`
- [ ] `runtime/src/win32_user.cpp` (66): `host_SystemParametersInfoW`, `host_SystemParametersInfoA`, `host_SetCursorPos`, `host_SetCursor`, `host_ShowCursor`, `host_ClipCursor`, `host_GetKeyState`, `host_GetAsyncKeyState`, `host_GetKeyboardState`, `host_MapVirtualKeyW`, `host_MapVirtualKeyA`, `host_ToUnicode`, `host_GetKeyboardLayout`, `host_RegisterRawInputDevices`, `host_GetRawInputData`, `host_KillTimer`, `host_MsgWaitForMultipleObjects`, `host_SendMessageW`, `host_SendMessageA`, `host_SetWindowLongPtrW`, `host_SetWindowLongPtrA`, `host_GetWindowLongPtrW`, `host_GetWindowLongPtrA`, `host_AdjustWindowRect`, `host_ClientToScreen`, `host_ScreenToClient`, `host_SetForegroundWindow`, `host_GetForegroundWindow`, `host_IsIconic`, `host_IsZoomed`, `host_wsprintfW`, `host_wsprintfA`, `host_CharUpperW`, `host_CharLowerW`, `host_CharUpperA`, `host_CharLowerA`, `host_EnumDisplayMonitors`, `host_MonitorFromWindow`, `host_MonitorFromPoint`, `host_EnumDisplaySettingsW`, `host_EnumDisplaySettingsA`, `host_EnumDisplayDevicesW`, `host_EnumDisplayDevicesA`, `host_GetDpiForSystem`, `host_SetProcessDPIAware`, `host_ReleaseDC`, `host_GetDesktopWindow`, `host_CreateDIBSection`, `host_SelectObject`, `host_DeleteObject`, `host_GetDeviceGammaRamp`, `host_SetDeviceGammaRamp`, `host_GetOpenFileNameW`, `host_GetSaveFileNameW`, `host_ShellExecuteW`, `host_ShellExecuteA`, `host_PathFindOnPathW`, `host_PathIsDirectoryW`, `host_PathFileExistsW`, `host_PathAppendW`, `host_PathCombineW`, `host_PathStripPathW`, `host_PathRemoveFileSpecW`, `host_CloseThemeData`, `host_IsThemeActive`, `host_SetWindowTheme`
- [ ] `runtime/src/graphics/d3d11_host.cpp` (6): `host_D3D12CreateDevice`, `host_D3DPreprocess`, `host_D3DReflect`, `host_D3D11On12CreateDevice`, `host_DXGIGetDebugInterface1`, `host_D3DDisassemble`
- [ ] `runtime/src/win32_locale.cpp` (10): `host_GetUserDefaultUILanguage`, `host_GetSystemDefaultUILanguage`, `host_GetUserDefaultLangID`, `host_GetSystemDefaultLCID`, `host_GetStringTypeExW`, `host_GetStringTypeExA`, `host_GetThreadLocale`, `host_SetThreadLocale`, `host_SetThreadUILanguage`, `host_SetLocaleInfoW`
- [ ] `runtime/src/audio/dsound_host.cpp` (1): `ds_SetCooperativeLevel`
- [ ] `runtime/src/audio/xaudio_host.cpp` (2): `xa_StartEngine`, `xa_StopEngine`
- [ ] `runtime/src/audio/wasapi_host.cpp` (4): `host_MmDeviceIoControl`, `host_waveOutClose`, `host_waveOutWrite`, `host_waveOutSetVolume`
- [ ] `runtime/src/audio/audio.cpp` (1): `audio_get_underruns`
- [ ] `runtime/src/input/xinput_host.cpp` (1): `host_XInputEnable`
- [ ] `runtime/src/graphics/dxgi_behavior.cpp` (1): `dxgi_stub`

The scan misses longer placeholders. These are known extras:
- [ ] `xa_SubmitSourceBuffer`: queues no audio (K7.2)
- [ ] `host_GetFileInformationByHandle`: can report success without filling data (K3.1)
- [ ] DirectSound Lock: uses scratch memory not connected to playback (K7.2)
- [ ] `graphics/graphics.cpp`: TODO Vulkan setup, drawing and presentation (K1.5)
- [ ] `android_main.cpp` resize TODO and `audio/audio.cpp` underrun TODO (K1.4, K7.1)
- [ ] `win32_stubs.cpp`, `com_dispatch_stub.cpp`, `remill_intrinsics.cpp`: review by hand

### Appendix B. `host_` functions with no reference found beyond their definition

The `host_` prefix is omitted. `memcpy` and `memset` may not need to be Windows exports. A text search can miss macro-built references, so check before deleting.

- [ ] `runtime/src/win32_host.cpp` (40): `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `SetEnvironmentVariableW`, `GetModuleFileNameA`, `GetModuleFileNameW`, `GetStartupInfoW`, `TerminateProcess`, `FlsAlloc`, `FlsFree`, `FlsGetValue`, `FlsSetValue`, `GetACP`, `GetOEMCP`, `GetCPInfo`, `GetStringTypeW`, `LCMapStringW`, `CompareStringW`, `GetUserDefaultLCID`, `GetSystemDefaultLangID`, `EnumSystemLocalesW`, `IsValidLocale`, `IsValidCodePage`, `FormatMessageW`, `FormatMessageA`, `GetNativeSystemInfo`, `GetProductInfo`, `GetVersionExW`, `VerifyVersionInfoW`, `GetFileInformationByHandle`, `GetFinalPathNameByHandleW`, `GetFileAttributesA`, `SetFileAttributesA`, `SetThreadPriority`, `GetThreadId`, `SuspendThread`, `ResumeThread`, `UCRTBASE_Init`, `CRT_LoadDLLs`, `memcpy`, `memset`

### Appendix C. Functions defined more than once

The `rottr_d3d11_*` pairs may be separate `#if` branches, which is valid. Check before changing them.

- [ ] `host_IsProcessorFeaturePresent`: runtime/src/win32_system.cpp:216, runtime/src/win32_host.cpp:4233
- [ ] `host_CoInitializeEx`: runtime/src/win32_com.cpp:106, runtime/src/win32_extra.cpp:29
- [ ] `host_CoUninitialize`: runtime/src/win32_com.cpp:116, runtime/src/win32_extra.cpp:33
- [ ] `host_CoTaskMemAlloc`: runtime/src/win32_com.cpp:151, runtime/src/win32_extra.cpp:37
- [ ] `host_CoTaskMemFree`: runtime/src/win32_com.cpp:156, runtime/src/win32_extra.cpp:42
- [ ] `rottr_d3d11_create_device`: runtime/src/d3d11_dispatch.cpp:91, runtime/src/d3d11_dispatch.cpp:250
- [ ] `rottr_d3d11_create_device_and_swap_chain`: runtime/src/d3d11_dispatch.cpp:161, runtime/src/d3d11_dispatch.cpp:251
- [ ] `host_D3D12CreateDevice`: runtime/src/win32_extra.cpp:266, runtime/src/graphics/d3d11_host.cpp:349
- [ ] `host_waveOutOpen`: runtime/src/win32_extra.cpp:371, runtime/src/audio/wasapi_host.cpp:378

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
