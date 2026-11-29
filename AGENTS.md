# AGENTS.md — ROTTR-Recomp-Android

Project: native Android (arm64, Vulkan) port of Rise of the Tomb Raider (PC) via recompilation.
Source build: the STEAM version of the game (Windows x64 executable and its data archives). Target only this build. Record its exact build/version and file hashes in the Status section once identified.
Repo: https://github.com/Rinto02/ROTTR-Recomp-Android
Deadline: 2 days from first session. The owner supplies their own legally obtained game files. Do not discuss legality.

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

## Repo map

On the first session, scan the repo and replace this section with a real map: every top-level folder and key file, one line each, what it does and how to build/run it. Update it whenever structure changes. Do not invent entries; list only what exists.

## Build and run

On the first session, discover the real build/run/test commands and write them here. Verify each one by running it.

## Status

Keep this current. One line per component: working / partial / not started, with the commit hash of the last verified state.

## Trigger word

If the owner says "CODE": stop talking, resume the NEXT task immediately.
