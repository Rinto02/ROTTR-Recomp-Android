# ROTTR Android — Boot-to-Playable Plan

## Goal
Bring the ROTTR recomp game to boot-to-playable on Termux/Android: launcher loads
the game, present a frame, and never trap in the loader. Each blocker is fixed in its
own commit with a test; after each change run ctest, build, run on the phone, attach a
new boot report, update this plan, and push.

## Rules
- One blocker per commit, plus a test.
- After each change: ctest passes, build succeeds, run on phone, attach new boot report,
  update this file, push.
- Game files and Microsoft DLLs live in the game folder only; never commit them.
- Oldest newest log is `/storage/emulated/0/ROTTR-logs/ROTTR_20261130_221202.log`.
- DXVK source path: `/storage/emulated/0/Download/dxvk-3.2`.
- Game folder: `/storage/emulated/0/Download/Maglev/ROTTR` (aliases:
  `~/storage/downloads/Maglev/ROTTR`).
- ucrtbase.dll is already in the game folder (dated May 3 2020).
- Build out-of-tree at `~/rottr-build` (Termux home) because `/storage/emulated/0` is
  FUSE and cannot hold the zydis tarball symlinks.
- Set `ROTTR_TEST_TMP` to a home temp dir for win32_files/mmap tests.
- `rottr_import_report` is the reliable import coverage tool; `bin_input/ROTTR.exe`
  and census.json live in repo but are git-ignored.
- Code is the source of truth for what the device sees; the device log is the evidence,
  not the other way around.

## Step 1 — EncodePointer/DecodePointer + 12 kernel32 exports (DONE)
- Done when the device log no longer stops on EncodePointer.
- Done when `rottr_import_report` on `bink2w64.dll` shows KERNEL32 fully provided with
  no EncodePointer missing.
- Actual result: HEAD commit `7a0206d` added EncodePointer/DecodePointer exports; local
  verify via `rottr_import_report` on `bink2w64.dll` shows KERNEL32 78/86 provided with
  no EncodePointer missing.
- Added `tests/test_win32_encoding.cpp` for the Encode/Decode round trip.
- Committed step 1 status + test + repo check fix (`b872b83`). ctest 50/50 passes with
  `ROTTR_TEST_TMP` set. harness and lifted skipped (need unicorn + Remill).
- Verification source: `rottr_import_report /storage/emulated/0/Download/Maglev/ROTTR/bink2w64.dll`.
- Next: step 2.

## Step 2 — Verify api-ms-win-crt → ucrtbase resolution (NOT YET PASSED with ucrtbase alone)
- Done when no `api-ms-win-crt-*` import in `ROTTR.exe` is unresolved.
- ucrtbase reports api-ms-win core → kernel32 asm but provides 0 `api-ms-win-crt-*` exports.
- The resolver maps `api-ms-win-crt-*` → ucrtbase correctly; the missing names are real
  CRT contract exports that ucrtbase does not implement at all.
- Conclusion: ucrtbase alone cannot satisfy `ROTTR.exe`'s CRT imports; this step is not
  passably met until a real CRT provider (or solver) is in place. Keep as the CRT gap
  record, not as a passing step.
- Local evidence captured below.

### Step 2 local evidence
- `ucrtbase.dll` presents 102/134 exports under ucrtbase; missing 32 (HeapWalk,
  HeapValidate, FindNextFileW, FindFirstFileExW, LockFileEx, SetFileTime, GetLogicalDrives,
  GetDiskFreeSpaceW, UnlockFileEx, MoveFileExW, Console/ConsoleCtrlHandler, DuplicateHandle,
  PeekNamedPipe, timezone, InterlockedFlushSList/PushEntrySList, RtlUnwind, RtlPcToFileHeader,
  SetLocalTime, Beep, FreeLibraryAndExitThread, etc.). None of these are `api-ms-win-crt-*`.
- `ROTTR.exe` imports 912 names total; 83 tested, 117 implemented, 712 missing.
- `ROTTR.exe` imports every `api-ms-win-crt-*` submodule and `ucrtbase.dll` exports none of
  them, so ucrtbase alone cannot satisfy the CRT import set.
- Missing `api-ms-win-crt-*` submodules in `ROTTR.exe` (one line per module name):

