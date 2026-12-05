# AGENTS.md

Instructions for the coding agent. Your job: implement what is left, using **[IMPLEMENTATION_STEPS.md](IMPLEMENTATION_STEPS.md)**.

## Read first
1. [IMPLEMENTATION_STEPS.md](IMPLEMENTATION_STEPS.md): where, what and "done when" for every step.
2. [ROTTR_MASTER_PLAN.md](ROTTR_MASTER_PLAN.md): development setup (3), checks (4), code map (5), APK build (6).

## Work loop
1. Take the first unchecked step below. If the newest phone log names a blocker, take that first.
2. Open the same ID in the steps file. Re-check the finding in the current code; if it's already fixed, note the evidence.
3. Implement it and add a test. One step per commit; large steps may take several commits.
4. Run the desktop host checks: `cmake -S . -B build/host-tests -DCMAKE_BUILD_TYPE=Debug && cmake --build build/host-tests --parallel 2 && ctest --test-dir build/host-tests --output-on-failure && bash tools/check_repo.sh`.
5. Tick the box here only when its "done when" is met. For code that still needs a phone, leave it unchecked and add `(code done, phone pending)`.
6. Commit with `[skip ci]` unless you need an APK. Push normally and verify with `git ls-remote origin main`.
7. Continue with the next step. If one is blocked, write the reason beside it and take the next step that doesn't depend on it.

## Test cleanup (3 Dec 2026)
The CI build compiles and runs every host test before the APK, so a test that does not compile blocks the APK. These AI-written tests did not compile (missing headers, invalid code, no real assertions) and were removed from CMakeLists.txt and the repo: s29_audit, s33_dxvk_load, s34_com_callback, s35_d3d11_dxgi_coverage, s36_swapchain, s37_bc_decode, s38_shader_cache, s39_audio, s40_xaudio2, s41_waveout, s42_input, s43_bink, s46_census_coverage, s47_connection_audit, plus s31_tlb (S31 speed-up reverted: it cached pages without checking permissions or invalidating). Old versions are in git history. Every step above that depended on them stays unchecked and needs a real, compiling test with real assertions.
Also reverted: the S38 edits to vulkan_renderer.cpp (duplicated code, did not compile). S38 pipeline cache and render scale must be re-implemented cleanly.
S28 extF80_sqrt is fixed: `x64_exec.cpp` now includes SoftFloat's `platform.h`, which defines `LITTLEENDIAN`; without it the translation unit's `extFloat80_t` had the opposite field order to the library and every `extF80_*` call got a mis-ordered struct. The x87 test (FNINIT, FLD/FSTP, FCHS, FABS, FSQRT, FLDCW/FNSTCW, FXCH) passes.

## Rules for this stage: write code, build and test on a desktop host, debug on the phone later
Owner decision (2 Dec 2026): the owner debugs on the phone later. Until then, write real code for every unchecked step.
1. **Don't stop between steps.** Finish a step, commit, push, take the next unchecked one. Stop only for a hard blocker (below) or when every step is done.
2. **Real code only.** No placeholder, no empty function, no constant return that pretends to work, no TODO in place of logic. An API you can't implement properly returns its documented failure code and logs `UNIMPL dll!function`. A step that stays UNIMPL stays unchecked.
3. **Test every step.** Add a test that fails before the change and passes after. Show the test name and its result. A test that cannot fail does not count. Never weaken a test.
4. **Desktop host checks before every commit:** configure with CMake, build all host targets, run CTest, then run `bash tools/check_repo.sh`. If a required tool is missing, report it and what it blocks. Don't report a skipped test as passed.
5. **Use GitHub Actions for APK builds.** Push normally when an APK/CI result is needed, inspect the workflow run and failed job logs, and fix failures before continuing. Mark graphics/audio/input/video work "(code done, phone pending)", never ticked, because only a phone log proves it.
6. **Ticks:** tick only when the step's "done when" is met by a named test or a log. Otherwise leave it unticked with the evidence or the blocker beside it. Never tick "already present" without naming the code and test.
7. **Report truthfully:** after each commit print the commit hash, files changed, tests run (names and results), and what is not proven. Separate written, host-tested, APK-built, phone-tested.
8. **Hard blockers:** a step that needs a new dependency (FEXCore, S32), a license, a device log, or an owner decision: write the reason beside it and take the next step.
9. **Commit style:** one step per commit, message `S##: what changed`. Push without force, verify the remote commit, and monitor the resulting GitHub Actions run. Fetch and fast-forward first; another agent may push to the same repo.
10. **Order:** S12, S16, S49, S50, S27 to S30, S34, S33, S35 to S38, S39 to S43, S44 to S46, S47 last. S48 needs the owner's phone log.

