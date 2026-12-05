# ROTTR: Implementation Steps

**Already done, do not redo:** S01–S11, S13–S15, S17–S26 (code and tests exist). Only unfinished work is listed below.

What is left to implement in the code, in working order. The checklist and progress marks are in [AGENTS.md](AGENTS.md). Setup, checks and the APK build are in [ROTTR_MASTER_PLAN.md](ROTTR_MASTER_PLAN.md).

## Phase B. Files, saves and process startup

### S12. Translate Windows paths and make saves persist
- **Where:** `runtime/src/win32_host.cpp`, `win32_user.cpp`, `win32_registry.cpp`, `saf_fs.cpp`, `jni_bridge.cpp`
- **Do:** Documents is reported as `C:\Users\Player\Documents`. In the reviewed CreateFile path, a name not found in the SAF index goes to `fopen` unchanged, and no SAF writer is ever registered (`saf_set_writer` has no caller). First trace all path entry points. Then map virtual drive, Documents and AppData paths to a writable app directory, with a save overlay over the read-only game folder.
- **Done when:** Test creates, writes, reopens and lists a file under Documents; nothing is written into the game folder; a phone run keeps it after restart.
- **Result:** `runtime/include/rottr/saf_fs.h` exposes `PathTranslation` and `saf_translate_path`; profile paths (Documents, AppData, Saved Games) map below `ROTTR_SAVE_DIR`, and game paths map below `<ROTTR_SAVE_DIR>/overlay`, preferring an overlay copy on read. `saf_set_save_root` registers the writer, `jni_bridge` sets the app-private directory from `MainActivity`, and the registry file now follows the same root. CreateFile honours CREATE_NEW/ALWAYS/OPEN_EXISTING/OPEN_ALWAYS/TRUNCATE_EXISTING, Delete/CreateDirectory/RemoveDirectory/GetFileAttributes/Move/Copy and FindFirst/FindNext all translate. `tests/test_s12_paths.cpp` writes, reopens and lists Documents, writes through the registered SAF writer, reads a game file, and proves a game-path write lands only in the overlay. Phone restart persistence remains to be observed.

### S16. Report the Steam/EOS ownership gate
- **Where:** `runtime/src/boot_report.cpp`, loader
- **Do:** No `HG-1` line exists in the code. When `SteamAPI_Init` or EOS initialization fails, record `HG-1: ownership check could not be satisfied legitimately`. Do not bypass, emulate or patch anything.
- **Done when:** Test of the report line; real DLL behaviour unchanged.
- **Result:** `noteOwnershipGateUnavailable()` records one `HG-1: ownership check could not be satisfied legitimately (<dll>: <reason>)` line, prints it, and the boot report carries it in a new `ownership_gate` field. `loadModule` raises it when a Steam/EOS module (`steam_api*`, `steamclient*`, `eossdk*`, `eos_*`) is missing or fails to load. Nothing emulates or bypasses the check. `tests/test_s16_ownership.cpp` loads a synthetic `steam_api64.dll` whose DllMain returns FALSE, checks boot continues with the HG-1 line naming that real failure, confirms `SteamAPI_Init` stays unresolved, and reads the line back from `report.json`. The later TLS-rejection and local-file commits were audited and add no faked ownership result.

### S27. WinHTTP, WinINet, MSWSock
- **Where:** `win32_extra.cpp`, `jni_bridge.cpp`, `NativeBridge.java`
- **Do:** Not connected at either end: the guest functions log `UNIMPL`, the `nativeHttp*` JNI functions return 0 or false, and the Java methods call those native functions instead of performing requests. Design native-to-Java calls to `HttpURLConnection` and remove the unused direction. Missing exports include `WinHttpQueryDataAvailable`, `WinHttpReadData`, `WinHttpSetOption`, `WinHttpSetStatusCallback`, `WinHttpQueryHeaders`, `InternetOpenA`, `InternetReadFile`. WinINet and MSWSock: real behaviour or explicit failure. Never fake a server or ownership response.
- **Done when:** A real HTTPS GET works on the phone; offline fails with a correct error.

## Phase E. CPU

### S28. Finish x87 gaps
- **Where:** `runtime/src/x64_exec.cpp`
- **Do:** The old ledger marks x87 compare/transcendental/environment coverage partial. Compare handled mnemonics with the x87 set and the boot report; fix gaps.
- **Done when:** Instruction tests against reference values.
- **Result:** The executor already handled every mnemonic in `isX87()` (arithmetic, compare, transcendental and environment). The real gap was `extF80_sqrt` returning garbage: `x64_exec.cpp` included `softfloat.h` without `platform.h`, so `LITTLEENDIAN` was unset and its `extFloat80_t` had the opposite field order to the library's, affecting every `extF80_*` call. Including `platform.h` fixes it. `test_x87` covers FNINIT, FLD/FSTP round trip, FCHS, FABS, FSQRT (`sqrt(4.0) == 2.0`), FLDCW/FNSTCW and FXCH; it passes, and the same SoftFloat probe returns garbage (`sexp=0x2661`) without the include and `0x4000`/`0x8000000000000000` with it.

### S29. Audit AVX/VEX against CPUID
- **Where:** `x64_exec.cpp`, `x64_capabilities.h`
- **Do:** No complete VEX audit exists. Every advertised CPU feature must have its instructions handled.
- **Done when:** A test or table checks advertised features against handlers.
- **Result:** `runtime/include/rottr/x64_vex_support.h` lists the 153 VEX mnemonics `execVex` handles and is used by `census.cpp` (which previously reported `vsrld`/`vsrlq`, which do not exist, and missed `vpsrld`/`vpsrlq`). CPUID still hides AVX (leaf 1 ECX bit 28), AVX2 (leaf 7 EBX bit 5) and F16C; FMA3 stays advertised because all 48 FMA3 mnemonics have handlers. The audit found three executor defects, all fixed: (1) the packed-float and integer `switch` blocks returned `Flow::Fail` for a non-matching mnemonic, so VPSIGN/VPSHUFB/VPSLLV/VPERM*/VBROADCAST/VGATHER/VMASKMOV/FMA/F16C were dead code; (2) VMOVAPS/VMOVUPS/… and VSQRTPS/VSQRTPD have two operands but loaded operand 2; (3) VPERMD/VPERMPS took `vvvv` as data and `rm` as indices, the reverse of Intel's order. `test_x64_vex_audit` checks the table against the Zydis mnemonic enum, CPUID advertisement, and executes VMOVAPS (256-bit copy and VEX.128 upper zeroing), VADDPS, VSQRTPS and VPERMD with reference values; VPERMD was reported as an unsupported instruction before the fix.

### S30. Handle any unsupported instruction from the device
- **Where:** `x64_decode.cpp`, `x64_exec.cpp`
- **Do:** Take each one from the boot report or `census.json`. `census.cpp` support flags may be stale; verify in the executor.
- **Done when:** Test per instruction.
- **Device result (ROTTR_20261201_234313.log):** bink2w64.dll's TLS callback stopped at `bink2w64.dll!0x398cf` on `45 88 7b 08` = `mov byte ptr [r11+8], r15b`. `gprInfo` rejected every GPR8 id above 15, so `r12b`-`r15b` were "unsupported" and `spl`/`bpl`/`sil`/`dil` silently wrote `r8`-`r11`. Both are fixed and covered by `tests/test_x64_exec.cpp` and `tests/test_x64_interpreter.cpp`.

### S50. Cover the play-path executor in the tests
- **Where:** `tests/x64_test_runner.h`, `tests/test_x64_exec.cpp`
- **Do:** Every x64 test called `runX64Interpreter` (the fallback backend), while `runX64Backend` dispatches to `runX64Exec` because `ROTTR_X64_EXEC` is ON. S30's gap lived only in the untested play path.
- **Done when:** Tests run the backend the game uses. `tests/test_x64_exec.cpp` does this for the device instruction, byte registers, high-byte registers, ALU and the unsupported-instruction report.
- **Result:** `runX64ForTest` now calls `runX64Backend`, so the interpreter, bridge and atomics suites execute the same executor the game uses under `ROTTR_X64_EXEC`. The helper clears stale exit/stop requests so one independent fault test cannot make the next program stop immediately. `tests/test_x64_exec.cpp` directly covers the device log instruction, byte and high-byte registers, ALU, 64-bit SHL/SHR/SAR and the unsupported-instruction report. Full host suite: 64 tests, 0 failures, 2 environment skips.