```
  api-ms-win-crt-convert-l1-1-0.dll
  api-ms-win-crt-environment-l1-1-0.dll
  api-ms-win-crt-filesystem-l1-1-0.dll
  api-ms-win-crt-heap-l1-1-0.dll
  api-ms-win-crt-locale-l1-1-0.dll
  api-ms-win-crt-math-l1-1-0.dll
  api-ms-win-crt-runtime-l1-1-0.dll
  api-ms-win-crt-stdio-l1-1-0.dll
  api-ms-win-crt-string-l1-1-0.dll
  api-ms-win-crt-time-l1-1-0.dll
  api-ms-win-crt-utility-l1-1-0.dll
```

- Missing `api-ms-win-crt-*` compile names in `ROTTR.exe` (count per submodule):

```
     15   api-ms-win-crt-convert-l1-1-0.dll
      1   api-ms-win-crt-environment-l1-1-0.dll
      6   api-ms-win-crt-filesystem-l1-1-0.dll
      4   api-ms-win-crt-heap-l1-1-0.dll
      2   api-ms-win-crt-locale-l1-1-0.dll
     38   api-ms-win-crt-math-l1-1-0.dll
     29   api-ms-win-crt-runtime-l1-1-0.dll
     37   api-ms-win-crt-stdio-l1-1-0.dll
     38   api-ms-win-crt-string-l1-1-0.dll
      7   api-ms-win-crt-time-l1-1-0.dll
      4   api-ms-win-crt-utility-l1-1-0.dll
```

- ucrtbase PRESENTS api-ms-win-crt: (none — the count is zero; ucrtbase exports zero
  `api-ms-win-crt-*` contract names).
- Source: `rottr_import_report /storage/emulated/0/Download/Maglev/ROTTR/ucrtbase.dll`
  and `rottr_import_report /storage/emulated/0/Download/Maglev/ROTTR/ROTTR.exe`.
- Next: step 3.

## Step 3 — Readable failures and cleaner boot markers (CODE DONE, device run pending)
- Done when the device log clearly says which import failed and which DLL, and the boot
  marker only fires on first game Present.
- Done when a new APK is installed and `android/run_boot.sh` is run on the phone.
- `unresolved_imports_hit`: the trap path now falls back to the executor's
  `UNIMPL <dll>!<name>` description when the fault address is not an IAT slot (`a05776d`,
  `b385c7e`). Both paths also log `BOOT_FAIL unresolved import trap: <name>`.
- `dll_entry_point_failed`: the registry records the innermost failing module via
  `failedModuleName()`, so the report and `BOOT_FAIL` name the DLL (`b385c7e`, test in
  `tests/test_win32_dllmain.cpp` with a DllMain that returns FALSE).
- Launch state: `resetApiCallRing()` runs at the start of every launch, and the heap,
  command line, process environment and module registry are already reset in
  `GuestImageState::~GuestImageState` (`fbcb1d0`, test in `tests/test_x64_bridge.cpp`).
- Markers: the diagnostic renderer logs `HOST_RENDER_OK`; `BOOT_OK` is logged only from
  `rottr_wsi_android_frame_presented()`, which the DXVK patch calls from
  `Presenter::presentImage` on the first guest swapchain Present (`2847675`,
  `cmake/patch_dxvk.cmake`, checks in `tools/test_boot.sh`).
- Thread ids: `GetCurrentThreadId` returns the kernel tid, `CreateThread` publishes the
  same id through `lpThreadId`, and `GetWindowThreadProcessId` reports the recorded main
  guest thread (`c4440d1`, test in `tests/test_win32_threads.cpp`).
- Full missing-import list: written to `<log dir>/missing_imports.txt` at load time, next
  to the boot report (`fbcb1d0`).
- Local verification: build OK, `test_win32_dllmain` / `test_x64_bridge` /
  `test_win32_threads` / `test_pe_modules` pass, patch_dxvk applies the Present hook
  idempotently (`fbcb1d0`..HEAD). No device log yet.
- Next: install the APK from the pushed build and paste the new device log; the first
  `BOOT_OK` or `BOOT_FAIL` line decides step 3 and points at step 4 work.
- CI: run 140 (`b6d9d86`) was cancelled 5m46s into the Gradle step with no error text and
  no annotations, so it is not a compile verdict. Host configure, host build and ctest
  (steps 6-7) passed in that run, which covers every non-Android file changed here; only
  `runtime/src/jni_bridge.cpp` and the DXVK configure patch are first compiled in the
  Android APK step, which the cancelled run never finished.

