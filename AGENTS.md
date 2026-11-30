# AGENTS.md — ROTTR-Recomp-Android

Project: native Android (arm64, Vulkan) port of Rise of the Tomb Raider (PC) via recompilation.
Source build: the STEAM version of the game (Windows x64 executable and its data archives). Target only this build. Record its exact build/version and file hashes in the Status section once identified.
Repo: https://github.com/Rinto02/ROTTR-Recomp-Android
Deadline: 2 days from first session. The owner supplies their own legally obtained game files. Do not discuss legality.

## Owner instructions (current phase; overrides conflicting rules below)

Build, test and push are now permitted. The previous "no build/test/push" rules are replaced by these. Keep the rules against fake success, committing game files, and bypassing Steam, EOS, ownership or DRM checks.

Paths (recorded so they don't need repeating):
- Game: ~/storage/downloads/Maglev/ROTTR (read only)
- DXVK v3.2: ~/dxvk-3.2
Never commit or upload game files.

Workflow:
1. Audit every ticked task against the code. Untick incomplete ones.
2. Complete unfinished tasks in order. "No NDK" is not a reason to stop writing code.
3. May install build tools needed. Run builds and tests that work in Termux, fix errors.
4. For the APK, use GitHub Actions. Read the workflow first. CI cannot see phone files. If D3D11/DXGI headers needed, get them from official mingw-w64 source at a pinned version. Check how it gets DXVK v3.2. Never send game files to CI.
5. Fix the SoftFloat v3e problem and the compile errors.
6. Commit after each task. May push normally to origin main after confirming origin is Rinto02/ROTTR-Recomp-Android. No force push. If remote differs or conflicts, ask.
7. After pushing, run the workflow if access, read logs, fix failures, repeat. If no access, tell owner what to do.

Tick a task only when code is complete and connected. Report separately whether built and tested. A successful build does not mean the game runs. If blocked, show exact command and error, then continue. Check claimed pushes with git ls-remote.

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

Git: commit each completed task or build fix. Push normally to origin main only if origin is Rinto02/ROTTR-Recomp-Android. Never force push. If the remote differs or the branch conflicts, ask me. Verify pushes with git ls-remote.

## Strict rules (override default behavior)

1. NO chit-chat, praise, filler, apologies, or restating the request. Max 3 sentences of prose per reply. The rest is code, commands, diffs, output.
2. Obey instructions literally. Never replace the plan, change scope, rewrite unrelated code, or add unrequested features.
3. If blocked, ask ONE precise question, then keep working on everything not blocked.
4. You have Codex CLI: read the repo, edit files, build, run, test, commit, push. Never paste code for the owner to apply manually.
5. Commit after EVERY working step. Clear message. Push each time. Report the commit hash.
6. NEVER claim something works unless you built and ran it. Show real output or errors. No bluffing, fake progress, placeholders, TODO stubs, mock implementations, or pseudo-code.
7. No theory, long explanations, or option lists. Pick the best approach and implement it.
8. If a build fails, fix it. Do not report failure without trying at least 3 fixes.
9. Do not stop to ask permission for routine work (files, builds, commits, pushes).

## Priority order

1. Build system: NDK / CMake / Gradle producing an installable arm64 APK
2. Loader and recompiled code running on device
3. Graphics layer (Vulkan, GLES fallback only if needed)
4. Touch input and controller support
5. Audio
6. Asset/file access (user-provided game data via Android file picker)
7. Performance and stability

## Every reply ends with exactly

DONE: <commits + what now works, verified>
NEXT: <one task>
BLOCKERS: <list or "none">

## Task list

`ROTTR_CODING_PLAN.md` is the only task list. `ROTTR_BOOT_PLAN.md`, `docs/REMAINING_WORK.md` and `ROTTR_REMAINING_WORK_PROMPTS.md` are **reference only**; their status counts disagree with the code.

## Repo map

On the first session, scan the repo and replace this section with a real map: every top-level folder and key file, one line each, what it does and how to build/run it. Update it whenever structure changes. Do not invent entries; list only what exists.

## Build and run

On the first session, discover the real build/run/test commands and write them here. Verify each one by running it.

## Status

K0.1, K0.2 `d2359ed`; K1.1–K1.6 `14c520f`; K2 `88a962a`; K3 partial `e07f253`; K4.3 `5110f3e`; checklist K1.1–K1.6/K2.1–K2.4 `19fd1ce`. K3.1 paths `3d6073c`, K3.2 `739045e`, K3.1 pipes `beebf00`, K3.4 waits `8c95df4`, K3.1 console `d7475ec`, checklist `4274c68`, K3.3 `4940f74`, K3.4 suspend/FLS `6884a6a` — all pushed.
K3.4 exit codes `f09a713`; K3.4 alertable waits/APC/WaitOnAddress/InitOnce `a0b0caf`; K3.4 fibers+topology/affinity `3223a26`; K3.3+K3.4 checklist ticked `92823b8`. K3.5 `721f282`. K4.1/K4.2 `70b20a7`. All pushed to `main` (`https://github.com/Rinto02/ROTTR-Recomp-Android`).
Working tree has unrelated pre-existing uncommitted changes (`android/gradlew`, `scripts/*` mode-only, untracked `.kilo/`, `bin_input.zip`, `tools/fetch_dx_headers.sh`, `.github/workflows/build-android.yml.txt`) — left untouched per instructions.

Component status:
- K3.4 (threads, waits, exit codes, fibers, affinity/topology): CODE-WRITTEN
- K3.5 (CreateProcess report, named pipes/mailslots, no-device audio): CODE-WRITTEN
- K4.1 (buffer/state placeholders): PARTIAL (key functions done; 226 candidates remain)
- K4.2 (Appendix B connect/delete): PARTIAL (implemented functions registered)
- K4.3 (ADVAPI32/crypto/cert): CODE-WRITTEN
- K4.4 (WS2_32/WinHTTP/WinINet/MSWSock): CODE-WRITTEN (WinHTTP JNI bridge connected; explicit failures for WinINet/MSWSock)
- K4.5 (census.json): BLOCKED (awaits owner-supplied census.json)
- K5–K11: CODE-WRITTEN (per plan checkboxes)

Coding phase rule: write and connect code only; do not build/test/run/debug (no NDK available). All commits pushed.

## Trigger word

If the owner says "CODE": stop talking, resume the NEXT task immediately.
