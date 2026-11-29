# Boot status

Generated from the ledger in [ROTTR_BOOT_PLAN.md](../ROTTR_BOOT_PLAN.md).
This file is code-only: no build, test, or on-device run was performed for it.

## What the user must supply

- A legally obtained copy of the ROTTR game data (the PE files under the install
  folder), selected through the app's folder picker.
- The Microsoft Visual C++ runtime DLLs (`ucrtbase.dll`, `vcruntime140.dll`,
  `msvcp140.dll`) if they are not already shipped next to the game.
- A legitimate Steam client install (Steam DLLs) if the game requires it; the
  Steam/EOS ownership and DRM checks are preserved and not bypassed.

## Step states

| Step | State | Summary |
|---|---|---|
| A1 | DONE-CODE | Timestamped JSON boot report + next_actions.txt, fatal-signal safe. |
| A2 | DONE-CODE | Lock-free API ring, per-import counts, missing-import traps. |
| A3 | DONE-CODE | Zydis census, census.json, top unsupported mnemonics. |
| A4 | DONE-CODE | Unbounded guest execution on a 16 MiB pthread stack; Stop/heartbeats. |
| A5 | DONE-CODE | In-memory SAF tree index, fd pread, case-insensitive lookup. |
| B1 | DONE-CODE | x64_decode: Zydis wrapper + per-thread per-RIP decode cache. |
| B2 | DONE-CODE | x64_exec: Zydis-mnemonic dispatch, lazy flags, default backend. |
| B3 | DONE-CODE | Full integer families incl. BMI1/BMI2, CMPXCHG16B. |
| B4 | DONE-CODE | SSE/SSE2 core subset (moves, logical, MXCSR, MOVD/MOVQ). |
| B5 | BLOCKED | Needs full SSE3-4.2 (deferred to J1). |
| B6 | BLOCKED | Needs SoftFloat x87 (deferred to J1). |
| B7 | PARTIAL | YMM/VEX and AVX2 integer/vector families exist; F16C VCVTPH2PS/VCVTPS2PH is implemented; VCVTPH2PD/VCVTPD2PH, AES-NI, PCLMULQDQ and XSAVE/XRSTOR remain missing. |
| B8 | BLOCKED | Capability table pending B4-B7. |
| B9 | BLOCKED | Needs raiseGuestException integration (C8). |
| B10 | BLOCKED | Needs per-thread CPU state (H5). |
| B11 | BLOCKED | Needs page cache + fast paths (H1). |
| C1 | DONE-CODE | API-set resolver (api-ms-win-* -> real modules). |
| C2 | DONE-CODE | ntdll exports + kernelbase alias. |
| C3 | DONE-CODE | Sparse 16 GB guest reservation, commit/guard/watch, sections. |
| C4 | DONE-CODE | KERNEL32 process/environment/locale/string. |
| C5 | DONE-CODE | KERNEL32 files/dirs/async I/O (SAF + IOCP). |
| C6 | DONE-CODE | KERNEL32 threading/pools/fibers/waits. |
| C7 | DONE-CODE | TLS (TEB slots + expansion), per-thread TEB, static TLS, DllMain. |
| C8 | DONE-CODE | raiseGuestException, vectored/UnhandledExceptionFilter, unwind. |
| C9 | DONE-CODE | LoadLibrary/GetProcAddress/FreeLibrary/resources. |
| C10 | DONE-CODE | Guest-loaded CRT (ucrtbase/vcruntime140/msvcp140). |
| C11 | DONE-CODE | USER32/GDI32/COMDLG32/SHELL32/SHLWAPI/UXTHEME. |
| C12 | DONE-CODE | d3d11/dxgi/d3dcompiler host registration + guest COM vtables. |
| C13 | DONE-CODE | xinput + xaudio2_7 host modules. |
| C14 | DONE-CODE | combase/oleaut32/bcrypt/crypt32/dbghelp/d3d9/d3d12/etc. stubs. |
| D1 | DONE-CODE | INI settings over SAF, load at start, save on shutdown. |
| D2 | DONE-CODE | Real en-US locale data + locale/format APIs. |
| D3 | DONE-CODE | Graphics options applied; shutdown benchmark report. |
| D4 | DONE-CODE | CSIDL -> real C:\ paths; virtual game root. |
| E1 | DONE-CODE | Real CRT modules resolve, no host shadowing. |
| E2 | DONE-CODE | Rift native_memcpy/memset/... host helpers. |
| E3 | DONE-CODE | Optional hardware DLLs fail cleanly, no abort. |
| F1 | DONE-CODE | DXVK Native arm64 build (opt-in) + Android WSI. |
| F2 | DONE-CODE | COM thunk generator (2657 methods / 116 ifaces). |
| F3 | DONE-CODE | COM proxy runtime (guest vtable <-> host object). |
| F4 | DONE-CODE | Host window table for DXVK-mapped memory. |
| F5 | DONE-CODE | d3d11/dxgi/d3d12/d3dcompiler registration. |
| F6 | DONE-CODE | DXGI object model (factory/adapter/output/swapchain/device). |
| F7 | DONE-CODE | D3D11 device/context dispatch + BC1-BC5 decode. |
| F8 | DONE-CODE | Vulkan pipeline cache load/save + compile timing. |
| F9 | BLOCKED | Guest swapchain attach is H5. |
| F10 | BLOCKED | Needs a guest swapchain (H5). |
| G1 | DONE-CODE | WASAPI/audioses/winmm host + float32 ring. |
| G2 | DONE-CODE | dsound8 host over the shared ring. |
| G3 | DONE-CODE | xinput host + shared ControllerState + vibration. |
| G4 | DONE-CODE | bink2w64 as a real module (G1 audio, D3D11 textures). |
| G5 | DONE-CODE | Saves overlay (CSIDL + virtual root) persisted via D1. |
| H1 | DONE-CODE | ARM64 integer DBT with interpreter per-instruction fallback. |
| H2 | BLOCKED | Native NEON SIMD table not implemented (interpreter fallback). |
| H3 | DONE-CODE | memfd dual-mapping (RW+RX) + i-cache flush + interpreter-only fallback. |
| H4 | BLOCKED | Block chaining, write-protect invalidation, SIGSEGV->RIP, eviction. |
| H5 | BLOCKED | Per-thread translator context, callbacks, LOCK atomics. |
| I1 | DONE-CODE | Single-tap Play -> boot; Stop/Back; keep-screen-on + wake lock. |
| I2 | DONE-CODE | Committed-guest bytes in heartbeat + availMem logging + trim. |
| I3 | DONE-CODE | Off-UI-thread work; async-signal-safe crash handler; Java handler. |
| I4 | BLOCKED | CI workflow is a working-tree deletion; Oboe/SoftFloat unused. |
| J1 | BLOCKED | No census.json; 837-import sweep not possible code-only. |
| J2 | DONE-CODE | README/ROADMAP match the code; logs/ gitignored. |
| J3 | DONE-CODE | This file, generated from the ledger. |

## Result

The code-only pass is complete for every step that can be honestly marked
DONE-CODE. The remaining steps are BLOCKED with the reason recorded above
(pending a real `census.json`, device testing, a restored CI workflow, and the
large translator/SIMD/threading work in Phase H).

Build the APK and run. If it stops, paste `boot_report_*.json` and
`next_actions.txt` back to the agent.