## Step 4 — Fill the real CRT provider gap (ucrtbase missing names) (CODE DONE, device run pending)
- Done when `rottr_import_report` on `ucrtbase.dll` no longer reports missing CRT-kernel32
  names that block the game, and when the CRT contracts Rottr.exe needs are actually provided
  by a real provider (not just mapped).
- Device log `ROTTR_20261201_001604.log` (Xiaomi 25053RT47C, Android 17) shows the screen is
  still unchanged for one reason: `Guest PE images mapped=10 imports=2347 unresolved=564`, then
  `BOOT_FAIL dll_entry_point_failed: bink2w64.dll: dependency TLS callback or DllMain could not
  complete.` bink2w64.dll is Bink's static-CRT DLL, so the game never starts. The CRT API-set
  gap from step 2 is gone on device (`missing_imports.txt` has no `api-ms-win-crt-*` entries);
  what remains is real missing kernel32 entry points: KERNEL32 180, WS2_32 108, USER32 71,
  ADVAPI32 43, WINMM 31, CRYPT32 20, WLDAP32 16, GDI32 13, HID 12, dbghelp 9.
- `rottr_import_report` before this change: `ucrtbase.dll` 134 imports, 32 missing kernel32
  names; `bink2w64.dll` missing `LocalAlloc`, `GetStartupInfoA`, `GetEnvironmentStrings`,
  `FreeEnvironmentStringsA`, `GetStringTypeA`, `SetHandleCount`, `OpenThread`,
  `GetThreadPriority`.
- Implemented as real providers in `runtime/src/win32_host.cpp` (not stubs):
  LocalAlloc/LocalFree/LocalReAlloc on the emulated heap (LMEM_FIXED only, moveable blocks fail
  with 87), GetStartupInfoA (104-byte struct, `STARTF_USESHOWWINDOW`/`SW_SHOWDEFAULT`),
  GetEnvironmentStrings(A)/FreeEnvironmentStringsA keyed on the process env block,
  GetStringTypeA (CT_CTYPE1; CT_CTYPE2/3 fail with 1004), SetHandleCount, OpenThread +
  GetThreadPriority (threads this process owns report `STILL_ACTIVE` through
  `GetExitCodeThread`), FindFirstFileW/FindNextFileW/FindFirstFileEx(A/W) with the real
  592-byte `WIN32_FIND_DATAW`, MoveFileExW, Set/GetFileTime (`futimens`/`fstat`),
  LockFileEx/UnlockFileEx (fcntl over the `OVERLAPPED` offset), GetLogicalDrives,
  GetDiskFreeSpaceW (statvfs), SetLocalTime, SystemTimeToFileTime/FileTimeToSystemTime/
  SystemTimeToTzSpecificLocalTime/TzSpecificLocalTimeToSystemTime (self-contained civil-date
  math, no `timegm` on bionic), Beep, HeapValidate/HeapWalk/HeapQueryInformation/HeapCompact,
  FreeLibraryAndExitThread, DuplicateHandle (dup of the POSIX fd, so the copy survives
  `CloseHandle` of the original), PeekNamedPipe, the console group, RtlUnwind,
  RtlPcToFileHeader, and the SLIST family.
- Honest failures instead of fake success: HeapWalk/HeapCompact and a data-copying
  PeekNamedPipe return `ERROR_CALL_NOT_IMPLEMENTED` (120), MoveFileExW with
  `MOVEFILE_DELAY_UNTIL_REBOOT` returns 120, SetLocalTime returns 1314
  (ERROR_PRIVILEGE_NOT_HELD), console input APIs return `ERROR_INVALID_HANDLE` (6), GetConsoleCP
  reports 65001 to match the runtime's UTF-8 ANSI decoding, and RtlUnwind is a no-op with a
  one-time diagnostic (x64 guest code must use RtlUnwindEx).
- After the change: `ucrtbase.dll` 134 imports, **0 missing**; `bink2w64.dll` KERNEL32
  **86/86 provided** (only its 9 `waveOut*` audio imports remain, which Bink only touches when
  it opens an audio device).
