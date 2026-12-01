> **REFERENCE ONLY.** `ROTTR_CODING_PLAN.md` is the only task list. This document's status counts disagree with the code and must not be used to track work.

# ROTTR Android: Non-Stop Boot Plan (code only)

For: `PirateHunterZoro69/ROTTR-Recompiled-Android` · Written 28 Nov 2026
Goal: **ROTTR.exe runs on the phone from `main()` to the main menu.** Everything below is implementation. There are no testing steps.

---

## 0. Paste this to Copilot first

```
Read ROTTR_BOOT_PLAN.md fully. Execute every unchecked step in order, A1 to J3.
Do not ask me questions. Do not stop between steps. Do not write new tests.
For each step: write the code, wire it into the Android Play path, make sure
host + Android builds still compile, tick the box, commit, start the next step.
If a step is blocked, use the fallback written in that step, log it in the ledger
at the bottom, and continue. Only stop when J3 is ticked or the only remaining
steps are marked BLOCKED. Follow the Locked Decisions; never re-debate them.
```

---

## 1. Already done (skip all of this)

PE32+ loading, relocations, imports, exports, DLL dependency loading, PEB/TEB/GS, import-free EXE run, string instructions, atomics (host), CPUID/RDTSC/XGETBV basics, guest-to-host call bridge, callbacks, handles, heaps, mmap, sync primitives (events, mutexes, SRW, condition variables), timers, registry, window and message loop, COM basics, sockets, import report, ARM64 emitter, partial ARM64 translator, Vulkan diagnostic frame, minimal PEB/TEB/TLS setup and the 20,000-instruction entry probe.

---

## 2. Rules for the agent (the contract)

1. **Order is law.** Do steps in order. Do not skip ahead, do not reorder.
2. **No questions, no pauses.** Ambiguity is settled by the Locked Decisions (section 3). Pick the default and keep going.
3. **No testing work.** Do not write tests, do not add "verify on device" steps, do not label things "pending verification". A step is *done* when: code exists, it is called from the Play path, the build compiles, and it logs through the diagnostics system.
4. **Keep CI green.** Do not delete or weaken existing tests. If an existing test breaks, fix the code.
5. **No fake success.** An unimplemented API returns its documented failure code and logs `UNIMPL dll!function`. The only calls allowed to be silent no-ops that return success are cosmetic ones: window icons, cursor shape, thread priority, debug output, timer resolution, process priority.
6. **Steam, EOS and ownership checks stay intact.** Never patch the EXE or any DLL, never emulate `steamclient`, never fake `SteamAPI_Init`, license or ownership results. Details in step E2.
7. **No game files in git.** Everything is read from the user-selected folder at run time.
8. **Never write "future work", "out of scope", "TODO later", or "needs device test".** If something cannot be done, mark it `BLOCKED(reason)` in the ledger and implement the listed fallback.
9. **Small commits.** One commit per step. Commit message = step ID + title.
10. **Update the ledger** (section 6) after every step.

---

## 3. Locked decisions (do not re-debate)

| ID | Decision |
|---|---|
| D1 | **Decoder = Zydis** (MIT), added with CMake `FetchContent`. Used by the census tool, the new executor and the translator. |
| D2 | **New executor `runtime/src/x64_exec.cpp`**, dispatching on Zydis mnemonic with generic operand read/write and lazy flags. The old interpreter stays in the tree as a fallback. Do not delete it. |
| D3 | **Memory**: keep the current offset-based guest memory. Add a *host window table* so host buffers (D3D11 `Map` results) can be given a guest-visible address. |
| D4 | **C/C++ runtime**: load the real `ucrtbase.dll`, `vcruntime140.dll`, `msvcp140.dll` (and `concrt140.dll`, `vcruntime140_1.dll` if imported) **as guest DLLs** from the game folder or its `_CommonRedist` folder. Add an API-set resolver for `api-ms-win-*`. Add host-native fast paths for `memcpy`, `memmove`, `memset`, `memcmp`, `strlen` and common math. |
| D5 | **Graphics**: DXVK Native (D3D11 + DXGI) built with the Android NDK for ARM64. Guest-side COM thunks are generated from the mingw-w64 headers. |
| D6 | **80-bit x87** uses Berkeley SoftFloat-3e `extF80` (BSD), added with `FetchContent`. |
| D7 | **Threads**: one host `pthread` per guest thread, each with its own CPU state, TEB and stack. |
| D8 | **Exceptions**: Windows x64 table-based SEH implemented fully on top of `se_unwind`. Guest language handlers (`__C_specific_handler`, `__CxxFrameHandler4`) run as guest code. |
| D9 | **Audio** = WASAPI COM objects backed by Oboe/AAudio. Add XAudio2 only if the census (A3) shows the game loads it. |
| D10 | **Translator is mandatory for acceptable speed**, but the executor must be complete first. The translator falls back to "interpret one instruction" for anything it does not translate, so it can never block boot. |
| D11 | One diagnostic run must teach as much as possible. Every failure writes a machine-readable report (A1) that the user can paste back to the agent. |

---

## 4. The plan

Tick `[x]` when done. Every step has **Code** (what to write) and **Done when** (a code condition, not a test).

### Phase A: Make one device run produce a full answer

- [x] **A1. Boot report + crash dump**
  - Code: new `runtime/src/boot_report.{h,cpp}`. On any stop, write `/storage/emulated/0/ROTTR-logs/boot_report_<time>.json` and a short `next_actions.txt`. Include: stop reason, guest RIP as `module!RVA`, 15 opcode bytes, all register values, last 64 API calls (A2), the unresolved imports hit, per-thread state, instructions executed, and the Vulkan state. Install `SIGSEGV/SIGBUS/SIGILL/SIGABRT` handlers that write the report before dying.
  - Done when: every exit path of the guest run (exit code, unsupported instruction, fault, unresolved import, native crash) calls the report writer.

- [x] **A2. API call tracer**
  - Code: in `x64_bridge.cpp` add a lock-free ring buffer recording `module!function(args…) → return` plus thread ID. Add per-import call counters. Every `UNIMPL` trap logs name, args and caller `module!RVA`.
  - Done when: the report from A1 contains the last 64 calls and the top 50 most-called imports.

- [x] **A3. Static census tool (in-app "Analyze" button)**
  - Code: new `runtime/src/census.{h,cpp}` and an "Analyze" button on the launcher. Decode the whole `.text` of the EXE and every DLL with Zydis. Output `census.json`: (a) every distinct mnemonic and ISA extension with counts and whether the executor supports it, (b) every unresolved import across all modules, (c) every DLL name string found in `.rdata` and `.data` (to catch `LoadLibrary` targets such as `xinput1_4`, `d3d11`, `dxgi`, `xaudio2_9`, `mmdevapi`, `winhttp`, `bcrypt`, `dsound`).
  - Done when: pressing Analyze writes `census.json` and prints the top 40 unsupported mnemonics to the screen.

- [x] **A4. Unbounded run with heartbeat**
  - Code: replace the 20,000-instruction cap. Run the guest on its own thread with a large native stack. Every second log: instruction count, instructions per second, sampled RIP as `module!RVA`, number of live guest threads. Add a Stop button in the UI.
  - Done when: the run only ends by guest exit, fault, or Stop, and heartbeats appear in the log.

- [x] **A5. Fast SAF file layer (fixes the device-side stalls)**
  - Code: new `runtime/src/saf_fs.{h,cpp}` plus a JNI helper. Index the chosen folder tree once into an in-memory map (lowercased relative path → document URI, size, is-dir). Open files through `ContentResolver.openFileDescriptor` and keep the native fd. Read with `pread`. Support files larger than 4 GB. Provide case-insensitive lookup and directory listing from the index.
  - Done when: `CreateFileW/ReadFile/GetFileAttributes/FindFirstFile` on game paths never touch SAF after the index is built.

### Phase B: CPU, complete instruction coverage

- [x] **B1. Zydis integration**
  - Code: add Zydis through `FetchContent` for host and Android builds. Create `runtime/src/x64_decode.{h,cpp}` wrapping it with a per-RIP decode cache. Invalidate the cache on writes to executable pages and on `VirtualProtect`/`VirtualFree`.
  - Done when: the new executor and census tool both decode through this wrapper.

- [x] **B2. Executor skeleton `x64_exec.cpp`**
  - Code: CPU state (16 GPRs, RIP, lazy RFLAGS, 16 XMM as 128-bit, later 16 YMM upper halves, x87 stack, MXCSR, FS/GS bases). Generic operand access: registers including AH/CH/DH/BH, memory with segment override, immediates. Instruction dispatch loop with a direct-threaded switch. Unsupported mnemonic raises guest `#UD` with full diagnostics.
  - Done when: the Play path runs through `x64_exec` and falls back to the old interpreter only if `x64_exec` is disabled by a build flag.

