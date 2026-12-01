# Project roadmap and implementation status

**Reconciled:** 2026-11-28
**Overall status:** foundational native Android work; no verified ROTTR gameplay.

This file is the project status source of truth. Status describes code present in the repository, not plans, authored-but-unrun tests, or assumptions.

## Status labels

- **IMPLEMENTED** — source code exists for the stated limited scope.
- **PARTIAL** — some primitives exist; required coverage or integration is missing.
- **IMPLEMENTED — NOT TEST VERIFIED** — code/test source exists, but no successful test evidence is recorded.
- **SELECTED — NOT IMPLEMENTED** — architecture chosen; no implementation yet.
- **NOT STARTED** — required code is absent.
- **NOT VERIFIED** — no current reproducible build/device evidence.

## Current milestone summary

| Workstream | Evidence in repository | Honest status |
|---|---|---|
| Android app / ARM64 project | Gradle app, JNI, native renderer sources | Foundation implemented; ARM64 debug APK built successfully on 2026-11-28 |
| Game directory selection | Android launcher/storage selection code | Basic UI path exists; no game boot |
| PE inspection | `runtime/src/pe_inspect.cpp` | Read-only inspection implemented; no PE loader |
| x86-64 interpreter | `runtime/src/x64_interpreter.cpp`, runtime header and CMake test target | Limited subset implemented; host suite and native differential ADD/logic/compare tests pass. |
| x86-64 → AArch64 DBT/JIT | Partial translator, block cache, and `runX64Backend` callback dispatch | Partial; ARM64 device execution and broad ISA coverage not verified |
| Windows PE loader | `PeImage` section mapping, relocation, import/export, TLS and entry-callback paths | Partial; no complete process initialization |
| Windows API / NT layer | Host export modules and tested API subsets | Partial; not game compatible |
| Guest DLL loading | `PeModuleRegistry` dependency resolution, exports, forwarders and initialization ordering | Partial; `LoadLibraryA`/`GetProcAddress` resolve registered host modules only; dynamic guest DLL loading and game DLL coverage remain incomplete |
| DXGI/Vulkan formats | Mapping and size helpers | Partial subset implemented |
| D3D11 device/context | DXVK Native v3.2 pin, D3D11/DXGI creation entry points, generated COM proxies and Android WSI source | Partial integration; Android build, guest Present and actual game draw stream remain unverified |
| Vulkan resource backend | Buffers, images, uploads, copies, layout tracking | Partial primitives |
| DXBC | Container/token parser and optional compiler adapter | Parser present; ARM64 compiler not provisioned |
| Vulkan shader/pipeline/draw primitives | Backend functions exist | Implemented as primitives; not game integrated |
| Actual game draw stream | No guest runtime integration | Not started |
| First actual ROTTR frame | No evidence | Not achieved |
| Audio/input/touch/HUD integration | Supporting source modules exist | Partial/unverified; not connected to running game |
| Performance/release validation | No gameplay baseline | Not started |

## M0 — Android application foundation

**Status: PARTIAL**

Present:
- Android Gradle application and ARM64 native build configuration.
- Launcher and storage-folder selection foundations.
- JNI/native window and Vulkan renderer sources.
- Diagnostic Vulkan presentation path.

Not established:
- A current successful build from this exact revision.
- Full lifecycle/surface-recreation stability across target devices.
- Game startup.

## M1 — Game installation inspection

**Status: PARTIAL**

Present:
- Read-only PE32+ executable inspection and metadata reporting.
- Local game input guidance; proprietary game files are not committed.

Missing:
- Complete selected-folder validation and game-data inventory.
- Safe runtime game-data mount.
- PE image mapping, relocations, imports, TLS and guest process initialization.

PE inspection is not PE loading or execution. DRM and store ownership checks must remain intact.

## M2 — CPU execution and Windows runtime

**Status: PARTIAL interpreter and DBT**

Present:
- Guest CPU state includes 16 GPRs, RIP, RFLAGS and XMM storage.
- Bounds-checked x86-64 interpreter with a limited instruction subset.
- Partial x86-64-to-AArch64 translator and translated block cache.
- Production callback dispatch uses the translator on AArch64 and the interpreter on other hosts; unsupported translated instructions fall back to the interpreter.
- Guest callback execution has no instruction limit (the callback dispatch in jni_bridge.cpp passes UINT64_MAX); a non-terminating callback is stopped by the guest stop request and cooperative safepoints, not by a per-callback cap. On AArch64 the default path is the uncached ARM64-to-X64 translated backend (roughly 30x slower than the interpreter), gated on FEXCore landing (step 5); x86_64 hosts run the X64 executor when ROTTR_X64_EXEC is set.
- Host CTest suite passed on 2026-11-28; architecture-specific ARM64 execution tests are skipped on x86-64 hosts.
- ADR 0002 selects a project-owned x86-64-to-AArch64 DBT/JIT as the intended primary performance path.

Interpreter coverage in source includes a subset of:
- NOP/HLT/RET and stack PUSH/POP.
- Relative CALL/JMP and short/near conditional branches.
- MOV immediate and supported register/memory MOV forms.
- Integer ADD/SUB/OR/AND/XOR/CMP/TEST forms and group-1 immediates.
- SHL/SAL/SHR/SAR forms.
- MOVZX/MOVSX/MOVSXD forms.
- ModRM/SIB, displacement and RIP-relative addressing for covered operands.
- Bounds checks and explicit stop reasons for unsupported operations.

Limitations:
- This is not a complete x86-64 ISA; SIMD/FPU, broad system instructions, atomics, exceptions and many encodings are not implemented.
- Legacy high-byte register encodings and other edge semantics may remain unsupported; inspect source/tests before extending coverage.
- The test file passes on host (`ctest` green for `test_x64_interpreter`).
- Translation and interpreter coverage remain incomplete; guest code has not been demonstrated executing through the ARM64 translated backend on the target device.
- Callback dispatch is not equivalent to process startup: complete PE loading, Windows API coverage, game DLL dependencies and DirectX COM integration remain missing.