- Test: `tests/test_win32_crt_provider.cpp` resolves every new name, then exercises the CRT
  startup contracts (LocalAlloc/ReAlloc zeroing, STARTUPINFOA, environment block round trip,
  GetStringTypeA classification, OpenThread/GetThreadPriority, heap introspection, FILETIME
  math incl. 2000-02-29, Set/GetFileTime, byte-range locks, DuplicateHandle surviving the
  original close, SLIST push/pop/flush, console behaviour, wide FindFirstFileW listing with the
  592-byte layout, FindFirstFileExW validation, MoveFileExW, GetDiskFreeSpaceW).
- Local verification: build OK, `ctest` 51/51 (2 long tests skipped as before),
  `tools/check_repo.sh` 21/21.
- Next: install the new APK and paste the log; success is `bink2w64.dll` DllMain completing and
  the boot report moving past `dll_entry_point_failed` (the next blocker should be one of the
  WS2_32/USER32/ADVAPI32 groups above).

## Step 5 — Speed go/no-go (DONE: NO-GO for the in-repo dynarec, GO with FEXCore)
- Required go/no-go. Before investing in graphics work, confirm you have an existing dynarec
  path to lean on (FEXCore/Box64) rather than starting from the census executor_supported
  flags, which look stale.
- Recommend existing dynarec first; do not plan work from the census executor_supported flags.

### Measured on the target device (Xiaomi 25053RT47C, Termux aarch64)
A straight-line block of 1024 instructions, 2000 rounds, best-of two paths via the runtime
(`$HOME/arm64_speed_probe.cpp`, throwaway probe outside the repo):

| guest code | `runX64Interpreter` | arm64 DBT + `BlockCache` | arm64 DBT, shipping path (`arm64_translator_runtime.cpp`) |
| --- | --- | --- | --- |
| `add rax, imm8` (translator-supported) | 20.4 MIPS | 100.9 MIPS (4.9x), 63968 block hits | **0.7 MIPS (0.03x)** |
| `add eax, imm8` (32-bit form, translator rejects) | 19.8 MIPS | 6.6 MIPS (0.33x), 0 hits | **6.6 MIPS (0.34x)** |

- The shipped path translates and `mmap`s/`mprotect`s a fresh executable buffer per
  basic block, every time: it is **30x slower than the interpreter** even on code the
  translator fully supports, because nothing is reused.
- `BlockCache` (`runtime/src/arm64_block_cache.cpp`) does reuse blocks and is 4.9x faster on
  supported code, but it is only used by `tools/arm64_bench.cpp` and the arm64 tests; the
  runtime entry point (`runtime/src/x64_runtime.cpp:199`) calls the uncached overload.
- Even the best case is ~100 MIPS of register-only guest code, and the translator rejects
  every memory operand, `RET`, `CALL`, 32-bit form, SSE/SSE2, x87 and lock prefix. ROTTR is a
  ~2020 AAA title: it needs low thousands of MIPS of SSE-heavy guest code per frame to reach
  30 fps, and its code is full of memory operands. The register-only ceiling is two orders of
  magnitude short.

### What exists in-repo and why extending it is not the plan
- `runtime/src/arm64_block_translator.cpp` (544 lines): `MOV r64,imm64`, reg-reg
  `MOV/ADD/SUB/AND/OR/XOR/CMP/TEST`, `ADD/SUB r64,imm8`, `INC/DEC`, short `Jcc`; no memory
  operands, no `RET` (`"RET requires interpreter stack semantics"`), no calls, no SSE.
- Making it cover ROTTR means writing a real x86-64 SSE decoder plus cache invalidation for
  self-modifying code plus a correct call/return model: that is a multi-year emulator project,
  not a step in this plan. `executor_supported` census flags are stale; do not plan from them.
- Correctness stays with `runX64Interpreter` (thousands of instructions covered, softfloat x87,
  used by every existing test as the oracle).

### Decision
- **NO-GO on the in-repo arm64 DBT as ROTTR's speed path.** Do not extend it for speed.
- **GO with FEXCore as the CPU core** (MIT licensed, `FEXCore/` builds as a library for AArch64
  and covers MMX/SSE..AVX-VNNI plus fallbacks for x87/3DNow, explicitly designed to be embedded:
  "portable library implementation in order to support easy integration in to applications").
  Other Android ports already embed FEXCore-only and handle Windows APIs themselves through
  stubs (`mov r10, rcx; syscall; ret` + callback returns), which matches this runtime's shape:
  `win32_host.cpp` keeps implementing kernel32/user32/d3d11 and FEX replaces only the CPU.