- [x] **B3. Integer instruction set (everything)**
  - Code: all `mov/movzx/movsx/movsxd/lea/xchg/push/pop/pushf/popf`, `call/ret/jmp/jcc/loop/jrcxz`, `cmovcc/setcc`, `add/sub/adc/sbb/inc/dec/neg/not/and/or/xor/cmp/test`, all shifts and rotates including `rcl/rcr/shld/shrd`, `mul/imul` (1/2/3 operand), `div/idiv` with `#DE`, `cbw/cwde/cdqe/cwd/cdq/cqo`, `bt/bts/btr/btc/bsf/bsr/popcnt/lzcnt/tzcnt/bswap/movbe`, `xadd/cmpxchg/cmpxchg16b`, `lahf/sahf`, flag ops, `enter/leave`, all `nop` forms, `prefetch*`, `pause`, `lfence/sfence/mfence`, `int3`, `ud2`, `rdtscp`, `cpuid`, BMI1/BMI2 (`andn bextr blsi blsmsk blsr bzhi pdep pext rorx sarx shlx shrx mulx`), `adcx/adox`, and string ops with `rep`.
  - Done when: no integer mnemonic in `census.json` is reported unsupported.

- [x] **B4. SSE and SSE2 (this is the baseline for all x64 MSVC code)**
  - Code: all scalar and packed float/double arithmetic, compares, min/max, sqrt, rcp/rsqrt, logic ops, all moves (`movaps/movups/movd/movq/movdqa/movdqu/movss/movsd/movlps/movhps/movmsk*/movnt*`), shuffles and unpacks, all pack/unpack, all conversions (`cvt*`, `cvtt*`) with correct MXCSR rounding, packed integer add/sub/mul/min/max/avg/compare/shift, `psadbw`, `pshufd/pshufhw/pshuflw`, `ldmxcsr/stmxcsr`, `comiss/ucomiss/comisd/ucomisd`, `maskmovdqu`, `clflush`. Honor MXCSR rounding mode, flush-to-zero and denormals-are-zero; set exception flags.
  - Done when: no SSE/SSE2 mnemonic in `census.json` is unsupported.

- [x] **B5. SSE3, SSSE3, SSE4.1, SSE4.2**
  - Code: `haddps/hsubps/addsubps/lddqu/movddup/movshdup/movsldup`, `pshufb/palignr/pmaddubsw/pmulhrsw/psign*/pabs*/phadd*/phsub*`, `pblendvb/blendps/blendpd/pblendw/blendv*`, `round*`, `dpps/dppd`, `pmulld/pmuldq`, `pmin/pmax` all widths, `ptest`, `pextr*/pinsr*`, `pmovzx*/pmovsx*`, `packusdw`, `pcmpeqq/pcmpgtq`, `crc32`, `pcmpistri/pcmpistrm/pcmpestri/pcmpestrm`, `mpsadbw`, `phminposuw`, `insertps/extractps`, `movntdqa`, `popcnt`.
  - Done when: none of these are reported unsupported by the census.

- [x] **B6. x87 and MXCSR**
  - Code: all x87 instructions (`fld/fst/fstp` all widths, `fild/fist/fistp/fisttp`, `fadd/fsub/fmul/fdiv` and reverse/pop/integer forms, `fcom/fucom/fcomi/fucomi` families, `fchs/fabs/fsqrt/frndint/fscale/fxtract/fprem/fprem1`, `fsin/fcos/fsincos/fptan/fpatan/f2xm1/fyl2x/fyl2xp1`, constants, `fxch/fcmov*/ffree/fincstp/fdecstp/fnop/fwait`, `fnstcw/fldcw/fnstsw/fnstenv/fldenv/fnsave/frstor`, `fxsave/fxrstor`). Use SoftFloat `extF80` for exact 80-bit behavior and honor precision control and rounding control.
  - Done when: no x87 mnemonic is unsupported in the census.

- [ ] **B7. AVX, AVX2, FMA3, F16C, plus AES/PCLMUL (only what the census shows, but build the full families)**
  - Code: extend CPU state to 16 YMM. VEX forms of every SSE op (3-operand: copy `src1` to `dst`, then run the SSE implementation with 128/256-bit width, zero upper bits as the ISA specifies), `vzeroupper/vzeroall`, `vbroadcast*`, `vinsert*/vextract*128`, `vperm*` (`vpermq/vpermd/vperm2f128/vpermilps/vpermilpd/vpermps`), `vgather*`, `vmaskmov*`, `vpmaskmov*`, variable shifts (`vpsllv/vpsrlv/vpsrav`), `vfmadd/vfmsub/vfnmadd/vfnmsub` (132/213/231, ps/pd/ss/sd), `vcvtph2ps/vcvtps2ph`, `xsave/xrstor/xsaveopt`, `aesenc/aesenclast/aesdec/aesdeclast/aeskeygenassist/aesimc`, `pclmulqdq`. AVX-512 is **not** implemented and must never be advertised.
  - Done when: all VEX mnemonics found by the census are supported.

- [x] **B8. CPUID/XGETBV driven by the capability table**
  - Code: one table in `x64_exec` lists implemented ISA extensions. `cpuid` leaves 1, 7, 0xD, 0x80000001+ report exactly those bits (SSE3, SSSE3, SSE4.1/4.2, POPCNT, AVX, AVX2, FMA, F16C, BMI1/2, LZCNT, AES, PCLMUL, OSXSAVE). `xgetbv` returns XCR0 matching the implemented state (x87|SSE|AVX). Also report a plausible vendor string and brand string, a core count equal to the real Android core count, cache leaves, and an invariant TSC.
  - Done when: nothing is advertised that the table does not implement.

- [ ] **B9. Guest CPU exceptions**
  - Code: raise precise guest exceptions with correct `EXCEPTION_RECORD` codes for: access violation (read/write/execute with fault address), `#DE` (integer divide), `#UD` (illegal instruction), `#GP` (non-canonical), `int3` breakpoint, FP exceptions when unmasked in MXCSR/x87, stack overflow (guard page). All go to `raiseGuestException()` which C8 consumes.
  - Done when: every fault path in the executor calls `raiseGuestException()` rather than returning a bare error.

- [ ] **B10. Executor threading and atomics**
  - Code: each guest thread has a private CPU state object. All guest memory accesses use the existing granule locks for `LOCK`-prefixed and aligned/unaligned atomics. Add `stop-the-world` support (needed for SuspendThread and shutdown).
  - Done when: two guest threads can execute concurrently in the executor with no shared CPU state.

- [ ] **B11. Executor speed**
  - Code: decode cache keyed by RIP (from B1), lazy flags, page-translation cache (last-page and a small direct-mapped cache), fused compare-and-branch, specialized fast paths for `mov`, `lea`, `add`, `cmp`, `jcc`, `call`, `ret`, `push`, `pop`, and the 20 hottest SSE moves. Add an instructions-per-second counter to the heartbeat.
  - Done when: heartbeat reports instructions per second.

### Phase C: Windows runtime (the 837 missing imports and everything they pull in)

Rule for this phase: implement by group, in the order given. For each function use real Windows semantics (error codes, `SetLastError`, buffer-size protocol). Anything not implemented returns a documented failure with an `UNIMPL` log.

- [x] **C1. API-set resolver and module name aliasing**
  - Code: map `api-ms-win-crt-*` to `ucrtbase.dll`; `api-ms-win-core-*`, `ext-ms-win-*` to `kernel32.dll`/`kernelbase.dll`/`ntdll.dll` as appropriate; case-insensitive module names. Search order: host modules, game folder, `_CommonRedist`, then fail.
  - Done when: every `api-ms-win-*` import in the census resolves to a module.

- [x] **C2. Host `ntdll.dll` and `kernelbase.dll`**
  - Code: export the `Rtl*`/`Nt*` functions the guest CRT and DLLs need: `RtlCaptureContext`, `RtlLookupFunctionEntry`, `RtlVirtualUnwind`, `RtlUnwindEx`, `RtlAddFunctionTable`, `RtlDeleteFunctionTable`, `RtlCaptureStackBackTrace`, `RtlGetVersion`, `RtlInitUnicodeString`, `RtlAllocateHeap/FreeHeap/ReAllocateHeap/SizeHeap`, `RtlEnterCriticalSection`/`Leave`/`TryEnter`, `RtlInitializeSListHead`, `RtlInterlockedPushEntrySList`/`Pop`/`Flush`, `NtQueryInformationProcess/Thread`, `NtQuerySystemInformation`, `NtDelayExecution`, `NtYieldExecution`, `NtContinue`, `NtRaiseException`, `NtTerminateProcess`, `NtClose`, `NtWaitForSingleObject`, `NtSetEvent`, plus anything the census reports from guest DLL imports.
  - Done when: every `ntdll`/`kernelbase` import of every loaded guest DLL resolves.

- [x] **C3. Virtual memory completeness**
  - Code: large reservations (16 GB or more, sparse `PROT_NONE` + `MAP_NORESERVE`), `MEM_RESERVE|MEM_COMMIT` at fixed or top-down addresses, `MEM_RESET`, `VirtualLock/Unlock`, `GetWriteWatch/ResetWriteWatch`, `PAGE_GUARD` with one-shot guard-page exception and automatic stack growth, `NtQueryVirtualMemory`/`VirtualQuery` accuracy, section objects (`CreateFileMapping` anonymous, `SEC_RESERVE`), `GetSystemInfo` (page size 4096, allocation granularity 65536, address range 0x10000 to 0x7FFFFFFEFFFF), `GlobalMemoryStatusEx` from real Android memory, `SetProcessWorkingSetSize` no-op success, large-page request fails with the real error code.
  - Done when: a 12 GB reserve followed by partial commits works logically in the memory manager without allocating physical memory.

