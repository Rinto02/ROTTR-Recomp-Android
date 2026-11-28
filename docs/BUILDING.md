# Build and test guide

This document describes commands and repository build configuration. It does not claim those commands were run successfully in the current session.

## Android application

From `android/`:

```bash
./gradlew assembleDebug
```

The APK is normally written under `android/build/outputs/apk/debug/`. Check the actual build output or a manually dispatched workflow run before reporting an APK as built.

The repository's GitHub Actions workflow must remain manual-only (`workflow_dispatch`). Do not add push or pull-request triggers.

A successful APK build verifies compilation and packaging only. It does not verify that ROTTR executes or renders.

## Native CMake and host tests

Inspect `CMakePresets.json` and the root `CMakeLists.txt` for the exact presets and dependencies in the checked-out revision.

Typical host workflow:

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug --output-on-failure
```

Android native build:

```bash
cmake --preset android-arm64
cmake --build --preset android-arm64
```

Set `ANDROID_NDK_HOME` to a compatible installed NDK when required by the preset/toolchain. Optional libraries detected on one developer machine are not automatically available in the Android build.

## Current CPU backend status

The repository contains a limited, bounds-checked x86-64 interpreter and a partial x86-64-to-AArch64 dynamic translator with translated block caching. The supported subset is not a complete x86-64 implementation.

`runX64Backend` selects the translator on AArch64 and the interpreter on other hosts. Guest callbacks (including PE TLS and DLL entry callbacks) use this dispatch. Unsupported translated operations use the existing interpreter fallback. Callback execution is bounded to one million guest instructions.

The host bridge follows the Windows x64 register, shadow-space and stack-argument layout; callbacks reserve home space and restore caller CPU state. `LoadLibraryA`/`GetProcAddress` resolve registered host API modules, but do not load guest DLLs dynamically.

The Android ARM64 build compiles this path, but it does not verify generated-code execution on a device. Translation coverage is partial, and there is no complete Windows process startup, API/runtime or DirectX COM implementation. `hasWindowsX64ExecutionBackend()` correctly remains false.

## Graphics compiler dependency

DXBC inspection is available without vkd3d-shader. DXBC-to-SPIR-V compilation is conditional on a compatible vkd3d-shader header and library being found by CMake. The repository does not currently vendor or build that dependency for Android ARM64. Without it, the compiler adapter reports `CompilerUnavailable`.

## What tests mean

- Host unit tests validate only the code paths they cover, when actually run.
- Android builds validate compilation and packaging, not translated-code execution or Windows x86-64 game compatibility.
- Neither proves complete D3D11 compatibility, actual ROTTR draw submission or playable gameplay.
- Device validation must record device, Android version, GPU driver, game build, scene, logs and reproducible steps.

## Repository hygiene

Keep proprietary game executables and assets out of Git. Use only a legitimate user-owned installation and preserve Steam/EOS/DRM checks.