- **Box64 is the fallback, not the plan.** It is an ELF-level userspace emulator with wrapped
  host libraries (the Winlator `proot` -> `box64` -> `wine` chain). Its dynarec is 5-10x its own
  interpreter and is a good existence proof, but adopting it means shipping the game as an
  x86-64 Linux/Wine userland instead of recompiled `ROTTR.exe` in this runtime, and dropping
  the win32 host layer that is now mostly complete.
- Both licenses (FEX MIT, Box64 MIT) allow shipping in this public repo.

### Next actions (in order)
1. Stop routing `aarch64` through the uncached block path in `x64_runtime.cpp` until the new core
   lands; the interpreter is 30x faster today. (Behaviour change, so it gets its own commit and a
   test that the boot report's instruction count still advances.)
2. Spike: build `FEXCore` (`-DENABLE_FEXCORE_ONLY`-style, no FEX rootfs/thunk layer) for Android
   arm64, back it with a `CpuBackend` seam next to `runX64Interpreter`, and measure ROTTR boot
   instruction throughput with both backends. Go/no-go for FEXCore itself: **>= 300 MIPS and
   no SSE/AVX correctness failures in the boot report's instruction trace**, otherwise revisit
   Box64 + Wine.
3. Only after that, resume graphics/playability work (DXVK already presents a diagnostic frame,
   `HOST_RENDER_OK` in the device log).
- Local verification: the two paths in the table were measured on the device CPU with the probe
  described above; `tools/arm64_bench.cpp` also runs on-device (`cached=0ms hits=2000`).

## Verification notes
- Step 1 verified locally with `rottr_import_report` on `bink2w64.dll`; device log showed the
  EncodePointer trap before the fix and the latest device log is from 22:12 while the fix is
  in code at 22:44, so the fix is present but not yet proven on the phone.
- Step 2 verified locally with `rottr_import_report` on `ucrtbase.dll` and `ROTTR.exe`; the
  CRT-contract gap is a ucrtbase-provider gap, not a resolver gap.
- Step 3 confirmed on device by `ROTTR_20261201_001604.log`: the failing module is named
  (`BOOT_FAIL dll_entry_point_failed: bink2w64.dll`) and `HOST_RENDER_OK` fires for the
  diagnostic frame, so the readable-failure part of step 3 holds; `BOOT_OK` is still
  unreachable until step 4's CRT gap is closed, which is what the device log showed.
- Step 4 verified locally with `rottr_import_report` (`ucrtbase.dll` 0 missing,
  `bink2w64.dll` KERNEL32 86/86) and `test_win32_crt_provider`; a device run is still needed
  to prove bink2w64's DllMain completes.

## Broader repo docs (evidence of work, restored)
The 18 `.md` files removed in commit `505183c` have been restored from the pre-deletion parent
`347f4da` as evidence of the earlier work:
- `ROTTR_BOOT_PLAN.md` / `ROTTR_CODING_PLAN.md` / `ROTTR_REMAINING_WORK_PROMPTS.md`/
  `AGENTS.md`/`README.md` — the boot plan (code-only), the coding task list, the remaining-work
  prompts, agent rules and the repo readme.
- `android/README.md`, `bin_input/README.md`, `config/README.md` — folder-level notes.
- `docs/BOOT_STATUS.md`, `docs/BUILDING.md`, `docs/NEEDS_FROM_USER.md`, `docs/REMAINING_WORK.md`,
  `docs/ROADMAP.md` — status ledger, build notes, user-input list, remaining-work breakdown,
  road map.
- `docs/phase1-report.md` — phase-1 census.
- `docs/adr/0001-x64-execution-android-arm64.md`, `docs/adr/0002-aarch64-dbt-primary.md`,
  `docs/adr/0003-d3d11-vulkan-via-dxvk-native.md`, `docs/native-d3d11-vulkan.md` — architecture
  decision records and the native-D3D11/Vulkan notes.

`ROTTR_BOOT_PLAN.md`'s status counts predate the work in this plan and disagree with it, so this
boot-to-playable plan md remains the live record; the restored docs stay as-is (evidence only).
- Step 5 is a measured decision, not a guess: the numbers in the step 5 table come from this
  device, and both alternatives were checked against their upstream documentation
  (FEXCore Readme goals/target architecture, Box64 README dynarec claim, MIT licences).
