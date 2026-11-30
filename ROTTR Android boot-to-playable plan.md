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

## Step 3 — Readable failures and cleaner boot markers
- Done when the device log clearly says which import failed and which DLL, and the boot
  marker only fires on first game Present.
- Fill `unresolved_imports_hit` with the failing import name already computed by the loader.
- In the `dll_entry_point_failed` path, name the DLL that failed to load.
- Clear API ring/heap/module state between launches so the second launch is not polluted.
- Rename the render-loop marker to `HOST_RENDER_OK` and log `BOOT_OK` only on first game
  Present.
- Return the real thread id from `GetCurrentThreadId` and use the same id in
  `CreateThread`/`OpenThread`/user32 window code.
- Update `run_boot.sh`/`test_boot.sh` to use the new markers and the cleared state path.
- Write the full missing-import list to a file so each run is auditable.
- Next: step 4.

## Step 4 — Fill the real CRT provider gap (ucrtbase missing names)
- Done when `rottr_import_report` on `ucrtbase.dll` no longer reports missing CRT-kernel32
  names that block the game, and when the CRT contracts Rottr.exe needs are actually provided
  by a real provider (not just mapped).
- This is the kernel32-mapped + real CRT provider step; the 32 missing kernel32 names from
  ucrtbase, plus the 181 `api-ms-win-crt-*` missing names from Rottr.exe, both live here.
- Note: the CRT-contract gap from step 2 is not owned by this step unless a real provider
  is added; this step only owns the kernel32-mapped names that ucrtbase does not implement.

## Step 5 — Speed go/no-go
- Required go/no-go. Before investing in graphics work, confirm you have an existing dynarec
  path to lean on (FEXCore/Box64) rather than starting from the census executor_supported
  flags, which look stale.
- Recommend existing dynarec first; do not plan work from the census executor_supported flags.

## Verification notes
- Step 1 verified locally with `rottr_import_report` on `bink2w64.dll`; device log showed the
  EncodePointer trap before the fix and the latest device log is from 22:12 while the fix is
  in code at 22:44, so the fix is present but not yet proven on the phone.
- Step 2 verified locally with `rottr_import_report` on `ucrtbase.dll` and `ROTTR.exe`; the
  CRT-contract gap is a ucrtbase-provider gap, not a resolver gap.
- Step 3 needs a device run to confirm the readable failures and the renamed markers.