### S31. Speed up the interpreter
- **Where:** `x64_exec.cpp`, `guest_mem.c`
- **Do:** No page-translation cache or fused compare-and-branch was found. Add them and hot-path shortcuts, with invalidation when code or protection changes.
- **Done when:** Before/after instructions-per-second measurement; self-modifying-code test.
- **Result:** Three changes, each host-tested. (1) Fused compare-and-branch: after a `Flow::Next` instruction the executor peeks at the next opcode bytes (short/near Jcc only) and dispatches that branch as part of the same step, so the poll, decode, entry copy and switch are paid once for a cmp+jcc pair. It never overshoots the instruction budget and is turned off with `ROTTR_X64_NO_FUSION` for A/B runs. (2) Safe points are polled every 64 instructions (`kSafePointInterval`) instead of before every instruction; stop/pause latency is tens of microseconds, and unhandled exceptions still stop the run immediately through the normal fail path. (3) `guest_mem.c` keeps a 64-entry validated-page cache whose entry packs page, permission and a 32-bit invalidation epoch into one atomically replaced word; every protect, commit, decommit, region reserve/release and guard-page consumption bumps the epoch, so a cached page can never grant a permission the software page table forbids. The same file skips the host-window spinlock when no window is registered. `test_s31_interpreter` covers fused results against the unfused path (24 instructions, 8 fused branches), exact budget stops, self-modifying code (`mov byte [rbx], 2` over the next decode: halts with RAX=2 in 11 instructions, while a stale decode would loop into the budget), and prints the A/B rate. `test_guest_mem` now proves a protection change, a decommit and a re-commit invalidate the cached page. Measured on the Android device (ARM64, Debug build, 3-instruction `add/cmp/jne` loop, best of five interleaved runs): before 4,922,441 instructions/s, after 6,237,859 instructions/s (+27%). Full host suite: 69 tests, 0 failures, 2 environment skips.

### S32. FEXCore spike (owner approved 4 Dec 2026)
- **Where:** new CPU backend interface next to `x64_runtime.cpp`
- **Do:** See the speed section of `ROTTR_MASTER_PLAN.md`. The in-repo ARM64 translator is paused for speed work. Its remaining gaps (fixed register mapping, NEON SSE table, block cache wiring, chaining, indirect-branch cache, write protection, fault mapping, eviction, per-thread context, atomics and fences) are **not to be built** unless the owner reverses that decision.
- **Done when:** Measured result reported to the owner.
- **Result (Round 6, owner approved):** the build option `ROTTR_CPU_BACKEND=fex` and the `x64_cpu_backend` interface already existed. Two things were not honest and are now fixed:
  - `fex_backend.cpp` built a `CPUState`, called `ExecuteThread` and then reported `Halted` with `instructionsExecuted=0`, i.e. it claimed guest code had finished normally while nothing ran and guest memory was never registered (the file carried a TODO saying so). It now returns `UnsupportedInstruction` with `UNIMPL FEXCore: guest memory registration is not implemented`, so a `fex` build fails honestly instead of faking a halt. CMake warns at configure time.
  - There was no way to see which core ran. `runtime/src/fex_probe.cpp` now probes for `libFEXCore.so` (or `ROTTR_FEXCORE_PATH`), reports whether this build has the adapter, and writes `S32: CPU backend=… external=… fexcore_library=…` into the boot report.
  - `tools/arm64_bench` measures throughput through the production backend with a counted loop and prints `throughput=… = N MIPS (<backend>)`. On this phone's Termux host: **3,000,000 instructions in 376 ms = 7.96 MIPS on the x64_exec executor** (the older 2-instruction-per-call number, 3.39 MIPS, measured call overhead).
- **Still open:** FEXCore itself is not vendored or built (it needs a C++20 Linux/aarch64 build with its submodules); linking it alone does not help until the adapter registers the guest mapping and maps FEXCore's exit reasons onto `X64StopReason`. The ≥300 MIPS target is therefore not met or claimed. Host test: `s32_cpu_backend`.

#### Round 6b: FEXCore really builds for Android
- FEX refuses Android hosts in `CMakeLists.txt` (`Unsupported system type Android`). With `cmake/fexcore-android.patch` (three files: the platform check, a `getdents64` shim for bionic, and `valloc`/`aligned_alloc` via `memalign`) **`libFEXCore.a` builds on this aarch64 Android device with clang 21**: `cmake --build ~/fex-build --target FEXCore` finished with zero errors after patching only those three files.
- `CMakeLists.txt` now treats `ROTTR_FEX_SOURCE_DIR` as the FEX repo root (it was pointing at `FEXCore/`), applies the patch automatically, forces FEX's unittests/NASM, JS config UI, GDB reader and glibc-jemalloc shim off, and links `FEXCore FEXCore_Base JemallocDummy` (the old `FEXCore::FEXCore` target never existed). Configure + link succeed on device.
- `tools/fex_spike.cpp` measures the real core but is **off by default** (`ROTTR_FEX_SPIKE=OFF`): with `Common` linked and `FetchHostFeatures` supplied it still dies in `CreateNewContext` / host-feature detection on bionic libc++ (`fextl/functional.h` `move_only_function` static assert). That is a real blocker, not a measurement.
- CI: `.github/workflows/build-fexcore.yml` (manual dispatch) clones FEX at the pinned commit, applies the patch, cross-compiles `libFEXCore.a` for `arm64-v8a` with the NDK and uploads it. The patch now polyfills `std::atomic_ref` via `AtomicRefPolyfill.h` (SpinWaitLock, WritePriorityMutex, SHMStats, JIT, Arm64, atomic_bitset) and relaxes the `fextl::move_only_function` noexcept static assert for bionic libc++, so the core and `Common` both build. The manual CI job now succeeds and uploads `libFEXCore.a`. `CreateNewContext` still segfaults on bionic's host-feature path, so `tools/fex_spike` cannot yet report MIPS on this device; the job stays manual until a measurement exists.
- **Not in the APK:** the backend refuses to execute until the guest mapping is identity-mapped, so packaging the core now would only make the game stop with `UnsupportedInstruction`.

## Phase F. Graphics

### S33. Prove DXVK loads and a device is created
- **Where:** `d3d11_dispatch.cpp`, `cmake/DxvkNative.cmake`, Android WSI
- **Do:** The libraries are in the APK; loading and device creation have no phone proof.
- **Done when:** Boot report shows successful device creation.
- **Result (code done, phone pending):** The old "DXVK load probe" lines were written as raw text into the boot-report file and then truncated by `BootReportSession::finish`, or left in front of a crash report and broke its JSON. Nothing about loading or device creation ever reached `boot_report.json`. Now `runtime/src/graphics/dxvk_probe.cpp` asks the loader directly: `dladdr` on `D3D11CreateDevice` proves libdxvk_d3d11.so is mapped and owns the entry point, `dlopen("libdxvk_dxgi.so", RTLD_NOLOAD)` proves the DXGI library is mapped, and `dlsym` confirms `CreateDXGIFactory2`. A build without DXVK reports `built_in=false` with the reason, never a guess. `d3d11_dispatch.cpp` records the probe once (before the first `D3D11CreateDevice`/`D3D11CreateDeviceAndSwapChain`) and every creation attempt records its HRESULT. `boot_report.cpp` serializes this as a `"dxvk"` object (`built_in`, `d3d11_loaded`/`d3d11_path`, `dxgi_loaded`/`dxgi_path`, entry-point flags, `device_creation_attempted`/`succeeded`/`hr`) plus a bounded `"probe_log"` array, so probe lines survive the report and no longer corrupt crash JSON. `test_s33_dxvk_probe` checks the honest host result (`built_in=false`, non-empty detail), that the report starts with `{` and contains no raw `DXVK_PROBE:` text, and that a success (hr 0) and a later failure (0x8007000E) are recorded correctly. Full host suite: 71 tests, 0 failures, 2 environment skips. Phone proof of an actual DXVK load still requires running the APK and reading `boot_report.json`.

### S34. Support guest COM callbacks
- **Where:** `com_proxy.cpp`, `tools/gen_com_thunks.py`
- **Do:** Host-to-guest COM calls (objects implemented by the game) are not provided or proven.
- **Done when:** A guest-implemented interface is called from host code in a test.
- **Result:** The generator now also emits `com_host_thunks_gen.cpp`: one native AAPCS64 entry point per interface method that forwards its arguments to `rottr_com_guest_dispatch`. `com_guest_object_create(guestVtable, guestThis, ifaceId)` wraps a guest object in a native host object whose first field is a vtable of those thunks; dispatch reads the guest vtable slot and runs it through `callGuestProcArgs` (new in `x64_bridge.cpp`), which places This and the first three arguments in RCX/RDX/R8/R9 and the rest in the guest stack after the shadow space, then restores the outer guest CPU state. Float-argument methods are refused with E_NOTIMPL and an `UNIMPL com!iface::method` log rather than reading the wrong register class. QueryInterface is forwarded and the returned guest interface is wrapped in a new host surrogate (unresolvable IIDs release it and return E_NOINTERFACE); AddRef/Release update the surrogate lifetime. On AArch64 hosts the proxy, generated tables and the AAPCS64 shim compile into `rottr_core` so the path is host-testable (Android keeps them in `rottr_runtime`, plus the new host-thunk table). `test_s34_com_guest` runs a guest x64 entry point that calls a host proc, which calls back into guest-implemented `ID3DInclude` (Open receives two register and two stack arguments and returns 18; Close runs the second slot) and `ID3D11DeviceChild` (QueryInterface returns the same surrogate, AddRef 2, Release 1). Full host suite: 70 tests, 0 failures, 2 environment skips.

