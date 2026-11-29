> **REFERENCE ONLY.** `ROTTR_CODING_PLAN.md` is the only task list. This document's status counts disagree with the code and must not be used to track work.

# ROTTR: Remaining Work Prompts (breakdown + implementation)

Written 29 Nov 2026 after reading the repo `Rinto02/ROTTR-Recomp-Android` and the ledger in `ROTTR_BOOT_PLAN.md`.

How to use:
1. Paste **PROMPT 1 (Breakdown)** into the GitLab agent once. Wait until it finishes and pushes.
2. Paste **PROMPT 2 (Implementation)** into the agent. If it stops, paste the **Restart prompt**.
3. Every few commits, send me the repo link and I will check the code against the ledger.

---

## A. Why steps ended up BLOCKED (the root causes)

1. **Circular deferral.** B5, B6, B7 were "deferred to J1". J1 was then marked BLOCKED ("needs census.json"). So nothing ever implemented SSE3/SSE4, x87 or AVX. F9 and F10 were "pending H5". H5 is about translator threads, not graphics, and was itself BLOCKED. The agent pointed at later steps that do not contain the work.
2. **The plan already said what to do and the agent ignored it.** Step B7 says "build the full families", and J1 says "if no census.json exists, implement the full remaining list". Neither needs the game or a device.
3. **Steps were too big.** One step like "all SSE/SSE2" or "whole DXGI + D3D11" does not fit one agent run, so the agent shrank it to a "core subset", marked it done, and moved on.
4. **No compile check exists on GitHub.** The repo has no `.github/workflows` folder. The only workflow lives under `.gitlab/workflows` (which GitHub ignores) and the agent noted it was deleted. So I4 got "blocked", and every "verified compiles" claim has no proof.
5. **Some "done" rows describe different work than the plan.** Plan D1 to D3 and E1 to E2 and C12 to C14 are about loader startup, Steam/EOS primitives, WinHTTP and PEB/KUSER data. The agent's rows describe settings files, locale, constant pools and stub modules instead.
6. **The graphics layer is still a placeholder.** DXVK is only built behind an off-by-default flag. `D3D11CreateDevice` uses a null backend and most device methods return `E_FAIL`.
7. **`bin_input` holds only a README in this repo.** Without the mingw headers the COM thunk generator emits nothing.

---

## B. PROMPT 1: Breakdown (paste this first, run once)

~~~text
You are the coding agent for the repo Rinto02/ROTTR-Recomp-Android (branch main).
This pass is PLANNING ONLY, except for the CI file in task 2. You cannot build,
run or test here. Do not ask me any question. Do not stop until you have pushed.

READ: ROTTR_BOOT_PLAN.md (plan, rules, locked decisions, ledger), README.md,
docs/BOOT_STATUS.md, and the real source files under runtime/src/.

TASK 1: HONEST LEDGER RESET
For every step in ROTTR_BOOT_PLAN.md, open the code and compare against that step's
own "Done when" line. Rewrite the ledger so every row uses exactly one state:
  DONE-CODE           the whole "Done when" line is true in the code today
  PARTIAL(gap list)   some code exists; list the exact missing functions or files
  TODO                nothing real exists
  BLOCKED(reason)     only for reasons allowed in the rules below
Also make the "- [ ]" / "- [x]" checkboxes in section 4 match the ledger states.
Rows that are PARTIAL or TODO must say what is missing. Known problems you must
check and mark honestly (do not trust earlier DONE-CODE text):
  B3, B4 (only a subset), B5-B11, C5, C6 (verify every function named in the plan
  step exists in the code), C12, C13, C14 (the plan's versions, not the renamed
  versions), D1, D2, D3, D4, E1, E2, F1 (DXVK is off by default), F2, F3, F5, F6,
  F7 (most methods return E_FAIL), F8, F9, F10, G1-G5, H1, H2, H4, H5, I4, J1.
For C5 and C6 produce a checklist table in docs/REMAINING_WORK.md: one row per
function named in the plan step, with "implemented in <file>:<function>" or "MISSING".
Commit as "R0.2 Honest ledger reset".

