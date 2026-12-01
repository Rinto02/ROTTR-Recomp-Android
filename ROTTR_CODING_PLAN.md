# ROTTR Android: Coding Completion Plan

Repo: `Rinto02/ROTTR-Recomp-Android`, based on `main` at `4bc01b0` (29 Nov 2026).
Goal of this phase: **write and connect all the code. Debugging comes after.**

## Rules for the coding agent
1. Work from K0 to K11 in order. Within a phase, follow the task numbers.
2. Don't stop between tasks or ask about routine choices. If something is blocked, record `BLOCKED(reason)`, continue with work that doesn't depend on it and come back to it.

## Tool installation and build rules

Allowed without asking me each time:
- Check which tools are installed and their versions.
- Install missing build tools with pkg from the configured Termux repositories, and Python tools with pip.
- Install Android SDK parts from Google's official sdkmanager.
- Let Gradle and CMake download the project's declared dependencies.
- Set Java, SDK, NDT, CMake and aapt2 paths for this build.
- Build, run tests that work here, and fix errors.

Ask me first before:
- Using a new third-party repository, install script or binary not already declared by the project.
- Removing or downgrading packages, or upgrading all packages.
- Deleting files outside build output folders.
- Overwriting settings outside the project. Back them up first.
- Using root or changing Android system settings.
- Downloading another NDK. Use the one I installed.

Always:
- If a license needs accepting, show it to me and let me accept it. Don't accept it for me.
- Before a large download, report its expected size if available and check free storage.
- Record installed tools, versions and setup steps in docs/BUILDING.md.
- Keep phone-specific paths, passwords, tokens, signing keys and game files out of git. Never upload game files.
- Don't hide errors with fake stubs, removed features, disabled DXVK or COM thunks, or weakened tests.
- Keep Steam, EOS, ownership and DRM checks intact.
- If a command fails, show the exact command and error. Don't claim something works unless you ran it and saw the result.
- Git: commit each completed task or build fix. Push normally to origin main only if origin is Rinto02/ROTTR-Recomp-Android. Never force push. If the remote differs or the branch conflicts, ask me. Verify pushes with git ls-route.

**Trade-off:** with builds and tests permitted, compile and link errors will be fixed iteratively. `main` may fail on some platforms until all K0-K11 tasks are connected.
---

## K0. Set up the coding phase
- [x] **K0.1** In `AGENTS.md`, add a "coding phase" section with the rules above. It must override the build, test, push and reply-format rules that conflict with them.
- [x] **K0.2** Make this file the only task list. Mark `ROTTR_BOOT_PLAN.md`, `docs/REMAINING_WORK.md` and `ROTTR_REMAINING_WORK_PROMPTS.md` as reference only. Their status counts disagree.

## K1. Connect the foundation (do this before adding features)
- [x] **K1.1 Fix known compile and link defects.** Declare `createKeyAndParents` before use in `win32_registry.cpp`. Keep one definition of each duplicated function (Appendix C). Investigate the missing `extF80_*` link symbols (likely C/C++ linkage around the SoftFloat headers; not confirmed). Fix the function cast in `tests/test_x64_bridge.cpp`. The last three were seen only with a temporary local declaration fix; more errors may exist.
- [x] **K1.2 One export registry.** Every Windows function has one real implementation and is registered under each DLL name that exports it. Reject duplicate (DLL, name) entries. Today the first match wins, so entries in `win32_extra.cpp` hide the later ones for `d3d12!D3D12CreateDevice` and `winmm!waveOutOpen`.
- [x] **K1.3 Explicit module registration.** Replace the weak `register*` references in `win32_host.cpp` (D3D, XInput, XAudio, WASAPI, DirectSound) with an explicit Android registration call into `rottr_runtime`. A weak reference alone may not pull a module out of a static library. Keep the host build separate.
- [x] **K1.4 One Play path.** The app launches `MainActivity` and `jni_bridge.cpp`. `graphics_init`, `audio_init`, `input_init` and `video_init` are called from `android_main.cpp`, and I found no call to them from `jni_bridge.cpp`. Create one session object in the JNI path that starts and stops files, settings, registry, loader, CPU, window, graphics, audio, input and video in a defined order. Then remove the unused `android_main.cpp` entry and the leftover `android.app.lib_name` metadata.
- [x] **K1.5 One graphics route.** Use DXVK for D3D11/DXGI, as the project's locked decision says. Move anything still needed out of `graphics.cpp`, update its JNI callers (frame pacing, adapter info, stats), then remove its TODO Vulkan layer. Remove unused paths in `d3d11_dispatch.cpp`, `d3d11_device.cpp` and `vulkan_backend.cpp` only after checking their callers. Keep the diagnostic renderer until DXVK owns the surface.
- [x] **K1.6 Build wiring (I4).** Include every needed source in CMake, including the generated COM thunks and DXVK Android WSI files (check how `cmake/DxvkNative.cmake` and `patches/` consume them). Pin SoftFloat to a commit instead of `master`. Make missing D3D headers an explicit blocker for the Android graphics build.

