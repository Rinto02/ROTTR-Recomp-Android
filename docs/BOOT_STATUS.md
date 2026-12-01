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
| A1 | DONE-CODE | Timestamped JSON boot report + next_actions.txt; fatal-signal safe. |
| A2 | DONE-CODE | Lock-free API ring, per-import counts, missing-import traps. |
| A3 | DONE-CODE | Zydis census, census.json, top unsupported mnemonics. |
| A4 | DONE-CODE | Unbounded guest execution on a 16 MiB pthread stack; Stop/heartbeats. 20k probe removed from Play path. |
| A5 | DONE-CODE | In-memory SAF tree index, fd pread, case-insensitive lookup. |
| B1 | DONE-CODE | x64_decode: Zydis wrapper + per-thread per-RIP decode cache. |
| B2 | DONE-CODE | x64_exec: Zydis-mnemonic dispatch, lazy flags, default backend. |
| B3 | DONE-CODE | Full integer families incl. BMI1/BMI2, CMPXCHG16B. |
| B4 | DONE-CODE | Full SSE/SSE2: moves (MOVAPS/MOVUPS/MOVDQA/MOVDQU/MOVD/MOVQ/MOVSS/MOVSD/MOVLPS/MOVHPS/MOVLHPS/MOVHLPS/MOVNT*/MASKMOVDQU), logic (AND/OR/XOR/ANDN PS/PD), scalar+packed float/double arithmetic (ADD/SUB/MUL/DIV/SQRT/MIN/MAX/RCP/RSQRT), compares (CMPPS/PD/SS/SD, COMISS/UCOMISS/COMISD/UCOMISD), conversions (CVTSI2/CVT*2SI/CVTPS2DQ/CVTDQ2PS/CVTSS2SD/CVTSD2SS/CVTPD2PS/CVTPS2PD/CVTDQ2PD/CVTPD2DQ), shuffles/unpacks/packs (SHUFPS/PD, PSHUF*, UNPCK*, PUNPCK*, PACKSS*/PACKUS*), packed-int arith/compare/shift (PADD*/PSUB*/PMULL*/PMIN*/PMAX*/PAVG*/PCMPEQ*/PCMPGT*/PSLL*/PSRL*/PSRA*/PSLLDQ/PSRLDQ/PMADDWD/PSADBW/PMOVMSKB/MOVMSK*), LDMXCSR/STMXCSR with fesetround. MOVNTQ (MMX) stays unsupported. |
| B5 | DONE-CODE | SSE3 (HADD/HSUB/ADDSUB/MOVDDUP), SSSE3 (PSHUFB/PHADD*/PHSUB*/PMADDUBSW/PHSUBSW/PSIGN*/PALIGNR), SSE4.1 (PBLEND*/BLEND*/BLENDV*/DPPS/DPPD/PTEST/ROUND*/EXTRACTPS/INSERTPS/PEXTR*/PINSR*/PMULDQ/PMINS*/PMAXS*/PMPSADBW/PHMINPOSUW/PROT*), SSE4.2 (CRC32 + PCMPESTRI/M/PCMPISTRI/M). |
| B6 | PARTIAL | SoftFloat extF80, core x87 loads/stores/arithmetic/compare, FXSAVE64/FXRSTOR64 legacy state, extF80 FPREM/FPREM1/FSCALE/FXTRACT, extF80-series F2XM1/FYL2X, and FPTAN range reduction/series and FPATAN quadrant/series are implemented. |
| B7 | PARTIAL | YMM/VEX and B7.1-B7.3 AVX/AVX2 families, packed and scalar FMA3 PS/PD/SS/SD, all four F16C conversions, AES-NI, PCLMULQDQ, XCR0/XGETBV/XSETBV, and standard-format XSAVE/XRSTOR/XSAVEOPT for x87/SSE/AVX are implemented. MISSING: a complete VEX capability audit. |
| B8 | DONE-CODE | capability table and CPUID feature bits match implemented families; leaves 0/1/4/7/0xD/0x1F and 0x80000000-0x80000006 provide vendor, brand, cache, topology and xstate data. XGETBV reports XCR0=0x7. |
| B9 | DONE-CODE | Executor #PF/#UD/#DE/#GP/#AC/#BP faults route through raiseGuestException with fault address/access details and correct exception parameter counts; handled exceptions resume at the handler-selected RIP. |
| B10 | PARTIAL | Per-thread CPU state (each guest thread owns a rottr_cpu on its stack, installed into the thread-local active CPU), safepoints, stop-the-world (suspend/resume park at safepoints), LOCK + implicit-XCHG atomics, and cooperative SuspendThread/ResumeThread/GetExitCodeThread all exist (x64_exec.cpp, x64_runtime.cpp, x64_bridge.cpp). MISSING: cooperative Get/SetThreadContext (no cross-thread CPU registry). |
| B11 | PARTIAL | Decode cache (B1) and the thread-local instructions-per-second counter exist (x64_exec.cpp, recomputed ~1 Hz, reported through the heartbeat). MISSING: page-translation cache keyed by guest RIP, fused compare-and-branch, hot-op fast paths, and cache invalidation on code/memory-protection changes. |
| C1 | DONE-CODE | API-set resolver (api-ms-win-* -> real modules) + alias retry. |
| C2 | DONE-CODE | ntdll exports + kernelbase alias. |
| C3 | DONE-CODE | Sparse 16 GB reservation, commit/decommit/guard/write-watch, sections. |
| C4 | DONE-CODE | KERNEL32 process/environment/locale/strings + win32_locale.cpp. |
| C5 | PARTIAL | Most KERNEL32 file/directory functions are implemented and registered in win32_host.cpp (CreateFileA/W, ReadFile/WriteFile with OVERLAPPED + IOCP publish, SetFilePointer/Ex, GetFileSize/Ex, SetEndOfFile, FlushFileBuffers, GetFileType, GetFileAttributesW/A, GetFileAttributesExA/W, SetFileAttributesA/W, GetFileInformationByHandle, GetFinalPathNameByHandleW, FindFirstFileA/W/ExW/ExA, FindNextFileA/W, FindClose, MoveFileA/W, MoveFileExW, CopyFileA/W, GetFullPathNameW, GetTempPathA/W, GetTempFileNameA/W, GetCurrentDirectoryA/W, SetCurrentDirectoryA/W, GetDiskFreeSpaceW/ExW, GetDriveTypeW, GetLogicalDrives, GetVolumeInformationW, CreatePipe, DuplicateHandle, GetStdHandle/SetStdHandle, GetConsoleMode/SetConsoleMode, CreateFileMappingA/W). MISSING: GetFullPathNameA (only W), MoveFileExA (only W), CopyFileExA/W, CreateDirectoryA (only W), GetFileInformationByHandleEx, HasOverlappedIoCompleted, GetQueuedCompletionStatusEx, AllocConsole/FreeConsole; RemoveDirectoryA + GetDriveTypeA implemented but NOT registered. See docs/REMAINING_WORK.md. |
| C6 | PARTIAL | Implemented and registered: CreateThread, ExitThread, GetExitCodeThread, SuspendThread/ResumeThread (cooperative park at safepoints), SetThreadPriority, GetThreadId, Sleep, SleepEx, WaitForMultipleObjects/Ex, WaitOnAddress, WakeByAddressSingle/All, InitOnceExecuteOnce, SList + Interlocked*, QueueUserAPC, fiber family (ConvertThreadToFiber/CreateFiber/SwitchToFiber/DeleteFiber), FlsAlloc/Free/Get/Set, GetCurrentThread/Process/ThreadId, GetUserDefaultLCID, GetLocaleInfoW, LockFileEx/UnlockFileEx, SetLocalTime. MISSING: cooperative Get/SetThreadContext, SetThreadAffinityMask, SetThreadDescription, SwitchToThread, SignalObjectAndWait, InitOnceBeginInitialize/Complete, thread pools, timer queues, QueueUserWorkItem, RegisterWaitForSingleObject, GetLogicalProcessorInformation/Ex, affinity/NUMA topology, and other topology/timer/fiber-ex functions. See docs/REMAINING_WORK.md. |
| C7 | DONE-CODE | TLS over TEB slots + expansion, per-thread TEB, static TLS, DllMain ATTACH/DETACH. |
| C8 | DONE-CODE | raiseGuestException, vectored/UnhandledExceptionFilter, RtlUnwindEx, NtContinue, __fastfail. |
| C9 | DONE-CODE | LoadLibrary/GetProcAddress/FreeLibrary/resources. |
| C10 | DONE-CODE | Guest-loaded CRT (ucrtbase/vcruntime140/msvcp140), host fast paths. |
| C11 | DONE-CODE | USER32/GDI32/COMDLG32/SHELL32/SHLWAPI/UXTHEME. |
| C12 | PARTIAL | MISSING: ADVAPI32 GetUserNameW/OpenProcessToken/GetTokenInformation/LookupAccountSid*/CryptAcquireContext*/event log; DBGHELP SymCleanup/SymFromAddr/SymGetLineFromAddr64/SymSetOptions/SymGetModuleBase64; ole32 CoCreateGuid/StringFromGUID2/CoCreateInstance; HID HidD_*; MSACM32 acmStream*; IPHLPAPI GetAdaptersAddresses; WINMM timeGetDevCaps/joyGetNumDevs. |
| C13 | PARTIAL | ws2_32 has 17 functions implemented over POSIX sockets and registered: WSAStartup/WSACleanup/WSAGetLastError/socket/closesocket/connect/send/recv/shutdown/getaddrinfo/freeaddrinfo/htons/ntohs/htonl/ntohl/inet_addr/inet_ntoa. MISSING: select/ioctlsocket/setsockopt/bind/listen/accept/sendto/recvfrom/WSAIoctl/WSAEventSelect/WSAPoll/gethostname/getnameinfo/__WSAFDIsSet/WSASend/WSARecv; WinHTTP is all UNIMPL stubs returning fail(120) except WinHttpCloseHandle (returns 0); WinINet is all UNIMPL stubs returning fail(120) except InternetCloseHandle (returns 0); no JNI HttpURLConnection bridge. |
| C14 | PARTIAL | KUSER_SHARED_DATA absent (no 0x7FFE0000 mapping, no update thread). PEB ImageBaseAddress, ProcessParameters and initial Ldr InLoadOrder/InMemoryOrder/InInitializationOrder lists are populated; dynamic LoadLibrary list refresh, ProcessHeap, processor/OS fields remain absent. TEB stack base/limit are populated; ClientId and LastErrorValue remain absent. |
| D1 | PARTIAL | Real EXE entry now starts through a guest RtlUserThreadStart stub after TLS+DllMain in dependency order. PEB ImageBaseAddress/ProcessParameters, initial PEB.Ldr lists and TEB stack bounds are populated. MISSING: dynamic Ldr list refresh, full process parameters/current directory and build/runtime verification of initial RCX=entry/RDX=PEB. |
| D2 | PARTIAL | ExitProcess sets the process exit code and global guest stop request; execution loops and blocking waits poll the stop flag. CreateThread serializes creation/registration against shutdown, so the join set cannot miss a concurrently created guest thread. Outstanding guest-created pthreads are joined before initialized DLL TLS callbacks/DllMain receive PROCESS_DETACH in reverse initialization order; the boot report records the exit code. MISSING: CI build/CTest verification and device verification. |
| D3 | PARTIAL | D3.1 code: launcher settings persist command-line arguments; JNI passes UTF-16 text into guest startup; RTL_USER_PROCESS_PARAMETERS.CommandLine and guest-backed GetCommandLineA/W buffers use the configured text (default remains quoted ROTTR.exe). MISSING: Android build/CTest verification and device confirmation. |
| D4 | PARTIAL | D4.2 | D4.1 seeds SteamPath/SteamExe, Windows NT CurrentVersion, persisted MachineGuid, B8 CPU identity, and x86/x64 VC runtime keys. D4.2 implements GetModuleFileNameA/W, GetCurrentDirectoryA/W, and matching PEB image/current-directory paths. MISSING: Android build/CTest and device readback; full virtual drive mapping still needs verification. |
| E1 | PARTIAL | Generic dependency loader only; steam_api64/EOSSDK/bink2w64/openvr_api/stream_engine not explicitly handled (openvr/vrclient/stream_engine/tobii optional). |
| E2 | PARTIAL | Named CreateFileMapping/OpenFileMapping/CreateEvent exist and are registered (CreateMutex is not registered). MISSING: named pipes (CreateNamedPipe/ConnectNamedPipe/CallNamedPipe/PeekNamedPipe/TransactNamedPipe), CreateProcess, HG-1 report line. |
| E3 | PARTIAL | Optional-hardware DLLs fail cleanly at load (no crash) but do not emit their own no-hardware result. |
| F1 | PARTIAL | DXVK v3.2 (pinned commit 1011dd97474a1c8c2608f3466429e4df45b36b7c) is fetched at configure time; Android WSI implements the v3.2 WsiDriver ABI and retains ANativeWindow references for created surfaces. Android build/runtime presentation remains unverified. |
| F2 | DONE-CODE | Generator emits per-method argument kinds and Win64 stack metadata; identity-mapped VirtualAlloc pointers need no nested-pointer fixups; missing COM headers produce an explicit CMake warning; generated thunks preserve all 16 Win64 positional words and XMM0-3; per-method COM metadata marshals integer/pointer arguments to X0-X7, floating arguments to V0-V7, and overflow arguments to the AAPCS64 stack through the ARM64 trampoline. |
| F3 | PARTIAL | Generic COM QueryInterface forwards to the host, rejects IIDs without generated interface metadata, wraps returned interfaces with matching per-interface vtables, and preserves canonical IUnknown identity. Identity-mapped out/in-out pointers write directly into guest memory; proxy AddRef/Release counts and allocations are synchronized. MISSING: guest-implemented COM callbacks and complete D3D11 device/context dispatch. |
| F4 | DONE-CODE | Host window table (rottr_register_host_window) for DXVK-mapped memory. |
| F5 | PARTIAL | D3D11CreateDevice/AndSwapChain call DXVK and wrap returned device/context/swap-chain objects; CreateDXGIFactory/1/2 call DXVK and wrap the requested factory interface. MISSING: runtime proof of Android WSI swap-chain presentation. |
| F6 | PARTIAL | Code path calls DXVK D3D11CreateDeviceAndSwapChain, wraps IDXGISwapChain, and forwards COM Present through the AAPCS64 bridge. DXVK 3.2 Presenter recreates VkSurfaceKHR after surface loss; Android WSI resolves the current Java Surface and releases each old ANativeWindow reference when its VkSurfaceKHR is destroyed. Build/device Present proof remains missing. |
| F7 | PARTIAL | F7.1 routes generated D3D11 device/context COM calls through the metadata-driven proxy to DXVK and removes fabricated capability responses. BC6H/BC7 CPU decoder and tests exist, but are not connected to the active DXVK texture path; build/tests not run. |
| F8 | PARTIAL | MainActivity creates an app-private cache directory and sets DXVK_SHADER_CACHE_PATH before guest device creation. DXVK 3.x shader cache replaces the removed pre-2.7 state cache. Project VulkanBackend VkPipelineCache is not attached to the active DXVK device; runtime cache persistence is unverified. |
| F9 | PARTIAL | DXVK Presenter surface-loss recreation and Android Java-Surface replacement are wired; BootScreen letterboxes the 1280x720 surface in a centered 16:9 viewport. Configurable render-scale and runtime device proof remain missing. |
| F10 | DONE-CODE (device unverified) | Diagnostic renderer stops after DXVK successfully creates the guest swapchain; DXVK HUD requests FPS/frametimes/submissions and Android overlay displays guest IPS. |
| G1 | PARTIAL | WASAPI COM vtables and a float32 ring exist. MISSING: Oboe is not linked or used by audio.cpp (which uses AAudio/OpenSL); no Oboe callback drains rottr_audio_pull or drives event buffers. |
| G2 | PARTIAL | DirectSound and XAudio2 host modules exist. MISSING: XAudio2 SubmitSourceBuffer is a no-op, DirectSound Lock allocates scratch memory rather than feeding the audio ring, and neither path uses the required Oboe engine. |
| G3 | PARTIAL | BootScreen multitouch now flows through NativeBridge/JNI and touch_controls into rottr_xinput_set_state; XInput button masks and neutral stick initialization are corrected. MISSING: physical Android gamepad/key event forwarding and Android vibration output. |
| G4 | PARTIAL | No bink-specific code; bink2w64 only loads generically if imported. BinkOpen/BinkDoFrame path unverified. |
| G5 | PARTIAL | CSIDL AppData Roaming mapped. MISSING/verify: Documents CSIDL + 'Rise of the Tomb Raider' virtual-root overlay + cross-run persistence. |
| H1 | PARTIAL | Translator uses memory-backed loadA/storeA over cpu.gpr[] with per-instruction interpreter fallback; callback register mapping and GPR/XMM state sync at the bridge/exec level are done. MISSING: fixed rax..r15->x19..x28 / xmm->v16..31 register mapping. SUPERSEDED: step 5 decision is FEXCore as the GO CPU core (in-repo DBT NO-GO); the uncached AArch64 block path stays gated. |
| H2 | TODO | No NEON SIMD translation table; every SSE instruction runs via the interpreter fallback. |
| H3 | DONE-CODE | memfd_create dual-mapping (RW+RX) + i-cache flush + interpreter-only fallback when exec denied. |
| H4 | PARTIAL | A BlockCache (keyed by guest RIP + source-hash invalidation) and a cached runX64Translated exist in arm64_block_cache.cpp, but the shipped path (arm64_translator_runtime.cpp, called from x64_runtime.cpp) re-translates each block and discards the code, so the cache is not wired in. MISSING: wiring the cache into the shipped path, direct block chaining, indirect-branch hash cache, write-protect invalidation, host SIGSEGV->guest RIP, 90% eviction. |
| H5 | TODO | No per-thread translator context, stop-the-world at block boundaries, callbacks from translated code, LOCK->exclusive/LSE atomics, or dmb fences in the translator. (Executor-level equivalents exist under B10; SUPERSEDED by the step 5 FEXCore GO decision.) |
| I1 | PARTIAL | Single-tap Play, Stop, keep-screen-on, wake lock present. MISSING: foreground service; Play does not auto index/Analyze when no census.json. |
| I2 | DONE-CODE | committed_guest_bytes in heartbeat + availMem logging + onTrimMemory decode-cache release. |
| I3 | DONE-CODE | Off-UI-thread work; async-signal-safe native crash handler (SA_ONSTACK,_exit); Java UncaughtExceptionHandler. |
| I4 | PARTIAL | Host CI workflow exists and Zydis/SoftFloat are linked. MISSING: Oboe audio integration, DXVK default ON for Android, and a clear CMake warning when COM headers are absent. |
| J1 | TODO | census.cpp compiled but not wired as a failing CTest over host fixture binaries. |
| J2 | DONE-CODE | README and ROADMAP now match the code: the bounded 20,000-instruction-probe and one-million-instruction-limit wording is gone, unbounded execution (UINT64_MAX) is documented, and the AArch64 uncached-translator/FEXCore gate plus x86_64 executor default are noted. |
| J3 | DONE-CODE | docs/BOOT_STATUS.md mirrors the ledger, includes state counts, and makes no unsupported build/device claims. |

## F2.2 shared-address-space proof

The COM nested-pointer fixup step is intentionally skipped. `rottr_VirtualAlloc` returns the address stored in `region_base`; the allocator constructs that address inside `mem->base`, which is the host `mmap` reservation. The range check rejects addresses outside that reservation. `rottr_guest_translate` maps a guest address with `mem->base + (addr - mem->base)`, which is the same address. Therefore ordinary guest allocations (including the COM proxy objects and vtables created by `rottr_VirtualAlloc`) are identity-mapped: guest pointer == host pointer, and nested pointers into those allocations need no fixups.

The separate host-window mechanism (`rottr_register_host_window`) deliberately uses synthetic guest addresses beginning at `0x700000000000`; those are translated by `window_translate` and are not covered by the ordinary `VirtualAlloc` identity proof. This distinction is retained; no generic COM pointer rewriting is added.

## Result

Current ledger counts: **29 DONE-CODE**, **32 PARTIAL**, **3 TODO**, **0 BLOCKED** across 64 steps.

This is a code-status report, not a build or device-verification claim. The remaining micro-steps are listed in [docs/REMAINING_WORK.md](REMAINING_WORK.md).