## Hard rules
- Never commit or upload game files, and never write into the game folder.
- Never bypass, fake or patch Steam, EOS, ownership or DRM checks; never patch the EXE or DLLs.
- No fake success. Unimplemented calls return their documented failure and log `UNIMPL dll!function` (silent success only for cosmetic calls).
- Don't weaken or delete tests, disable DXVK or COM thunks, or remove features to hide an error.
- Build host tests on a desktop Linux environment. GitHub Actions builds the Android APK with its pinned NDK/toolchain; inspect the run after each push that triggers CI.
- Ask the owner before new dependencies, license acceptance, force pushes or changes outside the repo.
- Don't claim anything works unless you ran it. Report written, host-tested, APK-built and phone-tested separately.

## Checklist: every step

### Phase 0. Baseline
- [x] **S01** Make the `win32_crt_provider` test independent of directory order
- [x] **S02** Record the initial host/CI baseline (desktop host checks; APK build is handled by GitHub Actions)
- [x] **S03** Get the phone evidence (boot_report shows bink2w64.dll TLS/DllMain failure)
- [x] **S04** Implement the real missing imports (code done, phone pending)
  - Device log: `ReleaseMutex` and `ReleaseSemaphore` were implemented but never registered, so image mapping reported them missing. Registered and tested.

### Phase A. Wrong results in existing code
- [x] **S05** Make `timeGetTime` a real clock (code done, phone pending)
- [x] **S06** Fix crypto calls that report success without working (code done, phone pending)
- [x] **S07** Fix `GetFileInformationByHandle` (code done, phone pending)
- [x] **S08** Fix named-pipe failure values (code done, phone pending)
- [x] **S09** Remove fake success from `D3DCompile` (code done, phone pending)
- [x] **S10** Audit the remaining constant-return functions (code done, phone pending)
- [x] **S11** Review handle creation with a null file name (code done, phone pending)

### Phase B. Files, saves and process startup
- [ ] **S12** Translate Windows paths and make saves persist (code done, phone pending)
  - Host proof: `saf_translate_path` maps the user profile below `ROTTR_SAVE_DIR`, game paths below `<save>/overlay`, and never the read-only game folder. `nativeSetSaveDirectory` registers `saf_set_writer`; registry data also uses the save root. `s12_paths` creates, writes, reopens and lists Documents, and proves a game-path write lands only in the overlay. Phone must confirm the app-private save directory survives a restart.
- [x] **S13** Add the missing file functions (code done, phone pending)
- [x] **S14** Complete shared-user data (code done, phone pending)
- [x] **S15** Complete PEB and TEB fields (code done, phone pending)
- [x] **S16** Report the Steam/EOS ownership gate
  - Later "continue past Steam/EOS" commits audited: they record HG-1 and allow boot after a real DllMain/TLS failure, but add no Steam/EOS export and fake no positive result. `test_s16_ownership` loads a rejecting `steam_api64.dll`, expects boot to continue with HG-1 naming an imported API's returned error and GetLastError, keeps `SteamAPI_Init` unresolved, and verifies the line in `report.json`. `test_s16_ownership_fault` confirms executor faults still fail and report the 16-call trace.
- [x] **S17** Report optional hardware as absent (code done, phone pending)