TASK 2: CI WORKFLOW (the only file you may add besides docs)
Create .github/workflows/build-android.yml: triggers workflow_dispatch AND push to
main; steps: checkout, set up JDK 17 and Android NDK 27, configure and build the host
runtime with CMake and run ctest, then assemble the Android debug APK
(arm64-v8a only), and upload the APK as an artifact. If .gitlab/workflows has a
build file, copy its working steps. Commit as "R0.1 Add CI workflow".

TASK 3: BREAK DOWN EVERY NON-DONE STEP INTO MICRO-STEPS
Write docs/REMAINING_WORK.md. Split every PARTIAL, TODO and BLOCKED step into
micro-steps using the rules:
  - ID format: <original step>.<number>, for example B4.3, F3.2, H4.4
  - one micro-step = one feature family or one file, normally 50 to 300 changed lines
  - each micro-step has: Goal, Files to create or edit, Exact functions/mnemonics
    to implement, Done when (a check someone can make by reading the code)
  - micro-steps are ordered; each may depend ONLY on earlier micro-steps
  - a dependency on a later step is forbidden. Never write "deferred to J1/H5/later".
Use this seed list (add more if you find more gaps):

  CPU
   B4.1 scalar float SSE/SSE2 arithmetic (add/sub/mul/div/sqrt/min/max/rcp/rsq ss+sd)
   B4.2 packed float arithmetic, logic, compares (cmpps/cmpss/cmppd/cmpsd), comiss/ucomis*
   B4.3 conversions (cvtsi2ss/sd, cvtss2si, cvttss2si, cvtps2dq, cvtdq2ps, cvtss2sd, cvtsd2ss, cvtpd2ps, cvtps2pd, cvtdq2pd, cvttpd2dq ...)
   B4.4 shuffles, unpacks, packs (shufps/pd, unpck*, pshufd/hw/lw, punpck*, packss*/packus*)
   B4.5 packed integer arithmetic, compare, shift (padd/psub/pmul*/pmin/pmax/pavg/pcmp*/psll/psrl/psra/pslldq/psrldq/pmaddwd/psadbw/pmovmskb/movmskps/pd)
   B4.6 remaining moves (movlps/movhps/movlhps/movhlps/movnt*/maskmovdqu/movq/movd all forms) and MXCSR rounding via fesetround, exception flags, FTZ/DAZ
   B5.1 SSE3 + SSSE3   B5.2 SSE4.1   B5.3 SSE4.2 (crc32, pcmpistri/pcmpestri family)   B5.4 popcnt/lzcnt/tzcnt leftovers
   B6.1 SoftFloat extF80 via FetchContent + x87 state in CPU struct
   B6.2 x87 loads/stores/arithmetic   B6.3 x87 compare/transcendental/env/fxsave
   B7.1 YMM state + VEX operand wrapper   B7.2 VEX forms of all SSE ops
   B7.3 AVX2 integer, perm, broadcast, insert/extract, gather, maskmov
   B7.4 FMA3 + F16C   B7.5 AES-NI + PCLMUL + xsave/xrstor
   B8.1 capability table + cpuid/xgetbv   B8.2 vendor/brand/cache/core-count leaves
   B9.1 map every executor fault to raiseGuestException() with correct codes (exception_dispatch.cpp already exists, so this is NOT blocked)
   B10.1 per-thread CPU state struct   B10.2 stop-the-world   B10.3 locked/atomic memory ops
   B11.1 page-translation cache   B11.2 fast paths   B11.3 IPS counter
  RUNTIME
   C5.x one micro-step per group of plan functions still MISSING
   C6.x one micro-step per group of plan functions still MISSING
   C12.1..n ADVAPI32/CRYPT32/BCRYPT/DBGHELP/ole32/SETUPAPI/HID/MSACM32/WININET/IPHLPAPI/faultrep/WINMM as the PLAN defines them
   C13.1 remaining WS2_32   C13.2 real winhttp.dll through a JNI HttpURLConnection bridge
   C14.1 KUSER_SHARED_DATA + updater thread   C14.2 PEB fields + PEB.Ldr lists   C14.3 TEB fields
   C14.4 audit win32_extra.cpp stub modules: every stub must follow the no-fake-success rule or be removed
   D1.1 LdrInitializeThunk equivalent (create main thread, PEB.Ldr, imports, TLS callbacks, DllMain in order)
   D1.2 jump to the EXE entry via RtlUserThreadStart-style stub; replace the diagnostic probe
   D2.1 ExitProcess runs detach callbacks, stops threads, writes the report, shows exit code
   D3.1 command-line text box + PEB.ProcessParameters + GetCommandLineW
   D4.1 registry seed (SteamPath, SteamExe, MachineGuid, CentralProcessor, VC runtime keys) with no ownership keys
   E1.1 guest-load steam_api64, EOSSDK, bink2w64, openvr_api, stream_engine
   E2.1 named pipes   E2.2 named shared memory   E2.3 named mutex/event   E2.4 CreateProcess fails + HG-1 report line
  GRAPHICS (all must reach a real DXVK device, no null backend in the Play path)
   F1.1 DXVK source fetched at configure time; ROTTR_BUILD_DXVK default ON for Android
   F2.1 generator: Win64 argument kinds per method incl. stack arguments
   F2.2 generator: nested-pointer fixups, or a documented proof that guest and host share one address space (check what rottr_VirtualAlloc returns) so no fixups are needed
   F2.3 Win64 to AAPCS64 call trampoline (rcx rdx r8 r9 + stack + xmm0-3 to x0-x7 + stack + v0-v7)
   F3.1 proxy: QueryInterface and returned-interface wrapping; stable host-to-proxy map
   F3.2 proxy: out-parameter write-back; refcount sync
   F5.1 D3D11CreateDevice/AndSwapChain call DXVK's real D3D11CreateDevice and wrap the result
   F5.2 CreateDXGIFactory* return the real DXVK factory wrapped by the proxy
   F6.1 swapchain through DXVK DXGI on the Android WSI window
   F7.1 forward EVERY device/context method to DXVK (no E_FAIL fallthrough); Check* answers from the real Vulkan device
   F7.2 BC6H/BC7 decode fallback in bc_decode.cpp if textureCompressionBC is missing
   F8.1 persist VkPipelineCache and DXVK state cache; load at start, save on pause/exit
   F9.1 render-scale + letterbox   F9.2 surface destroy/recreate without restarting the guest
   F10.1 diagnostic renderer stops when a guest swapchain exists; overlay
  TRANSLATOR
   H1.1 register mapping x86 GPR to ARM64 registers   H2.1 NEON table for the 60 most common SSE instructions
   H4.1 block chaining   H4.2 indirect-branch cache   H4.3 write-protect + invalidate on VirtualProtect/VirtualFree
   H4.4 SIGSEGV handler maps host PC to guest RIP   H4.5 90% cache eviction
   H5.1 per-thread translator context   H5.2 stop-the-world points   H5.3 callbacks from translated code
   H5.4 LOCK prefix to ARM64 exclusive/LSE atomics   H5.5 fences to dmb
  SHELL / BUILD
   I4.1 CMake: Zydis, SoftFloat, DXVK, Oboe, thunk generator all build for arm64-v8a and host
   I4.2 Oboe actually referenced by audio code   J1.1 census as a CTest over host fixture binaries