- [x] **C4. KERNEL32 process, environment, locale, strings**
  - Code: `GetCommandLineA/W`, `GetEnvironmentStringsW/FreeEnvironmentStringsW`, `SetEnvironmentVariableW`, `GetModuleFileNameA/W`, `GetModuleHandleA/W/ExW`, `GetCurrentProcess/Id`, `GetCurrentThread/Id`, `GetStartupInfoW`, `ExitProcess`, `TerminateProcess`, `FlsAlloc/FlsFree/FlsGetValue/FlsSetValue`, `MultiByteToWideChar/WideCharToMultiByte` (CP 437, 1252, 65001, ACP), `GetACP/GetOEMCP/GetCPInfo`, `GetStringTypeW`, `LCMapStringW/EX`, `CompareStringW/EX/Ordinal`, `GetLocaleInfoW/EX`, `GetUserDefaultLCID/LocaleName`, `GetSystemDefaultLangID`, `EnumSystemLocalesW`, `IsValidLocale`, `IsValidCodePage`, `FormatMessageA/W`, `GetLastError`/`SetLastError`, `OutputDebugStringA/W`, `IsDebuggerPresent` (false), `IsProcessorFeaturePresent` (matches B8), `GetNativeSystemInfo`, `GetProductInfo`, `GetVersionExW`, `VerifyVersionInfoW` (report Windows 10, build 19045).
  - Done when: every KERNEL32 string, locale, process and env import in the census resolves.

- [ ] **C5. KERNEL32 files, directories, async I/O**
  - Code (all through the SAF layer from A5 and the path mapper in D4): `CreateFileA/W`, `ReadFile`, `WriteFile`, `SetFilePointer/Ex`, `GetFileSize/Ex`, `SetEndOfFile`, `FlushFileBuffers`, `GetFileType`, `GetFileAttributes/ExA/W`, `SetFileAttributes`, `GetFileInformationByHandle(Ex)`, `GetFinalPathNameByHandleW`, `FindFirstFileA/W/ExW`, `FindNextFile`, `FindClose`, `CreateDirectoryA/W`, `RemoveDirectory`, `DeleteFileA/W`, `MoveFileExA/W`, `CopyFile(Ex)`, `GetFullPathNameA/W`, `GetTempPathA/W`, `GetTempFileName`, `GetCurrentDirectory`, `SetCurrentDirectory`, `GetDiskFreeSpaceExA/W`, `GetDriveType`, `GetLogicalDrives`, `GetVolumeInformationW`, `CreatePipe`, `DuplicateHandle`, `GetStdHandle`/`SetStdHandle`, console stubs. **Overlapped I/O**: `OVERLAPPED` reads/writes executed on a host worker pool, `GetOverlappedResult`, `HasOverlappedIoCompleted`, `CancelIo(Ex)`, **I/O completion ports** (`CreateIoCompletionPort`, `GetQueuedCompletionStatus(Ex)`, `PostQueuedCompletionStatus`). Writes to game folder paths go to an app-private overlay directory; reads check the overlay first (saves, configs, shader caches).
  - Done when: the game can read a file asynchronously through an IOCP and get a completion packet.

- [ ] **C6. KERNEL32 threading, pools, fibers, waits**
  - Code: `CreateThread` (D7 model, with `BaseThreadInitThunk` equivalent and `DLL_THREAD_ATTACH` to all loaded modules), `ExitThread`, `GetExitCodeThread`, `SuspendThread/ResumeThread` (cooperative via stop-the-world flag checked at block boundaries), `GetThreadContext/SetThreadContext` (cooperative), `SetThreadAffinityMask`, `SetThreadPriority`, `SetThreadDescription`, `GetThreadId`, `SwitchToThread`, `Sleep/SleepEx`, `WaitForMultipleObjects(Ex)`, `SignalObjectAndWait`, `WaitOnAddress/WakeByAddressSingle/All`, `InitOnceExecuteOnce/BeginInitialize/Complete`, `InitializeSListHead`/`InterlockedPushEntrySList`/`Pop`/`Flush`/`QueryDepth`, `CreateTimerQueue`/`CreateTimerQueueTimer`/`DeleteTimerQueueTimer`, `CreateThreadpoolWork/Submit/Wait/Close`, `CreateThreadpoolTimer`, `CreateThreadpoolWait`, `QueueUserWorkItem`, `RegisterWaitForSingleObject`, `QueueUserAPC`, `GetLogicalProcessorInformation(Ex)` (consistent with B8), `GetProcessAffinityMask`, `GetNumaHighestNodeNumber`, **Fibers**: `ConvertThreadToFiber(Ex)`, `CreateFiber(Ex)`, `SwitchToFiber`, `DeleteFiber`, `FlsAlloc` integration (separate guest stack plus context swap in CPU state).
  - Done when: all thread, pool, fiber and wait imports in the census resolve.

- [x] **C7. TLS wired end to end (finishes the old partial step 16)**
  - Code: set `TEB.ThreadLocalStoragePointer` (`gs:[0x58]`) for the main thread and every new thread from the per-module static TLS template. Run TLS callbacks with `DLL_PROCESS_ATTACH` and `DLL_THREAD_ATTACH/DETACH`. Support `TlsAlloc` slots (`TEB.TlsSlots`, then `TlsExpansionSlots` above 64). Run thread-detach callbacks on `ExitThread`.
  - Done when: `__declspec(thread)` variables work on all guest threads and `TlsGetValue` matches `TEB` slots.

- [x] **C8. Structured exception handling end to end**
  - Code: implement `KiUserExceptionDispatcher` behavior in the host: build `CONTEXT` + `EXCEPTION_RECORD` on the guest stack, walk frames with `.pdata`/`UNWIND_INFO`, call vectored exception handlers (`AddVectoredExceptionHandler/Remove`), call each frame's language handler as **guest code** through the bridge, apply dispositions (continue search, continue execution, nested, collided), perform `RtlUnwindEx` with target frame and unwind handlers, `RaiseException`, `NtContinue`, `UnhandledExceptionFilter`/`SetUnhandledExceptionFilter`, process termination with the exception code on unhandled. Support C++ exceptions (`0xE06D7363` raised through guest `vcruntime140`'s `_CxxThrowException`) with no special cases in the host. Add `__fastfail` (`int 0x29`) handling that terminates with the right code.
  - Done when: guest-raised exceptions, hardware faults from B9 and C++ throws all go through one dispatcher and `se_unwind` handles every frame form the census finds.

- [x] **C9. Dynamic loading**
  - Code: `LoadLibraryA/W/ExA/ExW`, `GetProcAddress` (name and ordinal, host and guest modules, forwarders), `FreeLibrary` with refcounts and `DLL_PROCESS_DETACH`, `GetModuleHandle*` returning real `LDR` base addresses, delay-load import support (`__delayLoadHelper2` via guest), `DisableThreadLibraryCalls`, `AddDllDirectory/SetDllDirectory/SetDefaultDllDirectories`, `LoadLibrary` of missing DLL returns `ERROR_MOD_NOT_FOUND` with correct `GetLastError`, `FindResource/LoadResource/LockResource/SizeofResource`, `LoadStringW`.
  - Done when: a guest `LoadLibraryW(L"xinput1_4.dll")` returns a handle to a host module and `GetProcAddress` returns bridge stubs.