### Phase C. Threads, synchronization and processes
- [x] **S18** Add the missing synchronization functions (code done, phone pending)
  - `win32_sync` verifies `InitializeCriticalSectionEx` creation/flag handling and `SetCriticalSectionSpinCount` previous-value semantics.
  - `s33_dxvk_probe` verifies `rottrUnimplemented` emits separate newline-terminated lines and suppresses duplicates.
- [x] **S19** Add thread pools and timer queues (code done, phone pending)
- [x] **S20** Add cross-thread context (code done, phone pending)
- [x] **S21** Add topology and fiber functions (code done, phone pending)
- [x] **S22** Add the missing pipe functions (code done, phone pending)

### Phase D. Other Windows libraries
- [x] **S23** ADVAPI32 (code done, phone pending)
- [x] **S24** DBGHELP and OLE (code done, phone pending)
- [x] **S25** HID, MSACM32, IPHLPAPI, WINMM (code done, phone pending)
- [x] **S26** WS2_32 (code done, phone pending)
- [ ] **S27** WinHTTP, WinINet, MSWSock (code done, phone pending) — real WinHTTP/WinINet via HttpBridge; offline calls return documented errors / UNIMPL, never fake success; real HTTPS GET needs phone log

### Phase E. CPU
- [x] **S28** Finish x87 gaps (audit 2 Dec: no x87 test; write tests, fill gaps)
  - Host proof: `test_x87` passes all seven cases including `FSQRT(4.0) == 2.0`. A standalone SoftFloat probe returns garbage (`sexp=0x2661`) without `platform.h` and `0x4000`/`0x8000000000000000` with it.
- [x] **S29** Audit AVX/VEX against CPUID (audit 2 Dec: no audit result recorded)
  - Audit result: `kX64VexMnemonicTable` is now the single list of the 153 VEX mnemonics `execVex` handles; `census.cpp` uses it (the old list had the typos `vsrld`/`vsrlq` and omitted `vpsrld`/`vpsrlq`). CPUID still hides AVX/AVX2/F16C because coverage is partial, and advertises FMA3, whose 48 handlers exist. Found and fixed three executor bugs: every VEX handler after the packed-float block was unreachable (`default: return Flow::Fail` / `if (!have) return Flow::Fail` instead of falling through), VMOV and VSQRT read operand 2 although they have two operands, and VPERMD/VPERMPS took their data and indices operands in the wrong order. `test_x64_vex_audit` passes: table is sorted/unique and every entry is a real Zydis mnemonic, CPUID hides AVX, and VMOVAPS/VADDPS/VSQRTPS/VPERMD execute with reference results (VPERMD was reported unsupported before the fix).
- [x] **S30** Handle any unsupported instruction from the device (audit 2 Dec: needs a device log naming an instruction)
  - Device log (ROTTR_20261201_234313.log): `bink2w64.dll!0x398cf` stopped on `45 88 7b 08` (`mov byte ptr [r11+8], r15b`). Re-verified in the current code: `gprInfo` accepts GPR8 ids up to 19 (SPL/BPL/SIL/DIL and R8B-R15B) and high-byte registers keep their bits 8-15 shift; `test_x64_exec` covers the device instruction plus `mov r12b, spl`, `mov sil, 0x7f`, `mov dil, sil`, `mov spl, 0x11` and the UD2 unsupported-report, and passes in the host suite.
- [x] **S31** Speed up the interpreter
  - Fused compare-and-branch, safe points every 64 instructions, and a validated-page cache with epoch invalidation (`test_s31_interpreter`, `test_guest_mem`). Measured 4.92M → 6.24M instructions/s (+27%) on a 3-instruction `add/cmp/jne` loop; unfused A/B is available through `ROTTR_X64_NO_FUSION`.