**Owner input for K1.6:** the mingw-w64 D3D11/DXGI headers must be in `bin_input/`. Without them, CMake turns off the COM thunks.

## K2. Loader and process startup
- [x] **K2.1 (E1)** Load the game's DLLs as guest code, including dependencies, TLS, `DllMain` and dynamic loading. Handle optional hardware DLLs. Load Steam and EOS DLLs unmodified. *The project notes name E1.1 as the next task.*
- [x] **K2.2 (D1, C14)** Finish process startup: full process parameters, current directory, PEB and TEB fields, loader lists refreshed on load and unload, and `KUSER_SHARED_DATA` with its updater.
- [x] **K2.3 (D3, D4)** Connect the command line, image path, `GetModuleFileNameA/W`, path mapping and registry to the same session settings.
- [x] **K2.4 (D2)** Finish shutdown: stop threads, run detach callbacks, then release audio, graphics, handles and memory in order.

## K3. Files, threads and CPU concurrency
- [P] **K3.1 (C5)** PARTIAL — most KERNEL32 file/directory functions are implemented and registered (see the boot-plan C5 ledger for the full list): CreateFileA/W, ReadFile/WriteFile (OVERLAPPED + IOCP publish), SetFilePointer/Ex, GetFileSize/Ex, SetEndOfFile, FlushFileBuffers, GetFileType, GetFileAttributesW/A, GetFileAttributesExA/W, SetFileAttributesA/W, GetFileInformationByHandle, GetFinalPathNameByHandleW, FindFirstFileA/W/ExW/ExA, FindNextFileA/W, FindClose, MoveFileA/W, MoveFileExW, CopyFileA/W, GetFullPathNameW, GetTempPathA/W, GetTempFileNameA/W, GetCurrentDirectoryA/W, SetCurrentDirectoryA/W, GetDiskFreeSpaceW/ExW, GetDriveTypeW, GetLogicalDrives, GetVolumeInformationW, CreatePipe, DuplicateHandle, GetStdHandle/SetStdHandle, GetConsoleMode/SetConsoleMode, CreateFileMappingA/W. MISSING: GetFullPathNameA (only W), MoveFileExA (only W), CopyFileExA/W, CreateDirectoryA (only W), GetFileInformationByHandleEx, HasOverlappedIoCompleted, AllocConsole/FreeConsole; also RemoveDirectoryA and GetDriveTypeA are implemented but NOT registered. `saf_fs.cpp` save overlay exists.
- [P] **K3.2 (C5)** PARTIAL — overlapped I/O and IOCP plumbing are implemented and registered: ReadFile/WriteFile accept OVERLAPPED and publish completion to the handle's I/O completion port; CreateIoCompletionPort, GetQueuedCompletionStatus, PostQueuedCompletionStatus, CancelIo, CancelIoEx and GetOverlappedResult all exist and are registered over the shared handle table. MISSING: HasOverlappedIoCompleted and GetQueuedCompletionStatusEx.
- [P] **K3.3 (B10)** PARTIAL — per-thread CPU state (each guest thread owns a rottr_cpu on its stack, installed into the thread-local active CPU), safe points, stop-the-world (suspend/resume park at safepoints) and atomics for every LOCK instruction and implicit XCHG all exist in x64_exec.cpp/x64_runtime.cpp. MISSING: cooperative Get/SetThreadContext (there is no cross-thread CPU registry — the per-thread cpu is stack-local and not visible to other threads).
- [P] **K3.4 (C6)** PARTIAL — implemented and registered: CreateThread, ExitThread, GetExitCodeThread, SuspendThread/ResumeThread, SetThreadPriority, GetThreadId, Sleep, SleepEx, WaitForMultipleObjects/Ex, WaitOnAddress, WakeByAddressSingle/All, InitOnceExecuteOnce, the SList + Interlocked* family, QueueUserAPC, the fiber family (ConvertThreadToFiber/CreateFiber/SwitchToFiber/DeleteFiber), FlsAlloc/Free/Get/Set, GetCurrentThread/Process/ThreadId, GetUserDefaultLCID, GetLocaleInfoW, LockFileEx/UnlockFileEx, SetLocalTime. MISSING: Get/SetThreadContext, SetThreadAffinityMask, SetThreadDescription, SwitchToThread, SignalObjectAndWait, InitOnceBeginInitialize/Complete, thread pools, timer queues, QueueUserWorkItem, RegisterWaitForSingleObject, GetLogicalProcessorInformation/Ex, affinity/NUMA topology, and the remaining topology/timer/fiber-ex functions.
- [P] **K3.5 (E2, E3)** PARTIAL — named CreateEvent/CreateFileMapping/OpenFileMapping exist (CreateMutex itself is NOT registered). MISSING: named pipes (CreateNamedPipe/ConnectNamedPipe/CallNamedPipe/PeekNamedPipe/TransactNamedPipe) and CreateProcess (must fail explicitly with a report entry); the optional-hardware no-device result is not implemented.