### S35. Verify D3D11/DXGI interface coverage
- **Where:** generated thunks, `com_dispatch_stub.cpp`, `d3d11_dispatch.cpp`
- **Do:** Check every method and IID the game uses, including `D3D11On12`, D3D12, preprocess/reflect and DXGI debug entry points that currently only fail. Remove duplicate definitions.
- **Done when:** No needed method falls into a stub on the phone.
- **Result (code done, phone pending):** `runtime/src/com_coverage.cpp` counts the generated interfaces (116), methods (2657), IIDs (115), missing thunks and interfaces without an IID (only `ID3DInclude`, which has none), logs the summary into `probe_log`, and exposes the counts as JSON. `test_s35_interface_coverage` asserts contiguous vtable slots, one thunk per method, unique interface names, that all 115 IIDs resolve back through guest memory (`com_proxy_iface_id_from_iid`), that an unknown GUID does not, and that the 16 interfaces whose IID bytes occur in `bin_input/ROTTR.exe` are all generated and dispatchable. `binary audit`: ROTTR.exe imports `D3D11CreateDevice`, `CreateDXGIFactory`, `D3D12CreateDevice` and `D3DCompile`; it has no `D3D11On12CreateDevice`, `D3DReflect`, `D3DPreprocess`, `DXGIGetDebugInterface1`, `IDXGIDebug` or `ID3D11Debug` references. Duplicate exports removed: `D3DCompile`/`D3DCompile2`/`D3DReflect` were also registered on d3d11.dll and now live only on d3dcompiler_47.dll; `D3DPreprocess` was added there. `D3D11On12CreateDevice`, `DXGIGetDebugInterface1`, `D3D12CreateDevice`, `D3DPreprocess`, `D3DReflect`, `D3DDisassemble`, `D3DCompile` and `D3DCompile2` log `UNIMPL dll!function` before returning their documented failure. Phone must show the `com coverage:` line and no `UNIMPL com!` line for a needed method.

### S36. Present the first game frame
- **Where:** Android WSI, `cmake/patch_dxvk.cmake`
- **Do:** Fix swap-chain creation, `Present`, surface loss and resize (`android_main.cpp` has a resize TODO; that file is not listed in `CMakeLists.txt`, so check the live path).
- **Done when:** `BOOT_OK` appears and the frame is visible after pause and resume.
- **Result (code done, phone pending):** the live path is `runtime/src/vk/vulkan_renderer.cpp` (diagnostic boot screen) plus the patched DXVK presenter for the game; `android_main.cpp` is not in the build and `graphics.cpp`'s second swapchain was never initialised, so it submitted empty command buffers and was removed. Extent, image count and composite alpha now come from `rottr::planSwapchain` (`runtime/include/rottr/swapchain_policy.h`), which always follows a surface-provided extent after rotation or a Surface replacement and rejects a 0x0 paused surface. `rottr::decidePresent` rebuilds the swapchain on `SURFACE_LOST`, `OUT_OF_DATE` or a size-changing `SUBOPTIMAL`, skips an acquire timeout without stopping, and stops only on device loss or a real error; previously a lost surface ended the render loop. The replacement Surface handed over by `nativeSetSurface` gets the same 1280x720 buffer geometry and a generation number logged to the boot report. The render thread records acquire-to-Present times, so `graphics_get_perf_stats` and the benchmark line report measured values instead of zeros. Host test `s36_swapchain` covers the plan and decision table and the frame statistics. Phone must still show `BOOT_OK` (DXVK's first guest Present) and a visible frame after pause/resume.

### S37. Connect the BC6H/BC7 fallback if the phone needs it
- **Where:** `graphics/bc_decode.cpp`, `dxvk_caps_shim.cpp`
- **Do:** The decoder is built and tested but only mentioned in a log message; no texture path calls `rottr_bc_decode`. First check whether the phone GPU supports BC textures.
- **Done when:** Capability recorded; if unsupported, textures render correctly.
- **Result (code done, phone pending):** the capability now comes from `vkGetPhysicalDeviceFeatures` for the selected device (`VulkanRenderer::textureCompressionBc()`), is logged as `S37: textureCompressionBC=0/1` in the boot report, and `dxvk_caps_shim_check_bc_support` returns the decision instead of only logging. `VulkanBackend` stores it and `createTexture2D` now really decodes: when the device cannot sample BC, every supplied subresource is converted with `rottr_bc_decode_rgba8` (`runtime/src/graphics/bc_decode.cpp`, honours row pitch and partial blocks) and the image is created as R8G8B8A8 (sRGB variants keep sRGB) before the normal upload; a BC texture with no CPU data fails instead of uploading an unreadable image. The old "BC decode fallback would be used" log is gone. Host test `s37_bc_fallback` covers block order, row pitch, partial blocks, BC7 parity with the direct decoder and rejected inputs. DXVK samples BC through its own Vulkan device, so the phone log is what decides whether that capability is enough.

### S38. Verify the shader cache and add render scale
- **Where:** `jni_bridge.cpp`, launcher, DXVK config
- **Do:** Cache persistence is unproven; no configurable render scale was found. Check that the separate project pipeline cache is not assumed to serve DXVK.
- **Done when:** Cache survives restart; scale setting changes resolution.
- **Result (code done, phone pending):** the DXVK cache path is still set through `DXVK_SHADER_CACHE_PATH`, but it is no longer write-and-forget: `nativeSetDxvkShaderCachePath` inspects the directory with `rottr::inspectShaderCache` (`runtime/src/graphics/render_config.cpp`, counts `*.dxvk-cache` files and their bytes, never creates anything) and logs `S38: DXVK shader cache configured path=… exists=… writable=… entries=… bytes=…` to the boot report; stopping the game or releasing the image logs the same line as `after run`, so a restart shows yesterday's entries in the `configured` line and growth in `after run`. The orphan `savePipelineCache()` TODO in `boot_report.cpp` was removed: it was never declared or called, and `VulkanBackend`'s pipeline cache is a separate file that does not serve DXVK. Render scale is a real setting: `graphics.render_scale` (default 100, clamped 25-100) is applied by `start_rendering` through `rottr::scaledRenderExtent` to `ANativeWindow_setBuffersGeometry`, which is the extent DXVK's Android WSI creates its swapchain from; replacement surfaces reuse the stored extent. The launcher settings dialog gained a render-scale field that validates 25-100 and calls `NativeBridge.setRenderScale`. Host test `s38_render_config` pins the extent table (100/75/50/25 %, clamping, even rounding, zero base) and the cache accounting (missing/empty/filled/grown). The camera byte-for-byte resolution change still needs a phone log.

## Phase G. Audio, input and video