Next:
1. Run translated execution and differential tests on Android ARM64, including callback and fallback cases.
2. Expand instruction coverage from measured game import/code requirements and differential-test changes against the interpreter.
3. Continue PE process startup and Windows API/DLL support with explicit unsupported-import failures.
4. Integrate Direct3D guest COM calls with the Vulkan renderer before claiming game rendering.

**Do not call this NCE:** the guest ISA differs from the host ISA. The intended mechanism is DBT/JIT translation to native ARM64 instructions.

## M3 — PE loader and Windows compatibility

**Status: PARTIAL loader and API foundations; complete game runtime NOT IMPLEMENTED**

Required:
- PE32+ section mapping, relocations, imports/exports, TLS and DLL entry callbacks are implemented in a limited loader.
- A module registry resolves dependencies and forwarded exports, with cycle bounds and initialization ordering.
- Guest virtual memory and process/thread lifecycle; the Play path now populates the PEB image base, minimal process parameters and TEB stack bounds, but loader lists and complete startup semantics remain missing.
- Windows API/NT compatibility for the actual imported and dynamically resolved calls.
- Correct synchronization, exceptions/unwinding, file mapping and I/O behavior.
- Real dependency inventory and initialization traces.

The loader and Win32 APIs remain partial and are not wired into a complete game process. `LoadLibraryA`/`GetProcAddress` handle registered host modules, but cannot load or query guest DLLs dynamically. No ROTTR DLL load or Windows runtime compatibility is claimed.

## M4 — D3D11-to-Vulkan graphics

**Status: PARTIAL**

Present:
- DXGI format mapping and BC size/pitch helpers for a subset of formats.
- D3D11-style device/resource/immediate-context abstractions.
- Buffer/texture operations, selected context state and draw validation/tracing.
- Vulkan buffer/image/view/staging upload/copy/layout tracking primitives.
- Vulkan shader-module, graphics-pipeline, draw-command recording and submission primitives.

Missing:
- Full COM-compatible D3D11 interfaces and lifetime semantics.
- Complete views, descriptors, samplers, constant-buffer/resource binding and pipeline state.
- Full synchronization, hazards, barriers, command lists and MSAA behavior.
- One coherent device/queue/resource ownership integration with Android renderer.
- Game D3D11 call stream feeding these components.

The code is a partial compatibility foundation, not a complete D3D11 implementation.
DXVK Native is the selected D3D11-to-Vulkan implementation direction. Its Android
ARM64 WSI path and guest Windows x64 COM-call bridge remain unverified; see
[ADR 0003](adr/0003-d3d11-vulkan-via-dxvk-native.md).

## M5 — Shader compilation and real game rendering

**Status: PARTIAL primitives; actual game path NOT STARTED**

Present:
- DXBC container/token inspection.
- Optional vkd3d-shader adapter.
- Vulkan shader module and graphics pipeline creation primitives.

Missing:
- Reproducible vkd3d-shader provisioning/build for Android ARM64.
- Translation and validation of the actual ROTTR shader corpus.
- D3D11 shader reflection/resource mapping and descriptor layout.
- Connection from game D3D11 calls through Vulkan backend to Android swapchain.
- Actual ROTTR draw packets, geometry, textures, shaders and visible game frame.

A diagnostic clear/stage renderer or synthetic Vulkan draw is not a ROTTR frame.

## M6 — Audio, input, touch UI and HUD

**Status: PARTIAL source foundations; game integration NOT VERIFIED**

Input, touch-control, audio and performance source modules exist. Their presence does not prove connection to a running guest game.

Still required:
- Connect game input APIs to Android controller/touch input.
- In-game configurable touch overlay (position, size, opacity and visibility).
- Performance HUD with measured FPS/frame time and CPU/GPU/memory data.
- Required game audio API compatibility and Android output.
- Persist settings/layout and validate multitouch, orientation and lifecycle.

## M7 — Performance, compatibility and release

**Status: NOT STARTED for gameplay**

No real game performance baseline or playable scene is available. Do not promise FPS.

Required after first real frame/gameplay:
- Profile translation, CPU, GPU, shader compile, memory and thermal behavior.
- Optimize using measured traces.
- Test saves, loading, cutscenes, audio, controls, suspend/resume and long sessions.
- Establish device compatibility and reproducible signed/update-compatible release builds.

## Verification record for this documentation update

- Repository source and Markdown files were inspected on 2026-11-28.
- Host CMake build succeeded with Clang/Ninja.
- CTest passed 49/49 runnable tests after Vulkan development tools were installed; ARM64 generated-code tests remain skipped on the x86-64 host.
- Native x86-64 differential testing now passes for ADD, XOR, CMP, OR and AND register results and arithmetic flags.
- FS/GS bases are distinct in CPU state and the interpreter.
- Windows `TlsAlloc`, `TlsGetValue`, `TlsSetValue` and `TlsFree` APIs are implemented and covered in the host thread test.
- Gradle/APK build succeeded and produced `android/build/outputs/apk/debug/android-debug.apk`.
- No Android device was connected, so ARM64 memory, translated-code, graphics-device and gameplay checks remain unverified.

## Rules for future status changes

- Distinguish source present, integrated, host-tested, Android-built and device-verified.
- Link the exact implementation/test evidence where possible.
- Do not mark a milestone complete because a stub, interface, test source or optional adapter exists.
- Update this file when code or actual test/device evidence changes.
- Keep active development on `main`; CI is not configured in this repository (the only workflow file is currently removed in the working tree).