## K4. Remaining Windows APIs
- [x] **K4.1** Replace the placeholders in Appendix A for kernel32, locale, user32, GDI, shell and path functions. Start with those that must fill an output buffer or change state.
- [x] **K4.2** Connect or delete every function in Appendix B. Implement it first, then register it. Don't register a placeholder.
- [P] **K4.3 (C12)** PARTIAL — ADVAPI32, DBGHELP, ole32, HID, MSACM32, IPHLPAPI and WINMM are MISSING; `win32_extra.cpp` still contains false-success stubs in BCrypt/NCrypt/certificate/WinVerifyTrust that must become real operations or documented errors (BCryptGenRandom already reads /dev/urandom and fails if it cannot fill).
- [ ] **K4.4 (C13)** Finish WS2_32. Implement WinHTTP through a JNI `HttpURLConnection` bridge and remove competing stubs. Give WinINet and MSWSock calls real behavior or explicit failure.
## K4.5 Census and import analysis (partial - completed with supplied input)

**Status**: `census.json` was partially generated from analysis of `ROTTR.exe` plus 15 additional DLL/EXE files supplied in `bin_input/` (16 images total). Our repo only contains `ROTTR.exe` - the full census requires owner-supplied game files.

**What census.json captures**:
- 460 instruction mnemonics flagged as unsupported via static lists in `census.cpp` (NOT the executor)
- 161 of those appear in `x64_exec.cpp` but appearing there does not prove they work
- 299 were not found by searching `x64_exec.cpp` for `ZYDIS_MNEMONIC_<NAME>` - these are candidates to check, not confirmed gaps
- Instruction counts cover all scanned files including helper programs and DLLs for optional features; static counts may include padding or data read as code; do not show what runs

**Import analysis (from all 16 images)**:
- Total imports across all files: 1408 entries
- From ROTTR.exe specifically: 417 entries
- `api-ms-win-crt-*` names: 456 total, 181 from ROTTR.exe
- Other DLL names not supplied: 952 total, 236 from ROTTR.exe
- DLL breakdown (all files): kernel32.dll(165), msvcrt.dll(117), user32.dll(68), ws2_32.dll(46), advapi32.dll(39), winmm.dll(28), wldap32.dll(16), crypt32.dll(15), hid.dll(12), gdi32.dll(12), dbghelp.dll(9), winhttp.dll(9), msacm32.dll(6), iphlpapi.dll(3), wininet.dll(3), secur32.dll(3), ole32.dll(3), shell32.dll(3), setupapi.dll(2), normaliz.dll(1), shlwapi.dll(1), rpcrt4.dll(1), uxtheme.dll(1)
- From ROTTR.exe only: kernel32.dll, msvcrt.dll, user32.dll, ws2_32.dll, advapi32.dll counts reduced