Commit docs/REMAINING_WORK.md as "R0.3 Remaining work breakdown" and push.
After pushing, post ONE message listing counts: DONE-CODE, PARTIAL, TODO, BLOCKED.
~~~

---

## C. PROMPT 2: Implementation (paste after Prompt 1 has finished)

~~~text
You are the coding agent for Rinto02/ROTTR-Recomp-Android, branch main.
Your only job is to WRITE REAL CODE, one micro-step at a time, and push it.
You cannot build, run or test here, so never try to.

READ FIRST, IN FULL: ROTTR_BOOT_PLAN.md, docs/REMAINING_WORK.md, README.md.
docs/REMAINING_WORK.md is your work list. Start at the first micro-step whose
state is not DONE-CODE and go in order, to the end of the file.

WHAT "DONE-CODE" MEANS (all five must be true)
 1. The code for the micro-step's whole "Done when" line exists. Not a subset.
 2. It is reachable from the Android Play path (called from jni_bridge or from a
    registered host module). Dead code does not count.
 3. It contains no placeholder: no NullBackend, no function that returns a
    constant to look finished, no TODO, no "refined later", no unimplemented slot
    that silently returns success.
 4. You re-read your own diff for compile errors (see CHECKLIST below).
 5. The ledger row and docs/REMAINING_WORK.md row are updated, and committed
    in the same commit.