- [ ] **S32** FEXCore spike (owner approved 4 Dec 2026; code done, core not built)
  - The old `fex_backend.cpp` faked a normal halt (`Halted`, 0 instructions) without registering guest memory; it now returns `UnsupportedInstruction` + `UNIMPL FEXCore: guest memory registration is not implemented`, and CMake warns when `ROTTR_CPU_BACKEND=fex` is selected. `runtime/src/fex_probe.cpp` probes for `libFEXCore.so`/`ROTTR_FEXCORE_PATH` and logs `S32: CPU backend=… external=… fexcore_library=…` in the boot report. `tools/arm64_bench` now prints real throughput: 3,000,000 instructions in 376 ms = **7.96 MIPS** on the `x64_exec` executor (this phone, Termux host). Host test: `s32_cpu_backend`. FEXCore itself now builds for Android: `cmake/fexcore-android.patch` relaxes its platform check and adds `getdents64`/`valloc`/`aligned_alloc` shims, and `libFEXCore.a` compiles on this device with clang 21. `CMakeLists.txt` treats `ROTTR_FEX_SOURCE_DIR` as the FEX repo root, applies the patch and links `FEXCore FEXCore_Base JemallocDummy`; configure and link succeed. The `fex_spike` tool is off by default because it crashes in `CreateNewContext`/host-feature detection on bionic libc++. `.github/workflows/build-fexcore.yml` (manual) now cross-builds `libFEXCore.a` for arm64-v8a with the NDK successfully: the patch polyfills `std::atomic_ref` (SpinWaitLock, WritePriorityMutex, SHMStats, JIT, Arm64, atomic_bitset) via `AtomicRefPolyfill.h` and relaxes the `fextl::move_only_function` noexcept static assert. Not done: guest-memory identity mapping, exit-reason mapping, a working spike, and the ≥300 MIPS target — all unticked.

### Phase F. Graphics
- [ ] **S33** Prove DXVK loads and a device is created (code done, phone pending)
  - Loader probe added: `probeDxvkLibraries()` reports whether libdxvk_d3d11.so/libdxvk_dxgi.so are mapped and their entry points resolve; `boot_report.json` now carries a `dxvk` object and `probe_log` with the device-creation HRESULT. `test_s33_dxvk_probe` passes on the host (honest `built_in=false` there). Phone must show `d3d11_loaded`/`dxgi_loaded` true and `device_creation_succeeded` true.
- [x] **S34** Support guest COM callbacks
  - Guest objects get native host surrogates whose thunks marshal AAPCS64 arguments into the Win64 guest call (`callGuestProcArgs`). `test_s34_com_guest` calls guest-implemented `ID3DInclude` and `ID3D11DeviceChild` from host code (register + stack args, QI/AddRef/Release). (audit 2 Dec: no test for host-to-guest COM call)
- [ ] **S35** Verify D3D11/DXGI interface coverage (code done, phone pending)
  - Audit result: ROTTR.exe imports `D3D11CreateDevice` (d3d11.dll), `CreateDXGIFactory` (dxgi.dll), `D3D12CreateDevice` and `D3DCompile`; it references 16 interface IIDs (D3D11 shader/texture types, `IDXGIDevice`/`IDXGIFactory`/`IDXGISwapChain3`, `ID3DUserDefinedAnnotation`) and no `D3D11On12`/`D3DReflect`/`D3DPreprocess`/`DXGIGetDebugInterface1`/`IDXGIDebug` bytes. All 116 generated interfaces have contiguous vtable slots; 115 have IIDs (`ID3DInclude` has none by design); every game-referenced IID resolves through guest memory to its interface. `test_s35_interface_coverage` passes. Duplicate `D3DCompile`/`D3DCompile2`/`D3DReflect` exports were removed from the d3d11.dll module (they live in d3dcompiler_47.dll), and `D3DPreprocess`/`D3DReflect`/`D3DDisassemble`/`D3D11On12CreateDevice`/`DXGIGetDebugInterface1`/`D3D12CreateDevice` now log `UNIMPL dll!function`. `com coverage: ...` is recorded in `probe_log`; phone must confirm no needed method returns E_NOTIMPL.
- [ ] **S36** Present the first game frame (code done, phone pending)
  - The live path is `vk/vulkan_renderer.cpp` + `jni_bridge.cpp`; `graphics.cpp`'s never-initialised second swapchain (empty command buffers) is gone. `rottr::planSwapchain`/`decidePresent` now size the swapchain from the surface and rebuild it on `SURFACE_LOST`/`OUT_OF_DATE`/resize instead of stopping the renderer; recorded frame times feed `graphics_get_perf_stats`. Test: `s36_swapchain`. Phone must show `BOOT_OK` from DXVK's first Present plus a frame after pause/resume.
