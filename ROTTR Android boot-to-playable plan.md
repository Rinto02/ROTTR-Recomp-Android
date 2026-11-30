# ROTTR Android: boot-to-playable plan

Prepared 30 Nov 2026 from repo commit abb90d3 and your 30 Nov device logs

## Verdict

The game does not boot yet. It stops inside the first DLL startup (bink2w64.dll) before any ROTTR.exe code runs. The immediate cause is a missing Windows function, `KERNEL32.dll!EncodePointer`. The loader points each missing import at a `ud2` trap, so the log shows it as an unsupported instruction.

`BOOT_OK first frame presented` is a false positive. It comes from the app's own Vulkan render thread, not from the game.

Booting is a long but workable chain of fixes. **Playable speed is very unlikely with the default executor**, which interprets x86-64. Stage 5 is a required go/no-go.

## What the logs show

- 9 images mapped, 2213 imports, 1046 unresolved (685 unique by DLL and name). ROTTR.exe alone has 411 unresolved.
- About 280 unique ones are `api-ms-win-crt-*` imports. The loader maps these to `ucrtbase.dll`, which was not among the analyzed game files.
- 5 `Rtl*` functions are registered under ntdll.dll only, but are imported from KERNEL32.
- 7 more functions have code in `win32_host.cpp` but were not found in a host export table.
- Guest calls made before the crash: time, process and thread ID, tick count, performance counter, HeapCreate, HeapSetInformation.
- The second launch in the same process still lists the first launch's API calls, so state is not reset.
- `GetCurrentThreadId` returns a 64-bit pthread pointer. Windows expects a 32-bit ID.
- Shader compile failures from AdrenoVK appear on the app's UI thread. They are not the boot blocker.
- The census `executor_supported` flags look stale (movaps and int3 are marked unsupported but the executor has cases for them). Do not plan work from that list.

## Step 1: apply the first patch

The attached patch adds EncodePointer and DecodePointer, and exports the 12 already-written functions from kernel32. It builds on x86-64 Linux and ctest reports no failures. ARM64, harness and lifted tests were skipped, and it has not run on your phone.

### Status (30 Nov 2026, after commit 7a0206d): applied, needs device rerun

- `host_EncodePointer` is exported from `kernel32.dll` and `DecodePointer` is the same identity function, so `Decode(Encode(p)) == p`.
- Verified locally without the phone: `rottr_import_report` on `bink2w64.dll` now reports 0 missing for `EncodePointer`/`DecodePointer` (KERNEL32 78/86 provided).
- Added `tests/test_win32_encoding.cpp` coverage for the encode/decode round trip.
- **Not yet proven on the phone.** The 22:12 device log still shows the trap because it predates the commit. The step stays open until a fresh boot report stops on the *next* missing import instead of `EncodePointer`.

### Local test locations (do not commit any of these)

| What | Path |
| --- | --- |
| Game folder | `/storage/emulated/0/Download/Maglev/ROTTR` (`~/storage/downloads/Maglev/ROTTR`) |
| DXVK source | `/storage/emulated/0/Download/dxvk-3.2` (`~/storage/downloads/dxvk-3.2`; the older `~/storage/downloads/dxvk` path does not exist) |
| ucrtbase.dll | inside the game folder, supplied by the owner; never commit it |
| ROTTR.exe + census | `bin_input/` inside the repo; git-ignored, never commit it |
| Device logs | `/storage/emulated/0/ROTTR-logs` |

### How to run every test, no skipping

```bash
cd ~/storage/downloads/ROTTR
# Build in Termux home: /storage/emulated/0 is FUSE and cannot extract the
# zydis tarball symlinks.
cmake -S . -B ~/rottr-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ~/rottr-build -j$(nproc)
export ROTTR_TEST_TMP=$HOME/rottr-testtmp && mkdir -p "$ROTTR_TEST_TMP"
ctest --test-dir ~/rottr-build --output-on-failure
# Harness/lifted need unicorn + Remill; install them instead of skipping.
ROTTR_REQUIRE_REMILL=1 REMILL_INCLUDE=... ctest --test-dir ~/rottr-build -R 'harness|lifted' --output-on-failure
~/rottr-build/rottr_import_report "$GAME/ROTTR.exe"   # import gap census
bash android/run_boot.sh 120                          # device boot, needs adb
```