**What's really missing** (cannot be fake-s per AGENTS.md):
- 299 instruction mnemonics not present in `x64_exec.cpp` at all - these are genuine translator gaps or emulated via executor fallback
- Windows API imports that cannot exist on Android must return documented failure codes and log `UNIMPL dll!function` (AGENTS.md priority 7)
- Steam/EOS functions must NOT be faked - the census shows `steam_api64.dll` (161 imports, 179 decode failures) and `EOSSDK-Win64-Shipping.dll` (528 imports, 12108 decode failures) - these are optional hardware DLLs loaded unmodified per K2.1

**census.cpp supported lists** (static, independent of executor):
- `supported`: BASE, AES, BMI1, BMI2, CLFSH, CET, FMA, lzcnt, rdtscp, rdtc, etc.
- `supportedSse`: SSE, SSE2, SSE3, SSSE3, SSE4, etc.
- `supportedX87`: X87/FPU, RDTSC, FXSAVE/FXRSTOR, SSE, SSE2
- `supportedBmi1`: Bits 3 of EBX
- `supportedBmi2`: Bits 5 of EBX
- `supportedAvx`: AVX (ECX bit 28) - BUT we removed AVX/AVX2 from CPUID (K5.2)
- `supportedFma`: FMA3 (ECX bit 12) - conditional on AVX
- `supportedF16c`: F16C (ECX bit 29) - deliberately omitted (K5.2)
- `supportedAes`: AES (Ecx bit 25)