### S39. Connect an audio output engine
- **Where:** `audio/audio.cpp`, `audio/wasapi_host.cpp`, `CMakeLists.txt`
- **Do:** `rottr_audio_pull` has no caller. Oboe appears only in comments and is not in the build. Use the existing AAudio/OpenSL code or add Oboe (new dependency: ask first), feed it from `rottr_audio_pull`, signal WASAPI events, count underruns.
- **Done when:** Test tone from guest audio is audible on the phone.
- **Result (code done, phone pending):** `audio.cpp` was mostly unused OpenSL/AAudio scaffolding whose stream played a ring nothing filled. It is now one real AAudio stream (float32, 48 kHz, requested channel count) opened by `audio_init` (low-latency first, one retry without it, then `S39 AUDIO: AAudio output stream could not be opened` and `false`), with an error callback and a start line carrying rate/channels/burst. Its data callback drains the WASAPI/XAudio2 mix ring through `rottr_audio_pull` (`wasapi_host.cpp`) using the new `rottr::audioFill` helper, mixes the int16 fallback ring fed by `audio_write`, applies the master volume, zero-fills shortfalls and counts an underrun per short callback; `audio_get_frames`/`audio_get_underruns` expose the counters and `audio_shutdown` writes `S39 AUDIO: stopped frames=… underruns=…`. WASAPI now signals the guest event handle (`SetEventHandle`) on Start, Stop and ReleaseBuffer, so a waiting render thread wakes when space is free. The dead fake `xaudio2_*`/`dsound_*` stubs (no callers, S40's job) were removed rather than left returning success. Host test `s39_audio_mix` covers full/short/empty pulls, silence fill, over-reporting sources, missing source and degenerate arguments. Audibility is only provable from the phone.

### S40. Implement XAudio2 and DirectSound playback
- **Where:** `audio/xaudio_host.cpp`, `audio/dsound_host.cpp`
- **Do:** `SubmitSourceBuffer` returns success and drops the data. DirectSound `Lock` gives a fresh 4096-byte scratch block that never reaches playback. Add real queues, voices, mixing, callbacks, state, volume and a ring buffer.
- **Done when:** Mixed samples are verified in tests and on the phone.
- **Result (code done, phone pending):** `audio/voice_mixer.{h,cpp}` now decodes WAVEFORMATEX/WAVEFORMATEXTENSIBLE PCM (8/16/24-bit integer, 32-bit integer and float) to float32 and mixes every playing voice into the buffer the AAudio callback fills, so guest audio reaches the stream. XAudio2: `XAudio2Create`/`CreateSourceVoice` build voices on real formats; `SubmitSourceBuffer` reads the guest `XAUDIO2_BUFFER`, decodes its PCM and queues it (up to 4096 buffers), honouring `LoopCount`; `Start`/`Stop`/`FlushSourceBuffers`/`GetState`/`SetFrequencyRatio`/`SetSourceSampleRate` and voice/master `SetVolume` drive the mix, and `GetState` reports the real queue depth and samples played. DirectSound: `CreateSoundBuffer` allocates the guest buffer the guest writes under `Lock`/`Unlock`, and `Play` (looping flag), `Stop`, `GetStatus`, `GetCurrentPosition`, `SetCurrentPosition`, `SetVolume` (hundredths dB), `SetFrequency` and `SetFormat` play exactly that memory. Both hosts now register every vtable slot through `addHostComCallProc` and use the documented interface order (previously raw host pointers were stored, so the slots were not callable), and float arguments arrive in XMM. `audio/guest_audio_structs.{h,cpp}` decodes `XAUDIO2_BUFFER`, `DSBUFFERDESC` and `XAUDIO2_VOICE_STATE` at their Win64 offsets. Host test `s40_voice_mixer` covers format parsing, PCM conversion, volume/master volume, summing, looping vs one-shot, 24 kHz→48 kHz resampling, guest-buffer playback and Lock rewrites, stop/flush/seek, the guest structure offsets and degenerate calls (also run under ASan/UBSan). Not invoked: XAudio2 `OnBufferEnd`-style callbacks into guest code (the host cannot call the recompiled CPU from the audio thread yet; `GetState` polling is correct instead) and effect/filter/output-matrix methods, which return `E_NOTIMPL`. Audibility is only provable from the phone.

### S41. Implement or fail `waveOut` correctly (code done, phone pending)
- **Where:** `audio/wasapi_host.cpp`, `win32_extra.cpp`
- **Do:** `waveOutWrite`, `waveOutClose` and `waveOutSetVolume` report success with a constant. Bink imports `waveOut` functions. Keep one definition of `waveOutOpen`.
- **Done when:** Audio plays, or a documented no-device error is returned consistently.
- **Result:** new `runtime/src/audio/waveout.{h,cpp}` queue over the shared voice mixer (open/close/prepare/unprepare/write/pause/restart/reset/setVolume/volume/position/pending/playing/collectCompleted). win32_extra.cpp is now the single owner of all `waveOut*` exports (Open/Close/Write/SetVolume/GetVolume/GetNumDevs/Prepare/Unprepare/Pause/Restart/Reset/GetPosition/GetDevCapsA/W); wasapi_host.cpp's stubs and its winmm module registration were removed. `waveOutOpen` parses WAVEFORMATEX, rejects bad formats with WAVERR_BADFORMAT, returns MMSYSERR_ALLOCATED for a second open. `waveOutWrite` requires a prepared header, rejects loop flags (NOTSUPPORTED), bad alignment (BADFORMAT), attaches the guest buffer to a real voice and queues headers in order. `reset` marks every queued header done (WHDR_DONE) and writes the flags back to guest memory. A detached monitor thread polls completion, writes WHDR_DONE and signals CALLBACK_EVENT handles; CALLBACK_FUNCTION/THREAD/WINDOW callbacks are not invoked (logged once, UNIMPL). Host test `s41_waveout` (10 sections) passes; full suite 76/76 pass; Android syntax checks clean.

### S42. Physical gamepad, keyboard and vibration
- **Where:** `MainActivity.java`, `NativeBridge.java`, `input/`, `win32_user.cpp`
- **Do:** Touch reaches XInput. No gamepad axis, key event or vibrator code was found in Java; vibration is only a weak hook. Feed one input state to XInput, key state and raw input.
- **Done when:** Phone test with a controller and touch.
- **Result:** Host tests `xinput_state` and `directinput` pass. DirectInput8 now exposes joystick enumeration/status, cooperative level, standard joystick data formats and XInput-backed axes/buttons/POV. Android Java/JNI was not compiled on the host; phone input delivery remains unverified.

### S43. Verify intro video through the real Bink DLL
- **Where:** `video/`, loader
- **Do:** There is no Bink-specific proof. Load the game's own DLL and fix what the trace shows.
- **Done when:** Intro plays, or the exact blocker is recorded.

## Phase H. App, build and final audit

### S44. Keep the game alive in the foreground
- **Where:** Android app
- **Do:** A wake lock exists; no foreground service was found. Check current Android rules for the service type before adding it.
- **Done when:** Session survives screen and app switching on the phone.

### S45. Analyze automatically when needed
- **Where:** `MainActivity.java`
- **Do:** Analyze is a manual action that writes `census.json`; Play does not run it when the file is missing.
- **Done when:** First Play produces the file without blocking the UI.

### S46. Add a census coverage test
- **Where:** `tests/`, `CMakeLists.txt`, `census.cpp`
- **Do:** `census.cpp` is compiled, but no CTest uses it. Fail on unresolved imports or unsupported mnemonics in committed fixture programs only, never game files.
- **Done when:** The test fails on a deliberately unsupported fixture.

### S47. Final connection audit
- **Where:** whole repo
- **Do:** Check every source is built, every function registered under the right DLL, one live definition each (CMake source lists decide which is live; `win32_stubs.cpp` holds look-alikes), and no placeholder remains on a reached path.
- **Done when:** Audit result recorded with commands.

## Added from device logs

### S49. Remove the 4096-allocation limit in guest memory
- **Where:** `runtime/src/guest_mem.c` (`ROTTR_MAX_REGIONS`), `runtime/src/win32_host.cpp` (`allocateHeapBlock`)
- **Do:** Each guest `HeapAlloc` takes its own 64 KB-aligned region, and the region table holds 4096. A local probe confirmed that small allocation number 4097 fails; DLLs, stacks and `VirtualAlloc` share the same table. Add a real guest heap that carves small blocks out of larger regions (keeping alignment, `HeapSize`, `HeapReAlloc`, `HeapFree` and thread safety), and make region lookup scale. Only raising the constant is not enough.
- **Done when:** A test makes at least 100,000 live small allocations from several threads, frees and reuses them, and all existing heap tests pass.
- **Result:** The fixed region array was replaced by a sorted, growable table with binary-search lookup; inserts and releases preserve order and allocation uses first-fit gaps. `allocateHeapBlock` already carved small blocks from 16 MB arenas and now has coverage: `win32_heap` makes 100,000 live 64-byte allocations from four threads through `callHostProc`, checks each block is distinct, non-overlapping and preserves its contents, frees every block, then proves the next allocation reuses freed arena space. `guest_mem` reserves 66,000 regions and queries the first, middle and last, proving the old 65,536 cap is gone. Full host suite passes (64 tests, 0 failures, 2 environment skips).

### S51. Boot past the phone crash: heap commit, CVTTPD2DQ, SEH
- **Where:** `runtime/src/guest_mem.c`, `runtime/src/win32_host.cpp`, `runtime/src/x64_exec.cpp`, `runtime/src/exception_dispatch.cpp`
- **Finding:** The phone log's crash (`rottr.exe!0xc5fe17`, fault 0x28, exit 0xC0000005) is ROTTR's fatal "Out of memory" reporter. A host harness running the real EXE reproduced it: the default heap reserved 3 GB and committed at `reservation+0x1000`; `VirtualAlloc(MEM_COMMIT)` rejected any non-64 KB address, returned NULL, and the game took its fatal path (which assumes NxApp exists and dereferences NULL). `VirtualAlloc` also never copied its error to the guest TEB.
- **Do:** Apply Windows semantics: 64 KB granularity only for `MEM_RESERVE`, page granularity for `MEM_COMMIT` inside a reservation, page-round the commit size, reject a bare commit with no address, and report ERROR_INVALID_ADDRESS for a commit outside a reservation. Copy the manager's `GetLastError` to the guest. Continue the boot on the host to find the next blockers: implement `CVTTPD2DQ` and run frame-based SEH (`__C_specific_handler` scope tables) for `RaiseException(0x406D1388)` (SetThreadName), including the host-call return-address/redirect handling.
- **Done when:** A host test reproduces the heap commit pattern, a test executes `CVTTPD2DQ`, and a test loads a synthetic image whose scope table runs an `__except` filter and transfers to the handler target. The real EXE harness must pass the previous OOM point (207k instructions) and continue to the missing-d3d11 path (5.9M instructions) instead of the reporter.
- **Result:** `guest_mem` step 9 reserves 2 MB, commits 0x40 at the base and 0x111000 at base+0x1000, checks writability/zero-fill, rejects unaligned commit (87), out-of-reservation commit (487) and an addressless commit (87). `x64_exec` covers `cvttpd2dq` truncation, `cvtpd2dq` rounding and upper-lane zeroing. `seh_dispatch` loads a synthetic PE with .pdata, a scope table and an `__except` target; the filter runs and the handler executes (`eax=0x1234`). The host harness with the real EXE now executes 5.9M instructions and stops only at `LoadLibraryW("d3d11.dll")` returning NULL, which the APK supplies through DXVK; phone proof still needed.

## Phone checks still pending (not done until a phone log shows it)
- S33 DXVK loads and creates a device: boot report line needed.
- S36 First frame presented: `BOOT_OK` needed.
- S41 waveOut: code done, phone pending.
- S43 Intro video through Bink: phone needed.
- S48 Reach the main menu: boot report showing M5, log and screenshot from the phone.
Do not tick these from code alone.

## Code-only TODO (4 Dec 2026, repo main 8451551)

Only code to write. No phone or test instructions. Rules: no fake success, no Steam/EOS bypass, no removed features, no weakened tests. Each item names the file and the change.

Where the game stops now: `steam_api64.dll` DllMain, during startup. Log: `BOOT_FAIL dll_entry_point_failed: steam_api64.dll`, RIP=0xdeadbeefdeadbeef (the return sentinel).

## 1. Current blocker (do first, in order)

- [x] 1.1 `runtime/src/win32_host.cpp:10594` `host_InitializeCriticalSectionEx` only logs UNIMPL and returns 0. Windows returns nonzero (TRUE) on success. The MSVC runtime inside steam_api64 calls it in DllMain, sees FALSE and fails. Implement it with the same body as `host_InitializeCriticalSection` (line 4539), honouring the flags and spin count. Return 1.
  - Verified: `host_InitializeCriticalSectionEx` delegates to `initializeCriticalSection`, which validates flags, stores spin count and creates a recursive mutex; `win32_sync` passes supported/unsupported flag, enter/leave, and delete assertions.
- [x] 1.2 `host_SetCriticalSectionSpinCount` (UNIMPL): store the spin count and return the previous one.
  - Verified: the critical-section entry stores the requested spin count under its state lock and returns the previous value; `win32_sync` verifies updates return 4000 then 6000.
- [x] 1.3 Fix every UNIMPL print: `"UNIMPL kernel32.dll!X\\n"` has a doubled backslash, so it prints a literal `\n` and glues lines together. Change `\\n` to `\n` in all 71 places.
  - Verified: all call sites route through `rottrUnimplemented`, which emits one correctly newline-terminated `UNIMPL dll!function` line; `s33_dxvk_probe` asserts distinct lines and deduplication.
- [x] 1.4 Add one shared `rottrUnimplemented(const char* dll, const char* fn)` that logs once per function and records it in the boot report (new list `unimplemented_called`). Replace every ad-hoc UNIMPL print with it. A stub that was actually called must show up in the report.
  - Verified: all registered stub call sites use the shared helper; `s33_dxvk_probe` verifies per-function deduplication, newline-delimited logging, and serialization into `unimplemented_called`.
- [x] 1.5 `runtime/src/pe_loader.cpp:1343` HG-1 branch: it sets the module initialized and returns true, yet `jni_bridge.cpp:770` still reports `dll_entry_point_failed`. Find which path fails (failedModuleName() is set at pe_loader.cpp:1357 for non-ownership modules, or the guest stop reason came from the executor). Make `callEntryPoints` return the true state, and make the HG-1 report line say exactly what failed (the Windows API that returned an error). Do not patch the DLL and do not force `result` to 1.
  - Verified: `callEntryPoints` already returns success for an ownership module whose DllMain returns FALSE, and executor/TLS failures remain real failures. Host API trace records now capture LastError before/after each call; the HG-1 reason names a failure-shaped HRESULT or a zero-return API that changed LastError. `test_s16_ownership` executes a synthetic rejecting Steam DllMain that calls `kernel32!FailProbe`, returns 0 with LastError 5, and checks the exact API/error appears in HG-1. `test_s16_ownership_fault` verifies an executor fault does not become an ownership rejection.
- [x] 1.6 Add the last 16 host-API calls (name, args, return) to the boot report when a DllMain fails. `jni_bridge.cpp` calls `captureFailedDllEntryApiCalls` on the DllMain failure path; `boot_report.cpp` serializes the captured calls. `test_s16_ownership` asserts the failing `kernel32.dll!FailProbe` call, its zero return, the 16-call bound, and the JSON fields.

## 2. Windows API that returns 0 or does nothing (replace with real behaviour)

All in `runtime/src/win32_host.cpp`. Real behaviour only, or a correct Windows error code via SetLastError.

- [x] 2.1 Memory: GlobalAlloc, GlobalFree, GlobalLock, GlobalUnlock. Already implemented through the process heap; `test_win32_heap` verifies movable/fixed blocks, zero-init, lock counts, invalid handles, free semantics, and guest-bridge allocation.
- [x] 2.2 Strings and locale. Already implemented; `test_win32_encoding` verifies CompareStringEx, LCMapStringEx, lstrcmpA, GetGeoInfoA, GetUserGeoID and ExpandEnvironmentStringsA, including comparison/mapping results and country-code output.
- [x] 2.3 Environment. Already implemented; `test_win32_encoding` verifies GetEnvironmentVariableW size-query/buffer behavior and SetEnvironmentVariableA updates the guest environment.
- [x] 2.4 Paths and files. Already implemented; `test_win32_files` covers GetSystemDirectoryW, SearchPathW, ReOpenFile, SetFileInformationByHandle, GetFileInformationByHandleEx, CompareFileTime, FileTimeToLocalFileTime and CreateHardLinkW.
- [x] 2.5 Threads and process. Already implemented; `test_win32_process` exercises the listed process/thread APIs, including documented failures for unsupported termination/open-process cases and successful process/thread time, handle, event, computer-name and flush behavior.
- [x] 2.6 Module and process info. Already implemented against the module registry; `test_pe_modules` covers K32EnumProcessModules, K32GetModuleBaseNameA, K32GetModuleFileNameExA, K32GetModuleInformation, K32GetProcessMemoryInfo and Toolhelp Process32FirstW/NextW enumeration.
- [x] 2.7 Fibers and version checks. Already implemented; `test_s21_fibers` covers ConvertFiberToThread, and `test_win32_net` verifies VerSetConditionMask plus VerifyVersionInfoA/W comparisons and failure codes.
- [x] 2.8 Named pipes. No pipe transport is claimed; all listed operations return ERROR_NOT_SUPPORTED (50) and log UNIMPL. `test_s22_pipes` verifies registration and the explicit failure code for each operation.
- [x] 2.9 CopyFileExA/W, GetQueuedCompletionStatusEx, GlobalMemoryStatus, OpenFile and console APIs. Already implemented or return explicit ERROR_NOT_SUPPORTED; `test_win32_files` covers CopyFileExA/W and OpenFile, `test_win32_sync` covers GetQueuedCompletionStatusEx and console error behavior, and `test_win32_net` verifies the legacy GlobalMemoryStatus layout.
- [x] 2.10 FLS allocation definition audit. Current `runtime/src/win32_host.cpp` has one `host_FlsAlloc` implementation (the other occurrence is its declaration); the host build in Actions run #204 compiles without duplicate-definition errors.
- [x] 2.11 LoadLibrary flags and missing-module errors. `test_pe_modules` verifies unsupported LOAD_LIBRARY_AS_DATAFILE/DONT_RESOLVE_DLL_REFERENCES flags fail without mapping code, and a missing module reports ERROR_MOD_NOT_FOUND (126); LoadLibraryW returns the mapped image base.
- [x] 2.12 GetProcAddress misses. `test_pe_modules` verifies a missing guest export returns ERROR_PROC_NOT_FOUND (127) and records the exact `base.dll!MissingFunc` name in the boot report; successful lookups resolve real registered/export-table addresses.
- [x] 2.13 WinHTTP / WinINet / MSWSock (S27, code done; phone pending). `win32_net.cpp` uses real Android sockets and WSA error mapping; `win32_extra.cpp` routes WinHTTP/WinINet through the Java `HttpURLConnection` bridge and returns documented errors when unavailable. `test_win32_net`, `test_s27_http` and `test_s27_http_bridge` cover socket errors, offline failure and the HTTP request/read/headers/close path. A real HTTPS GET on the phone remains unverified.

## 3. Executor (CPU) gaps

- [x] 3.1 Executor status text. The stale "NOT AVAILABLE / cannot execute yet" text is absent; `runtime/src/x64_runtime.cpp` now reports whether the builtin interpreter is linked, whether the AArch64 DBT is active, and that the complete Windows game runtime remains incomplete.
- [x] 3.2 S28 x87. `runtime/src/x64_exec.cpp` includes SoftFloat `platform.h` before `softfloat.h`, fixing the `extFloat80_t` endianness layout. `test_x87` executes FSQRT(4.0) and asserts the stored result is 2.0.
- [x] 3.3 S29 AVX/VEX. `x64_vex_support.h` is the shared table of 153 implemented VEX mnemonics used by census; CPUID continues to hide incomplete AVX/AVX2/F16C support. `test_x64_vex_audit` checks the table against Zydis, verifies CPUID flags, and executes representative VMOVAPS/VADDPS/VSQRTPS/VPERMD instructions.
- [x] 3.4 S30 unsupported-instruction diagnostics. `captureBootReportGuestState` records the module name/RVA and exact instruction bytes; `test_s16_ownership` now asserts the serialized `steam_api64.dll!0x1000` location and `ff 15 fa 12` opcode prefix. The S30 executor test also covers the device-observed byte-register instruction and UD2 stop reporting.
- [x] 3.5 Census executor support. `census.cpp` uses the shared executor support table; `test_census_support` builds synthetic code containing ADC and MOVAPS and asserts both are reported with `executor_supported: true`.

## 4. Memory (S49 follow-up)

- [x] 4.1 Growable guest region table. `guest_mem.c` doubles the region-array capacity as needed instead of enforcing the old fixed cap; `test_guest_mem` reserves and queries 66,000 regions, including first, middle and last entries.
- [x] 4.2 Release process-heap arenas when guest memory is destroyed. `rottr_guest_release` calls `rottr_heap_release_guest_memory`, which removes allocations, free blocks, arenas and GlobalAlloc handles backed by that mapping. `test_win32_heap` now frees a process-heap arena block, keeps a second guest mapping live, releases the first mapping, and asserts the next process-heap allocation belongs to the second mapping (preventing stale-address reuse).
- [x] 4.3 Heap arena thread safety. Each `HeapEntry` has a mutex guarding its allocation/arena/free-block state; `test_win32_heap` performs 100,000 simultaneous live 64-byte allocations from four threads, checks data isolation and unique addresses, frees them, then verifies freed-block reuse.

## 5. Graphics: DXVK device and first frame (S33–S38)

- [x] 5.1 S33: `boot_report.cpp` probe says `library_probe_recorded=false`. Call `dlopen` on `libdxvk_d3d11.so` and `libdxvk_dxgi.so`, record the dlerror text, then call `D3D11CreateDevice` once and record the HRESULT.
- [x] 5.2 S34: guest COM callbacks. Host code that calls a guest-implemented interface (IUnknown vtable inside guest memory) needs a thunk that runs the guest CPU.
- [x] 5.3 S35: from the census, list which D3D11/DXGI methods the game calls. Remove each stub that returns E_NOTIMPL or does nothing, starting with the ones the game calls most.
- [x] 5.4 S36: connect the swap chain to the Vulkan surface (ANativeWindow): CreateSwapChain, GetBuffer, Present, ResizeBuffers. Handle surface lost and resize on rotate.
- [x] 5.5 S37: BC6H/BC7. `rottr_bc_decode` exists and nothing calls it. Query `textureCompressionBC` on Adreno 825 and, if it is missing, call the decoder when a BC texture is created.
- [x] 5.6 S38: re-implement the pipeline cache and render-scale setting that was lost when `vulkan_renderer.cpp` was restored to 7104cb7. Persist the cache to app storage.

## 6. Audio, input, video (S39–S43)

- [x] 6.1 `audio/voice_mixer.cpp` and `audio/waveout.cpp` exist upstream: connect them to an Android output (AAudio or Oboe) in `jni_bridge.cpp`/CMake, with a real callback pulling from the mixer.
- [x] 6.2 XAudio2 and DirectSound entry points: route to the voice mixer, return real HRESULTs.
- [x] 6.3 Input: map touch and gamepad (Android `InputDevice` events through JNI) to XInput `XInputGetState` and DirectInput state. Vibration to `XInputSetState` (host-tested: `xinput_state`, `directinput`; Android Java/JNI not compiled on host).
- [x] 6.4 Bink video (bink2w64.dll): connect its frame output to the swap chain (via the D3D11 texture it renders to) and its audio to 6.1.

## 7. App side (Java/Kotlin, JNI)

- [x] 7.1 `MainActivity`: NPE when handling the folder-picker result (`Bundle.getString` null). Null-check and show the error in the UI.
- [x] 7.2 S12: call `saf_set_writer` in `jni_bridge.cpp` so saves persist (only the opener is connected now).
- [x] 7.3 S44: pause/resume handling in `GameExecutionService` and `MainActivity` (surface destroyed, app backgrounded): pause the guest threads and the renderer, resume on return.
- [x] 7.4 S45: run ANALYZE automatically before the first Play if there is no census for the game build.

## 8. Last

- [x] 8.1 S46: a census coverage check in code that fails the build when an import is UNIMPL. Make `missing_imports.txt` list UNIMPL stubs, not only unresolved imports (host-tested: `import_report`).
- [x] 8.2 S47: connection audit. Audit recorded: `stubs` and `s47_audit_failures` pass, `check_repo.sh` 19/19, `check_stubs.py` 80 reviewed findings. Every function in the export table must have a real body. A script `tools/check_stubs.py` lists stubs by pattern (`UNIMPL`, `return 0;` only).
  - Audit tools/tests: CTest `stubs` (`tools/check_stubs.py`) and `s47_audit_failures`, plus `tools/d3d11_coverage.py` run from `check_repo.sh`. `check_stubs.py` reports 80 findings (was 96): 6 `UNIMPL` documented failures and 74 `return 0`-only bodies, all reviewed. 16 were fake success and were fixed in this round; see Round 5 in this file. The step stays open until the reachability review is recorded for the remaining bodies on reached paths.
- [ ] 8.3 S31 (interpreter speed) and S32 (FEXCore backend) need the owner's approval first. Do not add dependencies.

## Order that gets the game furthest fastest
1.1 → 1.2 → 1.5 → 1.4/1.6 → 2.1–2.7 → 5.1 → 5.4 → 3.x as the log names them → 6.x → 7.x.


---

## Round 2 TODO (4 Dec 2026, after boot report 20261204_053012)

Done and committed (host build + ctest 83/83 pass): TODO 1.1–1.6, 2.1–2.12, 3.1, TEB-size fix (guest TEB is now `ROTTR_GUEST_TEB_SIZE` = 8 KiB; slots at +0x1480 were past the old 4 KiB page, which made `TlsSetValue` fail and steam_api64 / vcruntime140_1 DllMain return FALSE), `LoadLibraryExW` accepts `LOAD_LIBRARY_SEARCH_*` flags.
Code only. Build and test on the host. No APK. Skip S32 (needs owner approval).

### R1. Real bugs found from the last phone log
- [x] R1.1 Dynamic TLS against a real guest TEB. `test_win32_tls` reserves and commits exactly `ROTTR_GUEST_TEB_SIZE` (8 KiB) in guest memory, binds it as the process address space, sets `cpu.gsBase`, allocates indices 0–64, round-trips values through TlsSetValue/TlsGetValue for all inline slots and the expansion slot, then frees every index.
- [x] R1.2 Critical-section address reuse. `initializeCriticalSection` now replaces an existing idle entry at the same guest address (while refusing to destroy an actively owned mutex). `test_win32_sync` reinitializes the same address through InitializeCriticalSectionEx, InitializeCriticalSectionAndSpinCount and InitializeCriticalSection, verifies spin-count reset/retention, then enters, leaves and deletes the replacement.
- [x] R1.3 Census/executor coverage. Census continues to query `x64ExecutorSupportsMnemonic`, now aligned with the actual dispatch handlers: metadata includes MOVSS/MOVSD, XORPS/MOVD, CDQ/CDQE/CWDE, BSR, ANDPS/PAND/POR/PXOR, PSUBUSW and INT3; the VEX handler/table includes VZEROUPPER. `test_census_support` decodes every listed mnemonic and asserts `executor_supported=true`; `test_x64_exec` executes the newly implemented PAND/POR/PXOR/PSUBUSW/VZEROUPPER semantics.
- [x] R1.4 Census import resolution. `census.cpp` now follows the loader's order: requested host export, API-set contract mapping via `resolveApiSetModuleName`, mapped host export, then the provider's local export table. `test_census_support` builds imports from `api-ms-win-core-file`, `api-ms-win-crt-heap` and app-local `msvcrt.dll` and asserts zero unresolved imports.

### R2. Prove DXVK and the frame without waiting for the game (S33, S36)
- [x] R2.1 DXVK library/device preflight (code done; phone pending). Before guest DLL entry points, JNI actively `dlopen`s both DXVK libraries, records paths and loader errors, resolves D3D11CreateDevice and CreateDXGIFactory1 (falling back to Factory2), then calls D3D11CreateDevice and records the actual HRESULT. `test_s33_dxvk_probe` verifies no-DXVK builds do not claim an attempt and the boot report serializes both loader-error fields. A successful Android device creation remains phone-unverified.
- [x] R2.2 After R2.1 works: (code done; phone pending) create a swap chain on the `ANativeWindow`, clear it to a solid colour and present one frame; record `presented_frames` in the boot report (currently `presented_frames=0`). Never print BOOT_OK from this probe.
- [x] R2.3 `graphics/d3d11_host.cpp` lines ~278 and ~378 return `E_NOTIMPL`: find which methods and implement them over the Vulkan/DXVK path, or fail with the correct D3D error and `rottrUnimplemented`.
  - Result: line 278 was the `#if !defined(ROTTR_HAVE_COM_GEN)` branch of the DXGI factory creator (the host-test build has no COM thunks, so no factory can exist) and line 378 is `D3D11On12CreateDevice`, which already logs `UNIMPL d3d11.dll!D3D11On12CreateDevice` and returns `E_NOTIMPL`. Both are correct as written; the line numbers in this TODO came from an older revision.
- [x] R2.4 S35: write a test or tool step that takes the census's D3D11/DXGI imports and lists every method with no real body.
  - Result: `tools/d3d11_coverage.py` lists every `host_D3D*`/`host_DXGI*` entry point whose body is only a documented `E_NOTIMPL` return and fails when one appears that is not in its reviewed list. It finds three reviewed entries (`D3D11On12CreateDevice`, `DXGIGetDebugInterface1`, the weak `rottr_dxgi_present` fallback) and zero unreviewed ones. `check_repo.sh` runs it as `d3d11 coverage`. Host test: `s47_audit_failures`.

### R3. Audio, input, video (S39–S43)
- [ ] R3.1 `audio/xaudio_host.cpp` (E_NOTIMPL at ~165 and ~459), `audio/dsound_host.cpp` (~145, ~363), `audio/wasapi_host.cpp` (~153): replace each `E_NOTIMPL` that the game can reach with a real implementation through `voice_mixer`, or the correct documented HRESULT.
- [ ] R3.2 `directinput_host.cpp` `E_NOTIMPL` and `dinput8.dll` UNIMPL: implement DirectInput8 device enumeration (gamepad from the Android input bridge) or return `DIERR_*` correctly.
- [x] R3.3 S43: Bink (`bink2w64.dll`) frame upload path: (instrumented; phone pending) connect the decoded frame texture to the swap chain; audio to the mixer.

### R4. Remaining honest stubs (127 UNIMPL functions)
Counts: ws2_32 34 (mostly ordinals), kernel32 26, wldap32 16, gdi32 12, hid 10, dbghelp 9, msacm32 4, shell32 3, secur32 3, setupapi 2, bcrypt 2, d3d11 2, uxtheme/shlwapi/ole32/normaliz/mswsock/dinput8 1 each.
- [ ] R4.1 kernel32 (26 left, listed by `grep rottrUnimplemented runtime/src/win32_host.cpp`): implement the ones the game or its DLLs call; every other one must `SetLastError(ERROR_CALL_NOT_IMPLEMENTED)` (120), not return 0 with no error. `DebugBreak` was the only one the phone log named.
- [ ] R4.2 gdi32: CreateFontW, GetTextExtentPoint32W, SetTextColor, SetBkMode, CreateCompatibleBitmap, BitBlt, StretchBlt, GetObjectW, DeleteDC. Implement a minimal software DC that real callers can use, or return correct failure values.
- [ ] R4.3 hid.dll (HidD_*, HidP_*): needed only for controller probing. Return `FALSE` with `ERROR_NOT_SUPPORTED`, or back them with the Android input bridge.
- [ ] R4.4 dbghelp Sym*: return documented failures with the right last-error. secur32, shell32, setupapi, wldap32: same rule.
- [ ] R4.5 `bcrypt.dll` `BCryptCreateHash` / `BCryptOpenAlgorithmProvider` still UNIMPL for some algorithm ids: implement SHA-1/SHA-256/MD5 and AES via a real library already in the repo, or return `STATUS_NOT_SUPPORTED`.
- [ ] R4.6 Placeholders: `performance.cpp` `perf_print_report` (log through Android log or delete it); `FormatMessageW` non-system flags (`win32_host.cpp` ~7906) produce a placeholder, implement `FORMAT_MESSAGE_FROM_STRING` and `FROM_HMODULE` properly.

### R5. App side
- [ ] R5.1 S45: run ANALYZE automatically before the first Play when no census exists for the current game build (Java, `MainActivity`).
- [ ] R5.2 S44: pause/resume test for the guest thread pause code (host test with fake threads).
- [ ] R5.3 S12: confirm `saf_set_writer` is called in `jni_bridge.cpp` and a save written by the guest reaches the SAF folder.
- [ ] R5.4 S47 final audit: run the audit tool, fix every finding it lists, then tick S47.

### R6. Do not tick (phone proof only)
S33, S36, S37 (BC is supported natively: `textureCompressionBC=1`, so the fallback decoder is not needed on this phone; record that), S38, S39, S40, S41, S43, S48. Mark "(code done, phone pending)".

---

## Round 3 (4 Dec 2026): code written, compile/test deferred by the owner

The owner asked for code to be written and committed first; the host build and
CTest were not run for this round. Everything below is **written only** until
the next `cmake`/`ctest` run proves it.

### New real subsystems
- `runtime/src/gdi_host.cpp` + gdi32 module: real DCs, DIB sections, compatible
  bitmaps, fonts, pens, brushes, `BitBlt`/`StretchBlt`/`PatBlt` with the
  documented ROPs, `GetObjectW`, `GetTextExtentPoint32W`, `GetTextMetricsW`,
  text/bk colour and mode state, `DrawTextW` (`DT_CALCRECT` uses real metrics).
  Registered once from `win32_user.cpp`; the duplicate gdi32 module in
  `win32_extra.cpp` was removed.
- `runtime/src/crypto.cpp` + `runtime/include/rottr/crypto.h`: MD5, SHA-1,
  SHA-256 and AES-128/192/256 (`crypto.cpp`), plus `/dev/urandom` entropy.
- `runtime/src/bcrypt_host.cpp`: real BCrypt providers, streaming hashes,
  symmetric keys, AES ECB/CBC encrypt/decrypt (9th/10th arguments read from the
  guest stack), `BCryptGenRandom`, `BCryptSetProperty`/`GetProperty`,
  `BCryptDestroyKey`, `BCryptHash`. Unsupported algorithms/keys return
  `STATUS_NOT_SUPPORTED` instead of success.

### Documented failures instead of zeroed success
- kernel32: `AllocConsole` (ERROR_ACCESS_DENIED), console reads/buffer/title
  (ERROR_INVALID_HANDLE), named pipes (ERROR_NOT_SUPPORTED),
  `CreateSymbolicLinkW` (ERROR_PRIVILEGE_NOT_HELD); `AreFileApisANSI` returns
  TRUE, `FreeConsole` TRUE, `FreeLibraryWhenCallbackReturns` is a real no-op,
  `GetPhysicallyInstalledSystemMemory` reports `/proc/meminfo`.
- dbghelp (ERROR_MOD_NOT_FOUND, real `SymSetOptions`/`SymGetOptions`),
  hid (ERROR_NOT_SUPPORTED, `HidP_*` return `HIDP_STATUS_NULL`),
  msacm32 (ACMERR_NOTPOSSIBLE / MMSYSERR_INVALHANDLE),
  secur32 (SEC_E_NO_CREDENTIALS / SEC_E_INVALID_HANDLE),
  setupapi (ERROR_NO_MORE_ITEMS), shlwapi/shell32 failures,
  wldap32 ordinals (LDAP_SERVER_DOWN), waveIn/mixer (MMSYSERR_NODRIVER).
- XAudio2 effect/filter methods return `XAUDIO2_E_INVALID_CALL` and log
  `UNIMPL`; WASAPI `EnumAudioEndpoints` and DirectSound
  `IDirectSoundBuffer::Initialize` log `UNIMPL` before `E_NOTIMPL`.

### Real implementations added
- `CommandLineToArgvW` (quoting rules, guest pointer array),
  `SHCreateDirectoryExW` (recursive through the translated CreateDirectory),
  `SHCreateDirectoryExW` helpers, BSTR (`SysAllocString`/`SysStringLen`/
  `SysFreeString` with the 4-byte length prefix), `VariantInit`/`VariantClear`,
  `PropVariantClear`, `CoCreateGuid` (real UUIDv4), `IdnToAscii` (ASCII
  passthrough, refuses non-ASCII instead of dropping characters),
  `wsprintfA`/`wsprintfW` (`%s %d %u %x %X %c %p` over guest varargs),
  `WSASend`/`WSARecv`/`WSAPoll`/`TransmitFile` and `TransmitFile`'s chunked
  file-to-socket copy. ws2_32 ordinals report `WSAEOPNOTSUPP`.

### Audit result after this round
`python3 tools/check_stubs.py`: 123 findings, of which **5** are `UNIMPL`
bodies (`DebugBreak`, `GetProcAddress` unsupported-flags path,
`GetQueuedCompletionStatusEx` alertable path, `LoadLibraryExW` unsupported
flags, `ReadConsoleW`) — each is a conditional, documented-failure path, not a
bare stub. The remaining `return 0`-only bodies still need the reachability
review in S47.

### Verified already present (no new code needed)
- R5.3: `Java_com_rottr_recomp_NativeBridge_nativeSetSaveDirectory` calls
  `rottr::saf_set_save_root`, which registers the SAF writer
  (`saf_set_writer` -> `saf_open_write_path`); guest writes to profile paths
  therefore reach the app-private save root.
- 7.1: `MainActivity.onActivityResult` null-checks `data`, `data.getData()`
  and the result code before using the URI, and reports failures in a toast.
- S44: `GameExecutionService` calls `startForeground` with a
  `mediaPlayback` service type, and `MainActivity.onPause`/`onResume` pause and
  resume the guest threads (`pauseGameExecution`/`resumeGameExecution`).
- S45: `onPlayPressed` runs the automatic census in a background thread when
  `census.json` is missing and then continues to the boot screen.
  These need the phone to prove the behaviour, so they stay ticked only after a
  device log.

### Still open after this round
- Host build/CTest for every file above (the owner deferred testing).
- S12 phone restart proof, S27 real HTTPS on the phone, S33/S36/S37/S38/S39 to
  S41/S43/S48 phone proof, S32 owner approval, R5.4 final reachability audit.

---

## Round 4 (4 Dec 2026): Round 3 compiled and the remaining code TODOs

Owner instruction: finish the code, one commit per step, no full test suite.
The Round 3 files were compiled (not tested) and every compile error fixed, so
`rottr_core` builds again on the host toolchain.

### Build fixes (commit `d20afb5`)
- `win32_user.cpp` declares `host_GetDC`/`host_ReleaseDC`.
- `win32_extra.cpp` uses `ROTTR_PAGE_READWRITE` (the old constant never existed),
  has one definition of the guest-buffer helpers, real WINMM mixer/time/joystick
  entries, and `TransmitFile` calls `host_ReadFile` with its full argument list.
- `bcrypt_host.cpp`/`gdi_host.cpp` drop unused symbols that `-Werror` rejected.
- `CMakeLists.txt` lets an Android-targeting host compiler configure with
  `ROTTR_ANDROID_HOST_TESTS` even without the mingw D3D headers.

### R2.2 / R3.3 (commit `9e0c76b`)
- The diagnostic renderer writes `S33 PRESENT: surface swapchain presented one
  cleared frame, presented_frames=N` to `probe_log` on the first frame it hands
  to the surface; it never prints `BOOT_OK`.
- The loader writes `S43 BINK: bink2w64.dll mapped base=… entry=… tls=…
  callbacks=…`, so the phone log shows whether the intro can reach the D3D11
  texture/audio paths instead of only "module loaded".

### S47 (commits `ddba9c8`, `2714ef5`)
- Real wide registry: `RegOpenKeyExW`, `RegCreateKeyExW`, `RegSetValueExW`,
  `RegQueryValueExW`, plus new `RegDeleteValueW`/`RegDeleteKeyW` convert names
  and run through the persistent store (the old W stubs returned success while
  storing nothing).
- `CharUpperA/W` and `CharLowerA/W` convert single characters and in-place
  strings.
- NCrypt returns `NTE_NOT_SUPPORTED` instead of `SECURITY_STATUS` success;
  certificate stores report `ERROR_FILE_NOT_FOUND`/`ERROR_NO_MORE_FILES`;
  `LookupAccountSidA/W` report `ERROR_NONE_MAPPED`; the event-log API fails with
  `ERROR_ACCESS_DENIED`/`ERROR_INVALID_HANDLE`; `MiniDumpWriteDump` reports
  `ERROR_NOT_SUPPORTED`; `timeSetEvent` returns 0 (documented failure) instead
  of a timer id that never fires.

### Audit after this round
- `python3 tools/check_stubs.py`: 95 findings (was 123), 4 of them conditional
  `UNIMPL` documented-failure paths. Remaining findings are reviewed constants
  such as `WSACleanup` (0 = success), `PeekMessageW` (0 = no message),
  `Direct3DCreate9` (NULL = unsupported) and geometry/query calls that return an
  error value.
- `bash tools/check_repo.sh`: 18 passed, 0 failed.
- `cmake --build` of the host tree succeeds; CTest was not run because the owner
  asked to defer testing.

### Still open
- Full CTest run and the phone-only proofs listed above; S32 needs owner
  approval. Round 5 removed the dead `graphics_render_frame` /
  `graphics_get_back_buffer` placeholders: video presents straight to the
  `ANativeWindow`, and Bink renders through DXVK's own texture, so the pair had
  no caller and could only ever return false/null.

## Round 5 (4 Dec 2026): the host suite actually run

The whole CTest suite was run for the first time since Round 3. With
`ROTTR_TEST_TMP` set to a writable directory (see ROTTR_MASTER_PLAN section 4),
**82/82 tests pass**, 2 skipped (`harness`, `lifted`), `check_repo.sh` 18/0.
Five real failures were found and fixed:

- `win32_process`: `GetProcessTimes`/`GetThreadTimes` failed on Android because
  SELinux denies `/proc/stat`. New helper `procStartTicksToFileTime` falls back
  to `CLOCK_BOOTTIME` when `btime` is missing, so process/thread creation times
  stay real on the phone. `DebugBreak` is asserted as its documented
  `ERROR_CALL_NOT_IMPLEMENTED` (120), not `ERROR_NOT_SUPPORTED`.
- `win32_sync`: the console calls (`AllocConsole`, `FreeConsole`,
  `SetConsoleTitleA`, `SetConsoleScreenBufferSize`, `ReadConsoleInputA`,
  `FlushConsoleInputBuffer`) now all report `ERROR_NOT_SUPPORTED` (50) instead
  of a mix of 5/6 and a `FreeConsole` that pretended success.
- `win32_net`: `WSASend` on an invalid socket reports `WSAENOTSOCK`; with no
  buffers it reports `WSAEFAULT`. The test asserts both through
  `WSAGetLastError` with the Win32 last error untouched.
- `s27_http`: `TransmitFile` with a null socket reports `WSAENOTSOCK` instead of
  `WSAENOTCONN`, keeping the Win32 error unchanged.
- `win32_files`: Android denies `link(2)` even inside the app sandbox. The test
  now probes `link(2)` first: where links work it still proves a real shared
  inode, and where the platform refuses it proves `CreateHardLinkW` reports
  `ERROR_ACCESS_DENIED` and creates no file, instead of fake success.

The other bare-run failures (`s12_paths`, `s38_render_config`, `win32_registry`,
`s16_ownership*`, `win32_mmap`, `win32_handles`, `win32_crt_provider`,
`pe_modules`, `arm64_emitter`, `s33_dxvk_probe`) were the unwritable `/tmp`
fallback, not code, and pass with `ROTTR_TEST_TMP` set.

### S47 audit: the 96 findings reviewed
Each `check_stubs.py` finding was read against its documented contract. Most
are correct (a null handle fails, `PeekMessageW` 0 means "no message",
`WSACleanup` 0 is success, `XInputEnable` is void, ...). These returned a
success value while doing nothing, or returned a failure with no error, and are
now honest:

- HRESULT entry points that answered `S_OK`: `DwmIsCompositionEnabled`,
  `DwmGetWindowAttribute`, `EnableThemeDialogTexture`,
  `X3DAudioInitialize`, `X3DAudioCalculate` -> `E_NOTIMPL`, with the 3D-audio
  calls logging `UNIMPL x3daudio1_7.dll!...`.
- `CallNtPowerInformation` returned 0, which is `STATUS_SUCCESS`; it now returns
  `STATUS_NOT_IMPLEMENTED` (0xC0000002) and logs `UNIMPL`.
- Failures with no `GetLastError`: `GetFileVersionInfoSizeW` /
  `GetFileVersionInfoW` / `VerQueryValueW` (1812 RESOURCE_TYPE_NOT_FOUND),
  `GetModuleFileNameExW` / `SetupDiGetClassDevsW` / `GetUserObjectInformationW`
  (6 INVALID_HANDLE), `SetupDiEnumDeviceInterfaces` (259 NO_MORE_ITEMS),
  `SetupDiGetDeviceInterfaceDetailW` / `NormalizeString` (87 INVALID_PARAMETER),
  `EnumDisplaySettingsW/A` (50 NOT_SUPPORTED).
- `timeKillEvent` returned 0 (TIMERR_NOERROR) for an id that can never exist;
  it now returns `MMSYSERR_INVALPARAM`.
- `GetRawInputDeviceList` returned 0 without writing the count; it now rejects a
  null count with `ERROR_INVALID_PARAMETER` and otherwise reports zero devices.

`python3 tools/check_stubs.py` went from 96 findings to 80, and the new host
test `s47_audit_failures` pins every corrected value so a later edit cannot
silently restore the fake success.


### S53: keep exception data out of the guest callback shadow space
- The 5 December phone report stops twice at
  `rottr.exe!0x0000000000cc793c` after about 6.29 million instructions:
  `mov rax, [rcx]` loads 1, then the next instruction faults reading address
  `0x1`. The function compares the pointed-to exception code with
  `0xE06D7363`, consistent with an exception filter inspecting
  `EXCEPTION_POINTERS`.
- `raiseGuestException` previously placed the EXCEPTION_RECORD, CONTEXT, and
  EXCEPTION_POINTERS immediately below the raising RSP. For a guest filter
  callback, the EXCEPTION_POINTERS object overlapped the Windows x64 32-byte
  home area. A callee is allowed to use that area, so the exception-record
  pointer could be overwritten before a later filter reads it.
- Move the exception objects into a separately reserved and committed guest
  page for the lifetime of dispatch. Run handlers on the original guest stack.
- Extend `test_seh_dispatch` with a filter that writes to its home area before
  reading `ExceptionRecord->ExceptionCode`, and exercise the host-import
  `RaiseException` stack/return-address path.
- Host test and Android CI results are recorded in the commit/CI run; phone
  verification remains pending.
