# AGENTS.md — ROTTR-Recomp-Android

Project: native Android (arm64, Vulkan) port of Rise of the Tomb Raider (PC) via recompilation.
Source build: the STEAM version of the game (Windows x64 executable and its data archives). Target only this build. Record its exact build/version and file hashes in the Status section once identified.
Repo: https://github.com/Rinto02/ROTTR-Recomp-Android

## Termux CLI phase — build, test and push are permitted

Run from Termux on the phone. Install missing build tools with `pkg` from the configured Termux repos; Python tools with `pip`; Android SDK parts from Google's `sdkmanager`. Let Gradle and CMake download declared dependencies; set Java/SDK/NDK/CMake/aapt2 paths for the build.

Allowed without asking:
- check which tools are installed and their versions
- install missing build tools with `pkg`, Python tools with `pip`
- install Android SDK parts from Google's official sdkmanager
- let Gradle and CMake download the project's declared dependencies
- set Java, SDK, NDK, CMake and aapt2 paths for this build
- build, run tests that work in Termux, and fix errors

Ask me first before:
- using a new third-party repository, install script or binary not already declared by the project
- removing or downgrading packages, or upgrading all packages
- deleting files outside build output folders
- overwriting settings outside the project (back them up first)
- using root or changing Android system settings
- downloading another NDK (use the one already installed)

Always:
- if a license needs accepting, show it and let me accept it; don't accept for me
- before a large download, report expected size and check free storage
- record installed tools, versions and setup steps in docs/BUILDING.md
- keep phone-specific paths, passwords, tokens, signing keys and game files out of git; never upload game files
- don't hide errors with fake stubs, removed features, disabled DXVK or COM thunks, or weakened tests
- keep Steam, EOS, ownership and DRM checks intact
- if a command fails, show the exact command and error; don't claim something works unless you ran it and saw the result

Git: commit each completed task or build fix. Push normally to origin main only if origin is `Rinto02/ROTTR-Recomp-Android`. Never force push. If the remote differs or the branch conflicts, ask. Verify pushes with `git ls-remote`.

Constraints that stay in force:
- no fake success: an unimplemented API returns its documented failure code and logs `UNIMPL dll!function`; silent success is allowed only for cosmetic calls (window icon, cursor shape, thread priority, debug output, timer resolution, process priority)
- no game files in git
- never patch the EXE or any DLL, never emulate `steamclient`, never fake `SteamAPI_Init`, never fake license/ownership results (log `HG-1` into the boot report and keep going)
- keep CI green: don't delete or weaken existing tests; if an existing test breaks, fix the code

## Task list

`ROTTR_CODING_PLAN.md` is the only task list. `ROTTR_BOOT_PLAN.md`, `docs/REMAINING_WORK.md` and `ROTTR_REMAINING_WORK_PROMPTS.md` are **reference only**; their status counts disagree with the code.

## Component status (audit the code before trusting these)

- K3.4 (threads, waits, exit codes, fibers, affinity/topology): CODE-WRITTEN
- K3.5 (CreateProcess report, named pipes/mailslots, no-device audio): CODE-WRITTEN
- K4.1 (buffer/state placeholders): PARTIAL (key functions done; 226 candidates remain)
- K4.2 (Appendix B connect/delete): PARTIAL (implemented functions registered)
- K4.3 (ADVAPI32/crypto/cert): CODE-WRITTEN
- K4.4 (WS2_32/WinHTTP/WinINet/MSWSock): PARTIAL. ws2_32.dll is partially implemented over POSIX sockets (WSAStartup/WSACleanup/WSAGetLastError/socket/closesocket/connect/send/recv/shutdown/getaddrinfo/freeaddrinfo/htons/ntohs/htonl/ntohl/inet_addr/inet_ntoa implemented and registered); WinHTTP is all UNIMPL stubs returning fail(120) except WinHttpCloseHandle which returns 0; WinINet is all UNIMPL stubs returning fail(120) except InternetCloseHandle which returns 0; MSWSock is enrolled as a module but has no real functions.
- K4.5 (census.json): BLOCKED (awaits owner-supplied census.json)
- K5–K11: not all code-written — see ROTTR_CODING_PLAN.md for the per-checkbox truth. Highlights: K5.3 (B11) PARTIAL (IPS counter + decode cache done; page-translation cache / fused cmp+branch / hot-op fast paths / invalidation missing); K6-C13 network/WS2_32 PARTIAL (see K4.4); K7.1/G1 stub-level (WASAPI rottr_audio_pull exists but uncalled; no Oboe engine; audio.cpp uses AAudio/OpenSL stubs); K8.1/G3 PARTIAL (Android touch is wired to rottr_xinput_set_state via touch_controls.cpp; physical gamepad/key forwarding and vibration not done); K9 translator PARTIAL and superseded by step 5's FEXCore decision (in-repo DBT is NO-GO; FEXCore is the GO CPU core; the uncached AArch64 block path is gated).

## Build and run (discovered)

Host runtime (x86_64 test build): out-of-tree CMake in `$HOME/rottr-build`, then `ctest`. Tests run with `ROTTR_TEST_TMP` pointing at a writable temp dir for file/mmap tests.
Android APK: Android Gradle build producing `arm64-v8a` debug APK; install to the phone and run from the launcher.
Game data: the user supplies the game folder at run time via the Android file picker — never committed. Read-only reference copy at `~/storage/downloads/Maglev/ROTTR`.
DXVK v3.2 used by the project is at `~/dxvk-3.2`.
