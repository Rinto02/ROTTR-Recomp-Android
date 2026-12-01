# Rise of the Tomb Raider — Native Android Port

A work-in-progress native Android ARM64 project targeting Rise of the Tomb Raider (ROTTR), with Vulkan rendering and Android-native controls.

> **Current result: not playable.** The Android Play path maps the user's PE image and available DLL dependencies, sets up a minimal guest stack/TEB/TLS, runs DLL attach callbacks, and performs unbounded guest execution of the EXE entry point (the old bounded 20,000-instruction diagnostic probe is gone). This is diagnostic execution, not a game boot. The Vulkan surface still presents a diagnostic frame; no actual ROTTR frame has been rendered.

## Evidence-based status

| Area | Repository evidence | Status |
|---|---|---|
| Android app / ARM64 packaging | Android Gradle module, JNI and native ARM64 build configuration | ARM64 debug APK built successfully on 2026-11-28; device execution not verified |
| Game folder selection | Android storage picker / launcher code | Implemented foundation; does not boot game |
| PE executable inspection | `runtime/src/pe_inspect.cpp` | Read-only header/import inspection |
| x86-64 interpreter | `runtime/src/x64_interpreter.cpp`, runtime API and test source | Limited instruction subset implemented; host CTest suite passes (architecture-dependent skips apply), including native differential arithmetic checks |
| x86-64 → ARM64 DBT/JIT | Partial translator, block cache, and production callback dispatch | Partial; ARM64 device execution and broad ISA coverage not verified |
| PE32+ loading | `PeImage` and `PeModuleRegistry`; Android Play maps ROTTR.exe and available DLL dependencies from the selected game folder | Partial; unresolved imports are trapped/reported; process initialization and entry execution are unbounded (the bounded diagnostic probe is gone) |
| Windows API / NT compatibility | Host export modules with tested API subsets | Partial; dynamically required APIs and exact Windows semantics are incomplete |
| DLL/dependency loading | `PeModuleRegistry` resolves host exports and maps available imported DLL files from Android's selected folder | Partial; missing dependencies/imports remain trapped, and guest dynamic loading is not integrated |
| Vulkan Android presentation | Native surface/swapchain diagnostic renderer | Foundation present; diagnostic output, not game rendering |
| D3D11-to-Vulkan | DXVK Native v3.2 pin, Android WSI patch, guest COM proxy and D3D11/DXGI entry points | Integration source is present; Android build, guest Present and real game draws remain unverified |
| Vulkan resources and commands | `runtime/src/graphics/vulkan_backend.*` | Partial backend primitives; not connected to game calls |
| DXBC handling | Project parser; DXVK Native's `dxbc-spirv` candidate | Parser present; DXVK compiler path not integrated |
| Actual ROTTR draw stream/frame | No guest game runtime or connected game command stream | Not achieved |
| Audio, controller/touch overlay, HUD | Source foundations exist for some input/audio components | Game integration not verified; configurable in-game HUD not complete |
| Gameplay/performance/release | No gameplay baseline | Not started / not verified |

The detailed, authoritative status is [docs/ROADMAP.md](docs/ROADMAP.md). Graphics boundaries are in [docs/native-d3d11-vulkan.md](docs/native-d3d11-vulkan.md).
The selected graphics backend direction and integration gates are in [ADR 0003](docs/adr/0003-d3d11-vulkan-via-dxvk-native.md).

## Selected CPU direction

ROTTR is a Windows AMD64 executable; Android runs ARM64. This is **not same-ISA native code execution (NCE)**. The selected long-term CPU strategy is a project-owned x86-64-to-AArch64 dynamic binary translator (DBT/JIT) with a native code cache. The existing limited interpreter is retained as a correctness reference and temporary fallback.

**Important:** the DBT/JIT is partial. Guest callback execution selects the translated backend on ARM64, with interpreter fallback for unsupported code; this does not provide complete x86-64 execution or a Windows process runtime. The ARM64 translated path has not yet been verified on the target device. See [ADR 0002](docs/adr/0002-aarch64-dbt-primary.md).

## Intended product architecture

1. Android owns the application lifecycle, storage access, window, settings, input and Vulkan device.
2. A guest CPU runtime, PE loader, Windows API compatibility layer and dependency loader execute the user's legitimate Windows game installation.
3. D3D11 calls/resources/shaders/state are translated to Vulkan.
4. Actual game rendering is presented through Android's Vulkan swapchain.
5. Android-native audio, controls, HUD and performance work are integrated and measured.

CPU execution, PE loading, Windows compatibility and graphics translation are separate engineering workstreams. A diagnostic Vulkan frame, PE inspection, or successful APK build is not a game boot.

## Build and verification

- [android/README.md](android/README.md) — Android debug APK.
- [docs/BUILDING.md](docs/BUILDING.md) — native build and test commands.
- [docs/ROADMAP.md](docs/ROADMAP.md) — implementation and verification gates.

This documentation update is code-only: no build, test, or on-device run was performed as part of it. Authored test files are not claimed as passing. The step-by-step status is tracked in [ROTTR_BOOT_PLAN.md](ROTTR_BOOT_PLAN.md) and summarised in [docs/BOOT_STATUS.md](docs/BOOT_STATUS.md).

## Repository rules

- Keep active development on `main`; do not create unnecessary branches.
- CI is not configured in this repository; the only workflow file (`.gitlab/workflows/build-android.yml`) is currently removed in the working tree and must not be relied on until restored.
- Do not commit game executables, proprietary assets, credentials or signing keys.
- Preserve Steam/EOS ownership and DRM checks.
- Mark work complete only when code is present, integrated as claimed, and relevant tests/device checks have actually passed.

Research project; not affiliated with Crystal Dynamics, Eidos-Montréal, Square Enix or Valve.