If only part is written, mark it PARTIAL(gap list) and continue with the next
part of the SAME micro-step. Never mark DONE-CODE for partial work.

STRICT RULES (these override anything else)
 1. Never ask me a question. Never wait. Never stop to summarise.
 2. Never build, compile, run or test. Do not write tests. Never write
    "needs testing", "pending verification", "verify on device", "future work",
    "out of scope", "TODO later", or "deferred".
 3. NEVER defer work to another step. Forbidden words: "deferred to", "pending H5",
    "pending J1", "will be refined with", "attached by the renderer later".
    If micro-step X needs something, implement that something in X, or in an
    EARLIER micro-step. If it is in a later step, move the micro-step order in
    docs/REMAINING_WORK.md so the dependency comes first.
 4. A step may be BLOCKED only for one of these three reasons, and you must also
    add the exact request to docs/NEEDS_FROM_USER.md:
      (a) it needs a file the user must supply (game DLLs, mingw headers, census.json),
      (b) it needs a real device run to learn a fact you cannot read from code,
      (c) it needs a network credential you do not have.
    "Too big", "not enough context", "not implemented yet", "needs census.json"
    are NOT valid reasons. If a micro-step is too big, SPLIT it into smaller ones
    in docs/REMAINING_WORK.md and do the first part now.
 5. One micro-step per commit. Commit message = "<ID> <title>". Push after every
    commit. Typical size 50 to 300 changed lines; if a commit grows beyond about
    400 lines, split it.
 6. Edit existing files; never rewrite a working file from scratch; never delete
    or weaken existing tests; never delete another step's code.
 7. Follow the Locked Decisions in ROTTR_BOOT_PLAN.md (Zydis, executor in
    x64_exec.cpp, SoftFloat extF80, DXVK Native, guest-loaded CRT, WASAPI over
    Oboe). Do not re-debate them. Do not replace DXVK with a hand-written
    D3D11 layer.
 8. NO FAKE SUCCESS. An unimplemented API returns its documented Windows error
    code and logs "UNIMPL dll!function". Silent success is allowed only for
    cosmetic calls (window icon, cursor shape, thread priority, debug output,
    timer resolution, process priority). A COM method that is not implemented
    must log UNIMPL and return E_NOTIMPL, and must be listed in
    docs/REMAINING_WORK.md so it is never forgotten. QueryInterface must return
    E_NOINTERFACE for interfaces the object does not implement.
 9. STEAM / EOS / OWNERSHIP: never patch the EXE or any DLL, never emulate
    steamclient, never fake SteamAPI_Init, licence or ownership results. If the
    real DLL's init fails because no client exists, log "HG-1" into the boot
    report and keep going with everything else.
10. No game files, logs or screenshots in git. Do not commit built binaries.
11. Honest ledger. Never write DONE-CODE for work you did not write in this
    repo. Never claim "verified compiles" or "verified on device": you cannot.
    Write "self-reviewed against the CHECKLIST" instead.
12. If you run low on context or credits: finish and push the current micro-step,
    then write "NEXT: <ID>" on the first line of docs/REMAINING_WORK.md, push,
    and stop. Otherwise do not stop until the file is finished.

