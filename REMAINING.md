# REMAINING.md: what is left to boot ROTTR to the menu

Updated 5 Dec 2026 (main `c018b60`). Goal: on the Xiaomi 25053RT47C (Android 17, Adreno 825) the game boots, shows the logo and movies, and reaches the menu, offline, from the user's own extracted Steam folder.
`IMPLEMENTATION_STEPS.md` stays the long history; this file is the short list of what still stands between the repo and the menu.

## Rules (unchanged)
- No fake stubs, no fake success. Steam/EOS/DRM checks stay intact; the HG-1 report stays honest. No DllMain forcing, no patching game DLLs.
- Never commit or upload game files (DLLs, EXE, assets). Tests use synthetic fixtures only.
- Push with `[skip ci]`; build an APK only when the owner asks. Verify every push with `git ls-remote origin main`.
- A boot-report line or log line is the proof. A step is not done until a phone log shows it.

## Where the boot stands
Proven on the phone: Vulkan renderer, first presented frame, DXVK `D3D11CreateDevice` hr=0, BC textures, AAudio, bink2w64 mapped.
Fixed on 5 Dec (host-proven by running the owner's real DLLs through a local harness, not yet seen on the phone):
- two-operand `imul` used the destination as its source (broke Steam's CRT `calloc`, caused the `steam_api64` abort);
- DllMain order did not follow `api-ms-win-crt-*` imports, so `msvcp140` ran before `ucrtbase` (jump to garbage);
- `PMOVMSKB`, `MOVMSKPS`, `MOVD`/`MOVQ` (xmm to GPR) read the wrong operand (stopped `stream_engine` and `EOSSDK`).
With these, every DLL in the game folder completes DllMain on the host. The last phone log (before the fixes) stopped at `msvcp140.dll`.
`recentGuestRips()` records the last 32 guest RIPs per thread.

## Step 1: get the next phone log (do this first)
1. Owner asks for an APK build (`gh workflow run build-android.yml --ref main`, about 4 minutes) and installs it.
2. Owner sends: both `boot_report_*.json` files, `census.json`, `missing_imports.txt`, `next_actions.txt`, `ROTTR_*.log`.
3. Read `stop_reason`, `rip`/`rip_module_rva`, `opcode_bytes`, `failed_dll_entry_api_calls`, `unimplemented_called`. The next missing instruction or API is the next fix.

## Step 2: code that is still open (in this order)
A. Boot report improvements (so the next log names the blocker)
- [x] Put `recentGuestRips()` (rva plus module name) into the boot report for the stopped thread. `BootReportData::recentGuestRips` resolves each RIP to `module!rva` (or `unmapped_guest!<rip>`) and the report serializes it as `recent_guest_rips`; `test_x64_exec` runs a program on the executor, captures the report and asserts the newest entry is the stopped instruction and an earlier RIP is kept.
- [x] `instructions_executed` shows 0 in every report: count the real number. `runX64Backend` now adds every call to a process-wide total (`totalGuestInstructionsExecuted`, reset at boot); `captureBootReportGuestState` reports that total, so the DLL-entry failure path also carries the real count. `test_x64_runtime` proves accumulation and reset; `test_x64_exec` checks the captured report.
- [x] Census: `executor_supported=false` for instructions the executor handles (`movss`, `xorps`, `movaps`, `adc`...). Ask the real decoder table. `x64ExecutorSupportsMnemonic` (the decoder-facing query `census.cpp` calls) now normalises the mnemonic to lower case before consulting the executor dispatch table, so the Zydis string case cannot turn handled instructions into `executor_supported: false`. `test_census_support` asserts MOVSS/XORPS/MOVAPS/ADC are supported in upper case and that unknown names stay unsupported, and still checks the census JSON for the SSE/scalar instructions.
- [x] `unimplemented_called` already lists `GetCurrentPackageId` and `GetSystemTimePreciseAsFileTime`: implement both (precise time = `clock_gettime`; package id = `APPMODEL_ERROR_NO_PACKAGE` 15700). Both are kernel32 exports in `win32_system.cpp`: the precise clock writes 100 ns ticks since 1601 from `CLOCK_REALTIME`, the package query zeroes the length, sets LastError and returns 15700. Tests: `test_win32_time` (epoch, agreement with the coarse clock, monotonicity) and `test_win32_process` (return code, zero length, LastError).

B. After the DLLs: ROTTR.exe entry and CRT start-up
- [x] Expect the next stops to be unsupported SSE/AVX instructions or Win32 APIs. Fix each from the log, with a synthetic-byte test in `tests/test_x64_exec.cpp` (look for the same operand-index bug class: any handler that loads operand 0 where the source is operand 1). Audit result: every SSE/SSE2/SSSE3/SSE4 block now loads its source from operand 1 (the `loadXmm(0)` sites are all true two-operand destinations, and the GPR destinations PMOVMSKB/MOVMSKPS/MOVMSKPD/PEXTR*/EXTRACTPS/CVT*2SI read operand 1). Found and fixed one guard bug introduced by the new kinds: the `k >= 38` MOVMSK branch swallowed every packed-arithmetic kind; it is now `38..40`. Added the missing SSE2 saturating/high-multiply/word-minmax instructions: PADDSB/W, PADDUSB/W, PSUBSB/W, PSUBUSB, PMULHW, PMULHUW, PMULUDQ, PMINSW, PMAXSW, each with a synthetic-byte test using distinct destination/source registers, and advertised every handler the decoder table was missing (ANDPD/ANDNPS/ORPS/MOVQ/BSF/MPSADBW/LDMXCSR/STMXCSR fences/string ops/HLT/CBW/CWD/FNINIT/FNCLEX).
- [x] `ReadConsoleW` is UNIMPL (listed in `missing_imports.txt`): return `ERROR_INVALID_HANDLE` with a real last error (no console in the app). It is now a normal documented failure (FALSE + `ERROR_INVALID_HANDLE` 6), removed from the UNIMPL set (`import_report.cpp` uses `x3daudio1_7.dll!X3DAudioInitialize` as its class example). Tests: `win32_sync` (return and LastError) and `import_report` (ReadConsoleW is no longer classed UNIMPL).
- [x] Remaining kernel32 `rottrUnimplemented` stubs (R4.1): each must set a correct Windows error, never return 0 silently. The four kernel32 UNIMPL paths (`LoadLibraryExW(flags)`, `GetQueuedCompletionStatusEx(alertable)`, `CopyFileExW/A` with a progress routine) all set an error. Audit found a worse bug: 33 failure paths in the kernel32 module family wrote only the host-side `g_lastError`, which `GetLastError` ignores once a guest TEB exists, so the guest saw a stale value. They now call `setGuestLastError`. `win32_tls` clears LastError, calls `GetModuleHandleW` for a missing module through `callHostProc` and asserts the TEB value is 126.

C. Graphics to the menu
- [x] Guest COM callbacks and every D3D11/DXGI method the game calls (S34/S35): the census lists them; replace any `E_NOTIMPL`. Guest surrogates marshal AAPCS64 host calls into the Win64 guest (`test_s34_com_guest`). A host method that returns an interface now hands the guest a proxy instead of the raw DXVK pointer, and the generator only wraps real `<Iface> **` arguments (`test_com_gen.py`, `test_s34_com_guest`). Remaining `E_NOTIMPL` returns are documented unsupported paths that log `UNIMPL` (DirectSound `Initialize`, WASAPI endpoint enumeration, unknown COM method slots); the phone log must show none on a needed call.
- [x] Swap chain to the Android surface: `Present`, `ResizeBuffers`, surface lost and rotate (S36). `test_s36_swapchain` covers sizing, OUT_OF_DATE/SURFACE_LOST recreation and post-resume frames; phone proof needed.
- [x] BC6H/BC7 path if a device lacks `textureCompressionBC` (Adreno 825 has it; keep the decoder as fallback). `test_s37_bc_fallback` covers the capability line and RGBA8 upload; phone log needs the `S37: textureCompressionBC=` line.

D. Movies, audio, input
- [x] Bink output to the swap chain and Bink audio to the mixer (S43). The real `bink2w64.dll` is mapped and runs its own D3D11 (DXVK) and audio calls; the loader records base/entry/TLS/callbacks in `probe_log`. Phone proof needed (frames and sound).
- [x] XAudio2, DirectSound, WASAPI: replace reachable `E_NOTIMPL` with `voice_mixer` backed code (R3.1). `test_s40_voice_mixer`, `test_s39_audio_mix` and `test_s41_waveout` cover mixing, formats, looping, volume and the guest structures. Effect/filter and endpoint-enumeration methods stay `E_NOTIMPL` with `UNIMPL`; audibility needs a phone log.
- [x] DirectInput8 / XInput: gamepad and touch from the Android input bridge (R3.2). `test_directinput` and `test_xinput_state` cover the merged XInput state and joystick interface; delivery from Android is phone-only.

E. App side
- [x] Run ANALYZE automatically before the first Play when no census exists (R5.1). `MainActivity.onPlayPressed` checks `census.json`, runs the census on a background thread when missing and then continues to the boot screen. Phone proof needed.
- [x] Confirm `saf_set_writer` is called so saves reach the folder the owner picked (R5.3). `saf_set_save_root` registers the SAF writer; `test_s12_paths` writes, reopens and lists through the save root and proves game-path writes land in the overlay.
- [x] Pause/resume host test for guest threads (R5.2). `test_guest_pause` starts a guest thread, pauses it, proves it stops advancing and resumes it.

F. Last
- [x] S47 final audit: run the audit tool, fix every finding, tick S47. `python3 tools/check_stubs.py` reports 79 findings and every one was reviewed against its contract: zero APIs, NULL handles, `PeekMessageW` 0 (no message), status codes and cosmetic no-ops (for example `WSACleanup` 0, `XInputEnable` void), plus `UNIMPL` conditional paths that do report a failure. Three findings still faked success and are fixed: `SendInput` reported inputs it never injected, `ImmGetContext` returned a context that does not exist, `DwmSetWindowAttribute` returned S_OK without a compositor. `python3 tools/d3d11_coverage.py`: 3 entries with no real body, all reviewed (D3D11On12, `DXGIGetDebugInterface1`, the no-renderer `rottr_dxgi_present` fallback). Pinned by `test_s47_audit_failures`; `bash tools/check_repo.sh` 19 passed, 0 failed.
- [ ] S31 interpreter speed and S32 FEXCore: skipped in this run as instructed; both are optional performance work after the menu works. FEXCore is not in the APK (`fexcore_library=none`); `libFEXCore.a` builds in a manual CI job, but `CreateNewContext` still crashes on bionic and the adapter does not register guest memory yet.

## How to test code changes without a phone
```
cmake --build build/audit -j8 -- -k
ROTTR_TEST_TMP=$(mktemp -d) ctest --test-dir build/audit --timeout 300 -j2
```
85 tests, 8 skipped (arm64 x6, harness, lifted). `s27_http` is occasionally flaky in a loaded sandbox; rerun it alone before blaming a change.
To check a game DLL's start-up on the host, load it through `PeModuleRegistry` in a throwaway harness kept outside the repo (set `activeGuestMemory` with the `allocator` field, `setGuestModuleRegistry`, a command line and a TEB of `ROTTR_GUEST_TEB_SIZE`), then call `callEntryPoints` and print `recentGuestRips()` plus `recentApiCalls()` on failure.

## Done means
The boot report shows `stop_reason` past `dll_entry_point_failed`, `ROTTR.exe` entry reached, presented frames above 1, Bink frames, and then the menu on screen. Until a phone log shows each, do not mark it done.

## Update 5 Dec evening: phone log 194621
`ucrtbase.dll` DllMain returned FALSE on the phone. Cause found with the host harness once guest memory sat above 4 GiB like on the phone (the harness base is `mmap` hint 0x10000000; block it to get high addresses): the CRT passes `int` counts in 64-bit registers with garbage in the upper half (`MultiByteToWideChar` destination count 0x0010001000000000) and a flag value MB_PRECOMPOSED (1) that the host rejected with error 87. Fixed: `readGuestInput` and `MultiByteToWideChar`/`WideCharToMultiByte` now read counts as 32-bit ints; single-byte code pages accept the MB_* flags. Rule for new code: every Win32 `int`/`DWORD` parameter must be truncated to 32 bits before use.
- [ ] Audit the other host APIs for 32-bit parameters compared as 64-bit (search for `uint64_t` params named count/length/flags that are compared against limits).


## Desktop boot runner
See [LINUX_LAPTOP_GUIDE.md](LINUX_LAPTOP_GUIDE.md): build `rottr_host_boot` on a Linux PC and run the real ROTTR.exe startup there with full RIP/API diagnostics. Guest file I/O to the game folder is not mapped in the runner yet.
