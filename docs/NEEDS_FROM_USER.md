# Needs from the user

Items only the user can supply. Each BLOCKED reason in the implementation pass
must correspond to an entry here (reason code a, b or c).

## (a) Files the user must supply

- **mingw-w64 D3D11/DXGI headers** in `bin_input/` (d3d11*.h, dxgi*.h, dxgitype.h,
  dxgiformat.h, dxgicommon.h). Without them CMake emits the WARNING `NO HEADERS: COM thunks disabled`, skips
  thunk generation, and leaves COM interfaces disabled until the headers are supplied (F2.2).
- **A real `census.json`** (run Analyze in the app, or paste an existing one).
  Needed to drive J1 and to confirm which imports/mnemonics actually remain.
- **The game data** (PE files under the install folder), selected via the folder
  picker.
- **Microsoft VC++ runtime DLLs** (`ucrtbase.dll`, `vcruntime140.dll`,
  `msvcp140.dll`) if not shipped next to the game.
- **A legitimate Steam client install** (Steam DLLs) if the game requires it.
  Ownership/DRM checks are preserved, never bypassed.

## (b) Facts that need a real device run

- Whether the guest swapchain path (F6/F9/F10) presents correctly on the target
  device.
- Actual FPS/IPS and memory numbers from the heartbeat on device.
- Whether the ARM64 translator (H1-H5) executes the real game code paths.

## (c) Network credentials

- None currently required.