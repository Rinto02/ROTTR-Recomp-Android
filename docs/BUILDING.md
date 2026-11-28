# Build and test guide

This document describes commands and repository build configuration. It does not claim those commands were run successfully in the current session.

## Android application

From `android/`:

```bash
./gradlew assembleDebug
```

The APK is normally written under `android/build/outputs/apk/debug/`. Check the actual build output or a manually dispatched workflow run before reporting an APK as built.

The GitHub Actions workflow runs on pushes and pull requests targeting `main`, and can also be started with `workflow_dispatch`. It runs the host test suite, builds Android ARM64, and publishes APK and Windows test-program artifacts.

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

An unsupported x86-64 instruction reports its guest RIP and up to 15 instruction bytes in the run result and Android logcat. This is diagnostic support only; the app does not yet execute ROTTR, so a game instruction inventory is still unavailable.

PE static TLS templates can be copied into per-thread guest blocks with `PeModuleRegistry::initializeThreadTLS`; the caller supplies and connects each TEB TLS vector and releases returned blocks at thread exit. `callEntryPoints` invokes DLL TLS callbacks before `DllMain`. The host TLS test exercises relocated TLS VAs, zero-fill, separate thread blocks and the `GS:[0x58]` lookup pattern. CI also builds an MSVC static-TLS fixture; neither check establishes device execution.

The host API registry provides SRW shared/exclusive acquisition, try-acquire and release calls, plus condition-variable waits using critical sections or either SRW lock mode. `tests/test_win32_sync` covers timeout reporting, recursive critical-section restoration, wake-one/wake-all behavior, non-owner release rejection and concurrent lock updates. Device execution remains unverified.

## Graphics compiler dependency

DXBC inspection is available without vkd3d-shader. DXBC-to-SPIR-V compilation is conditional on a compatible vkd3d-shader header and library being found by CMake. The repository does not currently vendor or build that dependency for Android ARM64. Without it, the compiler adapter reports `CompilerUnavailable`.

## What tests mean

- Host unit tests validate only the code paths they cover, when actually run.
- Android builds validate compilation and packaging, not translated-code execution or Windows x86-64 game compatibility.
- Neither proves complete D3D11 compatibility, actual ROTTR draw submission or playable gameplay.
- Device validation must record device, Android version, GPU driver, game build, scene, logs and reproducible steps.

## Repository hygiene

Keep proprietary game executables and assets out of Git. Use only a legitimate user-owned installation and preserve Steam/EOS/DRM checks.