- [x] **C10. Guest-loaded C/C++ runtime (D4)**
  - Code: load `ucrtbase.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, `concrt140.dll` as guest DLLs in dependency order **before** ROTTR.exe. Look in the game folder, then `_CommonRedist\vcredist\*`, then the SAF folder root. Implement every import those DLLs have. If a DLL is missing, log `MISSING CRT DLL: name – copy it from your Windows VC++ 2015-2022 redistributable into the game folder` and fall back to host implementations of the functions listed in the census (D4 fast paths first). Add the host fast-path overrides: when the guest imports `memcpy/memmove/memset/memcmp/strlen/wcslen/strcmp/strncmp/_stricmp/sqrt/sin/cos/pow/exp/log/floor/ceil/fmod` etc., resolve to host-native functions with guest-pointer translation.
  - Done when: the CRT DLLs initialize (`DllMain` returns TRUE) in dependency order and the EXE's CRT imports resolve.

- [x] **C11. USER32, GDI32, COMDLG32, SHELL32, SHLWAPI, UXTHEME**
  - Code (USER32, 101 imports): everything the census lists, including monitors (`EnumDisplayMonitors`, `GetMonitorInfoA/W`, `MonitorFromWindow/Point`, `EnumDisplaySettingsA/W` and `EnumDisplayDevicesA/W` reporting the real Android display size and refresh), `GetSystemMetrics`, `SystemParametersInfoA/W`, cursor and clip (`SetCursor`, `ShowCursor`, `ClipCursor`, `GetCursorPos`, `SetCursorPos`), keyboard (`GetKeyState`, `GetAsyncKeyState`, `GetKeyboardState`, `MapVirtualKeyA/W`, `ToUnicode`, `GetKeyNameTextW`, `GetKeyboardLayout`), raw input (`RegisterRawInputDevices`, `GetRawInputData`, `GetRawInputDeviceList`, `GetRawInputDeviceInfo`), `SetTimer/KillTimer`, `MsgWaitForMultipleObjects(Ex)`, `SendMessage*`, `SetWindowLongPtr/GetWindowLongPtr`, `AdjustWindowRect(Ex)`, `GetClientRect/GetWindowRect/ClientToScreen/ScreenToClient`, `SetForegroundWindow`, `GetForegroundWindow`, `IsIconic/IsZoomed`, `MessageBoxA/W` (log text and return `IDOK`), `LoadIcon/LoadCursor/LoadImage` (return opaque handles), `wsprintfA/W`, `CharUpper/Lower`, `DPI` APIs (report 96 DPI scaling 100%), clipboard minimal. GDI32 (16): `GetDeviceCaps`, `CreateCompatibleDC`, `CreateDIBSection`, `SelectObject`, `DeleteObject`, `GetStockObject`, `GetDeviceGammaRamp/SetDeviceGammaRamp` (success, no-op), text functions return failure. COMDLG32, SHELL32 (`SHGetFolderPathW`, `SHGetKnownFolderPath`, `ShellExecuteW` fails), SHLWAPI path helpers, UXTHEME stubs.
  - Done when: every USER32/GDI32/COMDLG32/SHELL32/SHLWAPI/UXTHEME import in the census resolves.

- [ ] **C12. ADVAPI32, CRYPT32, BCRYPT, DBGHELP, ole32, SETUPAPI, HID, MSACM32, WININET, IPHLPAPI, faultrep, WINMM (non-audio part)**
  - Code: ADVAPI32 (registry done; add `GetUserNameW`, `OpenProcessToken`, `GetTokenInformation`, `LookupAccountSid*`, `CryptAcquireContext*`/`CryptGenRandom`/`CryptReleaseContext` backed by `/dev/urandom`, event log stubs fail), CRYPT32 and `bcrypt.dll` (`BCryptGenRandom`, hash and AES basics via host crypto, `CertOpenStore` family fail with correct errors), DBGHELP (`SymInitialize/SymCleanup/SymFromAddr/SymGetLineFromAddr64/StackWalk64/MiniDumpWriteDump/SymSetOptions/SymGetModuleBase64`: initialize succeeds, lookups fail cleanly, `MiniDumpWriteDump` returns FALSE), ole32 (`CoInitializeEx` done; add `CoCreateGuid`, `CoTaskMem*`, `StringFromGUID2`, `CoCreateInstance` for registered host classes), SETUPAPI and HID (`SetupDiGetClassDevsW` returns an empty device list; `HidD_*` fail with `ERROR_NO_MORE_ITEMS`), MSACM32 (`acmStreamOpen` etc. return `ACMERR_NOTPOSSIBLE`), WININET (offline: `InternetOpen` succeeds, `InternetConnect/HttpSendRequest` fail with `ERROR_INTERNET_CANNOT_CONNECT`), IPHLPAPI (`GetAdaptersAddresses` returns `ERROR_NO_DATA`), faultrep (`ReportFault` returns success without action), WINMM time and joystick (`timeGetTime`, `timeBeginPeriod/EndPeriod`, `timeGetDevCaps`, `joyGetNumDevs` returns 0).
  - Done when: every import from these DLLs in the census resolves to an implementation or a documented clean failure.

- [ ] **C13. WS2_32, WINHTTP and offline behavior**
  - Code: finish the remaining WS2_32 functions (`select`, `ioctlsocket`, `setsockopt/getsockopt`, `bind/listen/accept`, `sendto/recvfrom`, `WSAIoctl`, `WSAEventSelect`, `WSAPoll`, `getsockname/getpeername`, `gethostname`, `getnameinfo`, `WSAGetLastError/WSASetLastError`, `__WSAFDIsSet`, overlapped `WSASend/WSARecv`), and a `winhttp.dll` host module (needed by `EOSSDK-Win64-Shipping.dll`) with `WinHttpOpen/Connect/OpenRequest/SendRequest/ReceiveResponse/QueryDataAvailable/ReadData/CloseHandle/SetOption/SetStatusCallback/QueryHeaders` implemented on top of host sockets and TLS (use Android's built-in `libssl`-free option: forward requests to a Java `HttpURLConnection` bridge through JNI so system certificates are used).
  - Done when: real network requests from guest code reach the Android network stack, and with no network they fail with the correct Windows error codes without hanging.

- [ ] **C14. Process environment fidelity**
  - Code: fill `KUSER_SHARED_DATA` at `0x7FFE0000` (interrupt time, system time, tick count multiplier, `NtMajorVersion=10`, build 19045, `ProcessorFeatures`, `NumberOfPhysicalPages`, `NativeProcessorArchitecture`, `TickCountQuad`) and update it from a background thread every millisecond. Fill `PEB` fully: `ProcessParameters` (command line, image path, current directory, environment, window title), `Ldr` with real `InLoadOrder/InMemoryOrder/InInitializationOrder` lists of `LDR_DATA_TABLE_ENTRY` for every module, `ImageBaseAddress`, `ProcessHeap`, `NumberOfProcessors`, `OSMajorVersion`, `OSBuildNumber`, `BeingDebugged=0`, `NtGlobalFlag=0`. Fill `TEB` (stack base/limit, `ClientId`, `LastErrorValue`, `TlsSlots`, `ProcessEnvironmentBlock`, `NtTib.Self`, `NtTib.ExceptionList` unused on x64).
  - Done when: reading `gs:[0x60]` fields and `0x7FFE0000` fields gives consistent, plausible Windows 10 values.

### Phase D: Real process startup

- [ ] **D1. Loader initialization sequence**
  - Code: implement the `LdrInitializeThunk` equivalent: create the main thread (stack, TEB, TLS), build `PEB.Ldr`, resolve imports for every module, call TLS callbacks, call `DllMain(DLL_PROCESS_ATTACH)` in initialization order (including loop-breaking for cycles), then jump to the EXE entry point via a `RtlUserThreadStart`-style stub that calls `ExitProcess(RAX)` when the entry returns. Initial registers: `RSP` 16-byte aligned minus 8 (as after a `call`), `RCX` = entry point address, `RDX` = PEB (matches `BaseThreadInitThunk`).
  - Done when: the Play path runs the real EXE entry through this sequence instead of the diagnostic probe.

- [ ] **D2. Process exit and shutdown**
  - Code: `ExitProcess` runs `DLL_PROCESS_DETACH` in reverse order, stops all guest threads, flushes logs and the boot report, and shows the exit code in the UI. `abort()` and `__fastfail` produce the matching exit codes.
  - Done when: every exit shows the correct code and writes the report.

- [x] **D3.1 Command line and settings (code complete; build/device verification pending)**
  - Code: launcher settings dialog persists free-text command-line arguments (default empty). JNI passes UTF-16 text into guest startup; the command line is written to `PEB.ProcessParameters` and exposed through `GetCommandLineW`.
  - Done when: changing the setting changes what the guest reads from `GetCommandLineW`.

- [ ] **D4. Path mapper and registry seed**
  - Code: D4.1 seeds HKCU Valve Steam paths, Windows NT CurrentVersion, a generated-and-persisted MachineGuid, CPU identity matching B8 CPUID, and x86/x64 VC runtime install keys. D4.2 implements `GetModuleFileNameA/W` and `GetCurrentDirectoryA/W`; PEB image/current-directory paths use the same virtual game directory. Existing registry values are preserved; ownership/license keys are never seeded. Remaining: verify the full virtual drive layout and path consistency on device.
  - Done when: `SHGetKnownFolderPath`, `GetModuleFileName`, `GetCurrentDirectory` and registry reads give consistent virtual-Windows paths.

### Phase E: Platform DLLs (Steam, EOS, Bink, others) loaded legitimately

- [ ] **E1. Guest-load the game's own DLLs**
  - Code: load `steam_api64.dll`, `EOSSDK-Win64-Shipping.dll`, `bink2w64.dll`, `openvr_api.dll`, `stream_engine.dll` from the game folder as ordinary guest DLLs. Implement everything those DLLs import (the census lists them): for EOS this means `winhttp`, `bcrypt`, `crypt32`, `ws2_32`, `iphlpapi`, `advapi32`, `user32`; for Bink, `kernel32`/`winmm`; for `openvr_api`, `kernel32`/`advapi32`/`shell32`.
  - Fallback: if a DLL is absent, the import traps with a clear `MISSING GAME DLL` message.
  - Done when: all five DLLs' `DllMain` return TRUE and their exports bind to the EXE.

- [ ] **E2. Steam and EOS: implement the OS side, never the verdict**
  - Code: provide every OS primitive the real `steam_api64.dll` uses to find and talk to a Steam client: registry path lookup, `LoadLibrary` of `steamclient64.dll` from `SteamPath` if the user supplied it, named pipes (`CreateNamedPipeA/W`, `ConnectNamedPipe`, `CallNamedPipe`, `PeekNamedPipe`, `TransactNamedPipe`), shared memory (`CreateFileMapping`/`OpenFileMapping` by name), named mutexes and events (`Steam3Master…`), `CreateProcess` (returns failure). Implement the same for EOS (local overlay IPC is optional and may fail).
  - **Hard rule (HG-1):** if `SteamAPI_Init` or the EOS init returns failure because no real client is reachable, the game's own ownership logic runs and the game exits. The agent must **not** write a fake `steamclient`, must **not** patch any DLL or the EXE, and must **not** return success on the game's behalf. It logs `HG-1: ownership check could not be satisfied legitimately` into the boot report and continues with all remaining steps.
  - Done when: the report shows exactly what `SteamAPI_Init` and EOS returned and why.

- [ ] **E3. Optional-hardware DLLs fail cleanly**
  - Code: `openvr_api.dll` init reports "no runtime", `stream_engine.dll` (Tobii) reports "no device", with their error codes propagating through the real DLLs (no replacement DLLs). Make sure those DLLs' own imports behave so the failure comes from the DLL, not from a crash.
  - Done when: both DLLs return their normal no-hardware results without crashing the process.

### Phase F: Graphics, D3D11 on Vulkan

- [ ] **F1. Build DXVK Native for Android ARM64**
  - Code: add DXVK (native flavor) as a CMake subproject built with the NDK for `arm64-v8a`: `d3d11`, `dxgi`, `dxbc-spirv` and its util/`wsi` layers. Vendor the Vulkan headers and use the system Vulkan loader. Add an Android `wsi` backend (`wsi_android.cpp`) that maps a guest `HWND` to the `ANativeWindow`, returns the surface size, display modes and refresh rate, and creates the `VkSurfaceKHR` with `VK_KHR_android_surface`.
  - Fallback if a Vulkan feature or extension DXVK expects is missing on the device (for example `robustness2`/`nullDescriptor`, `transformFeedback`, `depthClipEnable`, D24S8 formats): provide the shim in `runtime/src/graphics/dxvk_caps_shim.cpp` that disables or emulates it, and log which fallback is active.
  - Done when: the app links DXVK's D3D11 device creation into `librottr_android.so`.

- [x] **F2. Guest COM thunk generator**
  - Code: new `tools/gen_com_thunks.py` (runs at CMake configure time) that parses the mingw-w64 headers (`d3d11.h`, `d3d11_1.h` to `d3d11_4.h`, `dxgi.h` to `dxgi1_6.h`, `d3dcommon.h`) from the `*Vtbl` C vtable blocks. It emits C++ for each method: slot index, argument kinds (value, float, in-pointer to struct, out-pointer, string, interface pointer in/out, array with count), and a table of nested-pointer fixups for structs that contain pointers (`D3D11_SUBRESOURCE_DATA`, `D3D11_INPUT_ELEMENT_DESC`, `D3D11_SO_DECLARATION_ENTRY`, `DXGI_SWAP_CHAIN_DESC`, `D3D11_CLASS_INSTANCE`, and similar). A generic ARM64 call trampoline converts Win64 register/stack arguments (`rcx rdx r8 r9`, stack, `xmm0-3`) to AAPCS64 (`x0-x7`, `v0-v7`, stack).
  - Done when: the generator produces a thunk for every method of every interface the census or `d3d11.h` lists, and CMake compiles them.

- [ ] **F3. COM proxy runtime**
  - Code: `GuestComProxy` objects live in guest memory: a vtable pointer whose slots point at trap stubs generated by F2. A guest call traps, the thunk translates pointer arguments guest to host using the fixup tables, calls the DXVK method, translates out-parameters back into guest memory, and wraps returned interface pointers in new proxies (host to proxy map so the same host object always gets the same guest pointer). `AddRef/Release/QueryInterface` forward to the host object and keep counts in sync. Guest-implemented COM objects passed to the host (for example `ID3DInclude`) get host-side adapters that call back into the guest through the bridge.
  - Done when: a guest-visible `ID3D11Device` pointer can be created and all methods on it dispatch.

- [x] **F4. Host window table for mapped GPU memory**
  - Code: extend guest memory (D3) with `registerHostWindow(hostPtr, size) → guestAddr`. `Map`/`Unmap` on buffers and textures register the DXVK-mapped pointer in a reserved guest range (for example `0x7000_0000_0000` and up) and return that guest address. The executor and translator translate through the window table. Unregister on `Unmap`.
  - Done when: a guest write through a `Map`ped pointer lands in the DXVK staging memory.

- [ ] **F5. d3d11.dll, dxgi.dll, d3d12 refusal**
  - Code: host modules `d3d11.dll` (`D3D11CreateDevice`, `D3D11CreateDeviceAndSwapChain`, `D3D11On12CreateDevice` fails), `dxgi.dll` (`CreateDXGIFactory`, `CreateDXGIFactory1`, `CreateDXGIFactory2`, `DXGIGetDebugInterface1` fails), `d3d12.dll` whose `D3D12CreateDevice` returns `DXGI_ERROR_UNSUPPORTED` so the game uses D3D11, and `d3dcompiler_47.dll` (`D3DCompile` returns failure; `D3DReflect` and `D3DDisassemble` implemented by DXVK's DXBC parser where possible).
  - Done when: `LoadLibraryW(L"d3d11.dll")` + `GetProcAddress("D3D11CreateDevice")` works from guest code and creates a DXVK device.

- [ ] **F6. DXGI behavior**
  - Code: factory, adapter enumeration (one adapter, name from `VkPhysicalDeviceProperties`, vendor and device ID real, dedicated video memory from the largest device-local heap, shared memory from system RAM), outputs and display modes from the Android display (include the native resolution plus 16:9 steps down to 1280x720, refresh rates from the display), `IDXGISwapChain1/2/3/4` (flip-discard and bitblt models both map to a Vulkan swapchain, `Present`, `Present1`, `ResizeBuffers`, `ResizeTarget`, `SetFullscreenState` (always succeeds as windowed), `GetFrameStatistics`, waitable object, `SetMaximumFrameLatency`, color space calls return supported SDR), vsync intervals, `IDXGIDevice` (`SetGPUThreadPriority`, `GetAdapter`), `IDXGIOutput::WaitForVBlank`, `SetGammaControl` no-op success, tearing support reported false.
  - Done when: swapchain creation produces a Vulkan swapchain on the Android surface and `Present` reaches it.

- [ ] **F7. Device, contexts, resources, shaders (coverage sweep)**
  - Code: confirm every `ID3D11Device(1..5)`, `ID3D11DeviceContext(1..4)`, resource, view, state, query, counter, fence, command list, deferred context and annotation method has a generated thunk and reaches DXVK. Add the `CheckFeatureSupport`, `CheckFormatSupport`, `CheckMultisampleQualityLevels` answers consistent with the Vulkan device (feature level 11_1, compute, tessellation, geometry, UAV typed loads only if supported). Block-compressed formats BC1–BC7 must be supported; if the device lacks `textureCompressionBC`, add a GPU compute decode fallback in `runtime/src/graphics/bc_decode.cpp`.
  - Done when: nothing in the generated method tables is `UNIMPL`.

- [ ] **F8. Shader and pipeline caching**
  - Code: persist the `VkPipelineCache` to the app-private cache folder (load at start, save on pause and exit), use DXVK's state cache file in the same folder, run pipeline compilation on a worker pool (async mode), and log compile times so stutter can be diagnosed.
  - Done when: second launches load the saved cache files.

- [ ] **F9. Present, scaling and lifecycle**
  - Code: render at the game's requested resolution into an offscreen image and blit/scale to the Android swapchain with letterboxing and a user render-scale setting. Handle `VK_ERROR_OUT_OF_DATE_KHR`/`SUBOPTIMAL`, surface destroy and recreate on rotation or app pause (suspend presenting, keep the guest thread alive, resume on a new surface), and 20 rapid suspend/resume cycles without leaking swapchain images.
  - Done when: `nativeReleaseSurface`/`nativeSetSurface` cycles rebuild the swapchain without restarting the guest.

- [ ] **F10. Replace the diagnostic Vulkan frame**
  - Code: when a guest swapchain exists, the diagnostic renderer stops drawing and the guest swapchain becomes the only presenter. Keep a small on-screen overlay (FPS, guest IPS, last API error) toggled from settings.
  - Done when: with a guest swapchain created, only game frames are presented.

### Phase G: Audio, input, video

- [ ] **G1. WASAPI audio on Oboe**
  - Code: host modules for `mmdevapi.dll`/`audioses.dll` COM classes: `IMMDeviceEnumerator`, `IMMDevice`, `IMMEndpoint`, `IPropertyStore` (device name and format), `IAudioClient`/`IAudioClient2`/`IAudioClient3`, `IAudioRenderClient`, `IAudioCaptureClient` (silent, no input), `IAudioClock`, `IAudioSessionControl` minimal, `ISimpleAudioVolume`. Mix format float32, 48 kHz, 2 channels (and 6 if the game asks and the device supports it, otherwise downmix). Shared mode with event-driven buffers (`SetEventHandle`) fed by an Oboe callback ring buffer. Also provide `WINMM` `waveOut*` on the same engine for the 31 WINMM imports the census shows.
  - Done when: guest code can `Initialize`, `Start`, get buffers and receive the event callback driven by Oboe.

- [ ] **G2. Optional XAudio2 and DirectSound**
  - Code: only if `census.json` shows `xaudio2_*.dll` or `dsound.dll` strings: implement the minimal COM surface (`IXAudio2`, `IXAudio2MasteringVoice`, `IXAudio2SourceVoice` with buffer queue, callbacks, volume, frequency ratio; `DirectSoundCreate8` with primary/secondary buffers) over the same Oboe engine.
  - Done when: each DLL found by the census loads and creates a voice/buffer. If none are found, tick as N/A in the ledger.

- [ ] **G3. Input to Windows**
  - Code: map Android `MotionEvent`/`KeyEvent`/`InputDevice` to Win32: touch to mouse messages, keyboard to `WM_KEYDOWN/UP/CHAR`, mouse capture to `WM_INPUT` raw input, gamepad to a host `xinput1_4.dll`/`xinput1_3.dll`/`xinput9_1_0.dll` (`XInputGetState`, `XInputSetState` mapped to Android vibration, `XInputGetCapabilities`, `XInputEnable`, `XInputGetBatteryInformation`). Provide an on-screen virtual gamepad overlay that writes into the same XInput state.
  - Done when: the XInput host module reports a connected controller whose state changes from touch and physical gamepads.

- [ ] **G4. Bink video path**
  - Code: make sure `bink2w64.dll`'s own needs are met: its imports, its audio output path through G1, and its use of SIMD (B4–B7). Frame upload goes through normal D3D11 textures. Add no Bink-specific shortcuts.
  - Done when: the Bink DLL's `BinkOpen`/`BinkDoFrame` can run on guest threads with the audio device present.

- [ ] **G5. Config, saves, shader cache paths**
  - Code: make sure everything the game writes (`Documents\Rise of the Tomb Raider\`, `AppData`) goes to the app-private overlay from C5/D4 and persists across runs, and add a Settings button "Export logs and saves folder".
  - Done when: files written by the guest are visible after an app restart.

### Phase H: Translator (speed; needed for a playable boot)

- [ ] **H1. Translator core on the executor's semantics**
  - Code: finish `runtime/src/arm64_translator.cpp` so each translated block emits native code for the hot integer subset and **a call to `exec_one(cpu, instr)` for every other instruction**. Register mapping: x86 `rax..r15` to `x19..x28`, `x0..x7` free temps, with spill slots for the rest; `xmm0–xmm15` to `v16–v31`. Lazy flags shared with the executor. Memory accesses translate through the same page-translation cache, inlined for the fast path.
  - Done when: any instruction the translator does not recognize runs through the fallback instead of failing.

- [ ] **H2. SIMD translation**
  - Code: native NEON for the 60 most common SSE/SSE2/SSE4 instructions (moves, logic, add/sub/mul/min/max, shuffles `pshufd/shufps/punpck*`, conversions, compares, `pmovmskb`, `movmskps`); everything else uses `exec_one`.
  - Done when: the translator's SIMD table covers those instructions with fallback for the rest.

- [x] **H3. Executable memory with dual mapping**
  - Code: create code buffers with `memfd_create` mapped twice (one RW view for writing, one RX view for execution), flush the instruction cache after every emit (`__builtin___clear_cache`), and fall back to a single RWX mapping only if `memfd_create` is unavailable. Guard against SELinux denials by logging the `errno` and switching to the interpreter-only mode automatically.
  - Done when: the code cache allocator never needs a writable+executable single mapping when `memfd_create` works.

- [ ] **H4. Cache, linking, self-modifying code, faults**
  - Code: block cache keyed by guest RIP, direct block chaining with patchable branches, indirect-branch hash cache, cache invalidation when `VirtualProtect/VirtualFree/WriteProcessMemory`-style changes touch executable pages (write-protect translated pages and invalidate on first write), host `SIGSEGV` handler that maps a faulting host PC back to the guest RIP using per-block metadata and raises the guest exception through B9/C8. Cache eviction when the code buffer is 90% full (flush everything).
  - Done when: guest exceptions raised from translated code carry the right guest RIP and context.

- [ ] **H5. Threads and callbacks in translated code**
  - Code: per-thread translator context, safe `stop-the-world` points at block boundaries, host-to-guest callbacks (bridge) and guest-to-host calls (imports) from translated code, `LOCK`-prefixed instructions translated to ARM64 exclusive/LSE atomics with x86 ordering (use `dmb ish` where needed), `mfence/sfence/lfence` as `dmb`.
  - Done when: every guest thread runs through the translator with the interpreter as per-instruction fallback.

### Phase I: Android shell

- [ ] **I1. Play flow UI**
  - Code: single "Play" button runs: load folder index (A5) → Analyze if no `census.json` is cached (A3) → boot (D1). Show a status line (loading, running, exit code), the Stop button, and the overlay from F10. Keep a foreground service plus `PARTIAL_WAKE_LOCK` and `FLAG_KEEP_SCREEN_ON` while running.
  - Done when: one tap goes from the launcher to a running guest.

- [x] **I2. Memory management**
  - Code: track guest committed bytes against Android's available memory (`ActivityManager.MemoryInfo`), expose it in the overlay, respond to `onTrimMemory` by releasing code-cache and decode-cache memory (not game state), and log committed/peak numbers into the heartbeat.
  - Done when: the heartbeat shows committed guest memory and available system memory.

- [x] **I3. Crash and ANR safety**
  - Code: run all heavy work off the UI thread, make the native signal handlers (A1) async-signal-safe, and add a Java `UncaughtExceptionHandler` that appends to the same boot report.
  - Done when: a native crash or Java crash both leave a readable report file.

- [ ] **I4. Build files**
  - Code: update `CMakeLists.txt`, Gradle and the CI workflow so Zydis, SoftFloat, DXVK Native, Oboe and the thunk generator all build for `arm64-v8a` and for the host test build, with cached dependencies and a single debug APK artifact.
  - Done when: CI builds the APK with every new component linked.

### Phase J: Final sweep (still code only)

- [ ] **J1. Import and instruction zero-gap pass**
  - Code: run the census logic as a build-time check (a CTest that fails if `census` finds an unresolved import or unsupported mnemonic **in the host fixture binaries only**, not the game). Then, using the latest `census.json` the user pasted (if any), implement every remaining item. If no `census.json` exists, implement the full remaining list from the import report (837 missing).
  - Done when: the unresolved-import list for the user's game is empty or every remaining entry is marked `BLOCKED(reason)` in the ledger.

- [ ] **J2. Docs and status honesty**
  - Code: update `README.md` and `docs/ROADMAP.md` so every claim matches the code: what is wired, what is untested on device, what is blocked, which Phase H and F features exist. Remove the outdated "manual-only Actions" and "no tests run" lines. Move `ROTTR_*.log` and screenshots out of the repo root into `.gitignore`d `logs/`.
  - Done when: README and ROADMAP match the ledger.

- [x] **J3. Final report**
  - Code: add `docs/BOOT_STATUS.md` generated from the ledger: every step, its state, and the exact things the user must supply (VC++ runtime DLLs if missing, Steam client DLLs if they have a legitimate setup). End with: "Build the APK and run. If it stops, paste `boot_report_*.json` and `next_actions.txt` back to the agent."
  - Done when: the file exists and the ledger below is fully filled in.

---

## 5. What the user does when all steps are done

1. Build the APK in CI and install it on the phone.
2. Select the game folder. Make sure `vcruntime140.dll`, `msvcp140.dll`, `ucrtbase.dll` (from your own Windows or the Steam `_CommonRedist`) are in the game folder if they are not already.
3. Tap **Analyze** once, then **Play**.
4. If it stops: copy `boot_report_*.json`, `next_actions.txt` and `census.json` from `/storage/emulated/0/ROTTR-logs/` and give them to the agent. The agent continues from the first failure shown there.

---

## 6. Ledger (agent updates after every step)

| Step | State (`DONE-CODE` / `PARTIAL(gap list)` / `TODO` / `BLOCKED(reason)`) | Commit | Note |
|---|---|---|---|
| A1 | DONE-CODE | R0.2 | Timestamped JSON boot report + next_actions.txt; fatal-signal safe. |
| A2 | DONE-CODE | R0.2 | Lock-free API ring, per-import counts, missing-import traps. |
| A3 | DONE-CODE | R0.2 | Zydis census, census.json, top unsupported mnemonics. |
| A4 | DONE-CODE | R0.2 | Unbounded guest execution on a 16 MiB pthread stack; Stop/heartbeats. 20k probe removed from Play path. |
| A5 | DONE-CODE | R0.2 | In-memory SAF tree index, fd pread, case-insensitive lookup. |
| B1 | DONE-CODE | R0.2 | x64_decode: Zydis wrapper + per-thread per-RIP decode cache. |
| B2 | DONE-CODE | R0.2 | x64_exec: Zydis-mnemonic dispatch, lazy flags, default backend. |
| B3 | DONE-CODE | R0.2 | Full integer families incl. BMI1/BMI2, CMPXCHG16B. |
| B4 | DONE-CODE | R0.2 | Full SSE/SSE2: moves (MOVAPS/MOVUPS/MOVDQA/MOVDQU/MOVD/MOVQ/MOVSS/MOVSD/MOVLPS/MOVHPS/MOVLHPS/MOVHLPS/MOVNT*/MASKMOVDQU), logic (AND/OR/XOR/ANDN PS/PD), scalar+packed float/double arithmetic (ADD/SUB/MUL/DIV/SQRT/MIN/MAX/RCP/RSQRT), compares (CMPPS/PD/SS/SD, COMISS/UCOMISS/COMISD/UCOMISD), conversions (CVTSI2/CVT*2SI/CVTPS2DQ/CVTDQ2PS/CVTSS2SD/CVTSD2SS/CVTPD2PS/CVTPS2PD/CVTDQ2PD/CVTPD2DQ), shuffles/unpacks/packs (SHUFPS/PD, PSHUF*, UNPCK*, PUNPCK*, PACKSS*/PACKUS*), packed-int arith/compare/shift (PADD*/PSUB*/PMULL*/PMIN*/PMAX*/PAVG*/PCMPEQ*/PCMPGT*/PSLL*/PSRL*/PSRA*/PSLLDQ/PSRLDQ/PMADDWD/PSADBW/PMOVMSKB/MOVMSK*), LDMXCSR/STMXCSR with fesetround. MOVNTQ (MMX) stays unsupported. |
| B5 | DONE-CODE | R0.2 | SSE3 (HADD/HSUB/ADDSUB/MOVDDUP), SSSE3 (PSHUFB/PHADD*/PHSUB*/PMADDUBSW/PHSUBSW/PSIGN*/PALIGNR), SSE4.1 (PBLEND*/BLEND*/BLENDV*/DPPS/DPPD/PTEST/ROUND*/EXTRACTPS/INSERTPS/PEXTR*/PINSR*/PMULDQ/PMINS*/PMAXS*/PMPSADBW/PHMINPOSUW/PROT*), SSE4.2 (CRC32 + PCMPESTRI/M/PCMPISTRI/M). |
| B6 | PARTIAL | R0.2 | SoftFloat extF80, core x87 loads/stores/arithmetic/compare, FXSAVE64/FXRSTOR64 legacy state, extF80 FPREM/FPREM1/FSCALE/FXTRACT, extF80-series F2XM1/FYL2X, and FPTAN range reduction/series and FPATAN quadrant/series are implemented. |
| B7 | PARTIAL | R0.2 | YMM/VEX and B7.1-B7.3 AVX/AVX2 families, packed and scalar FMA3 PS/PD/SS/SD, all four F16C conversions, AES-NI, PCLMULQDQ, XCR0/XGETBV/XSETBV, and standard-format XSAVE/XRSTOR/XSAVEOPT for x87/SSE/AVX are implemented. MISSING: a complete VEX capability audit. |
| B8 | DONE-CODE | R0.2 | capability table and CPUID feature bits match implemented families; leaves 0/1/4/7/0xD/0x1F and 0x80000000-0x80000006 provide vendor, brand, cache, topology and xstate data. XGETBV reports XCR0=0x7. |
| B9 | DONE-CODE | R0.2 | Executor #PF/#UD/#DE/#GP/#AC/#BP faults route through raiseGuestException with fault address/access details and correct exception parameter counts; handled exceptions resume at the handler-selected RIP. |
| B10 | PARTIAL | R0.3 | Per-thread CPU state (each guest thread owns a rottr_cpu on its stack, installed into the thread-local active CPU), safepoints, stop-the-world (suspend/resume park at safepoints), LOCK + implicit-XCHG atomics, and cooperative SuspendThread/ResumeThread/GetExitCodeThread all exist (x64_exec.cpp, x64_runtime.cpp, x64_bridge.cpp). MISSING: cooperative Get/SetThreadContext (no cross-thread CPU registry). |
| B11 | PARTIAL | R0.3 | Decode cache (B1) and the thread-local instructions-per-second counter exist (x64_exec.cpp, recomputed ~1 Hz, reported through the heartbeat). MISSING: page-translation cache keyed by guest RIP, fused compare-and-branch, hot-op fast paths, and cache invalidation on code/memory-protection changes. |
| C1 | DONE-CODE | R0.2 | API-set resolver (api-ms-win-* -> real modules) + alias retry. |
| C2 | DONE-CODE | R0.2 | ntdll exports + kernelbase alias. |
| C3 | DONE-CODE | R0.2 | Sparse 16 GB reservation, commit/decommit/guard/write-watch, sections. |
| C4 | DONE-CODE | R0.2 | KERNEL32 process/environment/locale/strings + win32_locale.cpp. |
| C5 | PARTIAL | R0.3 | Most KERNEL32 file/directory functions are implemented and registered in win32_host.cpp (CreateFileA/W, ReadFile/WriteFile with OVERLAPPED + IOCP publish, SetFilePointer/Ex, GetFileSize/Ex, SetEndOfFile, FlushFileBuffers, GetFileType, GetFileAttributesW/A, GetFileAttributesExA/W, SetFileAttributesA/W, GetFileInformationByHandle, GetFinalPathNameByHandleW, FindFirstFileA/W/ExW/ExA, FindNextFileA/W, FindClose, MoveFileA/W, MoveFileExW, CopyFileA/W, GetFullPathNameW, GetTempPathA/W, GetTempFileNameA/W, GetCurrentDirectoryA/W, SetCurrentDirectoryA/W, GetDiskFreeSpaceW/ExW, GetDriveTypeW, GetLogicalDrives, GetVolumeInformationW, CreatePipe, DuplicateHandle, GetStdHandle/SetStdHandle, GetConsoleMode/SetConsoleMode, CreateFileMappingA/W). MISSING: GetFullPathNameA (only W), MoveFileExA (only W), CopyFileExA/W, CreateDirectoryA (only W), GetFileInformationByHandleEx, HasOverlappedIoCompleted, GetQueuedCompletionStatusEx, AllocConsole/FreeConsole; RemoveDirectoryA + GetDriveTypeA implemented but NOT registered. See docs/REMAINING_WORK.md. |
| C6 | PARTIAL | R0.3 | Implemented and registered: CreateThread, ExitThread, GetExitCodeThread, SuspendThread/ResumeThread (cooperative park at safepoints), SetThreadPriority, GetThreadId, Sleep, SleepEx, WaitForMultipleObjects/Ex, WaitOnAddress, WakeByAddressSingle/All, InitOnceExecuteOnce, SList + Interlocked*, QueueUserAPC, fiber family (ConvertThreadToFiber/CreateFiber/SwitchToFiber/DeleteFiber), FlsAlloc/Free/Get/Set, GetCurrentThread/Process/ThreadId, GetUserDefaultLCID, GetLocaleInfoW, LockFileEx/UnlockFileEx, SetLocalTime. MISSING: cooperative Get/SetThreadContext, SetThreadAffinityMask, SetThreadDescription, SwitchToThread, SignalObjectAndWait, InitOnceBeginInitialize/Complete, thread pools, timer queues, QueueUserWorkItem, RegisterWaitForSingleObject, GetLogicalProcessorInformation/Ex, affinity/NUMA topology, and other topology/timer/fiber-ex functions. See docs/REMAINING_WORK.md. |
| C7 | DONE-CODE | R0.2 | TLS over TEB slots + expansion, per-thread TEB, static TLS, DllMain ATTACH/DETACH. |
| C8 | DONE-CODE | R0.2 | raiseGuestException, vectored/UnhandledExceptionFilter, RtlUnwindEx, NtContinue, __fastfail. |
| C9 | DONE-CODE | R0.2 | LoadLibrary/GetProcAddress/FreeLibrary/resources. |
| C10 | DONE-CODE | R0.2 | Guest-loaded CRT (ucrtbase/vcruntime140/msvcp140), host fast paths. |
| C11 | DONE-CODE | R0.2 | USER32/GDI32/COMDLG32/SHELL32/SHLWAPI/UXTHEME. |
| C12 | PARTIAL | R0.2 | MISSING: ADVAPI32 GetUserNameW/OpenProcessToken/GetTokenInformation/LookupAccountSid*/CryptAcquireContext*/event log; DBGHELP SymCleanup/SymFromAddr/SymGetLineFromAddr64/SymSetOptions/SymGetModuleBase64; ole32 CoCreateGuid/StringFromGUID2/CoCreateInstance; HID HidD_*; MSACM32 acmStream*; IPHLPAPI GetAdaptersAddresses; WINMM timeGetDevCaps/joyGetNumDevs. |
| C13 | PARTIAL | R0.3 | ws2_32 has 17 functions implemented over POSIX sockets and registered: WSAStartup/WSACleanup/WSAGetLastError/socket/closesocket/connect/send/recv/shutdown/getaddrinfo/freeaddrinfo/htons/ntohs/htonl/ntohl/inet_addr/inet_ntoa. MISSING: select/ioctlsocket/setsockopt/bind/listen/accept/sendto/recvfrom/WSAIoctl/WSAEventSelect/WSAPoll/gethostname/getnameinfo/__WSAFDIsSet/WSASend/WSARecv; WinHTTP is all UNIMPL stubs returning fail(120) except WinHttpCloseHandle (returns 0); WinINet is all UNIMPL stubs returning fail(120) except InternetCloseHandle (returns 0); no JNI HttpURLConnection bridge. |
| C14 | PARTIAL | R0.2 | KUSER_SHARED_DATA absent (no 0x7FFE0000 mapping, no update thread). PEB ImageBaseAddress, ProcessParameters and initial Ldr InLoadOrder/InMemoryOrder/InInitializationOrder lists are populated; dynamic LoadLibrary list refresh, ProcessHeap, processor/OS fields remain absent. TEB stack base/limit are populated; ClientId and LastErrorValue remain absent. |
| D1 | PARTIAL | R0.2 | Real EXE entry now starts through a guest RtlUserThreadStart stub after TLS+DllMain in dependency order. PEB ImageBaseAddress, ProcessParameters, initial PEB.Ldr lists and TEB stack bounds are populated. MISSING: dynamic Ldr list refresh, full process parameters/current directory and build/runtime verification of initial RCX=entry/RDX=PEB. |
| D2 | PARTIAL | e1a0c6d | ExitProcess sets the process exit code and global guest stop request; execution loops and blocking waits poll the stop flag. CreateThread serializes creation/registration against shutdown, preventing a concurrent thread from escaping the join set. Outstanding guest-created pthreads are joined before initialized DLL TLS callbacks/DllMain receive PROCESS_DETACH in reverse initialization order; the boot report records the exit code. MISSING: CI build/CTest verification and device verification. |
| D3 | PARTIAL | fc0c73a | Launcher settings persist command-line arguments; JNI passes UTF-16 text into guest startup; PEB.ProcessParameters.CommandLine and GetCommandLineA/W use guest-backed configured buffers. MISSING: Android build/CTest verification and device confirmation. |
| D4 | PARTIAL | D4.2 | Registry seed and virtual module/current-directory APIs are implemented; PEB image/current-directory paths match the virtual Steam game directory. MISSING: build/CTest/device verification and remaining virtual drive mapping proof. |
| E1 | PARTIAL | R0.2 | Generic dependency loader only; steam_api64/EOSSDK/bink2w64/openvr_api/stream_engine not explicitly handled (openvr/vrclient/stream_engine/tobii optional). |
| E2 | PARTIAL | R0.3 | Named CreateFileMapping/OpenFileMapping/CreateEvent exist and are registered (CreateMutex is not registered). MISSING: named pipes (CreateNamedPipe/ConnectNamedPipe/CallNamedPipe/PeekNamedPipe/TransactNamedPipe), CreateProcess, HG-1 report line. |
| E3 | PARTIAL | R0.2 | Optional-hardware DLLs fail cleanly at load (no crash) but do not emit their own no-hardware result. |
| F1 | PARTIAL | R0.2 | DXVK v3.2 (pinned commit 1011dd97474a1c8c2608f3466429e4df45b36b7c) is fetched at configure time; Android WSI implements the v3.2 WsiDriver ABI and retains ANativeWindow references for created surfaces. Android build/runtime presentation remains unverified. |
| F2 | DONE-CODE | R0.2 | Generator emits per-method argument kinds and Win64 stack metadata; identity-mapped VirtualAlloc pointers need no nested-pointer fixups; missing COM headers produce an explicit CMake warning; generated thunks preserve all 16 Win64 positional words and XMM0-3; per-method COM metadata marshals integer/pointer arguments to X0-X7, floating arguments to V0-V7, and overflow arguments to the AAPCS64 stack through the ARM64 trampoline. |
| F3 | PARTIAL | R0.2 | Generic COM QueryInterface forwards to the host, rejects IIDs without generated interface metadata, wraps returned interfaces with matching per-interface vtables, and preserves canonical IUnknown identity. Identity-mapped out/in-out pointers write directly into guest memory; proxy AddRef/Release counts and allocations are synchronized. MISSING: guest-implemented COM callbacks and complete D3D11 device/context dispatch. |
| F4 | DONE-CODE | R0.2 | Host window table (rottr_register_host_window) for DXVK-mapped memory. |
| F5 | PARTIAL | R0.2 | D3D11CreateDevice/AndSwapChain call DXVK and wrap returned device/context/swap-chain objects; CreateDXGIFactory/1/2 call DXVK and wrap the requested factory interface. MISSING: runtime proof of Android WSI swap-chain presentation. |
| F6 | PARTIAL | F6.1.3 | Code calls DXVK D3D11CreateDeviceAndSwapChain, wraps IDXGISwapChain, and forwards COM Present through the AAPCS64 bridge. DXVK 3.2 Presenter recreates VkSurfaceKHR after surface loss; Android WSI resolves the current Java Surface and releases each old ANativeWindow reference when its VkSurfaceKHR is destroyed. Build/device Present proof remains missing. |
| F7 | PARTIAL | F7.1 | Generated D3D11 device/context methods route through the generic COM proxy to DXVK; obsolete local dispatch removed. BC6H/BC7 decoder source and test target added but not wired to the active DXVK texture path. |
| F8 | PARTIAL | F8 cache path | App-private DXVK_SHADER_CACHE_PATH configured for DXVK 3.x shader cache. Project VulkanBackend VkPipelineCache remains detached from DXVK's device; runtime persistence unverified. |
| F9 | PARTIAL | F9.2 | Android Surface replacement and DXVK Presenter surface-loss recreation are wired; 1280x720 surface is letterboxed to 16:9. Configurable render-scale and runtime proof remain missing. |
| F10 | DONE-CODE (device unverified) | F10.1 | Diagnostic renderer stops after DXVK swapchain creation; DXVK HUD requests FPS/frametimes/submissions and Android overlay displays guest IPS. |
| G1 | PARTIAL | R0.2 | WASAPI COM vtables and a float32 ring exist. MISSING: Oboe is not linked or used by audio.cpp (which uses AAudio/OpenSL); no Oboe callback drains rottr_audio_pull or drives event buffers. |
| G2 | PARTIAL | R0.2 | DirectSound and XAudio2 host modules exist. MISSING: XAudio2 SubmitSourceBuffer is a no-op, DirectSound Lock allocates scratch memory rather than feeding the audio ring, and neither path uses the required Oboe engine. |
| G3 | PARTIAL | R0.3 | Java touch events route through NativeBridge (nativeTouchDown/Move/Up) into touch_controls.cpp, which calls rottr_xinput_set_state; XInput host modules exist and button masks/neutral stick are corrected. MISSING: physical gamepad/key forwarding and Android vibration (XInput vibrate conditional on NDK build). |
| G4 | PARTIAL | R0.2 | No bink-specific code; bink2w64 only loads generically if imported. BinkOpen/BinkDoFrame path unverified. |
| G5 | PARTIAL | R0.2 | CSIDL AppData Roaming mapped. MISSING/verify: Documents CSIDL + 'Rise of the Tomb Raider' virtual-root overlay + cross-run persistence. |
| H1 | PARTIAL | R0.3 | Translator uses memory-backed loadA/storeA over cpu.gpr[] with per-instruction interpreter fallback; callback register mapping and GPR/XMM state sync at the bridge/exec level are done. MISSING: fixed rax..r15->x19..x28 / xmm->v16..31 register mapping. SUPERSEDED: step 5 decision is FEXCore as the GO CPU core (in-repo DBT NO-GO); the uncached AArch64 block path stays gated. |
| H2 | TODO | R0.2 | No NEON SIMD translation table; every SSE instruction runs via the interpreter fallback. |
| H3 | DONE-CODE | R0.2 | memfd_create dual-mapping (RW+RX) + i-cache flush + interpreter-only fallback when exec denied. |
| H4 | PARTIAL | R0.3 | A BlockCache (keyed by guest RIP + source-hash invalidation) and a cached runX64Translated exist in arm64_block_cache.cpp, but the shipped path (arm64_translator_runtime.cpp, called from x64_runtime.cpp) re-translates each block and discards the code, so the cache is not wired in. MISSING: wiring the cache into the shipped path, direct block chaining, indirect-branch hash cache, write-protect invalidation, host SIGSEGV->guest RIP, 90% eviction. |
| H5 | TODO | R0.3 | No per-thread translator context, stop-the-world at block boundaries, callbacks from translated code, LOCK->exclusive/LSE atomics, or dmb fences in the translator. (Executor-level equivalents exist under B10; SUPERSEDED by the step 5 FEXCore GO decision.) |
| I1 | PARTIAL | R0.2 | Single-tap Play, Stop, keep-screen-on, wake lock present. MISSING: foreground service; Play does not auto index/Analyze when no census.json. |
| I2 | DONE-CODE | R0.2 | committed_guest_bytes in heartbeat + availMem logging + onTrimMemory decode-cache release. |
| I3 | DONE-CODE | R0.2 | Off-UI-thread work; async-signal-safe native crash handler (SA_ONSTACK,_exit); Java UncaughtExceptionHandler. |
| I4 | PARTIAL | R0.2 | Host CI workflow exists and Zydis/SoftFloat are linked. MISSING: Oboe audio integration, DXVK default ON for Android, and a clear CMake warning when COM headers are absent. |
| J1 | TODO | R0.2 | census.cpp compiled but not wired as a failing CTest over host fixture binaries. |
| J2 | DONE-CODE | R0.3 | README and ROADMAP now match the code: the bounded 20,000-instruction-probe and one-million-instruction-limit wording is gone, unbounded execution (UINT64_MAX) is documented, and the AArch64 uncached-translator/FEXCore gate plus x86_64 executor default are noted. |
| J3 | DONE-CODE | R0.2 | docs/BOOT_STATUS.md mirrors the ledger, includes state counts, and makes no unsupported build/device claims. |
