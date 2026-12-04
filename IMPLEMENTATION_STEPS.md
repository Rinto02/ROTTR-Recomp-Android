# ROTTR: Implementation Steps

What is left to implement in the code, in working order. The checklist and progress marks are in [AGENTS.md](AGENTS.md). Setup, checks and the APK build are in [ROTTR_MASTER_PLAN.md](ROTTR_MASTER_PLAN.md).

## How this list was made
Audited at commit `a651c74` (app code same as `f871281`) on 1 Dec 2026:
- The old Markdown files in Git history were used to find candidate gaps. Where they disagreed with the code, the code won.
- Function presence was checked against the export table of a compiled x86-64 host build. Android-only graphics, audio and input modules were checked by reading source.
- Host tests on that build: 52 registered, 8 skipped, 43 passed, 1 failed (see S01).
- Constant results for `timeGetTime`, `BCryptCreateHash` and `BCryptDecrypt` were confirmed by calling them. Other behaviour findings come from reading the code.

**Limits:** this isn't proof that nothing else is missing. Function names below come from the old plans; the game's real list is on the phone (S04). Items based on "no match found" come from text searches. Finishing every step doesn't guarantee that the game boots. The order is a judgement; a phone boot report overrides it.

**Old claims that are out of date (don't redo):** DXVK is in the APK. `GetDriveTypeA`, `SetThreadAffinityMask`, `GetLogicalProcessorInformation`, `GetProcessAffinityMask`, `CreateMutexA`, `PeekNamedPipe` are registered. `CreateProcess` fails explicitly. PEB `ProcessHeap` is written. `BCryptGenRandom` fills or fails, and `WinVerifyTrust` doesn't report trust.

## Phase 0. Baseline

### S01. Make the `win32_crt_provider` test independent of directory order
- **Where:** `runtime/src/win32_host.cpp` (`host_FindFirstFileW`, `host_FindNextFileW`), `tests/test_win32_crt_provider.cpp`
- **Do:** Found in this audit: the test failed with "WIN32_FIND_DATAW must carry the file size" on one x86-64 machine and passes in CI. It expects the first entry to be the 5-byte file, but entries come back in unsorted `readdir` order. Return entries in a stable, case-insensitive sorted order (as NTFS does) for both disk and SAF listings.
- **Done when:** The test passes repeatedly with a fresh and a reused `ROTTR_TEST_TMP`, without weakening its checks.

### S02. Record the initial host/CI baseline
- **Where:** `CMakeLists.txt`, `.github/workflows/build-android.yml`
- **Do:** Run the desktop CMake host configure/build and CTest suite; inspect the Android CI workflow result and record any failures.
- **Done when:** Host test results and the latest APK workflow result are recorded. The former mobile-shell setup and checks have been removed.

### S03. Get the phone evidence
- **Where:** `ROTTR-logs/` on the phone
- **Do:** Install the latest APK, tap Play, and collect the newest log, `boot_report_*.json`, `next_actions.txt` and `missing_imports.txt`.
- **Done when:** The first `BOOT_FAIL` or `BOOT_OK` line is recorded. **If it names a blocker, do that step (or fix that blocker) before continuing in order.**

### S04. Implement the real missing imports
- **Where:** `missing_imports.txt`, matching `runtime/src/win32_*.cpp`
- **Do:** This file is the authoritative list for the game. The last recorded count was 564 unresolved (before later fixes), far more than the functions named in this document. Add each reached or load-blocking import as a new row under "Added from device logs" in `AGENTS.md`.
- **Done when:** Every import is implemented, or fails with a documented error and an `UNIMPL` log, with a test. No success stubs.

## Phase A. Wrong results in existing code
These functions exist but return false or dead values. They can mislead the game without producing a missing-import error.

### S05. Make `timeGetTime` a real clock
- **Where:** `runtime/src/win32_extra.cpp` (`host_timeGetTime`, `host_timeEndPeriod`)
- **Do:** It always returns 0 (confirmed by running it). Return monotonic milliseconds, consistent with `GetTickCount`. Keep timer-resolution calls cosmetic with correct return codes.
- **Done when:** A test shows the value advances across a sleep.

### S06. Fix crypto calls that report success without working
- **Where:** `runtime/src/win32_extra.cpp`
- **Do:** `BCryptOpenAlgorithmProvider`, `CreateHash`, `HashData`, `FinishHash`, `DestroyHash`, `GenerateSymmetricKey`, `Encrypt`, `Decrypt`, `CloseAlgorithmProvider` and the `NCrypt*` functions return 0 (success). Implement them with a real library already available to the project (ask before adding one), or return the documented error status. Leave `BCryptGenRandom` and `WinVerifyTrust` as they are: they already fill or fail.
- **Done when:** Tests use known vectors, or assert the failure status.

### S07. Fix `GetFileInformationByHandle`
- **Where:** `runtime/src/win32_host.cpp`
- **Do:** It ignores the handle, zero-fills the structure and returns success. Fill attributes, times, size, link count and file index from the real handle (disk and SAF); fail with `ERROR_INVALID_HANDLE` otherwise.
- **Done when:** Test checks real size, times and a bad handle.

### S08. Fix named-pipe failure values
- **Where:** `runtime/src/win32_host.cpp` (`host_CreateNamedPipeA/W`)
- **Do:** They return 0, but Windows signals failure with `INVALID_HANDLE_VALUE`, so a caller can treat the failure as a valid handle. Return -1 and keep the error code.
- **Done when:** Test asserts -1 and the last error.

### S09. Remove fake success from `D3DCompile`
- **Where:** `runtime/src/graphics/d3d11_host.cpp`
- **Do:** With `ROTTR_HAS_VKD3D_SHADER` it returns `S_OK` without producing output. Without it, it fails. Either produce a real output blob or fail in both builds. Adding vkd3d-shader is a new dependency: ask first. Determine from the boot report whether the game calls it at all; DXVK itself accepts already-compiled DXBC.
- **Done when:** No path returns success without output.

### S10. Audit the remaining constant-return functions
- **Where:** see the review list at the end of this file
- **Do:** For each name: compare with the Windows contract, then implement it, make it fail correctly, or record why a constant is right (cosmetic or truly no-op). Start with the ones the boot log shows as called, then memory/SEH (`RtlAddFunctionTable`, `RtlCaptureStackBackTrace`), strings/COM data (`SysAllocString`, `Variant*`, `SafeArray*`), input (`GetKeyState`, `GetAsyncKeyState`) and display enumeration (`EnumDisplay*`).
- **Done when:** Every name in the list has a decision; changed behaviour has a test.

### S11. Review handle creation with a null file name
- **Where:** `runtime/src/win32_host.cpp` (CreateFile path, about line 1878)
- **Do:** A null name currently returns a new handle. Windows fails this call. Check A and W callers, then return `INVALID_HANDLE_VALUE` with an error.
- **Done when:** Test for null name.

## Phase B. Files, saves and process startup

### S12. Translate Windows paths and make saves persist
- **Where:** `runtime/src/win32_host.cpp`, `win32_user.cpp`, `win32_registry.cpp`, `saf_fs.cpp`, `jni_bridge.cpp`
- **Do:** Documents is reported as `C:\Users\Player\Documents`. In the reviewed CreateFile path, a name not found in the SAF index goes to `fopen` unchanged, and no SAF writer is ever registered (`saf_set_writer` has no caller). First trace all path entry points. Then map virtual drive, Documents and AppData paths to a writable app directory, with a save overlay over the read-only game folder.
- **Done when:** Test creates, writes, reopens and lists a file under Documents; nothing is written into the game folder; a phone run keeps it after restart.
- **Result:** `runtime/include/rottr/saf_fs.h` exposes `PathTranslation` and `saf_translate_path`; profile paths (Documents, AppData, Saved Games) map below `ROTTR_SAVE_DIR`, and game paths map below `<ROTTR_SAVE_DIR>/overlay`, preferring an overlay copy on read. `saf_set_save_root` registers the writer, `jni_bridge` sets the app-private directory from `MainActivity`, and the registry file now follows the same root. CreateFile honours CREATE_NEW/ALWAYS/OPEN_EXISTING/OPEN_ALWAYS/TRUNCATE_EXISTING, Delete/CreateDirectory/RemoveDirectory/GetFileAttributes/Move/Copy and FindFirst/FindNext all translate. `tests/test_s12_paths.cpp` writes, reopens and lists Documents, writes through the registered SAF writer, reads a game file, and proves a game-path write lands only in the overlay. Phone restart persistence remains to be observed.

### S13. Add the missing file functions
- **Where:** `runtime/src/win32_host.cpp` registration table
- **Do:** Not in the export table: `RemoveDirectoryA` (code exists, only needs registering), `CreateDirectoryA`, `GetFullPathNameA`, `MoveFileExA`, `CopyFileExA`, `CopyFileExW`, `GetFileInformationByHandleEx`, `HasOverlappedIoCompleted`, `GetQueuedCompletionStatusEx`, `AllocConsole`, `FreeConsole`. (`HasOverlappedIoCompleted` is a macro in the Windows SDK; add it only if an import asks for it.)
- **Done when:** Each resolves from `kernel32.dll` and has a test.

### S14. Complete shared-user data
- **Where:** `runtime/src/jni_bridge.cpp`, `guest_mem.c`, `x64_exec.cpp`
- **Do:** A page is allocated at another address with fields written once. Guest code reading the fixed Windows address `0x7FFE0000` has no mapping. Provide that guest address (mapping or executor address translation) and keep tick, interrupt and system time updated. Check each field offset against the Windows layout while doing this.
- **Done when:** A guest-code test reads `0x7FFE0000` and sees time advance.
- **Result:** `runtime/src/kuser_shared.cpp` now owns the page. Fields use the Windows 10 x64 offsets (previously the OS version and processor fields landed inside `NtSystemRoot`), and an updater thread refreshes the tick count, interrupt time, system time and time-zone bias every 15 ms. `tests/test_kuser_shared.cpp` reads `NtMajorVersion` and `TickCountLow` from guest code at the fixed address and sees the tick advance.

### S15. Complete PEB and TEB fields
- **Where:** `runtime/src/jni_bridge.cpp`, `pe_loader.cpp`, `win32_host.cpp`
- **Do:** Startup writes TEB `0x08`, `0x10`, `0x30`, `0x58`, `0x60` and PEB `0x10`, `0x20`, `0x30` plus loader lists. No write was found for TEB `ClientId` or `LastErrorValue`, or PEB processor count and OS version. Also confirm the loader lists update after `LoadLibrary` (the old ledger said they did not), and apply the TEB fields to every thread.
- **Done when:** Tests read these fields from guest memory on the main and a second thread, and after loading a DLL.
- **Result:** `initializeGuestTeb` writes the full Windows x64 TEB for the main thread and every created thread (stack bounds, `Self`, `ClientId`, TLS vector, PEB, `LastErrorValue`), and `initializeGuestPebOsVersion` writes the PEB at the documented offsets (0xB8 processor count, 0xBC `NtGlobalFlag`, 0x118/0x11C/0x120/0x124 version). The old writer put the version fields at 0xA4-0xAC, inside `UnicodeCaseTableData`, and `NtGlobalFlag` at 0x68, which is `ApiSetMap`; the TEB `Self` pointer was also written to 0x00, the exception chain. `GetThreadId` returned a constant 1 and now reports the handle's guest thread id. `refreshPebLoaderData()` republishes the loader lists in the block reserved at startup (`pebLoaderDataCapacity()` keeps 64 KB of headroom), and `loadModule` calls it after a successful load. `tests/test_s15_peb_teb.cpp` covers main-thread fields, guest `gs:`-relative reads and a created thread's `ClientId`. The "new module appears in the lists after LoadLibrary" path is not yet covered by a test.

### S16. Report the Steam/EOS ownership gate
- **Where:** `runtime/src/boot_report.cpp`, loader
- **Do:** No `HG-1` line exists in the code. When `SteamAPI_Init` or EOS initialization fails, record `HG-1: ownership check could not be satisfied legitimately`. Do not bypass, emulate or patch anything.
- **Done when:** Test of the report line; real DLL behaviour unchanged.
- **Result:** `noteOwnershipGateUnavailable()` records one `HG-1: ownership check could not be satisfied legitimately (<dll>: <reason>)` line, prints it, and the boot report carries it in a new `ownership_gate` field. `loadModule` raises it when a Steam/EOS module (`steam_api*`, `steamclient*`, `eossdk*`, `eos_*`) is missing or fails to load. Nothing emulates or bypasses the check. `tests/test_s16_ownership.cpp` loads a synthetic `steam_api64.dll` whose DllMain returns FALSE, checks boot continues with the HG-1 line naming that real failure, confirms `SteamAPI_Init` stays unresolved, and reads the line back from `report.json`. The later TLS-rejection and local-file commits were audited and add no faked ownership result.

### S17. Report optional hardware as absent
- **Where:** loader and host modules
- **Do:** Optional DLLs (VR, eye tracking) fail to load without their own report entry. Log a clear no-device result.
- **Done when:** Boot report names the DLL and result.

## Phase C. Threads, synchronization and processes

### S18. Add the missing synchronization functions
- **Where:** `runtime/src/win32_host.cpp`
- **Do:** Missing: `CreateMutexW`, `CreateMutexExW`, `OpenMutexW`, `CreateSemaphoreW`, `CreateSemaphoreExW`, `CreateWaitableTimerA`, `CreateWaitableTimerW`, `CreateWaitableTimerExW`, `SetWaitableTimer`, `SignalObjectAndWait`, `InitOnceBeginInitialize`, `InitOnceComplete`, `SwitchToThread`.
- **Done when:** Multi-thread tests including named objects and timeouts.

### S19. Add thread pools and timer queues
- **Where:** `runtime/src/win32_host.cpp`
- **Do:** Missing: `CreateThreadpoolWork`, `SubmitThreadpoolWork`, `WaitForThreadpoolWorkCallbacks`, `CloseThreadpoolWork`, `CreateThreadpoolTimer`, `SetThreadpoolTimer`, `CreateThreadpoolWait`, `SetThreadpoolWait`, `CreateTimerQueue`, `CreateTimerQueueTimer`, `DeleteTimerQueueTimer`, `QueueUserWorkItem`, `RegisterWaitForSingleObject`, `UnregisterWaitEx`, plus the related wait/close calls the game imports.
- **Done when:** Tests run guest callbacks and shut down cleanly.

### S20. Add cross-thread context
- **Where:** `x64_bridge.cpp`, `x64_runtime.cpp`, `win32_host.cpp`
- **Do:** Missing: `GetThreadContext`, `SetThreadContext`. Needs a registry of per-thread CPU states, read only while the target is stopped at a safe point.
- **Done when:** Suspend, read, change and resume test.
- **Result:** Both calls were `UNIMPL` stubs. Every created thread now publishes its register file (`g_threadStates`) and registers a safepoint for its whole run, so `SuspendThread` really parks it; `GetThreadContext`/`SetThreadContext` read and write the Windows x64 CONTEXT (segments, EFlags, Rax-R15, Rip, XMM0-15) only while the thread is parked, and refuse a running or unknown handle with `ERROR_INVALID_PARAMETER`. Safepoint registration became reference counted so a nested host call no longer unregisters the thread. `tests/test_s20_thread_context.cpp` suspends a looping guest thread, reads it, writes a new Rax/Rip, resumes and checks the thread exits from the redirected Rip.

### S21. Add topology and fiber functions
- **Where:** `win32_host.cpp`, `win32_system.cpp`
- **Do:** Missing: `SetThreadDescription`, `GetLogicalProcessorInformationEx`, `GetNumaHighestNodeNumber`, `GetCurrentProcessorNumber`, `ConvertThreadToFiberEx`, `CreateFiberEx`. `SwitchToFiber` exists but logs `UNIMPL` and does not switch: implement real context switching in the CPU backend. Check the existing `SetThreadAffinityMask` against its contract.
- **Done when:** Fiber switch round-trip test.
- **Result:** Real fiber switching implemented in win32_host.cpp (ConvertThreadToFiberEx, CreateFiberEx, SwitchToFiber with executor redirect via setHostCallRedirect). SetThreadDescription/GetThreadDescription keep per-thread names; GetCurrentProcessorNumber reads /proc/self/stat; GetLogicalProcessorInformationEx reports one entry per online CPU; GetNumaHighestNodeNumber reports node 0. Also fixed a latent off-by-one in x64_bridge (R8/R9 were read from gpr[9]/gpr[10] instead of gpr[8]/gpr[9]) and in win32_host thread invocation and describeUnimplementedImportTrap. tests/test_s21_fibers.cpp passes (counter=2, done=1, topology/description assertions). Host suite: 60 tests, 0 failures.

### S22. Add the missing pipe functions
- **Where:** `win32_host.cpp`
- **Do:** Missing: `ConnectNamedPipe`, `DisconnectNamedPipe`, `CallNamedPipeA`, `CallNamedPipeW`, `TransactNamedPipe`, `WaitNamedPipeW`. Documented failure is acceptable on Android. `CreateProcess` already fails explicitly.
- **Done when:** Each returns its documented failure value.
- **Result:** `ConnectNamedPipe`, `DisconnectNamedPipe`, `CallNamedPipeA/W`, `TransactNamedPipe` and `WaitNamedPipeA/W` return 0 and set the documented error (`ERROR_INVALID_HANDLE` for a handle-addressed call, `ERROR_FILE_NOT_FOUND` where no pipe exists) instead of a bare `UNIMPL` return of 0 with a stale last error. `DisconnectNamedPipe` and `CallNamedPipeW` were missing and are now exported. `tests/test_s22_pipes.cpp` checks resolution and every failure value.

## Phase D. Other Windows libraries

### S23. ADVAPI32
- **Where:** `win32_extra.cpp`, `win32_registry.cpp`
- **Do:** Missing: `RegOpenKeyExW`, `RegQueryValueExW` (A forms exist), `GetUserNameW`, `OpenProcessToken`, `GetTokenInformation`, `LookupAccountSidA`, `LookupAccountSidW`, `CryptAcquireContextA`, `CryptAcquireContextW`, `CryptGenRandom`, `CryptReleaseContext`, `RegisterEventSourceA/W`, `ReportEventA/W`, `DeregisterEventSource`. Check every W registry form the game imports. Also confirm each function is registered under `advapi32.dll` (`GetUserNameA` is currently under `kernel32.dll`).
- **Done when:** Resolve by the correct DLL name; tests for success and failure.
- **Result:** Added GetTokenInformation, LookupAccountSidA/W, RegisterEventSourceA, ReportEventA (honest failures/no-op where appropriate); registered GetUserNameA under advapi32.dll (kept under kernel32 too); all S23 names resolve under advapi32.dll. tests/test_s23_advapi.cpp passes.

### S24. DBGHELP and OLE
- **Where:** `win32_extra.cpp`, `win32_com.cpp`
- **Do:** Missing: `SymCleanup`, `SymFromAddr`, `SymGetLineFromAddr64`, `SymSetOptions`, `SymGetModuleBase64`, `CoCreateGuid`, `StringFromGUID2`. `CLSIDFromString` and `StringFromCLSID` only return failure.
- **Done when:** Real result or documented failure.

### S25. HID, MSACM32, IPHLPAPI, WINMM
- **Where:** `win32_extra.cpp`
- **Do:** Missing: `HidD_GetHidGuid`, `HidD_GetAttributes`, `HidD_GetPreparsedData`, `acmStreamOpen`, `acmStreamConvert`, `acmStreamClose`, `GetAdaptersAddresses`, `timeGetDevCaps`, `joyGetNumDevs`.
- **Done when:** Honest no-device or real result.

### S26. WS2_32
- **Where:** `runtime/src/win32_net.cpp`
- **Do:** Missing: `select`, `ioctlsocket`, `setsockopt`, `getsockopt`, `bind`, `listen`, `accept`, `sendto`, `recvfrom`, `WSAIoctl`, `WSAEventSelect`, `WSAPoll`, `getsockname`, `getpeername`, `gethostname`, `getnameinfo`, `WSASetLastError`, `__WSAFDIsSet`, `WSASend`, `WSARecv`. Game imports may be by ordinal: register ordinals too.
- **Done when:** Loopback socket tests by name and ordinal.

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

### S32. FEXCore spike (ask the owner first)
- **Where:** new CPU backend interface next to `x64_runtime.cpp`
- **Do:** See the speed section of `ROTTR_MASTER_PLAN.md`. The in-repo ARM64 translator is paused for speed work. Its remaining gaps (fixed register mapping, NEON SSE table, block cache wiring, chaining, indirect-branch cache, write protection, fault mapping, eviction, per-thread context, atomics and fences) are **not to be built** unless the owner reverses that decision.
- **Done when:** Measured result reported to the owner.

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

### S48. Reach the main menu
- **Where:** device
- **Do:** Repeat the boot loop until the menu is visible and responds to input.
- **Done when:** Boot report, log and screenshot from the phone.

## Added from device logs

### S49. Remove the 4096-allocation limit in guest memory
- **Where:** `runtime/src/guest_mem.c` (`ROTTR_MAX_REGIONS`), `runtime/src/win32_host.cpp` (`allocateHeapBlock`)
- **Do:** Each guest `HeapAlloc` takes its own 64 KB-aligned region, and the region table holds 4096. A local probe confirmed that small allocation number 4097 fails; DLLs, stacks and `VirtualAlloc` share the same table. Add a real guest heap that carves small blocks out of larger regions (keeping alignment, `HeapSize`, `HeapReAlloc`, `HeapFree` and thread safety), and make region lookup scale. Only raising the constant is not enough.
- **Done when:** A test makes at least 100,000 live small allocations from several threads, frees and reuses them, and all existing heap tests pass.
- **Result:** The fixed region array was replaced by a sorted, growable table with binary-search lookup; inserts and releases preserve order and allocation uses first-fit gaps. `allocateHeapBlock` already carved small blocks from 16 MB arenas and now has coverage: `win32_heap` makes 100,000 live 64-byte allocations from four threads through `callHostProc`, checks each block is distinct, non-overlapping and preserves its contents, frees every block, then proves the next allocation reuses freed arena space. `guest_mem` reserves 66,000 regions and queries the first, middle and last, proving the old 65,536 cap is gone. Full host suite passes (64 tests, 0 failures, 2 environment skips).

## Review list for S10
148 functions whose whole body returns a constant, found by a pattern scan of current source. **A constant can be correct.** Some files may hold definitions that aren't the registered ones.

- `runtime/src/audio/dsound_host.cpp` (1): `ds_SetCooperativeLevel`
- `runtime/src/audio/wasapi_host.cpp` (4): `waveOutClose`, `waveOutWrite`, `waveOutSetVolume`, `waveOutGetNumDevs`
- `runtime/src/audio/xaudio_host.cpp` (2): `xa_StartEngine`, `xa_StopEngine`
- `runtime/src/input/xinput_host.cpp` (1): `XInputEnable`
- `runtime/src/win32_extra.cpp` (60): `SysAllocString`, `SysFreeString`, `SysStringLen`, `VariantInit`, `VariantClear`, `SafeArrayCreate`, `SafeArrayDestroy`, `BCryptOpenAlgorithmProvider`, `BCryptCloseAlgorithmProvider`, `BCryptCreateHash`, `BCryptHashData`, `BCryptFinishHash`, `BCryptDestroyHash`, `BCryptGenerateSymmetricKey`, `BCryptEncrypt`, `BCryptDecrypt`, `NCryptOpenStorageProvider`, `NCryptCloseStorageProvider`, `NCryptCreatePersistedKey`, `CertOpenStore`, `CertCloseStore`, `DeleteSecurityContext`, `FreeCredentialsHandle`, `ldap_init`, `ldap_sslinit`, `ldap_unbind`, `NormalizeString`, `GetProcessMemoryInfo`, `EnumProcessModules`, `GetModuleFileNameExW`, `MiniDumpWriteDump`, `StackWalk64`, `SymInitialize`, `Direct3DCreate9`, `D3DPERF_SetOptions`, `X3DAudioInitialize`, `X3DAudioCalculate`, `DWIN7Start`, `mono_get_root_domain`, `mono_thread_attach`, `SetupDiGetClassDevsW`, `SetupDiEnumDeviceInterfaces`, `SetupDiGetDeviceInterfaceDetailW`, `SetupDiDestroyDeviceInfoList`, `CallNtPowerInformation`, `ReportFault`, `GetFileVersionInfoSizeW`, `GetFileVersionInfoW`, `VerQueryValueW`, `timeGetTime`, `timeBeginPeriod`, `timeEndPeriod`, `PlaySoundW`, `ImmGetContext`, `ImmReleaseContext`, `ImmGetOpenStatus`, `ImmSetOpenStatus`, `DwmIsCompositionEnabled`, `DwmSetWindowAttribute`, `DwmGetWindowAttribute`
- `runtime/src/win32_host.cpp` (13): `IsDebuggerPresent`, `DisableThreadLibraryCalls`, `AddDllDirectory`, `SetDllDirectoryW`, `SetDefaultDllDirectories`, `UnhandledExceptionFilter`, `RtlAddFunctionTable`, `RtlDeleteFunctionTable`, `RtlCaptureStackBackTrace`, `VirtualLock`, `VirtualUnlock`, `SetProcessWorkingSetSize`, `GetThreadId`
- `runtime/src/win32_locale.cpp` (4): `GetStringTypeExW`, `GetStringTypeExA`, `SetThreadLocale`, `SetThreadUILanguage`
- `runtime/src/win32_net.cpp` (1): `WSACleanup`
- `runtime/src/win32_system.cpp` (1): `IsProcessorFeaturePresent`
- `runtime/src/win32_user.cpp` (59): `SystemParametersInfoW`, `SystemParametersInfoA`, `SetCursorPos`, `SetCursor`, `ShowCursor`, `ClipCursor`, `GetKeyState`, `GetAsyncKeyState`, `GetKeyboardState`, `MapVirtualKeyW`, `MapVirtualKeyA`, `ToUnicode`, `GetKeyboardLayout`, `RegisterRawInputDevices`, `KillTimer`, `MsgWaitForMultipleObjects`, `SendMessageW`, `SendMessageA`, `SetWindowLongPtrW`, `SetWindowLongPtrA`, `GetWindowLongPtrW`, `GetWindowLongPtrA`, `AdjustWindowRect`, `ClientToScreen`, `ScreenToClient`, `SetForegroundWindow`, `GetWindow`, `IsIconic`, `IsZoomed`, `wsprintfW`, `wsprintfA`, `CharUpperW`, `CharLowerW`, `CharUpperA`, `CharLowerA`, `EnumDisplayMonitors`, `EnumDisplaySettingsW`, `EnumDisplaySettingsA`, `EnumDisplayDevicesW`, `EnumDisplayDevicesA`, `SetProcessDPIAware`, `ReleaseDC`, `CreateDIBSection`, `SelectObject`, `DeleteObject`, `GetDeviceGammaRamp`, `SetDeviceGammaRamp`, `GetOpenFileNameW`, `GetSaveFileNameW`, `PathFindOnPathW`, `PathIsDirectoryW`, `PathFileExistsW`, `PathAppendW`, `PathCombineW`, `PathStripPathW`, `PathRemoveFileSpecW`, `CloseThemeData`, `IsThemeActive`, `SetWindowTheme`
- `runtime/src/win32_window.cpp` (2): `TranslateMessage`, `DefWindowProcA`


---

## Code-only TODO (4 Dec 2026, repo main 8451551)

Only code to write. No phone or test instructions. Rules: no fake success, no Steam/EOS bypass, no removed features, no weakened tests. Each item names the file and the change.

Where the game stops now: `steam_api64.dll` DllMain, during startup. Log: `BOOT_FAIL dll_entry_point_failed: steam_api64.dll`, RIP=0xdeadbeefdeadbeef (the return sentinel).

## 1. Current blocker (do first, in order)

- [ ] 1.1 `runtime/src/win32_host.cpp:10594` `host_InitializeCriticalSectionEx` only logs UNIMPL and returns 0. Windows returns nonzero (TRUE) on success. The MSVC runtime inside steam_api64 calls it in DllMain, sees FALSE and fails. Implement it with the same body as `host_InitializeCriticalSection` (line 4539), honouring the flags and spin count. Return 1.
- [ ] 1.2 `host_SetCriticalSectionSpinCount` (UNIMPL): store the spin count and return the previous one.
- [ ] 1.3 Fix every UNIMPL print: `"UNIMPL kernel32.dll!X\\n"` has a doubled backslash, so it prints a literal `\n` and glues lines together. Change `\\n` to `\n` in all 71 places.
- [ ] 1.4 Add one shared `rottrUnimplemented(const char* dll, const char* fn)` that logs once per function and records it in the boot report (new list `unimplemented_called`). Replace every ad-hoc UNIMPL print with it. A stub that was actually called must show up in the report.
- [ ] 1.5 `runtime/src/pe_loader.cpp:1343` HG-1 branch: it sets the module initialized and returns true, yet `jni_bridge.cpp:770` still reports `dll_entry_point_failed`. Find which path fails (failedModuleName() is set at pe_loader.cpp:1357 for non-ownership modules, or the guest stop reason came from the executor). Make `callEntryPoints` return the true state, and make the HG-1 report line say exactly what failed (the Windows API that returned an error). Do not patch the DLL and do not force `result` to 1.
- [ ] 1.6 In `jni_bridge.cpp` add the last 16 host-API calls (name, args, return) to the boot report when a DllMain fails. This points straight at the next missing API.

## 2. Windows API that returns 0 or does nothing (replace with real behaviour)

All in `runtime/src/win32_host.cpp`. Real behaviour only, or a correct Windows error code via SetLastError.

- [ ] 2.1 Memory: GlobalAlloc, GlobalFree, GlobalLock, GlobalUnlock (route to the existing heap).
- [ ] 2.2 Strings and locale: CompareStringEx, LCMapStringEx (use the LCMapStringW code at line 5848), lstrcmpA, GetGeoInfoA, GetUserGeoID, ExpandEnvironmentStringsA.
- [ ] 2.3 Environment: GetEnvironmentVariableW, SetEnvironmentVariableA (match the existing A/W variants).
- [ ] 2.4 Paths and files: GetSystemDirectoryW, SearchPathW, ReOpenFile, SetFileInformationByHandle, GetFileInformationByHandleEx, CompareFileTime, FileTimeToLocalFileTime, CreateHardLinkW.
- [ ] 2.5 Threads and process: GetProcessTimes, GetThreadTimes, SetPriorityClass, SetThreadErrorMode, TerminateThread, SetHandleInformation, OpenEventA/W, OpenProcess, FlushProcessWriteBuffers, GetComputerNameW, DebugBreak.
- [ ] 2.6 Module and process info: K32EnumProcessModules, K32GetModuleBaseNameA, K32GetModuleFileNameExA, K32GetModuleInformation, K32GetProcessMemoryInfo, CreateToolhelp32Snapshot, Process32FirstW/NextW (read from the module registry).
- [ ] 2.7 Fibers: ConvertFiberToThread. Also `VerifyVersionInfoA` and `VerSetConditionMask` (reuse the W code).
- [ ] 2.8 Named pipes (CallNamedPipe, ConnectNamedPipe, DisconnectNamedPipe, WaitNamedPipe, TransactNamedPipe, SetNamedPipeHandleState): either implement in-process pipes or return ERROR_NOT_SUPPORTED. Do not return 0 with no error.
- [ ] 2.9 CopyFileExA/W, GetQueuedCompletionStatusEx, GlobalMemoryStatus, OpenFile, and the console functions (AllocConsole, FreeConsole, GetConsoleWindow, SetConsoleTitleA, SetConsoleScreenBufferSize, ReadConsoleInputA, FlushConsoleInputBuffer).
- [ ] 2.10 `host_FlsAlloc` is defined twice (lines ~5764 and ~6989). Check they are in separate `#if` blocks. Keep exactly one.
- [ ] 2.11 `LoadLibraryExW` (line ~2159) ignores its flags, and `LoadLibraryW` returns `image->base()`. Check `LOAD_LIBRARY_AS_DATAFILE`, `DONT_RESOLVE_DLL_REFERENCES`, and that a module not found sets error 126.
- [ ] 2.12 `GetProcAddress` (line ~2071): on a miss, set error 127 and log the module and function name. Currently the game got 0x00007fff00031000 for some name, so confirm it comes from a real export table and not a placeholder.
- [ ] 2.13 WinHTTP / WinINet / MSWSock (S27): implement the functions the game imports (socket, connect, send, recv, WSAStartup, WinHttpOpen and so on) to return real network errors on Android sockets. No fake success.

## 3. Executor (CPU) gaps

- [ ] 3.1 `runtime/src/x64_runtime.cpp:275-278`: remove the stale text "NOT AVAILABLE / cannot execute yet". Report the real state.
- [ ] 3.2 S28 x87: fix `extF80_sqrt` (FSQRT(4.0) returns the wrong value), then restore the FSQRT test in `tests/test_x87.cpp`.
- [ ] 3.3 S29 AVX/VEX: CPUID hides AVX. Add a table of the VEX opcodes the game uses (from census.json) and implement the missing ones in `x64_exec.cpp`, or keep AVX hidden and make every code path the game takes work without it.
- [ ] 3.4 S30: print the exact opcode bytes, the module name and RVA on every unsupported instruction (already partly in the boot report). Implement each opcode that census.json lists as unsupported.
- [ ] 3.5 Census: it reports `executor_supported=false` for movaps and adc, which the executor handles. Fix the census lookup so it asks the real decoder table.

## 4. Memory (S49 follow-up)

- [ ] 4.1 `ROTTR_MAX_REGIONS` is a fixed 65536 cap. Make the region table growable.
- [ ] 4.2 Release the process-heap arenas when guest memory is destroyed (they can outlive it).
- [ ] 4.3 Thread safety: guard the arena allocator with a lock or use per-thread arenas.

## 5. Graphics: DXVK device and first frame (S33–S38)

- [ ] 5.1 S33: `boot_report.cpp` probe says `library_probe_recorded=false`. Call `dlopen` on `libdxvk_d3d11.so` and `libdxvk_dxgi.so`, record the dlerror text, then call `D3D11CreateDevice` once and record the HRESULT.
- [ ] 5.2 S34: guest COM callbacks. Host code that calls a guest-implemented interface (IUnknown vtable inside guest memory) needs a thunk that runs the guest CPU.
- [ ] 5.3 S35: from the census, list which D3D11/DXGI methods the game calls. Remove each stub that returns E_NOTIMPL or does nothing, starting with the ones the game calls most.
- [ ] 5.4 S36: connect the swap chain to the Vulkan surface (ANativeWindow): CreateSwapChain, GetBuffer, Present, ResizeBuffers. Handle surface lost and resize on rotate.
- [ ] 5.5 S37: BC6H/BC7. `rottr_bc_decode` exists and nothing calls it. Query `textureCompressionBC` on Adreno 825 and, if it is missing, call the decoder when a BC texture is created.
- [ ] 5.6 S38: re-implement the pipeline cache and render-scale setting that was lost when `vulkan_renderer.cpp` was restored to 7104cb7. Persist the cache to app storage.

## 6. Audio, input, video (S39–S43)

- [ ] 6.1 `audio/voice_mixer.cpp` and `audio/waveout.cpp` exist upstream: connect them to an Android output (AAudio or Oboe) in `jni_bridge.cpp`/CMake, with a real callback pulling from the mixer.
- [ ] 6.2 XAudio2 and DirectSound entry points: route to the voice mixer, return real HRESULTs.
- [ ] 6.3 Input: map touch and gamepad (Android `InputDevice` events through JNI) to XInput `XInputGetState` and DirectInput state. Vibration to `XInputSetState`.
- [ ] 6.4 Bink video (bink2w64.dll): connect its frame output to the swap chain (via the D3D11 texture it renders to) and its audio to 6.1.

## 7. App side (Java/Kotlin, JNI)

- [ ] 7.1 `MainActivity`: NPE when handling the folder-picker result (`Bundle.getString` null). Null-check and show the error in the UI.
- [ ] 7.2 S12: call `saf_set_writer` in `jni_bridge.cpp` so saves persist (only the opener is connected now).
- [ ] 7.3 S44: pause/resume handling in `GameExecutionService` and `MainActivity` (surface destroyed, app backgrounded): pause the guest threads and the renderer, resume on return.
- [ ] 7.4 S45: run ANALYZE automatically before the first Play if there is no census for the game build.

## 8. Last

- [ ] 8.1 S46: a census coverage check in code that fails the build when an import is UNIMPL. Make `missing_imports.txt` list UNIMPL stubs, not only unresolved imports (it is empty now because every import resolves to something).
- [ ] 8.2 S47: connection audit. Every function in the export table must have a real body. A script `tools/check_stubs.py` lists stubs by pattern (`UNIMPL`, `return 0;` only).
- [ ] 8.3 S31 (interpreter speed) and S32 (FEXCore backend) need the owner's approval first. Do not add dependencies.

## Order that gets the game furthest fastest
1.1 → 1.2 → 1.5 → 1.4/1.6 → 2.1–2.7 → 5.1 → 5.4 → 3.x as the log names them → 6.x → 7.x.