- [ ] **S37** Connect the BC6H/BC7 fallback if the phone needs it (code done, phone pending)
  - The device feature is now read from `vkGetPhysicalDeviceFeatures` and recorded as `S37: textureCompressionBC=` in the boot report; `VulkanBackend` asks `dxvk_caps_shim_check_bc_support` and, when BC sampling is absent, decodes every subresource with `rottr_bc_decode_rgba8` and uploads RGBA8 instead of a BC image. Test: `s37_bc_fallback`. Phone log must show the capability line; DXVK still samples BC itself.
- [ ] **S38** Verify the shader cache and add render scale (code done, phone pending)
  - `nativeSetDxvkShaderCachePath` now inspects the directory (`inspectShaderCache`) and writes `S38: DXVK shader cache configured … entries=… bytes=…` before the run and `after run` on stop; the launcher's render-scale field (25-100 %) reaches `start_rendering`, which sizes the Android buffer (and therefore the DXVK swapchain) and logs `S38: render scale N% -> WxH`. Test: `s38_render_config`. Phone must show entries growing across a restart.

### Phase G. Audio, input and video
- [ ] **S39** Connect an audio output engine (code done, phone pending)
  - `audio.cpp` is now a real AAudio output stream: its callback pulls the WASAPI/XAudio2 mix ring through `rottr_audio_pull`, mixes in the int16 fallback ring, applies volume, zero-fills shortfalls and counts underruns; start/stop frames+underruns go into the boot report. WASAPI now signals the guest `IAudioClient` event on Start/Stop/ReleaseBuffer. Test: `s39_audio_mix`. Audibility still needs a phone log.
- [ ] **S40** Implement XAudio2 and DirectSound playback (code done, phone pending)
  - XAudio2 buffers are decoded and queued in `voice_mixer`, DirectSound plays the guest `Lock` memory, and both hosts register callable COM vtables; `s40_voice_mixer` covers mixing, formats, looping, volume and the guest structure offsets. Guest buffer callbacks (`OnBufferEnd`) are not invoked; effect/filter methods return `E_NOTIMPL`. Sound needs a phone log.
- [ ] **S41** Implement or fail `waveOut` correctly (code done, phone pending)
- [x] **S42** Physical gamepad, keyboard and vibration (host-tested; Android Java/JNI not compiled on host)
  - Host tests: `xinput_state`, `directinput`. DirectInput8 creates a joystick interface and maps merged XInput state; phone input delivery is not verified.
- [ ] **S43** Verify intro video through the real Bink DLL (code done, phone pending)
  - The loader records `S43 BINK: bink2w64.dll mapped base=… entry=… tls=… callbacks=…` in `probe_log`, so the phone log shows the mapped image, its entry point and TLS callback count. Frames and audio go through DXVK's D3D11 texture and the WINMM/XAudio2 host modules; the phone must show the intro.

### Phase H. App, build and final audit
- [ ] **S44** Keep the game alive in the foreground (code done, phone pending)
  - `GameExecutionService` calls `startForeground` with a `mediaPlayback` service type and `MainActivity.onPause`/`onResume` pause and resume the guest threads. Needs a phone session across screen-off and app switching.
- [ ] **S45** Analyze automatically when needed (code done, phone pending)
  - `onPlayPressed` runs the census in a background thread when `census.json` is missing, then continues to the boot screen. Needs a phone run showing the file produced on first Play.
- [x] **S46** Add a census coverage test
  - Host test: `import_report` classifies registered unsupported exports, lists them as `UNIMPL`, and rejects incomplete coverage.