Done when the log no longer stops on EncodePointer.

## Step 2: supply the C runtime

1. already placed  ucrtbase.dll into the game folder. Never commit it.
2. Implement whatever ucrtbase itself imports from kernel32 and ntdll. Expect new missing names.

Done when no `api-ms-win-crt-*` import is unresolved.

## Step 3: make failures readable

1. In the `dll_entry_point_failed` path of `jni_bridge.cpp`, look up the fault address with `missingImportAt`, fill `unresolved_imports_hit`, and name the failing DLL.
2. Write the full missing-import list to a file, not only the first 8.
3. Clear the API call ring, heap handles and module state between launches, or force a fresh process per launch.
4. Rename the launcher marker to `HOST_RENDER_OK`. Log `BOOT_OK` only on the first Present call made by the game. Update `run_boot.sh` and `test_boot.sh`.
5. Return `gettid()` from GetCurrentThreadId, and use the same ID in CreateThread, OpenThread and the user32 window code.

Done when one report tells you exactly what to implement next.

## Step 4: close the Windows API gap

After steps 1 and 2 roughly 390 unique names remain, before counting new ones from ucrtbase. Work in the order the game hits them. Give each function real behavior and a test. Avoid blanket success stubs, which cause crashes far from their source.

| Batch | Scope |
| --- | --- |
| 4a | DLL startup: LocalAlloc, LocalFree, GetStartupInfoA, environment strings, SList, InitializeCriticalSectionEx, SetHandleCount |
| 4b | Threads and sync: OpenThread, priorities, mutexes, semaphores, waitable timers, thread pool, InitOnce |
| 4c | Files: FindFirstFile family, file times, MoveFileExW, DuplicateHandle |
| 4d | user32 (62) and gdi32 (12): window, message loop, display modes |
| 4e | advapi32 (35), winmm (28), hid, msacm32 |
| 4f | ws2\_32 (46), wldap32, crypt32, wininet, winhttp: documented offline errors |

Done when every DllMain returns and ROTTR.exe reaches its entry point.

Steam: keep the genuine ownership check. If the game stops because it needs a running Steam client, treat that as a real blocker. Do not bypass or emulate the DRM.

## Step 5: speed go/no-go

Do this early, alongside step 4.

1. Benchmark `x64_exec` on the phone and record millions of guest instructions per second.
2. Compare with the ARM64 block translator on the same test programs.
3. Evaluate an existing dynamic recompiler (FEXCore, or Box64's dynarec) as the CPU backend. Check license, Android build, and how it calls your host functions.
4. Decide before investing further in graphics.

Go only if one backend runs CPU-heavy tests at a usable fraction of native speed. Growing your own translator to cover this game is a very large project. Winlator remains the practical way to play meanwhile.

## Step 6: graphics

1. Choose one D3D11 path. Recommended: DXVK Native, with the custom device and shader code kept only for tests.
2. Verify guest COM calls reach DXVK for device, swapchain, resources and Present.
3. Check required Vulkan features on the Adreno driver and log any that are missing.
4. Milestones: device created, clear color from the game, first video frame, main menu.

## Step 7: playable

1. Audio (XAudio2, WASAPI) without stalls.
2. Controller and touch input in menus and gameplay.
3. Save and load.
4. Exception unwinding under real game faults.
5. Profile the first level, then fix the slowest paths.

Done when the first level runs for 30 minutes with sound, input and saves, at a frame rate you accept.

## Rules for whoever codes this

1. One blocker per commit, with a test.
2. After each change: run ctest, build in CI, run on the phone, attach the new boot report.
3. Claim progress only from log evidence.
4. Keep game files and Microsoft DLLs out of the repo.
