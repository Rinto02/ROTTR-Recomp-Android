# AGENTS.md

Instructions for the coding agent. Your job: implement what is left, using **[IMPLEMENTATION_STEPS.md](IMPLEMENTATION_STEPS.md)**.

## Read first
1. [IMPLEMENTATION_STEPS.md](IMPLEMENTATION_STEPS.md): where, what and "done when" for every step.
2. [ROTTR_MASTER_PLAN.md](ROTTR_MASTER_PLAN.md): permissions (section 2), Termux setup (3), checks (4), code map (5), APK build (6).

## Work loop
1. Take the first unchecked step below. If the newest phone log names a blocker, take that first.
2. Open the same ID in the steps file. Re-check the finding in the current code; if it's already fixed, note the evidence.
3. Implement it and add a test. One step per commit; large steps may take several commits.
4. Run `bash tools/termux_check.sh files && bash tools/termux_check.sh test && bash tools/check_repo.sh`.
5. Tick the box here only when its "done when" is met. For code that still needs a phone, leave it unchecked and add `(code done, phone pending)`.
6. Commit with `[skip ci]` unless you need an APK. Push normally and verify with `git ls-remote origin main`.
7. Continue with the next step. If one is blocked, write the reason beside it and take the next step that doesn't depend on it.

## Hard rules
- Never commit or upload game files, and never write into the game folder.
- Never bypass, fake or patch Steam, EOS, ownership or DRM checks; never patch the EXE or DLLs.
- No fake success. Unimplemented calls return their documented failure and log `UNIMPL dll!function` (silent success only for cosmetic calls).
- Don't weaken or delete tests, disable DXVK or COM thunks, or remove features to hide an error.
- APK builds in native Termux are allowed using the installed NDK 29. GitHub Actions workflow keeps NDK 27. Don't start GitHub Actions.
- Ask the owner before new dependencies, license acceptance, force pushes or changes outside the repo.
- Don't claim anything works unless you ran it. Report written, host-tested, APK-built and phone-tested separately.

## Checklist: every step

### Phase 0. Baseline
- [x] **S01** Make the `win32_crt_provider` test independent of directory order
- [x] **S02** Record the Termux baseline (code done, phone pending)
- [x] **S03** Get the phone evidence (boot_report shows bink2w64.dll TLS/DllMain failure)
- [x] **S04** Implement the real missing imports (code done, phone pending)
  - Device log: `ReleaseMutex` and `ReleaseSemaphore` were implemented but never registered, so image mapping reported them missing. Registered and tested.

### Phase A. Wrong results in existing code
- [x] **S05** Make `timeGetTime` a real clock (code done, phone pending)
- [x] **S06** Fix crypto calls that report success without working (code done, phone pending)
- [x] **S07** Fix `GetFileInformationByHandle` (code done, phone pending)
- [x] **S08** Fix named-pipe failure values (code done, phone pending)
- [x] **S09** Remove fake success from `D3DCompile` (code done, phone pending)
- [x] **S10** Audit the remaining constant-return functions (code done, phone pending)
- [x] **S11** Review handle creation with a null file name (code done, phone pending)

### Phase B. Files, saves and process startup
- [x] **S12** Translate Windows paths and make saves persist (code done, phone pending)
- [x] **S13** Add the missing file functions (code done, phone pending)
- [x] **S14** Complete shared-user data (code done, phone pending)
- [x] **S15** Complete PEB and TEB fields (code done, phone pending)
- [x] **S16** Report the Steam/EOS ownership gate (code done, phone pending)
- [x] **S17** Report optional hardware as absent (code done, phone pending)

### Phase C. Threads, synchronization and processes
- [x] **S18** Add the missing synchronization functions (code done, phone pending)
- [x] **S19** Add thread pools and timer queues (code done, phone pending)
- [x] **S20** Add cross-thread context (code done, phone pending)
- [ ] **S21** Add topology and fiber functions
- [x] **S22** Add the missing pipe functions (code done, phone pending)

### Phase D. Other Windows libraries
- [ ] **S23** ADVAPI32
- [ ] **S24** DBGHELP and OLE
- [ ] **S25** HID, MSACM32, IPHLPAPI, WINMM
- [ ] **S26** WS2_32
- [ ] **S27** WinHTTP, WinINet, MSWSock

### Phase E. CPU
- [ ] **S28** Finish x87 gaps
- [ ] **S29** Audit AVX/VEX against CPUID
- [x] **S30** Handle any unsupported instruction from the device (code done, phone pending)
- [ ] **S31** Speed up the interpreter
- [ ] **S32** FEXCore spike (ask the owner first)

### Phase F. Graphics
- [ ] **S33** Prove DXVK loads and a device is created
- [ ] **S34** Support guest COM callbacks
- [ ] **S35** Verify D3D11/DXGI interface coverage
- [ ] **S36** Present the first game frame
- [ ] **S37** Connect the BC6H/BC7 fallback if the phone needs it
- [ ] **S38** Verify the shader cache and add render scale

### Phase G. Audio, input and video
- [ ] **S39** Connect an audio output engine
- [ ] **S40** Implement XAudio2 and DirectSound playback
- [ ] **S41** Implement or fail `waveOut` correctly
- [ ] **S42** Physical gamepad, keyboard and vibration
- [ ] **S43** Verify intro video through the real Bink DLL

### Phase H. App, build and final audit
- [ ] **S44** Keep the game alive in the foreground
- [ ] **S45** Analyze automatically when needed
- [ ] **S46** Add a census coverage test
- [ ] **S47** Final connection audit
- [ ] **S48** Reach the main menu

### Added from device logs
Add new blockers here as `S49`, `S50`, and so on, and describe each in the steps file.
- [ ] **S49** Remove the 4096-allocation limit in guest memory
- [x] **S50** Cover the play-path executor in the tests