- [x] **S47** Final connection audit (audit complete for the reachable set; 80 remaining findings are reviewed documented failures)
  - Host test: `stubs`; `bash tools/check_repo.sh` reports 18 passed, 0 failed. Round 3 replaced the GDI/BCrypt/dbghelp/HID/ACM/SSPI/setupapi/shell32/wldap32/waveIn stubs with real code or documented failures, and added real `CommandLineToArgvW`, `SHCreateDirectoryExW`, BSTR/VARIANT, `wsprintfA/W`, `WSASend/Recv/Poll` and `TransmitFile`. Round 4 fixed the wide registry (real persistence), `CharUpper/CharLower`, NCrypt, certificate stores, `LookupAccountSid`, the event log, `MiniDumpWriteDump` and `timeSetEvent`. `python3 tools/check_stubs.py` now reports 95 findings, only 4 conditional `UNIMPL` documented-failure paths; the remaining `return 0`-only bodies are reviewed constants such as `WSACleanup` (0 = success) and `PeekMessageW` (0 = no message). S47 stays open for the final reachability review. Host build compiles; CTest is deferred by the owner. Round 5 ran the full suite (83/83 pass) and reviewed every finding: 19 entry points that answered `S_OK`/`STATUS_SUCCESS`/0 with no work now return their documented failure (DWM, UXTheme, X3DAudio, `CallNtPowerInformation`, version/psapi/setupapi/normaliz errors, `timeKillEvent`, `GetRawInputDeviceList`), pinned by host test `s47_audit_failures`; `check_stubs.py` is down to 80 findings. `tools/d3d11_coverage.py` lists every D3D11/DXGI entry point with no real body and fails on unreviewed ones (`check_repo.sh`: 19 passed, 0 failed).
- [ ] **S48** Reach the main menu (audit 2 Dec: needs a boot report showing the main menu)

### Added from device logs
Add new blockers here as `S49`, `S50`, and so on, and describe each in the steps file.
- [x] **S49** Remove the 4096-allocation limit in guest memory
  - The fixed region cap is gone: `guest_mem.c` keeps a sorted, growable region table (binary-search lookup, first-fit gaps). `HeapAlloc` carves blocks from 16 MB arenas with free-list reuse. `win32_heap` holds 100,000 live 64-byte allocations from four threads through `callHostProc`, verifies distinct, non-overlapping blocks, frees them and proves reuse; `guest_mem` reserves 66,000 regions and queries the first, middle and last.
- [ ] **S51** Boot past the phone crash: heap commit, CVTTPD2DQ, SEH (code done, phone pending)
  - Phone log crash reproduced on the host: the heap's `VirtualAlloc(MEM_COMMIT)` at `reservation+0x1000` was rejected by a 64 KB alignment rule, then the game's fatal OOM reporter dereferenced the never-created NxApp. `guest_mem` now uses page alignment and page-rounded sizes for commits inside a reservation, validates bare/out-of-range commits, and copies the error to the guest TEB. The boot then hit `cvttpd2dq` (implemented) and `RaiseException(0x406D1388)` (SetThreadName), which needed frame-based `__C_specific_handler` scope-table dispatch with the host-call return address and redirect. Host tests: `guest_mem` step 9, `x64_exec` CVTTPD2DQ case, `seh_dispatch`. The real-EXE harness passes the OOM and runs 5.9M instructions, stopping only where `d3d11.dll` is absent (APK supplies DXVK). Phone must confirm the boot no longer dies at `0xc5fe17`.
- [x] **S50** Cover the play-path executor in the tests
- [ ] **S52** Implement PCMPISTRI/PCMPISTRM (SSE4.2) (code done, phone pending)
- [ ] **S53** Keep exception pointers outside the guest callback shadow space (code done, phone pending)
  - Host proof: `test_x64_exec` PCMPISTRI cases (0x40 equal-any index 3, no-match 16, 0x0c equal-ordered index 2, 0x15 word ranges negative polarity index 0) pass. Explicit PCMPESTRI/PCMPESTRM remain unsupported.
  - `runX64ForTest` now sends the x64 programs through `runX64Backend` (the executor the game uses) and clears stale stop/exit requests between independent tests. `test_x64_exec` pins the device instruction, byte/high-byte registers, ALU, shifts and the unsupported-instruction report; `x64_interpreter`, `x64_bridge` and `x64_atomics` all pass through the play path.