CHECKLIST: run before EVERY commit (the build uses -Wall -Wextra -Werror)
 - every #include is on its own line; every header you use is included
 - no unused variable, no unused parameter (write (void)x; where needed)
 - every function you call is declared with exactly the signature you use
 - every new .cpp is listed in CMakeLists.txt, one file per line
 - extern "C" and namespace braces are balanced
 - no signed/unsigned comparison warnings; no missing return; no shadowed names
 - host-only code is not compiled into the Android build and vice versa
   (check #if guards)
 - JNI: never call FindClass from a guest thread; use the cached global
   jclass/jmethodID created on the Java thread
 - in the executor/translator: every new mnemonic is added to the capability
   table (once B8.1 exists) and to the census "supported" list

SPECIFIC REQUIREMENTS FOR THE KNOWN PROBLEM AREAS
 CPU (B4-B11): implement the full instruction families named in the plan. Do not
   wait for census.json; AVX-512 is never advertised. cpuid must advertise
   only what the capability table implements. B9: replace every bare error return
   in the executor with raiseGuestException(code, rip, info); exception_dispatch.cpp
   already exists, so wire it, do not mark blocked.
 RUNTIME (C5, C6, C12-C14, D1-D4, E1-E2): build the checklist table of every
   function the plan names; implement every MISSING row. Replace the
   win32_extra.cpp stub modules with real behaviour or documented failure
   codes; delete stubs with no known caller. winhttp.dll must make real requests
   through a JNI HttpURLConnection bridge. D1 must really run the EXE entry
   through the loader sequence (PEB.Ldr, TLS callbacks, DllMain order,
   RtlUserThreadStart-style stub) and the 20,000-instruction probe must be gone
   from the Play path. E2 implements the OS primitives only (named pipes,
   shared memory, named mutex/event) and logs HG-1; it never fakes a result.
 GRAPHICS (F1-F10): the Play path must reach a REAL DXVK device. Remove the
   NullBackend from the Play path. D3D11CreateDevice must call DXVK's
   D3D11CreateDevice and wrap the result in com_proxy. Every device/context
   method must be forwarded to DXVK. In F2.2 first read what rottr_VirtualAlloc
   returns: if guest addresses equal host addresses, document that in
   docs/BOOT_STATUS.md and do not write nested-pointer fixups; otherwise write them.
   Win64 calls with more than four arguments read the extra arguments from the
   guest stack ([rsp+0x28] onward); implement that in the trampoline.
   tools/gen_com_thunks.py reads bin_input/. If bin_input has no headers,
   the generator must print "NO HEADERS: COM thunks disabled" as a CMake WARNING
   and add the item to docs/NEEDS_FROM_USER.md; it must never silently produce
   empty tables.
 TRANSLATOR (H1-H5): everything unknown falls back to the executor for that
   one instruction. No step may be skipped because it is "hard"; split it.
 BUILD (I4, J1): Zydis, SoftFloat, DXVK, Oboe and the thunk generator must
   all be referenced by real source files and linked for arm64-v8a.

WHEN FINISHED
Update README.md and docs/BOOT_STATUS.md from the ledger, with counts of
DONE-CODE / PARTIAL / TODO / BLOCKED, and the exact list in
docs/NEEDS_FROM_USER.md. Post one final message listing what is done, what is
PARTIAL, and what is BLOCKED with the reason code (a, b or c).
~~~

---

## D. Restart prompt (use whenever the agent stops)

~~~text
Continue from the line "NEXT:" at the top of docs/REMAINING_WORK.md, or from the first
micro-step that is not DONE-CODE. Same strict rules as before. Write real code,
commit one micro-step at a time, push. Do not ask questions, do not summarise.
~~~

---

## E. Two things only you can do

1. **Commit the mingw headers into `bin_input/`.** Without them the COM thunks stay empty. In the OpenCode Mobile terminal, from the project folder:
   ~~~text
   mkdir -p bin_input && cd bin_input
   B=https://raw.githubusercontent.com/mirror/mingw-w64/master/mingw-w64-headers/include
   for f in d3d11 d3d11_1 d3d11_2 d3d11_3 d3d11_4 d3d11sdklayers d3d11shader d3dcommon dxgi dxgi1_2 dxgi1_3 dxgi1_4 dxgi1_5 dxgi1_6 dxgitype dxgiformat dxgicommon; do curl -fsSLO "$B/$f.h"; done
   cd .. && git add bin_input && git commit -m "Add mingw-w64 D3D11/DXGI headers" && git push
   ~~~
2. **Open the Actions tab after Prompt 1 finishes.** The new CI workflow is the only real proof that the code compiles. When it fails, copy the first error and give it to the agent as "Fix this build error".

---

## F. Repository implementation status

Snapshot audited against GitHub `main` at **5fa0ea04b056cc0a268c1eb4890b560a304c88ce** on 29 Nov 2026. These checkboxes describe code evidence in the repository, not a successful Android build or device run.

### Graphics (F1–F10)

- [x] **F1.1 — DONE-CODE:** DXVK Native is pinned and fetched at configure time; Android defaults enable the DXVK build.
- [x] **F2.1 — DONE-CODE:** COM thunk metadata records Win64 argument kinds, including stack arguments.
- [x] **F2.2 — DONE-CODE:** Guest allocations are documented as identity-mapped; COM proxy code relies on host-visible guest pointers rather than nested-pointer fixups.
- [x] **F2.3 — DONE-CODE:** Win64 COM calls are marshalled through the AAPCS64 trampoline, including GP, FP and stack argument paths.
- [x] **F3.1 — DONE-CODE:** IID-aware QueryInterface proxying and host-interface-to-proxy identity maps are present.
- [x] **F3.2 — DONE-CODE:** COM proxy code synchronizes references and writes host out-parameters back through identity-mapped guest memory.
- [x] **F5.1 — DONE-CODE:** D3D11 device creation is routed through DXVK and the returned COM object is wrapped.
- [x] **F5.2 — DONE-CODE:** DXGI factory exports are routed through DXVK and wrapped by the COM proxy.
- [ ] **F6.1 — PARTIAL:** DXVK factory routing exists, but Android WSI integration is not complete. The configured `runtime/dxvk_android/wsi/android` source directory is absent from the tracked tree; the project-owned DXGI fallback still has a weak `rottr_dxgi_present` hook that returns S_OK without presenting when no renderer override is attached.
- [ ] **F7.1 — PARTIAL:** The project-owned D3D11/Vulkan backend contains resource and draw primitives, but it is not a complete D3D11 implementation. The native D3D11/Vulkan status document explicitly says the backend is not connected to ROTTR; full device/context forwarding and real-device capability queries are not established.
- [ ] **F7.2 — PARTIAL:** BC decode fallback support is referenced by the capability shim, but the complete runtime fallback path for BC6H/BC7 when Vulkan BC compression is unavailable is not established by the inspected integration.
- [ ] **F8.1 — PARTIAL:** Vulkan pipeline-cache load/save functions exist. DXVK state-cache persistence and lifecycle wiring for load-at-start/save-on-pause-or-exit are not established.
- [ ] **F9.1 — NOT AUDITED:** Render-scale and letterbox implementation has not been checked against the full Done-when condition.
- [ ] **F9.2 — NOT AUDITED:** Surface destroy/recreate without restarting the guest has not been checked against the full Done-when condition.
- [ ] **F10.1 — NOT AUDITED:** Diagnostic-renderer handoff and overlay behavior have not been checked against the full Done-when condition.

### Other workstreams

CPU (B4–B11), Windows runtime (C5–E2), translator (H1–H5), and shell/build (I4/J1) are **not fully re-audited in this snapshot**. Existing checked boxes in `ROTTR_BOOT_PLAN.md` must not be treated as independently verified by this progress note. No boxes are ticked here for those workstreams.

### Count for the graphics items audited above

- **DONE-CODE:** 8
- **PARTIAL:** 4
- **TODO:** 0 confirmed
- **BLOCKED:** 0 confirmed
- **NOT AUDITED:** 3

“NOT AUDITED” is deliberately separate from TODO and BLOCKED: absence of a review is not proof that no code exists, and it is not a valid reason to mark a task blocked.

### Evidence used

- Commit history: F1.1, F2.1–F2.3, F3.1–F3.2, F5.1–F5.2.
- `cmake/DxvkNative.cmake`: pinned DXVK source, Android cross-build setup and WSI patch path.
- `runtime/src/com_proxy.cpp`: interface maps, argument marshaling and identity-mapped pointer handling.
- `runtime/src/graphics/dxgi_behavior.cpp`: project-owned DXGI fallback and weak no-op Present hook.
- `docs/native-d3d11-vulkan.md`: explicitly records the project-owned backend as partial and not connected to ROTTR.

This status does **not** claim that the Android build compiles or that a device presents a ROTTR frame. No build or test was run as part of this GitHub-only audit.