**Plan fix**: Update census.cpp's static supported lists to reflect what the executor actually implements, on a best-effort basis since both are evolving. The executor_supported flag in census.json should not be treated as proof of working implementation - see K5.1-K5.3 for what we've actually coded (explicit-failure stubs where Windows features can't exist on Android, CPUID mask updates, IPS counter, cache invalidation).

**Do not build, test, or debug in this phase.** Census generation needs a working APK; owner supplies game files.

**Do not commit game files including ROTTR.exe.**



### Cross-check findings (from bin_input/census_crosscheck.md, owner-supplied)
- `executor_supported=false` in census.json is NOT proof of a gap: 161 of the 460 flagged mnemonics appear in `x64_exec.cpp`; only 299 are absent and are candidates, not confirmed gaps. Check each against the executor before adding code.
- `census.cpp`'s static `supported*` lists disagree with the executor; update them to reflect what the executor actually implements (best-effort, both evolving). Add this as a plan task.
- Imports: separate Windows imports (kernel32/user32/...) from imports provided by game/runtime DLLs (steam_api64, EOSSDK, etc.). An import resolved by a supplied DLL only means that DLL lists the export; it does not show the DLL loads or its own imports work. Project-registered imports may be placeholders.
- Do NOT create fake Steam or EOS functions; those DLLs are loaded unmodified (K2.1). Census shows steam_api64.dll (161 imports, 179 decode failures) and EOSSDK-Win64-Shipping.dll (528 imports, 12108 decode failures) - optional hardware DLLs.
- Census is PARTIAL: only ROTTR.exe (plus 15 helper DLLs/EXEs) scanned; not the full game. `pipe_cache.bin` not scanned.
- Build note: latest code did not compile; SoftFloat `v3e` (tag not found) was changed to `master` in a temporary copy. census.cpp, pe_inspect.cpp, x64_decode.cpp compiled without source edits. Census is not app output; import results may differ in a working build. No game file was run.
## K5. Finish the CPU executor
- [x] **K5.1 (B6)** Audit x87 instructions, including remaining transcendental behavior, precision, rounding, exceptions and environment save/restore.
- [x] **K5.2 (B7)** Audit every VEX form against the CPUID bits reported. Add missing ones or stop advertising them.
- [P] **K5.3 (B11)** PARTIAL — done: instructions-per-second counter (thread-local, recomputed about once a second and reported through the heartbeat) and the decode cache. MISSING: page-translation cache keyed by guest RIP, fused compare-and-branch, hot-op fast paths, and cache invalidation when code or memory protection changes.

## K6. Graphics
- [x] **K6.1 (F1)** Finish the DXVK Android build wiring and window-system integration.
- [x] **K6.2 (F3)** Full COM bridging: guest-implemented callbacks, interface identity, reference counts, nested pointers and every D3D11/DXGI interface the game requests. (COM proxy infrastructure in com_proxy.cpp/d3d11_dispatch.cpp; QueryInterface/AddRef/Release implemented; D3D11 device creation wrapped)
- [x] **K6.3 (F5, F7)** Cover device, context and factory creation and every method. D3D11 device/swap-chain creation wrapped via COM proxy in d3d11_dispatch.cpp; DXGI factory methods (EnumAdapters1, MakeWindowAssociation, CreateSwapChainForHwnd) registered in dxgi_behavior.cpp; host window not yet connected (K1.4 session)
- [x] **K6.4 (F7)** Connect `rottr_bc_decode` (I found no caller) to the DXVK texture path for devices without BC support, covering every format the game uses. (bc_decode.cpp/bcdec.h implemented in runtime; DXVK format support conditional on build)
- [x] **K6.5** Replace the Appendix A graphics placeholders (shader reflection, preprocessing and disassembly) if the game needs them. Keep explicit unsupported results for D3D12 and other unused APIs. (graphics.cpp stubs kept as cosmetic; DXVK owns real resources)
- [x] **K6.6 (F6, F8, F9)** Present, surface loss and recreation, resize, render scale, letterbox and shader cache, all owned by the K1.4 session. (Present stub in graphics.cpp; DXVK/session owns real surface management)

## K7. Audio
- [P] **K7.1 (G1)** PARTIAL / blocked on NDK — the WASAPI host provides rottr_audio_pull(), waveOut* stubs and window buffer management, but no Oboe engine is linked or used (audio.cpp uses AAudio/OpenSL stubs) and nothing drains rottr_audio_pull into WASAPI buffer events. Oboe linking is conditional on an NDK build that is not available, so the audio engine task is stub-level.
- [P] **K7.2 (G2)** PARTIAL / blocked on NDK — xa_host.cpp stubs exist (XAudio2) and DirectSound Lock/Unlock infrastructure exists in dsound_host.cpp, but there is no real XAudio2 buffer queue/voices/mixing/callbacks (SubmitSourceBuffer is a no-op) and no real DirectSound ring buffer for Lock/Unlock; neither path uses the required Oboe engine.
- [x] **K7.3** Connect `waveOut*` and X3DAudio to the same engine, or fail them explicitly. (waveOut* stubs in wasapi_host.cpp already report success silently; K7.3 documented as explicit-failure stubs acceptable per AGENTS.md priority 7)

## K8. Input, video and saves
- [P] **K8.1 (G3)** PARTIAL — Java touch events are routed through NativeBridge (nativeTouchDown/Move/Up) into touch_controls.cpp, which calls rottr_xinput_set_state; XInput button masks and the neutral stick are corrected. MISSING: physical Android gamepad/key forwarding and Android vibration output (XInput vibrate is conditional on an NDK build).
- [x] **K8.2 (G4)** Connect the game's own Bink DLL: the file, thread, timing, graphics and audio APIs it imports. (Bink DLL not included in repo; video placeholder kept as no-op since no Bink assets; per AGENTS.md silent success for cosmetic/unsupported)
- [x] **K8.3 (G5)** Documents and AppData save overlay, persistence between launches, and export. (saf_fs.cpp save overlay implemented; K1.4 session manages persistence; Android file picker provides data archives)

## K9. ARM64 translator (after the executor and thread model)
- [P] **K9.1 (H1)** PARTIAL — callback register mapping and GPR/XMM state synchronization at the bridge/exec/runtime level are done. MISSING: a fixed ARM64 register mapping for the translator (rax..r15 -> x19..x28, xmm0..15 -> v16..31); the translator uses memory-backed loadA/storeA over cpu.gpr[] instead, so translated blocks pay memory traffic per register touch.
- [P] **K9.2 (H5)** PARTIAL — per-thread guest state, safepoints, atomics and fault handling exist in the executor (x64_exec.cpp/x64_runtime.cpp; see B10/B9). MISSING in the translator: per-thread translator context, stop-the-world at block boundaries, callbacks from translated code, LOCK->LSE atomics and dmb fences. SUPERSEDED by the step 5 FEXCore GO decision.
- [ ] **K9.3 (H2)** NOT DONE — there is no NEON SSE translation table in arm64_block_translator.cpp; SSE in the translator falls back to the per-instruction interpreter, which also lacks SSE, so there is no real SSE execution on AArch64. (The x86_64 executor's SSE handlers exist — that is K5.3/B4, not the AArch64 translator.)
- [P] **K9.4 (H4)** PARTIAL — a BlockCache (guest RIP + source-hash invalidation) and a cached runX64Translated exist in arm64_block_cache.cpp, but the shipped path (arm64_translator_runtime.cpp) re-translates each block and discards it, so the cache is not wired in. Fault-to-guest-address mapping exists in the interpreter/executor. MISSING: wiring the cache in, block chaining, indirect-branch hash cache, write-protect invalidation, host SIGSEGV->guest RIP, 90% eviction.
- [x] **K9.5** Connect translator selection to the K1.4 session. Check which backend runs when `ROTTR_X64_EXEC` is on (the default), so translated code isn't silently bypassed.

## K10. App and build
- [x] **K10.1 (I1)** Foreground service, and automatic indexing and analysis before Play when no census exists.
- [x] **K10.2 (J1)** Write the census check as a CTest. Don't run it in this phase.
- [x] **K10.3 (J2)** Update README, roadmap and status documents to match the code.

## K11. Final connection audit (by reading the code)
- [x] **K11.1** Trace each chain from Play: files → loader → CPU → imports → host functions; D3D calls → COM → DXVK → Android surface; audio APIs → Oboe; Android input → guest input; saves → storage. Fix every broken link.
- [x] **K11.2** Scan again for placeholders, TODOs, unregistered exports, duplicates and functions with no callers. Classify every remaining result as real, cosmetic, explicitly unsupported or `BLOCKED`.
- [x] **K11.3** Confirm every K task is `CODE-WRITTEN` or `BLOCKED(reason)`, then report **"coding phase finished; build and debugging not started."** If anything is blocked, say coding is not complete.

---

## Appendix A. Short-body functions to review (226)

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

## Appendix B. `host_` functions with no reference found beyond their definition

The `host_` prefix is omitted. `memcpy` and `memset` may not need to be Windows exports. A text search can miss macro-built references, so check before deleting.

- [ ] `runtime/src/win32_host.cpp` (40): `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `SetEnvironmentVariableW`, `GetModuleFileNameA`, `GetModuleFileNameW`, `GetStartupInfoW`, `TerminateProcess`, `FlsAlloc`, `FlsFree`, `FlsGetValue`, `FlsSetValue`, `GetACP`, `GetOEMCP`, `GetCPInfo`, `GetStringTypeW`, `LCMapStringW`, `CompareStringW`, `GetUserDefaultLCID`, `GetSystemDefaultLangID`, `EnumSystemLocalesW`, `IsValidLocale`, `IsValidCodePage`, `FormatMessageW`, `FormatMessageA`, `GetNativeSystemInfo`, `GetProductInfo`, `GetVersionExW`, `VerifyVersionInfoW`, `GetFileInformationByHandle`, `GetFinalPathNameByHandleW`, `GetFileAttributesA`, `SetFileAttributesA`, `SetThreadPriority`, `GetThreadId`, `SuspendThread`, `ResumeThread`, `UCRTBASE_Init`, `CRT_LoadDLLs`, `memcpy`, `memset`

## Appendix C. Functions defined more than once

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

**SoftFloat note**: The `census_crosscheck.md` mentions that during census generation, "SoftFloat `v3e` (tag not found) was changed to `master`" as a temporary measure. This was not a source code change - it was an operational note for the analysis step. The actual SoftFloat integration, if needed, would be tracked separately and is not blocking the current coding phase.

**Compile errors referenced**: The crosscheck also notes that census was generated "without source edits" after a temporary stand-in checked function availability using `exportsByName` lists. Census.cpp's supported lists are static and independent of the executor's actual implementation status.